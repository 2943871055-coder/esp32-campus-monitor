/*
 * mail.h — 流式 SMTP 发信（QQ 邮箱），支持多个任意大小附件且全程不落地
 * ---------------------------------------------------------------------------
 * 为什么不用现成库：ESP32_Mail_Client / EMailSender 都是「先把整个附件读进内存
 * 再 base64」，30 MiB 附件必然 OOM。本模块改成流式：
 *
 *     HTTP 读 8 KB → base64 编码 → 直接写进 SMTP DATA
 *
 * 内存占用与附件大小无关（约 12 KB 常量），所以 30 MiB、50 MiB 都一样跑。
 *
 * 【关键实测 2026-10-22】smtp.qq.com:465 的 EHLO 返回 SIZE = 73400320（70 MiB）。
 * 网上说的 25 MB 是网页端普通附件限制，不是 SMTP 通道限制。
 * 所以 30 MiB 原文件 base64 后约 40 MB，单封邮件即可发完。
 *
 * 本版按需求去掉 ntfy 人工回传通道：验证码一律本地识别，附件一律邮件送达。
 */
#pragma once

#include <Arduino.h>
#include <stddef.h>

// 附件数据源：把最多 maxLen 字节写入 buf，返回实际写入字节数；返回 0 表示流结束。
// 实现方（HTTP 下载）负责自己的超时与重试。
typedef size_t (*MailSourceFn)(uint8_t* buf, size_t maxLen, void* ctx);

struct MailResult {
  bool ok;
  char detail[200];
};

// 一个待发送的附件（流式，不占内存）
struct MailAttachment {
  const char* name;      // 显示文件名（可含中文，内部做 RFC2047 编码）
  const char* mime;      // 如 "application/pdf"；空则 application/octet-stream
  size_t      len;       // 声明字节数（仅日志/进度，0=未知）
  MailSourceFn fn;       // 数据源
  void*       ctx;
};

// 发一封邮件：正文 + 0..N 个附件。附件按顺序流式写入，一条公告一封邮件。
MailResult mailSend(const char* subject, const char* text,
                    const MailAttachment* atts, int nAtt);

// 只发正文（nAtt=0 的便捷包装）
MailResult mailSendText(const char* subject, const char* text);

// 通道自检
MailResult mailSelfTest();
