/*
 * schedule.h — 时间策略与深度睡眠调度（定点唤醒模式）
 * （文件名用 schedule 而非 sched，避免与 ESP-IDF/POSIX 系统头 sched.h 冲突）
 * ---------------------------------------------------------------------------
 * 需求：
 *   · 每天在固定的整点（默认 12:00、18:00）各唤醒一次执行公告检测；
 *   · 非唤醒时段一律深度睡眠，不检测、不联网；
 *   · 每天检测次数设上限（安全阀），防止配置错误导致频繁唤醒；
 *   · 断电恢复后自动继续按策略运行（时间戳全部落 NVS）。
 *
 * 实现要点：
 *   · 每次唤醒先取本地时间，用「唤醒小时表」WAKE_HOURS[] 计算下一个
 *     唤醒时刻距现在多少秒，然后 esp_sleep_enable_timer_wakeup() 睡过去。
 *   · 醒来后一律执行一轮完整检测（连网→登录→抓站→推送），做完立刻回睡。
 *   · 跨天用一个「年内第几天」戳判断，零点自动清零当天的检测次数。
 *   · 若尚未对时（首次上电且 NTP 失败），退化为 MAX_SLEEP_MIN 分钟
 *     兜底轮询，直到对上时为止。
 *   · 不依赖外部 RTC：内部 RTC 计时精度足够小时级策略，联网后 NTP 校准。
 */
#pragma once

#include <Arduino.h>
#include <esp_sleep.h>

enum WakeAction {
  ACT_CHECK,      // 现在应该做公告检测
  ACT_FORCED,     // 兼容保留：语义等同于 ACT_CHECK
  ACT_SLEEP_NOW,  // 不检测，直接睡到下一个唤醒时刻
};

// 判定当前时刻该做什么。nowEpoch 为 UTC+8 的 epoch 秒。
WakeAction schedDecide(uint32_t nowEpoch, uint32_t* sleepSecondsOut);

// 距离今天某个整点还有多少秒（已过则 0）
uint32_t secondsUntilHour(const struct tm& t, int hour);
// 距离「下一个唤醒时刻」还有多少秒（跨天自动寻址到明天第一个唤醒点）
uint32_t secondsUntilNextWindow(const struct tm& t);

// 当前时刻是否已进入「今天的唤醒时段」（即已过今天第一个唤醒点）。
// 分段睡眠后夜里会有大量段间唤醒，靠它把检测拦在唤醒时段内。
bool schedPastFirstWindow(const struct tm& t);

// 深睡唤醒后尽早调用：系统时钟若在深睡中丢失，用睡前存进 RTC 内存的
// 估计值（+ 本段睡眠时长）补回来，避免段间唤醒也要连网对时。
// 只认「定时器唤醒」；上电/复位时 RTC 内存可能是陈旧值，不补。
void schedRestoreClockAfterSleep(esp_sleep_wakeup_cause_t cause);

// ★ 无条件设置本地时区（UTC+8）。必须在任何 localtime/schedLocalTime 之前调用。
// 【真机 bug】深睡唤醒后 TZ 环境变量会丢失，localtime_r 退化为 UTC 解析，
//   本地时间比真实慢 8 小时——「今天」的判断、唤醒点计算全部偏 8 小时。
//   configTzTime 只在 schedSyncTime（联网对时）里设 TZ，深睡唤醒路径
//   时钟仍有效时跳过对时，TZ 就一直是丢的状态（真机 10:00 显示 02:00）。
void schedInitTZ();

// 本次检测结束后调用：记次数、更新 last_check。
void schedAfterCheck(bool forced);

// 联网成功后 NTP 对时。返回是否成功。
bool schedSyncTime();

// 当前时间是否已同步/可信
bool schedTimeValid();

// 取当前本地时间（UTC+8）的各字段
void schedLocalTime(struct tm* out);

// 深睡指定秒数。返回后代码会从头开始执行（等同重启）。
void schedDeepSleep(uint32_t seconds);

// 打印当前策略状态（串口）
void schedDumpStatus();
