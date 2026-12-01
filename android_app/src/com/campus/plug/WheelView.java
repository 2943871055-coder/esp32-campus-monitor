package com.campus.plug;

import android.animation.ValueAnimator;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.view.MotionEvent;
import android.view.VelocityTracker;
import android.view.View;
import android.view.animation.DecelerateInterpolator;

/** iOS 风格滚轮：惯性、吸附、中心高亮带、远近项渐隐、触感反馈。 */
public class WheelView extends View {

    public interface OnChangeListener { void onChanged(int value); }

    private int minValue = 0;
    private int maxValue = 59;
    private float offset = 0f;
    private float itemHeight;
    private final Paint textPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint bandPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint bandLine = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final RectF band = new RectF();
    private ValueAnimator animator;
    private VelocityTracker tracker;
    private float lastY;
    private boolean dragging;
    private int lastTicked = Integer.MIN_VALUE;
    private OnChangeListener listener;

    public WheelView(Context c) {
        super(c);
        float d = c.getResources().getDisplayMetrics().density;
        itemHeight = 44f * d;
        bandLine.setStyle(Paint.Style.STROKE);
        bandLine.setStrokeWidth(d);
        setWillNotDraw(false);
        setClickable(true);
        setFocusable(true);
    }

    public void setRange(int min, int max) {
        minValue = min;
        maxValue = max;
        offset = Math.max(min, Math.min(max, offset));
        invalidate();
    }

    public void setValue(int v) {
        offset = Math.max(minValue, Math.min(maxValue, v));
        lastTicked = (int) Math.round(offset);
        invalidate();
    }

    public int getValue() {
        return (int) Math.max(minValue, Math.min(maxValue, Math.round(offset)));
    }

    public void setOnChangeListener(OnChangeListener l) { listener = l; }

    @Override
    protected void onMeasure(int widthSpec, int heightSpec) {
        int w = resolveSize((int) (120 * getResources().getDisplayMetrics().density), widthSpec);
        int h = (int) (itemHeight * 5);
        setMeasuredDimension(w, h);
    }

    @Override
    protected void onDraw(Canvas canvas) {
        int w = getWidth();
        float centerY = getHeight() / 2f;

        band.set(6, centerY - itemHeight / 2f + 2, w - 6, centerY + itemHeight / 2f - 2);
        bandPaint.setColor(Look.isLight() ? 0x14000000 : 0x1FFFFFFF);
        canvas.drawRoundRect(band, 14, 14, bandPaint);
        bandLine.setColor(Look.hair());
        canvas.drawRoundRect(band, 14, 14, bandLine);

        int center = (int) Math.round(offset);
        for (int i = center - 3; i <= center + 3; i++) {
            if (i < minValue || i > maxValue) continue;
            float d = Math.abs(i - offset);
            if (d > 2.8f) continue;
            float alpha = 1f - d * 0.32f;
            if (alpha <= 0.12f) continue;

            boolean sel = (i == center);
            textPaint.setTextSize((sel ? 22 : 18) * getResources().getDisplayMetrics().density);
            textPaint.setTypeface(Typeface.create("sans-serif",
                    sel ? Typeface.BOLD : Typeface.NORMAL));
            textPaint.setColor(Look.text());
            textPaint.setAlpha((int) (alpha * 255));
            textPaint.setTextAlign(Paint.Align.CENTER);

            String s = String.format(java.util.Locale.CHINA, "%02d", i);
            float size = textPaint.getTextSize();
            float y = centerY + (i - offset) * itemHeight + size * 0.35f;
            canvas.drawText(s, w / 2f, y, textPaint);
        }
    }

    @Override
    public boolean onTouchEvent(MotionEvent e) {
        if (tracker == null) tracker = VelocityTracker.obtain();
        tracker.addMovement(e);

        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                if (animator != null) animator.cancel();
                dragging = true;
                lastY = e.getY();
                return true;

            case MotionEvent.ACTION_MOVE:
                if (!dragging) return false;
                float dy = e.getY() - lastY;
                lastY = e.getY();
                offset -= dy / itemHeight;
                offset = Math.max(minValue, Math.min(maxValue, offset));
                tickIfChanged();
                invalidate();
                return true;

            case MotionEvent.ACTION_UP:
                if (!dragging) return false;
                dragging = false;
                tracker.computeCurrentVelocity(1000);
                float vy = tracker.getYVelocity();
                float projected = offset - (vy / itemHeight) * 0.35f;
                int target = (int) Math.round(projected);
                target = Math.max(minValue, Math.min(maxValue, target));
                animateTo(target);
                tracker.recycle();
                tracker = null;
                return true;

            case MotionEvent.ACTION_CANCEL:
                dragging = false;
                animateTo(getValue());
                if (tracker != null) { tracker.recycle(); tracker = null; }
                return true;
        }
        return super.onTouchEvent(e);
    }

    private void tickIfChanged() {
        int v = getValue();
        if (v != lastTicked) {
            lastTicked = v;
            performHapticFeedback(android.view.HapticFeedbackConstants.CLOCK_TICK);
        }
    }

    private void animateTo(int target) {
        if (animator != null) animator.cancel();
        final float start = offset;
        final float end = target;
        if (Math.abs(end - start) < 0.01f) {
            offset = end;
            invalidate();
            if (listener != null) listener.onChanged(getValue());
            return;
        }
        animator = ValueAnimator.ofFloat(0f, 1f);
        animator.setDuration(280);
        animator.setInterpolator(new DecelerateInterpolator(1.6f));
        animator.addUpdateListener(new ValueAnimator.AnimatorUpdateListener() {
            @Override public void onAnimationUpdate(ValueAnimator a) {
                float t = (float) a.getAnimatedValue();
                offset = start + (end - start) * t;
                tickIfChanged();
                invalidate();
            }
        });
        animator.addListener(new android.animation.AnimatorListenerAdapter() {
            @Override public void onAnimationEnd(android.animation.Animator a) {
                offset = end;
                lastTicked = (int) end;
                invalidate();
                if (listener != null) listener.onChanged(getValue());
            }
        });
        animator.start();
    }
}
