/*
 * push.h — 公告推送（移植 campus_watcher.py 的推送层）
 * ---------------------------------------------------------------------------
 * 通道：Qmsg（推到 QQ）优先，失败自动改用 Server酱（推到微信）兜底。
 *
 * 完整保留了原程序为解决「接口说成功、实际收不到」而做的三层防线：
 *   ① 标题与正文严格分属不同消息（正文被拦不连累标题）
 *   ② 推送文案脱敏（手机号 / 长数字串 / URL 变形，规避 Qmsg 内容风控）
 *   ③ 推送后回查投递状态 → 判定违规则分级降敏重推（语义替换→通用插散）
 *
 * 差别：原程序用 Python 线程常驻；这里因为要深度睡眠，改成
 * 「每次醒来跑一轮」的过程式实现，状态落 NVS（见 storage 的 pending 队列）。
 */
#pragma once

#include <Arduino.h>
#include "storage.h"

// 一次推送的整体结果
struct PushResult {
  bool     ok;          // 是否全部送达
  uint8_t  sentPages;   // 成功发出的消息条数
  uint8_t  totalPages;  // 计划发出的消息条数
  char     detail[220]; // 说明（写入日志/串口）
};

// 推送一批新公告。
//   items      新公告数组
//   n          条数
//   bodies     可选：与 items 对应的正文（可为 nullptr）
// 内含分页、脱敏、Qmsg→Server酱 兜底、限流重试。
PushResult pushNews(const NewsItem* items, uint16_t n,
                    const char (*bodies)[BODY_CHARS_MAX + 8]);

// 回查待确认消息：把被判违规/失败的消息用降敏文案重推。
// 返回本轮处理条数（用于日志）。
uint8_t verifyPendingPushes();

// 推送通道自检：发一条测试消息，把结果写进 detail。
PushResult pushTest();

// 通用通知：自定义标题 + 正文，Qmsg 优先、Server酱兜底。
// 用于 NTFY 远程指令的执行回执（插座开关 / 模式切换）。
PushResult pushText(const char* title, const char* text);

// 心跳简报：每天第一次检测后发一条运行状态（走 Qmsg，失败自动 Server酱兜底）。
// 收不到心跳 = 设备离线/断电/断网/卡死，是最主要的无人值守可观测性手段。
PushResult pushHeartbeat(const char* text);

// 微信（Server酱）通道自检：发一条测试消息，结果写入 msgOut。
bool weixinTest(String& msgOut);

// ---- 内部暴露给 main 的辅助 ----
// 通用插散：每个汉字后插可见符号，破坏平台子串匹配（对应 spread_text）
void spreadText(const char* in, char* out, size_t outLen, const char* mark);
// 分级降敏（对应 desensitize）
void desensitize(const char* in, char* out, size_t outLen, uint8_t level);
// 推送文案脱敏（对应 sanitize_for_push）
void sanitizeForPush(const char* in, char* out, size_t outLen);
