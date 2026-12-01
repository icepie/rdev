package dev.icepie.rdev;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.util.Base64;
import android.util.Log;
import android.view.KeyEvent;
import android.view.MotionEvent;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * Manages the lifecycle and IPC connection to the privileged uid=0 RDevRootDaemon process.
 * Handles real-time multi-touch state, key/text injection, MediaProjection-free H.264 screen
 * capture bridging into AndroidVideoHub, and fast root `screencap -p` screenshots.
 */
final class RootDaemonClient {
    private static final String TAG = "RDevRootDaemon";
    private final Context context;
    private final Object stateLock = new Object();
    private final Object writeLock = new Object();
    private final Object touchLock = new Object();
    private final LinkedHashMap<Integer, float[]> activeTouches = new LinkedHashMap<>();

    private LocalServerSocket serverSocket;
    private LocalSocket clientSocket;
    private DataOutputStream out;
    private Process daemonProcess;
    private volatile boolean connected;
    private volatile boolean stopping;
    private volatile boolean captureActive;
    private volatile boolean captureFailed;
    private volatile int captureWidth;
    private volatile int captureHeight;
    private volatile String lastStatus = "";

    RootDaemonClient(Context context) {
        this.context = context.getApplicationContext();
    }

    boolean isConnected() {
        return connected && out != null;
    }

    boolean isCaptureActive() {
        return isConnected() && captureActive;
    }

    boolean hasCaptureFailed() {
        return captureFailed;
    }

    int captureWidth() {
        return captureWidth;
    }

    int captureHeight() {
        return captureHeight;
    }

    String statusSummary() {
        if (isConnected()) return "已连接 (" + (lastStatus.isEmpty() ? "就绪" : lastStatus) + ")";
        return "未运行";
    }

    void startAsync() {
        if (!AndroidRootManager.getInstance().isActive(context)) return;
        new Thread(this::ensureStarted, "rdev-root-daemon-start").start();
    }

    boolean ensureStarted() {
        if (isConnected()) return true;
        if (!AndroidRootManager.getInstance().isActive(context)) return false;
        synchronized (stateLock) {
            if (isConnected()) return true;
            if (stopping) return false;
            closeConnectionLocked();
            String sockName = "rdev-root-" + android.os.Process.myPid() + "-" + randomHex(8);
            String token = randomHex(24);
            try {
                serverSocket = new LocalServerSocket(sockName);
                String apkPath = context.getApplicationInfo().sourceDir;
                String cmd = "CLASSPATH=" + AndroidRootManager.shellQuote(apkPath)
                    + " /system/bin/app_process /system/bin dev.icepie.rdev.RDevRootDaemon "
                    + AndroidRootManager.shellQuote(sockName) + " " + AndroidRootManager.shellQuote(token);
                daemonProcess = new ProcessBuilder(AndroidRootManager.getInstance().getSuBinary(), "-c", cmd)
                    .redirectErrorStream(true)
                    .start();

                final Process procRef = daemonProcess;
                new Thread(() -> {
                    byte[] buf = new byte[1024];
                    try {
                        int n;
                        while ((n = procRef.getInputStream().read(buf)) >= 0) {
                            if (n > 0) Log.d(TAG, "daemon: " + new String(buf, 0, n, StandardCharsets.UTF_8).trim());
                        }
                    } catch (IOException ignored) {}
                }, "rdev-root-daemon-log").start();

                final LocalServerSocket srv = serverSocket;
                final LocalSocket[] accepted = new LocalSocket[1];
                final IOException[] acceptErr = new IOException[1];
                Thread acceptor = new Thread(() -> {
                    try {
                        accepted[0] = srv.accept();
                    } catch (IOException e) {
                        acceptErr[0] = e;
                    }
                }, "rdev-root-daemon-accept");
                acceptor.start();
                acceptor.join(4000);
                if (accepted[0] == null) {
                    closeConnectionLocked();
                    Log.w(TAG, "root daemon accept timed out" + (acceptErr[0] != null ? ": " + acceptErr[0].getMessage() : ""));
                    return false;
                }
                clientSocket = accepted[0];
                DataInputStream in = new DataInputStream(new BufferedInputStream(clientSocket.getInputStream(), 65536));
                DataOutputStream dos = new DataOutputStream(new BufferedOutputStream(clientSocket.getOutputStream(), 65536));

                // First frame MUST authenticate with matching token.
                int type = in.readUnsignedByte();
                int len = in.readInt();
                if (type != RDevRootDaemon.MSG_AUTH || len <= 0 || len > 1024) {
                    closeConnectionLocked();
                    Log.w(TAG, "root daemon failed auth handshake type=" + type);
                    return false;
                }
                byte[] gotToken = new byte[len];
                in.readFully(gotToken);
                if (!token.equals(new String(gotToken, StandardCharsets.UTF_8))) {
                    closeConnectionLocked();
                    Log.w(TAG, "root daemon rejected mismatched auth token");
                    return false;
                }
                out = dos;
                connected = true;
                captureFailed = false;
                try { serverSocket.close(); } catch (Throwable ignored) {}
                serverSocket = null;

                new Thread(() -> readLoop(in), "rdev-root-daemon-read").start();
                Log.i(TAG, "RDevRootDaemon connected and authenticated");
                return true;
            } catch (Throwable t) {
                Log.w(TAG, "failed to start RDevRootDaemon", t);
                closeConnectionLocked();
                return false;
            }
        }
    }

    void stop() {
        stopping = true;
        synchronized (stateLock) {
            closeConnectionLocked();
        }
    }

    boolean startScreenCapture(int maxShort, int maxLong, int fps, int bitrate) {
        if (!ensureStarted()) return false;
        try {
            ByteArrayOutputStream bos = new ByteArrayOutputStream(16);
            DataOutputStream dos = new DataOutputStream(bos);
            dos.writeInt(maxShort);
            dos.writeInt(maxLong);
            dos.writeInt(fps);
            dos.writeInt(bitrate);
            sendCommand(RDevRootDaemon.CMD_START_CAPTURE, bos.toByteArray());
            AndroidVideoHub.setKeyFrameRequester(this::requestKeyFrame);
            captureActive = true;
            return true;
        } catch (IOException e) {
            Log.w(TAG, "startScreenCapture failed", e);
            return false;
        }
    }

    void stopScreenCapture() {
        captureActive = false;
        if (!isConnected()) return;
        try {
            sendCommand(RDevRootDaemon.CMD_STOP_CAPTURE, new byte[0]);
        } catch (IOException ignored) {}
        AndroidVideoHub.clearVideoState();
    }

    void requestKeyFrame() {
        if (!isConnected()) return;
        try {
            sendCommand(RDevRootDaemon.CMD_KEY_FRAME, new byte[0]);
        } catch (IOException ignored) {}
    }

    // --- Real-time Multi-Touch & Keyboard Injection ---

    boolean injectPointerDown(int pointerId, double normX, double normY) {
        if (!isConnected()) return false;
        synchronized (touchLock) {
            boolean first = activeTouches.isEmpty();
            activeTouches.put(pointerId, new float[]{(float) normX, (float) normY});
            int idx = indexOfPointer(pointerId);
            int action = first ? MotionEvent.ACTION_DOWN : (MotionEvent.ACTION_POINTER_DOWN | (idx << MotionEvent.ACTION_POINTER_INDEX_SHIFT));
            return sendTouchLocked(action);
        }
    }

    boolean injectPointerMove(int pointerId, double normX, double normY) {
        if (!isConnected()) return false;
        synchronized (touchLock) {
            if (!activeTouches.containsKey(pointerId)) return false;
            activeTouches.put(pointerId, new float[]{(float) normX, (float) normY});
            return sendTouchLocked(MotionEvent.ACTION_MOVE);
        }
    }

    boolean injectPointerUp(int pointerId, double normX, double normY) {
        if (!isConnected()) return false;
        synchronized (touchLock) {
            if (!activeTouches.containsKey(pointerId)) {
                activeTouches.put(pointerId, new float[]{(float) normX, (float) normY});
            } else {
                activeTouches.put(pointerId, new float[]{(float) normX, (float) normY});
            }
            int idx = indexOfPointer(pointerId);
            boolean last = activeTouches.size() <= 1;
            int action = last ? MotionEvent.ACTION_UP : (MotionEvent.ACTION_POINTER_UP | (idx << MotionEvent.ACTION_POINTER_INDEX_SHIFT));
            boolean ok = sendTouchLocked(action);
            activeTouches.remove(pointerId);
            return ok;
        }
    }

    boolean injectWheelSwipe(double dy) {
        if (!isConnected()) return false;
        final double amount = Math.max(-0.35, Math.min(0.35, dy / 1200.0));
        new Thread(() -> {
            int steps = 5;
            double startY = 0.5;
            double endY = Math.max(0.05, Math.min(0.95, 0.5 - amount));
            injectPointerDown(99, 0.5, startY);
            for (int i = 1; i <= steps; i++) {
                try { Thread.sleep(16); } catch (InterruptedException ignored) { Thread.currentThread().interrupt(); break; }
                double y = startY + (endY - startY) * (i / (double) steps);
                injectPointerMove(99, 0.5, y);
            }
            injectPointerUp(99, 0.5, endY);
        }, "rdev-root-wheel").start();
        return true;
    }

    boolean injectText(String text) {
        if (!isConnected() || text == null || text.isEmpty()) return false;
        try {
            sendCommand(RDevRootDaemon.CMD_TEXT, text.getBytes(StandardCharsets.UTF_8));
            return true;
        } catch (IOException e) {
            return false;
        }
    }

    boolean injectKeyName(String key) {
        if (!isConnected() || key == null) return false;
        int code = mapWebKeyToAndroidKeyCode(key);
        if (code != KeyEvent.KEYCODE_UNKNOWN) {
            return injectKeyCode(code, 0, 2);
        }
        if (key.length() == 1) {
            return injectText(key);
        }
        return false;
    }

    boolean injectKeyCode(int keyCode, int metaState, int mode) {
        if (!isConnected()) return false;
        try {
            ByteArrayOutputStream bos = new ByteArrayOutputStream(9);
            DataOutputStream dos = new DataOutputStream(bos);
            dos.writeInt(keyCode);
            dos.writeInt(metaState);
            dos.writeByte(mode);
            sendCommand(RDevRootDaemon.CMD_KEY, bos.toByteArray());
            return true;
        } catch (IOException e) {
            return false;
        }
    }

    boolean wakeScreen() {
        if (!isConnected()) return false;
        try {
            sendCommand(RDevRootDaemon.CMD_WAKE, new byte[0]);
            return true;
        } catch (IOException e) {
            return false;
        }
    }

    /** Fast MediaProjection-free screenshot using `su -c "screencap -p"`. */
    static void captureRootScreenshot(AndroidVideoHub.ScreenshotCallback callback) {
        new Thread(() -> {
            try {
                byte[] rawPng = AndroidRootManager.getInstance().execBytes("screencap -p", 6000);
                if (rawPng == null || rawPng.length < 64) {
                    callback.complete(null, "Root screencap returned empty output");
                    return;
                }
                Bitmap decoded = BitmapFactory.decodeByteArray(rawPng, 0, rawPng.length);
                if (decoded == null) {
                    callback.complete(null, "Failed to decode root screencap PNG");
                    return;
                }
                Bitmap scaled = null;
                try {
                    int w = decoded.getWidth();
                    int h = decoded.getHeight();
                    float scale = Math.min(1f, Math.min(1280f / w, 720f / h));
                    if (scale < 0.99f) {
                        scaled = Bitmap.createScaledBitmap(decoded, Math.max(1, Math.round(w * scale)), Math.max(1, Math.round(h * scale)), true);
                        ByteArrayOutputStream out = new ByteArrayOutputStream();
                        if (!scaled.compress(Bitmap.CompressFormat.PNG, 100, out)) {
                            throw new IllegalStateException("PNG compression failed");
                        }
                        callback.complete(Base64.encodeToString(out.toByteArray(), Base64.NO_WRAP), null);
                    } else {
                        callback.complete(Base64.encodeToString(rawPng, Base64.NO_WRAP), null);
                    }
                } finally {
                    if (scaled != null && scaled != decoded) scaled.recycle();
                    decoded.recycle();
                }
            } catch (Throwable t) {
                callback.complete(null, t.getMessage() != null ? t.getMessage() : t.toString());
            }
        }, "rdev-root-screencap").start();
    }

    static int mapWebKeyToAndroidKeyCode(String key) {
        if (key == null) return KeyEvent.KEYCODE_UNKNOWN;
        switch (key) {
            case "Backspace": return KeyEvent.KEYCODE_DEL;
            case "Delete": return KeyEvent.KEYCODE_FORWARD_DEL;
            case "Enter": return KeyEvent.KEYCODE_ENTER;
            case "Tab": return KeyEvent.KEYCODE_TAB;
            case "Escape": return KeyEvent.KEYCODE_BACK;
            case "ArrowLeft": return KeyEvent.KEYCODE_DPAD_LEFT;
            case "ArrowRight": return KeyEvent.KEYCODE_DPAD_RIGHT;
            case "ArrowUp": return KeyEvent.KEYCODE_DPAD_UP;
            case "ArrowDown": return KeyEvent.KEYCODE_DPAD_DOWN;
            case "Home": return KeyEvent.KEYCODE_HOME;
            case "End": return KeyEvent.KEYCODE_MOVE_END;
            case "PageUp": return KeyEvent.KEYCODE_PAGE_UP;
            case "PageDown": return KeyEvent.KEYCODE_PAGE_DOWN;
            case "F1": return KeyEvent.KEYCODE_MENU;
            case "F2": return KeyEvent.KEYCODE_APP_SWITCH;
            case "F3": return KeyEvent.KEYCODE_POWER;
            default: return KeyEvent.KEYCODE_UNKNOWN;
        }
    }

    private int indexOfPointer(int pointerId) {
        int i = 0;
        for (Integer id : activeTouches.keySet()) {
            if (id == pointerId) return i;
            i++;
        }
        return 0;
    }

    private boolean sendTouchLocked(int action) {
        try {
            ByteArrayOutputStream bos = new ByteArrayOutputStream(8 + activeTouches.size() * 12);
            DataOutputStream dos = new DataOutputStream(bos);
            dos.writeInt(action);
            dos.writeInt(activeTouches.size());
            for (Map.Entry<Integer, float[]> entry : activeTouches.entrySet()) {
                dos.writeInt(entry.getKey());
                dos.writeFloat(entry.getValue()[0]);
                dos.writeFloat(entry.getValue()[1]);
            }
            sendCommand(RDevRootDaemon.CMD_TOUCH, bos.toByteArray());
            return true;
        } catch (IOException e) {
            return false;
        }
    }

    private void sendCommand(int type, byte[] payload) throws IOException {
        DataOutputStream dos = out;
        if (dos == null) throw new IOException("daemon not connected");
        synchronized (writeLock) {
            dos.writeByte(type);
            dos.writeInt(payload.length);
            if (payload.length > 0) dos.write(payload);
            dos.flush();
        }
    }

    private void readLoop(DataInputStream in) {
        try {
            while (connected) {
                int type = in.readUnsignedByte();
                int len = in.readInt();
                if (len < 0 || len > 8 * 1024 * 1024) throw new IOException("bad daemon frame len=" + len);
                byte[] payload = new byte[len];
                if (len > 0) in.readFully(payload);
                handleDaemonFrame(type, payload);
            }
        } catch (Throwable t) {
            if (!stopping) Log.w(TAG, "root daemon stream closed: " + t.getMessage());
        } finally {
            synchronized (stateLock) {
                closeConnectionLocked();
            }
            AndroidVideoHub.clearVideoState();
        }
    }

    private void handleDaemonFrame(int type, byte[] payload) throws IOException {
        switch (type) {
            case RDevRootDaemon.MSG_VIDEO_CONFIG: {
                DataInputStream d = new DataInputStream(new java.io.ByteArrayInputStream(payload));
                int w = d.readInt();
                int h = d.readInt();
                byte[] sps = readLenBytes(d);
                byte[] pps = readLenBytes(d);
                String name = new String(readLenBytes(d), StandardCharsets.UTF_8);
                String accel = new String(readLenBytes(d), StandardCharsets.UTF_8);
                captureWidth = w;
                captureHeight = h;
                AndroidVideoHub.publishConfig(w, h, sps, pps, name, accel.isEmpty() ? null : accel);
                break;
            }
            case RDevRootDaemon.MSG_VIDEO_SAMPLE: {
                DataInputStream d = new DataInputStream(new java.io.ByteArrayInputStream(payload));
                long ptsUs = d.readLong();
                boolean key = (d.readUnsignedByte() & 1) != 0;
                byte[] data = new byte[Math.max(0, payload.length - 9)];
                if (data.length > 0) d.readFully(data);
                AndroidVideoHub.publishSample(data, ptsUs, key);
                break;
            }
            case RDevRootDaemon.MSG_CAPTURE_STATUS: {
                if (payload.length >= 1) {
                    boolean ok = payload[0] != 0;
                    String msg = payload.length > 1 ? new String(payload, 1, payload.length - 1, StandardCharsets.UTF_8) : "";
                    lastStatus = msg;
                    if (!ok) {
                        captureActive = false;
                        captureFailed = true;
                        Log.w(TAG, "root SurfaceControl capture failed, will fall back to MediaProjection: " + msg);
                    } else {
                        captureFailed = false;
                        Log.i(TAG, "root capture ready: " + msg);
                    }
                }
                break;
            }
            default:
                break;
        }
    }

    private static byte[] readLenBytes(DataInputStream d) throws IOException {
        int n = d.readInt();
        if (n <= 0 || n > 1024 * 1024) return new byte[0];
        byte[] b = new byte[n];
        d.readFully(b);
        return b;
    }

    private void closeConnectionLocked() {
        connected = false;
        captureActive = false;
        out = null;
        if (clientSocket != null) {
            try { clientSocket.close(); } catch (Throwable ignored) {}
            clientSocket = null;
        }
        if (serverSocket != null) {
            try { serverSocket.close(); } catch (Throwable ignored) {}
            serverSocket = null;
        }
        if (daemonProcess != null) {
            try { daemonProcess.destroy(); } catch (Throwable ignored) {}
            daemonProcess = null;
        }
    }

    private static String randomHex(int bytes) {
        byte[] b = new byte[bytes];
        new SecureRandom().nextBytes(b);
        StringBuilder sb = new StringBuilder(bytes * 2);
        for (byte v : b) sb.append(String.format(java.util.Locale.US, "%02x", v & 0xff));
        return sb.toString();
    }
}
