/*
 * plug.cpp — 易微联 zx 广播协议编码与发送
 * ---------------------------------------------------------------------------
 * 24 字节载荷：
 *   [0..5]   固定头 EE 1B C8 78 F6 4A
 *   [6..21]  commodData 16B 与全局 KEY 循环 XOR
 *   [22..23] CRC16-CCITT(init=0x5555, poly=0x1021) 小端
 *
 * commodData（16B）：
 *   [0]=5  [1]=3(VERSION)  [2]=count(防重放)  [3..6]=ADDR
 *   [7..11] = (buf8[0..4]) ^ rand
 *   [12..14]= rand  [15]=rand
 *
 * buf8[0..4] = [1, cmd, p0, p1, p2]，cmd=16
 *   p = [1,255,0] 全开 / [0,255,0] 全关 / [2,0,0] 翻转
 *
 * CRC 覆盖范围（关键，已用真实样本验证）：
 *   [5,3,count] + ADDR + [1,cmd] + params + [0,0,0,rand]
 */
#include "plug.h"
#include "config.h"
#include "log.h"

#if ENABLE_PLUG

#include <BLEDevice.h>
#include <BLEAdvertising.h>
#include <Preferences.h>
#include <esp_system.h>

static const uint8_t ZX_HEADER[6] = {0xEE, 0x1B, 0xC8, 0x78, 0xF6, 0x4A};
static const uint8_t ZX_KEY[16] = {
  0x41, 0x92, 0x53, 0x2A, 0xFC, 0xAB, 0xCE, 0x26,
  0x0D, 0x1E, 0x99, 0x78, 0x00, 0x22, 0x99, 0xDE
};
static const uint8_t ZX_ADDR[4] = {0xA0, 0x6C, 0x75, 0x10};
static const uint8_t ZX_CMD_SWITCH = 16;

static bool                 s_bleReady = false;
static bool                 s_countLoaded = false;
static BLEAdvertising*      s_adv = nullptr;
static Preferences          s_prefs;
static uint32_t             s_count = PLUG_COUNT_START;
static int8_t               s_power = -1;   // -1 未知 / 0 关 / 1 开
static char                 s_lastErr[96] = {0};

static void setErr(const char* msg) {
  strncpy(s_lastErr, msg, sizeof(s_lastErr) - 1);
  s_lastErr[sizeof(s_lastErr) - 1] = 0;
  LOGE("插座：%s", msg);
}

// ---------------------------------------------------------------------------
// CRC16-CCITT（MSB first，init 0x5555，poly 0x1021）
// ---------------------------------------------------------------------------
static uint16_t zxCrc16(const uint8_t* d, size_t n) {
  uint16_t crc = 0x5555;
  for (size_t i = 0; i < n; i++) {
    crc ^= (uint16_t)d[i] << 8;
    for (int j = 0; j < 8; j++) {
      crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
  }
  return crc;
}

static void xorKey(uint8_t* data, size_t n) {
  for (size_t i = 0; i < n; i++) data[i] ^= ZX_KEY[i % 16];
}

// ---------------------------------------------------------------------------
// 构造 24 字节广播载荷
// ---------------------------------------------------------------------------
static void buildPacket(uint8_t count, uint8_t p0, uint8_t p1, uint8_t p2,
                        uint8_t out[24]) {
  uint8_t rand = (uint8_t)(esp_random() & 0xFF);

  // buf8 前 5 字节
  uint8_t b5[5] = {1, ZX_CMD_SWITCH, p0, p1, p2};

  // 密文前的 16 字节明文
  uint8_t plain[16];
  plain[0] = 5;
  plain[1] = 3;                       // VERSION
  plain[2] = count;
  memcpy(plain + 3, ZX_ADDR, 4);
  for (int i = 0; i < 5; i++) plain[7 + i] = (uint8_t)(b5[i] ^ rand);
  plain[12] = rand;
  plain[13] = rand;
  plain[14] = rand;
  plain[15] = rand;

  // CRC 输入（覆盖前状态）
  uint8_t crcIn[16];
  crcIn[0] = 5;
  crcIn[1] = 3;
  crcIn[2] = count;
  memcpy(crcIn + 3, ZX_ADDR, 4);
  crcIn[7] = 1;
  crcIn[8] = ZX_CMD_SWITCH;
  crcIn[9] = p0;
  crcIn[10] = p1;
  crcIn[11] = p2;
  crcIn[12] = 0;
  crcIn[13] = 0;
  crcIn[14] = 0;
  crcIn[15] = rand;
  uint16_t crc = zxCrc16(crcIn, 16);

  memcpy(out, ZX_HEADER, 6);
  uint8_t enc[16];
  memcpy(enc, plain, 16);
  xorKey(enc, 16);
  memcpy(out + 6, enc, 16);
  out[22] = (uint8_t)(crc & 0xFF);   // 小端
  out[23] = (uint8_t)(crc >> 8);
}

// ---------------------------------------------------------------------------
// count 持久化
//   BLE 协议栈首次初始化后常驻（实测 deinit 后无法重建），
//   每次指令只更新 count，避免重复初始化。
// ---------------------------------------------------------------------------
static void plugLoadCountOnce() {
  if (s_countLoaded) return;
  s_countLoaded = true;
  if (s_prefs.begin("zx", false)) {
    uint32_t saved = s_prefs.getUInt("count", 0xFFFFFFFFu);
    if (saved == 0xFFFFFFFFu) {
      s_count = PLUG_COUNT_START;
    } else {
      // 上一轮已经发到 saved。插座只接受比它见过更大的 count，
      // 这里往上跳 16（覆盖掉电时最多丢的十几帧）；8 位回绕由插座自行处理。
      s_count = (saved + 16) & 0xFF;
    }
    s_prefs.putUInt("count", s_count);
    s_power = (int8_t)s_prefs.getInt("power", -1);
    s_prefs.end();
    LOGI("插座 count 起点 %u，已知电源状态 %s", (unsigned)s_count, plugStateName());
  } else {
    s_count = PLUG_COUNT_START;
    LOGW("插座 count 的 NVS 打不开，使用临时值 %u", (unsigned)s_count);
  }
}

static void plugSaveCount() {
  if (s_prefs.begin("zx", false)) {
    s_prefs.putUInt("count", s_count);
    s_prefs.putInt("power", s_power);
    s_prefs.end();
  }
}

// ---------------------------------------------------------------------------
// 初始化 / 释放
// ---------------------------------------------------------------------------
void plugInit() {
  if (s_bleReady) return;
  plugLoadCountOnce();

  BLEDevice::init(PLUG_BLE_NAME);
  s_adv = BLEDevice::getAdvertising();
  if (!s_adv) {
    setErr("取不到 BLEAdvertising 实例");
    return;
  }
  s_adv->setScanResponse(false);
  s_adv->setMinPreferred(0x20);       // 约 20ms 广播间隔，提高到达率
  s_bleReady = true;
  LOGI("插座 BLE 广播已就绪（空闲堆 %u）", (unsigned)ESP.getFreeHeap());
}

void plugStateInit() {
  plugLoadCountOnce();
}

void plugRelease() {
  if (!s_bleReady) return;
  if (s_adv) s_adv->stop();
  s_adv = nullptr;
  // ★ 关键：deinit(false) 不释放 BT 控制器内存，因此还能再次 init；
  //   deinit(true) 会 btMemRelease，之后 init 直接报
  //   "BLE memory has been released. Cannot initialize BLE."（实测）。
  //   deinit(false) 仍会释放 Bluedroid 主机侧的大块内存，给 TLS 留出余量。
  BLEDevice::deinit(false);
  s_bleReady = false;
  LOGI("BLE 已停用（空闲堆 %u）", (unsigned)ESP.getFreeHeap());
}

void plugBootOn() {
#if PLUG_ON_AT_BOOT
  LOGI("插座默认开启：发送全开广播");
  plugOn();
#endif
}

// ---------------------------------------------------------------------------
// 发送一帧指令（连发 PLUG_ADV_BURST 次）
// ---------------------------------------------------------------------------
static bool plugSend(uint8_t p0, uint8_t p1, uint8_t p2, const char* label) {
  if (!s_bleReady || !s_adv) {
    setErr("BLE 未就绪");
    return false;
  }

  s_lastErr[0] = 0;
  uint8_t pkt[24];
  for (int i = 0; i < PLUG_ADV_BURST; i++) {
    s_count = (s_count + 1) & 0xFF;
    buildPacket((uint8_t)s_count, p0, p1, p2, pkt);

    // 厂商数据 = companyId 0x00FF（小端 FF 00）+ 24 字节
    uint8_t mfd[26];
    mfd[0] = 0xFF;
    mfd[1] = 0x00;
    memcpy(mfd + 2, pkt, 24);

    s_adv->stop();
    BLEAdvertisementData d;
    d.setFlags(0x06);
    d.setManufacturerData(String((const char*)mfd, sizeof(mfd)));
    s_adv->setAdvertisementData(d);
    s_adv->start();
    delay(PLUG_ADV_GAP_MS);
    s_adv->stop();
    delay(10);
  }

  delay(PLUG_WAIT_AFTER_MS);
  LOGI("插座指令已广播：%s（count=%u，共 %d 帧）",
       label, (unsigned)s_count, PLUG_ADV_BURST);
  return true;
}

// ---------------------------------------------------------------------------
// 对外接口（每次调用：初始化 → 发送 → 落盘 count → 释放）
// ---------------------------------------------------------------------------
bool plugOn() {
  plugInit();
  if (!s_bleReady) return false;
#if PLUG_USE_EXPLICIT
  // 两种参数写法都发一遍，覆盖不同固件版本的语义：
  //   [1,0,0]   = 单通道立即开（turnOn）
  //   [1,255,0] = 全部通道开（getAllOnOffDeviceDelaySetting）
  bool a = plugSend(1, 0, 0, "开启(单通道)");
  bool b = plugSend(1, 255, 0, "开启(全通道)");
  bool ok = a || b;
#else
  bool ok = plugSend(2, 0, 0, "翻转");
#endif
  if (ok) s_power = 1;
  plugSaveCount();
  plugRelease();          // 只停广播与主机栈，控制器内存保留
  return ok;
}

bool plugOff() {
  plugInit();
  if (!s_bleReady) return false;
#if PLUG_USE_EXPLICIT
  bool a = plugSend(0, 0, 0, "关闭(单通道)");
  bool b = plugSend(0, 255, 0, "关闭(全通道)");
  bool ok = a || b;
#else
  bool ok = plugSend(2, 0, 0, "翻转");
#endif
  if (ok) s_power = 0;
  plugSaveCount();
  plugRelease();
  return ok;
}

bool plugToggle() {
  plugInit();
  if (!s_bleReady) return false;
  bool ok = plugSend(2, 0, 0, "翻转");
  if (ok && s_power == 1)      s_power = 0;
  else if (ok && s_power == 0) s_power = 1;
  plugSaveCount();
  plugRelease();
  return ok;
}

const char* plugLastError() { return s_lastErr; }

const char* plugStateName() {
  return (s_power == 1) ? "ON" : (s_power == 0) ? "OFF" : "UNKNOWN";
}

bool plugSelfTest() {
  plugInit();
  bool ok = s_bleReady;
  plugRelease();
  return ok;
}

void plugDumpState() {
  plugLoadCountOnce();
  LOGI("插座状态：BLE=%s count=%u 最近错误=%s",
       s_bleReady ? "已就绪（常驻）" : "未初始化（首次指令时自动初始化）",
       (unsigned)s_count, s_lastErr[0] ? s_lastErr : "无");
}

#else  // ENABLE_PLUG == 0

void plugInit() {}
void plugStateInit() {}
void plugRelease() {}
void plugBootOn() {}
bool plugOn() { return false; }
bool plugOff() { return false; }
bool plugToggle() { return false; }
const char* plugLastError() { return "插座功能已禁用"; }
const char* plugStateName() { return "UNKNOWN"; }
bool plugSelfTest() { return false; }
void plugDumpState() { LOGI("插座功能已禁用"); }

#endif
