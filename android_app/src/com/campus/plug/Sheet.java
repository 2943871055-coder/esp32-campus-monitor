package com.campus.plug;

import android.animation.ValueAnimator;
import android.app.Activity;
import android.graphics.Color;
import android.graphics.RenderEffect;
import android.graphics.Shader;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.util.WeakHashMap;

import com.example.liquidglass.GlassMaterial;
import com.example.liquidglass.LiquidGlassView;

/**
 * 页面内浮层：从点击的按钮位置“张开”，关闭时原路缩回。
 * 浮层本体是真 AGSL 液态玻璃透镜（成熟库），采样壁纸视图；张合动画逐帧重绘玻璃。
 */
public class Sheet {

    private static final WeakHashMap<Activity, Sheet> TOP = new WeakHashMap<>();

    private final Activity activity;
    private final ViewGroup contentRoot;
    private final View appRoot;
    private final FrameLayout overlay;
    private final View scrim;
    private final LiquidGlassView sheetView;
    private final LinearLayout body;
    private final LinearLayout contentBox;
    private final LinearLayout buttons;

    private View origin;
    private boolean showing;
    private boolean dismissing;
    private final java.util.List<TextView> primaryLabels = new java.util.ArrayList<>();
    private final java.util.List<Integer> primaryColors = new java.util.ArrayList<>();

    // 张开前的变换（关闭时原路返回）
    private float fromScaleX = 0.25f, fromScaleY = 0.15f;
    private float fromTx = 0f, fromTy = 0f;

    private Sheet(Activity a) {
        activity = a;
        int dp = (int) (a.getResources().getDisplayMetrics().density + 0.5f);
        contentRoot = a.findViewById(android.R.id.content);
        appRoot = contentRoot.getChildAt(0);

        overlay = new FrameLayout(a);
        overlay.setClickable(true);

        scrim = new View(a);
        scrim.setBackgroundColor(0xFF000000);
        scrim.setAlpha(0f);
        overlay.addView(scrim, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        scrim.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { dismiss(); }
        });

        sheetView = new LiquidGlassView(a);
        sheetView.setClickable(true);
        float den = a.getResources().getDisplayMetrics().density;
        sheetView.setCornerRadius(30f * den);
        sheetView.setBevelWidth(26f * den);
        sheetView.setRefractionHeight(44f * den);
        sheetView.setDispersionStrength(0.08f);
        sheetView.setEnableSensorHighlight(true);
        sheetView.setEnableAdaptiveTint(false);
        sheetView.setEnableDynamicBackground(true);
        sheetView.setEnablePressEffect(false);
        sheetView.setCollectFrameStats(false);
        sheetView.setMaterial(GlassMaterial.REGULAR);
        sheetView.setBlurAmount(0.045f);
        GlassKit.register(sheetView);

        body = new LinearLayout(a);
        body.setOrientation(LinearLayout.VERTICAL);
        body.setPadding(dp(18), dp(10), dp(18), dp(22));
        sheetView.addView(body, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        View handle = new View(a);
        handle.setBackgroundColor(Look.tertiary());
        LinearLayout.LayoutParams hlp = new LinearLayout.LayoutParams(dp(36), dp(4));
        hlp.gravity = Gravity.CENTER_HORIZONTAL;
        hlp.topMargin = dp(2);
        hlp.bottomMargin = dp(8);
        body.addView(handle, hlp);

        LinearLayout titleRow = new LinearLayout(a);
        titleRow.setOrientation(LinearLayout.HORIZONTAL);
        titleRow.setGravity(Gravity.CENTER_VERTICAL);
        titleView = Ui.text(a, "", 20, Look.text(), true);
        titleRow.addView(titleView, new LinearLayout.LayoutParams(0,
                ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        destructive = Ui.text(a, "", 14, Look.danger(), true);
        destructive.setPadding(dp(10), dp(2), 0, dp(2));
        destructive.setVisibility(View.GONE);
        titleRow.addView(destructive);
        body.addView(titleRow, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        contentBox = new LinearLayout(a);
        contentBox.setOrientation(LinearLayout.VERTICAL);
        contentBox.setPadding(0, dp(6), 0, 0);
        body.addView(contentBox, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        buttons = new LinearLayout(a);
        buttons.setOrientation(LinearLayout.VERTICAL);
        body.addView(buttons, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        int navInset = 0;
        if (android.os.Build.VERSION.SDK_INT >= 30 && a.getWindow() != null) {
            android.view.WindowInsets ins = a.getWindow().getDecorView().getRootWindowInsets();
            if (ins != null) navInset = ins.getInsets(android.view.WindowInsets.Type.navigationBars()).bottom;
        }
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.gravity = Gravity.BOTTOM;
        lp.leftMargin = dp(10);
        lp.rightMargin = dp(10);
        lp.bottomMargin = navInset + dp(10);
        overlay.addView(sheetView, lp);
    }

    private TextView titleView;
    private TextView destructive;

    public static Sheet create(Activity a) { return new Sheet(a); }

    private int dp(int v) { return Ui.dp(activity, v); }

    public Sheet origin(View v) { origin = v; return this; }

    public Sheet title(String t) { titleView.setText(t); return this; }

    public Sheet destructive(String label, final Runnable r) {
        destructive.setText(label);
        destructive.setVisibility(View.VISIBLE);
        destructive.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                try { v.performHapticFeedback(android.view.HapticFeedbackConstants.CONTEXT_CLICK); }
                catch (Throwable ignored) { }
                try { r.run(); } catch (Throwable t) {
                    CrashLog.note(activity, t);
                    android.widget.Toast.makeText(activity, "操作失败：" + t,
                            android.widget.Toast.LENGTH_LONG).show();
                }
            }
        });
        return this;
    }

    public Sheet content(View v) {
        LinearLayout.LayoutParams lp;
        if (v.getLayoutParams() instanceof LinearLayout.LayoutParams) {
            lp = (LinearLayout.LayoutParams) v.getLayoutParams();
        } else {
            lp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        }
        contentBox.addView(v, lp);
        return this;
    }

    public Sheet primary(String label, Runnable r) { return primary(label, r, false); }

    public Sheet primaryDanger(String label, Runnable r) { return primary(label, r, true); }

    private Sheet primary(String label, final Runnable r, boolean danger) {
        TextView b = new TextView(activity);
        b.setText(label);
        b.setTextSize(16);
        b.setTypeface(android.graphics.Typeface.DEFAULT_BOLD);
        b.setTextColor(danger ? 0xFFFFFFFF : Look.onAccent());
        b.setGravity(Gravity.CENTER);
        b.setPadding(0, dp(15), 0, dp(15));
        int fill = danger
                ? (Look.isLight() ? 0xEBC0392B : 0xE6FF453A)
                : (Look.isLight() ? 0xEB0B7A3B : 0xE630D158);
        android.graphics.drawable.GradientDrawable gd = new android.graphics.drawable.GradientDrawable();
        gd.setColor(fill);
        gd.setCornerRadius(dp(18));
        b.setBackground(gd);
        primaryLabels.add(b);
        primaryColors.add(b.getTextColors().getDefaultColor());
        b.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                try { v.performHapticFeedback(android.view.HapticFeedbackConstants.KEYBOARD_TAP); }
                catch (Throwable ignored) { }
                try { r.run(); } catch (Throwable t) {
                    CrashLog.note(activity, t);
                    android.widget.Toast.makeText(activity, "操作失败：" + t,
                            android.widget.Toast.LENGTH_LONG).show();
                }
            }
        });
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(14);
        buttons.addView(b, lp);
        return this;
    }

    public Sheet secondary(String label, final Runnable r) {
        TextView b = Ui.text(activity, label, 14, Look.sub(), false);
        b.setGravity(Gravity.CENTER);
        b.setPadding(0, dp(12), 0, dp(12));
        b.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { r.run(); }
        });
        buttons.addView(b, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return this;
    }

    public Sheet cancel(final Runnable r) {
        TextView b = Ui.text(activity, "取消", 14, Look.sub(), false);
        b.setGravity(Gravity.CENTER);
        b.setPadding(0, dp(13), 0, dp(4));
        b.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { r.run(); }
        });
        buttons.addView(b, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return this;
    }

    public boolean isShowing() { return showing; }

    public void show() {
        Sheet prev = TOP.get(activity);
        if (prev != null && prev != this) prev.removeImmediately();
        TOP.put(activity, this);

        showing = true;
        // 初始不可见，布局完成后再从按钮位置张开
        sheetView.setAlpha(0f);
        contentRoot.addView(overlay, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        overlay.post(new Runnable() {
            @Override public void run() { startOpen(); }
        });
    }

    private void startOpen() {
        if (!showing) return;
        int sw = sheetView.getWidth(), sh = sheetView.getHeight();
        if (sw == 0 || sh == 0) {
            overlay.post(new Runnable() { @Override public void run() { startOpen(); } });
            return;
        }

        int[] sLoc = new int[2];
        sheetView.getLocationOnScreen(sLoc);
        float scx = sLoc[0] + sw / 2f;
        float scy = sLoc[1] + sh / 2f;
        float ocx, ocy, ow, oh;
        if (origin != null && origin.isShown()) {
            int[] oLoc = new int[2];
            origin.getLocationOnScreen(oLoc);
            ow = Math.max(dp(30), origin.getWidth());
            oh = Math.max(dp(24), origin.getHeight());
            ocx = oLoc[0] + ow / 2f;
            ocy = oLoc[1] + oh / 2f;
        } else {
            ow = dp(70);
            oh = dp(30);
            ocx = sLoc[0] + sw / 2f;
            ocy = sLoc[1] + sh;
        }

        fromScaleX = Math.max(0.18f, Math.min(0.62f, ow / sw));
        fromScaleY = Math.max(0.10f, Math.min(0.50f, oh / sh));
        fromTx = ocx - scx;
        fromTy = ocy - scy;

        sheetView.setPivotX(sw / 2f);
        sheetView.setPivotY(sh / 2f);
        sheetView.setScaleX(fromScaleX);
        sheetView.setScaleY(fromScaleY);
        sheetView.setTranslationX(fromTx);
        sheetView.setTranslationY(fromTy);
        // 从全透明长出来：玻璃缩得很小时折射带会占满整个形状（丑陋小方块），
        // 透明度保证它只在大尺寸时可见
        sheetView.setAlpha(0f);

        body.setAlpha(0f);
        sheetView.setVisibility(View.VISIBLE);
        // 浮层文字按其所处位置的壁纸明暗选黑/白（主按钮文字保持原色，不参与翻转）
        try {
            int[] sLoc2 = new int[2];
            sheetView.getLocationOnScreen(sLoc2);
            float lum = Adaptive.regionLuminance(sLoc2[0], sLoc2[1],
                    sheetView.getWidth(), sheetView.getHeight());
            Ui.tone(body, lum > 0.58f);
            for (int i = 0; i < primaryLabels.size(); i++) {
                primaryLabels.get(i).setTextColor(primaryColors.get(i));
            }
        } catch (Throwable ignored) { }
        // 容器的 scale/translation 动画不会重录玻璃的显示列表，逐帧踢它重画，
        // 折射内容才能跟着浮层实时更新（库文档明确要求这一点）
        sheetView.animate().scaleX(1f).scaleY(1f)
                .translationX(0f).translationY(0f).alpha(1f)
                .setDuration(460).setInterpolator(Ui.SPRING)
                .setUpdateListener(new ValueAnimator.AnimatorUpdateListener() {
                    @Override public void onAnimationUpdate(ValueAnimator anim) {
                        sheetView.invalidate();
                    }
                })
                .start();
        body.animate().alpha(1f).setStartDelay(120).setDuration(240)
                .setInterpolator(Ui.EASE_OUT).start();
        scrim.animate().alpha(0.38f).setDuration(260).start();
        animateBlur(0f, 10f, 300);
    }

    public void dismiss() {
        if (!showing || dismissing) return;
        dismissing = true;
        sheetView.animate().cancel();
        body.animate().cancel();
        scrim.animate().cancel();
        sheetView.animate().scaleX(fromScaleX).scaleY(fromScaleY)
                .translationX(fromTx).translationY(fromTy).alpha(0f)
                .setDuration(300).setInterpolator(Ui.EASE_IN_OUT)
                .setUpdateListener(new ValueAnimator.AnimatorUpdateListener() {
                    @Override public void onAnimationUpdate(ValueAnimator anim) {
                        sheetView.invalidate();
                    }
                })
                .start();
        body.animate().alpha(0f).setDuration(140).start();
        scrim.animate().alpha(0f).setDuration(240).start();
        animateBlur(10f, 0f, 260);
        overlay.postDelayed(new Runnable() {
            @Override public void run() { removeNow(); }
        }, 320);
    }

    private void removeImmediately() { removeNow(); }

    private void removeNow() {
        showing = false;
        dismissing = false;
        if (overlay.getParent() != null) contentRoot.removeView(overlay);
        if (TOP.get(activity) == this) TOP.remove(activity);
        if (appRoot != null && android.os.Build.VERSION.SDK_INT >= 31) {
            appRoot.setRenderEffect(null);
        }
    }

    private void animateBlur(float fromDp, float toDp, long duration) {
        if (appRoot == null || android.os.Build.VERSION.SDK_INT < 31) return;
        final float density = activity.getResources().getDisplayMetrics().density;
        ValueAnimator a = ValueAnimator.ofFloat(fromDp * density, toDp * density);
        a.setDuration(duration);
        a.addUpdateListener(new ValueAnimator.AnimatorUpdateListener() {
            @Override public void onAnimationUpdate(ValueAnimator anim) {
                float r = (float) anim.getAnimatedValue();
                try {
                    appRoot.setRenderEffect(RenderEffect.createBlurEffect(
                            r, r, Shader.TileMode.CLAMP));
                } catch (Throwable ignored) { }
            }
        });
        a.start();
    }

    /** MainActivity 返回键用：关闭最上层浮层 */
    public static boolean closeTop(Activity a) {
        Sheet s = TOP.get(a);
        if (s != null && s.showing) { s.dismiss(); return true; }
        return false;
    }
}
