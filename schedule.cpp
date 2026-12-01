/*
 * schedule.cpp — 时间策略与深度睡眠实现（定点唤醒模式）
 * （文件名用 schedule 而非 sched，避免与 ESP-IDF/POSIX 系统头 sched.h 冲突）
 */
#include "schedule.h"
#include "config.h"
#include "log.h"
#include "storage.h"
#include "campusnet.h"
#include <WiFi.h>
#include <time.h>
#include <sys/time.h>
#include <esp_sleep.h>
#if ENABLE_EXT_RTC
#include <Wire.h>
#endif

// UTC+8 偏移（秒）
#define TZ_OFFSET_SEC   (8 * 3600)

static const char* TZ_STR = "CST-8";   // POSIX TZ：CST 为 +8

// ---------------------------------------------------------------------------
// 时间基础
// ---------------------------------------------------------------------------
bool schedSyncTime() {
  LOGI("NTP 对时…");
  configTzTime(TZ_STR, "ntp.aliyun.com", "cn.pool.ntp.org", "pool.ntp.org");
  uint32_t t0 = millis();
  while ((millis() - t0) < 12000) {
    time_t now = time(nullptr);
    if (now > 1700000000) {          // 已拿到真实时间（> 2023-11）
      struct tm tmv;
      localtime_r(&now, &tmv);
      LOGI("对时成功：%04d-%02d-%02d %02d:%02d:%02d",
           tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
           tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
      return true;
    }
    delay(200);
  }
  LOGW("NTP 对时超时，沿用 RTC 内部计时");
  return false;
}

bool schedTimeValid() {
  return time(nullptr) > 1700000000;
}

void schedLocalTime(struct tm* out) {
  time_t now = time(nullptr);
  localtime_r(&now, out);
}

// ---------------------------------------------------------------------------
// 判定
// ---------------------------------------------------------------------------
// 返回「年内第几天」的压缩戳：year*1000 + 年内天数（1~366）
static uint16_t dayStampOf(const struct tm& t) {
  return (uint16_t)(((t.tm_year + 1900) % 100) * 1000 + t.tm_yday + 1);
}

WakeAction schedDecide(uint32_t nowEpoch, uint32_t* sleepSecondsOut) {
  struct tm t;
  time_t e = (time_t)nowEpoch;
  localtime_r(&e, &t);

  uint16_t today = dayStampOf(t);
  uint8_t  checks = g_store.dayChecks();

  // 跨天重置
  if (g_store.dayStamp() != today) {
    LOGI("跨天（%u -> %u），当天检测次数清零", g_store.dayStamp(), today);
    g_store.setDayStamp(today);
    g_store.setDayChecks(0);
    checks = 0;
  }

  // 时间不可信（首次上电且尚未 NTP 成功）：无法判断是否到了唤醒点，
  // 退化为固定时长兜底轮询，等连上 NTP 后再恢复定点策略。
  if (!schedTimeValid()) {
    if (sleepSecondsOut) *sleepSecondsOut = (uint32_t)FALLBACK_POLL_MIN * 60;
    LOGI("判定：时间未同步，%u 分钟后兜底重试", FALLBACK_POLL_MIN);
    return ACT_SLEEP_NOW;
  }

  // 安全阀：当天检测次数用尽则直接睡到下一个唤醒点
  if (MAX_CHECKS_PER_DAY > 0 && checks >= MAX_CHECKS_PER_DAY) {
    uint32_t sec = secondsUntilNextWindow(t);
    if (sleepSecondsOut) *sleepSecondsOut = sec;
    LOGI("判定：今日检测次数已达上限（%u/%u），睡到下一个唤醒点",
         checks, MAX_CHECKS_PER_DAY);
    return ACT_SLEEP_NOW;
  }

  // 定点唤醒模式：只要被唤醒就是该检测（唤醒时刻由本人排定）。
  LOGI("判定：定时唤醒点（%02d:%02d）→ 执行检测（今日第 %u 次）",
       t.tm_hour, t.tm_min, checks + 1);
  return ACT_CHECK;
}

// 距离今天某个整点还有多少秒（已经过了则返回 0）
uint32_t secondsUntilHour(const struct tm& t, int hour) {
  int cur = t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec;
  int target = hour * 3600;
  if (target <= cur) return 0;
  return (uint32_t)(target - cur);
}

// 距离「下一个唤醒时刻」还有多少秒（跨天自动寻址到明天第一个唤醒点）
uint32_t secondsUntilNextWindow(const struct tm& t) {
  int cur = t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec;
  // 今天剩下的唤醒点里找最近的
  for (uint8_t i = 0; i < WAKE_MIN_COUNT; i++) {
    int target = (int)WAKE_MINUTES[i] * 60;
    if (target > cur) return (uint32_t)(target - cur);
  }
  // 今天都过了 → 到明天第一个唤醒点
  int first = (int)WAKE_MINUTES[0] * 60;
  return (uint32_t)(24 * 3600 - cur + first);
}

// 当前时刻是否已过「今天第一个唤醒点」（进入今天的唤醒时段）
bool schedPastFirstWindow(const struct tm& t) {
  if (WAKE_MIN_COUNT == 0) return true;
  int cur = t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec;
  return cur >= (int)WAKE_MINUTES[0] * 60;
}

// ---------------------------------------------------------------------------
// 深睡后的时钟恢复（分段睡眠的关键配套）
//
// 现象：ESP32-S3 深睡唤醒后，系统时钟有时会被打回 1970（time() 返回小值）。
// 后果：每次段间唤醒都要重新连 WiFi+认证+NTP 才能判断"今天处理没有"，
//       一晚几十次，白耗电、白折腾校园网。
// 办法：睡前把当前时刻存进 RTC 内存（深睡保留、掉电丢失），醒来按
//       「睡前时刻 + 本段睡眠时长」补回系统时钟。
// 注意：只认定时器唤醒。上电/复位时 RTC 内存里可能是很久以前的陈旧值，
//       补回去反而错，那种情况老老实实走 NTP。
// ---------------------------------------------------------------------------
RTC_DATA_ATTR static uint32_t s_estEpoch = 0;   // 睡前保存的当前时刻
RTC_DATA_ATTR static uint32_t s_sleptSec = 0;   // 上一段实际睡的秒数（0=无记录）

// 无条件设置本地时区。深睡唤醒/上电后 TZ 环境变量都会丢，必须重设，
// 否则 localtime_r 按 UTC 解析，所有本地时间慢 8 小时（见 schedule.h 事故说明）。
void schedInitTZ() {
  setenv("TZ", TZ_STR, 1);
  tzset();
}

void schedRestoreClockAfterSleep(esp_sleep_wakeup_cause_t cause) {
  schedInitTZ();                                // ★ 无论时钟补不补，TZ 先设好
  if (cause != ESP_SLEEP_WAKEUP_TIMER) return;   // 只处理定时器唤醒
  if (s_sleptSec == 0) return;                   // 没有睡前记录（首次上电）
  s_estEpoch += s_sleptSec;                      // 本段睡过的时长加回去
  s_sleptSec = 0;
  if (time(nullptr) > 1700000000) return;        // 系统时钟还在，不用补
  if (s_estEpoch <= 1700000000) return;          // 估计值本身不可信
  struct timeval tv;
  tv.tv_sec  = (time_t)s_estEpoch;
  tv.tv_usec = 0;
  settimeofday(&tv, nullptr);
  schedInitTZ();
  struct tm tmv;
  localtime_r(&tv.tv_sec, &tmv);
  LOGI("深睡后系统时钟丢失，已按睡前估计值恢复：%04d-%02d-%02d %02d:%02d:%02d",
       tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
       tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
}

void schedAfterCheck(bool forced) {
  (void)forced;
  struct tm t;
  schedLocalTime(&t);
  uint16_t stamp = dayStampOf(t);
  // 「今天第几次」计数：上次检测的日期不是今天 → 今天首次检测，先清零。
  // 不能用 dayStamp 判断（它的语义是「最后检测日期」，昨天检测过就一直是
  // 昨天的值，永远等不到"不等于今天"的那一刻，清不了零——真机踩过）。
  uint32_t lastEp = g_store.lastCheckEpoch();
  bool sameDay = false;
  if (lastEp > 1700000000) {
    struct tm lt; time_t le = (time_t)lastEp; localtime_r(&le, &lt);
    sameDay = (dayStampOf(lt) == stamp);
  }
  if (!sameDay) g_store.setDayChecks(0);
  uint8_t c = g_store.dayChecks();
  if (c < 255) g_store.setDayChecks(c + 1);
  g_store.setLastCheckEpoch((uint32_t)time(nullptr));
  g_store.setDayStamp(stamp);
  LOGI("已记录：本日第 %u 次检测", g_store.dayChecks());
}

// ---------------------------------------------------------------------------
// 深度睡眠
// ---------------------------------------------------------------------------
void schedDeepSleep(uint32_t seconds) {
  if (seconds < 20) seconds = 20;                        // 太短没意义
  if (seconds > (uint32_t)MAX_SLEEP_MIN * 60) {          // 兜底上限
    seconds = (uint32_t)MAX_SLEEP_MIN * 60;
  }
  // ★ 单段硬上限：长睡眠必须拆小段睡（见 config.h SLEEP_CHUNK_SEC 的事故说明）。
  //   ESP32-S3 的 esp_sleep_enable_timer_wakeup 吃不下「睡 36725 秒」这种长值，
  //   真机表现为睡不住、陷入醒睡循环。拆成 ≤25 分钟一段后，每醒一次重新判断，
  //   永远不漏唤醒点，也绕开了长值问题。睡超了/被意外唤醒只是多睡一段。
  if (seconds > (uint32_t)SLEEP_CHUNK_SEC) {
    seconds = (uint32_t)SLEEP_CHUNK_SEC;
  }

  LOGI("进入深度睡眠 %u 秒（约 %u 分钟），下次唤醒：%s",
       seconds, (unsigned)(seconds / 60) + (seconds % 60 ? 1 : 0),
       "RTC 定时器");

  // 断开 WiFi 再睡，避免残留功耗
  wifiDisconnect();

  g_store.setLastWakeEpoch((uint32_t)time(nullptr));
  logFlush();

  // 睡前保存当前时刻，供下次唤醒补钟（系统时钟可能在深睡中丢失）
  {
    uint32_t nowEp = (uint32_t)time(nullptr);
    if (nowEp > 1700000000) s_estEpoch = nowEp;
    s_sleptSec = seconds;
  }

  // 排定唤醒
  esp_sleep_enable_timer_wakeup((uint64_t)seconds * 1000000ULL);

#if ENABLE_EXT_RTC
  // 外部 RTC 闹钟（若接了 DS3231/PCF8563）—— 更准，但这里仍以定时器兜底。
  // 外接 RTC 的闹钟配置在 rtcExtArmAlarm() 里，需要按芯片实现；
  // 默认未接外部 RTC，此分支不编译。
#endif

  // 注意：ESP32-S3 深睡会清空 RAM（RTC 内存除外）。
  // 需要跨睡眠保留的状态全部已落 NVS，因此这里直接睡即可。
  esp_deep_sleep_start();
  // 不会执行到这里
}

// ---------------------------------------------------------------------------
void schedDumpStatus() {
  struct tm t;
  schedLocalTime(&t);
  LOGI("===== 当前状态 =====");
  LOGI("本地时间：%04d-%02d-%02d %02d:%02d:%02d（%s）",
       t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec,
       schedTimeValid() ? "已对时" : "未对时");
  LOGI("唤醒时刻表：%u 个定点", WAKE_MIN_COUNT);
  for (uint8_t i = 0; i < WAKE_MIN_COUNT; i++) {
    LOGI("  · %02d:%02d", WAKE_MINUTES[i] / 60, WAKE_MINUTES[i] % 60);
  }
  // 「今天已检测」按上次检测日期校正：上次检测不是今天就显示 0，
  // 不拿历史累计值误导（dayChecks 本身没有控制逻辑，纯显示）。
  uint8_t checksToday = 0;
  uint32_t lastEp0 = g_store.lastCheckEpoch();
  if (lastEp0 > 1700000000) {
    struct tm lt0; time_t le0 = (time_t)lastEp0; localtime_r(&le0, &lt0);
    if (dayStampOf(lt0) == dayStampOf(t)) checksToday = g_store.dayChecks();
  }
  LOGI("今天已检测：%u / %u 次", checksToday, MAX_CHECKS_PER_DAY);
  uint32_t nxt = secondsUntilNextWindow(t);
  LOGI("距下次唤醒：%u 分钟", (unsigned)(nxt / 60));
  uint32_t last = g_store.lastCheckEpoch();
  if (last) {
    struct tm lt;
    time_t le = (time_t)last;
    localtime_r(&le, &lt);
    LOGI("上次检测：%04d-%02d-%02d %02d:%02d:%02d",
         lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
         lt.tm_hour, lt.tm_min, lt.tm_sec);
  } else {
    LOGI("上次检测：无记录");
  }
  LOGI("待回查推送：%u 条；未读：%u 条",
       g_store.pendingCount(), g_store.unreadCount());
  LOGI("邮件重试队列：%u 条", g_store.mailqCount());
  LOGI("启动计数：%u 次", g_store.bootCount());
  LOGI("====================");
}
