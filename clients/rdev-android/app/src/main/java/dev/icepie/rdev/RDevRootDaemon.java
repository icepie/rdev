package dev.icepie.rdev;

import android.graphics.Rect;
import android.hardware.display.VirtualDisplay;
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
import android.view.Display;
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
import java.lang.reflect.Modifier;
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
    private VirtualDisplayHandle displayHandle;
    private Surface inputSurface;
    private static volatile Class<?> cachedDisplayControlClass;

    private static final class VirtualDisplayHandle {
        final IBinder surfaceControlToken;
        final VirtualDisplay virtualDisplay;
        final String backend;

        VirtualDisplayHandle(IBinder token, VirtualDisplay vd, String backend) {
            this.surfaceControlToken = token;
            this.virtualDisplay = vd;
            this.backend = backend;
        }

        void release() {
            if (virtualDisplay != null) {
                try { virtualDisplay.release(); } catch (Throwable ignored) {}
            }
            if (surfaceControlToken != null) {
                destroySurfaceControlDisplay(surfaceControlToken);
            }
        }
    }

    private RDevRootDaemon(DataOutputStream out) {
        this.out = out;
        initInputManager();
    }

    public static void main(String[] args) {
        if (args != null && args.length == 1 && "--selftest".equals(args[0])) {
            System.exit(runSelfTest());
            return;
        }
        if (args == null || args.length < 2) {
            System.err.println("usage: RDevRootDaemon <socketName> <token> | --selftest");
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

    private static int runSelfTest() {
        try { Looper.prepareMainLooper(); } catch (Throwable ignored) {}
        RDevRootDaemon d = new RDevRootDaemon(null);
        System.out.println("sdk=" + Build.VERSION.SDK_INT);
        System.out.println("inputManager=" + (d.inputManagerInstance != null ? d.inputManagerInstance.getClass().getName() : "NULL"));
        int[] size = queryDisplaySize();
        System.out.println("displaySize=" + size[0] + "x" + size[1]);
        String enc = chooseAvcEncoder();
        System.out.println("encoder=" + enc);
        MediaCodec codec = null;
        Surface surface = null;
        VirtualDisplayHandle handle = null;
        try {
            int encW = align16(Math.min(720, size[0]));
            int encH = align16(Math.round(encW * (size[1] / (float) Math.max(1, size[0]))));
            codec = enc != null ? MediaCodec.createByCodecName(enc) : MediaCodec.createEncoderByType("video/avc");
            MediaFormat fmt = MediaFormat.createVideoFormat("video/avc", encW, encH);
            fmt.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface);
            fmt.setInteger(MediaFormat.KEY_BIT_RATE, 2_000_000);
            fmt.setInteger(MediaFormat.KEY_FRAME_RATE, 30);
            fmt.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1);
            codec.configure(fmt, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
            surface = codec.createInputSurface();
            codec.start();
            handle = createVirtualDisplay(size[0], size[1], encW, encH, surface);
            System.out.println("virtualDisplay=" + handle.backend + " size=" + encW + "x" + encH);
            Bundle b = new Bundle();
            b.putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0);
            try { codec.setParameters(b); } catch (Throwable ignored) {}
            MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
            boolean gotConfig = false;
            int frames = 0;
            long deadline = SystemClock.uptimeMillis() + 2500L;
            while (SystemClock.uptimeMillis() < deadline && frames < 2) {
                int idx = codec.dequeueOutputBuffer(info, 50_000);
                if (idx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                    MediaFormat outFmt = codec.getOutputFormat();
                    byte[] sps = bufferBytes(outFmt.getByteBuffer("csd-0"));
                    byte[] pps = bufferBytes(outFmt.getByteBuffer("csd-1"));
                    System.out.println("videoConfig sps=" + sps.length + " pps=" + pps.length);
                    gotConfig = sps.length > 0;
                } else if (idx >= 0) {
                    if (info.size > 0 && (info.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) == 0) {
                        frames++;
                        System.out.println("frame#" + frames + " bytes=" + info.size + " key=" + ((info.flags & MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0));
                    }
                    codec.releaseOutputBuffer(idx, false);
                }
            }
            System.out.println("selftest_result=" + (d.inputManagerInstance != null && gotConfig && frames > 0 ? "PASS" : "PARTIAL")
                + " config=" + gotConfig + " frames=" + frames);
            return (d.inputManagerInstance != null && gotConfig) ? 0 : 1;
        } catch (Throwable t) {
            System.out.println("selftest_error=" + t);
            t.printStackTrace(System.out);
            return 1;
        } finally {
            if (handle != null) handle.release();
            if (codec != null) {
                try { codec.stop(); } catch (Throwable ignored) {}
                try { codec.release(); } catch (Throwable ignored) {}
            }
            if (surface != null) {
                try { surface.release(); } catch (Throwable ignored) {}
            }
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
            VirtualDisplayHandle handle = null;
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

                handle = createVirtualDisplay(srcW, srcH, encW, encH, surface);
                synchronized (captureLock) {
                    activeCodec = codec;
                    displayHandle = handle;
                    inputSurface = surface;
                }
                sendCaptureStatus(true, "android-root-" + handle.backend + " " + encW + "x" + encH);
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
                    if (displayHandle == handle) displayHandle = null;
                    if (inputSurface == surface) inputSurface = null;
                }
                if (handle != null) handle.release();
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
        if (displayHandle != null) {
            displayHandle.release();
            displayHandle = null;
        }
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

    private static VirtualDisplayHandle createVirtualDisplay(int srcW, int srcH, int dstW, int dstH, Surface surface) throws Exception {
        StringBuilder errors = new StringBuilder();

        // Strategy 1 (Android 14+ / API 34+): DisplayManager.createVirtualDisplay(String, int, int, int, Surface)
        // Works cleanly on Android 14 & 15 without loading services.jar or SurfaceControl.createDisplay.
        if (Build.VERSION.SDK_INT >= 34) {
            try {
                Class<?> dmCls = Class.forName("android.hardware.display.DisplayManager");
                Method m = dmCls.getMethod("createVirtualDisplay", String.class, int.class, int.class, int.class, Surface.class);
                if (Modifier.isStatic(m.getModifiers())) {
                    Object res = m.invoke(null, "rdev", dstW, dstH, Display.DEFAULT_DISPLAY, surface);
                    if (res instanceof VirtualDisplay) {
                        return new VirtualDisplayHandle(null, (VirtualDisplay) res, "displaymanager");
                    }
                }
            } catch (Throwable t) {
                errors.append("DisplayManager=").append(rootCauseSummary(t)).append("; ");
            }
        }

        // Strategy 2 (Android 7..13): SurfaceControl.createDisplay(String, boolean)
        try {
            Class<?> sc = Class.forName("android.view.SurfaceControl");
            boolean secure = Build.VERSION.SDK_INT < 31;
            Method create = sc.getMethod("createDisplay", String.class, boolean.class);
            IBinder token = (IBinder) create.invoke(null, "rdev", secure);
            if (token == null && secure) {
                token = (IBinder) create.invoke(null, "rdev", false);
            }
            if (token != null) {
                configureSurfaceControlDisplay(sc, token, srcW, srcH, dstW, dstH, surface);
                return new VirtualDisplayHandle(token, null, "surfacecontrol");
            }
        } catch (Throwable t) {
            errors.append("SurfaceControl=").append(rootCauseSummary(t)).append("; ");
        }

        // Strategy 3 (Android 14 fallback): services.jar com.android.server.display.DisplayControl + libandroid_servers.so
        try {
            Class<?> dc = loadDisplayControlClass();
            if (dc != null) {
                Method create = dc.getMethod("createDisplay", String.class, boolean.class);
                IBinder token = (IBinder) create.invoke(null, "rdev", false);
                if (token != null) {
                    Class<?> sc = Class.forName("android.view.SurfaceControl");
                    configureSurfaceControlDisplay(sc, token, srcW, srcH, dstW, dstH, surface);
                    return new VirtualDisplayHandle(token, null, "displaycontrol");
                }
            }
        } catch (Throwable t) {
            errors.append("DisplayControl=").append(rootCauseSummary(t)).append("; ");
        }

        throw new IllegalStateException("Virtual display unavailable: " + errors);
    }

    private static void configureSurfaceControlDisplay(Class<?> sc, IBinder token, int srcW, int srcH, int dstW, int dstH, Surface surface) throws Exception {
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
    }

    private static Class<?> loadDisplayControlClass() throws Exception {
        Class<?> cached = cachedDisplayControlClass;
        if (cached != null) return cached;
        Class<?> dc = null;
        try {
            dc = Class.forName("com.android.server.display.DisplayControl");
        } catch (ClassNotFoundException ignored) {
            Class<?> clf = Class.forName("com.android.internal.os.ClassLoaderFactory");
            Method createCl = clf.getDeclaredMethod("createClassLoader",
                String.class, String.class, String.class, ClassLoader.class, int.class, boolean.class, String.class);
            ClassLoader cl = (ClassLoader) createCl.invoke(null,
                "/system/framework/services.jar", null, null, ClassLoader.getSystemClassLoader(), 0, true, null);
            dc = cl.loadClass("com.android.server.display.DisplayControl");
            try {
                Method loadLib = Runtime.class.getDeclaredMethod("loadLibrary0", Class.class, String.class);
                loadLib.setAccessible(true);
                loadLib.invoke(Runtime.getRuntime(), dc, "android_servers");
            } catch (Throwable ignored2) {
                try { System.loadLibrary("android_servers"); } catch (Throwable ignored3) {}
            }
        }
        cachedDisplayControlClass = dc;
        return dc;
    }

    private static void destroySurfaceControlDisplay(IBinder token) {
        if (token == null) return;
        try {
            Class<?> sc = Class.forName("android.view.SurfaceControl");
            sc.getMethod("destroyDisplay", IBinder.class).invoke(null, token);
            return;
        } catch (Throwable ignored) {}
        try {
            Class<?> dc = cachedDisplayControlClass != null
                ? cachedDisplayControlClass
                : Class.forName("com.android.server.display.DisplayControl");
            dc.getMethod("destroyDisplay", IBinder.class).invoke(null, token);
        } catch (Throwable ignored) {}
    }

    private static String rootCauseSummary(Throwable t) {
        Throwable cur = t;
        while (cur.getCause() != null) cur = cur.getCause();
        return cur.getClass().getSimpleName() + (cur.getMessage() != null ? "(" + cur.getMessage() + ")" : "");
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
