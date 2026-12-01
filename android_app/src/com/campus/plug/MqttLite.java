package com.campus.plug;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.atomic.AtomicBoolean;

import javax.net.ssl.SSLSocket;
import javax.net.ssl.SSLSocketFactory;

/**
 * 极简 MQTT 3.1.1 客户端（只做本项目用得到的部分）。
 *
 * 为什么不用 Paho：本工程是 aapt2 + javac + d8 手工构建，没有 Gradle，
 * Paho 依赖 jar 内的 .properties 资源包，打进 APK 后类加载器读不到，
 * 一连就抛 MissingResourceException。自己写 200 行反而更可控。
 *
 * 支持：CONNECT / SUBSCRIBE(QoS1) / PUBLISH(QoS1) / PUBACK / PING。
 */
public class MqttLite {

    public interface Listener {
        void onMessage(String topic, String payload);
        void onState(boolean connected, String detail);
    }

    private final String host;
    private final int port;
    private final String clientId;
    private final String subTopic;
    private final Listener listener;

    private final Object writeLock = new Object();
    private final AtomicBoolean running = new AtomicBoolean(false);
    private volatile SSLSocket socket;
    private volatile OutputStream out;
    private volatile boolean connected = false;
    private volatile String lastErr = "";
    private int packetId = 0;
    private Thread loopThread;

    private static final int KEEPALIVE_SEC = 40;

    public MqttLite(String host, int port, String clientId, String subTopic, Listener l) {
        this.host = host;
        this.port = port;
        this.clientId = clientId;
        this.subTopic = subTopic;
        this.listener = l;
    }

    public boolean isConnected() { return connected; }

    public String lastError() { return lastErr; }

    public synchronized void start() {
        if (running.get()) return;
        running.set(true);
        loopThread = new Thread(new Runnable() {
            @Override public void run() { loop(); }
        }, "mqtt-lite");
        loopThread.setDaemon(true);
        loopThread.start();
    }

    public void stop() {
        running.set(false);
        closeQuietly();
    }

    // ------------------------------------------------------------------ 主循环
    private void loop() {
        int backoff = 3000;
        while (running.get()) {
            try {
                connectAndServe();
                backoff = 3000;
            } catch (Exception e) {
                lastErr = e.getClass().getSimpleName() + ": " + e.getMessage();
                connected = false;
                notifyState(false, lastErr);
            } finally {
                closeQuietly();
            }
            if (!running.get()) break;
            try { Thread.sleep(backoff); } catch (InterruptedException ignored) { }
            backoff = Math.min(backoff * 2, 30000);
        }
    }

    private void connectAndServe() throws IOException {
        SSLSocketFactory f = (SSLSocketFactory) SSLSocketFactory.getDefault();
        SSLSocket s = (SSLSocket) f.createSocket(host, port);
        s.setSoTimeout((KEEPALIVE_SEC + 15) * 1000);
        s.startHandshake();
        socket = s;
        out = s.getOutputStream();
        InputStream in = s.getInputStream();

        sendConnect();
        int[] type = new int[1];
        byte[] payload = readPacket(in, type);
        if (type[0] != 0x20) throw new IOException("CONNACK 缺失");
        if (payload.length < 2 || payload[1] != 0) {
            throw new IOException("CONNACK 拒绝，rc=" + (payload.length > 1 ? payload[1] : -1));
        }

        sendSubscribe();
        byte[] sub = readPacket(in, type);
        if (type[0] != 0x90) throw new IOException("SUBACK 缺失");

        connected = true;
        lastErr = "";
        notifyState(true, "");

        Thread pinger = new Thread(new Runnable() {
            @Override public void run() { pingLoop(); }
        }, "mqtt-ping");
        pinger.setDaemon(true);
        pinger.start();

        while (running.get() && connected) {
            int[] t = new int[1];
            byte[] p = readPacket(in, t);
            int cmd = t[0] & 0xF0;
            if (cmd == 0x30) {                       // PUBLISH
                handlePublish(t[0], p);
            } else if (cmd == 0x40) {                // PUBACK，忽略
                // no-op
            } else if (cmd == 0xD0) {                // PINGRESP
                // no-op
            }
        }
    }

    private void pingLoop() {
        while (running.get() && connected) {
            try { Thread.sleep(KEEPALIVE_SEC * 1000L / 2); } catch (InterruptedException e) { return; }
            if (!connected) return;
            try {
                synchronized (writeLock) {
                    out.write(new byte[]{(byte) 0xC0, 0});
                    out.flush();
                }
            } catch (Exception e) {
                connected = false;
                closeQuietly();
                return;
            }
        }
    }

    // ------------------------------------------------------------------ 发包
    private void sendConnect() throws IOException {
        ByteArrayOutputStream body = new ByteArrayOutputStream();
        body.write(new byte[]{0x00, 0x04, 'M', 'Q', 'T', 'T', 0x04, 0x02});
        body.write(0x00); body.write(KEEPALIVE_SEC);      // keepalive
        writeString(body, clientId);
        writePacket(0x10, body.toByteArray());
    }

    private void sendSubscribe() throws IOException {
        ByteArrayOutputStream body = new ByteArrayOutputStream();
        int pid = nextId();
        writeU16(body, pid);
        writeString(body, subTopic);
        body.write(0x01);                                 // QoS1
        writePacket(0x82, body.toByteArray());
    }

    /** 发布（QoS1：等 PUBACK 由读线程处理，这里只保证写入成功）。 */
    public boolean publish(String topic, String payload) {
        if (!connected) return false;
        try {
            ByteArrayOutputStream body = new ByteArrayOutputStream();
            int pid = nextId();
            writeString(body, topic);
            writeU16(body, pid);
            body.write(payload.getBytes(StandardCharsets.UTF_8));
            writePacket(0x32, body.toByteArray());
            return true;
        } catch (Exception e) {
            lastErr = e.getClass().getSimpleName() + ": " + e.getMessage();
            connected = false;
            closeQuietly();
            return false;
        }
    }

    private synchronized int nextId() {
        packetId = (packetId + 1) & 0xFFFF;
        if (packetId == 0) packetId = 1;
        return packetId;
    }

    private void writePacket(int header, byte[] body) throws IOException {
        synchronized (writeLock) {
            out.write(header);
            int len = body.length;
            do {
                int b = len & 0x7F;
                len >>>= 7;
                if (len > 0) b |= 0x80;
                out.write(b);
            } while (len > 0);
            out.write(body);
            out.flush();
        }
    }

    private static void writeU16(ByteArrayOutputStream o, int v) {
        o.write((v >> 8) & 0xFF);
        o.write(v & 0xFF);
    }

    private static void writeString(ByteArrayOutputStream o, String s) {
        byte[] b = s.getBytes(StandardCharsets.UTF_8);
        writeU16(o, b.length);
        o.write(b, 0, b.length);
    }

    // ------------------------------------------------------------------ 收包
    private static byte[] readPacket(InputStream in, int[] typeOut) throws IOException {
        int header = in.read();
        if (header < 0) throw new IOException("连接被关闭");
        int len = 0, shift = 0, b;
        do {
            b = in.read();
            if (b < 0) throw new IOException("连接被关闭");
            len |= (b & 0x7F) << shift;
            shift += 7;
        } while ((b & 0x80) != 0);
        byte[] data = new byte[len];
        int off = 0;
        while (off < len) {
            int r = in.read(data, off, len - off);
            if (r < 0) throw new IOException("连接被关闭");
            off += r;
        }
        typeOut[0] = header;
        return data;
    }

    private void handlePublish(int header, byte[] data) {
        try {
            int qos = (header >> 1) & 0x03;
            int i = 0;
            int tlen = ((data[i] & 0xFF) << 8) | (data[i + 1] & 0xFF);
            i += 2;
            String topic = new String(data, i, tlen, StandardCharsets.UTF_8);
            i += tlen;
            int pid = 0;
            if (qos > 0) {
                pid = ((data[i] & 0xFF) << 8) | (data[i + 1] & 0xFF);
                i += 2;
            }
            String payload = new String(data, i, data.length - i, StandardCharsets.UTF_8);
            if (qos > 0) sendPubAck(pid);
            if (listener != null) listener.onMessage(topic, payload);
        } catch (Exception e) {
            lastErr = "解析 PUBLISH 失败：" + e.getMessage();
        }
    }

    private void sendPubAck(int pid) {
        try {
            synchronized (writeLock) {
                out.write(0x40);
                out.write(2);
                out.write((pid >> 8) & 0xFF);
                out.write(pid & 0xFF);
                out.flush();
            }
        } catch (Exception ignored) { }
    }

    // ------------------------------------------------------------------ 收尾
    private void notifyState(boolean ok, String detail) {
        if (listener != null) listener.onState(ok, detail);
    }

    private void closeQuietly() {
        connected = false;
        try { if (socket != null) socket.close(); } catch (Exception ignored) { }
        socket = null;
        out = null;
    }
}
