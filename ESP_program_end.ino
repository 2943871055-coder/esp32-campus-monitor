/*
 * ESP_program_end.ino — 终极 ESP32 工程
 * ---------------------------------------------------------------------------
 * 功能合并：
 *   1) 示例大学公告自动检测（v2：附件流式下载 + 验证码本地 OCR + 邮件）
 *   2) 校园网自动登录（eportal / Dr.COM，掉线自愈）
 *   3) 智能插座控制（易微联 zx BLE 广播协议，无需连接/配对）
 *   4) NTFY 远程控制 + 安卓 App 状态回执
 *
 * 双模式：
 *   WAKE（冷启动/复位/断电重启永远进 WAKE）：常在线；9:00~21:00 每 30 分钟
 *         扫描一次公告并推送；实时轮询 NTFY，插座指令立即执行。
 *   SLEEP：只由 NTFY 的 SLEEP 指令进入，只在本次运行有效（复位后回 WAKE）；
 *          平时深睡（不联网、不收 NTFY、蓝牙关闭、无任何反应）；
 *          每天 18:00 醒来一次：公告检测 + 推送，窗口内收 NTFY
 *          （只认 WAKE / SLEEP，插座指令一律拒绝），然后睡到次日 18:00。
 *
 * NTFY 指令（发到 NTFY_TOPIC）：
 *   WAKE  —— SLEEP 窗口内生效：切到 WAKE
 *   SLEEP —— WAKE 模式生效：切到 SLEEP；本次运行保持 SLEEP
 *   EOPEN —— 开启插座（仅 WAKE）
 *   EOFF  —— 关闭插座（仅 WAKE）
 *   ETOG  —— 翻转插座（仅 WAKE；EFLIP / FLIP 为兼容别名）
 *   STATUS—— 查询状态（回应走 status topic）
 *   不区分大小写。控制回执全部走 status topic（安卓 App），QQ 只推公告。
 */
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <time.h>

#include "config.h"
#include "pins.h"
#include "log.h"
#include "storage.h"
#include "campusnet.h"
#include "newscfg.h"
#include "push.h"
#include "schedule.h"
#include "mail.h"
#include "attachment.h"
#include "utf8.h"
#include "ntfy.h"
#include "mqttchan.h"
#include "plug.h"
#include "plugtimer.h"
#include "runmode.h"

// ---------------------------------------------------------------------------
// loopTask 栈：推送链路（String 分页 + TLS + DNS）超过默认 8KB
// ---------------------------------------------------------------------------
size_t getArduinoLoopTaskStackSize(void) {
  return 32768;
}

// ---------------------------------------------------------------------------
// 全局缓冲（PSRAM）
// ---------------------------------------------------------------------------
static char*  s_htmlBuf = nullptr;
static const size_t HTML_BUF_SIZE = 96 * 1024;

static NewsItem* s_items = nullptr;
static const uint16_t ITEMS_CAP = SITE_COUNT * SITE_MAX_ITEMS;

static char (*s_bodies)[BODY_CHARS_MAX + 8] = nullptr;

// 当前模式（WAKE 由 loop() 持续运行；SLEEP 由 sleepCycleOnce() 深睡）
static RunMode g_mode = RUN_WAKE;

// 已完成 18:00 窗口的日期（yyyymmdd）。RTC 保持、断电清零。
RTC_DATA_ATTR static uint32_t s_rtcWindowDay = 0;

// NTFY 轮询回调（按当前模式指向 WAKE / SLEEP 处理器）
static void onNtfyWake(const char* msg, const char* id);
static void onNtfySleep(const char* msg, const char* id);
static void (*s_ntfyCb)(const char*, const char*) = nullptr;
static unsigned long s_lastNtfyPoll = 0;
static bool s_abortCheck = false;

// 公告检测期间穿插收指令：MQTT 长连接直接推过来；MQTT 不可用时退回 ntfy 轮询
static void ntfyPump() {
  mqttSetCallback(s_ntfyCb);
  mqttPump();
  if (!s_ntfyCb || WiFi.status() != WL_CONNECTED) return;
  if (millis() - s_lastNtfyPoll < (unsigned long)NTFY_POLL_INTERVAL_MS) return;
  s_lastNtfyPoll = millis();
  int n = ntfyPoll(s_ntfyCb);        // MQTT 已连接时内部直接返回 0
  if (n < 0) LOGW("NTFY 拉取失败：%s", ntfyLastError());
}

// 教学周无关的“日期数字”戳：yyyymmdd
static uint32_t ymdOf(const struct tm& t) {
  return (uint32_t)(t.tm_year + 1900) * 10000u
       + (uint32_t)(t.tm_mon + 1) * 100u + (uint32_t)t.tm_mday;
}

// 发布指令回执到 status topic（安卓 App 订阅它显示）
// 插座动作 / 模式切换另外发一条 QQ（Qmsg）提醒，其余指令（定时列表、检测等）不打扰
static bool s_qqReply = true;   // 本条指令是否要发 QQ 回执（App 可用 |Q0 关掉）

static bool qqNotifyCmd(const char* cmd) {
  return cmd && (strcmp(cmd, "EOPEN") == 0 || strcmp(cmd, "EOFF") == 0 ||
                 strcmp(cmd, "ETOG") == 0 || strcmp(cmd, "SLEEP") == 0 ||
                 strcmp(cmd, "WAKE") == 0);
}

static void pushStatusReply(RunMode mode, const char* cmd, bool ok, const char* msg) {
  ntfyStatus("reply", runModeName(mode), cmd, ok, plugStateName(), msg);

  if (qqNotifyCmd(cmd) && s_qqReply) {
    struct tm t;
    schedLocalTime(&t);
    char title[40];
    snprintf(title, sizeof(title), "[ESP32] %s · %s",
             (strcmp(cmd, "SLEEP") == 0 || strcmp(cmd, "WAKE") == 0) ? "模式回执" : "插座回执",
             cmd);
    char body[320];
    snprintf(body, sizeof(body),
             "· 结果：%s\n"
             "· 插座：%s\n"
             "· 模式：%s\n"
             "· 时间：%04d-%02d-%02d %02d:%02d\n"
             "· 设备：%s",
             (msg && msg[0]) ? msg : (ok ? "已执行" : "执行失败"),
             plugStateName(), runModeName(mode),
             t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min,
             WiFi.localIP().toString().c_str());
    PushResult r = pushText(title, body);
    LOGI("回执 QQ：%s（%s）", r.ok ? "已发出" : "未发出", r.detail);
  }
}

// ---------------------------------------------------------------------------
// 状态灯（可选）
// ---------------------------------------------------------------------------
static void ledSet(uint8_t r, uint8_t g, uint8_t b) {
#if ENABLE_STATUS_LED
  rgbLedWrite(PIN_RGB_LED, r * LED_BRIGHTNESS / 255,
              g * LED_BRIGHTNESS / 255, b * LED_BRIGHTNESS / 255);
#else
  (void)r; (void)g; (void)b;
#endif
}

// ---------------------------------------------------------------------------
// 抓一个页面到 PSRAM 缓冲（与 v2 完全一致）
// ---------------------------------------------------------------------------
static int fetchPage(const char* url, char* out, size_t outLen) {
  static WiFiClientSecure tls;
  static WiFiClient plain;
  tls.stop();
  plain.stop();

  bool https = (strncasecmp(url, "https://", 8) == 0);
  const char* p = url + (https ? 8 : 7);
  char host[128];
  const char* slash = strchr(p, '/');
  size_t hl = slash ? (size_t)(slash - p) : strlen(p);
  if (hl == 0 || hl >= sizeof(host)) {
    LOGW("[fetch] 无效 URL（host 为空）：%s", url && url[0] ? url : "(空)");
    return -3;
  }
  memcpy(host, p, hl); host[hl] = 0;
  const char* path = slash ? slash : "/";

  Stream* stream = nullptr;
  int connRet = 0;
  if (https) {
    tls.setInsecure();
    tls.setTimeout(HTTP_TIMEOUT_MS / 1000);
    tls.setHandshakeTimeout(HTTP_TIMEOUT_MS / 1000);
    connRet = tls.connect(host, 443, HTTP_TIMEOUT_MS);
    if (connRet) stream = &tls;
  } else {
    plain.setTimeout(HTTP_TIMEOUT_MS / 1000);
    connRet = plain.connect(host, 80, HTTP_TIMEOUT_MS);
    if (connRet) stream = &plain;
  }
  if (!connRet || !stream) {
    LOGW("[fetch] 连接失败 host=%s", host);
    return -1;
  }

  auto put = [&](const char* s) { if (https) tls.print(s); else plain.print(s); };
  auto printfPut = [&](const char* fmt, const char* a) {
    if (https) tls.printf(fmt, a); else plain.printf(fmt, a);
  };
  printfPut("GET %s HTTP/1.1\r\n", path);
  printfPut("Host: %s\r\n", host);
  printfPut("User-Agent: %s\r\n", HTTP_USER_AGENT);
  put("Accept: text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8\r\n");
  put("Accept-Language: zh-CN,zh;q=0.9,en;q=0.8\r\n");
  put("Accept-Encoding: identity\r\n");
  put("Connection: close\r\n\r\n");

  auto availFn   = [&]() -> int { return https ? tls.available() : plain.available(); };
  auto readFn    = [&]() -> int { return https ? tls.read()    : plain.read(); };
  auto connFn    = [&]() -> bool { return https ? (bool)tls.connected() : (bool)plain.connected(); };
  auto stopFn    = [&]() { if (https) tls.stop(); else plain.stop(); };

  uint32_t t0 = millis();
  while (availFn() <= 0 && (millis() - t0) < HTTP_TIMEOUT_MS) delay(20);
  if (availFn() <= 0) { stopFn(); return -2; }

  size_t n = 0;
  int httpCode = 0;
  bool headerDone = false;
  char header[512];
  size_t hd = 0;
  char last4[5] = {0};
  uint32_t t1 = millis();
  while ((millis() - t1) < HTTP_TIMEOUT_MS) {
    while (availFn() > 0) {
      char c = (char)readFn();
      t1 = millis();
      if (!headerDone) {
        last4[0] = last4[1]; last4[1] = last4[2]; last4[2] = last4[3]; last4[3] = c;
        if (hd < sizeof(header) - 1) header[hd++] = c;
        header[hd] = 0;
        if (strncmp(last4, "\r\n\r\n", 4) == 0) {
          headerDone = true;
          if (strncmp(header, "HTTP/", 5) == 0) {
            const char* sp = strchr(header, ' ');
            if (sp) httpCode = atoi(sp + 1);
          }
        }
        continue;
      }
      if (n + 1 < outLen) out[n++] = c;
      else break;
    }
    if (!connFn() && availFn() <= 0) break;
    wdtFeed();
    delay(5);
  }
  stopFn();
  out[n] = 0;

  if (httpCode && httpCode >= 400) {
    LOGW("[fetch] HTTP %d 响应头：%s", httpCode, logClip(header, 240));
    return -httpCode;
  }
  if (n == 0) {
    LOGW("[fetch] body 为空 响应头：%s", logClip(header, 240));
  }
  return (int)n;
}

// ---------------------------------------------------------------------------
static uint16_t fetchSite(const SiteDef& site, NewsItem* items, uint16_t cap) {
  int r = fetchPage(site.url, s_htmlBuf, HTML_BUF_SIZE);
  if (r <= 0) {
    LOGW("[%s] 抓取失败（%d）", site.name, r);
    return 0;
  }
#if DEBUG_VERBOSE_SITES
  LOGD("[%s] 下载 %d 字节", site.name, r);
#endif
  uint16_t n = parseListPage(s_htmlBuf, site.id, site.name, items, cap);
  for (uint16_t k = 0; k < n; ++k) {
    if (items[k].url[0] && strncasecmp(items[k].url, "http", 4) != 0) {
      char abs[300];
      resolveUrl(site.url, items[k].url, abs, sizeof(abs));
      strncpy(items[k].url, abs, sizeof(items[k].url) - 1);
      items[k].url[sizeof(items[k].url) - 1] = 0;
    }
  }
#if DEBUG_VERBOSE_SITES
  if (n == 0) LOGW("[%s] 未解析到条目（页面结构可能已改版）", site.name);
  else        LOGD("[%s] 解析到 %u 条", site.name, n);
#endif
  return n;
}

static uint16_t fetchBody(const char* url, char* out, uint16_t maxChars) {
  int r = fetchPage(url, s_htmlBuf, HTML_BUF_SIZE);
  if (r <= 0) return 0;
  return extractArticleText(s_htmlBuf, out, maxChars);
}

static int itemAgeDays(const NewsItem& it) {
  if (!it.date[0]) return -1;
  struct tm pub = {0};
  int y, m, d;
  if (sscanf(it.date, "%d-%d-%d", &y, &m, &d) != 3) return -1;
  pub.tm_year = y - 1900; pub.tm_mon = m - 1; pub.tm_mday = d;
  time_t pt = mktime(&pub);
  if (pt <= 0) return -1;
  time_t now = time(nullptr);
  double diff = difftime(now, pt) / 86400.0;
  return (int)diff;
}

// ---------------------------------------------------------------------------
// 一条公告发邮件：正文全文 + 全部附件（逐个附件一封）
// 教学管理：正文 + 全部附件；其余指定站点：只发正文（不抓附件）
// ---------------------------------------------------------------------------
static bool isMainUrl(const char* url) {
  return url && strstr(url, "main.campus.edu.cn") != nullptr;
}

// 需要发「全文邮件」的站点（教学管理 + 用户指定的 5 个栏目）
static bool mailSiteWanted(const NewsItem& it) {
  static const char* kIds[] = {"main", "dept6", "cs", "dept7", "dept1_notice", "dept1_news"};
  for (unsigned i = 0; i < sizeof(kIds) / sizeof(kIds[0]); ++i) {
    if (strcmp(it.siteId, kIds[i]) == 0) return true;
  }
  return isMainUrl(it.url);
}

static bool mailForItem(const NewsItem& it) {
  if (!it.url[0]) return true;

  int hn = fetchPage(it.url, s_htmlBuf, HTML_BUF_SIZE);
  if (hn <= 0) {
    LOGW("详情页抓取失败，跳过邮件：%s", logClip(it.title, 40));
    return false;
  }

  static char s_body[12288];
  s_body[0] = 0;
  extractArticleText(s_htmlBuf, s_body, sizeof(s_body) - 1);

  static char s_text[16384];
  snprintf(s_text, sizeof(s_text),
           "%s\n\n%s · %s\n\n%s\n\n原文链接：%s",
           it.title, it.siteName, it.date,
           s_body[0] ? s_body : "（正文需在校园网内查看）",
           it.url);

  // 非教学管理站点：只发正文，不抓附件（用户要求）
  if (!isMainUrl(it.url)) {
    char subj[220];
    snprintf(subj, sizeof(subj), "[%s] %s", it.siteName, it.title);
    MailResult r = mailSendText(subj, s_text);
    LOGI("邮件（正文）：%s（%s）", r.ok ? "成功" : "失败", r.detail);
    return r.ok;
  }

  AttLink atts[ATT_PER_NOTICE_MAX];
  int na = attExtract(s_htmlBuf, it.url, atts, ATT_PER_NOTICE_MAX);
  LOGI("详情页：正文 %u 字节，附件 %d 个", (unsigned)strlen(s_body), na);

  if (na == 0) {
    char subj[220];
    snprintf(subj, sizeof(subj), "[%s] %s", it.siteName, it.title);
    MailResult r = mailSendText(subj, s_text);
    LOGI("邮件（仅正文）：%s（%s）", r.ok ? "成功" : "失败", r.detail);
    return r.ok;
  }

  bool allOk = true;
  for (int i = 0; i < na; i++) {
    wdtFeed();
    bool ok = false;
    for (int tryN = 0; tryN <= ATT_RETRY_MAX && !ok; tryN++) {
      AttStream st;
      char why[160] = {0};
      if (!attOpen(atts[i].url, it.url, &st, why, sizeof(why))) {
        LOGW("附件打开失败（%s）：%s", atts[i].name, why);
        break;
      }
      MailAttachment ma;
      ma.name = atts[i].name;
      ma.mime = attGuessMime(atts[i].name);
      ma.len  = (st.contentLen > 0) ? (size_t)st.contentLen : 0;
      ma.fn   = attRead;
      ma.ctx  = &st;

      char subj[240];
      snprintf(subj, sizeof(subj), "[%s] %s（附件 %d/%d）",
               it.siteName, it.title, i + 1, na);
      MailResult r = mailSend(subj, s_text, &ma, 1);

      bool complete = (st.contentLen <= 0) || (st.got >= (size_t)st.contentLen);
      bool trailerOk = attVerifyTrailer(&st, atts[i].name);
      if (r.ok && !complete) {
        LOGW("附件不完整：已传 %u / 声明 %ld 字节",
             (unsigned)st.got, st.contentLen);
        r.ok = false;
        snprintf(r.detail, sizeof(r.detail), "附件截断 %u/%ld",
                 (unsigned)st.got, st.contentLen);
      } else if (r.ok && !trailerOk) {
        LOGW("附件尾部校验失败（%s），文件可能损坏", atts[i].name);
        r.ok = false;
        snprintf(r.detail, sizeof(r.detail), "文件尾部损坏");
      }
      attClose(&st);
      LOGI("邮件（附件 %d/%d，%s，第 %d 次尝试）：%s（%s）",
           i + 1, na, atts[i].name, tryN + 1,
           r.ok ? "成功" : "失败", r.detail);
      ok = r.ok;
      if (!ok && tryN < ATT_RETRY_MAX) {
        delay(2000);
        wdtFeed();
      }
    }
    if (!ok) allOk = false;
    delay(800);
  }
  return allOk;
}

// ---------------------------------------------------------------------------
static uint8_t retryMailQueue() {
  uint8_t n = g_store.mailqCount();
  if (n == 0) return 0;
  LOGI("邮件重试队列有 %u 条，开始补发", n);
  uint32_t t0 = millis();
  uint8_t done = 0;
  for (uint8_t i = 0; i < g_store.mailqCount(); ) {
    if ((millis() - t0) > (uint32_t)MAIL_RETRY_BUDGET_SEC * 1000UL) {
      LOGW("邮件补发预算用尽，剩余 %u 条留到下次", g_store.mailqCount());
      break;
    }
    NewsItem it;
    if (!g_store.mailqGet(i, it)) { g_store.mailqRemoveAt(i); continue; }
    LOGI("补发邮件 %u：%s", i + 1, logClip(it.title, 40));
    if (mailForItem(it)) {
      g_store.mailqRemoveAt(i);
      done++;
    } else {
      i++;
    }
    delay(800);
  }
  LOGI("邮件补发完成：成功 %u 条，队列剩余 %u 条", done, g_store.mailqCount());
  return done;
}

// ---------------------------------------------------------------------------
// 一轮完整公告检测（WAKE：全部站点；SLEEP：只抓教学管理）
// ---------------------------------------------------------------------------
static bool s_checkRunning = false;
struct CheckRunningGuard {
  CheckRunningGuard()  { s_checkRunning = true; }
  ~CheckRunningGuard() { s_checkRunning = false; }
};

// 检测结束后发一条结构化回执，App 的公告页用它显示最近一次结果
static void publishCheckResult(int newCount, int totalItems) {
  if (WiFi.status() != WL_CONNECTED) return;
  char msg[180];
  snprintf(msg, sizeof(msg), "检测完成：新增 %d 条（共解析 %d 条）", newCount, totalItems);
  char json[520];
  snprintf(json, sizeof(json),
           "{\"type\":\"check\",\"cmd\":\"CHECK\",\"ok\":true,\"msg\":\"%s\","
           "\"mode\":\"%s\",\"plug\":\"%s\",\"ip\":\"%s\",\"new\":%d,\"total\":%d,\"ts\":%lu}",
           msg, runModeName(g_mode), plugStateName(),
           WiFi.localIP().toString().c_str(), newCount, totalItems,
           (unsigned long)time(nullptr));
  ntfyStatusJson(json);
}

static void runCheck(bool forced) {
  CheckRunningGuard runningGuard;
  uint32_t tCheckStart = millis();
  LOGI("========== 开始公告检测 ==========");
  ledSet(0, 0, 40);

  uint8_t verified = verifyPendingPushes();
  if (verified) LOGI("回查了 %u 条待确认推送", verified);

  bool online = campusEnsureOnline();
  if (!online) {
    LOGW("校园网未认证成功，本次检测降级为「尽力而为」（校外站点可能仍可访问）");
  }

  uint32_t mailDay = 0;
  {
    time_t tNow = time(nullptr);
    struct tm tmNow;
    localtime_r(&tNow, &tmNow);
    mailDay = (uint32_t)(tmNow.tm_year + 1900) * 10000u
            + (uint32_t)(tmNow.tm_mon + 1) * 100u + (uint32_t)tmNow.tm_mday;
  }
  if (mailDay && g_store.mailTryDay() != mailDay) {
    g_store.setMailTryDay(mailDay);
    g_store.setMailTries(0);
  }
  bool mailBudget = (g_store.mailTries() < MAIL_RETRY_MAX_PER_DAY);
  bool mailTried = false;

  if (online && g_store.mailqCount() > 0) {
    if (mailBudget) {
      retryMailQueue();
      g_store.setMailTries((uint8_t)(g_store.mailTries() + 1));
      mailTried = true;
      mailBudget = (g_store.mailTries() < MAIL_RETRY_MAX_PER_DAY);
    } else {
      LOGW("邮件重试已达当日上限（%u 次），%u 条留到明天",
           (unsigned)MAIL_RETRY_MAX_PER_DAY, (unsigned)g_store.mailqCount());
    }
  }

  uint16_t totalItems = 0;
  uint16_t newCount = 0;
  const uint8_t newCap = 128;
  NewsItem* newItems = (NewsItem*)ps_malloc(sizeof(NewsItem) * newCap);
  if (!newItems) newItems = (NewsItem*)malloc(sizeof(NewsItem) * newCap);
  if (!newItems) {
    LOGE("新公告缓冲分配失败，本轮跳过检测");
    schedAfterCheck(forced);
    return;
  }

  for (uint8_t i = 0; i < SITE_COUNT; ++i) {
    // 检测期间穿插收 NTFY（WAKE 模式下插座指令/模式切换即时生效）
    ntfyPump();
    if (s_abortCheck) {
      s_abortCheck = false;
      LOGW("收到模式切换指令，本轮检测提前结束");
      free(newItems);
      return;
    }
    if ((millis() - tCheckStart) > (uint32_t)AWAKE_BUDGET_SEC * 1000UL) {
      LOGW("在线预算 %u 秒已用尽，停止抓取剩余 %u 个站点",
           AWAKE_BUDGET_SEC, (unsigned)(SITE_COUNT - i));
      break;
    }
    const SiteDef& site = SITES[i];
    // SLEEP 窗口只保留教学管理的公告（用户要求：低功耗、只推教务网）
    if (g_mode == RUN_SLEEP && strcmp(site.id, "main") != 0) continue;
    wdtFeed();
    uint16_t n = fetchSite(site, s_items, SITE_MAX_ITEMS);
    if (n == 0) continue;
    totalItems += n;

    bool baselined = g_store.seenBaselined(site.id);
    for (uint16_t k = 0; k < n; ++k) {
      NewsItem& it = s_items[k];
      if (g_store.seenHas(site.id, it.key)) continue;

      if (!baselined) {
        g_store.seenPut(site.id, it.key, it.title, it.date);
        continue;
      }

      char nk[160];
      normalizeTitle(it.title, nk, sizeof(nk));
      bool dup = false;
      for (uint16_t k2 = 0; k2 < newCount; ++k2) {
        if (strcmp(newItems[k2].key, it.key) == 0) { dup = true; break; }
        char nk2[160];
        normalizeTitle(newItems[k2].title, nk2, sizeof(nk2));
        if (strlen(nk) > 4 && strcmp(nk, nk2) == 0) { dup = true; break; }
      }
      if (dup) continue;

      if (newCount < newCap) {
        newItems[newCount++] = it;
      } else {
        LOGW("新公告数超过缓冲上限 %u，其余被忽略", newCap);
        break;
      }
    }
    if (!baselined) {
      g_store.markBaselined(site.id);
      LOGI("[%s] 已建立基线，收录 %u 条历史条目", site.name, n);
    }
  }
  LOGI("检测完成：共解析 %u 条，发现 %u 条新公告", totalItems, newCount);

  if (newCount == 0) {
    LOGI("本轮无新公告");
    ledSet(0, 20, 0);
    if (forced) publishCheckResult(0, totalItems);
    g_store.setPushFails(0);   // 没有待推送内容，之前的失败计数不再代表本轮
    // 无新公告也是「成功完成一轮」，必须清启动计数，
    // 否则连续几天没有新公告会被误判为 boot loop 进入安全模式。
    if (online) {
      g_store.resetBootCount();
      g_store.setHealLevel(0);
    }
    schedAfterCheck(forced);
    free(newItems);
    return;
  }

  uint16_t pushCount = 0;
  NewsItem* toPush = (NewsItem*)malloc(sizeof(NewsItem) * newCount);
  if (!toPush) {
    LOGE("待推送缓冲分配失败，本轮只收录不推送");
    for (uint16_t i = 0; i < newCount; ++i) g_store.unreadPush(newItems[i]);
    schedAfterCheck(forced);
    free(newItems);
    return;
  }
  for (uint16_t i = 0; i < newCount; ++i) {
    int age = itemAgeDays(newItems[i]);
    if (age > STALE_DAYS) {
      LOGW("补录的历史公告（%d 天前），只收录不推送：%s", age, logClip(newItems[i].title, 40));
      g_store.seenPut(newItems[i].siteId, newItems[i].key,
                      newItems[i].title, newItems[i].date);
      g_store.unreadPush(newItems[i]);
      continue;
    }
    toPush[pushCount++] = newItems[i];
  }

  if (pushCount > 0) {
    for (uint16_t i = 0; i < pushCount; ++i) {
      LOGW("[toPush %u/%u] url=%s", i + 1, pushCount,
           toPush[i].url[0] ? toPush[i].url : "(空 URL!)");
    }

    if (!s_bodies) s_bodies = (char(*)[BODY_CHARS_MAX + 8])ps_malloc(sizeof(*s_bodies) * BODY_ITEMS_MAX);
    if (!s_bodies) s_bodies = (char(*)[BODY_CHARS_MAX + 8])malloc(sizeof(*s_bodies) * BODY_ITEMS_MAX);
    if (s_bodies) {
      for (uint16_t i = 0; i < BODY_ITEMS_MAX; ++i) s_bodies[i][0] = 0;
      uint16_t got = 0;
      for (uint16_t i = 0; i < pushCount && i < BODY_ITEMS_MAX; ++i) {
        uint16_t bn = fetchBody(toPush[i].url, s_bodies[i], BODY_CHARS_MAX);
        if (bn) got++;
      }
      LOGI("已抓取 %u 条公告正文", got);
    }

    LOGI("开始推送 %u 条新公告…", pushCount);
    PushResult pr = pushNews(toPush, pushCount, s_bodies);
    LOGI("推送结果：%s（%s）", pr.ok ? "成功" : "失败", pr.detail);

    if (pr.ok) {
      for (uint16_t i = 0; i < pushCount; ++i) {
        g_store.seenPut(toPush[i].siteId, toPush[i].key,
                        toPush[i].title, toPush[i].date);
        char nk[200];
        normalizeTitle(toPush[i].title, nk, sizeof(nk));
        char k1[210];
        snprintf(k1, sizeof(k1), "t:%s", nk);
        g_store.notifiedPut(k1);
        char k2[230];
        snprintf(k2, sizeof(k2), "c:%s|D:%s", nk, toPush[i].date);
        g_store.notifiedPut(k2);
        g_store.unreadPush(toPush[i]);
      }
      g_store.setPushFails(0);
      ledSet(0, 30, 0);
    } else {
      uint8_t f = g_store.pushFails() + 1;
      g_store.setPushFails(f);
      LOGW("推送失败第 %u 次，本批公告将在下次检测自动重试", f);
      for (uint16_t i = 0; i < pushCount; ++i) g_store.unreadPush(toPush[i]);
      ledSet(40, 0, 0);
    }
  }

  if (pushCount > 0) {
    for (uint16_t i = 0; i < pushCount; ++i) {
      bool want = mailSiteWanted(toPush[i]);
      if (!want) continue;
      if ((millis() - tCheckStart) > (uint32_t)AWAKE_BUDGET_SEC * 1000UL) {
        LOGW("在线预算 %u 秒用尽，剩余 %u 条公告的邮件留到下次",
             AWAKE_BUDGET_SEC, (unsigned)(pushCount - i));
        break;
      }
      LOGI("===== 处理邮件 %u/%u：%s =====", i + 1, pushCount, logClip(toPush[i].title, 40));
      mailTried = true;
      if (!mailForItem(toPush[i])) {
        g_store.mailqAdd(toPush[i]);
        uint8_t f = g_store.pushFails() + 1;
        g_store.setPushFails(f);
        LOGW("邮件未发全，已加入重试队列（累计失败 %u 次）", f);
      }
    }
  }

  if (mailTried) g_store.setMailTries((uint8_t)(g_store.mailTries() + 1));

  schedAfterCheck(forced);

  if (online) {
    bool mailPending = (g_store.mailqCount() > 0) &&
                       (g_store.mailTries() < MAIL_RETRY_MAX_PER_DAY);
    bool pushOk = (pushCount == 0) || (g_store.pushFails() == 0);
    if (pushOk && !mailPending) {
      g_store.setPushFails(0);
      time_t nowT = time(nullptr);
      struct tm tmv;
      localtime_r(&nowT, &tmv);
      uint32_t day = (uint32_t)(tmv.tm_year + 1900) * 10000u
                   + (uint32_t)(tmv.tm_mon + 1) * 100u + (uint32_t)tmv.tm_mday;
      if (day) {
        g_store.setLastPushDay(day);
        if (schedPastFirstWindow(tmv)) g_store.setSchedDay(day);
        g_store.setHealLevel(0);
        g_store.resetBootCount();
        LOGI("已标记今天（%u）处理完成", day);
      }
    } else {
      LOGW("还有未完成事项（推送失败计数=%u，邮件队列=%u 条），不标记今天",
           (unsigned)g_store.pushFails(), (unsigned)g_store.mailqCount());
    }
  }

  free(toPush);
  free(newItems);
  if (forced) publishCheckResult(pushCount, totalItems);
  LOGI("========== 本轮检测结束 ==========");
}

// ---------------------------------------------------------------------------
// NTFY 指令解析
// ---------------------------------------------------------------------------
// 复制一份并转大写（只处理 ASCII，UTF-8 中文原样保留）
static void toUpperCopy(const char* in, char* out, size_t outLen) {
  size_t i = 0;
  for (; in[i] && i + 1 < outLen; i++) {
    char c = in[i];
    out[i] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
  }
  out[i] = 0;
  // 去掉首尾空白
  size_t n = strlen(out);
  while (n > 0 && (out[n-1] == ' ' || out[n-1] == '\r' || out[n-1] == '\n' || out[n-1] == '\t')) out[--n] = 0;
  char* s = out;
  while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
  if (s != out) memmove(out, s, strlen(s) + 1);
}

static bool containsToken(const char* upperMsg, const char* token) {
  return strstr(upperMsg, token) != nullptr;
}

// 定时 / 倒计时 / 检测间隔 / 自检 等结构化指令 ---------------------------------

static void replyCmd(const char* cmd, bool ok, const char* msg) {
  pushStatusReply(g_mode, cmd, ok, msg);
}

// SCH|LIST
// SCH|<1-12>|<HH:MM>|<ON|OFF>|<掩码 0-127，bit0=周一>
// SCH|<1-12>|DEL
static void handleSchCmd(const char* up) {
  char buf[128];
  strncpy(buf, up, sizeof(buf) - 1);
  buf[sizeof(buf) - 1] = 0;

  char* save = nullptr;
  char* t1 = strtok_r(buf, "|", &save);
  char* t2 = strtok_r(nullptr, "|", &save);
  (void)t1;
  if (!t2) { replyCmd("SCH", false, "缺少参数"); return; }

  if (strcmp(t2, "CLR") == 0) {
    for (int i = 1; i <= TIMER_MAX_SLOTS; i++) plugTimerDelSlot(i);
    replyCmd("SCH", true, "已清除所有定时");
    ntfyStatusJson(plugTimerStatusJson());
    return;
  }

  if (strcmp(t2, "LIST") == 0) {
    ntfyStatusJson(plugTimerStatusJson());
    return;
  }

  int slot = atoi(t2);
  if (slot < 1 || slot > TIMER_MAX_SLOTS) {
    replyCmd("SCH", false, "组号无效（1-12）");
    return;
  }

  char* t3 = strtok_r(nullptr, "|", &save);
  if (!t3) { replyCmd("SCH", false, "缺少时间"); return; }

  if (strcmp(t3, "DEL") == 0) {
    bool ok = plugTimerDelSlot(slot);
    replyCmd("SCH", ok, ok ? "定时已删除" : "删除失败");
    ntfyStatusJson(plugTimerStatusJson());
    return;
  }

  int h = 0, m = 0;
  if (sscanf(t3, "%d:%d", &h, &m) != 2) { replyCmd("SCH", false, "时间格式应为 HH:MM"); return; }
  char* t4 = strtok_r(nullptr, "|", &save);
  char* t5 = strtok_r(nullptr, "|", &save);
  if (!t4 || !t5) { replyCmd("SCH", false, "缺少开关/星期"); return; }

  bool on = (strcmp(t4, "ON") == 0);
  int days = atoi(t5);
  bool ok = plugTimerSetSlot(slot, (uint8_t)h, (uint8_t)m, on, (uint8_t)days);
  if (ok) {
    char msg[80];
    snprintf(msg, sizeof(msg), "第 %d 组：%02d:%02d %s", slot, h, m, on ? "开" : "关");
    replyCmd("SCH", true, msg);
  } else {
    replyCmd("SCH", false, "时间或参数无效");
  }
  ntfyStatusJson(plugTimerStatusJson());
}

// TMR|<1-1440>|<ON|OFF>   /   TMR|DEL
static void handleTmrCmd(const char* up) {
  char buf[96];
  strncpy(buf, up, sizeof(buf) - 1);
  buf[sizeof(buf) - 1] = 0;
  char* save = nullptr;
  char* t1 = strtok_r(buf, "|", &save);
  char* t2 = strtok_r(nullptr, "|", &save);
  (void)t1;
  if (!t2) { replyCmd("TMR", false, "缺少参数"); return; }

  if (strcmp(t2, "DEL") == 0 || strcmp(t2, "CLR") == 0) {
    plugTimerCancelOnce();
    replyCmd("TMR", true, "倒计时已取消");
    ntfyStatusJson(plugTimerStatusJson());
    return;
  }

  int minutes = atoi(t2);
  char* t3 = strtok_r(nullptr, "|", &save);
  if (!t3) { replyCmd("TMR", false, "缺少开关"); return; }
  bool on = (strcmp(t3, "ON") == 0);
  bool ok = plugTimerSetOnce((uint32_t)minutes, on);
  char msg[90];
  snprintf(msg, sizeof(msg), ok ? "倒计时 %d 分钟后%s" : "倒计时设置失败（%d 分钟）",
           minutes, on ? "开" : "关");
  replyCmd("TMR", ok, msg);
  ntfyStatusJson(plugTimerStatusJson());
}

static void handleIntervalCmd(const char* up) {
  const char* p = strchr(up, '|');
  int minutes = p ? atoi(p + 1) : 0;
  bool ok = plugTimerSetIntervalMin((uint16_t)minutes);
  char msg[80];
  snprintf(msg, sizeof(msg), ok ? "检测间隔改为 %d 分钟" : "间隔需在 5-240 分钟", minutes);
  replyCmd("INTERVAL", ok, msg);
}

static void runSelfTest() {
  char report[800];
  bool wifi = wifiConnect();
  bool campus = wifi && campusEnsureOnline();
  bool ntp = wifi && schedSyncTime();
  bool ble = false;
#if ENABLE_PLUG
  ble = plugSelfTest();
#endif
  bool ntfyOk = false;
  if (wifi) {
    ntfyStatus("state", runModeName(g_mode), "SELFTEST", true, plugStateName(), "自检：状态通道正常");
    ntfyOk = true;
  }
  bool all = wifi && campus && ntp && ntfyOk && ble;

  snprintf(report, sizeof(report),
           "[ESP32] 自检结果：%s\n"
           "· WiFi：%s\n· 校园网：%s\n· 时间同步：%s\n· NTFY 回执：%s\n· 插座蓝牙：%s\n"
           "· 模式：%s\n· 空闲堆：%u 字节",
           all ? "全部通过" : "有项目未通过",
           wifi ? "正常" : "失败",
           campus ? "已认证/在线" : "失败",
           ntp ? "已同步" : "失败",
           ntfyOk ? "正常" : "失败",
           ble ? "正常" : "失败",
           runModeName(g_mode), (unsigned)ESP.getFreeHeap());
  LOGI("%s", report);

  PushResult q = pushText("[ESP32] 自检", report);
  LOGI("自检 QQ 通知：%s", q.ok ? "已发送" : q.detail);

  replyCmd("SELFTEST", all, all ? "自检通过，已发 QQ 通知" : "自检有项目未通过，详见 QQ");
}

// ---------------------------------------------------------------------------
// 指定文章：App 发来一个链接，抓正文 → QQ 发摘要 → 邮件发全文（教务文章带附件）
// 注意：URL 必须在转大写之前处理，否则查询参数会被改坏。
// ---------------------------------------------------------------------------
static void extractHtmlTitle(const char* html, char* out, size_t outLen) {
  out[0] = 0;
  const char* a = strstr(html, "<title");
  if (!a) a = strstr(html, "<TITLE");
  if (!a) return;
  const char* b = strchr(a, '>');
  if (!b) return;
  b++;
  const char* e = strstr(b, "</title>");
  if (!e) e = strstr(b, "</TITLE>");
  if (!e) return;
  size_t n = (size_t)(e - b);
  if (n >= outLen) n = outLen - 1;
  memcpy(out, b, n);
  out[n] = 0;
  char* s = out;
  while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
  if (s != out) memmove(out, s, strlen(s) + 1);
  size_t m = strlen(out);
  while (m > 0 && (out[m-1] == ' ' || out[m-1] == '\t' || out[m-1] == '\r' || out[m-1] == '\n'))
    out[--m] = 0;
}

static void pushUrlArticle(const char* url) {
  if (!wifiConnect()) { replyCmd("PUSHURL", false, "WiFi 未连接"); return; }
  campusEnsureOnline();
  schedSyncTime();

  LOGI("指定文章：抓取 %s", url);
  int hn = fetchPage(url, s_htmlBuf, HTML_BUF_SIZE);
  if (hn <= 0) { replyCmd("PUSHURL", false, "抓取失败，请确认设备在校园网内"); return; }

  char title[120] = {0};
  extractHtmlTitle(s_htmlBuf, title, sizeof(title));
  static char body[3072];
  extractArticleText(s_htmlBuf, body, sizeof(body) - 1);
  if (!body[0] || !title[0]) {
    replyCmd("PUSHURL", false, "页面没有正文，可能被转到校园网认证页");
    return;
  }

  NewsItem it;
  bool jw = isMainUrl(url);
  snprintf(it.siteId, sizeof(it.siteId), "%s", jw ? "main" : "manual");
  snprintf(it.siteName, sizeof(it.siteName), "%s", jw ? "教学管理" : "指定文章");
  snprintf(it.title, sizeof(it.title), "%s", title);
  it.date[0] = 0;
  struct tm t;
  schedLocalTime(&t);
  snprintf(it.date, sizeof(it.date), "%04d-%02d-%02d",
           t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
  strncpy(it.url, url, sizeof(it.url) - 1);
  it.url[sizeof(it.url) - 1] = 0;

  char text[900];
  snprintf(text, sizeof(text), "%s\n\n%s · %s\n\n%.500s\n\n原文：%s",
           title, it.siteName, it.date, body, url);
  PushResult q = pushText("[ESP32] 指定文章", text);
  bool mailOk = mailForItem(it);

  char msg[220];
  snprintf(msg, sizeof(msg), "QQ %s，邮件 %s%s",
           q.ok ? "成功" : "失败",
           mailOk ? "成功" : "失败",
           jw ? "（含附件）" : "");
  LOGI("指定文章完成：%s", msg);
  replyCmd("PUSHURL", q.ok || mailOk, msg);
}

static bool handleUrlCommand(const char* raw) {
  const char* p = raw;
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
  if (strncasecmp(p, "PUSHURL|", 8) == 0) p += 8;
  else if (strncasecmp(p, "URL|", 4) == 0) p += 4;
  else return false;
  while (*p == ' ' || *p == '\t') p++;

  char url[256];
  size_t n = 0;
  while (p[n] && p[n] != '\r' && p[n] != '\n' && n < sizeof(url) - 1) {
    url[n] = p[n];
    n++;
  }
  while (n > 0 && (url[n-1] == ' ' || url[n-1] == '\t')) n--;
  url[n] = 0;
  if (n < 10 || strncasecmp(url, "http", 4) != 0) {
    replyCmd("PUSHURL", false, "链接格式不对");
    return true;
  }
  if (g_mode == RUN_SLEEP) {
    replyCmd("PUSHURL", false, "休眠模式不抓取，请先切常驻");
    return true;
  }
  if (s_checkRunning) {
    replyCmd("PUSHURL", false, "正在检测公告，请稍后再试");
    return true;
  }
  pushUrlArticle(url);
  return true;
}

// 远程指令的执行回执：全部走 status topic（安卓 App），QQ 只留公告推送
// WAKE 模式的指令处理：EOPEN / EOFF / ETOG / SLEEP / WAKE / STATUS
static void onNtfyWake(const char* msg, const char* id) {
  (void)id;
  if (handleUrlCommand(msg)) return;
  char up[512];
  toUpperCopy(msg, up, sizeof(up));

  // 可选后缀 |Q0：App 里把某个按钮的 QQ 回执关掉了，这条就只走 App、不推 QQ
  s_qqReply = true;
  char* q0 = strstr(up, "|Q0");
  if (q0) { *q0 = 0; s_qqReply = false; }

  LOGI("WAKE 收到 NTFY：%s", up);

  // 结构化指令：定时 / 倒计时 / 间隔 / 立即检测 / 自检
  if (strncmp(up, "SCH|", 4) == 0)  { handleSchCmd(up); return; }
  if (strncmp(up, "TMR|", 4) == 0)  { handleTmrCmd(up); return; }
  if (strncmp(up, "INTERVAL|", 9) == 0) { handleIntervalCmd(up); return; }
  if (strcmp(up, "CHECK") == 0) {
    if (s_checkRunning) {
      replyCmd("CHECK", false, "正在检测中，请稍候");
    } else {
      replyCmd("CHECK", true, "开始检测公告");
      runCheck(true);
    }
    return;
  }
  if (strcmp(up, "SELFTEST") == 0) { runSelfTest(); return; }

  if (containsToken(up, "STATUS") || containsToken(up, "状态")) {
    ntfyStatus("state", runModeName(RUN_WAKE), "STATUS", true, plugStateName(), "当前状态");
    return;
  }

  // ETOG 走已实测验证的 toggle 帧（[2,0,0]）；EFLIP / FLIP 兼容旧写法
  if (containsToken(up, "ETOG") || containsToken(up, "EFLIP") || containsToken(up, "FLIP")) {
    bool ok = plugToggle();
    char r[80];
    snprintf(r, sizeof(r), ok ? "插座已翻转，当前 %s" : "插座翻转失败", plugStateName());
    pushStatusReply(RUN_WAKE, "ETOG", ok, r);
    return;
  }
  if (containsToken(up, "EOPEN")) {
    bool ok = plugOn();
    pushStatusReply(RUN_WAKE, "EOPEN", ok, ok ? "插座已开启" : "插座开启失败");
    return;
  }
  if (containsToken(up, "EOFF")) {
    bool ok = plugOff();
    pushStatusReply(RUN_WAKE, "EOFF", ok, ok ? "插座已关闭" : "插座关闭失败");
    return;
  }
  if (containsToken(up, "SLEEP")) {
    // 不重启：只把运行模式切到 SLEEP，随后 loop() 会进入深睡。
    // 复位/断电后仍会回到 WAKE。
    pushStatusReply(RUN_WAKE, "SLEEP", true, "将要进入 SLEEP");
    delay(300);
    plugRelease();                 // 关蓝牙
    struct tm tt;
    if (schedTimeValid()) {
      schedLocalTime(&tt);
      // 18:00 之后才切 SLEEP：当天的窗口视作已完成，避免立刻开窗
      if (runModeMinuteOfDay(tt) >= SLEEP_WINDOW_HOUR * 60 + SLEEP_WINDOW_MINUTE)
        s_rtcWindowDay = ymdOf(tt);
    }
    g_mode = RUN_SLEEP;
    runModeSetRuntime(RUN_SLEEP);
    s_ntfyCb = onNtfySleep;
    s_abortCheck = true;           // 若正在检测，尽快收尾
    return;
  }
  if (containsToken(up, "WAKE")) {
    pushStatusReply(RUN_WAKE, "WAKE", true, "当前已在 WAKE");
    return;
  }
  LOGW("WAKE 模式忽略未知指令：%s", up);
  pushStatusReply(RUN_WAKE, "-", false, "未知指令");
}

// SLEEP 模式的指令处理：
//   窗口内只认 WAKE / SLEEP，插座指令一律拒绝（蓝牙关闭，不控制插座）
static void onNtfySleep(const char* msg, const char* id) {
  (void)id;
  if (g_mode == RUN_WAKE) return;    // 已经切到 WAKE，忽略同一批里的后续消息
  if (strncasecmp(msg, "PUSHURL|", 8) == 0 || strncasecmp(msg, "URL|", 4) == 0) {
    pushStatusReply(RUN_SLEEP, "PUSHURL", false, "休眠模式不抓取，请先切常驻");
    return;
  }
  char up[512];
  toUpperCopy(msg, up, sizeof(up));
  LOGI("SLEEP 收到 NTFY：%s", up);

  // SLEEP 只保留公告推送：定时、检测、自检都不执行
  if (strncmp(up, "SCH|", 4) == 0 || strncmp(up, "TMR|", 4) == 0 ||
      strncmp(up, "INTERVAL|", 9) == 0 ||
      strcmp(up, "CHECK") == 0 || strcmp(up, "SELFTEST") == 0) {
    pushStatusReply(RUN_SLEEP, "SLEEP", false, "休眠模式不执行此操作，请先切常驻");
    return;
  }

  if (containsToken(up, "STATUS") || containsToken(up, "状态")) {
    ntfyStatus("state", runModeName(RUN_SLEEP), "STATUS", true, plugStateName(), "当前状态");
    return;
  }

  if (containsToken(up, "ETOG") || containsToken(up, "EFLIP") || containsToken(up, "FLIP") ||
      containsToken(up, "EOPEN") || containsToken(up, "EOFF")) {
    pushStatusReply(RUN_SLEEP, "PLUG", false, "SLEEP 模式不控制插座，请先切 WAKE");
    return;
  }
  if (containsToken(up, "WAKE")) {
    // 切到 WAKE：回应后由调用方回到 wakeSetup(false)
    pushStatusReply(RUN_SLEEP, "WAKE", true, "将要进入 WAKE");
    g_mode = RUN_WAKE;
    runModeSetRuntime(RUN_WAKE);
    s_ntfyCb = onNtfyWake;
    s_abortCheck = true;
    return;
  }
  if (containsToken(up, "SLEEP")) {
    pushStatusReply(RUN_SLEEP, "SLEEP", true, "已在 SLEEP");
    return;
  }
  LOGW("SLEEP 模式忽略未知指令：%s", up);
  pushStatusReply(RUN_SLEEP, "-", false, "未知指令");
}

// ---------------------------------------------------------------------------
// 联网辅助
// ---------------------------------------------------------------------------
static void ensureOnlineAndTime() {
  if (!wifiConnect()) {
    LOGW("WiFi 连接失败");
    return;
  }
  campusEnsureOnline();
  schedSyncTime();
}

// ---------------------------------------------------------------------------
// WAKE 模式
// ---------------------------------------------------------------------------
static unsigned long s_lastKeepAlive = 0;
static unsigned long s_lastNtp = 0;
static uint16_t      s_ntfyErrCount = 0;

// 是否到扫描点：按「上次检测时间 + 可配置间隔」判断，不再死绑 :00/:30
//   boot=true  ：上电/切换模式后的首次判断
//   boot=false ：主循环里的持续判断，到点扫一次，lastCheckEpoch 会刷新
static bool wakeScanDue(bool boot) {
  if (!schedTimeValid()) return false;
  struct tm t;
  schedLocalTime(&t);
  if (!runModeInScanWindow(t)) return false;

  time_t now = time(nullptr);
  uint32_t last = g_store.lastCheckEpoch();
  uint32_t since = (last > 1700000000 && (uint32_t)now >= last)
                     ? ((uint32_t)now - last) : 0xFFFFFFFFUL;

  uint32_t need = (uint32_t)plugTimerIntervalMin() * 60u;
  if (since < need) {
    if (boot) {
      LOGI("WAKE：距上次检测 %u 分钟（间隔 %u），本轮不扫描",
           since == 0xFFFFFFFFUL ? 0 : (unsigned)(since / 60),
           (unsigned)plugTimerIntervalMin());
    }
    return false;
  }

  if (boot) LOGI("WAKE：上电/切换后的首次扫描（上次距今 %u 分钟）",
                 since == 0xFFFFFFFFUL ? 9999 : (unsigned)(since / 60));
  else     LOGI("WAKE：到达扫描点（上次距今 %u 分钟，间隔 %u）",
                 since == 0xFFFFFFFFUL ? 9999 : (unsigned)(since / 60),
                 (unsigned)plugTimerIntervalMin());
  return true;
}

static void wakeSetup(bool boot) {
  LOGI("======================================================");
  LOGI("  WAKE 模式：常在线 / 9:00-21:00 按间隔检测 / 实时 NTFY");
  LOGI("======================================================");

  s_ntfyCb = onNtfyWake;
  s_abortCheck = false;

  ensureOnlineAndTime();
  s_lastNtp = millis();

  // 能联网进 WAKE 就算设备活着：清掉连续启动计数，
  // 免得反复烧录/复位被误判成 boot loop 进安全模式
  if (wifiIsConnected()) g_store.resetBootCount();

  ntfyBegin();
  mqttBegin();
  mqttSetCallback(s_ntfyCb);

#if ENABLE_PLUG
  // 只有冷启动/复位才自动开插座；运行中从 SLEEP 切回来不改插座状态
  if (boot) {
    plugInit();
    plugBootOn();
    LOGI("插座默认开启完成后空闲堆：%u 字节（最小 %u）",
         (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap());
  }
#endif

  if (wakeScanDue(true)) runCheck(false);
  if (g_mode != RUN_WAKE) return;

  s_lastNtfyPoll = s_lastKeepAlive = millis();
  ledSet(0, 10, 0);

  mqttPump();       // 先建立长连接，再说"已上线"，否则首条回执会丢
  ntfyStatus("state", runModeName(RUN_WAKE), boot ? "BOOT" : "WAKE",
             true, plugStateName(),
             boot ? "已上电进入 WAKE" : "已切换为 WAKE");
}

static void wakeLoop() {
  wdtFeed();
  ntfyStatusFlush(false);
  ntfyPump();                       // MQTT 长连接：维持 + 收指令（200ms 一次）
  plugTimerTick(g_mode == RUN_WAKE);

  // 1) 校园网保活
  if (millis() - s_lastKeepAlive > (unsigned long)WAKE_KEEPALIVE_SEC * 1000UL) {
    s_lastKeepAlive = millis();
    if (!wifiIsConnected()) {
      LOGW("WiFi 掉线，重连…");
      ensureOnlineAndTime();
      s_lastNtp = millis();
    } else {
      campusEnsureOnline();
    }
  }

  // 2) 对时：时间未知时每 60 秒重试；已知时每 6 小时校准一次
  if (!schedTimeValid()) {
    if (wifiIsConnected() && millis() - s_lastNtp > 60000UL) {
      s_lastNtp = millis();
      campusEnsureOnline();
      if (schedSyncTime()) LOGI("WAKE：时间已同步");
    }
  } else if (millis() - s_lastNtp > WAKE_NTP_RESYNC_SEC * 1000UL) {
    s_lastNtp = millis();
    if (wifiIsConnected()) {
      campusEnsureOnline();
      schedSyncTime();
    }
  }

  // 3) 指令接收：ntfyPump() 已经兼顾 MQTT 长连接与 ntfy 回落

  // 收到 SLEEP 指令后 g_mode 已变为 SLEEP，立刻退出 WAKE 循环，
  // 交给 loop() 调 sleepCycleOnce() 进入深睡；不再做本轮扫描。
  if (g_mode != RUN_WAKE) return;

  // 4) 30 分钟公告扫描
  if (wakeScanDue(false)) runCheck(false);

  delay(WAKE_LOOP_DELAY_MS);
}

// ---------------------------------------------------------------------------
// SLEEP 模式：每天只有一个 18:00 窗口
//   平时深睡（不联网、不收 NTFY、蓝牙关闭、无任何反应）
//   18:00 醒来：联网 → 收 NTFY → 公告检测 + 推送（期间每 5 秒穿插收 NTFY）
//   → 窗口至少保持 5 分钟（检测更久则推送完成即关窗）→ 睡到次日 18:00
// ---------------------------------------------------------------------------
static void sleepCycleOnce() {
  schedInitTZ();
  s_ntfyCb = onNtfySleep;
  s_abortCheck = false;

  // 时间未知：先联网对时（RTC 时间丢失时才会走到）
  if (!schedTimeValid()) {
    LOGI("SLEEP：时间未知，先联网对时");
    ensureOnlineAndTime();
    if (!schedTimeValid()) {
      LOGW("对时失败，%u 分钟后重试", FALLBACK_POLL_MIN);
      schedDeepSleep((uint32_t)FALLBACK_POLL_MIN * 60);
      return;
    }
  }

  struct tm t;
  schedLocalTime(&t);
  uint32_t today = ymdOf(t);
  int winMin = SLEEP_WINDOW_HOUR * 60 + SLEEP_WINDOW_MINUTE;
  int curMin = runModeMinuteOfDay(t);

  // 不在窗口内（或今天的窗口已经做完）→ 深睡到下一个窗口
  bool windowActive = (curMin >= winMin) &&
                      (t.tm_hour < SLEEP_WINDOW_LATEST_HOUR) &&
                      (s_rtcWindowDay != today);

  if (!windowActive) {
    uint32_t sec = runModeSecsToDailyWindow(t, SLEEP_WINDOW_HOUR, SLEEP_WINDOW_MINUTE);
    if (sec > (uint32_t)SLEEP_WINDOW_PREWAKE_SEC) sec -= SLEEP_WINDOW_PREWAKE_SEC;
    if (sec < 20) sec = 20;
    g_store.resetBootCount();
    ledSet(0, 0, 0);
    LOGI("SLEEP：深睡到下一次 %02d:%02d 窗口（%u 秒，约 %u 分钟）",
         SLEEP_WINDOW_HOUR, SLEEP_WINDOW_MINUTE, sec, (unsigned)(sec / 60));
    schedDeepSleep(sec);
    return;
  }

  LOGI("SLEEP：进入 %02d:%02d 公告窗口（%04d-%02d-%02d %02d:%02d）",
       SLEEP_WINDOW_HOUR, SLEEP_WINDOW_MINUTE,
       t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min);

  // 1) 联网（失败 5 分钟后重试，仍在窗口内就继续补做）
  if (!wifiConnect()) {
    LOGW("SLEEP：WiFi 连接失败，5 分钟后重试");
    schedDeepSleep(300);
    return;
  }
  campusEnsureOnline();
  schedSyncTime();
  ntfyBegin();
  mqttBegin();
  s_lastNtfyPoll = millis();

  // 2) 先收一轮指令（WAKE 指令可以在检测前就切走）
  mqttPump();
  ntfyPoll(onNtfySleep);        // MQTT 模式下为空操作，保留兼容
  if (g_mode == RUN_WAKE) { wakeSetup(false); return; }

  // 3) 公告检测 + 推送（runCheck 内部每 5 秒穿插收 NTFY）
  runCheck(false);
  if (g_mode == RUN_WAKE) { wakeSetup(false); return; }

  // 4) 动态窗口：检测+推送不足 5 分钟时继续守着（收 NTFY），到 18:05 再关；
  //    检测+推送超过 5 分钟则推送完成即关窗（本循环立即退出）。
  while (true) {
    schedLocalTime(&t);
    int sod = t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec;
    if (sod - winMin * 60 >= SLEEP_WINDOW_MIN_KEEP_SEC) break;
    ntfyPump();
    ntfyStatusFlush(false);
    if (g_mode == RUN_WAKE) { wakeSetup(false); return; }
    wdtFeed();
    delay(2000);
  }

  // 5) 关窗前最后收一次（覆盖窗口最后几秒来的指令）
  ntfyPump();
  ntfyStatusFlush(true);
  if (g_mode == RUN_WAKE) { wakeSetup(false); return; }

  // 6) 标记今天完成，睡到明天 18:00
  s_rtcWindowDay = today;
  schedLocalTime(&t);
  uint32_t sec = runModeSecsToDailyWindow(t, SLEEP_WINDOW_HOUR, SLEEP_WINDOW_MINUTE);
  if (sec > (uint32_t)SLEEP_WINDOW_PREWAKE_SEC) sec -= SLEEP_WINDOW_PREWAKE_SEC;
  if (sec < 20) sec = 20;
  g_store.resetBootCount();
  ledSet(0, 0, 0);
  LOGI("SLEEP：窗口结束，睡到明天 %02d:%02d 窗口（%u 秒）",
       SLEEP_WINDOW_HOUR, SLEEP_WINDOW_MINUTE, sec);
  schedDeepSleep(sec);
}

// ---------------------------------------------------------------------------
// 串口 CLI（调试/运维）
// ---------------------------------------------------------------------------
static bool cliHandle(const String& cmd) {
  if (cmd == "ping")   { Serial.println("PONG"); return true; }
  if (cmd == "status") {
    Serial.printf("模式：%s（本次运行；复位后回 WAKE）\r\n", runModeName(g_mode));
    schedDumpStatus();
    plugDumpState();
    Serial.printf("定时：%d 组，检测间隔 %u 分钟\r\n",
                  plugTimerCount(), (unsigned)plugTimerIntervalMin());
    Serial.printf("NTFY：%s/%s  最近错误：%s\r\n",
                  NTFY_SERVER_HOST, NTFY_TOPIC,
                  ntfyLastError()[0] ? ntfyLastError() : "无");
    Serial.printf("今日标记：lastPushDay=%lu schedDay=%lu\r\n",
                  (unsigned long)g_store.lastPushDay(),
                  (unsigned long)g_store.schedDay());
    Serial.printf("空闲堆：%u 字节（最小曾到 %u）\r\n",
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap());
    return true;
  }
  if (cmd == "wifi")   { Serial.println(wifiConnect() ? "WIFI OK" : "WIFI FAIL"); return true; }
  if (cmd == "auth")   { Serial.println(campusEnsureOnline() ? "AUTH OK（已在线）" : "AUTH FAIL（未在线）"); return true; }
  if (cmd == "sync") {
    if (!wifiConnect()) { Serial.println("WIFI FAIL"); return true; }
    schedSyncTime();
    time_t n = time(nullptr);
    struct tm tmv;
    localtime_r(&n, &tmv);
    char tbuf[32];
    strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M:%S", &tmv);
    Serial.printf("TIME %s%s\r\n", tbuf, schedTimeValid() ? "" : "（未同步）");
    return true;
  }
  if (cmd == "check") {
    Serial.println("执行完整检测…");
    if (!wifiConnect()) { Serial.println("WIFI FAIL，中止"); return true; }
    campusEnsureOnline();
    schedSyncTime();
    runCheck(true);
    return true;
  }
  if (cmd == "push") {
    if (!wifiConnect()) { Serial.println("WIFI FAIL"); return true; }
    PushResult pr = pushTest();
    Serial.printf("PUSH %s（%s）\r\n", pr.ok ? "OK" : "FAIL", pr.detail);
    return true;
  }
  if (cmd == "flip" || cmd == "eflip" || cmd == "etog") {
    bool ok = plugToggle();
    Serial.printf("PLUG ETOG %s（%s，当前 %s）\r\n", ok ? "OK" : "FAIL",
                  plugLastError(), plugStateName());
    return true;
  }
  if (cmd == "on") {
    bool ok = plugOn();
    Serial.printf("PLUG ON %s（%s）\r\n", ok ? "OK" : "FAIL", plugLastError());
    return true;
  }
  if (cmd == "off") {
    bool ok = plugOff();
    Serial.printf("PLUG OFF %s（%s）\r\n", ok ? "OK" : "FAIL", plugLastError());
    return true;
  }
  if (cmd == "toggle") {
    bool ok = plugToggle();
    Serial.printf("PLUG TOGGLE %s（%s）\r\n", ok ? "OK" : "FAIL", plugLastError());
    return true;
  }
  if (cmd == "stat") {
    if (!wifiConnect()) { Serial.println("WIFI FAIL"); return true; }
    ntfyStatus("state", runModeName(g_mode), "CLI", true, plugStateName(), "串口查询");
    Serial.println("STATUS 已发布到 status topic");
    return true;
  }
  if (cmd == "sched") {
    Serial.println(plugTimerStatusJson());
    return true;
  }
  if (cmd == "selftest") {
    Serial.println("执行自检（会联网并发送 QQ 通知）…");
    runSelfTest();
    return true;
  }
  if (cmd == "ntfy") {
    if (!wifiConnect()) { Serial.println("WIFI FAIL"); return true; }
    campusEnsureOnline();
    ntfyBegin();
    int n = ntfyPoll(g_mode == RUN_WAKE ? onNtfyWake : onNtfySleep);
    if (n < 0) Serial.printf("NTFY FAIL：%s\r\n", ntfyLastError());
    else       Serial.printf("NTFY %d 条\r\n", n);
    return true;
  }
  if (cmd == "wake") {
    Serial.println("切换到 WAKE 模式（本次运行；复位后本来就是 WAKE）…");
    g_mode = RUN_WAKE;
    runModeSetRuntime(RUN_WAKE);
    return false;      // 退出 CLI，setup/loop 按 WAKE 继续
  }
  if (cmd == "sleep") {
    Serial.println("切换到 SLEEP 模式（本次运行，复位后回 WAKE）…");
    g_mode = RUN_SLEEP;
    runModeSetRuntime(RUN_SLEEP);
    return false;      // 退出 CLI，交给 sleepCycleOnce() 深睡
  }

  if (cmd.startsWith("dumpbody ")) {
    String u = cmd.substring(9);
    u.trim();
    if (u.length() < 12) { Serial.println("用法：dumpbody <公告URL>"); return true; }
    if (!wifiConnect()) { Serial.println("WIFI FAIL"); return true; }
    campusEnsureOnline();
    if (fetchPage(u.c_str(), s_htmlBuf, HTML_BUF_SIZE) <= 0) {
      Serial.println("FETCH FAIL");
      return true;
    }
    static char b[12288];
    b[0] = 0;
    extractArticleText(s_htmlBuf, b, sizeof(b) - 1);
    size_t n = strlen(b);
    Serial.printf("BODY %u 字节\r\n", (unsigned)n);
    for (size_t i = 0; i < n && i < 500; i++) Serial.write((uint8_t)b[i]);
    Serial.println("\r\n---- 结束 ----");
    return true;
  }
  if (cmd.startsWith("mailurl ")) {
    String u = cmd.substring(8);
    u.trim();
    if (u.length() < 12 || !u.startsWith("http")) {
      Serial.println("用法：mailurl <公告详情页 URL>");
      return true;
    }
    if (!wifiConnect()) { Serial.println("WIFI FAIL"); return true; }
    campusEnsureOnline();
    NewsItem it;
    strncpy(it.url, u.c_str(), sizeof(it.url) - 1);
    bool jw = isMainUrl(u.c_str());
    strncpy(it.siteId, jw ? "main" : "manual", sizeof(it.siteId) - 1);
    strncpy(it.siteName, jw ? "教学管理" : "手动补发", sizeof(it.siteName) - 1);
    if (fetchPage(it.url, s_htmlBuf, HTML_BUF_SIZE) > 0) {
      const char* t = strstr(s_htmlBuf, "<title>");
      if (t) {
        t += 7;
        const char* e = strstr(t, "</title>");
        if (e && e > t) {
          size_t n = (size_t)(e - t);
          if (n > sizeof(it.title) - 1) n = sizeof(it.title) - 1;
          memcpy(it.title, t, n);
          it.title[n] = 0;
          char* cut = strstr(it.title, "-示例大学");
          if (cut) *cut = 0;
          cut = strchr(it.title, '_');
          if (cut) *cut = 0;
        }
      }
    }
    if (!it.title[0]) snprintf(it.title, sizeof(it.title), "手动补发公告");
    time_t nowT = time(nullptr);
    struct tm tv;
    localtime_r(&nowT, &tv);
    snprintf(it.date, sizeof(it.date), "%04d-%02d-%02d",
             tv.tm_year + 1900, tv.tm_mon + 1, tv.tm_mday);
    Serial.printf("补发邮件：%s\r\n", it.title);
    bool ok = mailForItem(it);
    Serial.printf("MAILURL %s\r\n", ok ? "OK" : "FAIL");
    return true;
  }
  if (cmd == "mail") {
    if (!wifiConnect()) { Serial.println("WIFI FAIL"); return true; }
    campusEnsureOnline();
    MailResult mr = mailSelfTest();
    Serial.printf("MAIL %s（%s）\r\n", mr.ok ? "OK" : "FAIL", mr.detail);
    return true;
  }
  if (cmd == "att") {
    if (!wifiConnect()) { Serial.println("WIFI FAIL"); return true; }
    campusEnsureOnline();
    char code[8] = {0};
    if (!attCaptchaSelfTest(code)) {
      Serial.println("CAPTCHA FAIL（验证码识别失败）");
      return true;
    }
    Serial.printf("CAPTCHA OK：%s\r\n", code);
    const char* u = "https://main.campus.edu.cn/info/1000/1000.htm";
    int hn = fetchPage(u, s_htmlBuf, HTML_BUF_SIZE);
    if (hn <= 0) { Serial.println("DETAIL FAIL"); return true; }
    AttLink a[4];
    int na = attExtract(s_htmlBuf, u, a, 4);
    Serial.printf("附件 %d 个\r\n", na);
    if (na == 0) return true;
    AttStream st;
    char why[160] = {0};
    if (!attOpen(a[0].url, u, &st, why, sizeof(why))) {
      Serial.printf("ATT OPEN FAIL：%s\r\n", why);
      return true;
    }
    MailAttachment ma;
    ma.name = a[0].name;
    ma.mime = attGuessMime(a[0].name);
    ma.len  = (st.contentLen > 0) ? (size_t)st.contentLen : 0;
    ma.fn = attRead; ma.ctx = &st;
    MailResult mr = mailSend("[自检] 附件链路", "这是一封附件链路自检邮件。", &ma, 1);
    bool complete = (st.contentLen <= 0) || (st.got >= (size_t)st.contentLen);
    if (mr.ok && !complete) {
      Serial.printf("ATT MAIL FAIL（附件截断 %u/%ld 字节）\r\n",
                    (unsigned)st.got, st.contentLen);
    } else {
      Serial.printf("ATT MAIL %s（%s）\r\n", mr.ok ? "OK" : "FAIL", mr.detail);
    }
    attClose(&st);
    return true;
  }
  if (cmd == "wx") {
    if (!wifiConnect()) { Serial.println("WIFI FAIL"); return true; }
    String m;
    bool ok = weixinTest(m);
    Serial.printf("WX %s（%s）\r\n", ok ? "OK" : "FAIL", m.c_str());
    return true;
  }
  if (cmd.startsWith("attbig ")) {
    String u = cmd.substring(7);
    u.trim();
    if (!u.length()) { Serial.println("用法：attbig <url>"); return true; }
    if (!wifiConnect()) { Serial.println("WIFI FAIL"); return true; }
    campusEnsureOnline();
    AttStream st;
    char why[160] = {0};
    uint32_t t0 = millis();
    if (!attOpen(u.c_str(), nullptr, &st, why, sizeof(why))) {
      Serial.printf("ATT OPEN FAIL：%s\n", why);
      return true;
    }
    Serial.printf("附件已打开：%s，声明 %ld 字节（耗时 %u ms）\n",
                  st.contentType, st.contentLen, (unsigned)(millis() - t0));
    MailAttachment ma;
    ma.name = "bigtest.bin";
    ma.mime = "application/octet-stream";
    ma.len  = (st.contentLen > 0) ? (size_t)st.contentLen : 0;
    ma.fn = attRead; ma.ctx = &st;
    MailResult mr = mailSend("[自检] 大附件链路", "大附件链路测试。", &ma, 1);
    bool complete = (st.contentLen <= 0) || (st.got >= (size_t)st.contentLen);
    Serial.printf("BIG ATT %s：实收 %u / %ld 字节（%s）\n",
                  mr.ok ? "OK" : "FAIL", (unsigned)st.got, st.contentLen,
                  complete ? "完整" : "截断！");
    attClose(&st);
    return true;
  }
  if (cmd == "hb") {
    if (!wifiConnect()) { Serial.println("WIFI FAIL"); return true; }
    campusEnsureOnline();
    time_t n = time(nullptr);
    struct tm tmv;
    localtime_r(&n, &tmv);
    char tbuf[24];
    strftime(tbuf, sizeof(tbuf), "%m-%d %H:%M", &tmv);
    char hb[300];
    snprintf(hb, sizeof(hb),
             "手动心跳（串口触发，%s）\n· 模式：%s\n· 累计推送失败：%u 次\n· 启动计数：%u",
             tbuf, runModeName(g_mode),
             (unsigned)g_store.pushFails(), (unsigned)g_store.bootCount());
    PushResult hr = pushHeartbeat(hb);
    Serial.printf("HB %s（%s）\r\n", hr.ok ? "OK" : "FAIL", hr.detail);
    return true;
  }
  if (cmd == "reset") {
    Serial.println("清空 NVS 并重启…");
    g_store.wipeAll();
    delay(300);
    esp_restart();
    return true;
  }
  if (cmd == "clearday") {
    g_store.setLastPushDay(0);
    g_store.setSchedDay(0);
    Serial.println("已清除 lastPushDay / schedDay");
    return true;
  }
  if (cmd == "mailq") {
    uint8_t n = g_store.mailqCount();
    Serial.printf("MAILQ %u 条\r\n", n);
    for (uint8_t i = 0; i < n; i++) {
      NewsItem it;
      if (g_store.mailqGet(i, it))
        Serial.printf("  [%u] %s | %s\r\n", i, it.siteName, it.title);
    }
    return true;
  }
  if (cmd == "mailq flush") {
    if (!wifiConnect()) { Serial.println("WIFI FAIL"); return true; }
    campusEnsureOnline();
    uint8_t done = retryMailQueue();
    Serial.printf("MAILQ FLUSH 完成 %u 条，剩余 %u 条\r\n",
                  done, g_store.mailqCount());
    return true;
  }
  if (cmd == "mailq clear") {
    g_store.mailqClear();
    Serial.println("MAILQ 已清空");
    return true;
  }
  if (cmd == "bye") { Serial.println("退出交互，继续正常流程"); return false; }
  Serial.println("未知命令。可用：ping status stat sched selftest wifi auth sync check push on off etog toggle ntfy wake sleep mail att wx hb mailq reset clearday bye");
  return true;
}

static void cliLoop() {
  String line;
  uint32_t lastInput = millis();
  Serial.print("> ");
  while (true) {
    while (Serial.available()) {
      char c = (char)Serial.read();
      if (c == '\r' || c == '\n') {
        if (line.length()) {
          line.trim();
          if (!cliHandle(line)) return;
          Serial.print("> ");
        }
        line = "";
        lastInput = millis();
      } else if (c >= 32) {
        line += c;
        lastInput = millis();
      }
    }
    if (millis() - lastInput > 600000UL) {
      Serial.println("交互超时，继续正常流程");
      return;
    }
    wdtFeed();
    delay(20);
  }
}

static void cliWaitAndMaybeEnter(uint32_t waitMs) {
  Serial.println();
  Serial.println(">>> 3 秒内从串口发送任意字符可进入手动测试模式 <<<");
  uint32_t t0 = millis();
  while (millis() - t0 < waitMs) {
    if (Serial.available()) {
      while (Serial.available()) Serial.read();
      Serial.println("已进入串口手动测试模式");
      Serial.println("命令：ping status stat sched selftest wifi auth sync check push on off etog toggle ntfy wake sleep bye");
      cliLoop();
      return;
    }
    delay(20);
  }
}

// ---------------------------------------------------------------------------
// 自检 / 按键 / 安全模式
// ---------------------------------------------------------------------------
static bool configLooksValid() {
  bool ok = true;
  if (strstr(CAMPUS_USERNAME, "PUT_") || strstr(CAMPUS_PASSWORD, "PUT_")) {
    LOGE("config.h 里的校园网账号还是占位符");
    ok = false;
  }
  if (strstr(WIFI_SSID, "PUT_") || strstr(WIFI_PASS, "PUT_")) {
    LOGE("config.h 里的 WiFi 还是占位符");
    ok = false;
  }
  if (strstr(QMSG_URL, "PUT_YOUR")) {
    LOGW("Qmsg 地址还是占位符，推送将不可用");
  }
  return ok;
}

static bool checkBootKeyReset() {
  pinMode(PIN_BOOT_BUTTON, INPUT_PULLUP);
  if (digitalRead(PIN_BOOT_BUTTON) != LOW) return false;
  LOGW("检测到 BOOT 键按下，持续 3 秒将清空 NVS 并重启…");
  uint32_t t0 = millis();
  while (digitalRead(PIN_BOOT_BUTTON) == LOW) {
    if (millis() - t0 > 3000) {
      LOGE("执行重置：清空 NVS");
      g_store.wipeAll();
      delay(300);
      esp_restart();
    }
    delay(50);
  }
  LOGI("BOOT 键已松开，忽略重置");
  return false;
}

static void enterSafeMode(esp_sleep_wakeup_cause_t cause) {
  ledSet(40, 0, 0);
  LOGW("================ 安全模式 ================");
  LOGW("连续启动 %u 次超过阈值 %u，停止自动重试", g_store.bootCount(), BOOTLOOP_LIMIT);

#if ALERT_ON_FAILURE
  if (wifiConnect()) {
    campusEnsureOnline();
    schedSyncTime();
    char msg[360];
    snprintf(msg, sizeof(msg),
             "[ESP32] 设备异常告警\n"
             "· 已连续启动 %u 次，未能完成一轮检测\n"
             "· 唤醒原因：%s\n"
             "· 将休眠 %u 分钟后再次尝试",
             (unsigned)g_store.bootCount(),
             (cause == ESP_SLEEP_WAKEUP_UNDEFINED) ? "上电或复位" : "定时唤醒",
             (unsigned)SAFE_MODE_SLEEP_MIN);
    PushResult r = pushHeartbeat(msg);
    LOGI("安全模式告警：%s（%s）", r.ok ? "已发出" : "发送失败", r.detail);
  } else {
    LOGE("安全模式下 WiFi 仍连不上，告警发不出去");
  }
#endif

  g_store.resetBootCount();
  LOGI("休眠 %u 分钟后重新尝试", SAFE_MODE_SLEEP_MIN);
  schedDeepSleep((uint32_t)SAFE_MODE_SLEEP_MIN * 60);
}

// ---------------------------------------------------------------------------
// setup / loop
// ---------------------------------------------------------------------------
void setup() {
  Serial.begin(SERIAL_BAUD);
  delay(200);
  Serial.println();
  Serial.println("======================================================");
  Serial.println("  终极 ESP32：公告检测 + 校园网 + 智能插座 + NTFY");
  Serial.println("  ESP32-S3-N16R8 / Arduino-ESP32");
  Serial.println("======================================================");
  logInit();
  wdtInit();

  esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
  const char* causeStr = "上电/复位";
  switch (cause) {
    case ESP_SLEEP_WAKEUP_TIMER:  causeStr = "定时器唤醒（深睡结束）"; break;
    case ESP_SLEEP_WAKEUP_EXT0:
    case ESP_SLEEP_WAKEUP_EXT1:   causeStr = "外部 RTC 唤醒"; break;
    case ESP_SLEEP_WAKEUP_TOUCHPAD: causeStr = "触摸唤醒"; break;
    case ESP_SLEEP_WAKEUP_UNDEFINED: causeStr = "上电/复位"; break;
    default: causeStr = "其他唤醒"; break;
  }
  LOGI("唤醒原因：%s", causeStr);

  schedRestoreClockAfterSleep(cause);

  if (!psramFound()) {
    LOGE("未检测到 PSRAM！请确认 PSRAM 设为 OPI PSRAM");
  } else {
    LOGI("PSRAM 可用：%u 字节", (unsigned)ESP.getPsramSize());
  }
  LOGI("Flash：%u 字节；可用堆：%u 字节",
       (unsigned)ESP.getFlashChipSize(), (unsigned)ESP.getFreeHeap());

  s_htmlBuf = (char*)ps_malloc(HTML_BUF_SIZE);
  if (!s_htmlBuf) s_htmlBuf = (char*)malloc(HTML_BUF_SIZE);
  s_items = (NewsItem*)ps_malloc(sizeof(NewsItem) * ITEMS_CAP);
  if (!s_items) s_items = (NewsItem*)malloc(sizeof(NewsItem) * ITEMS_CAP);
  if (!s_htmlBuf || !s_items) {
    LOGE("缓冲区分配失败！HTML=%p items=%p，10 分钟后重试", s_htmlBuf, s_items);
    schedDeepSleep(600);
    return;
  }

  g_store.begin();
  if (cause == ESP_SLEEP_WAKEUP_UNDEFINED) g_store.incBootCount();
  LOGI("这是第 %u 次连续启动（上电计数）", g_store.bootCount());

  plugStateInit();   // 深睡唤醒后 RAM 里的插座状态会丢，从 NVS 恢复
  plugTimerBegin();  // 定时组 / 检测间隔 / 倒计时 从 NVS 恢复

  ledSet(0, 0, 20);
  checkBootKeyReset();

  // 模式：冷启动/复位 → WAKE；深睡定时唤醒 → 保持 RTC 里的模式（SLEEP 才能续睡）
  g_mode = runModeBoot(cause == ESP_SLEEP_WAKEUP_TIMER);
  LOGI("当前模式：%s", runModeName(g_mode));

  // 冷启动/复位时清空 NTFY 游标，避免把断电前的旧指令再执行一遍；
  // 深睡定时唤醒保留 RTC 游标，补拉睡眠期间收到的指令。
  if (cause != ESP_SLEEP_WAKEUP_TIMER) ntfyResetCursor();

  // boot loop 保护放在模式判定之后：调试期间频繁烧录/复位不会误进安全模式
  if (g_store.bootCount() > BOOTLOOP_LIMIT) {
    LOGW("连续启动 %u 次仍未完成检测，判定为异常启动循环", g_store.bootCount());
    enterSafeMode(cause);
    return;
  }

  // 只有上电/复位才给 3 秒串口窗口；深睡分段唤醒不等待，
  // 否则每晚几十次唤醒每次都白等 3 秒，时钟会越漂越多。
  if (cause != ESP_SLEEP_WAKEUP_TIMER) cliWaitAndMaybeEnter(3000);

  if (!configLooksValid()) {
    LOGE("配置不完整，30 分钟后再试");
    schedDumpStatus();
    schedDeepSleep(1800);
    return;
  }

#if DEBUG_FORCE_RUN
  LOGW("DEBUG_FORCE_RUN=1：立即执行一次完整检测");
  ensureOnlineAndTime();
  schedDumpStatus();
  runCheck(false);
  LOGW("调试模式：检测完成，10 分钟后重复");
  schedDeepSleep(600);
  return;
#endif

  if (g_mode == RUN_WAKE) {
    wakeSetup(true);
  } else {
    sleepCycleOnce();
  }
}

void loop() {
  if (g_mode == RUN_WAKE) {
    wakeLoop();
  } else {
    // WAKE 模式下收到 SLEEP 指令后走到这里：直接进入 SLEEP 的分段深睡。
    // sleepCycleOnce 正常不会返回（内部 esp_deep_sleep_start）。
    sleepCycleOnce();
    delay(1000);
  }
}
