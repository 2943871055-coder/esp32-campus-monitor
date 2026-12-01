/*
 * attachment.h — 教学管理附件流式下载（含验证码本地识别）
 * ---------------------------------------------------------------------------
 * 特点：
 *   · 全程流式，内存占用与附件大小无关（30 MiB 也只占 8 KB 缓冲）
 *   · 验证码在本机识别（captcha_ocr），不依赖 ntfy 人工回传
 *   · 自己维护 JSESSIONID Cookie（验证码与会话绑定）
 *   · 支持 Content-Length 与 chunked 两种传输方式
 *
 * 典型用法：
 *   AttStream s;
 *   if (attOpen(url, referer, &s, why, sizeof(why))) {
 *       MailAttachment a = { name, mime, s.contentLen, attRead, &s };
 *       mailSend(subject, body, &a, 1);
 *       attClose(&s);
 *   }
 */
#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <WiFiClientSecure.h>

struct AttStream {
    WiFiClientSecure* tls = nullptr;
    bool     chunked = false;
    long     contentLen = -1;    // -1 表示未知（chunked 或无 Content-Length）
    size_t   got = 0;            // 已读出字节
    size_t   chunkLeft = 0;      // chunked 剩余
    bool     done = false;
    bool     isHtml = false;     // 打开时判定为网页（验证码/拦截页）
    char     contentType[64] = {0};
    // 文件尾部滚动缓冲（供完整性校验用：PDF 查 %%EOF，ZIP 查 EOCD）
    uint8_t  tail[32] = {0};
    uint8_t  tailN = 0;
};

// 打开附件。成功返回 true 并填好 s（此时尚未读取任何正文数据）。
// 若返回 false，why 里写明原因（验证码识别失败 / 被拦截 / 连接失败等）。
bool attOpen(const char* url, const char* referer,
             AttStream* s, char* why, size_t whyLen);

// 流式读取（签名符合 MailSourceFn，可直接当附件数据源用）
size_t attRead(uint8_t* buf, size_t maxLen, void* ctx);

// 关闭并释放连接
void attClose(AttStream* s);

// 文件尾部完整性校验（对应原项目 trailer 检查）：
//   · .pdf           必须以 "%%EOF" 结尾（允许末尾空白）
//   · .zip/.docx/.xlsx/.pptx  必须含 EOCD 签名 "PK\x05\x06"
//   · 其它类型不校验（没有可靠的尾标记）
// 必须在流读完后调用。返回 true = 通过（或该类型无需校验）。
bool attVerifyTrailer(AttStream* s, const char* fileName);

// 单独取一张验证码并识别（调试/自检用）。返回识别到的 4 位数字，失败返回空串。
bool attCaptchaSelfTest(char* out4);

// 根据文件名猜 MIME（供邮件用）
const char* attGuessMime(const char* name);

// 一个附件链接
struct AttLink {
    char url[512];
    char name[160];
};

// 从详情页 HTML 里提取附件（download.jsp 链接）。
// 只在 <a> 标签范围内匹配，避免把 CSS/JS 里的 download.jsp 字样误判成附件
// （10-09 真机踩过这个坑）。返回提取到的数量。
int attExtract(const char* html, const char* baseUrl, AttLink* out, int maxN);
