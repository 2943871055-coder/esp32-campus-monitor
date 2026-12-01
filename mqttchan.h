/*
 * mqttchan.h — MQTT 指令通道（替代 ntfy 的 429 限流通道）
 * ---------------------------------------------------------------------------
 * 一条长连接同时承担两件事：
 *   · 订阅 cmd topic    —— 手机发的指令即时到达（不用轮询、不耗配额）
 *   · 发布 status topic —— 指令回执 / 状态 JSON 即时推给 App
 * TLS 优先（8883）；连续失败会回落到明文 1883（校园网/宿舍路由偶发拦 TLS）。
 */
#pragma once

#include <Arduino.h>

// 注册指令回调（收到 cmd topic 消息时调用）。传 nullptr 表示暂不处理。
void mqttSetCallback(void (*cb)(const char* msg, const char* id));

// 初始化（只做配置，不联网）
void mqttBegin();

// 维持长连接：断线重连（带退避）、收消息、心跳。需要被主循环高频调用。
void mqttPump();

bool mqttConnected();

// 连续失败后会被临时停用（交给 ntfy 回落通道），此时返回 false
bool mqttUsable();

// 往 status topic 发一段 JSON。未连接时返回 false 并记日志。
bool mqttPublishStatus(const char* json);

// 往 cmd topic 发一段文本（回执兜底用，App 一般不订阅它）
bool mqttPublishCmd(const char* text);

const char* mqttLastError();
