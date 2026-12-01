#include "captcha_ocr.h"
#include "captcha_tmpl.h"

// 从位打包原型取一个像素：每行 2 字节，高 15 位有效
static inline int tmplBit(const uint8_t* p, int y, int x) {
    int v = (p[y * 2] << 8) | p[y * 2 + 1];
    return (v >> (14 - x)) & 1;
}

// 15x20 字符与原型在 (dx,dy) 平移下的汉明距离（只比较重叠区）
static int distShift(const uint8_t* cell, const uint8_t* tmpl, int dx, int dy) {
    int y0 = dy > 0 ? 0 : -dy;
    int y1 = dy > 0 ? CAP_CELL_H - dy : CAP_CELL_H;
    int x0 = dx > 0 ? 0 : -dx;
    int x1 = dx > 0 ? CAP_CELL_W - dx : CAP_CELL_W;
    int d = 0;
    for (int y = y0; y < y1; y++) {
        const uint8_t* row = cell + y * CAP_CELL_W;
        for (int x = x0; x < x1; x++)
            d += (row[x] != tmplBit(tmpl, y + dy, x + dx));
    }
    return d;
}

static int classifyDigit(const uint8_t* cell) {
    int best = 0x7FFFFFFF, bestDigit = 0;
    for (int d = 0; d < 10; d++) {
        int m = 0x7FFFFFFF;
        for (int p = 0; p < CAP_TMPL_PER_DIGIT; p++) {
            const uint8_t* t = CAP_TMPL[d][p];
            for (int dy = -2; dy <= 2; dy++)
                for (int dx = -2; dx <= 2; dx++) {
                    int v = distShift(cell, t, dx, dy);
                    if (v < m) m = v;
                }
        }
        if (m < best) { best = m; bestDigit = d; }
    }
    return bestDigit;
}

// 把 [x0,x1) 列、[y0,y1) 行的字符居中放入 15x20 画布（不缩放）
static void placeCentered(const uint8_t* bin, int x0, int x1, uint8_t* canvas) {
    for (int i = 0; i < CAP_CELL_W * CAP_CELL_H; i++) canvas[i] = 0;
    int w = x1 - x0;
    int h = CAP_H;                       // 字符纵向基本占满，保持原高度
    if (w > CAP_CELL_W) w = CAP_CELL_W;
    int ox = (CAP_CELL_W - w) / 2;
    if (ox < 0) ox = 0;
    for (int y = 0; y < h && y < CAP_CELL_H; y++) {
        for (int x = 0; x < w; x++)
            canvas[y * CAP_CELL_W + ox + x] = bin[y * CAP_W + x0 + x];
    }
}

bool captchaRecognize(const uint8_t* gray, char* out4) {
    uint32_t sum = 0;
    for (int i = 0; i < CAP_W * CAP_H; i++) sum += gray[i];

    // 阈值 = 均值 * 0.72（实测能把深色字符与浅色噪点分开）
    int thr = (int)((sum * 72u) / (CAP_W * CAP_H * 100u));
    if (thr < 8) return false;

    uint8_t bin[CAP_W * CAP_H];
    int fg = 0;
    for (int i = 0; i < CAP_W * CAP_H; i++) {
        bin[i] = (gray[i] < thr) ? 1 : 0;
        fg += bin[i];
    }
    if (fg < 20 || fg > CAP_W * CAP_H / 2) return false;

    // 垂直投影切段
    int seg[4][2], nseg = 0;
    int x = 0;
    while (x < CAP_W && nseg < 4) {
        int col = 0;
        for (int y = 0; y < CAP_H; y++) col += bin[y * CAP_W + x];
        if (col > 0) {
            int x0 = x;
            while (x < CAP_W) {
                int c2 = 0;
                for (int y = 0; y < CAP_H; y++) c2 += bin[y * CAP_W + x];
                if (c2 == 0) break;
                x++;
            }
            seg[nseg][0] = x0;
            seg[nseg][1] = x;
            nseg++;
        } else {
            x++;
        }
    }

    uint8_t cell[CAP_CELL_W * CAP_CELL_H];
    for (int k = 0; k < 4; k++) {
        int x0, x1;
        if (nseg == 4) {                       // 正常：按投影切
            x0 = seg[k][0];
            x1 = seg[k][1];
        } else {                               // 断裂/粘连：退回固定四等分
            x0 = k * CAP_CELL_W;
            x1 = x0 + CAP_CELL_W;
        }
        placeCentered(bin, x0, x1, cell);
        out4[k] = (char)('0' + classifyDigit(cell));
    }
    out4[4] = 0;
    return true;
}
