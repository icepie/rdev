package dev.icepie.rdev;

import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.net.URI;
import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;

/**
 * Airhand remote desktop tunnel for Android.
 *
 * <p>Connects to {@code /airhand-tunnel} using the 9-byte WS mux protocol
 * ({@code [1B type][8B session_id LE][payload]}), streams hardware MediaCodec
 * H.264 frames from {@link AndroidVideoHub} in Airhand's 24-byte LE packet
 * format, and dispatches Airhand pointer/keyboard/wheel/clipboard control
 * events to Android's root daemon, accessibility service, and IME.
 */
final class RDevAirhandTunnel {
    private static final String TAG = "RDevAirhand";

    // WS mux frame types matching internal/server/airhand_tunnel.go
    static final byte WS_FRAME_OPEN = 1;
    static final byte WS_FRAME_CONTROL_TEXT = 2;
    static final byte WS_FRAME_MEDIA_BINARY = 3;
    static final byte WS_FRAME_CLOSE = 4;
    static final byte WS_FRAME_DATAGRAM_CTRL = 5;

    // Airhand v10 24-byte media packet constants
    static final int MEDIA_HEADER_LEN = 24;
    static final byte MEDIA_KIND_VIDEO = 1;
    static final byte MEDIA_KIND_CURSOR = 2;
    static final byte CODEC_H264 = 0;

    // Airhand 14-byte Ack packet: [0xA1][stream u8][seq u32 LE][capture_us u64 LE]
    static final byte ACK_MAGIC = (byte) 0xA1;
    static final int ACK_PACKET_LEN = 14;

    private static final byte CURSOR_FLAG_VISIBLE = 1;

    private final Context context;
    private final String serverUrl;
    private final String deviceId;
    private final String deviceIdentity;
    private final String reconnectProof;

    private RDevWebSocketClient ws;
    private volatile boolean closed;
    private int reconnectDelayMs = 1000;
    private volatile int reconnectGeneration;
    private final SecureRandom reconnectRandom = new SecureRandom();
    private final Map<Long, Session> sessions = new HashMap<>();

    RDevAirhandTunnel(
        Context context,
        String serverUrl,
        String deviceId,
        String deviceIdentity,
        String reconnectProof
    ) {
        this.context = context.getApplicationContext();
        this.serverUrl = serverUrl;
        this.deviceId = deviceId;
        this.deviceIdentity = deviceIdentity;
        this.reconnectProof = reconnectProof;
    }

    void connect() {
        closed = false;
        reconnectGeneration++;
        connectOnce();
    }

    void close() {
        closed = true;
        reconnectGeneration++;
        RDevWebSocketClient active = ws;
        if (active != null) active.close();
        clearSessions();
    }

    private void connectOnce() {
        final int generation = reconnectGeneration;
        String endpoint = tunnelEndpoint();
        if (endpoint == null || endpoint.isEmpty()) {
            Log.w(TAG, "no websocket endpoint for airhand tunnel");
            return;
        }
        ws = new RDevWebSocketClient(endpoint, new RDevControlConnection.Listener() {
            @Override
            public void onOpen() {
                reconnectDelayMs = 1000;
                Log.i(TAG, "airhand tunnel connected");
            }

            @Override
            public void onText(String text) {}

            @Override
            public void onBinary(byte[] data) {
                handleMuxFrame(data);
            }

            @Override
            public void onClosed(Exception error) {
                Log.i(TAG, "airhand tunnel closed error=" + error);
                clearSessions();
                if (!closed && generation == reconnectGeneration) {
                    scheduleReconnect();
                }
            }
        });
        ws.connect();
    }

    private void scheduleReconnect() {
        final int generation = reconnectGeneration;
        final int delay = jitterDelayMs(reconnectDelayMs);
        reconnectDelayMs = Math.min(30000, reconnectDelayMs * 2);
        new Thread(() -> {
            try {
                Thread.sleep(delay);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
            if (!closed && generation == reconnectGeneration) {
                connectOnce();
            }
        }, "rdev-airhand-reconnect").start();
    }

    private int jitterDelayMs(int baseMs) {
        int spread = Math.max(1, baseMs / 5);
        return baseMs - spread + reconnectRandom.nextInt(spread * 2 + 1);
    }

    private void clearSessions() {
        synchronized (sessions) {
            for (Session session : sessions.values()) {
                session.close();
            }
            sessions.clear();
        }
    }

    String tunnelEndpoint() {
        String selected = RDevWebSocketClient.selectWebSocketEndpoint(serverUrl);
        if (selected == null) return null;
        String url = selected.trim();
        if (url.isEmpty()) return null;
        if (url.startsWith("https://")) url = "wss://" + url.substring(8);
        else if (url.startsWith("http://")) url = "ws://" + url.substring(7);
        URI uri = URI.create(url);
        String scheme = "wss".equalsIgnoreCase(uri.getScheme()) ? "wss" : "ws";
        String authority = uri.getRawAuthority();
        if (authority == null || authority.isEmpty()) return null;
        return scheme + "://" + authority
            + "/airhand-tunnel?device=" + urlEncode(deviceId)
            + "&deviceIdentity=" + urlEncode(deviceIdentity)
            + "&reconnectProof=" + urlEncode(reconnectProof)
            + "&codecs=h264&audio=false";
    }

    private static String urlEncode(String value) {
        try {
            return URLEncoder.encode(value == null ? "" : value, "UTF-8");
        } catch (Exception e) {
            return "";
        }
    }

    private void handleMuxFrame(byte[] data) {
        if (data == null || data.length < 9) return;
        byte frameType = data[0];
        long sid = readLeU64(data, 1);
        byte[] payload = new byte[data.length - 9];
        if (payload.length > 0) {
            System.arraycopy(data, 9, payload, 0, payload.length);
        }
        switch (frameType) {
            case WS_FRAME_OPEN: {
                Session session = new Session(sid);
                Session prev;
                synchronized (sessions) {
                    prev = sessions.put(sid, session);
                }
                if (prev != null) prev.close();
                session.start();
                break;
            }
            case WS_FRAME_CONTROL_TEXT: {
                Session session;
                synchronized (sessions) {
                    session = sessions.get(sid);
                }
                if (session != null) {
                    session.onControlText(new String(payload, StandardCharsets.UTF_8));
                }
                break;
            }
            case WS_FRAME_DATAGRAM_CTRL: {
                Session session;
                synchronized (sessions) {
                    session = sessions.get(sid);
                }
                if (session != null) {
                    session.onDatagramCtrl(payload);
                }
                break;
            }
            case WS_FRAME_CLOSE: {
                Session removed;
                synchronized (sessions) {
                    removed = sessions.remove(sid);
                }
                if (removed != null) removed.close();
                break;
            }
            default:
                break;
        }
    }

    private void sendMux(byte frameType, long sid, byte[] payload) {
        RDevWebSocketClient active = ws;
        if (active == null || closed) return;
        try {
            active.sendBinary(encodeWsMuxFrame(frameType, sid, payload));
        } catch (IOException e) {
            Log.w(TAG, "airhand sendBinary failed", e);
        }
    }

    private void sendControlJson(long sid, JSONObject obj) {
        byte[] utf8 = obj.toString().getBytes(StandardCharsets.UTF_8);
        sendMux(WS_FRAME_CONTROL_TEXT, sid, utf8);
    }

    static byte[] encodeWsMuxFrame(byte frameType, long sid, byte[] payload) {
        int len = payload == null ? 0 : payload.length;
        byte[] out = new byte[9 + len];
        out[0] = frameType;
        writeLeU64(out, 1, sid);
        if (len > 0) {
            System.arraycopy(payload, 0, out, 9, len);
        }
        return out;
    }

    static byte[] encodeVideoPacket(
        int seq,
        boolean keyframe,
        int width,
        int height,
        long captureUs,
        byte[] bitstream
    ) {
        int payloadLen = bitstream == null ? 0 : bitstream.length;
        byte[] out = new byte[MEDIA_HEADER_LEN + payloadLen];
        out[0] = MEDIA_KIND_VIDEO;
        out[1] = (byte) (keyframe ? 1 : 0);
        out[2] = CODEC_H264;
        out[3] = (byte) MEDIA_HEADER_LEN;
        writeLeU32(out, 4, seq);
        writeLeU16(out, 8, Math.max(0, Math.min(65535, width)));
        writeLeU16(out, 10, Math.max(0, Math.min(65535, height)));
        out[12] = 0; // stream 0
        writeLeU64(out, 16, captureUs);
        if (payloadLen > 0) {
            System.arraycopy(bitstream, 0, out, MEDIA_HEADER_LEN, payloadLen);
        }
        return out;
    }

    static byte[] encodeCursorPacket(boolean visible) {
        byte[] out = new byte[MEDIA_HEADER_LEN];
        out[0] = MEDIA_KIND_CURSOR;
        out[1] = visible ? CURSOR_FLAG_VISIBLE : 0;
        out[2] = 0;
        out[3] = (byte) MEDIA_HEADER_LEN;
        return out;
    }

    static long decodeAckCaptureUs(byte[] buf) {
        if (buf == null || buf.length < ACK_PACKET_LEN || buf[0] != ACK_MAGIC) {
            return -1L;
        }
        return readLeU64(buf, 6);
    }

    static byte[] toAnnexB(byte[] sample) {
        if (sample == null || sample.length == 0) return new byte[0];
        if (hasStartCode(sample)) return sample;
        byte[] converted = convertLengthPrefixedNal(sample, 4);
        if (converted.length > 0) return converted;
        converted = convertLengthPrefixedNal(sample, 2);
        if (converted.length > 0) return converted;
        return ensureStartCode(sample);
    }

    static byte[] prependParameterSets(byte[] sample, byte[] sps, byte[] pps) {
        byte[] frame = toAnnexB(sample);
        byte[] spsNal = ensureStartCode(sps);
        byte[] ppsNal = ensureStartCode(pps);
        byte[] out = new byte[spsNal.length + ppsNal.length + frame.length];
        int off = 0;
        if (spsNal.length > 0) {
            System.arraycopy(spsNal, 0, out, off, spsNal.length);
            off += spsNal.length;
        }
        if (ppsNal.length > 0) {
            System.arraycopy(ppsNal, 0, out, off, ppsNal.length);
            off += ppsNal.length;
        }
        System.arraycopy(frame, 0, out, off, frame.length);
        return out;
    }

    private static boolean hasStartCode(byte[] data) {
        return (data.length >= 4 && data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1)
            || (data.length >= 3 && data[0] == 0 && data[1] == 0 && data[2] == 1);
    }

    private static byte[] ensureStartCode(byte[] data) {
        if (data == null || data.length == 0) return new byte[0];
        if (hasStartCode(data)) return data;
        byte[] out = new byte[data.length + 4];
        out[0] = 0;
        out[1] = 0;
        out[2] = 0;
        out[3] = 1;
        System.arraycopy(data, 0, out, 4, data.length);
        return out;
    }

    private static byte[] convertLengthPrefixedNal(byte[] sample, int lengthSize) {
        try {
            ByteArrayOutputStream out = new ByteArrayOutputStream(sample.length + 32);
            int pos = 0;
            int count = 0;
            while (pos + lengthSize <= sample.length) {
                int nalSize = 0;
                for (int i = 0; i < lengthSize; i++) {
                    nalSize = (nalSize << 8) | (sample[pos + i] & 0xff);
                }
                pos += lengthSize;
                if (nalSize <= 0 || pos + nalSize > sample.length) return new byte[0];
                out.write(0);
                out.write(0);
                out.write(0);
                out.write(1);
                out.write(sample, pos, nalSize);
                pos += nalSize;
                count++;
            }
            return pos == sample.length && count > 0 ? out.toByteArray() : new byte[0];
        } catch (Exception e) {
            return new byte[0];
        }
    }

    private static void writeLeU16(byte[] dst, int off, int value) {
        dst[off] = (byte) (value & 0xff);
        dst[off + 1] = (byte) ((value >>> 8) & 0xff);
    }

    private static void writeLeU32(byte[] dst, int off, int value) {
        dst[off] = (byte) (value & 0xff);
        dst[off + 1] = (byte) ((value >>> 8) & 0xff);
        dst[off + 2] = (byte) ((value >>> 16) & 0xff);
        dst[off + 3] = (byte) ((value >>> 24) & 0xff);
    }

    private static void writeLeU64(byte[] dst, int off, long value) {
        for (int i = 0; i < 8; i++) {
            dst[off + i] = (byte) ((value >>> (i * 8)) & 0xffL);
        }
    }

    private static long readLeU64(byte[] src, int off) {
        long v = 0;
        for (int i = 0; i < 8; i++) {
            v |= ((long) (src[off + i] & 0xff)) << (i * 8);
        }
        return v;
    }

    private final class Session implements AndroidVideoHub.Listener {
        final long id;
        private volatile boolean sessionClosed;
        private volatile boolean videoPaused;
        private int width;
        private int height;
        private byte[] sps;
        private byte[] pps;
        private String encoderName = "android-mediacodec";
        private boolean waitingForKeyFrame = true;
        private int seq;
        private int framesInWindow;
        private long bytesInWindow;
        private long lastStatsMs = System.currentTimeMillis();
        private double rttMs = 20.0;

        // Pointer state for mouseMove + mouseButton -> Android touch/swipe
        private double lastX = 0.5;
        private double lastY = 0.5;
        private boolean pointerDown;
        private double downX = 0.5;
        private double downY = 0.5;
        private long downMs;

        Session(long id) {
            this.id = id;
        }

        void start() {
            sendHello();
            sendMux(WS_FRAME_MEDIA_BINARY, id, encodeCursorPacket(true));
            AndroidVideoHub.addListener(this);
            AndroidVideoHub.requestKeyFrame();
        }

        void close() {
            if (sessionClosed) return;
            sessionClosed = true;
            AndroidVideoHub.removeListener(this);
            if (pointerDown) {
                pointerDown = false;
                RootDaemonClient rootDaemon = RDevAgentService.getActiveRootDaemon();
                if (rootDaemon != null && rootDaemon.isConnected()) {
                    rootDaemon.injectPointerUp(0, lastX, lastY);
                }
            }
        }

        private void sendHello() {
            try {
                JSONObject display = new JSONObject()
                    .put("id", "auto")
                    .put("label", "Android Screen")
                    .put("width", width > 0 ? width : 720)
                    .put("height", height > 0 ? height : 1280)
                    .put("primary", true);
                JSONObject hello = new JSONObject()
                    .put("type", "hello")
                    .put("codec", "h264")
                    .put("codecs", new JSONArray().put("h264"))
                    .put("encoder", encoderName)
                    .put("displays", new JSONArray().put(display));
                sendControlJson(id, hello);
            } catch (Exception e) {
                Log.w(TAG, "send airhand hello failed", e);
            }
        }

        @Override
        public synchronized void onVideoConfig(
            int w,
            int h,
            byte[] spsData,
            byte[] ppsData,
            String name,
            String acceleration
        ) {
            if (sessionClosed) return;
            this.width = w;
            this.height = h;
            this.sps = spsData;
            this.pps = ppsData;
            if (name != null && !name.isEmpty()) {
                this.encoderName = acceleration != null && !acceleration.isEmpty()
                    ? name + " (" + acceleration + ")"
                    : name;
            }
            this.waitingForKeyFrame = true;
            sendHello();
            AndroidVideoHub.requestKeyFrame();
        }

        @Override
        public synchronized void onVideoSample(byte[] data, long ptsUs, boolean keyFrame) {
            if (sessionClosed || videoPaused || data == null || data.length == 0) return;
            if (waitingForKeyFrame && !keyFrame) return;

            byte[] payload = keyFrame
                ? prependParameterSets(data, sps, pps)
                : toAnnexB(data);
            if (payload.length == 0) return;

            waitingForKeyFrame = false;
            seq++;
            long nowUs = System.currentTimeMillis() * 1000L;
            byte[] pkt = encodeVideoPacket(seq, keyFrame, width, height, nowUs, payload);
            sendMux(WS_FRAME_MEDIA_BINARY, id, pkt);

            framesInWindow++;
            bytesInWindow += pkt.length;
            long nowMs = System.currentTimeMillis();
            long elapsedMs = nowMs - lastStatsMs;
            if (elapsedMs >= 1000L) {
                double sec = Math.max(0.001, elapsedMs / 1000.0);
                int fps = (int) Math.round(framesInWindow / sec);
                int bitrateKbps = (int) Math.round((bytesInWindow * 8.0) / (sec * 1000.0));
                try {
                    sendControlJson(id, new JSONObject()
                        .put("type", "stats")
                        .put("fps", fps)
                        .put("bitrateKbps", bitrateKbps)
                        .put("rttMs", Math.round(rttMs * 10.0) / 10.0)
                        .put("codec", "h264")
                        .put("encoder", encoderName));
                } catch (Exception ignored) {
                }
                framesInWindow = 0;
                bytesInWindow = 0;
                lastStatsMs = nowMs;
            }
        }

        void onDatagramCtrl(byte[] payload) {
            long captureUs = decodeAckCaptureUs(payload);
            if (captureUs > 0) {
                long nowUs = System.currentTimeMillis() * 1000L;
                double sampleMs = (nowUs - captureUs) / 1000.0;
                if (sampleMs > 0.1 && sampleMs < 5000.0) {
                    rttMs = rttMs * 0.8 + sampleMs * 0.2;
                }
            }
        }

        void onControlText(String text) {
            if (sessionClosed || text == null || text.isEmpty()) return;
            try {
                JSONObject msg = new JSONObject(text);
                String type = msg.optString("type", "");
                switch (type) {
                    case "hello":
                    case "keyframe":
                        synchronized (this) {
                            waitingForKeyFrame = true;
                        }
                        AndroidVideoHub.requestKeyFrame();
                        break;
                    case "quality":
                        videoPaused = msg.optBoolean("videoPaused", false);
                        if (!videoPaused) {
                            synchronized (this) {
                                waitingForKeyFrame = true;
                            }
                            AndroidVideoHub.requestKeyFrame();
                        }
                        break;
                    case "ping":
                        sendControlJson(id, new JSONObject()
                            .put("type", "pong")
                            .put("t", msg.optLong("t", 0L)));
                        break;
                    case "clipboard":
                        handleClipboard(msg.optString("action", ""), msg.optString("text", ""));
                        break;
                    case "input": {
                        JSONArray events = msg.optJSONArray("events");
                        if (events != null) {
                            for (int i = 0; i < events.length(); i++) {
                                JSONObject ev = events.optJSONObject(i);
                                if (ev != null) handleInputEvent(ev);
                            }
                        }
                        break;
                    }
                    default:
                        break;
                }
            } catch (Exception e) {
                Log.w(TAG, "airhand control message failed", e);
            }
        }

        private void handleClipboard(String action, String text) {
            try {
                ClipboardManager cm = (ClipboardManager) context.getSystemService(Context.CLIPBOARD_SERVICE);
                if (cm == null) return;
                if ("set".equals(action) || "write".equals(action)) {
                    cm.setPrimaryClip(ClipData.newPlainText("rdev", text == null ? "" : text));
                } else if ("get".equals(action) || "read".equals(action)) {
                    String current = "";
                    ClipData clip = cm.getPrimaryClip();
                    if (clip != null && clip.getItemCount() > 0) {
                        CharSequence cs = clip.getItemAt(0).coerceToText(context);
                        if (cs != null) current = cs.toString();
                    }
                    sendControlJson(id, new JSONObject()
                        .put("type", "clipboard")
                        .put("text", current));
                }
            } catch (Exception e) {
                Log.w(TAG, "airhand clipboard failed", e);
            }
        }

        private void handleInputEvent(JSONObject ev) {
            String evType = ev.optString("type", "");
            RootDaemonClient rootDaemon = RDevAgentService.getActiveRootDaemon();
            boolean hasRoot = rootDaemon != null && rootDaemon.isConnected();

            switch (evType) {
                case "mouseMove": {
                    double x = clamp01(ev.optDouble("x", lastX));
                    double y = clamp01(ev.optDouble("y", lastY));
                    lastX = x;
                    lastY = y;
                    if (pointerDown && hasRoot) {
                        rootDaemon.injectPointerMove(0, x, y);
                    }
                    break;
                }
                case "mouseButton": {
                    String button = ev.optString("button", "left");
                    boolean down = ev.optBoolean("down", false);
                    if ("right".equals(button)) {
                        if (down) {
                            if (!hasRoot || !rootDaemon.injectKeyName("Escape")) {
                                RDevAccessibilityService.globalBack();
                            }
                        }
                        break;
                    }
                    if (!"left".equals(button)) break;
                    if (down) {
                        pointerDown = true;
                        downX = lastX;
                        downY = lastY;
                        downMs = System.currentTimeMillis();
                        if (hasRoot) {
                            rootDaemon.injectPointerDown(0, lastX, lastY);
                        }
                    } else if (pointerDown) {
                        pointerDown = false;
                        if (hasRoot) {
                            rootDaemon.injectPointerUp(0, lastX, lastY);
                        } else {
                            double dist = Math.hypot(lastX - downX, lastY - downY);
                            long dur = Math.max(40L, Math.min(1200L, System.currentTimeMillis() - downMs));
                            if (dist < 0.015) {
                                RDevAccessibilityService.tapNormalized(lastX, lastY);
                            } else {
                                RDevAccessibilityService.swipeNormalized(downX, downY, lastX, lastY, dur);
                            }
                        }
                    }
                    break;
                }
                case "wheel": {
                    double dy = ev.optDouble("dy", 0.0);
                    if (Math.abs(dy) < 1.0) break;
                    if (hasRoot && rootDaemon.injectWheelSwipe(dy)) break;
                    double amount = Math.max(-0.35, Math.min(0.35, dy / 1200.0));
                    RDevAccessibilityService.swipeNormalized(0.5, 0.5, 0.5, 0.5 - amount, 140);
                    break;
                }
                case "key": {
                    if (!ev.optBoolean("down", false)) break;
                    String key = ev.optString("key", "");
                    if (key.isEmpty()) key = ev.optString("code", "");
                    if (hasRoot && rootDaemon.injectKeyName(key)) break;
                    dispatchFallbackKey(key);
                    break;
                }
                case "text": {
                    String val = ev.optString("text", "");
                    if (val.isEmpty()) break;
                    boolean ok = hasRoot && rootDaemon.injectText(val);
                    if (!ok) ok = RDevInputMethodService.commitText(val);
                    if (!ok) RDevAccessibilityService.inputText(val);
                    break;
                }
                case "releaseAll": {
                    if (pointerDown) {
                        pointerDown = false;
                        if (hasRoot) rootDaemon.injectPointerUp(0, lastX, lastY);
                    }
                    break;
                }
                default:
                    break;
            }
        }

        private void dispatchFallbackKey(String key) {
            if (key == null || key.isEmpty()) return;
            switch (key) {
                case "Escape":
                case "BrowserBack":
                    RDevAccessibilityService.globalBack();
                    return;
                case "Backspace":
                    if (!RDevInputMethodService.deleteBackward()) {
                        RDevAccessibilityService.backspace();
                    }
                    return;
                case "Enter":
                    if (!RDevInputMethodService.sendKey(android.view.KeyEvent.KEYCODE_ENTER)) {
                        RDevAccessibilityService.inputText("\n");
                    }
                    return;
                default:
                    if (key.length() == 1) {
                        if (!RDevInputMethodService.commitText(key)) {
                            RDevAccessibilityService.inputText(key);
                        }
                    }
                    break;
            }
        }

        private double clamp01(double v) {
            if (Double.isNaN(v)) return 0.5;
            return Math.max(0.0, Math.min(1.0, v));
        }
    }
}
