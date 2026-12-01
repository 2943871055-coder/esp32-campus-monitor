package com.campus.plug;

import android.os.Handler;
import android.os.Looper;

import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * 云端通道（双通道，自动选路）：
 *
 *  · MQTT（broker.emqx.io:8883）：长连接，指令/回执即时，无配额。
 *    校园网普遍只放行 80/443，1883/8883 会被丢包，这时自动改用下面的 ntfy。
 *  · ntfy（https://ntfy.sh，443）：HTTP 轮询，任何网络都能通，但有免费额度。
 *
 * App 端逻辑：MQTT 连着就用 MQTT；连不上就轮询/发送到 ntfy，两边主题一致，
 * 设备端也是同样的优先级。
 */
public class NtfyClient {

    // ---- MQTT ----
    public static final String HOST         = "broker.emqx.io";
    public static final int    PORT         = 8883;
    public static final String TOPIC_BASE   = "campus-plug-a1b2c3d4e5f60718";
    public static final String CMD_TOPIC    = TOPIC_BASE + "/cmd";
    public static final String STATUS_TOPIC = TOPIC_BASE + "/status";

    // ---- ntfy 回落 ----
    public static final String NTFY_SERVER = "https://ntfy.sh";
    public static final String NTFY_CMD    = "campus-plug-a1b2c3d4e5f60718";
    public static final String NTFY_STATUS = "campus-plug-a1b2c3d4e5f60718-status";

    public interface StatusListener {
        /** @param o 状态 JSON（type/cmd/ok/msg/mode/plug/ip/heap/ts） */
        void onStatus(JSONObject o, String id, long timeSec);
    }

    public interface DoneListener {
        void onDone(boolean ok);
    }

    public interface PublishListener {
        void onResult(boolean ok, String detail);
    }

    private static class Msg {
        JSONObject obj;
        String id;
        long time;
    }

    private final Handler ui = new Handler(Looper.getMainLooper());
    private final Object lock = new Object();
    private final List<Msg> queue = new ArrayList<>();
    private final ExecutorService pub = Executors.newSingleThreadExecutor();
    private final ExecutorService io = Executors.newSingleThreadExecutor();

    private final MqttLite mqtt;
    private StatusListener listener;
    private int seq = 0;
    private volatile long lastCloudOkAt = 0;
    private volatile long lastNtfyPollAt = 0;
    private volatile String deviceChannel = "";   // 设备回报的通道："MQTT" / "NTFY"
    private volatile String ntfyErr = "";

    public NtfyClient() {
        mqtt = new MqttLite(HOST, PORT,
                "campus-app-" + Long.toHexString(System.nanoTime() & 0xFFFFFFL),
                STATUS_TOPIC,
                new MqttLite.Listener() {
                    @Override public void onMessage(String topic, String payload) {
                        String s = payload == null ? "" : payload.trim();
                        if (!s.startsWith("{")) return;
                        JSONObject obj;
                        try { obj = new JSONObject(s); } catch (Exception e) { return; }
                        lastCloudOkAt = System.currentTimeMillis();
                        deliver(obj, "m" + (++seq), System.currentTimeMillis() / 1000L);
                    }
                    @Override public void onState(boolean connected, String detail) {
                        if (connected) lastCloudOkAt = System.currentTimeMillis();
                        else if (detail != null && !detail.isEmpty())
                            android.util.Log.w("MQTT", detail);
                    }
                });
        mqtt.start();
    }

    /** 云端是否可用：MQTT 连着，或者最近一次 ntfy 轮询成功过。 */
    public boolean isConnected() {
        return mqtt.isConnected()
                || (System.currentTimeMillis() - lastCloudOkAt < 25000);
    }

    public boolean mqttConnected() {
        return mqtt.isConnected();
    }

    public String lastError() {
        return mqtt.isConnected() ? mqtt.lastError() : ntfyErr;
    }

    /** 设备在状态 JSON 里带 "ch"，告诉 App 它现在走哪条通道（MQTT / NTFY）。 */
    private void noteChannel(JSONObject o) {
        String ch = o.optString("ch", "");
        if (!ch.isEmpty()) deviceChannel = ch;
    }

    private void deliver(final JSONObject o, final String id, final long timeSec) {
        noteChannel(o);
        ui.post(new Runnable() {
            @Override public void run() {
                Msg m = new Msg();
                m.obj = o;
                m.id = id;
                m.time = timeSec;
                StatusListener l;
                synchronized (lock) {
                    l = listener;
                    if (l == null) {
                        queue.add(m);
                        if (queue.size() > 40) queue.remove(0);
                        return;
                    }
                }
                l.onStatus(o, id, timeSec);
            }
        });
    }

    // ------------------------------------------------------------------ 下发指令
    public void publish(final String cmd, final PublishListener cb) {
        pub.execute(new Runnable() {
            @Override public void run() {
                boolean ok;
                String detail;
                String ch = deviceChannel;   // 设备上次回报用的是哪条通道
                boolean mqttReady = mqtt.isConnected() && !"NTFY".equals(ch);
                boolean ntfyOnly = "NTFY".equals(ch);
                boolean mqttOk = false;
                int ntfyCode = 0;

                if (mqttReady) mqttOk = mqtt.publish(CMD_TOPIC, cmd);

                // 设备走回落通道（或还不知道它用哪条）时，同步发一份到 ntfy
                if (!mqttOk || ntfyOnly) ntfyCode = ntfyPost(cmd);

                ok = mqttOk || ntfyCode == 200;
                if (ok) detail = mqttOk ? "MQTT" : "ntfy";
                else detail = ntfyCode == 429 ? "ntfy 429（限流）"
                        : (mqttReady ? "MQTT 写入失败" : "ntfy HTTP " + ntfyCode);

                final boolean fok = ok;
                final String fd = detail;
                if (cb != null) ui.post(new Runnable() {
                    @Override public void run() { cb.onResult(fok, fd); }
                });
            }
        });
    }

    private int ntfyPost(String text) {
        HttpURLConnection c = null;
        try {
            for (int attempt = 0; attempt < 3; attempt++) {
                c = (HttpURLConnection) new URL(NTFY_SERVER + "/" + NTFY_CMD).openConnection();
                c.setRequestMethod("POST");
                c.setConnectTimeout(8000);
                c.setReadTimeout(8000);
                c.setDoOutput(true);
                c.setRequestProperty("Content-Type", "text/plain; charset=utf-8");
                c.setRequestProperty("User-Agent", "ESP32Control-Android/1.1");
                OutputStream os = c.getOutputStream();
                try { os.write(text.getBytes(StandardCharsets.UTF_8)); } finally { os.close(); }
                int code = c.getResponseCode();
                c.disconnect();
                if (code == 200 || code != 429) {
                    lastCloudOkAt = System.currentTimeMillis();
                    return code;
                }
                Thread.sleep(attempt == 0 ? 8000 : 16000);
            }
            ntfyErr = "ntfy 限流 429";
            return 429;
        } catch (Exception e) {
            ntfyErr = e.getClass().getSimpleName() + ": " + e.getMessage();
            return -1;
        } finally {
            if (c != null) c.disconnect();
        }
    }

    // ------------------------------------------------------------------ 收状态
    /**
     * 主界面每 8 秒调一次：
     *   · 先把长连接推来的积压消息补发出去
     *   · 即使 MQTT 通着，也每 15 秒轮询一次 ntfy —— 设备在校园网会自动走回落通道，
     *     它的回执只会出现在 ntfy 上
     */
    public void pollStatus(String since, final StatusListener cb, final DoneListener done) {
        synchronized (lock) { listener = cb; }

        final List<Msg> pending;
        synchronized (lock) {
            pending = new ArrayList<>(queue);
            queue.clear();
        }
        if (!pending.isEmpty()) {
            ui.post(new Runnable() {
                @Override public void run() {
                    for (Msg m : pending) {
                        noteChannel(m.obj);
                        cb.onStatus(m.obj, m.id, m.time);
                    }
                }
            });
        }

        long now = System.currentTimeMillis();
        if (now - lastNtfyPollAt < 8000) {
            final boolean cloudOk = mqtt.isConnected() || isConnected();
            ui.post(new Runnable() {
                @Override public void run() { if (done != null) done.onDone(cloudOk); }
            });
            return;
        }
        lastNtfyPollAt = now;

        io.execute(new Runnable() {
            @Override public void run() {
                final List<Msg> got = new ArrayList<>();
                String cursor = (since == null || since.isEmpty()) ? "2h" : since;
                boolean ok = ntfyFetch(cursor, got);
                // 游标可能是 MQTT 消息号或已过期 → 退回按时间拉，避免永远卡住
                if (!ok && !"2h".equals(cursor)) {
                    got.clear();
                    ok = ntfyFetch("2h", got);
                }
                final boolean fok = ok;
                if (ok) lastCloudOkAt = System.currentTimeMillis();
                ui.post(new Runnable() {
                    @Override public void run() {
                        for (Msg m : got) {
                            noteChannel(m.obj);
                            cb.onStatus(m.obj, m.id, m.time);
                        }
                        if (done != null) done.onDone(fok || mqtt.isConnected());
                    }
                });
            }
        });
    }

    private boolean ntfyFetch(String since, List<Msg> out) {
        HttpURLConnection c = null;
        try {
            String url = NTFY_SERVER + "/" + NTFY_STATUS + "/json?poll=1&since="
                    + URLEncoder.encode(since, "UTF-8");
            c = (HttpURLConnection) new URL(url).openConnection();
            c.setRequestMethod("GET");
            c.setConnectTimeout(8000);
            c.setReadTimeout(10000);
            c.setRequestProperty("User-Agent", "ESP32Control-Android/1.1");
            int code = c.getResponseCode();
            if (code != 200) {
                ntfyErr = "ntfy HTTP " + code;
                c.disconnect();
                return false;
            }
            BufferedReader r = new BufferedReader(
                    new InputStreamReader(c.getInputStream(), StandardCharsets.UTF_8));
            String line;
            while ((line = r.readLine()) != null) {
                line = line.trim();
                if (line.isEmpty() || !line.startsWith("{")) continue;
                JSONObject ev = new JSONObject(line);
                if (!"message".equals(ev.optString("event"))) continue;
                String msg = ev.optString("message", "");
                if (!msg.startsWith("{")) continue;
                JSONObject obj;
                try { obj = new JSONObject(msg); } catch (Exception ex) { continue; }
                Msg m = new Msg();
                m.obj = obj;
                m.id = ev.optString("id", "");
                m.time = ev.optLong("time", 0);
                out.add(m);
            }
            r.close();
            c.disconnect();
            ntfyErr = "";
            return true;
        } catch (Exception e) {
            ntfyErr = e.getClass().getSimpleName() + ": " + e.getMessage();
            if (c != null) c.disconnect();
            return false;
        }
    }
}
