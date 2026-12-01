// UTF-8 安全截断 —— 修「QQ 推送中文乱码」的基础设施
//
// 病根：中文一个字 3 字节。任何按字节截断（memcpy 到第 N 字节、strncpy、
// String::substring）都可能切在字符中间，产生 U+FFFD 替换符或孤立续字节，
// 在 QQ 里显示成乱码。
//
// 本模块所有函数都保证返回的位置落在 UTF-8 字符边界上。

#pragma once
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// 是否是 UTF-8 字符的起始字节（续字节形如 10xxxxxx）
static inline bool utf8IsLead(uint8_t b) { return (b & 0xC0) != 0x80; }

// 把 s 截到不超过 maxBytes 字节，且不切断字符。返回实际字节数。
// 若 s 本身不超长，返回 strlen(s)。
size_t utf8SafeCut(const char* s, size_t maxBytes);

// 统计字符数（不是字节数）
size_t utf8Len(const char* s);

// 按字符数截断，返回字节数（停在字符边界上）
size_t utf8CutChars(const char* s, size_t maxChars);

// 安全的 strncpy：保证目标串以字符边界结尾，且不越界
void utf8Copy(char* dst, size_t dstSize, const char* src);

// 检查字节流是否是合法 UTF-8（用于自检和测试）
bool utf8Valid(const char* s, size_t len);

#ifdef __cplusplus
}
#endif
