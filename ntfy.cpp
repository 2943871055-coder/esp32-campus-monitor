/*
 * ntfy.cpp — ntfy 指令通道实现（poll 模式）
 */
#include "ntfy.h"
#include "config.h"
#include "log.h"
#include "mqttchan.h"

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <time.h>

// 轮询间隔（毫秒）。ntfy.sh 对匿名访问有限流，低于 3 秒容易被限。
#ifndef NTFY_POLL_INTERVAL_MS
#define NTFY_POLL_INTERVAL_MS   5000
#endif
#ifndef NTFY_HTTP_TIMEOUT_MS
#define NTFY_HTTP_TIMEOUT_MS    12000
#endif

static WiFiClientSecure s_tls;
static bool             s_tlsReady = false;
static String           s_lastId;              // 上次处理到的最新消息 id
static char             s_lastErr[96] = {0};

// 深睡期间保留的 NTFY 游标：SLEEP 每 30 分钟醒一次，
// 依靠它把「睡眠期间收到的指令」补拉回来（RAM 里的 s_lastId 深睡后会丢）。
#define NTFY_RTC_MAGIC   0x4E544659u   // "NTFY"
RTC_DATA_ATTR static char     s_rtcLastId[48] = {0};
RTC_DATA_ATTR static uint32_t s_rtcMagic = 0;

void ntfyResetCursor() {
  s_lastId = "";
  s_rtcLastId[0] = 0;
  s_rtcMagic = NTFY_RTC_MAGIC;
}

static void setErr(const char* msg) {
  strncpy(s_lastErr, msg, sizeof(s_lastErr) - 1);
  s_lastErr[sizeof(s_lastErr) - 1] = 0;
  LOGE("%s", msg);
}

// ---------------------------------------------------------------------------
// 从一行 JSON 里取字符串字段（处理 \" \\ \n \uXXXX 转义）
// ---------------------------------------------------------------------------
static bool extractJsonString(const String& line, const char* key, char* out, size_t outLen) {
  String pat = "\"";
  pat += key;
  pat += "\":\"";

  int i = line.indexOf(pat);
  if (i < 0) return false;
  i += pat.length();

  size_t o = 0;
  const int L = line.length();
  while (i < L && o + 1 < outLen) {
    char c = line[i];
    if (c == '"') break;

    if (c == '\\' && i + 1 < L) {
      char e = line[i + 1];
      i += 2;
      switch (e) {
        case 'n': out[o++] = '\n'; break;
        case 't': out[o++] = '\t'; break;
        case 'r': out[o++] = '\r'; break;
        case '"': out[o++] = '"';  break;
        case '\\': out[o++] = '\\'; break;
        case '/': out[o++] = '/';  break;
        case 'u': {
          if (i + 4 <= L) {
            uint32_t cp = strtoul(line.substring(i, i + 4).c_str(), nullptr, 16);
            i += 4;
            if (cp < 0x80) {
              out[o++] = (char)cp;
            } else if (cp < 0x800) {
              if (o + 2 < outLen) {
                out[o++] = (char)(0xC0 | (cp >> 6));
                out[o++] = (char)(0x80 | (cp & 0x3F));
              }
            } else {
              if (o + 3 < outLen) {
                out[o++] = (char)(0xE0 | (cp >> 12));
                out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                out[o++] = (char)(0x80 | (cp & 0x3F));
              }
            }
          }
          break;
        }
        default: out[o++] = e; break;
      }
      continue;
    }

    out[o++] = c;
    i++;
  }
  out[o] = 0;
  return o > 0;
}

// ---------------------------------------------------------------------------
// 初始化
// ---------------------------------------------------------------------------
void ntfyBegin() {
  s_tls.setInsecure();   // 个人项目：跳过证书校验，省 RAM 也省心
  s_tlsReady = true;

  // 深睡唤醒后从 RTC 游标继续拉取；冷启动时 main 会先 ntfyResetCursor()。
  if (s_lastId.length() == 0 && s_rtcMagic == NTFY_RTC_MAGIC && s_rtcLastId[0]) {
    s_lastId = s_rtcLastId;
    LOGI("ntfy 断点续传：since=%s", s_lastId.c_str());
  }
  s_rtcMagic = NTFY_RTC_MAGIC;

  LOGI("ntfy 通道：https://%s/%s  (poll %d ms)",
       NTFY_SERVER_HOST, NTFY_TOPIC, NTFY_POLL_INTERVAL_MS);
  if (strlen(NTFY_TOPIC) < 8) {
    LOGW("topic 太短，任何人都能猜中并控制你的插座，建议改成 12 位以上随机串");
  }
  if (strlen(NTFY_AUTH_TOKEN) > 0) {
    LOGI("ntfy 已配置访问令牌");
  }
}

// ---------------------------------------------------------------------------
// 轮询
// ---------------------------------------------------------------------------
int ntfyPoll(void (*onMessage)(const char* msg, const char* id)) {
#if MQTT_ENABLE
  // MQTT 已连上时指令由长连接异步推过来，不再轮询 ntfy
  if (mqttConnected()) {
    (void)onMessage;
    return 0;
  }
#endif
  if (WiFi.status() != WL_CONNECTED) {
    setErr("WiFi 未连接，跳过本次拉取");
    return -1;
  }

  String url = "https://";
  url += NTFY_SERVER_HOST;
#if NTFY_SERVER_PORT != 443
  url += ":";
  url += String(NTFY_SERVER_PORT);
#endif
  url += "/";
  url += NTFY_TOPIC;
  url += "/json?poll=1&since=";
  url += (s_lastId.length() > 0) ? s_lastId : String(NTFY_SINCE_FIRST);

  HTTPClient http;
  http.setTimeout(NTFY_HTTP_TIMEOUT_MS);
  http.setReuse(false);
  if (!http.begin(s_tls, url)) {
    setErr("http.begin 失败");
    return -1;
  }

  if (strlen(NTFY_AUTH_TOKEN) > 0) {
    String h = "Bearer ";
    h += NTFY_AUTH_TOKEN;
    http.addHeader("Authorization", h);
  }
  http.addHeader("User-Agent", "ESP32-PlugCtrl/1.0");

  int code = http.GET();
  if (code != 200) {
    http.end();
    char m[64];
    snprintf(m, sizeof(m), "ntfy HTTP %d", code);
    setErr(m);
    return -1;
  }

  String body = http.getString();
  http.end();

  if (body.length() == 0) return 0;

#if DEBUG_VERBOSE
  LOGD("ntfy 收到 %u 字节", (unsigned)body.length());
#endif

  // 逐行解析 NDJSON
  int count = 0;
  int pos = 0;
  const int L = body.length();

  while (pos < L) {
    int nl = body.indexOf('\n', pos);
    if (nl < 0) nl = L;
    String line = body.substring(pos, nl);
    pos = nl + 1;
    line.trim();
    if (line.length() < 2 || line[0] != '{') continue;

    char ev[24] = {0};
    extractJsonString(line, "event", ev, sizeof(ev));
    if (strcmp(ev, "message") != 0) continue;   // 跳过 open/keepalive/poll_request

    char id[48]  = {0};
    char msg[512] = {0};
    extractJsonString(line, "id", id, sizeof(id));
    if (!extractJsonString(line, "message", msg, sizeof(msg))) {
      // 有些客户端只填了 title、message 为空；退回到 title
      if (!extractJsonString(line, "title", msg, sizeof(msg))) continue;
    }

    if (id[0]) {
      s_lastId = id;                   // 记住游标，下次只取更新的
      // 同时写进 RTC 内存，深睡醒来还能接着拉
      strncpy(s_rtcLastId, id, sizeof(s_rtcLastId) - 1);
      s_rtcLastId[sizeof(s_rtcLastId) - 1] = 0;
      s_rtcMagic = NTFY_RTC_MAGIC;
    }
    count++;

    LOGI("ntfy 指令 [%s] %s", id, msg);
    if (onMessage) onMessage(msg, id);
  }

  return count;
}

// ---------------------------------------------------------------------------
// 回执
// ---------------------------------------------------------------------------
bool ntfyPublish(const char* text) {
  if (WiFi.status() != WL_CONNECTED) {
    setErr("WiFi 未连接，无法回执");
    return false;
  }

  String url = "https://";
  url += NTFY_SERVER_HOST;
#if NTFY_SERVER_PORT != 443
  url += ":";
  url += String(NTFY_SERVER_PORT);
#endif
  url += "/";
  url += NTFY_TOPIC;

  HTTPClient http;
  http.setTimeout(NTFY_HTTP_TIMEOUT_MS);
  http.setReuse(false);
  if (!http.begin(s_tls, url)) {
    setErr("回执 http.begin 失败");
    return false;
  }

  if (strlen(NTFY_AUTH_TOKEN) > 0) {
    String h = "Bearer ";
    h += NTFY_AUTH_TOKEN;
    http.addHeader("Authorization", h);
  }
  http.addHeader("Content-Type", "text/plain; charset=utf-8");
  http.addHeader("User-Agent", "ESP32-PlugCtrl/1.0");

  int code = http.POST((uint8_t*)text, strlen(text));
  http.end();

  if (code != 200) {
    char m[64];
    snprintf(m, sizeof(m), "回执 HTTP %d", code);
    setErr(m);
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// 状态回执（发布到 NTFY_STATUS_TOPIC，供安卓 App 显示）
// ---------------------------------------------------------------------------
static void jsonEscape(const char* in, char* out, size_t outLen) {
  size_t o = 0;
  for (const char* p = in; p && *p && o + 2 < outLen; p++) {
    if (*p == '"' || *p == '\\') out[o++] = '\\';
    if (*p == '\n' || *p == '\r') { out[o++] = ' '; continue; }
    out[o++] = *p;
  }
  out[o] = 0;
}

// ---------------------------------------------------------------------------
// 状态回执队列：ntfy.sh 免费档有「60 条突发 + 5 分钟回填 1 条」的限流，
// 高峰期会回 429。这里把回执排队，额度恢复后自动补发，避免指令成功却收不到回执。
// ---------------------------------------------------------------------------
#define STATUS_QUEUE_MAX 10
static String   s_statusQ[STATUS_QUEUE_MAX];
static uint8_t  s_statusCount = 0;
static uint32_t s_statusNextTry = 0;

static bool postStatus(const String& json, int& code) {
  if (!s_tlsReady) { s_tls.setInsecure(); s_tlsReady = true; }

  String url = "https://";
  url += NTFY_SERVER_HOST;
#if NTFY_SERVER_PORT != 443
  url += ":";
  url += String(NTFY_SERVER_PORT);
#endif
  url += "/";
  url += NTFY_STATUS_TOPIC;

  HTTPClient http;
  http.setTimeout(8000);
  http.setReuse(false);
  if (!http.begin(s_tls, url)) {
    code = 0;
    return false;
  }
  if (strlen(NTFY_AUTH_TOKEN) > 0) {
    String h = "Bearer ";
    h += NTFY_AUTH_TOKEN;
    http.addHeader("Authorization", h);
  }
  http.addHeader("Content-Type", "text/plain; charset=utf-8");
  http.addHeader("User-Agent", "ESP32-PlugCtrl/1.0");
  code = http.POST((uint8_t*)json.c_str(), json.length());
  http.end();
  return code == 200;
}

void ntfyStatusFlush(bool force) {
#if NTFY_STATUS_ENABLE
  if (s_statusCount == 0) return;
  if (!force && millis() < s_statusNextTry) return;
  if (WiFi.status() != WL_CONNECTED) return;

  String json = s_statusQ[0];
  int code = 0;
  bool ok = postStatus(json, code);
  if (ok) {
    LOGI("status：%s", json.c_str());
    for (uint8_t i = 1; i < s_statusCount; i++) s_statusQ[i - 1] = s_statusQ[i];
    s_statusCount--;
    s_statusNextTry = millis() + 600;
  } else {
    if (code == 429) {
      LOGW("status：限流 429，回执排队等待补发（%u 条待发）", (unsigned)s_statusCount);
      s_statusNextTry = millis() + 30000;
    } else {
      LOGW("status：HTTP %d，10 秒后重试", code);
      s_statusNextTry = millis() + 10000;
    }
  }
#else
  (void)force;
#endif
}

void ntfyStatusJson(const char* json) {
#if MQTT_ENABLE
  // 优先 MQTT：即时、无 429。端口被网络拦截时自动转到下面的 ntfy 队列
  if (!json || !json[0]) return;
  if (mqttPublishStatus(json)) {
    LOGI("status→MQTT %s", logClip(json, 120));
    return;
  }
#endif
#if NTFY_STATUS_ENABLE
  if (!json || !json[0]) return;
  if (WiFi.status() != WL_CONNECTED) {
    LOGW("status：WiFi 未连接，回执未排队");
    return;
  }
  if (s_statusCount >= STATUS_QUEUE_MAX) {
    for (uint8_t i = 1; i < s_statusCount; i++) s_statusQ[i - 1] = s_statusQ[i];
    s_statusCount--;
    LOGW("status：队列满，丢弃最旧的一条");
  }
  s_statusQ[s_statusCount++] = String(json);
  ntfyStatusFlush(true);
#else
  (void)json;
#endif
}

void ntfyStatus(const char* type, const char* mode, const char* cmd,
                bool ok, const char* plug, const char* msg) {
#if NTFY_STATUS_ENABLE
  char esc[220];
  jsonEscape(msg ? msg : "", esc, sizeof(esc));

  char json[512];
  snprintf(json, sizeof(json),
           "{\"type\":\"%s\",\"cmd\":\"%s\",\"ok\":%s,\"msg\":\"%s\","
           "\"mode\":\"%s\",\"plug\":\"%s\",\"ip\":\"%s\",\"heap\":%u,\"ch\":\"%s\",\"ts\":%lu}",
           type ? type : "reply",
           cmd ? cmd : "-",
           ok ? "true" : "false",
           esc,
           mode ? mode : "-",
           plug ? plug : "UNKNOWN",
           WiFi.localIP().toString().c_str(),
           (unsigned)ESP.getFreeHeap(),
           mqttConnected() ? "MQTT" : "NTFY",
           (unsigned long)time(nullptr));
  ntfyStatusJson(json);
#else
  (void)type; (void)mode; (void)cmd; (void)ok; (void)plug; (void)msg;
#endif
}

const char* ntfyLastError() { return s_lastErr; }
