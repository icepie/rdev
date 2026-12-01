package dev.icepie.rdev;

import android.graphics.Rect;
import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaCodecList;
import android.media.MediaFormat;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.os.Build;
import android.os.Bundle;
import android.os.IBinder;
import android.os.Looper;
import android.os.SystemClock;
import android.view.InputDevice;
import android.view.InputEvent;
import android.view.KeyCharacterMap;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.lang.reflect.Method;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Privileged uid=0 daemon launched via `su -c "CLASSPATH=<apk> app_process /system/bin dev.icepie.rdev.RDevRootDaemon <sock> <token>"`.
 * Provides MediaProjection-free SurfaceControl H.264 screen capture (no consent prompt, survives reboot,
 * captures FLAG_SECURE) and real-time InputManager.injectInputEvent multi-touch & key injection without
 * requiring Android Accessibility Services or IME switching.
 */
public final class RDevRootDaemon {
    static final int MSG_AUTH = 0x01;
    static final int MSG_VIDEO_CONFIG = 0x02;
    static final int MSG_VIDEO_SAMPLE = 0x03;
    static final int MSG_CAPTURE_STATUS = 0x04;
    static final int MSG_PONG = 0x05;

    static final int CMD_START_CAPTURE = 0x10;
    static final int CMD_STOP_CAPTURE = 0x11;
    static final int CMD_KEY_FRAME = 0x12;
    static final int CMD_TOUCH = 0x13;
    static final int CMD_KEY = 0x14;
    static final int CMD_TEXT = 0x15;
    static final int CMD_WAKE = 0x16;
    static final int CMD_PING = 0x17;

    private static final int INJECT_INPUT_EVENT_MODE_ASYNC = 0;

    private final DataOutputStream out;
    private final Object writeLock = new Object();
    private final Object captureLock = new Object();

    private Object inputManagerInstance;
    private Method injectInputEventMethod;
    private final KeyCharacterMap keyCharacterMap = KeyCharacterMap.load(KeyCharacterMap.VIRTUAL_KEYBOARD);
    private long touchDownTimeMs = 0L;

    private final AtomicBoolean captureRunning = new AtomicBoolean(false);
    private Thread captureThread;
    private volatile MediaCodec activeCodec;
    private IBinder displayToken;
    private Surface inputSurface;

    private RDevRootDaemon(DataOutputStream out) {
        this.out = out;
        initInputManager();
    }

    public static void main(String[] args) {
        if (args == null || args.length < 2) {
            System.err.println("usage: RDevRootDaemon <socketName> <token>");
            System.exit(2);
            return;
        }
        try {
            Looper.prepareMainLooper();
        } catch (Throwable ignored) {}

        String socketName = args[0];
        String token = args[1];
        LocalSocket socket = new LocalSocket();
        try {
            socket.connect(new LocalSocketAddress(socketName, LocalSocketAddress.Namespace.ABSTRACT));
            DataInputStream in = new DataInputStream(new BufferedInputStream(socket.getInputStream(), 65536));
            DataOutputStream out = new DataOutputStream(new BufferedOutputStream(socket.getOutputStream(), 65536));
            RDevRootDaemon daemon = new RDevRootDaemon(out);
            daemon.sendFrame(MSG_AUTH, token.getBytes(StandardCharsets.UTF_8));
            daemon.readLoop(in);
        } catch (Throwable t) {
            System.err.println("RDevRootDaemon exiting: " + t);
        } finally {
            try { socket.close(); } catch (Throwable ignored) {}
            System.exit(0);
        }
    }

    private void readLoop(DataInputStream in) throws IOException {
        try {
            while (true) {
                int type = in.readUnsignedByte();
                int len = in.readInt();
                if (len < 0 || len > 4 * 1024 * 1024) throw new IOException("invalid frame len=" + len);
                byte[] payload = new byte[len];
                if (len > 0) in.readFully(payload);
                handleCommand(type, payload);
            }
        } finally {
            stopCapture();
        }
    }

    private void handleCommand(int type, byte[] payload) {
        try {
            switch (type) {
                case CMD_START_CAPTURE: {
                    DataInputStream d = new DataInputStream(new ByteArrayInputStream(payload));
                    int maxShort = d.readInt();
                    int maxLong = d.readInt();
                    int fps = d.readInt();
                    int bitrate = d.readInt();
                    startCapture(maxShort, maxLong, fps, bitrate);
                    break;
                }
                case CMD_STOP_CAPTURE:
                    stopCapture();
                    break;
                case CMD_KEY_FRAME:
                    requestKeyFrame();
                    break;
                case CMD_TOUCH:
                    handleTouch(payload);
                    break;
                case CMD_KEY:
                    handleKey(payload);
                    break;
                case CMD_TEXT:
                    handleText(new String(payload, StandardCharsets.UTF_8));
                    break;
                case CMD_WAKE:
                    injectKeyClick(KeyEvent.KEYCODE_WAKEUP, 0);
                    break;
                case CMD_PING:
                    sendFrame(MSG_PONG, new byte[0]);
                    break;
                default:
                    break;
            }
        } catch (Throwable t) {
            System.err.println("cmd " + type + " failed: " + t);
        }
    }

    private void sendFrame(int type, byte[] payload) throws IOException {
        synchronized (writeLock) {
            out.writeByte(type);
            out.writeInt(payload.length);
            if (payload.length > 0) out.write(payload);
            out.flush();
        }
    }

    private void sendCaptureStatus(boolean ok, String message) {
        try {
            byte[] msg = (message == null ? "" : message).getBytes(StandardCharsets.UTF_8);
            ByteArrayOutputStream bos = new ByteArrayOutputStream(1 + msg.length);
            bos.write(ok ? 1 : 0);
            bos.write(msg);
            sendFrame(MSG_CAPTURE_STATUS, bos.toByteArray());
        } catch (IOException ignored) {}
    }

    // --- InputManager Reflection ---

    private void initInputManager() {
        String[] classNames = Build.VERSION.SDK_INT >= 34
            ? new String[]{"android.hardware.input.InputManagerGlobal", "android.hardware.input.InputManager"}
            : new String[]{"android.hardware.input.InputManager", "android.hardware.input.InputManagerGlobal"};
        for (String clsName : classNames) {
            try {
                Class<?> cls = Class.forName(clsName);
                Method getInst = cls.getMethod("getInstance");
                Object inst = getInst.invoke(null);
                if (inst == null) continue;
                Method inject = cls.getMethod("injectInputEvent", InputEvent.class, int.class);
                inputManagerInstance = inst;
                injectInputEventMethod = inject;
                return;
            } catch (Throwable ignored) {
            }
        }
    }

    private boolean injectEvent(InputEvent event) {
        if (inputManagerInstance == null || injectInputEventMethod == null) return false;
        try {
            Object res = injectInputEventMethod.invoke(inputManagerInstance, event, INJECT_INPUT_EVENT_MODE_ASYNC);
            return Boolean.TRUE.equals(res);
        } catch (Throwable t) {
            return false;
        }
    }

    private void handleTouch(byte[] payload) throws IOException {
        DataInputStream d = new DataInputStream(new ByteArrayInputStream(payload));
        int action = d.readInt();
        int count = d.readInt();
        if (count <= 0 || count > 10) return;

        int[] size = queryDisplaySize();
        int dw = Math.max(1, size[0]);
        int dh = Math.max(1, size[1]);

        MotionEvent.PointerProperties[] props = new MotionEvent.PointerProperties[count];
        MotionEvent.PointerCoords[] coords = new MotionEvent.PointerCoords[count];
        for (int i = 0; i < count; i++) {
            int id = d.readInt();
            float nx = Math.max(0f, Math.min(1f, d.readFloat()));
            float ny = Math.max(0f, Math.min(1f, d.readFloat()));
            MotionEvent.PointerProperties pp = new MotionEvent.PointerProperties();
            pp.id = id;
            pp.toolType = MotionEvent.TOOL_TYPE_FINGER;
            props[i] = pp;

            MotionEvent.PointerCoords pc = new MotionEvent.PointerCoords();
            pc.x = nx * (dw - 1);
            pc.y = ny * (dh - 1);
            pc.pressure = (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) ? 0f : 1f;
            pc.size = 1f;
            coords[i] = pc;
        }

        long now = SystemClock.uptimeMillis();
        int masked = action & MotionEvent.ACTION_MASK;
        if (masked == MotionEvent.ACTION_DOWN || touchDownTimeMs == 0L) {
            touchDownTimeMs = now;
        }
        MotionEvent ev = MotionEvent.obtain(
            touchDownTimeMs,
            now,
            action,
            count,
            props,
            coords,
            0,
            0,
            1.0f,
            1.0f,
            0,
            0,
            InputDevice.SOURCE_TOUCHSCREEN,
            0
        );
        try {
            injectEvent(ev);
        } finally {
            ev.recycle();
            if (masked == MotionEvent.ACTION_UP || masked == MotionEvent.ACTION_CANCEL) {
                touchDownTimeMs = 0L;
            }
        }
    }

    private void handleKey(byte[] payload) throws IOException {
        DataInputStream d = new DataInputStream(new ByteArrayInputStream(payload));
        int keyCode = d.readInt();
        int metaState = d.readInt();
        int mode = d.readUnsignedByte(); // 0=up, 1=down, 2=click
        if (mode == 2) {
            injectKeyClick(keyCode, metaState);
        } else {
            long now = SystemClock.uptimeMillis();
            int action = mode == 1 ? KeyEvent.ACTION_DOWN : KeyEvent.ACTION_UP;
            injectEvent(new KeyEvent(now, now, action, keyCode, 0, metaState,
                KeyCharacterMap.VIRTUAL_KEYBOARD, 0, 0, InputDevice.SOURCE_KEYBOARD));
        }
    }

    private void injectKeyClick(int keyCode, int metaState) {
        long now = SystemClock.uptimeMillis();
        injectEvent(new KeyEvent(now, now, KeyEvent.ACTION_DOWN, keyCode, 0, metaState,
            KeyCharacterMap.VIRTUAL_KEYBOARD, 0, 0, InputDevice.SOURCE_KEYBOARD));
        injectEvent(new KeyEvent(now, now + 10, KeyEvent.ACTION_UP, keyCode, 0, metaState,
            KeyCharacterMap.VIRTUAL_KEYBOARD, 0, 0, InputDevice.SOURCE_KEYBOARD));
    }

    private void handleText(String text) {
        if (text == null || text.isEmpty()) return;
        boolean asciiOnly = true;
        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            if (c < 0x20 || c > 0x7e) {
                asciiOnly = false;
                break;
            }
        }
        if (asciiOnly && keyCharacterMap != null) {
            KeyEvent[] events = keyCharacterMap.getEvents(text.toCharArray());
            if (events != null && events.length > 0) {
                for (KeyEvent e : events) injectEvent(e);
                return;
            }
        }
        // Fallback for CJK / Unicode text: set system clipboard via IClipboard and paste.
        if (setSystemClipboard(text)) {
            injectKeyClick(KeyEvent.KEYCODE_PASTE, 0);
        }
    }

    private boolean setSystemClipboard(String text) {
        try {
            Class<?> smClass = Class.forName("android.os.ServiceManager");
            IBinder binder = (IBinder) smClass.getMethod("getService", String.class).invoke(null, "clipboard");
            if (binder == null) return false;
            Class<?> stub = Class.forName("android.content.IClipboard$Stub");
            Object clipboard = stub.getMethod("asInterface", IBinder.class).invoke(null, binder);
            if (clipboard == null) return false;
            android.content.ClipData clip = android.content.ClipData.newPlainText("RDev", text);
            for (Method m : clipboard.getClass().getMethods()) {
                if (!"setPrimaryClip".equals(m.getName())) continue;
                Class<?>[] pt = m.getParameterTypes();
                if (pt.length == 2 && pt[0] == android.content.ClipData.class && pt[1] == String.class) {
                    m.invoke(clipboard, clip, "com.android.shell");
                    return true;
                }
                if (pt.length == 3 && pt[0] == android.content.ClipData.class && pt[1] == String.class && pt[2] == int.class) {
                    m.invoke(clipboard, clip, "com.android.shell", 0);
                    return true;
                }
                if (pt.length == 4 && pt[0] == android.content.ClipData.class && pt[1] == String.class && pt[2] == String.class && pt[3] == int.class) {
                    m.invoke(clipboard, clip, "com.android.shell", null, 0);
                    return true;
                }
                if (pt.length == 5 && pt[0] == android.content.ClipData.class && pt[1] == String.class && pt[2] == String.class && pt[3] == int.class && pt[4] == int.class) {
                    m.invoke(clipboard, clip, "com.android.shell", null, 0, 0);
                    return true;
                }
            }
        } catch (Throwable ignored) {}
        return false;
    }

    // --- SurfaceControl / MediaCodec Screen Capture ---

    private void startCapture(int maxShort, int maxLong, int fps, int bitrate) {
        synchronized (captureLock) {
            stopCaptureLocked();
            final int clampedShort = maxShort > 0 ? maxShort : 1080;
            final int clampedLong = maxLong > 0 ? maxLong : 1920;
            final int clampedFps = Math.max(5, Math.min(60, fps > 0 ? fps : 30));
            final int clampedBitrate = Math.max(500_000, Math.min(16_000_000, bitrate > 0 ? bitrate : 4_000_000));
            captureRunning.set(true);
            captureThread = new Thread(() -> runCaptureLoop(clampedShort, clampedLong, clampedFps, clampedBitrate), "rdev-root-capture");
            captureThread.start();
        }
    }

    private void stopCapture() {
        synchronized (captureLock) {
            stopCaptureLocked();
        }
    }

    private void stopCaptureLocked() {
        captureRunning.set(false);
        MediaCodec codec = activeCodec;
        activeCodec = null;
        if (codec != null) {
            try { codec.signalEndOfInputStream(); } catch (Throwable ignored) {}
        }
        Thread t = captureThread;
        captureThread = null;
        if (t != null && t != Thread.currentThread()) {
            try { t.join(1500); } catch (InterruptedException ignored) { Thread.currentThread().interrupt(); }
        }
        cleanupCaptureResources();
    }

    private void requestKeyFrame() {
        MediaCodec codec = activeCodec;
        if (codec == null) return;
        try {
            Bundle b = new Bundle();
            b.putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0);
            codec.setParameters(b);
        } catch (Throwable ignored) {}
    }

    private void runCaptureLoop(int maxShort, int maxLong, int fps, int bitrate) {
        while (captureRunning.get()) {
            MediaCodec codec = null;
            IBinder token = null;
            Surface surface = null;
            try {
                int[] displaySize = queryDisplaySize();
                int srcW = Math.max(16, displaySize[0]);
                int srcH = Math.max(16, displaySize[1]);
                int targetMaxW = srcW > srcH ? maxLong : maxShort;
                int targetMaxH = srcW > srcH ? maxShort : maxLong;
                float scale = Math.min(1.0f, Math.min(targetMaxW / (float) srcW, targetMaxH / (float) srcH));
                int encW = align16(Math.max(16, Math.round(srcW * scale)));
                int encH = align16(Math.max(16, Math.round(srcH * scale)));

                String encoderName = chooseAvcEncoder();
                codec = encoderName != null ? MediaCodec.createByCodecName(encoderName) : MediaCodec.createEncoderByType("video/avc");
                MediaFormat format = MediaFormat.createVideoFormat("video/avc", encW, encH);
                format.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface);
                format.setInteger(MediaFormat.KEY_BIT_RATE, bitrate);
                format.setInteger(MediaFormat.KEY_FRAME_RATE, fps);
                format.setInteger(MediaFormat.KEY_BITRATE_MODE, MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR);
                if (Build.VERSION.SDK_INT >= 25) {
                    format.setFloat(MediaFormat.KEY_I_FRAME_INTERVAL, 0.25f);
                } else {
                    format.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1);
                }
                if (Build.VERSION.SDK_INT >= 23) {
                    format.setInteger(MediaFormat.KEY_PRIORITY, 0);
                }
                codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
                surface = codec.createInputSurface();
                codec.start();

                token = createVirtualDisplaySurfaceControl(srcW, srcH, encW, encH, surface);
                if (token == null) {
                    throw new IllegalStateException("SurfaceControl createDisplay unavailable on this ROM");
                }
                synchronized (captureLock) {
                    activeCodec = codec;
                    displayToken = token;
                    inputSurface = surface;
                }
                sendCaptureStatus(true, "android-root-surfacecontrol " + encW + "x" + encH);
                requestKeyFrame();

                MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
                long lastRotCheck = SystemClock.uptimeMillis();
                long lastKeyReq = 0L;
                while (captureRunning.get()) {
                    long now = SystemClock.uptimeMillis();
                    if (now - lastRotCheck >= 750) {
                        lastRotCheck = now;
                        int[] cur = queryDisplaySize();
                        if (cur[0] != srcW || cur[1] != srcH) {
                            break; // Display rotated; recreate display & encoder cleanly.
                        }
                    }
                    if (now - lastKeyReq >= 500) {
                        lastKeyReq = now;
                        requestKeyFrame();
                    }
                    int idx = codec.dequeueOutputBuffer(info, 15_000);
                    if (idx == MediaCodec.INFO_TRY_AGAIN_LATER) continue;
                    if (idx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                        MediaFormat outFmt = codec.getOutputFormat();
                        MediaCodecInfo ci = codec.getCodecInfo();
                        String accel = "";
                        if (Build.VERSION.SDK_INT >= 29) {
                            if (ci.isHardwareAccelerated()) accel = "hardware";
                            else if (ci.isSoftwareOnly()) accel = "software";
                        }
                        sendVideoConfig(encW, encH, bufferBytes(outFmt.getByteBuffer("csd-0")),
                            bufferBytes(outFmt.getByteBuffer("csd-1")), ci.getName(), accel);
                        continue;
                    }
                    if (idx < 0) continue;
                    ByteBuffer buf = codec.getOutputBuffer(idx);
                    if (buf != null && info.size > 0 && (info.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) == 0) {
                        byte[] sample = new byte[info.size];
                        buf.position(info.offset);
                        buf.limit(info.offset + info.size);
                        buf.get(sample);
                        boolean key = (info.flags & MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0;
                        sendVideoSample(sample, info.presentationTimeUs, key);
                    }
                    codec.releaseOutputBuffer(idx, false);
                }
            } catch (Throwable t) {
                sendCaptureStatus(false, t.getMessage() != null ? t.getMessage() : t.toString());
                captureRunning.set(false);
                break;
            } finally {
                synchronized (captureLock) {
                    if (activeCodec == codec) activeCodec = null;
                    if (displayToken == token) displayToken = null;
                    if (inputSurface == surface) inputSurface = null;
                }
                destroyVirtualDisplay(token);
                if (codec != null) {
                    try { codec.stop(); } catch (Throwable ignored) {}
                    try { codec.release(); } catch (Throwable ignored) {}
                }
                if (surface != null) {
                    try { surface.release(); } catch (Throwable ignored) {}
                }
            }
        }
    }

    private void cleanupCaptureResources() {
        destroyVirtualDisplay(displayToken);
        displayToken = null;
        if (inputSurface != null) {
            try { inputSurface.release(); } catch (Throwable ignored) {}
            inputSurface = null;
        }
    }

    private void sendVideoConfig(int w, int h, byte[] sps, byte[] pps, String name, String accel) throws IOException {
        byte[] s = sps == null ? new byte[0] : sps;
        byte[] p = pps == null ? new byte[0] : pps;
        byte[] n = (name == null ? "" : name).getBytes(StandardCharsets.UTF_8);
        byte[] a = (accel == null ? "" : accel).getBytes(StandardCharsets.UTF_8);
        ByteArrayOutputStream bos = new ByteArrayOutputStream(24 + s.length + p.length + n.length + a.length);
        DataOutputStream dos = new DataOutputStream(bos);
        dos.writeInt(w);
        dos.writeInt(h);
        dos.writeInt(s.length);
        dos.write(s);
        dos.writeInt(p.length);
        dos.write(p);
        dos.writeInt(n.length);
        dos.write(n);
        dos.writeInt(a.length);
        dos.write(a);
        sendFrame(MSG_VIDEO_CONFIG, bos.toByteArray());
    }

    private void sendVideoSample(byte[] sample, long ptsUs, boolean keyFrame) throws IOException {
        ByteArrayOutputStream bos = new ByteArrayOutputStream(9 + sample.length);
        DataOutputStream dos = new DataOutputStream(bos);
        dos.writeLong(ptsUs);
        dos.writeByte(keyFrame ? 1 : 0);
        dos.write(sample);
        sendFrame(MSG_VIDEO_SAMPLE, bos.toByteArray());
    }

    private static int[] queryDisplaySize() {
        try {
            Class<?> dmgCls = Class.forName("android.hardware.display.DisplayManagerGlobal");
            Object dmg = dmgCls.getMethod("getInstance").invoke(null);
            Object info = dmgCls.getMethod("getDisplayInfo", int.class).invoke(dmg, 0);
            if (info != null) {
                int w = info.getClass().getField("logicalWidth").getInt(info);
                int h = info.getClass().getField("logicalHeight").getInt(info);
                if (w > 0 && h > 0) return new int[]{w, h};
            }
        } catch (Throwable ignored) {}
        return new int[]{1080, 1920};
    }

    private static IBinder createVirtualDisplaySurfaceControl(int srcW, int srcH, int dstW, int dstH, Surface surface) throws Exception {
        Class<?> sc = Class.forName("android.view.SurfaceControl");
        IBinder token = null;
        boolean secure = Build.VERSION.SDK_INT < 31;
        // Android 7..13: SurfaceControl.createDisplay(String, boolean)
        try {
            Method create = sc.getMethod("createDisplay", String.class, boolean.class);
            token = (IBinder) create.invoke(null, "rdev", secure);
            if (token == null && secure) {
                token = (IBinder) create.invoke(null, "rdev", false);
            }
        } catch (NoSuchMethodException ignored) {
            // Android 14+: com.android.server.display.DisplayControl.createDisplay(String, boolean)
            try {
                Class<?> dc = Class.forName("com.android.server.display.DisplayControl");
                Method create = dc.getMethod("createDisplay", String.class, boolean.class);
                token = (IBinder) create.invoke(null, "rdev", false);
            } catch (Throwable ignored2) {}
        }
        if (token == null) return null;

        Rect deviceRect = new Rect(0, 0, srcW, srcH);
        Rect displayRect = new Rect(0, 0, dstW, dstH);
        sc.getMethod("openTransaction").invoke(null);
        try {
            sc.getMethod("setDisplaySurface", IBinder.class, Surface.class).invoke(null, token, surface);
            sc.getMethod("setDisplayProjection", IBinder.class, int.class, Rect.class, Rect.class)
                .invoke(null, token, 0, deviceRect, displayRect);
            sc.getMethod("setDisplayLayerStack", IBinder.class, int.class).invoke(null, token, 0);
        } finally {
            sc.getMethod("closeTransaction").invoke(null);
        }
        return token;
    }

    private static void destroyVirtualDisplay(IBinder token) {
        if (token == null) return;
        try {
            Class<?> sc = Class.forName("android.view.SurfaceControl");
            sc.getMethod("destroyDisplay", IBinder.class).invoke(null, token);
            return;
        } catch (Throwable ignored) {}
        try {
            Class<?> dc = Class.forName("com.android.server.display.DisplayControl");
            dc.getMethod("destroyDisplay", IBinder.class).invoke(null, token);
        } catch (Throwable ignored) {}
    }

    private static String chooseAvcEncoder() {
        try {
            MediaCodecList list = new MediaCodecList(MediaCodecList.REGULAR_CODECS);
            String fallback = null;
            for (MediaCodecInfo info : list.getCodecInfos()) {
                if (!info.isEncoder()) continue;
                for (String type : info.getSupportedTypes()) {
                    if (!"video/avc".equalsIgnoreCase(type)) continue;
                    String lower = info.getName().toLowerCase(Locale.ROOT);
                    if (fallback == null) fallback = info.getName();
                    if (!lower.contains("google") && !lower.contains("sw") && !lower.contains("c2.android")) {
                        return info.getName();
                    }
                }
            }
            return fallback;
        } catch (Throwable ignored) {
            return null;
        }
    }

    private static byte[] bufferBytes(ByteBuffer buf) {
        if (buf == null) return new byte[0];
        ByteBuffer dup = buf.duplicate();
        byte[] out = new byte[dup.remaining()];
        dup.get(out);
        return out;
    }

    private static int align16(int v) {
        return Math.max(16, (v + 8) / 16 * 16);
    }
}
