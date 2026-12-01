/*
 * mqttchan.cpp — MQTT 指令/状态通道实现
 */
#include "mqttchan.h"
#include "config.h"
#include "log.h"

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>

static WiFiClientSecure s_tls;
static WiFiClient       s_plain;
static PubSubClient     s_mq;

static void (*s_cb)(const char*, const char*) = nullptr;
static uint32_t s_nextTry = 0;
static uint8_t  s_fail = 0;
#if MQTT_USE_TLS
static bool     s_useTls = true;
static uint16_t s_port = MQTT_PORT_TLS;
#else
static bool     s_useTls = false;
static uint16_t s_port = MQTT_PORT;
#endif
static char     s_lastErr[80] = {0};
static uint32_t s_msgSeq = 0;
static uint32_t s_disableUntil = 0;   // 连续失败后停用到这个时刻（毫秒）

static void setErr(const char* msg) {
  strncpy(s_lastErr, msg, sizeof(s_lastErr) - 1);
  s_lastErr[sizeof(s_lastErr) - 1] = 0;
}

// ---------------------------------------------------------------------------
// 收到指令：payload 不是以 0 结尾的，先拷一份
// ---------------------------------------------------------------------------
static void onMessage(char* topic, uint8_t* payload, unsigned int len) {
  (void)topic;
  if (!s_cb) return;

  static char msg[600];
  if (len >= sizeof(msg)) len = sizeof(msg) - 1;
  memcpy(msg, payload, len);
  msg[len] = 0;

  // 去掉首尾空白
  char* p = msg;
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
  size_t n = strlen(p);
  while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == '\t' ||
                   p[n - 1] == '\r' || p[n - 1] == '\n')) {
    p[--n] = 0;
  }
  if (!*p) return;

  char id[32];
  snprintf(id, sizeof(id), "m%lu", (unsigned long)(++s_msgSeq));
  LOGI("MQTT 指令 %s", p);
  s_cb(p, id);
}

// ---------------------------------------------------------------------------
void mqttSetCallback(void (*cb)(const char*, const char*)) {
  s_cb = cb;
}

void mqttBegin() {
  s_tls.setInsecure();          // 个人项目：省 RAM，也省证书过期的心
  s_tls.setTimeout(8000);

  s_mq.setCallback(onMessage);
  s_mq.setKeepAlive(45);
  s_mq.setBufferSize(MQTT_BUF_SIZE);

  s_fail = 0;
#if MQTT_USE_TLS
  s_useTls = true;
  s_port = MQTT_PORT_TLS;
#else
  s_useTls = false;
  s_port = MQTT_PORT;
#endif
  s_nextTry = 0;

  LOGI("MQTT：%s:%u（%s）  指令=%s", MQTT_HOST, (unsigned)s_port,
       s_useTls ? "TLS" : "明文", MQTT_TOPIC_CMD);
  LOGI("MQTT：状态=%s", MQTT_TOPIC_STATUS);
}

bool mqttConnected() { return s_mq.connected(); }

// 校园网通常只放行 80/443，1883/8883 会被直接丢弃（表现为 rc=-2）。
// 连续失败到阈值就停用 10 分钟，期间指令/回执全部走 ntfy 回落通道。
bool mqttUsable() { return s_mq.connected(); }

// ---------------------------------------------------------------------------
static bool doConnect() {
  s_tls.stop();
  s_plain.stop();

  if (s_useTls) s_mq.setClient(s_tls);
  else          s_mq.setClient(s_plain);
  s_mq.setServer(MQTT_HOST, s_port);

  bool ok = s_mq.connect(MQTT_CLIENT_ID);
  if (!ok) {
    char m[120];
    IPAddress ip;
    bool dns = WiFi.hostByName(MQTT_HOST, ip);
    snprintf(m, sizeof(m), "MQTT 连接失败 rc=%d（%s:%u，DNS=%s，堆=%u）",
             s_mq.state(), MQTT_HOST, (unsigned)s_port,
             dns ? ip.toString().c_str() : "解析失败",
             (unsigned)ESP.getFreeHeap());
    setErr(m);
    LOGE("%s", m);
    return false;
  }

  s_mq.subscribe(MQTT_TOPIC_CMD, 1);   // QoS1：掉线期间的指令由 broker 补发
  LOGI("MQTT 已连接（%s:%u，%s），已订阅指令", MQTT_HOST, (unsigned)s_port,
       s_useTls ? "TLS" : "明文");
  return true;
}

void mqttPump() {
#if MQTT_ENABLE
  if (WiFi.status() != WL_CONNECTED) return;
  if (millis() < s_disableUntil) return;

  if (!s_mq.connected()) {
    if (millis() < s_nextTry) return;
    if (doConnect()) {
      s_fail = 0;
      s_disableUntil = 0;
    } else {
      s_fail++;
#if MQTT_USE_TLS
      // TLS 连续失败 → 换明文端口再试（个别网络会拦 8883）
      if (s_fail >= 4 && s_useTls) {
        s_useTls = false;
        s_port = MQTT_PORT;
        LOGW("MQTT TLS 连续失败，回落明文 %u 端口", (unsigned)MQTT_PORT);
      }
#endif
      if (s_fail >= 5) {
        s_disableUntil = millis() + 600000UL;   // 停用 10 分钟，改用 ntfy
        s_fail = 0;
        LOGW("MQTT 端口被当前网络拦截，10 分钟内走 ntfy 回落通道");
      }
      s_nextTry = millis() + (s_fail < 3 ? 3000UL : 15000UL);
    }
    return;
  }

  s_mq.loop();   // 收消息 + 心跳
#endif
}

bool mqttPublishStatus(const char* json) {
#if MQTT_ENABLE
  if (!json || !json[0]) return false;
  if (!s_mq.connected()) {
    setErr("MQTT 未连接，状态未发布");
    return false;
  }
  bool ok = s_mq.publish(MQTT_TOPIC_STATUS, json, false);
  if (!ok) setErr("MQTT publish 失败（缓冲不足或连接已断）");
  return ok;
#else
  (void)json;
  return false;
#endif
}

bool mqttPublishCmd(const char* text) {
#if MQTT_ENABLE
  if (!text || !text[0]) return false;
  if (!s_mq.connected()) return false;
  return s_mq.publish(MQTT_TOPIC_CMD, text, false);
#else
  (void)text;
  return false;
#endif
}

const char* mqttLastError() { return s_lastErr; }
