/*
 * campusnet.cpp — 校园网自动登录实现
 */
#include "campusnet.h"
#include "config.h"
#include "log.h"
#include <WiFi.h>
#include <WiFiClient.h>
#include <ESPmDNS.h>

// 解析出的服务器 IP 列表（最多 4 个）
static char  s_servers[4][20];
static uint8_t s_serverCount = 0;

// ---------------------------------------------------------------------------
// 小工具：URL 百分号编码（对应 Python 的 urllib.parse.quote）
// 只编码「非 unreserved」字符，学号/密码里常见的中文与 @ 会被正确编码。
// ---------------------------------------------------------------------------
static String urlEncode(const char* s) {
  static const char* hex = "0123456789ABCDEF";
  String out;
  out.reserve(strlen(s) * 3);
  for (const uint8_t* p = (const uint8_t*)s; *p; ++p) {
    uint8_t c = *p;
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
      out += (char)c;
    } else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 0x0F];
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// WiFi
// ---------------------------------------------------------------------------
bool wifiIsConnected() {
  return WiFi.status() == WL_CONNECTED;
}

void wifiDisconnect() {
  WiFi.disconnect(true /*wifioff*/, true /*eraseap=false*/);
  WiFi.mode(WIFI_OFF);
  LOGI("WiFi 已关闭");
}

bool wifiConnect() {
  if (wifiIsConnected()) return true;

  LOGI("连接 WiFi「%s」…", WIFI_SSID);
  WiFi.persistent(false);           // 不把凭据写进 NVS（凭据在固件里）
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(true);              // 省电模式：Modem-sleep，空闲时自动降功耗
  WiFi.setAutoReconnect(false);     // 重连由本程序显式控制，避免抢占
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  uint32_t t0 = millis();
  while (!wifiIsConnected() && (millis() - t0) < WIFI_CONNECT_TIMEOUT_MS) {
    delay(120);
    // 打印进度点，方便现场排查
    if ((millis() - t0) % 1200 < 130) Serial.print(".");
  }
  Serial.println();

  if (wifiIsConnected()) {
    char ip[20];
    campusLocalIP(ip, sizeof(ip));
    LOGI("WiFi 已连接，IP=%s，信号 %d dBm", ip, WiFi.RSSI());
    return true;
  }

  LOGW("WiFi 连接超时（%lu ms），将重试", (unsigned long)WIFI_CONNECT_TIMEOUT_MS);
  for (uint8_t i = 0; i < WIFI_RETRY_MAX; ++i) {
    delay(WIFI_RETRY_GAP_MS);
    LOGI("WiFi 重连第 %u/%u 次…", i + 1, WIFI_RETRY_MAX);
    WiFi.disconnect(false, false);
    delay(200);
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    uint32_t t = millis();
    while (!wifiIsConnected() && (millis() - t) < WIFI_CONNECT_TIMEOUT_MS) {
      delay(120);
    }
    if (wifiIsConnected()) {
      char ip[20];
      campusLocalIP(ip, sizeof(ip));
      LOGI("WiFi 重连成功，IP=%s", ip);
      return true;
    }
  }
  LOGE("WiFi 多次重连仍失败，本窗口放弃联网");
  return false;
}

void campusLocalIP(char* out, size_t len) {
  IPAddress ip = WiFi.localIP();
  snprintf(out, len, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
}

// ---------------------------------------------------------------------------
// 服务器列表
//   config 里写死了 PORTAL_SERVERS（"10.0.0.101,10.0.0.102"）。
//   与原项目一致：留空则走 DNS 解析（ESP32 下用 WiFi.hostByName）。
// ---------------------------------------------------------------------------
uint8_t campusPrepareServers() {
  s_serverCount = 0;
  const char* list = PORTAL_SERVERS;
  if (list && *list) {
    char buf[80];
    strncpy(buf, list, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    char* p = strtok(buf, ", ");
    while (p && s_serverCount < 4) {
      strncpy(s_servers[s_serverCount], p, sizeof(s_servers[0]) - 1);
      s_servers[s_serverCount][sizeof(s_servers[0]) - 1] = 0;
      s_serverCount++;
      p = strtok(nullptr, ", ");
    }
  }
  if (s_serverCount == 0) {
    // 没有写死 IP：尝试用校园网 DNS 解析门户域名
    IPAddress ip;
    if (WiFi.hostByName(PORTAL_HOST, ip)) {
      snprintf(s_servers[0], sizeof(s_servers[0]), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
      s_serverCount = 1;
      LOGI("DNS 解析 %s -> %s", PORTAL_HOST, s_servers[0]);
    } else {
      LOGW("无法解析认证服务器地址（%s）", PORTAL_HOST);
    }
  } else {
    LOGI("认证服务器：");
    for (uint8_t i = 0; i < s_serverCount; ++i) Serial.printf("    %s\n", s_servers[i]);
  }
  return s_serverCount;
}

// ---------------------------------------------------------------------------
// 一次 HTTP GET，返回响应体（截断到 maxLen）。成功返回 true。
// 与原项目一致：强制带 Host / Referer / UA / Connection: close。
// ---------------------------------------------------------------------------
static bool httpGet(const char* ip, uint16_t port, const String& path,
                    String& body, uint16_t maxLen = 2048) {
  WiFiClient client;
  client.setTimeout(PORTAL_TIMEOUT_MS / 1000);
  if (!client.connect(ip, port, PORTAL_TIMEOUT_MS)) {
    return false;
  }
  client.printf("GET %s HTTP/1.1\r\n", path.c_str());
  client.printf("Host: %s\r\n", PORTAL_HOST);
  client.printf("User-Agent: %s\r\n", HTTP_USER_AGENT);
  client.printf("Referer: http://%s/a79.htm\r\n", PORTAL_HOST);
  client.print("Accept: */*\r\n");
  client.print("Connection: close\r\n\r\n");

  // 等待响应，最长 PORTAL_TIMEOUT_MS
  uint32_t t0 = millis();
  while (!client.available() && (millis() - t0) < PORTAL_TIMEOUT_MS) {
    delay(20);
  }
  if (!client.available()) {
    client.stop();
    return false;
  }

  body = "";
  body.reserve(1024);
  while (client.available() && body.length() < maxLen) {
    body += (char)client.read();
    if (body.length() % 256 == 0) delay(1);   // 让出 CPU
  }
  // 收尾：还有数据就继续读（直到超时或读完），但不再追加
  uint32_t t1 = millis();
  while (client.connected() && (millis() - t1) < 800) {
    while (client.available()) client.read();
    delay(10);
  }
  client.stop();

  // 去掉 HTTP 响应头，只留 body
  int sep = body.indexOf("\r\n\r\n");
  if (sep >= 0) body = body.substring(sep + 4);
  return true;
}

// ---------------------------------------------------------------------------
// 从 JSONP 响应里抠出字段（对应 Python 的 extract_json）
// 只做「找 key 取字符串/数字」的轻量解析，不引入 JSON 库。
// ---------------------------------------------------------------------------
// 取 result 字段（数字）。找不到返回 -999。
static int jsonResult(const String& s) {
  int i = s.indexOf("\"result\"");
  if (i < 0) return -999;
  int colon = s.indexOf(':', i);
  if (colon < 0) return -999;
  int j = colon + 1;
  while (j < (int)s.length() && (s[j] == ' ' || s[j] == '"')) j++;
  int st = j;
  while (j < (int)s.length() && (isDigit(s[j]) || s[j] == '-')) j++;
  if (j == st) return -999;
  return s.substring(st, j).toInt();
}

// 取 msga / msg 字段（字符串）
static String jsonMsg(const String& s) {
  const char* keys[] = {"\"msga\"", "\"msg\"", "\"message\"", "\"reason\""};
  for (uint8_t k = 0; k < 4; ++k) {
    int i = s.indexOf(keys[k]);
    if (i < 0) continue;
    int colon = s.indexOf(':', i);
    if (colon < 0) continue;
    int q1 = s.indexOf('"', colon + 1);
    if (q1 < 0) continue;
    int q2 = s.indexOf('"', q1 + 1);
    if (q2 < 0) continue;
    return s.substring(q1 + 1, q2);
  }
  return "";
}

// ---------------------------------------------------------------------------
bool campusCheckStatus(char* outRaw, size_t rawLen) {
  if (s_serverCount == 0) {
    if (campusPrepareServers() == 0) return false;
  }
  uint32_t ts = millis() + 1000000;   // 时间戳（原项目用毫秒时间，这里保证递增即可）
  for (uint8_t i = 0; i < s_serverCount; ++i) {
    String path = "/drcom/chkstatus?callback=dr1002&_=" + String(ts);
    String body;
    if (!httpGet(s_servers[i], PORTAL_PORT, path, body)) {
      LOGW("chkstatus %s 连接失败", s_servers[i]);
      continue;
    }
    if (outRaw && rawLen) {
      strncpy(outRaw, body.c_str(), rawLen - 1);
      outRaw[rawLen - 1] = 0;
    }
    int r = jsonResult(body);
    if (r == -999) {
      LOGW("chkstatus %s 返回无法解析：%.80s", s_servers[i], body.c_str());
      continue;
    }
    return (r == 1);
  }
  return false;
}

// ---------------------------------------------------------------------------
// 单模式登录尝试。mode: "eportal" / "drcom"
// ---------------------------------------------------------------------------
static bool tryLoginOnce(const char* ip, const char* mode,
                         const String& user, const String& pwd,
                         String& outMsg) {
  uint32_t ts = millis() + 1000000;
  String path;
  uint16_t port;
  if (strcmp(mode, "eportal") == 0) {
    port = PORTAL_EPORTAL_PORT;
    path = "/eportal/?c=ACSetting&a=Login&url=drappall"
           "&DDDDD=" + user + "&upass=" + pwd + "&ver=1.0&_" + String(ts);
  } else {
    port = PORTAL_PORT;
    path = "/drcom/login?callback=dr1003&DDDDD=" + user + "&upass=" + pwd +
           "&0MKKey=123456&R1=0&R2=0&R3=0&R6=0&para=00&v6ip=&_=" + String(ts);
  }

  String body;
  if (!httpGet(ip, port, path, body, 4096)) {
    outMsg = "连接失败";
    return false;
  }

  if (strcmp(mode, "eportal") == 0) {
    // 成功标志：返回页里带 Dr.COMWebLoginID_3.htm / "Login succeed."
    if (body.indexOf("LoginID_3") >= 0 ||
        body.indexOf("succeed") >= 0 ||
        body.indexOf("Succeed") >= 0) {
      LOGI("  [eportal] %s:%u -> Login succeed", ip, port);
      outMsg = "登录成功";
      return true;
    }
    String m = jsonMsg(body);
    outMsg = m.length() ? m : body.substring(0, 100);
    outMsg.replace("\r", " ");
    outMsg.replace("\n", " ");
    LOGW("  [eportal] %s:%u -> %s", ip, port, outMsg.c_str());
    return false;
  }

  // drcom
  int r = jsonResult(body);
  if (r == 1) {
    LOGI("  [drcom] %s:%u -> ok", ip, port);
    outMsg = "登录成功";
    return true;
  }
  outMsg = jsonMsg(body);
  if (!outMsg.length()) outMsg = body.substring(0, 100);
  outMsg.replace("\r", " ");
  outMsg.replace("\n", " ");
  LOGW("  [drcom] %s:%u -> %s", ip, port, outMsg.c_str());
  return false;
}

bool campusLogin(char* msgOut, size_t msgLen) {
  if (s_serverCount == 0) {
    if (campusPrepareServers() == 0) {
      if (msgOut) snprintf(msgOut, msgLen, "无可用认证服务器");
      return false;
    }
  }

  // 账号密码做百分号编码；后缀按需拼接（对应原项目 user = quote(username+suffix)）
  String user = urlEncode((String(CAMPUS_USERNAME) + CAMPUS_SUFFIX).c_str());
  String pwd  = urlEncode(CAMPUS_PASSWORD);

  // 尝试顺序：配置里填的 → eportal → drcom（去重）
  const char* modes[3] = {PORTAL_MODE, "eportal", "drcom"};
  bool tried[3] = {false, false, false};
  String last = "无响应";

  for (uint8_t m = 0; m < 3; ++m) {
    const char* mode = modes[m];
    // 去重：已经试过的模式跳过
    bool dup = false;
    for (uint8_t k = 0; k < m; ++k) {
      if (strcmp(modes[k], mode) == 0) { dup = true; break; }
    }
    if (dup || tried[m]) continue;
    // 只接受已知的两种模式
    if (strcmp(mode, "eportal") != 0 && strcmp(mode, "drcom") != 0) continue;
    tried[m] = true;

    for (uint8_t i = 0; i < s_serverCount; ++i) {
      if (tryLoginOnce(s_servers[i], mode, user, pwd, last)) {
        if (msgOut) snprintf(msgOut, msgLen, "%s", last.c_str());
        return true;
      }
    }
  }
  if (msgOut) snprintf(msgOut, msgLen, "%s", last.c_str());
  return false;
}

// ---------------------------------------------------------------------------
static bool campusEnsureOnlineOnce();

bool campusEnsureOnline() {
  // 兜底节流：3 秒内重复调用直接返回上次结果。
  // 线上出现过「某个调用方异常循环 → 疯狂 chkstatus + 日志刷屏把设备卡死」，
  // 这里从被调用方兜住，任何调用路径都不可能再打爆。
  static uint32_t s_callAt = 0;
  static bool     s_lastOk = false;
  uint32_t now = millis();
  if (s_callAt != 0 && (now - s_callAt) < 3000) return s_lastOk;
  s_callAt = now;

  bool ok = campusEnsureOnlineOnce();
  s_lastOk = ok;
  return ok;
}

static bool campusEnsureOnlineOnce() {
  // ① WiFi 必须先通
  if (!wifiIsConnected()) {
    if (!wifiConnect()) return false;
  }

  // ② 重新准备服务器列表（网络环境可能变了）
  campusPrepareServers();

  // ③ 查状态
  char raw[160] = {0};
  if (campusCheckStatus(raw, sizeof(raw))) {
    LOGI("校园网已在线（chkstatus result=1）");
    return true;
  }
  LOGI("校园网未认证，开始登录…");

  // ④ 登录
  char msg[160] = {0};
  bool ok = campusLogin(msg, sizeof(msg));
  delay(800);

  // ⑤ 复核
  if (campusCheckStatus()) {
    LOGI("登录成功并复核通过：%s", msg);
    return true;
  }
  if (ok) {
    LOGW("登录接口返回成功，但复核未通过（可能计费策略拦截）");
  } else {
    LOGW("登录失败：%s", msg);
  }
  return false;
}
