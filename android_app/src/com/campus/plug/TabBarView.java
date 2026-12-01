package com.campus.plug;

import android.animation.ValueAnimator;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.util.TypedValue;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;

import com.example.liquidglass.GlassMaterial;
import com.example.liquidglass.LiquidGlassView;

/**
 * 悬浮玻璃标签栏。选中指示不再是一块画出来的胶囊，而是一颗真正的玻璃水滴
 * （LiquidGlassView）叠在栏玻璃上：折射下方壁纸、跟随手指横向拖动、页面同步翻动 ——
 * iOS 26 液态玻璃的招牌交互：水滴、手指、界面三者联动。
 */
public class TabBarView extends FrameLayout {

    public interface Listener {
        void onSelect(int index);

        /** 手指按住水滴横向拖动：offset 为目标页面位置（0..2 小数），页面跟手 */
        default void onTrack(float offset) { }
    }

    private final Paint textPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Drawable[] icons = new Drawable[3];
    private final String[] labels = {"控制", "公告", "设置"};
    private final LiquidGlassView droplet;
    private final TabIconsView iconsView;
    private int selected = 0;
    private float pillPos = 0f;
    private Listener listener;
    private ValueAnimator anim;
    private float iconPx, gapPx, textPx;
    private float labelH;
    private float trackStartX = -1f;
    private boolean tracking;

    public TabBarView(Context c) {
        super(c);
        float d = c.getResources().getDisplayMetrics().density;
        iconPx = 21f * d;
        gapPx = 3f * d;
        textPx = TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_SP, 11,
                c.getResources().getDisplayMetrics());
        int[] res = {R.drawable.ic_tab_control, R.drawable.ic_tab_bell, R.drawable.ic_tab_gear};
        for (int i = 0; i < 3; i++) {
            icons[i] = c.getResources().getDrawable(res[i], c.getTheme()).mutate();
        }
        textPaint.setTextAlign(Paint.Align.CENTER);

        // 玻璃水滴：选中指示本体（独立透镜，叠在栏玻璃上）。
        // 库默认按形状短边压缩透镜参数（110dp 以下平方衰减），水滴只有 ~57dp 高，
        // 会被压到光学上不可见 —— 这里关掉压缩，手动给足折射带，再加一点白色染色，
        // 让水滴在亮暗壁纸上都读得出来
        droplet = new LiquidGlassView(c);
        droplet.setCornerRadius(999f * d);
        droplet.setBevelWidth(16f * d);
        droplet.setRefractionHeight(28f * d);
        droplet.setDispersionStrength(0.12f);
        droplet.setEnableSensorHighlight(true);
        droplet.setEnableAdaptiveTint(false);
        droplet.setAdaptiveLensScale(false);
        droplet.setEnableDynamicBackground(true);
        droplet.setEnablePressEffect(false);
        droplet.setCollectFrameStats(false);
        droplet.setMaterial(GlassMaterial.REGULAR);
        droplet.setBlurAmount(0.03f);
        droplet.setGlassTint(0xFFFFFF, 0.14f);
        GlassKit.register(droplet);
        FrameLayout.LayoutParams dlp = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        dlp.gravity = android.view.Gravity.CENTER_VERTICAL;
        addView(droplet, dlp);

        // 图标与文字画在水滴上层
        iconsView = new TabIconsView(c);
        addView(iconsView, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        setClickable(true);
        setFocusable(false);
        setFocusableInTouchMode(false);
    }

    public void setListener(Listener l) { listener = l; }

    public int getSelected() { return selected; }

    public void setSelected(int index, boolean animate) {
        if (index < 0 || index > 2) return;
        int old = selected;
        selected = index;
        if (!animate || !Ui.animationsOn(getContext())) {
            pillPos = index;
            placeDroplet();
            iconsView.invalidate();
            return;
        }
        if (anim != null) anim.cancel();
        anim = ValueAnimator.ofFloat(pillPos, index);
        anim.setDuration(300);
        anim.setInterpolator(Ui.EASE_OUT);
        anim.addUpdateListener(new ValueAnimator.AnimatorUpdateListener() {
            @Override public void onAnimationUpdate(ValueAnimator a) {
                pillPos = (float) a.getAnimatedValue();
                placeDroplet();
                iconsView.invalidate();
            }
        });
        anim.start();
    }

    /** 跟手：拖动页面时水滴直接贴着进度走（不跑动画） */
    public void followProgress(float offset) {
        if (anim != null) { anim.cancel(); anim = null; }
        pillPos = Math.max(0f, Math.min(2f, offset));
        int nearest = Math.round(pillPos);
        selected = Math.max(0, Math.min(2, nearest));
        placeDroplet();
        iconsView.invalidate();
    }

    @Override
    protected void onSizeChanged(int w, int h, int ow, int oh) {
        super.onSizeChanged(w, h, ow, oh);
        final int ww = w, hh = h;
        // 布局过程中改 LayoutParams 可能被吞，post 到下一拍稳稳落地
        post(new Runnable() {
            @Override public void run() {
                float cell = ww / 3f;
                FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) droplet.getLayoutParams();
                lp.width = (int) (cell * 0.76f);
                lp.height = (int) (hh * 0.84f);
                lp.leftMargin = (int) (cell * 0.12f);
                droplet.setLayoutParams(lp);
                placeDroplet();
            }
        });
    }

    /** 水滴位置：布局贴在 0.12cell 处，平移量 = pillPos * cell */
    private void placeDroplet() {
        if (getWidth() <= 0) return;
        float cell = getWidth() / 3f;
        droplet.setTranslationX(pillPos * cell);
        droplet.invalidate();   // 平移不重录显示列表，必须逐帧踢玻璃重采样
    }

    @Override
    public boolean onInterceptTouchEvent(MotionEvent e) {
        return true;   // 全部触摸由栏自己处理，避免水滴/图标层抢事件
    }

    @Override
    public boolean onTouchEvent(MotionEvent e) {
        float cell = getWidth() / 3f;
        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                trackStartX = e.getX();
                tracking = false;
                // 水滴果冻按压：按下放大，松开弹性回缩（与按钮的 Liquid Press 同语言）
                droplet.animate().scaleX(1.08f).scaleY(1.08f)
                        .setDuration(120).setInterpolator(Ui.EASE_OUT).start();
                return true;
            case MotionEvent.ACTION_MOVE: {
                if (cell <= 0) return true;
                if (!tracking && Math.abs(e.getX() - trackStartX) > cell * 0.12f) tracking = true;
                if (tracking) {
                    float target = Math.max(0f, Math.min(2f, (e.getX() - cell / 2f) / cell));
                    if (target != pillPos) {
                        pillPos = target;
                        int nearest = Math.max(0, Math.min(2, Math.round(pillPos)));
                        if (nearest != selected) selected = nearest;
                        placeDroplet();
                        iconsView.invalidate();
                        if (listener != null) listener.onTrack(pillPos);
                    }
                }
                return true;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL: {
                droplet.animate().scaleX(1f).scaleY(1f)
                        .setDuration(280).setInterpolator(Ui.SPRING).start();
                int idx;
                if (tracking) {
                    idx = Math.max(0, Math.min(2, Math.round(pillPos)));
                } else {
                    idx = (int) (e.getX() / cell);
                    if (idx < 0 || idx > 2) return true;
                }
                tracking = false;
                try {
                    performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP);
                } catch (Throwable ignored) { }
                setSelected(idx, true);
                if (listener != null) {
                    try {
                        listener.onSelect(idx);
                    } catch (Throwable t) {
                        CrashLog.note(getContext(), t);
                    }
                }
                performClick();
                return true;
            }
        }
        return true;
    }

    @Override
    public boolean performClick() {
        super.performClick();
        return true;
    }

    /** 图标 + 文字层：画在水滴上面，自身不响应触摸 */
    private class TabIconsView extends View {
        TabIconsView(Context c) {
            super(c);
            setClickable(false);
            setFocusable(false);
        }

        @Override
        protected void onDraw(Canvas canvas) {
            int w = getWidth(), h = getHeight();
            if (w == 0 || h == 0) return;
            float cell = w / 3f;
            // 每个 tab 格子单独测亮度：亮区黑字、暗区白字（蛙脚上自动翻白），
            // 再给文字加一圈反色光晕，混合背景（半亮半脚）也可读
            int[] loc = new int[2];
            getLocationOnScreen(loc);

            labelH = textPx;
            float groupH = iconPx + gapPx + labelH;
            float top = (h - groupH) / 2f;
            for (int i = 0; i < 3; i++) {
                float cx = cell * i + cell / 2f;
                boolean sel = (i == selected);
                int cellL = (int) (loc[0] + cell * i);
                float lum = Adaptive.regionLuminance(cellL, loc[1],
                        (int) cell, getHeight());
                boolean lightBg = lum > 0.58f;
                int subColor = lightBg ? 0x8A000000 : 0xB3FFFFFF;
                int txtColor = lightBg ? 0xFF0B0F14 : 0xFFF5F7FA;
                textPaint.setShadowLayer(textPx * 0.22f, 0, 0,
                        lightBg ? 0x7AFFFFFF : 0x7A000000);

                int color = sel ? Look.accent() : subColor;

                icons[i].setColorFilter(color, android.graphics.PorterDuff.Mode.SRC_IN);
                int iw = (int) iconPx, ih = (int) iconPx;
                int il = (int) (cx - iw / 2f);
                int it = (int) top;
                icons[i].setBounds(il, it, il + iw, it + ih);
                icons[i].draw(canvas);

                textPaint.setTextSize(textPx);
                textPaint.setTypeface(Typeface.create("sans-serif",
                        sel ? Typeface.BOLD : Typeface.NORMAL));
                textPaint.setColor(sel ? txtColor : subColor);
                canvas.drawText(labels[i], cx, top + iconPx + gapPx + labelH * 0.92f, textPaint);
            }
            textPaint.setShadowLayer(0, 0, 0, 0);
        }
    }
}
