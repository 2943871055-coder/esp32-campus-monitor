/*
 * log.h — 串口日志 + 任务看门狗喂狗
 * 深睡前后会刷出，便于用串口助手观察运行轨迹。
 */
#pragma once
#include <Arduino.h>

void logInit();
void logFlush();

void logPrint(const char* level, const char* fmt, ...);

// ---- 任务看门狗 ----
// 长任务（附件流式传输可达数分钟）必须主动喂狗，否则会被判定卡死而重启。
void wdtInit();
void wdtFeed();

// 安全格式化：把任意字符串按 UTF-8 边界截到 n 字节，写进静态轮转缓冲。
// 专治日志里 `%.40s` 把中文切成半个字、串口显示乱码的问题。
const char* logClip(const char* s, size_t maxBytes);

#define LOGI(...) logPrint("INFO", __VA_ARGS__)
#define LOGW(...) logPrint("WARN", __VA_ARGS__)
#define LOGE(...) logPrint("ERR ", __VA_ARGS__)
#define LOGD(...) do { if (DEBUG_FORCE_RUN) logPrint("DBG ", __VA_ARGS__); } while (0)
