package com.campus.plug;

import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.os.Build;
import android.provider.Settings;
import android.view.Gravity;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.animation.PathInterpolator;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import com.example.liquidglass.GlassMaterial;
import com.example.liquidglass.LiquidGlassView;

/** 视觉与动效语言：通透玻璃 + 黑白自适应 + 非线性动画。 */
public class Ui {

    public static int TEXT      = 0xFFF5F7FA;
    public static int SUB       = 0xB3FFFFFF;
    public static int TERTIARY  = 0x66FFFFFF;
    public static int HAIR      = 0x38FFFFFF;
    public static int GREEN     = 0xFF30D158;
    public static int RED       = 0xFFFF453A;
    public static int BLUE      = 0xFF0A84FF;
    public static int AMBER     = 0xFFFF9F0A;
    public static int GRAY      = 0xFF9AA5B5;
    public static int ACCENT_ON = 0xFF06120C;

    public static final PathInterpolator EASE_OUT =
            new PathInterpolator(0.22f, 1f, 0.36f, 1f);
    public static final PathInterpolator EASE_IN_OUT =
            new PathInterpolator(0.42f, 0f, 0.18f, 1f);
    public static final PathInterpolator SPRING =
            new PathInterpolator(0.34f, 1.35f, 0.64f, 1f);

    public static void applyTheme() {
        TEXT = Look.text();
        SUB = Look.sub();
        TERTIARY = Look.tertiary();
        HAIR = Look.hair();
        GREEN = Look.accent();
        RED = Look.danger();
        BLUE = Look.blue();
        AMBER = Look.warn();
        GRAY = Look.gray();
        ACCENT_ON = Look.onAccent();
    }

    public static int dp(Context c, float v) {
        return (int) (c.getResources().getDisplayMetrics().density * v + 0.5f);
    }

    public static boolean animationsOn(Context c) {
        try {
            float scale = Settings.Global.getFloat(c.getContentResolver(),
                    Settings.Global.ANIMATOR_DURATION_SCALE, 1f);
            return Build.VERSION.SDK_INT < 26 || (scale > 0f && android.animation.ValueAnimator.areAnimatorsEnabled());
        } catch (Exception e) {
            return true;
        }
    }

    public static TextView text(Context c, String s, float sp, int color, boolean bold) {
        TextView t = new TextView(c);
        t.setText(s);
        t.setTextSize(sp);
        t.setTextColor(color);
        t.setLetterSpacing(0.01f);
        t.setTypeface(Typeface.create("sans-serif", bold ? Typeface.BOLD : Typeface.NORMAL));
        return t;
    }

    /**
     * 悬浮阴影：轮廓跟随圆角，交给系统 elevation 合成（几乎零成本），
     * 再单独调 spot / ambient 让阴影更「厚」一点。
     */
    public static void shadow(View v, float elevDp, final float radiusDp) {
        final Context c = v.getContext();
        v.setOutlineProvider(new android.view.ViewOutlineProvider() {
            @Override public void getOutline(View view, android.graphics.Outline outline) {
                outline.setRoundRect(0, 0, view.getWidth(), view.getHeight(),
                        dp(view.getContext(), radiusDp));
            }
        });
        v.setClipToOutline(false);
        v.setElevation(dp(c, elevDp));
        if (Build.VERSION.SDK_INT >= 28) {
            v.setOutlineAmbientShadowColor(0x59000000);
            v.setOutlineSpotShadowColor(0x8C000000);
        }
    }

    /** 按「这一块背后的壁纸亮不亮」决定黑字还是白字（每个组件独立） */
    public static void tone(View root, boolean lightBg) {
        if (root == null) return;
        // 明暗没变就别再改颜色：每次 setTextColor 都会让整页重新排版，是抖动的来源之一
        Boolean last = TONE_MODE.get(root);
        if (last != null && last == lightBg) return;
        TONE_MODE.put(root, lightBg);
        applyTone(root, lightBg);
    }

    private static final java.util.WeakHashMap<View, Boolean> TONE_MODE =
            new java.util.WeakHashMap<>();

    private static void applyTone(View root, boolean lightBg) {
        if (root instanceof TextView) {
            TextView t = (TextView) root;
            t.setTextColor(adapt(t.getCurrentTextColor(), lightBg));
        }
        if (root instanceof ViewGroup) {
            ViewGroup g = (ViewGroup) root;
            for (int i = 0; i < g.getChildCount(); i++) applyTone(g.getChildAt(i), lightBg);
        }
    }

    /** 保留色相与透明度，只把明度推到背景的另一端 */
    private static int adapt(int color, boolean lightBg) {
        float a = ((color >>> 24) & 0xFF) / 255f;
        float[] hsv = new float[3];
        android.graphics.Color.colorToHSV(color, hsv);
        if (hsv[1] < 0.12f) {
            hsv[2] = lightBg ? 0.10f : 0.97f;          // 中性色：直接翻
        } else {
            hsv[2] = lightBg ? Math.min(hsv[2], 0.42f) // 彩色：压暗/提亮，保留色相
                    : Math.max(hsv[2], 0.80f);
        }
        int rgb = android.graphics.Color.HSVToColor(hsv);
        return ((int) (a * 255) << 24) | (rgb & 0x00FFFFFF);
    }

    public static GradientDrawable chip(Context c) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(Look.chipFill());
        g.setCornerRadius(dp(c, 16));
        g.setStroke(dp(c, 1), Look.chipLine());
        return g;
    }

    public static GradientDrawable pill(Context c, int fill, int stroke, float radiusDp) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(fill);
        g.setCornerRadius(dp(c, radiusDp));
        g.setStroke(dp(c, 1), stroke);
        return g;
    }

    /**
     * 带图标 + 按压回弹 + 触感反馈的按钮。
     * 按钮本身是一块独立的液态玻璃透镜，叠在所在卡片的玻璃上（玻璃叠玻璃），
     * 与卡片一样实时折射壁纸；语义色只留在图标和文字上。
     */
    public static View glassButton(final Context c, String label, int iconRes,
                                   int overlay, int textColor, float sp,
                                   final View.OnClickListener l) {
        final LiquidGlassView holder = new LiquidGlassView(c);
        float d = c.getResources().getDisplayMetrics().density;
        boolean iconOnly = label == null || label.isEmpty();
        holder.setCornerRadius(18f * d);
        holder.setBevelWidth(14f * d);
        holder.setRefractionHeight(20f * d);
        holder.setDispersionStrength(0.06f);
        holder.setEnableSensorHighlight(true);
        holder.setEnableAdaptiveTint(false);
        holder.setEnableDynamicBackground(true);
        holder.setCollectFrameStats(false);
        holder.setMaterial(GlassMaterial.REGULAR);
        holder.setBlurAmount(0.04f);
        // 果冻按压（ColorOS 17 风格）：库内置 Liquid Press —— 按压时整块玻璃放大 +
        // 指尖下方折射凸起，松手弹性缩回。pressScale > 1 = 按压变大
        holder.setEnablePressEffect(true);
        holder.setPressScale(1.045f);
        if (iconOnly) {
            // 纯图标按钮：横竖 padding 相等 → 正方形胶囊；图标直接挂 holder 居中，
            // 不再套那层会带偏移的 LinearLayout
            holder.setPadding(dp(c, 12), dp(c, 10), dp(c, 12), dp(c, 10));
        } else {
            holder.setPadding(dp(c, 8), dp(c, 13), dp(c, 8), dp(c, 13));
        }
        GlassKit.register(holder);
        holder.setClickable(true);
        holder.setFocusable(false);
        holder.setFocusableInTouchMode(false);
        shadow(holder, 2.5f, 18f);

        if (iconOnly) {
            // 图标直接进 holder，由 FrameLayout 的 CENTER 精确居中（不再经中间层）
            if (iconRes != 0) {
                ImageView icon = new ImageView(c);
                icon.setImageResource(iconRes);
                icon.setColorFilter(textColor);
                FrameLayout.LayoutParams ilp = new FrameLayout.LayoutParams(
                        dp(c, 20), dp(c, 20));
                ilp.gravity = Gravity.CENTER;
                holder.addView(icon, ilp);
            }
        } else {
            LinearLayout inner = new LinearLayout(c);
            inner.setOrientation(LinearLayout.HORIZONTAL);
            inner.setGravity(Gravity.CENTER);
            if (iconRes != 0) {
                ImageView icon = new ImageView(c);
                icon.setImageResource(iconRes);
                icon.setColorFilter(textColor);
                LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(
                        dp(c, 18), dp(c, 18));
                ilp.rightMargin = dp(c, 7);
                inner.addView(icon, ilp);
            }
            TextView tv = text(c, label, sp, textColor, true);
            inner.addView(tv);
            FrameLayout.LayoutParams il = new FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            il.gravity = Gravity.CENTER;
            holder.addView(inner, il);
        }

        // 按压动效完全交给库的 Liquid Press（见上），不再做旧的“按下去缩小”

        holder.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                try {
                    v.performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP);
                } catch (Throwable ignored) { }
                try {
                    l.onClick(v);
                } catch (Throwable t) {
                    CrashLog.note(c, t);
                    android.widget.Toast.makeText(c, "操作失败：" + t,
                            android.widget.Toast.LENGTH_LONG).show();
                }
            }
        });
        return holder;
    }

    public static void staggerIn(View v, int index, Context c) {
        if (!animationsOn(c)) return;
        v.setAlpha(0f);
        v.setTranslationY(dp(c, 14));
        v.animate().alpha(1f).translationY(0f)
                .setStartDelay(index * 45L)
                .setDuration(520)
                .setInterpolator(EASE_OUT)
                .start();
    }

    public static void refreshValue(View v, Context c) {
        if (!animationsOn(c)) return;
        v.setAlpha(0.45f);
        v.animate().alpha(1f).setDuration(220).setInterpolator(EASE_OUT).start();
    }

    public static View divider(Context c) {
        View v = new View(c);
        v.setBackgroundColor(Look.hair());
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(c, 1));
        v.setLayoutParams(lp);
        return v;
    }

    public static ImageView icon(Context c, int res, float sizeDp, int color) {
        ImageView iv = new ImageView(c);
        iv.setImageResource(res);
        iv.setColorFilter(color);
        return iv;
    }

    public static Drawable tinted(Context c, int res, int color) {
        Drawable d = c.getResources().getDrawable(res, c.getTheme()).mutate();
        d.setColorFilter(color, android.graphics.PorterDuff.Mode.SRC_IN);
        return d;
    }
}
