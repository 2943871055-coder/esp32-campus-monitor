package com.campus.plug;

import android.content.Context;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;

import com.example.liquidglass.GlassMaterial;
import com.example.liquidglass.LiquidGlassView;

/**
 * 玻璃卡片：LiquidGlassView（真 AGSL 透镜：SDF 折射 + 色散 + 重力高光）做容器，
 * 内部挂一个竖排 LinearLayout。addView 全部委托给内容列，原卡片构建代码零改动。
 */
public class GlassCard extends LiquidGlassView {

    public final LinearLayout content;

    public GlassCard(Context c) {
        super(c);
        float d = c.getResources().getDisplayMetrics().density;
        content = new LinearLayout(c);
        content.setOrientation(LinearLayout.VERTICAL);
        // 注意：addView(View, LayoutParams) 会虚分派到本类重写的三参 addView（委托给 content），
        // 必须直接调三参 super 实现，否则 content 会被塞进自己形成环，布局时 StackOverflow
        super.addView(content, -1, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        // 透镜参数：24dp 圆角、边缘折射带 + 轻色散 + 重力高光
        setCornerRadius(24f * d);
        setBevelWidth(26f * d);
        setRefractionHeight(44f * d);
        setDispersionStrength(0.08f);
        setEnableSensorHighlight(true);
        // 库的自适应染色会在亮壁纸上主动压暗玻璃（可读性优先），和「通透」相反，关掉
        setEnableAdaptiveTint(false);
        setEnableDynamicBackground(true);
        setEnablePressEffect(false);
        setEnableShadow(false);
        setCollectFrameStats(false);
        // REGULAR 自身压暗为 0（发灰的其实是 CLEAR 的固定 16% 压暗层），
        // 关掉自适应染色（亮壁纸主动压暗），再调低模糊量 → 通透且不发灰
        setMaterial(GlassMaterial.REGULAR);
        setBlurAmount(0.035f);
        // 内部按钮按压时会放大（Liquid Press），祖先链放开裁剪：
        // clipChildren 放行越界绘制，clipToPadding 放行绘制进 padding 区（否则宽按钮
        // 按压放大会被 padding 边缘齐切成方框）
        setClipChildren(false);
        setClipToPadding(false);
        content.setClipChildren(false);
        content.setClipToPadding(false);
        GlassKit.register(this);
    }

    @Override public void addView(View child) { content.addView(child); }

    @Override public void addView(View child, int index) { content.addView(child, index); }

    @Override public void addView(View child, int w, int h) { content.addView(child, w, h); }

    @Override public void addView(View child, ViewGroup.LayoutParams p) { content.addView(child, p); }

    @Override public void addView(View child, int index, ViewGroup.LayoutParams p) {
        content.addView(child, index, p);
    }

    @Override public void removeAllViews() { content.removeAllViews(); }
}
