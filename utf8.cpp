#include "utf8.h"
#include <string.h>

size_t utf8SafeCut(const char* s, size_t maxBytes) {
    if (!s) return 0;
    size_t n = strlen(s);
    if (n <= maxBytes) return n;
    size_t i = maxBytes;
    // 往回退，直到落在一个字符的起始字节上
    while (i > 0 && !utf8IsLead((uint8_t)s[i])) i--;
    return i;
}

size_t utf8Len(const char* s) {
    if (!s) return 0;
    size_t c = 0;
    for (const uint8_t* p = (const uint8_t*)s; *p; ++p)
        if (utf8IsLead(*p)) c++;
    return c;
}

size_t utf8CutChars(const char* s, size_t maxChars) {
    if (!s) return 0;
    size_t c = 0, i = 0;
    while (s[i]) {
        if (utf8IsLead((uint8_t)s[i])) {
            if (c == maxChars) break;   // 停在第 maxChars 个字符之后的下一个起始字节
            c++;
        }
        i++;
    }
    return i;
}

void utf8Copy(char* dst, size_t dstSize, const char* src) {
    if (!dst || dstSize == 0) return;
    if (!src) { dst[0] = 0; return; }
    size_t n = utf8SafeCut(src, dstSize - 1);
    memcpy(dst, src, n);
    dst[n] = 0;
}

bool utf8Valid(const char* s, size_t len) {
    if (!s) return false;
    size_t i = 0;
    while (i < len) {
        uint8_t c = (uint8_t)s[i];
        if (c < 0x80) { i++; continue; }
        int need;
        uint32_t cp;
        if ((c & 0xE0) == 0xC0) { need = 1; cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { need = 2; cp = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { need = 3; cp = c & 0x07; }
        else return false;                       // 非法起始字节
        if (i + need >= len + 1) return false;   // 截断
        for (int k = 1; k <= need; k++) {
            if (i + k >= len) return false;
            uint8_t cc = (uint8_t)s[i + k];
            if ((cc & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (cc & 0x3F);
        }
        // 拒绝过长编码与代理区
        if (need == 1 && cp < 0x80) return false;
        if (need == 2 && cp < 0x800) return false;
        if (need == 3 && cp < 0x10000) return false;
        if (cp >= 0xD800 && cp <= 0xDFFF) return false;
        i += need + 1;
    }
    return true;
}
