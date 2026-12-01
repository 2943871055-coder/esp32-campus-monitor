package com.campus.plug;

import android.graphics.Bitmap;

/**
 * 壁纸亮度取样：
 *   · averageLuminance —— 整张平均（决定默认黑白主题）
 *   · prepare + regionLuminance —— 分成网格，按「屏幕上的位置」取局部亮度，
 *     让每个卡片按自己身后那块壁纸决定黑字还是白字（壁纸有深有浅时很有用）
 */
public class Adaptive {

    private static int GW = 10, GH = 20;
    private static float[] grid;
    private static int screenW = 1080, screenH = 2400;

    public static float averageLuminance(Bitmap bmp) {
        if (bmp == null) return 60f;
        int w = bmp.getWidth(), h = bmp.getHeight();
        int stepX = Math.max(4, w / 64);
        int stepY = Math.max(4, h / 64);
        double sum = 0;
        int n = 0;
        int[] row = new int[w];
        for (int y = 0; y < h; y += stepY) {
            bmp.getPixels(row, 0, w, 0, y, w, 1);
            for (int x = 0; x < w; x += stepX) {
                int p = row[x];
                int r = (p >> 16) & 0xFF;
                int g = (p >> 8) & 0xFF;
                int b = p & 0xFF;
                sum += 0.2126 * r + 0.7152 * g + 0.0722 * b;
                n++;
            }
        }
        return n == 0 ? 60f : (float) (sum / n);
    }

    /** 建一张「壁纸亮度的网格地图」，屏幕尺寸用于把控件坐标映射过来 */
    public static void prepare(Bitmap wall, int sw, int sh) {
        if (wall == null || sw <= 0 || sh <= 0) return;
        screenW = sw;
        screenH = sh;
        grid = new float[GW * GH];
        int w = wall.getWidth(), h = wall.getHeight();
        int[] row = new int[w];
        for (int gy = 0; gy < GH; gy++) {
            int y0 = (int) ((long) gy * h / GH);
            int y1 = Math.max(y0 + 1, (int) ((long) (gy + 1) * h / GH));
            for (int gx = 0; gx < GW; gx++) {
                int x0 = (int) ((long) gx * w / GW);
                int x1 = Math.max(x0 + 1, (int) ((long) (gx + 1) * w / GW));
                double sum = 0;
                int n = 0;
                int stepY = Math.max(1, (y1 - y0) / 8);
                int stepX = Math.max(1, (x1 - x0) / 8);
                for (int y = y0; y < y1; y += stepY) {
                    bmpRow(wall, row, w, y);
                    for (int x = x0; x < x1; x += stepX) {
                        int p = row[x];
                        sum += 0.2126 * ((p >> 16) & 0xFF)
                                + 0.7152 * ((p >> 8) & 0xFF)
                                + 0.0722 * (p & 0xFF);
                        n++;
                    }
                }
                grid[gy * GW + gx] = n == 0 ? 0.2f : (float) (sum / n / 255.0);
            }
        }
    }

    private static void bmpRow(Bitmap bmp, int[] row, int w, int y) {
        try {
            bmp.getPixels(row, 0, w, 0, y, w, 1);
        } catch (Throwable ignored) { }
    }

    /**
     * 屏幕上某个矩形（像素）背后的平均亮度，0..1。
     * 壁纸是 CENTER_CROP 铺满，这里按屏幕比例近似映射。
     */
    public static float regionLuminance(int sx, int sy, int sw, int sh) {
        if (grid == null || grid.length == 0) return 0.2f;
        int gx0 = Math.max(0, Math.min(GW - 1, (int) ((float) sx / screenW * GW)));
        int gx1 = Math.max(0, Math.min(GW - 1, (int) ((float) (sx + sw) / screenW * GW)));
        int gy0 = Math.max(0, Math.min(GH - 1, (int) ((float) sy / screenH * GH)));
        int gy1 = Math.max(0, Math.min(GH - 1, (int) ((float) (sy + sh) / screenH * GH)));
        if (gx0 > gx1) { int t = gx0; gx0 = gx1; gx1 = t; }
        if (gy0 > gy1) { int t = gy0; gy0 = gy1; gy1 = t; }
        double sum = 0;
        int n = 0;
        for (int gy = gy0; gy <= gy1; gy++) {
            for (int gx = gx0; gx <= gx1; gx++) {
                sum += grid[gy * GW + gx];
                n++;
            }
        }
        return n == 0 ? 0.2f : (float) (sum / n);
    }
}
