package com.campus.plug;

import android.content.Context;
import android.content.SharedPreferences;

/** 本地设置、状态缓存与 NTFY 用量。 */
public class Prefs {
    private final SharedPreferences sp;

    public Prefs(Context c) {
        sp = c.getSharedPreferences("esp32ctl", Context.MODE_PRIVATE);
    }

    public String lastId() { return sp.getString("last_id", ""); }
    public void setLastId(String id) {
        if (id == null || id.isEmpty()) return;
        sp.edit().putString("last_id", id).apply();
    }

    public int wallIndex() { return sp.getInt("wall_index", 1); }
    public void setWallIndex(int i) { sp.edit().putInt("wall_index", i).putString("wall_uri", "").apply(); }

    public String wallUri() { return sp.getString("wall_uri", ""); }
    public void setWallUri(String uri) { sp.edit().putString("wall_uri", uri).apply(); }

    public boolean glass() { return sp.getBoolean("glass", true); }
    public void setGlass(boolean b) { sp.edit().putBoolean("glass", b).apply(); }

    // 动态模糊：开关 + 强度（0 微弱 / 1 适中 / 2 明显）
    public boolean blurOn() { return sp.getBoolean("blur_on", true); }
    public void setBlurOn(boolean b) { sp.edit().putBoolean("blur_on", b).apply(); }
    public int blurLevel() { return sp.getInt("blur_level", 0); }
    public void setBlurLevel(int l) { sp.edit().putInt("blur_level", l).apply(); }

    // 玻璃雾度（0 清透 / 1 标准 / 2 磨砂）
    public int frost() { return sp.getInt("frost", 1); }
    public void setFrost(int f) { sp.edit().putInt("frost", f).apply(); }

    public boolean notifyOn() { return sp.getBoolean("notify", true); }
    public void setNotifyOn(boolean b) { sp.edit().putBoolean("notify", b).apply(); }

    // 最近一次已知状态
    public String lastMode() { return sp.getString("last_mode", ""); }
    public String lastPlug() { return sp.getString("last_plug", ""); }
    public String lastIp() { return sp.getString("last_ip", ""); }
    public long lastTs() { return sp.getLong("last_ts", 0); }

    public void setLastState(String mode, String plug, String ip, long ts) {
        SharedPreferences.Editor e = sp.edit();
        if (mode != null && !mode.isEmpty()) e.putString("last_mode", mode);
        if (plug != null && !plug.isEmpty()) e.putString("last_plug", plug);
        if (ip != null && !ip.isEmpty() && !"0.0.0.0".equals(ip) && !"-".equals(ip))
            e.putString("last_ip", ip);
        if (ts > 0) e.putLong("last_ts", ts);
        e.apply();
    }

    // 最近一次公告检测
    public long checkTs() { return sp.getLong("check_ts", 0); }
    public int checkNew() { return sp.getInt("check_new", 0); }
    public int checkTotal() { return sp.getInt("check_total", 0); }
    public void setCheck(long ts, int newCount, int total) {
        sp.edit().putLong("check_ts", ts).putInt("check_new", newCount)
                .putInt("check_total", total).apply();
    }

    public int intervalMin() { return sp.getInt("interval", 30); }
    public void setIntervalMin(int m) { sp.edit().putInt("interval", m).apply(); }

    public int page() { return sp.getInt("page", 0); }
    public void setPage(int p) { sp.edit().putInt("page", p).apply(); }

    // 定时列表缓存（离线打开时也能看到上次配置）
    public String schedJson() { return sp.getString("sched_json", ""); }
    public void setSchedJson(String json) { sp.edit().putString("sched_json", json).apply(); }

    // NTFY 每日用量（免费额度约 250 条/天）
    public int usageToday() {
        String day = dayKey();
        if (!day.equals(sp.getString("usage_day", ""))) return 0;
        return sp.getInt("usage_count", 0);
    }
    public void addUsage(int n) {
        String day = dayKey();
        SharedPreferences.Editor e = sp.edit();
        if (!day.equals(sp.getString("usage_day", ""))) {
            e.putString("usage_day", day).putInt("usage_count", n);
        } else {
            e.putInt("usage_count", sp.getInt("usage_count", 0) + n);
        }
        e.apply();
    }
    private String dayKey() {
        java.text.SimpleDateFormat f =
                new java.text.SimpleDateFormat("yyyyMMdd", java.util.Locale.CHINA);
        return f.format(new java.util.Date());
    }
}
