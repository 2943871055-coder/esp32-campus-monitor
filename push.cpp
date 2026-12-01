/*
 * push.cpp — 推送实现（Qmsg + Server酱 + 脱敏 + 分级降敏 + 回查重推）
 */
#include "push.h"
#include "config.h"
#include "log.h"
#include "utf8.h"
#include <WiFi.h>
#include <WiFiClientSecure.h>

// ===========================================================================
// HTTP(S) POST / GET 小工具
// ===========================================================================

// 把 HTTPS URL 拆成 host / port / path
static bool splitUrl(const char* url, char* host, size_t hostLen,
                     uint16_t& port, char* path, size_t pathLen) {
  if (!url) return false;
  bool https = (strncasecmp(url, "https://", 8) == 0);
  const char* p = url + (https ? 8 : 7);
  port = https ? 443 : 80;
  const char* slash = strchr(p, '/');
  const char* colon = strchr(p, ':');
  if (colon && (!slash || colon < slash)) {
    size_t hl = colon - p;
    if (hl >= hostLen) hl = hostLen - 1;
    memcpy(host, p, hl); host[hl] = 0;
    port = (uint16_t)atoi(colon + 1);
    slash = strchr(colon, '/');
  } else {
    size_t hl = slash ? (size_t)(slash - p) : strlen(p);
    if (hl >= hostLen) hl = hostLen - 1;
    memcpy(host, p, hl); host[hl] = 0;
  }
  if (slash) {
    strncpy(path, slash, pathLen - 1);
    path[pathLen - 1] = 0;
  } else {
    strncpy(path, "/", pathLen - 1);
    path[pathLen - 1] = 0;
  }
  return host[0] != 0;
}

// 通用 HTTP 请求。isPost + contentType/body 决定是 POST 还是 GET。
// 返回 HTTP 状态码（0 = 连接失败），响应体写入 resp。
static int httpRequest(const char* url, bool isPost,
                       const char* contentType, const String& body,
                       String& resp, uint16_t timeoutMs = 15000) {
  char host[128], path[200];
  uint16_t port;
  if (!splitUrl(url, host, sizeof(host), port, path, sizeof(path))) return 0;

  bool https = (strncasecmp(url, "https://", 8) == 0);
  // 注意：这两个对象若放在栈上，叠加 TLS 握手期 lwip 的深调用栈，
  // 会把默认 8KB 的 loopTask 栈打爆（真机表现为 Double exception 反复重启）。
  // 改为文件级静态对象复用；本项目单线程循环运行，安全。
  static WiFiClientSecure tls;
  static WiFiClient plain;
  tls.stop();    // 清理上一次调用的残留连接
  plain.stop();

  // 基类 Client 没有带 timeout 的 connect 重载，改用具体类型连接
  int connRet = 0;
  if (https) {
    tls.setInsecure();                 // 与 Python 版一致：不校验证书
    tls.setTimeout(timeoutMs / 1000);
    tls.setHandshakeTimeout(timeoutMs / 1000);
    connRet = tls.connect(host, port, timeoutMs);
  } else {
    plain.setTimeout(timeoutMs / 1000);
    connRet = plain.connect(host, port, timeoutMs);
  }
  if (!connRet) {
    LOGW("HTTP 连接失败：%s:%u", host, port);
    return 0;
  }

  // 统一访问接口（避开基类 Client 的接口差异）
  auto put = [&](const char* s) { if (https) tls.print(s); else plain.print(s); };
  auto printPost = [&](const char* s) { if (https) tls.print(s); else plain.print(s); };

  // 请求行 + 头
  char line[320];
  snprintf(line, sizeof(line), "%s %s HTTP/1.1\r\n", isPost ? "POST" : "GET", path);
  put(line);
  snprintf(line, sizeof(line), "Host: %s\r\n", host);
  put(line);
  snprintf(line, sizeof(line), "User-Agent: %s\r\n", HTTP_USER_AGENT);
  put(line);
  put("Accept: */*\r\n");
  put("Connection: close\r\n");
  if (isPost) {
    snprintf(line, sizeof(line), "Content-Type: %s\r\n",
             contentType ? contentType : "application/x-www-form-urlencoded");
    put(line);
    snprintf(line, sizeof(line), "Content-Length: %u\r\n", (unsigned)body.length());
    put(line);
  }
  put("\r\n");
  if (isPost && body.length()) printPost(body.c_str());

  auto availFn = [&]() -> int { return https ? tls.available() : plain.available(); };
  auto readFn  = [&]() -> int { return https ? tls.read()    : plain.read(); };
  auto connFn  = [&]() -> bool { return https ? (bool)tls.connected() : (bool)plain.connected(); };
  auto stopFn  = [&]() { if (https) tls.stop(); else plain.stop(); };

  // 读响应
  uint32_t t0 = millis();
  while (availFn() <= 0 && (millis() - t0) < timeoutMs) delay(20);
  if (availFn() <= 0) {
    stopFn();
    LOGW("HTTP 无响应：%s", url);
    return 0;
  }

  String raw;
  raw.reserve(2048);
  while (availFn() > 0 && raw.length() < 8192) {
    raw += (char)readFn();
  }
  uint32_t t1 = millis();
  while (connFn() && (millis() - t1) < 1200) {
    while (availFn() > 0) raw += (char)readFn();
    delay(10);
  }
  stopFn();

  int code = 0;
  if (raw.startsWith("HTTP/")) {
    int sp = raw.indexOf(' ');
    if (sp > 0) code = raw.substring(sp + 1, sp + 4).toInt();
  }
  int sep = raw.indexOf("\r\n\r\n");
  resp = (sep >= 0) ? raw.substring(sep + 4) : raw;
  return code;
}

// 从 JSON 里取简单字段（数字或字符串）
static bool jsonGetNum(const String& s, const char* key, long& out) {
  int i = s.indexOf(key);
  if (i < 0) return false;
  int colon = s.indexOf(':', i + strlen(key));
  if (colon < 0) return false;
  int j = colon + 1;
  while (j < (int)s.length() && (s[j] == ' ' || s[j] == '"')) j++;
  int st = j;
  while (j < (int)s.length() && (isDigit((unsigned char)s[j]) || s[j] == '-')) j++;
  if (j == st) return false;
  out = s.substring(st, j).toInt();
  return true;
}

static String jsonGetStr(const String& s, const char* key) {
  int i = s.indexOf(key);
  if (i < 0) return "";
  int colon = s.indexOf(':', i + strlen(key));
  if (colon < 0) return "";
  int q1 = s.indexOf('"', colon + 1);
  if (q1 < 0) return "";
  int q2 = s.indexOf('"', q1 + 1);
  if (q2 < 0) return "";
  return s.substring(q1 + 1, q2);
}

// JSON 字符串转义
static String jsonEscape(const char* s) {
  String o;
  for (const char* p = s; *p; ++p) {
    switch (*p) {
      case '"':  o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n";  break;
      case '\r': break;
      case '\t': o += "\\t";  break;
      default: o += *p;
    }
  }
  return o;
}

// ===========================================================================
// 脱敏：手机号 / 长数字串 / URL（对应 sanitize_for_push）
// ===========================================================================
static inline bool isDig(char c) { return c >= '0' && c <= '9'; }

void sanitizeForPush(const char* in, char* out, size_t outLen) {
  if (!in) { out[0] = 0; return; }
  size_t o = 0;
  const char* p = in;
  auto put = [&](const char* s, size_t n) {
    for (size_t i = 0; i < n && o + 1 < outLen; ++i) out[o++] = s[i];
  };

  while (*p && o + 1 < outLen) {
    // 1) 手机号 1[3-9] + 9 位数字 → 3-4-4 分段
    if (p[0] == '1' && p[1] >= '3' && p[1] <= '9') {
      int k = 0;
      while (isDig(p[k]) && k < 11) k++;
      // 只有紧邻非数字才算完整手机号
      bool leftOk = (p == in) || !isDig(p[-1]);
      if (k == 11 && leftOk && !isDig(p[11])) {
        put(p, 3); put(" ", 1); put(p + 3, 4); put(" ", 1); put(p + 7, 4);
        p += 11;
        continue;
      }
    }
    // 2) 连续 5 位以上数字 → 中间插一个空格
    if (isDig(*p)) {
      bool leftOk = (p == in) || !isDig(p[-1]);
      if (leftOk) {
        int k = 0;
        while (isDig(p[k])) k++;
        if (k >= 5) {
          int mid = k / 2;
          put(p, mid); put(" ", 1); put(p + mid, k - mid);
          p += k;
          continue;
        }
      }
    }
    // 3) URL：去掉协议头与 www.
    if (strncasecmp(p, "https://", 8) == 0) { p += 8; continue; }
    if (strncasecmp(p, "http://", 7) == 0)  { p += 7; continue; }
    if (strncasecmp(p, "www.", 4) == 0)     { p += 4; continue; }

    out[o++] = *p++;
  }
  out[o] = 0;
  // ★ 修乱码：缓冲边界可能切在字符中间，回退到最近的完整字符
  while (o > 0 && !utf8Valid(out, o)) {
    o--;
    out[o] = 0;
  }
}

// ===========================================================================
// 通用插散（对应 spread_text）：每个汉字后插一个可见符号
// ===========================================================================
void spreadText(const char* in, char* out, size_t outLen, const char* mark) {
  if (!in) { out[0] = 0; return; }
  size_t o = 0;
  size_t ml = strlen(mark ? mark : "·");
  for (const char* p = in; *p && o + ml + 1 < outLen; ) {
    uint8_t c = (uint8_t)*p;
    bool isHan = false;
    int adv = 1;
    if (c >= 0xE4 && c <= 0xE9) {                     // 常用汉字 UTF-8 区间
      isHan = true; adv = 3;
    } else if (c == 0xE3 && (uint8_t)p[1] == 0x80) {  // 全角标点/空格不算
      isHan = false; adv = 3;
    } else if (c >= 0xF0) { adv = 4; }
    else if (c >= 0xE0)   { adv = 3; }
    else if (c >= 0xC0)   { adv = 2; }

    for (int i = 0; i < adv && p[i] && o + 1 < outLen; ++i) out[o++] = p[i];
    if (isHan && o + ml < outLen) {
      memcpy(out + o, mark, ml);
      o += ml;
    }
    p += adv;
  }
  out[o] = 0;
}

// 分级降敏（对应 desensitize）
void desensitize(const char* in, char* out, size_t outLen, uint8_t level) {
  // level 1：语义替换（已知职务类词）
  static const struct { const char* from; const char* to; } tbl[] = {
    {"校党委书记", "校党委负责人"},
    {"党委书记",   "党委负责人"},
    {"党委副书记", "党委副职负责人"},
    {"纪委书记",   "纪委负责人"},
    {"党支部书记", "党支部负责人"},
    {"党总支书记", "党总支负责人"},
    {"董事长",     "企业负责人"},
    {"副校长",     "学校副职负责人"},
    {"校长",       "学校负责人"},
    // 平台误伤的任意子串（实测「器人大」会被判违规）
    {"机器人大赛", "机器人+大赛"},
    {"器人大",     "器人+大"},
  };

  char tmp[1024];
  strncpy(tmp, in ? in : "", sizeof(tmp) - 1);
  tmp[sizeof(tmp) - 1] = 0;

  if (level >= 1) {
    for (const auto& e : tbl) {
      size_t fl = strlen(e.from), tl = strlen(e.to);
      char* p;
      while ((p = strstr(tmp, e.from)) != nullptr) {
        size_t restLen = strlen(p + fl);
        if (tl > fl) {
          // 目标更长：先移后段，再写入
          memmove(p + tl, p + fl, restLen + 1);
        } else {
          memcpy(p, e.to, tl);
          memmove(p + tl, p + fl, restLen + 1);
          continue;
        }
        memcpy(p, e.to, tl);
      }
    }
  }

  if (level <= 1) {
    strncpy(out, tmp, outLen - 1);
    out[outLen - 1] = 0;
    return;
  }

  // level >= 2：通用插散，不再依赖词表。逐级换符号。
  static const char* marks[] = {"·", "・", "･", "ヽ"};
  const char* mark = marks[min((int)(level - 2), 3)];
  spreadText(tmp, out, outLen, mark);
}

// ===========================================================================
// Qmsg
// ===========================================================================
static bool qmsgSend(const char* title, const char* text, String& msgOut, bool& limited) {
  limited = false;
  if (!QMSG_URL[0] || strstr(QMSG_URL, "PUT_YOUR")) {
    msgOut = "未配置 Qmsg 地址";
    return false;
  }
  if (!QMSG_QQ[0]) {
    msgOut = "未填写接收 QQ 号";
    return false;
  }

  // 拼 msg（title + \n + body），截到单条上限
  //
  // ★ 2026-10-22 修复乱码：原实现 `char full[1200]` + `full[QMSG_MSG_LIMIT]=0`
  //   有两个错：① 缓冲只有 1200 字节，装不下 1000 字符的中文（需 3000 字节）；
  //   ② 在 1000 **字节**处硬截断，1000 不是 3 的倍数，必切中文。
  //   现在按字符数截断并对齐 UTF-8 边界。
  char full[QMSG_MSG_LIMIT_BYTES + 64];
  size_t tBytes = utf8CutChars(title, 200);
  size_t bBytes = utf8CutChars(text, QMSG_MSG_LIMIT);
  int wn = snprintf(full, sizeof(full), "%.*s\n%.*s",
                    (int)tBytes, title ? title : "",
                    (int)bBytes, text ? text : "");
  if (wn < 0) {
    full[0] = 0;
  } else if ((size_t)wn >= sizeof(full)) {
    full[utf8SafeCut(full, sizeof(full) - 1)] = 0;
  }
  if (utf8Len(full) > QMSG_MSG_LIMIT)
    full[utf8CutChars(full, QMSG_MSG_LIMIT)] = 0;

  String body = "qq=" + String(QMSG_QQ) + "&msg=";
  // urlencode msg
  for (const char* p = full; *p; ++p) {
    uint8_t c = (uint8_t)*p;
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') body += (char)c;
    else {
      char h[8];
      snprintf(h, sizeof(h), "%%%02X", c);
      body += h;
    }
  }
  String resp;
  int code = httpRequest(QMSG_URL, true, "application/x-www-form-urlencoded", body, resp);
  if (code == 0) { msgOut = "请求失败"; return false; }

  // success:true → 已受理（不等于已送达）
  if (resp.indexOf("\"success\":true") >= 0 || resp.indexOf("\"success\": true") >= 0) {
    String mid = jsonGetStr(resp, "\"data\"");
    msgOut = "Qmsg 已受理";
    if (mid.length()) {
      // 记进待回查队列（落 NVS），下次醒来回查真实投递状态
      PendingMsg m;
      memset(&m, 0, sizeof(m));
      strncpy(m.msgId, mid.c_str(), sizeof(m.msgId) - 1);
      strncpy(m.title, title, sizeof(m.title) - 1);
      strncpy(m.text, text, sizeof(m.text) - 1);
      m.at = time(nullptr);
      m.tries = 0;
      g_store.pendingAdd(m);
    }
    return true;
  }

  String why = jsonGetStr(resp, "\"message\"");
  if (!why.length()) why = jsonGetStr(resp, "\"reason\"");
  if (!why.length()) why = resp.substring(0, 100);
  // 限流判定（Qmsg 限流返回 HTTP 400 + 业务错误码 500）
  long bizcode = 0;
  jsonGetNum(resp, "\"code\"", bizcode);
  limited = (why.indexOf("频率") >= 0) || (why.indexOf("限制") >= 0) || (bizcode == 500);
  msgOut = why;
  return false;
}

// Qmsg 回查投递状态
// 返回：0=未回执 1=送达 2=违规 -1=失败 -999=查询失败
static int qmsgQueryStatus(const char* msgId) {
  char url[220];
  // QMSG_URL 形如 https://qmsg.zendee.cn/v3/send/<key>
  // 回查形如      https://qmsg.zendee.cn/v3/msg/status/<key>?msgId=<id>
  const char* send = strstr(QMSG_URL, "/send/");
  if (!send) return -999;
  size_t prefixLen = send - QMSG_URL;
  char prefix[160];
  if (prefixLen >= sizeof(prefix)) return -999;
  memcpy(prefix, QMSG_URL, prefixLen);
  prefix[prefixLen] = 0;
  const char* key = send + 6;
  snprintf(url, sizeof(url), "%s/msg/status/%s?msgId=%s", prefix, key, msgId);

  String resp;
  int code = httpRequest(url, false, nullptr, String(""), resp, 12000);
  if (code == 0) return -999;
  long st = 0;
  if (!jsonGetNum(resp, "\"data\"", st)) return -999;
  if (st == 1) return 1;
  if (st == 2) return 2;
  if (st == -1) return -1;
  if (st == 0) return 0;
  return -999;
}

// ===========================================================================
// Server酱
// ===========================================================================
static bool serverchanSend(const char* title, const char* desp, String& msgOut) {
  if (!SERVERCHAN_URL[0] || strstr(SERVERCHAN_URL, "PUT_YOUR")) {
    msgOut = "未配置 Server酱 地址";
    return false;
  }
  String body = "title=";
  for (const char* p = title; *p; ++p) {
    uint8_t c = (uint8_t)*p;
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') body += (char)c;
    else { char h[8]; snprintf(h, sizeof(h), "%%%02X", c); body += h; }
  }
  body += "&desp=";
  for (const char* p = desp; *p; ++p) {
    uint8_t c = (uint8_t)*p;
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') body += (char)c;
    else { char h[8]; snprintf(h, sizeof(h), "%%%02X", c); body += h; }
  }

  String resp;
  int code = httpRequest(SERVERCHAN_URL, true, "application/x-www-form-urlencoded", body, resp);
  if (code == 0) { msgOut = "请求失败"; return false; }
  // 成功标志：code:0 / success:true / errno:0
  long c0 = 999;
  if (jsonGetNum(resp, "\"code\"", c0) && c0 == 0) { msgOut = "Server酱 已推送"; return true; }
  if (resp.indexOf("\"success\":true") >= 0) { msgOut = "Server酱 已推送"; return true; }
  long en = 999;
  if (jsonGetNum(resp, "\"errno\"", en) && en == 0) { msgOut = "Server酱 已推送"; return true; }
  msgOut = resp.substring(0, 120);
  return false;
}

// ===========================================================================
// 分页（对应 _paginate + format_notify）
// ===========================================================================
// 把一条公告拼成一行摘要：[来源] 标题（日期）
static void briefLine(const NewsItem& it, char* out, size_t len) {
  if (it.date[0]) snprintf(out, len, "· [%s] %s（%s）", it.siteName, it.title, it.date);
  else            snprintf(out, len, "· [%s] %s", it.siteName, it.title);
}

// 把正文按句号截断（对应 _clip_body）
//
// ★ 2026-10-22 修复乱码：原实现 `size_t cut = limit;` 把 limit 当字节数直接
//   memcpy，正文里混有 ASCII（数字/英文/标点），150 字节的边界落在中文字符
//   中间的概率约 1/3 —— 这正是"每条推送必有乱码"的根因。
//   现在：默认截断点用 utf8SafeCut 对齐字符边界；找到句末标点时标点本身是
//   完整 3 字节，天然对齐。
static void clipBody(const char* body, char* out, size_t outLen, uint16_t limit) {
  if (!body || !*body) { out[0] = 0; return; }
  size_t n = strlen(body);
  size_t room = (outLen > 64) ? outLen - 48 : outLen / 2;   // 给结尾提示语留空间
  if (n <= limit && n < room) {
    utf8Copy(out, outLen, body);
    return;
  }
  // 默认截断点：按字符边界对齐
  size_t cut = utf8SafeCut(body, limit < room ? limit : room);
  // 在 limit 的 60% 之后找一个句末标点，让断句更自然
  size_t scanEnd = (limit < n ? limit : n);
  size_t best = 0;
  for (size_t i = (size_t)(limit * 0.6); i < scanEnd; ++i) {
    if (!utf8IsLead((uint8_t)body[i])) continue;     // 只在字符起始处比对
    if (strncmp(body + i, "。", 3) == 0 || strncmp(body + i, "！", 3) == 0 ||
        strncmp(body + i, "？", 3) == 0) {
      best = i + 3;
    }
    if (body[i] == '\n') best = i + 1;
  }
  if (best && best <= room) cut = best;
  if (cut > room) cut = room;
  memcpy(out, body, cut);
  out[cut] = 0;
  strncat(out, "\n…（正文已截断，完整内容见原网页）", outLen - strlen(out) - 1);
}

// 分页结果
struct Pages {
  static const uint8_t MAX_PAGES = 12;
  String page[MAX_PAGES];
  uint8_t count = 0;

  // 追加一个块；放不下就新开一页
  // byteLimit：单页字节上限（QMSG_MSG_LIMIT_BYTES）。
  // ★ 同时校验**字符数**不超过 QMSG_MSG_LIMIT —— Qmsg 的真实限制是 1000 字符，
  //   原实现只按字节判断，等于把上限放大到 3000 字节以上，且截断会切坏中文。
  void addBlock(const String& blk, uint16_t byteLimit) {
    if (!blk.length()) return;
    if (count == 0) { page[0] = ""; count = 1; }
    // 单块超长：按字符边界截断后独占一页
    if (blk.length() > byteLimit || utf8Len(blk.c_str()) > QMSG_MSG_LIMIT) {
      if (page[count - 1].length()) { if (count < MAX_PAGES) { page[count] = ""; count++; } }
      size_t cutBytes = utf8SafeCut(blk.c_str(), byteLimit);
      size_t cutChars = utf8CutChars(blk.c_str(), QMSG_MSG_LIMIT);
      if (cutChars < cutBytes) cutBytes = cutChars;
      if (count <= MAX_PAGES) page[count - 1] = blk.substring(0, cutBytes);
      if (count < MAX_PAGES) { page[count] = ""; count++; }
      return;
    }
    uint8_t last = count - 1;
    if (!page[last].length()) { page[last] = blk; return; }
    size_t curChars = utf8Len(page[last].c_str());
    size_t addChars = utf8Len(blk.c_str());
    if (page[last].length() + 1 + blk.length() <= byteLimit &&
        curChars + 1 + addChars <= QMSG_MSG_LIMIT) {
      page[last] += "\n";
      page[last] += blk;
    } else if (count < MAX_PAGES) {
      page[count] = blk;
      count++;
    }
  }
  void dropEmptyTail() {
    while (count && !page[count - 1].length()) count--;
  }
};

// 把详情正文压成一行摘要：去换行、按字符边界截断
static void inlineSummary(const char* body, char* out, size_t outLen, uint16_t limit) {
  out[0] = 0;
  if (!body || !body[0]) return;
  // 先粗略压掉所有换行与多余空白
  char tmp[320];
  size_t t = 0, n = strlen(body);
  bool space = false;
  for (size_t i = 0; i < n && t + 1 < sizeof(tmp); ++i) {
    char c = body[i];
    if (c == '\r' || c == '\n' || c == ' ' || c == '\t') {
      if (!space && t > 0) { tmp[t++] = ' '; space = true; }
      continue;
    }
    tmp[t++] = c;
    space = false;
  }
  tmp[t] = 0;
  size_t cut = utf8SafeCut(tmp, limit);
  memcpy(out, tmp, cut);
  out[cut] = 0;
  if (cut < strlen(tmp)) {
    size_t ol = strlen(out);
    if (ol + 4 < outLen) strncat(out, "…", outLen - ol - 1);
  }
}

// 一条公告的「标题 + 摘要」块（QQ 推送正文）
static void newsBlock(const NewsItem& it, const char* body, String& blk) {
  char line[260];
  briefLine(it, line, sizeof(line));
  blk = line;
  if (body && body[0]) {
    char sm[260];
    inlineSummary(body, sm, sizeof(sm), BODY_CHARS_MAX);
    if (sm[0]) {
      blk += "\n　";
      blk += sm;
    }
  }
}

// ===========================================================================
// 推送主流程
// ===========================================================================
static PushResult doPush(const NewsItem* items, uint16_t n,
                         const char (*bodies)[BODY_CHARS_MAX + 8],
                         const char* tag) {
  PushResult r;
  memset(&r, 0, sizeof(r));
  r.ok = false;

  char title[150];
  snprintf(title, sizeof(title), "[ESP32] 校园新公告：%u 条", (unsigned)n);

  // ---- ① 每一条：标题 + 正文摘要，自动分页 ----
  Pages headPages;
  for (uint16_t i = 0; i < n; ++i) {
    String blk;
    newsBlock(items[i], bodies ? bodies[i] : nullptr, blk);
    headPages.addBlock(blk, QMSG_MSG_LIMIT_BYTES);
  }
  headPages.dropEmptyTail();

  // ---- ② Server酱 兜底用的完整文本 ----
  String complete;
  for (uint16_t i = 0; i < n; ++i) {
    String blk;
    newsBlock(items[i], bodies ? bodies[i] : nullptr, blk);
    complete += blk;
    complete += "\n\n";
  }
  if (complete.length() > SERVERCHAN_LIMIT) complete = complete.substring(0, SERVERCHAN_LIMIT);

  // ---- ③ 发送 ----
  uint8_t sent = 0;
  uint8_t total = headPages.count;
  String firstFail = "";
  bool allOk = true;

  for (uint8_t i = 0; i < headPages.count; ++i) {
    if (!headPages.page[i].length()) continue;
    char clean[1300];
    sanitizeForPush(headPages.page[i].c_str(), clean, sizeof(clean));

    bool okOne = false;
    for (uint8_t attempt = 0; attempt <= QMSG_RETRY_MAX; ++attempt) {
      String m;
      bool limited = false;
      if (qmsgSend(title, clean, m, limited)) { okOne = true; break; }
      if (limited && attempt < QMSG_RETRY_MAX) {
        LOGW("Qmsg 被限流，%u 秒后重试（第 %u/%u 次）",
             (unsigned)(QMSG_RETRY_WAIT_MS / 1000), attempt + 1, QMSG_RETRY_MAX);
        delay(QMSG_RETRY_WAIT_MS);
        continue;
      }
      if (!firstFail.length()) firstFail = m;
      break;
    }
    if (okOne) {
      sent++;
    } else {
      allOk = false;
      break;
    }
    if (i + 1 < headPages.count) delay(QMSG_GAP_MS);
  }

  // ---- ④ 有失败：改用 Server酱 兜底 ----
  if (!allOk) {
    String desp = complete;
    desp += "\n\n———\n[Qmsg 推送失败]\n原因：";
    desp += firstFail.length() ? firstFail : "未知";
    if (sent) {
      char note[80];
      snprintf(note, sizeof(note), "\n（Qmsg 已发出 %u/%u 条）", sent, total);
      desp += note;
    }
    if (desp.length() > SERVERCHAN_LIMIT) desp = desp.substring(0, SERVERCHAN_LIMIT);
    String m;
    if (serverchanSend(title, desp.c_str(), m)) {
      allOk = true;
      snprintf(r.detail, sizeof(r.detail), "摘要页 %u 条；Qmsg 失败改 Server酱：%s",
               headPages.count, m.c_str());
    } else {
      snprintf(r.detail, sizeof(r.detail), "Qmsg 失败(%s)且 Server酱 兜底失败(%s)",
               firstFail.c_str(), m.c_str());
    }
  } else {
    snprintf(r.detail, sizeof(r.detail), "摘要页 %u 条，全部经 Qmsg 发出",
             headPages.count);
  }

  r.ok = allOk;
  r.sentPages = sent;
  r.totalPages = total;
  (void)tag;
  return r;
}

PushResult pushNews(const NewsItem* items, uint16_t n,
                    const char (*bodies)[BODY_CHARS_MAX + 8]) {
  return doPush(items, n, bodies, "news");
}

// 通用通知：自定义标题 + 正文。Qmsg 优先，失败自动 Server酱 兜底。
// 用于远程指令回执（插座开关 / 模式切换）。
PushResult pushText(const char* title, const char* text) {
  PushResult r;
  memset(&r, 0, sizeof(r));
  r.ok = false;

  String m;
  bool limited = false;
  if (qmsgSend(title, text, m, limited)) {
    r.ok = true;
    r.sentPages = 1;
    r.totalPages = 1;
    snprintf(r.detail, sizeof(r.detail), "Qmsg 已受理");
    return r;
  }
  String qmsgErr = m;          // serverchanSend 会覆盖 m，先留住 Qmsg 的错误
  LOGW("通知 Qmsg 失败（%s），改走 Server酱 兜底", qmsgErr.c_str());
  if (serverchanSend(title, text, m)) {
    r.ok = true;
    r.sentPages = 1;
    r.totalPages = 1;
    snprintf(r.detail, sizeof(r.detail), "Qmsg 失败改 Server酱 成功");
    return r;
  }
  snprintf(r.detail, sizeof(r.detail), "Qmsg 失败(%s)且 Server酱 兜底失败(%s)",
           qmsgErr.c_str(), m.c_str());
  return r;
}

// 心跳简报：单条 Qmsg，失败自动走 Server酱。正文由调用方组装（运行状态摘要）。
PushResult pushHeartbeat(const char* text) {
  PushResult r;
  memset(&r, 0, sizeof(r));
  r.ok = false;

  char title[80];
  snprintf(title, sizeof(title), "[ESP32][心跳] 校园网监测运行正常");

  String m;
  bool limited = false;
  if (qmsgSend(title, text, m, limited)) {
    r.ok = true;
    r.sentPages = 1;
    r.totalPages = 1;
    snprintf(r.detail, sizeof(r.detail), "Qmsg 已受理");
    return r;
  }
  String qmsgErr = m;          // serverchanSend 会覆盖 m，先把 Qmsg 的错误留住
  LOGW("心跳 Qmsg 失败（%s），改走 Server酱 兜底", qmsgErr.c_str());
  if (serverchanSend(title, text, m)) {
    r.ok = true;
    r.sentPages = 1;
    r.totalPages = 1;
    snprintf(r.detail, sizeof(r.detail), "Qmsg 失败改 Server酱 成功");
    return r;
  }
  snprintf(r.detail, sizeof(r.detail), "Qmsg 失败(%s)且 Server酱 兜底失败(%s)",
           qmsgErr.c_str(), m.c_str());
  return r;
}

// 微信（Server酱）通道自检：CLI 的 wx 命令用。
bool weixinTest(String& msgOut) {
  char title[80];
  snprintf(title, sizeof(title), "[ESP32] 微信推送自检");
  return serverchanSend(title, "这是一条 Server酱 测试推送，说明微信通道可用。", msgOut);
}

// ===========================================================================
// 回查 + 分级降敏重推（对应 _verify_sent）
// ===========================================================================
uint8_t verifyPendingPushes() {
  uint8_t n = g_store.pendingCount();
  if (n == 0) return 0;

  uint8_t handled = 0;
  // 倒序遍历：删除元素时索引不受影响
  for (int i = (int)n - 1; i >= 0; --i) {
    PendingMsg m;
    if (!g_store.pendingGet((uint8_t)i, m)) continue;

    // 还没到回查时间：留给下一轮
    uint32_t now = time(nullptr);
    if (now < m.at + QMSG_VERIFY_WAIT_MS / 1000) continue;

    int st = qmsgQueryStatus(m.msgId);
    handled++;

    if (st == 1) {
      LOGI("回查：消息 %s 确认送达", m.msgId);
      g_store.pendingRemove(m.msgId);
      continue;
    }
    if (st == 0 || st == -999) {
      LOGW("回查：消息 %s 状态未知/未回执，下轮再查", m.msgId);
      m.at = now;            // 重新计时
      g_store.pendingUpdate((uint8_t)i, m);
      continue;
    }

    // st == 2（违规）或 -1（失败）：必须重推
    g_store.pendingRemove(m.msgId);
    if (m.tries >= QMSG_VERIFY_MAX) {
      // 次数耗尽：换 Server酱 把标题送达（标题必须送到）
      LOGW("消息被判违规且已重试 %u 次，改用 Server酱 兜底：%s", m.tries, m.title);
      String mm;
      if (serverchanSend(m.title, m.title, mm)) {
        LOGI("Server酱 兜底成功");
      } else {
        LOGE("Server酱 兜底也失败：%s", mm.c_str());
      }
      continue;
    }

    // 分级降敏：标题滞后一级（保可读），正文更狠
    uint8_t level = m.tries + 1;
    char newTitle[160], newText[900];
    desensitize(m.title, newTitle, sizeof(newTitle), (level > 1 ? level - 1 : 1));
    desensitize(m.text, newText, sizeof(newText), level);

    LOGW("消息 %s 被判违规，第 %u 级降敏重推：%s", m.msgId, level, newTitle);
    String out;
    bool limited = false;
    if (!qmsgSend(newTitle, newText, out, limited)) {
      LOGW("降敏重推失败：%s", out.c_str());
    }
    delay(QMSG_GAP_MS);   // 限流间隔
  }
  return handled;
}

// ===========================================================================
PushResult pushTest() {
  NewsItem it;
  it.reset();
  strncpy(it.siteId, "test", sizeof(it.siteId) - 1);
  strncpy(it.siteName, "校园公告监测", sizeof(it.siteName) - 1);
  strncpy(it.title, "这是一条测试推送，说明推送通道可用", sizeof(it.title) - 1);
  return doPush(&it, 1, nullptr, "test");
}
