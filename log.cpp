/*
 * log.cpp
 */
#include "log.h"
#include "config.h"
#include "utf8.h"
#include <stdarg.h>
#include <esp_task_wdt.h>

void logInit() {
  // 串口在 ESP32 Arduino 内核里通常已自动初始化；这里确保波特率正确。
  Serial.begin(SERIAL_BAUD);
  delay(30);
}

// ---------------------------------------------------------------------------
// 任务看门狗
//
// Arduino-ESP32 默认只把 idle task 放进 WDT，主任务（loopTask）不在里面，
// 所以卡死在网络等待时不会自动重启。这里显式把自己加进去。
//
// 超时给 120 秒：正常单步最长是「抓一个站点 20 秒」或「附件单块读 60 秒」，
// 都在阈值内；真正卡死（DNS 挂起、TLS 握手死锁）会被捕获。
// 长任务（30 MiB 附件传输 7~8 分钟）靠循环里 wdtFeed() 保活。
// ---------------------------------------------------------------------------
void wdtInit() {
#if WDT_TIMEOUT_SEC > 0
  esp_task_wdt_config_t cfg = {
      .timeout_ms = (uint32_t)WDT_TIMEOUT_SEC * 1000,
      .idle_core_mask = 0,
      .trigger_panic = true,
  };
  esp_err_t e = esp_task_wdt_init(&cfg);
  if (e == ESP_ERR_INVALID_STATE) {
    // 核心已经初始化过（默认 5 秒），改成我们的超时
    e = esp_task_wdt_reconfigure(&cfg);
  }
  if (e != ESP_OK) {
    Serial.printf("[WARN] 看门狗配置失败：%d\n", (int)e);
  }
  esp_err_t a = esp_task_wdt_add(NULL);
  if (a != ESP_OK && a != ESP_ERR_INVALID_ARG) {
    Serial.printf("[WARN] 加入看门狗失败：%d\n", (int)a);
  }
#endif
}

void wdtFeed() {
#if WDT_TIMEOUT_SEC > 0
  esp_task_wdt_reset();
#endif
}

// ---------------------------------------------------------------------------
// 日志用的安全截断
// ---------------------------------------------------------------------------
// 用 `%.40s` 打中文标题时，printf 按**字节**截断，正好切在 3 字节汉字的中间，
// 串口就会冒出 `\xE5\x85` 这种半个字符（显示成乱码或问号）。
// 这个函数返回一个按字符边界截断的静态缓冲，直接当 %s 用。
const char* logClip(const char* s, size_t maxBytes) {
  static char ring[4][200];
  static uint8_t idx = 0;
  char* out = ring[idx];
  idx = (idx + 1) & 3;
  if (!s) { out[0] = 0; return out; }
  size_t cap = maxBytes < sizeof(ring[0]) ? maxBytes : sizeof(ring[0]) - 1;
  utf8Copy(out, cap + 1, s);
  return out;
}

void logPrint(const char* level, const char* fmt, ...) {
  char body[400];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(body, sizeof(body), fmt, ap);
  va_end(ap);

  // 万一 fmt 里还是用了 %.Ns 把字符切坏了，这里兜一层：
  // 去掉结尾不完整的 UTF-8 序列，避免串口出现半个汉字。
  size_t n = strlen(body);
  while (n > 0 && !utf8Valid(body, n)) {
    n--;
    body[n] = 0;
  }

  Serial.printf("[%7lu][%s] %s\n", (unsigned long)millis(), level, body);
  Serial.flush();
}

void logFlush() {
  Serial.flush();
}
