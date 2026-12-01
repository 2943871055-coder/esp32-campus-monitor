/*
 * attachment.cpp — 教学管理附件流式下载 + 验证码本地识别
 */
#include "attachment.h"
#include "config.h"
#include "log.h"
#include "captcha_ocr.h"
#include "utf8.h"
#include "newscfg.h"

#include <TJpg_Decoder.h>
#include <string.h>
#include <stdlib.h>

// 验证码会话 Cookie（JSESSIONID），验证码与下载必须同一个会话
static char s_cookie[300] = {0};

// 验证码灰度缓冲（60x20）
static uint8_t s_capGray[CAP_W * CAP_H];

// ---------------------------------------------------------------------------
// 小工具
// ---------------------------------------------------------------------------
static bool splitUrl(const char* url, char* host, size_t hostLen,
                     uint16_t& port, char* path, size_t pathLen, bool& https) {
    if (!url) return false;
    https = (strncasecmp(url, "https://", 8) == 0);
    const char* p = url + (https ? 8 : 7);
    const char* slash = strchr(p, '/');
    size_t hl = slash ? (size_t)(slash - p) : strlen(p);
    if (hl == 0 || hl >= hostLen) return false;
    memcpy(host, p, hl);
    host[hl] = 0;
    port = https ? 443 : 80;
    // 去掉可能出现的 :port
    char* colon = strchr(host, ':');
    if (colon) { port = (uint16_t)atoi(colon + 1); *colon = 0; }
    if (slash) {
        strncpy(path, slash, pathLen - 1);
        path[pathLen - 1] = 0;
    } else {
        strcpy(path, "/");
    }
    return true;
}

static int readLine(WiFiClientSecure& c, char* buf, size_t len, uint32_t timeoutMs) {
    size_t n = 0;
    uint32_t t0 = millis();
    buf[0] = 0;
    while (millis() - t0 < timeoutMs) {
        while (c.available()) {
            int ch = c.read();
            if (ch < 0) break;
            if (ch == '\n') {
                if (n && buf[n - 1] == '\r') n--;
                buf[n] = 0;
                return (int)n;
            }
            if (n + 1 < len) buf[n++] = (char)ch;
        }
        delay(2);
    }
    buf[n] = 0;
    return -1;
}

// 解析 Set-Cookie 里的 JSESSIONID
static void absorbCookie(const char* headerLine) {
    const char* p = strcasestr(headerLine, "JSESSIONID=");
    if (!p) return;
    p += 11;
    size_t n = 0;
    while (p[n] && p[n] != ';' && p[n] != '\r' && p[n] != '\n' && n < 120) n++;
    snprintf(s_cookie, sizeof(s_cookie), "JSESSIONID=%.*s", (int)n, p);
}

// ---------------------------------------------------------------------------
// 验证码 JPEG → 灰度（TJpgDec 回调）
// ---------------------------------------------------------------------------
static bool capCallback(int16_t x, int16_t y, uint16_t w, uint16_t h, uint16_t* bmp) {
    for (uint16_t j = 0; j < h; j++) {
        for (uint16_t i = 0; i < w; i++) {
            uint16_t c = bmp[(uint32_t)j * w + i];
            int r = (c >> 11) & 0x1F;
            int g = (c >> 5) & 0x3F;
            int b = c & 0x1F;
            int R = r << 3, G = g << 2, B = b << 3;
            int Y = (R * 77 + G * 150 + B * 29) >> 8;
            int px = x + i, py = y + j;
            if (px >= 0 && px < CAP_W && py >= 0 && py < CAP_H)
                s_capGray[py * CAP_W + px] = (uint8_t)Y;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// 发一个 GET，读响应头。连接保持打开供后续读 body。
// ---------------------------------------------------------------------------
struct RespHead {
    int  status = 0;
    bool chunked = false;
    long contentLen = -1;
    char contentType[64] = {0};
};

static bool doGet(const char* url, const char* referer, WiFiClientSecure* c,
                  RespHead* hd, char* why, size_t whyLen) {
    char host[128], path[512];
    uint16_t port = 443;
    bool https = true;
    if (!splitUrl(url, host, sizeof(host), port, path, sizeof(path), https)) {
        snprintf(why, whyLen, "无效 URL");
        return false;
    }
    c->setInsecure();
    c->setTimeout(20);
    if (!c->connect(host, port)) {
        snprintf(why, whyLen, "连接失败 %s:%u", host, port);
        return false;
    }
    char req[900];
    int n = snprintf(req, sizeof(req),
                     "GET %s HTTP/1.1\r\n"
                     "Host: %s\r\n"
                     "User-Agent: %s\r\n"
                     "Accept: text/html,application/octet-stream,*/*\r\n"
                     "Accept-Encoding: identity\r\n"
                     "Connection: close\r\n",
                     path, host, HTTP_USER_AGENT);
    if (referer && *referer) {
        n += snprintf(req + n, sizeof(req) - n, "Referer: %s\r\n", referer);
    }
    if (s_cookie[0]) {
        n += snprintf(req + n, sizeof(req) - n, "Cookie: %s\r\n", s_cookie);
    }
    snprintf(req + n, sizeof(req) - n, "\r\n");
    c->print(req);

    // 状态行
    char line[300];
    if (readLine(*c, line, sizeof(line), 20000) < 0) {
        snprintf(why, whyLen, "无响应");
        return false;
    }
    if (strncmp(line, "HTTP/", 5) == 0) {
        const char* sp = strchr(line, ' ');
        hd->status = sp ? atoi(sp + 1) : 0;
    }
    // 头部
    int guard = 0;
    while (guard++ < 60) {
        int ln = readLine(*c, line, sizeof(line), 15000);
        if (ln < 0) { snprintf(why, whyLen, "读头超时"); return false; }
        if (ln == 0) break;
        if (strncasecmp(line, "Content-Length:", 15) == 0)
            hd->contentLen = atol(line + 15);
        else if (strncasecmp(line, "Transfer-Encoding:", 18) == 0)
            hd->chunked = (strcasestr(line + 18, "chunked") != nullptr);
        else if (strncasecmp(line, "Content-Type:", 13) == 0) {
            const char* v = line + 13;
            while (*v == ' ') v++;
            utf8Copy(hd->contentType, sizeof(hd->contentType), v);
        } else if (strncasecmp(line, "Set-Cookie:", 11) == 0) {
            absorbCookie(line);
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// 取验证码图并识别
// ---------------------------------------------------------------------------
static bool fetchCaptchaCode(const char* referer, char* out4) {
    char url[600];
    snprintf(url, sizeof(url),
             "https://%s/system/resource/js/filedownload/createimage.jsp?randnum=%lu",
             "main.campus.edu.cn", (unsigned long)(millis() + 1000));

    WiFiClientSecure c;
    RespHead hd;
    char why[120];
    if (!doGet(url, referer, &c, &hd, why, sizeof(why))) {
        LOGW("验证码图请求失败：%s", why);
        c.stop();
        return false;
    }
    // 读图（最多 8 KB）
    // ★ 必须走 attRead：createimage.jsp 的响应是 chunked 编码，
    //   直接 read() 会先读到 chunk 长度行（如 "4f\r\n"），首字节变成 '4'，
    //   被误判成"不是 JPEG"。（真机踩过）
    AttStream st;
    st.tls = &c;
    st.chunked = hd.chunked;
    st.contentLen = hd.contentLen;

    uint8_t img[8192];
    size_t n = 0;
    uint32_t t0 = millis();
    while (n < sizeof(img) && millis() - t0 < 10000) {
        size_t got = attRead(img + n, sizeof(img) - n, &st);
        if (got == 0) break;
        n += got;
    }
    st.tls = nullptr;        // 连接由本函数负责关闭
    c.stop();

    if (n < 200) {
        LOGW("验证码图太小（%u 字节，chunked=%d）", (unsigned)n, (int)hd.chunked);
        return false;
    }
    // 必须是 JPEG（FF D8 开头）
    if (img[0] != 0xFF || img[1] != 0xD8) {
        LOGW("验证码图不是 JPEG（首字节 %02X %02X，%u 字节）", img[0], img[1], (unsigned)n);
        return false;
    }

    memset(s_capGray, 255, sizeof(s_capGray));
    TJpgDec.setJpgScale(1);
    TJpgDec.setCallback(capCallback);
    TJpgDec.drawJpg(0, 0, img, n);

    if (!captchaRecognize(s_capGray, out4)) {
        LOGW("验证码识别返回失败（图像异常）");
        return false;
    }
    LOGI("验证码本地识别：%s", out4);
    return true;
}

// ---------------------------------------------------------------------------
// 打开附件
// ---------------------------------------------------------------------------
bool attOpen(const char* url, const char* referer,
             AttStream* s, char* why, size_t whyLen) {
    if (!url || !*url) { snprintf(why, whyLen, "空 URL"); return false; }
    memset(s, 0, sizeof(*s));

    char code[8] = {0};
    char curUrl[900];

    for (int attempt = 0; attempt < 5; attempt++) {
        if (code[0]) {
            snprintf(curUrl, sizeof(curUrl), "%s%ccodeValue=%s",
                     url, strchr(url, '?') ? '&' : '?', code);
        } else {
            utf8Copy(curUrl, sizeof(curUrl), url);
        }

        WiFiClientSecure* c = new WiFiClientSecure();
        if (!c) { snprintf(why, whyLen, "内存不足"); return false; }

        RespHead hd;
        char e[120];
        if (!doGet(curUrl, referer, c, &hd, e, sizeof(e))) {
            snprintf(why, whyLen, "%s", e);
            c->stop(); delete c;
            wdtFeed();
            delay(300);
            continue;
        }

        bool html = (strcasestr(hd.contentType, "html") != nullptr);

        if (!html) {
            // ---- 是文件：把连接交给调用方流式读 ----
            s->tls = c;
            s->chunked = hd.chunked;
            s->contentLen = hd.contentLen;
            s->got = 0;
            s->chunkLeft = 0;
            s->done = false;
            s->isHtml = false;
            utf8Copy(s->contentType, sizeof(s->contentType), hd.contentType);
            LOGI("附件已打开：%s，长度 %ld，chunked=%d",
                 s->contentType, s->contentLen, (int)s->chunked);
            return true;
        }

        // ---- 是网页：读一小段判断是验证码页还是拦截页 ----
        // 同样要走 attRead 解 chunked，否则 head 里会混入 "1a3f\r\n" 这类长度行
        char head[4200];
        size_t n = 0;
        AttStream tmp;
        tmp.tls = c;
        tmp.chunked = hd.chunked;
        tmp.contentLen = hd.contentLen;
        uint32_t t0 = millis();
        while (n < sizeof(head) - 1 && millis() - t0 < 10000) {
            size_t got = attRead((uint8_t*)head + n, sizeof(head) - 1 - n, &tmp);
            if (got == 0) break;
            n += got;
        }
        head[n] = 0;
        tmp.tls = nullptr;
        c->stop();
        delete c;

        if (strstr(head, "createimage") || strstr(head, "codeValue") ||
            strstr(head, "附件下载")) {
            // 需要验证码
            LOGI("服务端要求验证码（第 %d 次尝试）", attempt + 1);
            char newCode[8] = {0};
            if (!fetchCaptchaCode(referer, newCode)) {
                snprintf(why, whyLen, "验证码获取/识别失败");
                delay(500);
                continue;
            }
            strncpy(code, newCode, sizeof(code) - 1);
            continue;
        }
        if (strstr(head, "无权访问") || strstr(head, "auth.css")) {
            snprintf(why, whyLen, "校园网外或会话失效（返回拦截页）");
            return false;
        }
        snprintf(why, whyLen, "返回了网页而非附件");
        return false;
    }

    if (!why[0]) snprintf(why, whyLen, "验证码 5 次尝试均失败");
    return false;
}

// ---------------------------------------------------------------------------
// 流式读取
// ---------------------------------------------------------------------------
// 维护「文件最后 32 字节」的滚动窗口，供完整性校验用（流式下无法回看已发数据）
static void pushTail(AttStream* s, const uint8_t* d, size_t n) {
    for (size_t i = 0; i < n; i++) {
        s->tail[s->tailN] = d[i];
        s->tailN = (uint8_t)((s->tailN + 1) % (uint8_t)sizeof(s->tail));
    }
}

static bool readChunkSize(WiFiClientSecure* c, size_t* out) {
    char line[64];
    if (readLine(*c, line, sizeof(line), 20000) < 0) return false;
    // 形如 "1a3f\r\n"，可能带 chunk 扩展
    char* semi = strchr(line, ';');
    if (semi) *semi = 0;
    *out = (size_t)strtoul(line, nullptr, 16);
    return true;
}

size_t attRead(uint8_t* buf, size_t maxLen, void* ctx) {
    AttStream* s = (AttStream*)ctx;
    if (!s || !s->tls || s->done) return 0;
    WiFiClientSecure* c = s->tls;

    if (s->chunked) {
        if (s->chunkLeft == 0) {
            size_t sz = 0;
            if (!readChunkSize(c, &sz)) { s->done = true; return 0; }
            if (sz == 0) {
                // 读掉 trailer
                char line[128];
                for (int i = 0; i < 5; i++) {
                    if (readLine(*c, line, sizeof(line), 3000) <= 0) break;
                }
                s->done = true;
                return 0;
            }
            s->chunkLeft = sz;
        }
        size_t want = maxLen < s->chunkLeft ? maxLen : s->chunkLeft;
        uint32_t t0 = millis();
        while (millis() - t0 < 60000) {
            int n = c->read(buf, want);
            if (n > 0) {
                s->chunkLeft -= (size_t)n;
                s->got += (size_t)n;
                pushTail(s, buf, (size_t)n);
                if (s->chunkLeft == 0) {
                    char crlf[4];
                    readLine(*c, crlf, sizeof(crlf), 3000);   // 吃掉 CRLF
                }
                return (size_t)n;
            }
            if (!c->connected()) { s->done = true; return 0; }
            wdtFeed();
            delay(2);
        }
        s->done = true;
        return 0;
    }

    // 有 Content-Length
    if (s->contentLen > 0 && s->got >= (size_t)s->contentLen) {
        s->done = true;
        return 0;
    }
    size_t want = maxLen;
    if (s->contentLen > 0) {
        size_t left = (size_t)s->contentLen - s->got;
        if (want > left) want = left;
    }
    uint32_t t0 = millis();
    while (millis() - t0 < 60000) {
        int n = c->read(buf, want);
        if (n > 0) {
            s->got += (size_t)n;
            pushTail(s, buf, (size_t)n);
            return (size_t)n;
        }
        if (!c->connected()) { s->done = true; return 0; }
        wdtFeed();
        delay(2);
    }
    s->done = true;
    return 0;
}

void attClose(AttStream* s) {
    if (!s) return;
    if (s->tls) {
        s->tls->stop();
        delete s->tls;
        s->tls = nullptr;
    }
    s->done = true;
}

// ---------------------------------------------------------------------------
// 尾部完整性校验
// ---------------------------------------------------------------------------
bool attVerifyTrailer(AttStream* s, const char* fileName) {
#if !ATT_VERIFY_TRAILER
    (void)s; (void)fileName;
    return true;
#else
    if (!s || !fileName) return true;
    const char* dot = strrchr(fileName, '.');
    if (!dot) return true;   // 无后缀不校验
    dot++;

    // 把环形缓冲按时间顺序还原成「最后 n 字节」
    // 注意 tailN 是下一个写位置（不是字节数）：写满 32 字节后它始终在 0..31 循环，
    // 窗口内容恒为 32 字节，最旧字节的位置就是 tailN；未写满时从 0 开始。
    uint8_t last[sizeof(s->tail)];
    size_t cap = sizeof(s->tail);
    size_t n = (s->got < cap) ? s->got : cap;
    if (n == 0) return false;            // 一个字节都没读到，必然有问题
    size_t start = (s->got < cap) ? 0 : s->tailN;
    for (size_t i = 0; i < n; i++)
        last[i] = s->tail[(start + i) % cap];

    if (!strcasecmp(dot, "pdf")) {
        // 允许末尾最多 8 字节空白/换行
        size_t e = n;
        while (e > 0 && (last[e-1] == '\r' || last[e-1] == '\n' ||
                         last[e-1] == ' '  || last[e-1] == 0)) e--;
        if (e < 5) return false;
        return memcmp(last + e - 5, "%%EOF", 5) == 0;
    }
    if (!strcasecmp(dot, "zip") || !strcasecmp(dot, "docx") ||
        !strcasecmp(dot, "xlsx") || !strcasecmp(dot, "pptx")) {
        // EOCD 签名在最后 22 字节内（不含注释）
        static const uint8_t EOCD[4] = {'P', 'K', 0x05, 0x06};
        if (n < 22) return false;
        for (size_t i = 0; i + 4 <= n; i++)
            if (memcmp(last + i, EOCD, 4) == 0) return true;
        return false;
    }
    return true;   // 其它类型没有可靠尾标记，不校验
#endif
}

// ---------------------------------------------------------------------------
// 自检 / MIME
// ---------------------------------------------------------------------------
bool attCaptchaSelfTest(char* out4) {
    out4[0] = 0;
    if (!fetchCaptchaCode("https://main.campus.edu.cn/index/tzgg.htm", out4)) return false;
    return out4[0] != 0;
}

const char* attGuessMime(const char* name) {
    if (!name) return "application/octet-stream";
    const char* dot = strrchr(name, '.');
    if (!dot) return "application/octet-stream";
    dot++;
    if (!strcasecmp(dot, "pdf"))  return "application/pdf";
    if (!strcasecmp(dot, "doc"))  return "application/msword";
    if (!strcasecmp(dot, "docx")) return "application/vnd.openxmlformats-officedocument.wordprocessingml.document";
    if (!strcasecmp(dot, "xls"))  return "application/vnd.ms-excel";
    if (!strcasecmp(dot, "xlsx")) return "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet";
    if (!strcasecmp(dot, "ppt"))  return "application/vnd.ms-powerpoint";
    if (!strcasecmp(dot, "pptx")) return "application/vnd.openxmlformats-officedocument.presentationml.presentation";
    if (!strcasecmp(dot, "zip"))  return "application/zip";
    if (!strcasecmp(dot, "rar"))  return "application/x-rar-compressed";
    if (!strcasecmp(dot, "7z"))   return "application/x-7z-compressed";
    if (!strcasecmp(dot, "txt"))  return "text/plain";
    if (!strcasecmp(dot, "csv"))  return "text/csv";
    if (!strcasecmp(dot, "jpg") || !strcasecmp(dot, "jpeg")) return "image/jpeg";
    if (!strcasecmp(dot, "png"))  return "image/png";
    return "application/octet-stream";
}

// ---------------------------------------------------------------------------
// 从详情页提取附件链接
// ---------------------------------------------------------------------------
// 文件名常见后缀（用于判断 <a> 文本是不是文件名）
static bool isDocExt(const char* s) {
    const char* dot = strrchr(s, '.');
    if (!dot) return false;
    dot++;
    static const char* exts[] = {"pdf", "doc", "docx", "xls", "xlsx", "ppt", "pptx",
                                 "zip", "rar", "7z", "txt", "csv", "et", "ett",
                                 "wps", "wpt"};
    for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++)
        if (!strcasecmp(dot, exts[i])) return true;
    return false;
}

int attExtract(const char* html, const char* baseUrl, AttLink* out, int maxN) {
    if (!html || !out || maxN <= 0) return 0;
    int n = 0;
    const char* p = html;

    while (n < maxN) {
        p = strcasestr(p, "<a ");
        if (!p) break;
        const char* tagEnd = strchr(p, '>');
        if (!tagEnd) break;

        // 在标签内找 href="..."
        const char* h = strcasestr(p, "href=\"");
        if (!h || h > tagEnd) { p = tagEnd + 1; continue; }
        h += 6;
        const char* he = strchr(h, '"');
        if (!he || he > tagEnd + 400) { p = tagEnd + 1; continue; }

        char href[512];
        size_t hl = (size_t)(he - h);
        if (hl >= sizeof(href)) hl = sizeof(href) - 1;
        memcpy(href, h, hl);
        href[hl] = 0;

        if (!strstr(href, "download.jsp")) { p = tagEnd + 1; continue; }

        // 文件名：<a> 与 </a> 之间的可见文本
        const char* txtStart = tagEnd + 1;
        const char* txtEnd = strcasestr(txtStart, "</a>");
        if (!txtEnd) break;

        char raw[400];
        size_t rl = (size_t)(txtEnd - txtStart);
        if (rl >= sizeof(raw)) rl = sizeof(raw) - 1;
        memcpy(raw, txtStart, rl);
        raw[rl] = 0;

        // 去掉内部标签，只留文字
        char name[200];
        size_t o = 0;
        bool inTag = false;
        for (size_t i = 0; raw[i] && o + 1 < sizeof(name); i++) {
            if (raw[i] == '<') { inTag = true; continue; }
            if (raw[i] == '>') { inTag = false; continue; }
            if (!inTag) name[o++] = raw[i];
        }
        name[o] = 0;

        // 去首尾空白
        char* s = name;
        while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
        char* e = s + strlen(s);
        while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;

        // 去掉「附件1：」「附件：」前缀（「：」是 3 字节，「:」是 1 字节）
        if (strstr(s, "附件") == s) {
            // 「：」是 3 字节 UTF-8（EF BC 9A），不能用多字节字面量 '：'
            // （会被截断成单字节，strchr 可能误匹配汉字中间字节）
            const char* c1 = strstr(s, "\xEF\xBC\x9A");
            const char* c2 = strchr(s, ':');
            const char* c = c1 ? c1 : c2;
            if (c && (c - s) <= 8) {
                c += (c == c1) ? 3 : 1;
                while (*c == ' ') c++;
                if (*c) s = (char*)c;
            }
        }

        // 文本不像文件名时，用 URL 尾段兜底
        if (!isDocExt(s) || strlen(s) < 3) {
            const char* idp = strstr(href, "wbfileid=");
            if (idp) {
                snprintf(name, sizeof(name), "附件_%s", idp + 10);
                char* amp = strchr(name, '&');
                if (amp) *amp = 0;
                s = name;
            } else {
                snprintf(name, sizeof(name), "附件_%d", n + 1);
                s = name;
            }
        }

        utf8Copy(out[n].name, sizeof(out[n].name), s);
        resolveUrl(baseUrl, href, out[n].url, sizeof(out[n].url));
        LOGI("发现附件：%s -> %s", logClip(out[n].name, 60), logClip(out[n].url, 90));
        n++;
        p = txtEnd + 4;
    }
    return n;
}
