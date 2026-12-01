package com.campus.plug;

import android.view.View;
import android.view.ViewGroup;

import com.example.liquidglass.GlassAccessibilityMode;
import com.example.liquidglass.LiquidGlassView;

import java.util.ArrayList;

/**
 * 成熟液态玻璃库（QWEA0/Liquid-Glass-Android，API 33+ 单 pass AGSL 透镜管线）的统一接入口。
 *
 * 之前自研的 GlassMaterial 是「预模糊壁纸贴片」：硬件加速动画期间 Drawable.draw()
 * 不会重执行，uOffset 冻结，玻璃内容不跟着移动 —— 这就是"图片糊在组件上"和换页
 * 白内障的根因。这套库用 RenderNode + RuntimeShader 在 GPU 上逐帧折射真实背景，
 * 玻璃挪动时按屏幕坐标重新采样，从架构上消掉了那类 bug。
 *
 * 所有玻璃视图在此注册：统一采样「壁纸视图」、统一受设置页的玻璃开关控制。
 */
public final class GlassKit {

    private static final ArrayList<LiquidGlassView> ALL = new ArrayList<>();
    private static View backdrop = null;
    private static boolean enabled = true;
    private static float frost = 0.035f;   // 玻璃雾度（backdrop blur 半径系数）

    private GlassKit() { }

    /** 重建界面时清空注册表（旧 View 已随界面销毁），并带入玻璃开关状态 */
    public static void reset(boolean glassOn) {
        ALL.clear();
        backdrop = null;
        enabled = glassOn;
    }

    /** 所有玻璃统一采样壁纸视图：玻璃在屏幕上的覆盖区域由库按坐标实时换算 */
    public static void setBackdrop(View v) {
        backdrop = v;
        if (v == null) return;
        for (LiquidGlassView g : ALL) g.setBackdropSource(v);
    }

    /** 设置页「液态玻璃」开关：关 = 全部退化为不透明材质 */
    public static void setEnabled(boolean on) {
        enabled = on;
        GlassAccessibilityMode m = on ? GlassAccessibilityMode.AUTO
                                      : GlassAccessibilityMode.FORCE_OPAQUE;
        for (LiquidGlassView g : ALL) g.setAccessibilityMode(m);
    }

    /** 玻璃雾度（backdrop blur 半径）：设置页三档实时调节，新建玻璃也自动继承 */
    public static void setFrost(float blurAmount) {
        frost = blurAmount;
        for (LiquidGlassView g : ALL) g.setBlurAmount(blurAmount);
    }

    /** 设置页三档雾度：0 清透 / 1 标准 / 2 磨砂 */
    public static void setFrostDensity(int level) {
        setFrost(level <= 0 ? 0.012f : level == 1 ? 0.035f : 0.07f);
    }

    static void register(LiquidGlassView g) {
        ALL.add(g);
        g.setBlurAmount(frost);
        if (backdrop != null) g.setBackdropSource(backdrop);
        g.setAccessibilityMode(enabled ? GlassAccessibilityMode.AUTO
                                       : GlassAccessibilityMode.FORCE_OPAQUE);
    }

    /** 玻璃跟着内容移动/滚动时，容器平移不会重录子视图的显示列表 —— 逐帧踢它重画 */
    public static void invalidateGroup(ViewGroup col) {
        if (col == null) return;
        for (int i = 0; i < col.getChildCount(); i++) invalidateTree(col.getChildAt(i));
    }

    /** 递归重绘子树里所有玻璃（卡片玻璃里还叠着按钮玻璃，一层都不能漏） */
    public static void invalidateTree(View v) {
        if (v == null) return;
        if (v instanceof LiquidGlassView) v.invalidate();
        if (v instanceof ViewGroup) {
            ViewGroup g = (ViewGroup) v;
            for (int i = 0; i < g.getChildCount(); i++) invalidateTree(g.getChildAt(i));
        }
    }
}
