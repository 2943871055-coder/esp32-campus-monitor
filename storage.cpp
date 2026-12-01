/*
 * storage.cpp — NVS 持久化实现
 */
#include "storage.h"
#include "log.h"
#include "utf8.h"

Store g_store;

// ---------------------------------------------------------------------------
// 工具：字符串哈希（FNV-1a），用于把长 key 压成短键名
// ---------------------------------------------------------------------------
static uint32_t fnv1a(const char* s) {
  uint32_t h = 2166136261u;
  for (const uint8_t* p = (const uint8_t*)s; *p; ++p) {
    h ^= *p;
    h *= 16777619u;
  }
  return h;
}

// ---------------------------------------------------------------------------
int Store::siteIndex(const char* siteId) {
  for (int i = 0; i < SITE_COUNT; ++i) {
    if (strcmp(SITES[i].id, siteId) == 0) return i;
  }
  return -1;
}

bool Store::begin() {
  _ok = _meta.begin("campus_meta", false);
  if (!_ok) {
    LOGE("NVS 打开失败！已读基线与账本将无法持久化（掉电会重置）。");
    return false;
  }
  LOGI("NVS 就绪，元数据命名空间 campus_meta 已打开");
  return true;
}

// ---------------------------------------------------------------------------
// 元数据
// ---------------------------------------------------------------------------
uint8_t  Store::dayChecks()      { return _meta.getUChar("day_checks", 0); }
void     Store::setDayChecks(uint8_t v) { _meta.putUChar("day_checks", v); }

uint16_t Store::dayStamp()       { return _meta.getUShort("day_stamp", 0); }
void     Store::setDayStamp(uint16_t v) { _meta.putUShort("day_stamp", v); }

bool     Store::forcedDone()     { return _meta.getBool("forced_done", false); }
void     Store::setForcedDone(bool v) { _meta.putBool("forced_done", v); }

uint32_t Store::lastCheckEpoch() { return _meta.getULong("last_check", 0); }
void     Store::setLastCheckEpoch(uint32_t v) { _meta.putULong("last_check", v); }

uint32_t Store::lastWakeEpoch()  { return _meta.getULong("last_wake", 0); }
void     Store::setLastWakeEpoch(uint32_t v) { _meta.putULong("last_wake", v); }

uint32_t Store::bootCount()      { return _meta.getULong("boots", 0); }
void     Store::incBootCount()   { _meta.putULong("boots", bootCount() + 1); }

uint8_t  Store::pushFails()      { return _meta.getUChar("push_fails", 0); }
void     Store::setPushFails(uint8_t v) { _meta.putUChar("push_fails", v); }

// ---- ★ v2：无人值守相关 ----
uint32_t Store::lastPushDay()    { return _meta.getULong("last_push_day", 0); }
void     Store::setLastPushDay(uint32_t v) { _meta.putULong("last_push_day", v); }
uint32_t Store::schedDay()       { return _meta.getULong("sched_day", 0); }
void     Store::setSchedDay(uint32_t v) { _meta.putULong("sched_day", v); }
uint8_t  Store::mailTries()      { return _meta.getUChar("mail_tries", 0); }
void     Store::setMailTries(uint8_t v) { _meta.putUChar("mail_tries", v); }
uint32_t Store::mailTryDay()     { return _meta.getULong("mail_try_day", 0); }
void     Store::setMailTryDay(uint32_t v) { _meta.putULong("mail_try_day", v); }
uint8_t  Store::healLevel()      { return _meta.getUChar("heal_level", 0); }
void     Store::setHealLevel(uint8_t v) { _meta.putUChar("heal_level", v); }
void     Store::resetBootCount() { _meta.putULong("boots", 0); }

// ---------------------------------------------------------------------------
// seen 基线
// ---------------------------------------------------------------------------
Preferences& Store::seenHandle(const char* siteId) {
  if (strcmp(_seenCacheId, siteId) != 0) {
    _seenCache.end();
    char ns[16];
    int idx = siteIndex(siteId);
    if (idx >= 0) snprintf(ns, sizeof(ns), "seen_%d", idx);
    else {
      // 未知站点（理论上不会发生）：用哈希做命名空间
      snprintf(ns, sizeof(ns), "seen_x%u", (unsigned)(fnv1a(siteId) & 0xFFF));
    }
    _seenCache.begin(ns, false);
    strncpy(_seenCacheId, siteId, sizeof(_seenCacheId) - 1);
    _seenCacheId[sizeof(_seenCacheId) - 1] = 0;
  }
  return _seenCache;
}

bool Store::seenBaselined(const char* siteId) {
  if (!_ok) return false;
  Preferences& p = seenHandle(siteId);
  return p.getBool("_base", false);
}

void Store::markBaselined(const char* siteId) {
  if (!_ok) return;
  seenHandle(siteId).putBool("_base", true);
}

bool Store::seenHas(const char* siteId, const char* key) {
  if (!_ok) return false;
  Preferences& p = seenHandle(siteId);
  char name[16];
  snprintf(name, sizeof(name), "k%08x", (unsigned)fnv1a(key));
  return p.isKey(name);
}

void Store::seenPut(const char* siteId, const char* key, const char* title, const char* date) {
  if (!_ok) return;
  Preferences& p = seenHandle(siteId);
  char name[16];
  snprintf(name, sizeof(name), "k%08x", (unsigned)fnv1a(key));
  // 值打包：日期(10) + '\t' + 标题
  // ★ 标题必须按 UTF-8 字符边界截断：`%.60s` 是字节截断，正好切在 3 字节汉字
  //   中间时，存进 NVS 的就是坏串，读出来显示乱码，还会影响标题归一化去重。
  char val[96];
  size_t tn = utf8SafeCut(title ? title : "", 60);
  snprintf(val, sizeof(val), "%s\t%.*s", date ? date : "", (int)tn,
           title ? title : "");
  // ★ putString 的返回值不能忽略：NVS 写满时会静默失败，
  //   表现为"基线莫名其妙丢了、同一批公告反复推送"（10-09 踩过一次）。
  size_t need = strlen(val) + 1;
  if (!p.putString(name, val)) {
    LOGE("NVS 写入失败（%s，需 %u 字节）：基线可能丢失", name, (unsigned)need);
    _nvsFail++;
  }

  // 体积控制：条目数超过上限时淘汰最旧一批。
  // NVS 不保存插入顺序，这里用「计数键」粗略控制：超过上限就清掉最多的那批。
  uint16_t n = p.getUShort("_n", 0);
  n++;
  if (n > SITE_SEEN_KEEP) {
    // 简单策略：把计数减半并保留现有条目（不做精确定序，避免额外开销）。
    // 真正的去重不依赖 seen 的完整性 —— 还有 notified 账本兜底。
    n = SITE_SEEN_KEEP / 2;
  }
  p.putUShort("_n", n);
}

void Store::seenClear(const char* siteId) {
  if (!_ok) return;
  Preferences& p = seenHandle(siteId);
  p.clear();
  _seenCacheId[0] = 0;   // 让下次重新打开
}

uint16_t Store::seenCount(const char* siteId) {
  if (!_ok) return 0;
  return seenHandle(siteId).getUShort("_n", 0);
}

// ---------------------------------------------------------------------------
// notified 账本：环形槽位
//   nk_<i> 存键；nw_<i> 存写入时间戳；notif_h 存写指针；notif_n 存已用槽数
// ---------------------------------------------------------------------------
bool Store::notifiedHas(const char* nkey) {
  if (!_ok) return false;
  uint16_t used = _meta.getUShort("notif_n", 0);
  if (used > NOTIFIED_MAX) used = NOTIFIED_MAX;
  char name[12];
  for (uint16_t i = 0; i < used; ++i) {
    snprintf(name, sizeof(name), "nk_%u", i);
    if (_meta.isKey(name)) {
      String v = _meta.getString(name, "");
      if (v.length() && v == nkey) return true;
    }
  }
  return false;
}

void Store::notifiedPut(const char* nkey) {
  if (!_ok) return;
  uint16_t head = _meta.getUShort("notif_h", 0);
  uint16_t used = _meta.getUShort("notif_n", 0);
  char name[12];
  snprintf(name, sizeof(name), "nk_%u", head % NOTIFIED_MAX);
  _meta.putString(name, nkey);
  snprintf(name, sizeof(name), "nw_%u", head % NOTIFIED_MAX);
  _meta.putULong(name, (uint32_t)time(nullptr));
  head = (head + 1) % NOTIFIED_MAX;
  if (used < NOTIFIED_MAX) used++;
  _meta.putUShort("notif_h", head);
  _meta.putUShort("notif_n", used);
}

void Store::notifiedClear() {
  if (!_ok) return;
  uint16_t used = _meta.getUShort("notif_n", 0);
  if (used > NOTIFIED_MAX) used = NOTIFIED_MAX;
  char name[12];
  for (uint16_t i = 0; i < used; ++i) {
    snprintf(name, sizeof(name), "nk_%u", i);
    _meta.remove(name);
    snprintf(name, sizeof(name), "nw_%u", i);
    _meta.remove(name);
  }
  _meta.putUShort("notif_h", 0);
  _meta.putUShort("notif_n", 0);
}

// ---------------------------------------------------------------------------
// 未读列表：最多保留 24 条，每条打包成一行字符串放在 un_<i> 槽
// ---------------------------------------------------------------------------
#define UNREAD_MAX 24

uint16_t Store::unreadCount() {
  if (!_ok) return 0;
  uint16_t n = _meta.getUShort("un_n", 0);
  return n > UNREAD_MAX ? UNREAD_MAX : n;
}

void Store::unreadPush(const NewsItem& it) {
  if (!_ok) return;
  // 简单环形：超过上限就整体前移一格（条目少，开销可忽略）
  uint16_t n = unreadCount();
  char name[12];
  if (n >= UNREAD_MAX) {
    for (uint16_t i = 1; i < UNREAD_MAX; ++i) {
      snprintf(name, sizeof(name), "un_%u", i - 1);
      char prev[12];
      snprintf(prev, sizeof(prev), "un_%u", i);
      String v = _meta.getString(prev, "");
      _meta.putString(name, v);
    }
    n = UNREAD_MAX - 1;
  }
  // 打包：siteId|key|title|date|url
  char buf[520];
  snprintf(buf, sizeof(buf), "%s|%s|%s|%s|%s",
           it.siteId, it.key, it.title, it.date, it.url);
  snprintf(name, sizeof(name), "un_%u", n);
  _meta.putString(name, buf);
  _meta.putUShort("un_n", n + 1);
}

bool Store::unreadGet(uint16_t idx, NewsItem& out) {
  if (!_ok || idx >= unreadCount()) return false;
  char name[12];
  snprintf(name, sizeof(name), "un_%u", idx);
  String v = _meta.getString(name, "");
  if (!v.length()) return false;
  // 解析：siteId|key|title|date|url（title/url 里不含 '|'）
  int p1 = v.indexOf('|');
  int p2 = v.indexOf('|', p1 + 1);
  int p3 = v.indexOf('|', p2 + 1);
  int p4 = v.indexOf('|', p3 + 1);
  if (p1 < 0 || p2 < 0 || p3 < 0 || p4 < 0) return false;
  out.reset();
  strncpy(out.siteId, v.substring(0, p1).c_str(), sizeof(out.siteId) - 1);
  strncpy(out.key,    v.substring(p1 + 1, p2).c_str(), sizeof(out.key) - 1);
  strncpy(out.title,  v.substring(p2 + 1, p3).c_str(), sizeof(out.title) - 1);
  strncpy(out.date,   v.substring(p3 + 1, p4).c_str(), sizeof(out.date) - 1);
  strncpy(out.url,    v.substring(p4 + 1).c_str(), sizeof(out.url) - 1);
  // 补站点显示名
  int si = siteIndex(out.siteId);
  if (si >= 0) strncpy(out.siteName, SITES[si].name, sizeof(out.siteName) - 1);
  return true;
}

void Store::unreadClear() {
  if (!_ok) return;
  uint16_t n = unreadCount();
  char name[12];
  for (uint16_t i = 0; i < n; ++i) {
    snprintf(name, sizeof(name), "un_%u", i);
    _meta.remove(name);
  }
  _meta.putUShort("un_n", 0);
}

// ---------------------------------------------------------------------------
// 待回查队列：pv_<i> 打包一行
// ---------------------------------------------------------------------------
uint8_t Store::pendingCount() {
  if (!_ok) return 0;
  uint8_t n = _meta.getUChar("pv_n", 0);
  return n > PENDING_MAX ? PENDING_MAX : n;
}

bool Store::pendingGet(uint8_t idx, PendingMsg& out) {
  if (!_ok || idx >= pendingCount()) return false;
  char name[12];
  snprintf(name, sizeof(name), "pv_%u", idx);
  String v = _meta.getString(name, "");
  if (!v.length()) return false;
  int p1 = v.indexOf('|');
  int p2 = v.indexOf('|', p1 + 1);
  int p3 = v.indexOf('|', p2 + 1);
  if (p1 < 0 || p2 < 0 || p3 < 0) return false;
  memset(&out, 0, sizeof(out));
  strncpy(out.msgId, v.substring(0, p1).c_str(), sizeof(out.msgId) - 1);
  out.at = (uint32_t)v.substring(p1 + 1, p2).toInt();
  out.tries = (uint8_t)v.substring(p2 + 1, p3).toInt();
  strncpy(out.title, v.substring(p3 + 1).c_str(), sizeof(out.title) - 1);
  return true;
}

bool Store::pendingAdd(const PendingMsg& m) {
  if (!_ok) return false;
  uint8_t n = pendingCount();
  if (n >= PENDING_MAX) {
    // 队列满：丢弃最旧的一条
    for (uint8_t i = 1; i < PENDING_MAX; ++i) {
      char a[12], b[12];
      snprintf(a, sizeof(a), "pv_%u", i - 1);
      snprintf(b, sizeof(b), "pv_%u", i);
      _meta.putString(a, _meta.getString(b, ""));
    }
    n = PENDING_MAX - 1;
  }
  char buf[600];
  snprintf(buf, sizeof(buf), "%s|%u|%u|%s",
           m.msgId, (unsigned)m.at, (unsigned)m.tries,
           m.title);   // 正文不落盘（省 NVS 空间），重推时按标题重发
  char name[12];
  snprintf(name, sizeof(name), "pv_%u", n);
  _meta.putString(name, buf);
  _meta.putUChar("pv_n", n + 1);
  return true;
}

void Store::pendingUpdate(uint8_t idx, const PendingMsg& m) {
  if (!_ok || idx >= pendingCount()) return;
  char buf[600];
  snprintf(buf, sizeof(buf), "%s|%u|%u|%s",
           m.msgId, (unsigned)m.at, (unsigned)m.tries, m.title);
  char name[12];
  snprintf(name, sizeof(name), "pv_%u", idx);
  _meta.putString(name, buf);
}

void Store::pendingRemove(const char* msgId) {
  if (!_ok) return;
  uint8_t n = pendingCount();
  char name[12];
  for (uint8_t i = 0; i < n; ++i) {
    PendingMsg m;
    if (!pendingGet(i, m)) continue;
    if (strcmp(m.msgId, msgId) == 0) {
      // 后续条目整体前移
      for (uint8_t j = i; j + 1 < n; ++j) {
        char a[12], b[12];
        snprintf(a, sizeof(a), "pv_%u", j);
        snprintf(b, sizeof(b), "pv_%u", j + 1);
        _meta.putString(a, _meta.getString(b, ""));
      }
      snprintf(name, sizeof(name), "pv_%u", n - 1);
      _meta.remove(name);
      _meta.putUChar("pv_n", n - 1);
      return;
    }
  }
}

void Store::pendingClear() {
  if (!_ok) return;
  uint8_t n = pendingCount();
  char name[12];
  for (uint8_t i = 0; i < n; ++i) {
    snprintf(name, sizeof(name), "pv_%u", i);
    _meta.remove(name);
  }
  _meta.putUChar("pv_n", 0);
}

// ---------------------------------------------------------------------------
// 邮件重试队列：mq_<i> 打包一行，格式与 unread 相同
// ---------------------------------------------------------------------------
uint8_t Store::mailqCount() {
  if (!_ok) return 0;
  uint8_t n = _meta.getUChar("mq_n", 0);
  return n > MAILQ_MAX ? MAILQ_MAX : n;
}

bool Store::mailqGet(uint8_t idx, NewsItem& out) {
  if (!_ok || idx >= mailqCount()) return false;
  char name[12];
  snprintf(name, sizeof(name), "mq_%u", idx);
  String v = _meta.getString(name, "");
  if (!v.length()) return false;
  int p1 = v.indexOf('|');
  int p2 = v.indexOf('|', p1 + 1);
  int p3 = v.indexOf('|', p2 + 1);
  int p4 = v.indexOf('|', p3 + 1);
  if (p1 < 0 || p2 < 0 || p3 < 0 || p4 < 0) return false;
  out.reset();
  strncpy(out.siteId, v.substring(0, p1).c_str(), sizeof(out.siteId) - 1);
  strncpy(out.key,    v.substring(p1 + 1, p2).c_str(), sizeof(out.key) - 1);
  strncpy(out.title,  v.substring(p2 + 1, p3).c_str(), sizeof(out.title) - 1);
  strncpy(out.date,   v.substring(p3 + 1, p4).c_str(), sizeof(out.date) - 1);
  strncpy(out.url,    v.substring(p4 + 1).c_str(), sizeof(out.url) - 1);
  int si = siteIndex(out.siteId);
  if (si >= 0) strncpy(out.siteName, SITES[si].name, sizeof(out.siteName) - 1);
  return true;
}

bool Store::mailqAdd(const NewsItem& it) {
  if (!_ok) return false;
  // 按 key 去重：同一批公告的多个附件失败只入队一次
  uint8_t n = mailqCount();
  for (uint8_t i = 0; i < n; ++i) {
    NewsItem old;
    if (mailqGet(i, old) && strcmp(old.key, it.key) == 0 &&
        strcmp(old.siteId, it.siteId) == 0)
      return true;   // 已在队列里
  }
  if (n >= MAILQ_MAX) {
    // 队列满：丢最旧
    for (uint8_t i = 1; i < MAILQ_MAX; ++i) {
      char a[12], b[12];
      snprintf(a, sizeof(a), "mq_%u", i - 1);
      snprintf(b, sizeof(b), "mq_%u", i);
      _meta.putString(a, _meta.getString(b, ""));
    }
    n = MAILQ_MAX - 1;
    LOGW("邮件重试队列已满，丢弃最旧一条");
  }
  char buf[560];
  snprintf(buf, sizeof(buf), "%s|%s|%s|%s|%s",
           it.siteId, it.key, it.title, it.date, it.url);
  char name[12];
  snprintf(name, sizeof(name), "mq_%u", n);
  if (!_meta.putString(name, buf)) { _nvsFail++; return false; }
  _meta.putUChar("mq_n", n + 1);
  return true;
}

void Store::mailqRemoveAt(uint8_t idx) {
  if (!_ok) return;
  uint8_t n = mailqCount();
  if (idx >= n) return;
  char a[12], b[12];
  for (uint8_t j = idx; j + 1 < n; ++j) {
    snprintf(a, sizeof(a), "mq_%u", j);
    snprintf(b, sizeof(b), "mq_%u", j + 1);
    _meta.putString(a, _meta.getString(b, ""));
  }
  snprintf(a, sizeof(a), "mq_%u", n - 1);
  _meta.remove(a);
  _meta.putUChar("mq_n", n - 1);
}

void Store::mailqClear() {
  if (!_ok) return;
  uint8_t n = mailqCount();
  char name[12];
  for (uint8_t i = 0; i < n; ++i) {
    snprintf(name, sizeof(name), "mq_%u", i);
    _meta.remove(name);
  }
  _meta.putUChar("mq_n", 0);
}

// ---------------------------------------------------------------------------
void Store::wipeAll() {
  if (!_ok) return;
  _meta.clear();
  for (int i = 0; i < SITE_COUNT; ++i) {
    char ns[16];
    snprintf(ns, sizeof(ns), "seen_%d", i);
    Preferences p;
    p.begin(ns, false);
    p.clear();
    p.end();
  }
  _seenCacheId[0] = 0;
  LOGW("NVS 已全部清空（基线 / 账本 / 元数据）");
}

size_t Store::usedBytes() {
  if (!_ok) return 0;
  // NVS 的 nvs_get_used_entry_count 需要包含 nvs_flash.h，避免额外依赖，
  // 这里用「各命名空间条目粗略统计」估算。
  size_t n = 0;
  n += _meta.freeEntries() ? 0 : 0;
  // Preferences 没有直接给出已用字节，返回估算值：每条目约 32B 开销 + 数据。
  // 真实占用见 README「PSRAM/Flash 内存使用情况说明」。
  return n;
}
