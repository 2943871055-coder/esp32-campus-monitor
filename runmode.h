/*
 * runmode.h — WAKE / SLEEP 运行模式与时间窗口
 * ---------------------------------------------------------------------------
 * 模式规则（用户最终确认）：
 *   · 冷启动 / 复位 / 断电重启 → 永远是 WAKE
 *   · SLEEP 只由 NTFY 的 SLEEP 指令进入，只在本次运行有效
 *   · SLEEP 的深睡定时唤醒（timer wake）通过 RTC 内存保持 SLEEP，
 *     否则每 25 分钟的分段睡眠会把自己叫回 WAKE
 *   · 系统不会自动切回 SLEEP；再次进入 SLEEP 只能再发一次 SLEEP 指令
 */
#pragma once

#include <Arduino.h>
#include <time.h>

enum RunMode : uint8_t {
  RUN_SLEEP = 0,
  RUN_WAKE  = 1,
};

// 开机时决定模式：timerWake=true 表示深睡定时唤醒（保持 RTC 里的模式），
// false 表示冷启动/复位（强制 WAKE）。
RunMode runModeBoot(bool timerWake);

// 运行中切换模式：只写 RAM + RTC 内存，两次重启都不会持久化到 NVS
void runModeSetRuntime(RunMode m);

const char* runModeName(RunMode m);

// 当前本地时刻（分钟数，0~1439）
int runModeMinuteOfDay(const struct tm& t);

// now 是否处于 [startMin, endMin) 窗口
bool runModeInWindow(const struct tm& t, int startMin, int endMin);

// WAKE 扫描窗口：9:00~21:00（含 21:00 这一分钟）
bool runModeInScanWindow(const struct tm& t);

// 距离下一个「每天 hour:minute」还有多少秒（今天已过则算到明天）
uint32_t runModeSecsToDailyWindow(const struct tm& t, int hour, int minute);
