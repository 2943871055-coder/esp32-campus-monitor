/*
 * plugtimer.cpp — 每日定时组 + 一次性倒计时（NVS 持久化）
 */
#include "plugtimer.h"
#include "config.h"
#include "log.h"
#include "plug.h"
#include "ntfy.h"
#include "schedule.h"

#include <Preferences.h>
#include <time.h>

static Preferences s_pref;
static TimerSlot   s_slots[TIMER_MAX_SLOTS];
static uint16_t    s_intervalMin = 30;

static uint32_t    s_onceTarget = 0;   // epoch 秒
static int8_t      s_onceAction = -1;  // -1 无 / 0 关 / 1 开
static uint32_t    s_lastFireKey[TIMER_MAX_SLOTS] = {0};

static char        s_json[900];

static uint8_t dayBit(const struct tm& t) {
  // tm_wday: 0=周日 … 6=周六；掩码 bit0=周一
  return (uint8_t)(1u << ((t.tm_wday + 6) % 7));
}

static void saveSlot(int slot) {
  s_pref.begin("sched", false);
  char key[8];
  snprintf(key, sizeof(key), "s%d", slot);
  if (!s_slots[slot].used) {
    s_pref.remove(key);
  } else {
    char val[32];
    snprintf(val, sizeof(val), "%u:%u|%d|%u",
             s_slots[slot].hour, s_slots[slot].minute,
             s_slots[slot].on ? 1 : 0, s_slots[slot].days);
    s_pref.putString(key, val);
  }
  s_pref.end();
}

void plugTimerBegin() {
  memset(s_slots, 0, sizeof(s_slots));
  s_pref.begin("sched", false);
  s_intervalMin = s_pref.getUShort("interval", 30);
  if (s_intervalMin < SCAN_INTERVAL_MIN_MIN) s_intervalMin = SCAN_INTERVAL_MIN_MIN;
  if (s_intervalMin > SCAN_INTERVAL_MIN_MAX) s_intervalMin = SCAN_INTERVAL_MIN_MAX;
  s_onceTarget = s_pref.getUInt("tgt", 0);
  s_onceAction = (int8_t)s_pref.getChar("tact", -1);
  s_pref.end();

  for (int i = 0; i < TIMER_MAX_SLOTS; ++i) {
    char key[8];
    snprintf(key, sizeof(key), "s%d", i);
    s_pref.begin("sched", true);
    String v = s_pref.getString(key, "");
    s_pref.end();
    if (!v.length()) continue;
    int h = 0, m = 0, on = 0, days = 0;
    if (sscanf(v.c_str(), "%d:%d|%d|%d", &h, &m, &on, &days) != 4) continue;
    if (h < 0 || h > 23 || m < 0 || m > 59) continue;
    s_slots[i].used = true;
    s_slots[i].hour = (uint8_t)h;
    s_slots[i].minute = (uint8_t)m;
    s_slots[i].on = (on != 0);
    s_slots[i].days = (uint8_t)(days & 0x7F);
  }
  LOGI("定时：已载入 %u 组，检测间隔 %u 分钟",
       (unsigned)plugTimerCount(), (unsigned)s_intervalMin);
}

int plugTimerCount() {
  int n = 0;
  for (int i = 0; i < TIMER_MAX_SLOTS; ++i) if (s_slots[i].used) n++;
  return n;
}

bool plugTimerSetSlot(int slot, uint8_t hour, uint8_t minute, bool on, uint8_t days) {
  if (slot < 1 || slot > TIMER_MAX_SLOTS) return false;
  if (hour > 23 || minute > 59) return false;
  s_slots[slot - 1].used = true;
  s_slots[slot - 1].hour = hour;
  s_slots[slot - 1].minute = minute;
  s_slots[slot - 1].on = on;
  s_slots[slot - 1].days = (uint8_t)(days & 0x7F);
  s_lastFireKey[slot - 1] = 0;
  saveSlot(slot - 1);
  return true;
}

bool plugTimerDelSlot(int slot) {
  if (slot < 1 || slot > TIMER_MAX_SLOTS) return false;
  s_slots[slot - 1].used = false;
  s_lastFireKey[slot - 1] = 0;
  saveSlot(slot - 1);
  return true;
}

bool plugTimerGetSlot(int slot, TimerSlot& out) {
  if (slot < 1 || slot > TIMER_MAX_SLOTS) return false;
  out = s_slots[slot - 1];
  return out.used;
}

bool plugTimerSetOnce(uint32_t minutes, bool on) {
  if (minutes < 1 || minutes > TIMER_ONESHOT_MAX_MIN) return false;
  if (!schedTimeValid()) return false;
  s_onceTarget = (uint32_t)time(nullptr) + minutes * 60u;
  s_onceAction = on ? 1 : 0;
  s_pref.begin("sched", false);
  s_pref.putUInt("tgt", s_onceTarget);
  s_pref.putChar("tact", (char)s_onceAction);
  s_pref.end();
  LOGI("倒计时：%u 分钟后%s插座", (unsigned)minutes, on ? "开" : "关");
  return true;
}

void plugTimerCancelOnce() {
  s_onceTarget = 0;
  s_onceAction = -1;
  s_pref.begin("sched", false);
  s_pref.remove("tgt");
  s_pref.remove("tact");
  s_pref.end();
}

bool plugTimerOnceActive() { return s_onceTarget > 0 && s_onceAction >= 0; }

uint32_t plugTimerOnceRemainSec() {
  if (!plugTimerOnceActive()) return 0;
  uint32_t now = (uint32_t)time(nullptr);
  return (s_onceTarget > now) ? (s_onceTarget - now) : 0;
}

uint16_t plugTimerIntervalMin() { return s_intervalMin; }

bool plugTimerSetIntervalMin(uint16_t minutes) {
  if (minutes < SCAN_INTERVAL_MIN_MIN || minutes > SCAN_INTERVAL_MIN_MAX) return false;
  s_intervalMin = minutes;
  s_pref.begin("sched", false);
  s_pref.putUShort("interval", minutes);
  s_pref.end();
  LOGI("公告检测间隔改为 %u 分钟", (unsigned)minutes);
  return true;
}

// ---------------------------------------------------------------------------
// 到点执行
// ---------------------------------------------------------------------------
static void publishTimer(const char* msg) {
  char json[420];
  snprintf(json, sizeof(json),
           "{\"type\":\"timer\",\"cmd\":\"SCH\",\"ok\":true,\"msg\":\"%s\","
           "\"mode\":\"WAKE\",\"plug\":\"%s\",\"ts\":%lu}",
           msg, plugStateName(), (unsigned long)time(nullptr));
  ntfyStatusJson(json);
}

void plugTimerTick(bool wakeMode) {
  if (!wakeMode) return;
  if (!schedTimeValid()) return;
  time_t now = time(nullptr);
  if (now < 1700000000) return;
  struct tm t;
  localtime_r(&now, &t);

  uint32_t minuteKey = (uint32_t)t.tm_yday * 1440u + (uint32_t)t.tm_hour * 60u + t.tm_min;
  uint8_t bit = dayBit(t);

  for (int i = 0; i < TIMER_MAX_SLOTS; ++i) {
    TimerSlot& s = s_slots[i];
    if (!s.used) continue;
    if (s.hour != (uint8_t)t.tm_hour || s.minute != (uint8_t)t.tm_min) continue;
    if (!(s.days & bit)) continue;
    if (s_lastFireKey[i] == minuteKey) continue;   // 同一分钟只执行一次
    s_lastFireKey[i] = minuteKey;

    bool ok = s.on ? plugOn() : plugOff();
    char msg[96];
    snprintf(msg, sizeof(msg), "定时 %02u:%02u %s插座%s",
             s.hour, s.minute, s.on ? "开" : "关", ok ? "" : "（失败）");
    LOGI("%s", msg);
    publishTimer(msg);
  }

  // 一次性倒计时
  if (plugTimerOnceActive()) {
    uint32_t now32 = (uint32_t)now;
    if (now32 >= s_onceTarget) {
      bool overdue = (now32 - s_onceTarget) > 600;   // 超过 10 分钟视为错过
      bool on = s_onceAction == 1;
      if (!overdue) {
        bool ok = on ? plugOn() : plugOff();
        char msg[96];
        snprintf(msg, sizeof(msg), "倒计时到点 %s插座%s", on ? "开" : "关", ok ? "" : "（失败）");
        LOGI("%s", msg);
        publishTimer(msg);
      } else {
        LOGI("倒计时已过期（设备此前可能在休眠），忽略");
        publishTimer("倒计时已过期，未执行");
      }
      plugTimerCancelOnce();
    }
  }
}

// ---------------------------------------------------------------------------
// 状态 JSON（App 用来渲染列表）
// ---------------------------------------------------------------------------
const char* plugTimerStatusJson() {
  String out = "{\"type\":\"sched\",\"ok\":true,\"interval\":";
  out += String(s_intervalMin);
  out += ",\"slots\":[";
  bool first = true;
  for (int i = 0; i < TIMER_MAX_SLOTS; ++i) {
    if (!s_slots[i].used) continue;
    if (!first) out += ",";
    first = false;
    char one[96];
    snprintf(one, sizeof(one),
             "{\"i\":%d,\"h\":%u,\"m\":%u,\"on\":%s,\"days\":%u}",
             i + 1, s_slots[i].hour, s_slots[i].minute,
             s_slots[i].on ? "true" : "false", s_slots[i].days);
    out += one;
  }
  out += "],\"timer\":{\"active\":";
  out += plugTimerOnceActive() ? "true" : "false";
  out += ",\"remain\":";
  out += String(plugTimerOnceRemainSec());
  out += ",\"on\":";
  out += (s_onceAction == 1) ? "true" : "false";
  out += "},\"ts\":";
  out += String((unsigned long)time(nullptr));
  out += "}";

  // 控制长度：最多 12 组，实际远小于缓冲
  if (out.length() >= sizeof(s_json)) out = out.substring(0, sizeof(s_json) - 1);
  strncpy(s_json, out.c_str(), sizeof(s_json) - 1);
  s_json[sizeof(s_json) - 1] = 0;
  return s_json;
}
