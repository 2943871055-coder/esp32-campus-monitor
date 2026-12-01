/*
 * storage.h — 断电可恢复的持久化存储（NVS / Preferences）
 * ---------------------------------------------------------------------------
 * 对应原 Python 项目 data.json 里的：
 *   seen            → 各站点「已读基线」条目（key -> 标题/日期）
 *   notified        → 已推送账本（标题归一化 key + 内容指纹 key）
 *   pending_verify  → 待回查的推送消息队列（Qmsg msgId -> 内容）
 *   unread          → 未读公告列表（本工程只保留一份，供重推用）
 *   meta            → 当天检测次数、18 点强制标记、上次检测时间、上次唤醒时间
 *
 * 设计要点
 *  --------
 *  * 全部走 ESP32 的 Preferences(NVS)，位于 Flash 的 nvs 分区，掉电不丢。
 *  * 每个站点一个命名空间（seen_<id>），键就是条目 key 的哈希短码，
 *    值打包成紧凑字符串，避免 NVS 键过多导致占用膨胀。
 *  * notified 账本用固定槽位（环形写入）实现「最多 N 条、超了删最旧」。
 *  * 所有写入都带 write 计数保护：NVS 每格擦写寿命约 10 万次，
 *    按每天 6 次检测估算，寿命远超设备使用年限。
 */
#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include "config.h"

// ---------------------------------------------------------------------------
// 公告条目（一条列表项）
// ---------------------------------------------------------------------------
struct NewsItem {
  char siteId[12];
  char siteName[48];
  char key[24];      // 形如 i:15569/195084 或 w:12345 或 u:<hash>
  char title[160];
  char date[12];     // YYYY-MM-DD，可能为空
  char url[256];
  bool known;        // 是否已在 seen 基线上（false = 新公告）

  NewsItem() { reset(); }
  void reset() {
    siteId[0] = siteName[0] = key[0] = title[0] = date[0] = url[0] = 0;
    known = false;
  }
};

// ---------------------------------------------------------------------------
// 待回查的推送消息（对应原项目 pending_verify）
// ---------------------------------------------------------------------------
struct PendingMsg {
  char msgId[24];
  char title[140];   // 推送时用的标题（重推时要用）
  char text[420];    // 推送正文（已截断）
  uint32_t at;       // 首次发送时间（epoch 秒）
  uint8_t  tries;    // 已降敏重推次数
};

// 待回查队列最多保留多少条
#define PENDING_MAX 6
// 已推送账本最多保留多少条
#define NOTIFIED_MAX 320
// 邮件重试队列最多保留多少条（每条约 520 字节 NVS，8 条约 4.2 KB）
#define MAILQ_MAX 8

class Store {
public:
  // 初始化 NVS。返回 false 表示 NVS 打开失败（会降级为「每次全量检测」）。
  bool begin();

  // ---- 元数据（对应原项目 data.json 的 meta / settings）----
  uint8_t  dayChecks();          void setDayChecks(uint8_t v);
  uint16_t dayStamp();           void setDayStamp(uint16_t v);   // 年份*1000+年内第几天
  bool     forcedDone();         void setForcedDone(bool v);
  uint32_t lastCheckEpoch();     void setLastCheckEpoch(uint32_t v);
  uint32_t lastWakeEpoch();      void setLastWakeEpoch(uint32_t v);
  uint32_t bootCount();          void incBootCount();
  uint8_t  pushFails();          void setPushFails(uint8_t v);

  // ---- ★ v2 新增：无人值守相关 ----
  // 「今天是否已经推过」。用 YYYYMMDD 整数表示，比「小时数」可靠：
  // 断电后 RTC 可能丢，但联网 NTP 一拿到日期就能判断，任何时刻上电都能补推。
  uint32_t lastPushDay();        void setLastPushDay(uint32_t yyyymmdd);
  // 「当日定点主检测是否已跑过」。与 lastPushDay 分开存：
  // lastPushDay 表示"今天推送成功过"（可能来自白天任意一次上电补推），
  // schedDay 只由"过了当日唤醒点的那次检测"写入。两者分开才能保证
  // 18:00 定点轮不会被白天的临时上电/调试检测吃掉
  // （真机踩过：16:17 检测过 → 18:00 被跳过 → 16:17 之后发布的公告整轮漏掉）。
  uint32_t schedDay();           void setSchedDay(uint32_t yyyymmdd);
  // 邮件重试记账（每日上限用）：今天已重试几次 + 记账属于哪天
  uint8_t  mailTries();          void setMailTries(uint8_t v);
  uint32_t mailTryDay();         void setMailTryDay(uint32_t yyyymmdd);
  // 自愈级别 0=正常 1=重试 2=重连 3=重启 4=清临时态
  // 每次升级前先落盘，防止断电后从 L0 重来、永远爬不上去
  uint8_t  healLevel();          void setHealLevel(uint8_t v);
  // 一轮完整检测成功后清零启动计数（用于 boot loop 判定）
  void     resetBootCount();
  // NVS 写入失败次数（>0 说明分区可能写满，基线会丢）
  uint16_t nvsFailCount() const { return _nvsFail; }

  // ---- seen 基线（按站点分命名空间）----
  // 返回该站点是否已建立基线
  bool seenBaselined(const char* siteId);
  void markBaselined(const char* siteId);
  // 该 key 是否已经见过
  bool seenHas(const char* siteId, const char* key);
  // 记录一个 key（含标题/日期，供去重与展示）
  void seenPut(const char* siteId, const char* key, const char* title, const char* date);
  // 把某站点所有 seen 条目清空（对应原项目「重置基线」）
  void seenClear(const char* siteId);
  // 站点 seen 条目数
  uint16_t seenCount(const char* siteId);

  // ---- notified 账本 ----
  bool notifiedHas(const char* nkey);
  void notifiedPut(const char* nkey);
  void notifiedClear();

  // ---- 未读列表（只存最近若干条，用于「重推」与断电后续推）----
  uint16_t unreadCount();
  void unreadPush(const NewsItem& it);
  bool unreadGet(uint16_t idx, NewsItem& out);
  void unreadClear();

  // ---- 待回查推送队列 ----
  uint8_t pendingCount();
  bool pendingGet(uint8_t idx, PendingMsg& out);
  bool pendingAdd(const PendingMsg& m);
  void pendingUpdate(uint8_t idx, const PendingMsg& m);
  void pendingRemove(const char* msgId);
  void pendingClear();

  // ---- ★ v2 邮件重试队列 ----
  // 正文/附件邮件发送失败时入队；下次上电（有网时）重试，成功才出队。
  // 解决「条目一进 seen 基线就永远不再处理」的问题——QQ 推送成功但邮件失败时，
  // 不能把这条公告永久丢在邮件通道外。
  // 打包格式与 unread 相同：siteId|key|title|date|url
  uint8_t mailqCount();
  bool mailqGet(uint8_t idx, NewsItem& out);
  bool mailqAdd(const NewsItem& it);      // 按 key 去重；队列满丢最旧
  void mailqRemoveAt(uint8_t idx);
  void mailqClear();

  // 把全部数据清掉（调试用）
  void wipeAll();

  // NVS 占用估算（字节），供内存说明文档引用
  size_t usedBytes();

private:
  Preferences _meta;
  bool _ok = false;
  uint16_t _nvsFail = 0;      // NVS 写入失败计数
  // 每个站点的 seen 命名空间缓存：避免反复开关 NVS 句柄
  Preferences _seenCache;
  char _seenCacheId[12] = {0};
  Preferences& seenHandle(const char* siteId);

  // 站点序号（用于稳定分配 NVS 槽位）
  int siteIndex(const char* siteId);
};

extern Store g_store;
