/*
 * ntfy.h — ntfy 指令通道（手机异地发消息 → ESP32 收指令）
 * ---------------------------------------------------------------------------
 * 为什么用「轮询」而不是「长连接」：
 *   ntfy 支持 /json 长连接（NDJSON 流），但 ESP32 同时跑 WiFi(TLS) + BLE 时，
 *   长连接容易被 NAT/AP 静默掐断，且 TLS 长连接占内存、断线难察觉。
 *   ntfy 的 poll 模式（?poll=1&since=<id>）每次只取新消息后立即关连接，
 *   代码简单、内存低、断线自愈，代价是 3~5 秒延迟——远程开个插座完全够用。
 */
#pragma once

#include <Arduino.h>

// 初始化（只做一次配置检查，不联网）
void ntfyBegin();

// 清空消息游标（冷启动/复位时调用，避免把断电前的旧指令再执行一遍）
void ntfyResetCursor();

// 拉取一次新消息。收到指令时通过回调抛出（可能一次返回多条，按顺序回调）。
// 返回本次拉取到的消息条数；-1 表示网络/HTTP 失败。
int ntfyPoll(void (*onMessage)(const char* msg, const char* id));

// 往同一个 topic 发一条文本（用于回执「已开/已关」）
bool ntfyPublish(const char* text);

// 把指令回执 / 运行状态发到 status topic（安卓 App 订阅它显示状态）。
//   type   : "reply"（指令回执）或 "state"（状态查询/开机）
//   mode   : "WAKE" / "SLEEP"
//   plug   : "ON" / "OFF" / "UNKNOWN"
// 失败只记日志，不影响主流程。
void ntfyStatus(const char* type, const char* mode, const char* cmd,
                bool ok, const char* plug, const char* msg);

// 直接把一段完整 JSON 发到 status topic（定时列表、自检等结构化状态用）
void ntfyStatusJson(const char* json);

// 冲刷状态回执队列（遇到 429 时排队，额度恢复后自动补发）
void ntfyStatusFlush(bool force);

// 最近一次错误
const char* ntfyLastError();
