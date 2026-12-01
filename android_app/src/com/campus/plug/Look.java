package com.campus.plug;

import android.graphics.Bitmap;

/** 全局明暗主题：按壁纸整体亮度自动切换黑/白文字与图标（类似系统时钟自适配）。 */
public class Look {

    private static boolean light = false;   // true = 亮色壁纸，使用深色文字

    public static void apply(boolean lightTheme) { light = lightTheme; }

    public static boolean isLight() { return light; }

    public static int text()      { return light ? 0xFF0B0F14 : 0xFFF5F7FA; }
    public static int sub()       { return light ? 0x99000000 : 0xB3FFFFFF; }
    public static int tertiary()  { return light ? 0x59000000 : 0x66FFFFFF; }
    public static int hair()      { return light ? 0x26000000 : 0x38FFFFFF; }
    public static int accent()    { return light ? 0xFF0B7A3B : 0xFF30D158; }
    public static int danger()    { return light ? 0xFFB3261E : 0xFFFF453A; }
    public static int warn()      { return light ? 0xFF9A5B00 : 0xFFFF9F0A; }
    public static int blue()      { return light ? 0xFF0A58C9 : 0xFF0A84FF; }
    public static int gray()      { return light ? 0x99000000 : 0xFF9AA5B5; }

    /** 主按钮上的文字颜色（深色主题的亮绿配深字，亮色主题的深绿配白字） */
    public static int onAccent()  { return light ? 0xFFFFFFFF : 0xFF06120C; }

    public static int chipFill()  { return light ? 0x12000000 : 0x1AFFFFFF; }
    public static int chipLine()  { return light ? 0x22000000 : 0x30FFFFFF; }
    public static int selectFill(){ return light ? 0x1A000000 : 0x1FFFFFFF; }

    /** 玻璃几乎不染色，保持通透 */
    public static float glassTint() { return 0.02f; }

    /** 给按钮/选中态叠的颜色（在通透玻璃上） */
    public static int accentOverlay() { return light ? 0x3321964A : 0x3330D158; }
    public static int dangerOverlay() { return light ? 0x26D3211C : 0x33FF453A; }

    /** 壁纸平均亮度（0-255），来自 Adaptive 计算 */
    public static void computeFrom(Bitmap bmp) {
        float lum = Adaptive.averageLuminance(bmp);
        // > 150 视为亮色背景，用深色文字
        apply(lum > 150f);
    }
}
