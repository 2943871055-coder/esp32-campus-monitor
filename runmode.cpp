/*
 * runmode.cpp — 运行模式（RTC 内存保持）与时间窗口
 */
#include "runmode.h"
#include "config.h"
#include "log.h"

// 深睡期间保留、断电丢失。0xFF = 尚未设置。
RTC_DATA_ATTR static uint8_t s_rtcMode = 0xFF;

RunMode runModeBoot(bool timerWake) {
  if (!timerWake) {
    // 冷启动 / 硬件复位 / 看门狗复位 / 断电重启 → 一律 WAKE
    s_rtcMode = (uint8_t)RUN_WAKE;
    LOGI("开机：冷启动/复位 → 强制 WAKE");
    return RUN_WAKE;
  }
  if (s_rtcMode == (uint8_t)RUN_SLEEP) {
    LOGI("开机：深睡定时唤醒 → 保持 SLEEP");
    return RUN_SLEEP;
  }
  s_rtcMode = (uint8_t)RUN_WAKE;
  LOGI("开机：深睡定时唤醒 → WAKE");
  return RUN_WAKE;
}

void runModeSetRuntime(RunMode m) {
  s_rtcMode = (uint8_t)m;
  LOGI("运行模式切换为 %s（只在本次运行有效；复位后回 WAKE）", runModeName(m));
}

const char* runModeName(RunMode m) {
  return (m == RUN_WAKE) ? "WAKE" : "SLEEP";
}

int runModeMinuteOfDay(const struct tm& t) {
  return t.tm_hour * 60 + t.tm_min;
}

bool runModeInWindow(const struct tm& t, int startMin, int endMin) {
  int cur = runModeMinuteOfDay(t);
  return cur >= startMin && cur < endMin;
}

bool runModeInScanWindow(const struct tm& t) {
  int cur = runModeMinuteOfDay(t);
  return cur >= WAKE_SCAN_START_MIN && cur <= WAKE_SCAN_END_MIN;
}

uint32_t runModeSecsToDailyWindow(const struct tm& t, int hour, int minute) {
  int cur = t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec;
  int target = hour * 3600 + minute * 60;
  int diff = target - cur;
  if (diff <= 0) diff += 86400;      // 今天的点已过 → 明天的点
  return (uint32_t)diff;
}
