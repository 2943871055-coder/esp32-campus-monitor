/*
 * plugtimer.h — 插座定时（每日定时组 + 一次性倒计时）
 * ---------------------------------------------------------------------------
 * 设计：
 *   · 全部存 ESP32 的 NVS，App 关掉也照常执行
 *   · 每条定时带「星期掩码」（像闹钟），只在 WAKE 模式下比对执行
 *   · SLEEP 模式不执行（用户要求：SLEEP 只保留 18:00 公告推送）
 *   · 最多 TIMER_MAX_SLOTS 组每日定时；倒计时同时只保留 1 个
 *
 * 指令协议（App → 指令 topic，大小写不敏感）：
 *   SCH|LIST                              查询全部定时
 *   SCH|<1-12>|<HH:MM>|<ON|OFF>|<掩码>     设置/覆盖某组（掩码 7 位，周一到周日）
 *   SCH|<1-12>|DEL                        删除某组
 *   TMR|<1-1440>|<ON|OFF>                 从现在起 N 分钟后执行一次
 *   TMR|DEL                               取消倒计时
 *   INTERVAL|<5-240>                      公告检测间隔（分钟）
 */
#pragma once

#include <Arduino.h>
#include <time.h>

struct TimerSlot {
  uint8_t hour;
  uint8_t minute;
  bool    on;        // true=开插座 false=关插座
  uint8_t days;      // bit0=周一 … bit6=周日
  bool    used;
};

void plugTimerBegin();          // 读 NVS（开机调用一次）
int  plugTimerCount();          // 已启用的定时组数

// 设置 / 删除 / 读取每日定时（slot 1..TIMER_MAX_SLOTS）
bool plugTimerSetSlot(int slot, uint8_t hour, uint8_t minute, bool on, uint8_t days);
bool plugTimerDelSlot(int slot);
bool plugTimerGetSlot(int slot, TimerSlot& out);

// 一次性倒计时
bool plugTimerSetOnce(uint32_t minutes, bool on);
void plugTimerCancelOnce();
bool plugTimerOnceActive();
uint32_t plugTimerOnceRemainSec();

// 公告检测间隔（分钟，默认 30）
uint16_t plugTimerIntervalMin();
bool plugTimerSetIntervalMin(uint16_t minutes);

// 每次 WAKE 主循环调用：到点执行插座动作（SLEEP 下直接返回）
void plugTimerTick(bool wakeMode);

// 全部定时的状态 JSON（发到 status topic，App 用来渲染列表）
const char* plugTimerStatusJson();
