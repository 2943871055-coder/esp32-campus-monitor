package com.campus.plug;

import android.content.Context;
import android.view.MotionEvent;
import android.view.VelocityTracker;
import android.view.ViewConfiguration;
import android.widget.FrameLayout;

/**
 * 横向跟手翻页容器：三页横排、手指 1:1 拖动、松手按位移+速度吸附。
 * 只做手势判定与位移计算，真正的绘制/动画由 MainActivity 的 applyOffset 负责，
 * 这样点击 tab 和手势滑动共用同一套位置模型，不会出现两套动画打架。
 */
public class SwipeHost extends FrameLayout {

    public interface Callback {
        /** 当前页位置（0..2，可带小数） */
        float currentOffset();
        /** 手指抓住页面（拦截成功）：调用方应立即停掉进行中的翻页动画，避免两边打架 */
        void onGrab();
        /** 拖动中：off 已含边缘阻尼 */
        void onDrag(float off);
        /** 松手：交出最终位置与横向速度（px/s） */
        void onSettle(float off, float velocity);
    }

    private Callback cb;
    private final int touchSlop;
    private final int minFlingVelocity;
    private VelocityTracker tracker;
    private float startOffset;
    private float downX, downY;
    private float lastOff;
    private boolean dragging;
    private float density;
    private int pageCount = 3;

    public SwipeHost(Context c) {
        super(c);
        ViewConfiguration vc = ViewConfiguration.get(c);
        touchSlop = vc.getScaledTouchSlop();
        minFlingVelocity = (int) (vc.getScaledMinimumFlingVelocity());
        density = c.getResources().getDisplayMetrics().density;
    }

    public void setCallback(Callback c) { this.cb = c; }

    public void setPageCount(int n) { pageCount = Math.max(1, n); }

    @Override
    public boolean onInterceptTouchEvent(MotionEvent e) {
        if (cb == null) return false;
        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                downX = e.getX();
                downY = e.getY();
                startOffset = cb.currentOffset();
                lastOff = startOffset;
                dragging = false;
                if (tracker != null) tracker.recycle();
                tracker = VelocityTracker.obtain();
                tracker.addMovement(e);
                break;
            case MotionEvent.ACTION_MOVE: {
                if (tracker != null) tracker.addMovement(e);
                float dx = e.getX() - downX;
                float dy = e.getY() - downY;
                // 横向意图明显才拦截，避免抢走页面内的竖向滚动；
                // 阈值别太大，否则正常斜着滑一下会被判成"不跟手"
                if (Math.abs(dx) > touchSlop && Math.abs(dx) >= Math.abs(dy)) {
                    dragging = true;
                    getParent().requestDisallowInterceptTouchEvent(true);
                    if (cb != null) cb.onGrab();     // 抓住页面：停掉正在跑的翻页动画
                    return true;
                }
                break;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL:
                if (tracker != null) { tracker.recycle(); tracker = null; }
                break;
        }
        return false;
    }

    @Override
    public boolean onTouchEvent(MotionEvent e) {
        if (cb == null) return false;
        if (tracker != null) tracker.addMovement(e);
        int w = getWidth() > 0 ? getWidth() : getResources().getDisplayMetrics().widthPixels;

        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_MOVE: {
                float dx = e.getX() - downX;
                float off = startOffset - dx / w;
                // 越界阻尼：拖到第一页左边 / 最后一页右边时只走 35%
                if (off < 0) off = off * 0.35f;
                else if (off > pageCount - 1) off = (pageCount - 1) + (off - (pageCount - 1)) * 0.35f;
                lastOff = off;
                cb.onDrag(off);
                return true;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL: {
                float vx = 0;
                if (tracker != null) {
                    tracker.computeCurrentVelocity(1000);
                    vx = tracker.getXVelocity();
                    tracker.recycle();
                    tracker = null;
                }
                // 手指左滑（vx<0）→ 页码增大
                float vel = -vx;
                cb.onSettle(lastOff, Math.abs(vel) < minFlingVelocity ? 0 : vel);
                dragging = false;
                return true;
            }
        }
        return true;
    }
}
