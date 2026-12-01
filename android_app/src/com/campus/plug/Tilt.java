package com.campus.plug;

import android.content.Context;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;

import java.util.ArrayList;
import java.util.List;

/**
 * 重力感应驱动的「光向」。
 *
 * 真实玻璃的高光会随着你的姿态滑动：手机向左倾，光就换到左边。
 * 这里把加速度计的重力分量转成屏幕上的 2D 光向（单位向量），
 * 玻璃着色器每次绘制时读它，倒角高光就是实时渲染的，不是贴图。
 */
public class Tilt {

    private static volatile float lx = -0.55f;   // 默认光从左上
    private static volatile float ly = -0.84f;
    private static final List<Runnable> listeners = new ArrayList<>();
    private static boolean started = false;
    private static long lastNotify = 0;

    public static float x() { return lx; }
    public static float y() { return ly; }

    public static void addListener(Runnable r) {
        if (r != null) listeners.add(r);
    }

    public static void start(Context c) {
        if (started) return;
        started = true;
        try {
            SensorManager sm = (SensorManager) c.getSystemService(Context.SENSOR_SERVICE);
            if (sm == null) return;
            Sensor sensor = sm.getDefaultSensor(Sensor.TYPE_ACCELEROMETER);
            if (sensor == null) return;
            sm.registerListener(new SensorEventListener() {
                @Override public void onSensorChanged(SensorEvent e) {
                    float ax = e.values[0];
                    float ay = e.values[1];
                    float g = (float) Math.hypot(ax, ay);
                    if (g < 3.0f) return;             // 平放时重力分量太小，保持上一次的光向
                    // 重力的反方向就是"光从上往下照"的来源
                    lx = -ax / g;
                    ly = -ay / g;
                    long now = System.currentTimeMillis();
                    if (now - lastNotify < 50) return; // 20Hz 足够，别把 GPU 刷爆
                    lastNotify = now;
                    for (Runnable r : listeners) {
                        try { r.run(); } catch (Throwable ignored) { }
                    }
                }
                @Override public void onAccuracyChanged(Sensor sensor, int accuracy) { }
            }, sensor, SensorManager.SENSOR_DELAY_UI);
        } catch (Throwable ignored) { }
    }
}
