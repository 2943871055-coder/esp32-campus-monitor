/*
 * mail.cpp — 流式 SMTP（QQ 邮箱），正文 + 多个附件边下边发，内存占用与附件大小无关
 */
#include "mail.h"
#include "config.h"
#include "log.h"
#include "utf8.h"

#include <WiFiClientSecure.h>
#include <mbedtls/base64.h>
#include <string.h>
#include <stdlib.h>

// 静态复用连接对象：TLS 上下文约 40 KB，放栈上会栈溢出（10-09 真机踩过）
static WiFiClientSecure s_smtp;
static const char* B64T =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

// ---------------------------------------------------------------------------
// SMTP 基础收发
// ---------------------------------------------------------------------------
static int readLine(char* buf, size_t len, uint32_t timeoutMs) {
    size_t n = 0;
    uint32_t t0 = millis();
    buf[0] = 0;
    while (millis() - t0 < timeoutMs) {
        while (s_smtp.available()) {
            int ch = s_smtp.read();
            if (ch < 0) break;
            if (ch == '\n') {
                if (n && buf[n - 1] == '\r') n--;
                buf[n] = 0;
                return (int)n;
            }
            if (n + 1 < len) buf[n++] = (char)ch;
        }
        wdtFeed();
        delay(3);
    }
    buf[n] = 0;
    return -1;
}

static int readResp(char* last, size_t lastLen) {
    char line[220];
    int code = -1;
    for (int i = 0; i < 40; i++) {
        int n = readLine(line, sizeof(line), 30000);
        if (n < 0) return -1;
        if (n < 3) continue;
        code = atoi(line);
        if (last && lastLen) utf8Copy(last, lastLen, line);
        if (line[3] != '-') break;
    }
    return code;
}

static int sendCmd(const char* cmd, int want, char* out, size_t outLen) {
    s_smtp.print(cmd);
    s_smtp.print("\r\n");
    return readResp(out, outLen);
}

static size_t b64(const char* in, char* out, size_t outLen) {
    size_t olen = 0;
    if (mbedtls_base64_encode((unsigned char*)out, outLen, &olen,
                              (const unsigned char*)in, strlen(in)) != 0)
        return 0;
    out[olen] = 0;
    return olen;
}

// ---------------------------------------------------------------------------
// 流式 base64 写入器（每 76 字符一个 CRLF）
//
// ★ 关键性能点：必须**批量写**。最初每编码 4 字节就调用一次 client.write()，
//   在 TLS 下每次都要构造一条记录，实测吞吐只有 1.2 KB/s —— 30 MiB 附件要 7 小时，
//   而且会让 HTTP 下载端被 TCP 背压卡死、触发超时，导致附件被截断（真机踩过：
//   声明 121856 字节只发出 31504）。改成攒 1 KB 再写，吞吐提升两个数量级。
// ---------------------------------------------------------------------------
namespace {
class B64Writer {
public:
    explicit B64Writer(WiFiClientSecure& c) : _c(c) {}

    bool write(const uint8_t* d, size_t n) {
        size_t i = 0;
        while (_remN && i < n) {
            _rem[_remN++] = d[i++];
            if (_remN == 3) { emit3(_rem); _remN = 0; }
        }
        while (i + 3 <= n) { emit3(d + i); i += 3; }
        while (i < n) _rem[_remN++] = d[i++];
        return true;
    }

    bool finish() {
        if (_remN == 1) {
            put4((uint32_t)_rem[0] << 16, 2);
        } else if (_remN == 2) {
            put4(((uint32_t)_rem[0] << 16) | ((uint32_t)_rem[1] << 8), 3);
        }
        _remN = 0;
        if (_linePos) { _out[_outN++] = '\r'; _out[_outN++] = '\n'; _linePos = 0; }
        flushOut();
        return true;
    }

    size_t bytesIn() const { return _in; }

private:
    void flushOut() {
        if (_outN) {
            _c.write((const uint8_t*)_out, _outN);
            _outN = 0;
        }
    }
    void emit3(const uint8_t* p) {
        uint32_t v = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
        put4(v, 4);
        _in += 3;
    }
    void put4(uint32_t v, int n) {
        _out[_outN++] = B64T[(v >> 18) & 63];
        _out[_outN++] = B64T[(v >> 12) & 63];
        _out[_outN++] = (n >= 3) ? B64T[(v >> 6) & 63] : '=';
        _out[_outN++] = (n >= 4) ? B64T[v & 63] : '=';
        _linePos += 4;
        if (_linePos >= 76) {
            _out[_outN++] = '\r';
            _out[_outN++] = '\n';
            _linePos = 0;
        }
        if (_outN >= (int)sizeof(_out) - 8) flushOut();
    }

    WiFiClientSecure& _c;
    uint8_t _rem[3] = {0, 0, 0};
    uint8_t _remN = 0;
    int _linePos = 0;
    size_t _in = 0;
    char _out[1024];
    int _outN = 0;
};
}  // namespace

// ---------------------------------------------------------------------------
// 会话
// ---------------------------------------------------------------------------
static bool smtpBegin(char* why, size_t whyLen) {
    s_smtp.setInsecure();          // 邮箱服务器证书链不一定完整，跳过校验
    s_smtp.setTimeout(30);
    if (!s_smtp.connect(MAIL_HOST, MAIL_PORT)) {
        snprintf(why, whyLen, "SMTP 连接失败 %s:%d", MAIL_HOST, MAIL_PORT);
        return false;
    }
    char buf[220];
    if (readResp(buf, sizeof(buf)) != 220) {
        snprintf(why, whyLen, "问候异常：%s", buf);
        return false;
    }
    s_smtp.print("EHLO campus-esp32\r\n");
    if (readResp(buf, sizeof(buf)) != 250) {
        snprintf(why, whyLen, "EHLO 失败：%s", buf);
        return false;
    }
    s_smtp.print("AUTH LOGIN\r\n");
    if (readResp(buf, sizeof(buf)) != 334) {
        snprintf(why, whyLen, "AUTH 未被接受：%s", buf);
        return false;
    }
    char enc[256];
    b64(MAIL_USER, enc, sizeof(enc));
    s_smtp.print(enc); s_smtp.print("\r\n");
    if (readResp(buf, sizeof(buf)) != 334) {
        snprintf(why, whyLen, "用户名被拒：%s", buf);
        return false;
    }
    b64(MAIL_PASS, enc, sizeof(enc));
    s_smtp.print(enc); s_smtp.print("\r\n");
    int code = readResp(buf, sizeof(buf));
    if (code != 235) {
        snprintf(why, whyLen, "SMTP 认证失败（%d %s）——请检查 MAIL_PASS 是否为授权码",
                 code, buf);
        return false;
    }
    return true;
}

static bool smtpEnvelope(char* why, size_t whyLen) {
    char buf[220];
    char cmd[340];
    snprintf(cmd, sizeof(cmd), "MAIL FROM:<%s>", MAIL_USER);
    if (sendCmd(cmd, 250, buf, sizeof(buf)) != 250) {
        snprintf(why, whyLen, "MAIL FROM 被拒：%s", buf);
        return false;
    }
    snprintf(cmd, sizeof(cmd), "RCPT TO:<%s>", MAIL_TO);
    if (sendCmd(cmd, 250, buf, sizeof(buf)) != 250) {
        snprintf(why, whyLen, "RCPT TO 被拒：%s", buf);
        return false;
    }
    if (sendCmd("DATA", 354, buf, sizeof(buf)) != 354) {
        snprintf(why, whyLen, "DATA 被拒：%s", buf);
        return false;
    }
    return true;
}

// 写邮件头（全部走 multipart/mixed，统一处理 0..N 个附件）
static void writeHead(const char* subject) {
    char subj64[420];
    b64(subject && *subject ? subject : "CAMPUS", subj64, sizeof(subj64));
    s_smtp.printf("From: %s <%s>\r\n", MAIL_FROM_NAME, MAIL_USER);
    s_smtp.printf("To: <%s>\r\n", MAIL_TO);
    s_smtp.printf("Subject: =?UTF-8?B?%s?=\r\n", subj64);
    s_smtp.print("MIME-Version: 1.0\r\n");
    s_smtp.print("X-Mailer: CAMPUS-ESP32\r\n");
    s_smtp.print("Content-Type: multipart/mixed; boundary=\"CAMPUS-BND\"\r\n\r\n");
}

static void writeTextPart(const char* text) {
    s_smtp.print("--CAMPUS-BND\r\n");
    s_smtp.print("Content-Type: text/plain; charset=utf-8\r\n");
    s_smtp.print("Content-Transfer-Encoding: base64\r\n\r\n");
    B64Writer w(s_smtp);
    if (text && *text) w.write((const uint8_t*)text, strlen(text));
    w.finish();
    s_smtp.print("\r\n");
}

static void writeAttHeader(const MailAttachment& a) {
    char name64[420];
    b64(a.name && *a.name ? a.name : "attachment.bin", name64, sizeof(name64));
    s_smtp.print("--CAMPUS-BND\r\n");
    s_smtp.printf("Content-Type: %s\r\n",
                  (a.mime && *a.mime) ? a.mime : "application/octet-stream");
    s_smtp.printf("Content-Disposition: attachment; filename=\"=?UTF-8?B?%s?=\"\r\n",
                  name64);
    s_smtp.print("Content-Transfer-Encoding: base64\r\n\r\n");
}

static bool smtpEnd(char* why, size_t whyLen) {
    s_smtp.print("\r\n--CAMPUS-BND--\r\n.\r\n");
    char buf[220];
    int code = readResp(buf, sizeof(buf));
    if (code != 250) {
        snprintf(why, whyLen, "邮件未被接受（%d %s）", code, buf);
        return false;
    }
    s_smtp.print("QUIT\r\n");
    readResp(buf, sizeof(buf));
    s_smtp.stop();
    return true;
}

// ---------------------------------------------------------------------------
// 对外接口
// ---------------------------------------------------------------------------
MailResult mailSend(const char* subject, const char* text,
                    const MailAttachment* atts, int nAtt) {
    MailResult r; r.ok = false; r.detail[0] = 0;

    if (!smtpBegin(r.detail, sizeof(r.detail))) { s_smtp.stop(); return r; }
    if (!smtpEnvelope(r.detail, sizeof(r.detail))) { s_smtp.stop(); return r; }

    writeHead(subject);
    writeTextPart(text);

    size_t totalAll = 0;
    uint8_t* buf = nullptr;
    if (nAtt > 0) {
        buf = (uint8_t*)malloc(ATT_STREAM_BUF);
        if (!buf) {
            snprintf(r.detail, sizeof(r.detail), "流式缓冲分配失败");
            s_smtp.stop();
            return r;
        }
    }

    for (int i = 0; i < nAtt; i++) {
        const MailAttachment& a = atts[i];
        if (!a.fn) continue;
        LOGI("邮件附件 %d/%d：%s（声明 %lu 字节）", i + 1, nAtt,
             a.name ? a.name : "?", (unsigned long)a.len);
        writeAttHeader(a);

        B64Writer w(s_smtp);
        size_t total = 0;
        uint32_t t0 = millis();
        bool ok = true;
        while (true) {
            size_t n = a.fn(buf, ATT_STREAM_BUF, a.ctx);
            if (n == 0) break;                       // 流结束
            total += n;
            if (total > ATT_MAX_BYTES) {
                snprintf(r.detail, sizeof(r.detail),
                         "附件超过上限 %lu 字节，中止", (unsigned long)ATT_MAX_BYTES);
                ok = false;
                break;
            }
            w.write(buf, n);
            if (millis() - t0 > (uint32_t)ATT_DOWNLOAD_TIMEOUT_SEC * 1000UL) {
                snprintf(r.detail, sizeof(r.detail),
                         "附件传输超时（已传 %lu 字节）", (unsigned long)total);
                ok = false;
                break;
            }
            wdtFeed();                                // 30 MiB 附件要传好几分钟
            delay(0);                                 // 让出 CPU 给 WiFi 栈
        }
        if (!ok) { free(buf); s_smtp.stop(); return r; }
        w.finish();
        s_smtp.print("\r\n");
        totalAll += total;
        LOGI("  已写入 %lu 字节", (unsigned long)total);
    }
    if (buf) free(buf);

    if (!smtpEnd(r.detail, sizeof(r.detail))) return r;

    r.ok = true;
    snprintf(r.detail, sizeof(r.detail), "已发送：%d 个附件，共 %lu 字节",
             nAtt, (unsigned long)totalAll);
    return r;
}

MailResult mailSendText(const char* subject, const char* text) {
    return mailSend(subject, text, nullptr, 0);
}

MailResult mailSelfTest() {
    char msg[240];
    snprintf(msg, sizeof(msg),
             "这是 CAMPUS-ESP32 的邮件通道自检。\n"
             "看到这条消息说明 SMTP 认证与发信链路正常。\n"
             "验证码与附件均在本机自动处理，无需人工干预。");
    return mailSendText("[CAMPUS-ESP32] 邮件通道自检", msg);
}
