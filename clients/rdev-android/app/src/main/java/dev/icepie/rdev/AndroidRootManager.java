package dev.icepie.rdev;

import android.content.Context;
import android.content.SharedPreferences;
import android.os.Build;
import android.util.Log;

import java.io.BufferedReader;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;
import java.util.UUID;

/**
 * Unified Root (su) capability manager for RDev Android.
 * Maintains a persistent root shell session to avoid repeated fork/Magisk-toast overhead,
 * applies zero-touch permissions/accessibility/battery grants on rooted devices, and
 * falls back gracefully with zero side effects on unrooted devices.
 */
final class AndroidRootManager {
    private static final String TAG = "RDevRoot";
    static final String PREF_ROOT_ENABLED = "root_enabled";
    static final String PREF_ROOT_SHELL = "root_shell";
    static final String PREF_ROOT_FILES = "root_files";
    private static final String[] SU_CANDIDATES = {
        "su",
        "/product/bin/su",
        "/debug_ramdisk/su",
        "/system/bin/su",
        "/system/xbin/su",
        "/sbin/su",
        "/data/adb/ksu/bin/su",
        "/data/adb/ap/bin/su",
        "/su/bin/su"
    };
    private static final long ROOT_PROBE_TIMEOUT_MS = 15_000L;
    private static final long NEGATIVE_CACHE_RETRY_MS = 15_000L;

    static final class ExecResult {
        final int exitCode;
        final String stdout;
        final String stderr;

        ExecResult(int exitCode, String stdout, String stderr) {
            this.exitCode = exitCode;
            this.stdout = stdout == null ? "" : stdout;
            this.stderr = stderr == null ? "" : stderr;
        }

        boolean ok() {
            return exitCode == 0;
        }
    }

    private static volatile AndroidRootManager instance;

    static AndroidRootManager getInstance() {
        AndroidRootManager cur = instance;
        if (cur == null) {
            synchronized (AndroidRootManager.class) {
                if (instance == null) instance = new AndroidRootManager();
                cur = instance;
            }
        }
        return cur;
    }

    static boolean isRootEnabled(Context context) {
        if (context == null) return true;
        return context.getSharedPreferences("rdev", Context.MODE_PRIVATE).getBoolean(PREF_ROOT_ENABLED, true);
    }

    static void setRootEnabled(Context context, boolean enabled) {
        if (context == null) return;
        context.getSharedPreferences("rdev", Context.MODE_PRIVATE).edit().putBoolean(PREF_ROOT_ENABLED, enabled).apply();
    }

    static boolean isRootShellEnabled(Context context) {
        if (context == null) return true;
        SharedPreferences prefs = context.getSharedPreferences("rdev", Context.MODE_PRIVATE);
        return prefs.getBoolean(PREF_ROOT_ENABLED, true) && prefs.getBoolean(PREF_ROOT_SHELL, true);
    }

    static void setRootShellEnabled(Context context, boolean enabled) {
        if (context == null) return;
        context.getSharedPreferences("rdev", Context.MODE_PRIVATE).edit().putBoolean(PREF_ROOT_SHELL, enabled).apply();
    }

    static boolean isRootFilesEnabled(Context context) {
        if (context == null) return true;
        SharedPreferences prefs = context.getSharedPreferences("rdev", Context.MODE_PRIVATE);
        return prefs.getBoolean(PREF_ROOT_ENABLED, true) && prefs.getBoolean(PREF_ROOT_FILES, true);
    }

    static void setRootFilesEnabled(Context context, boolean enabled) {
        if (context == null) return;
        context.getSharedPreferences("rdev", Context.MODE_PRIVATE).edit().putBoolean(PREF_ROOT_FILES, enabled).apply();
    }

    private final Object shellLock = new Object();
    private volatile Boolean rootAvailable;
    private volatile long lastNegativeProbeMs;
    private volatile boolean suBinaryDetectedOnDisk;
    private volatile String suBinary;
    private volatile boolean autoGrantsApplied;
    private Process persistentProcess;
    private OutputStream persistentStdin;
    private BufferedReader persistentStdout;

    boolean isActive(Context context) {
        return isRootEnabled(context) && isRootAvailable();
    }

    boolean isRootAvailable() {
        Boolean cached = rootAvailable;
        if (Boolean.TRUE.equals(cached)) return true;
        if (Boolean.FALSE.equals(cached)) {
            // If a su binary exists on disk (e.g. user hasn't tapped Magisk Grant yet),
            // retry periodically instead of permanently disabling root for the process lifetime.
            if (!suBinaryDetectedOnDisk) return false;
            if (System.currentTimeMillis() - lastNegativeProbeMs < NEGATIVE_CACHE_RETRY_MS) return false;
            return probeRoot(false);
        }
        return probeRoot(false);
    }

    /** Non-blocking check safe to call on the Android UI thread. */
    boolean isRootAvailableCached() {
        return Boolean.TRUE.equals(rootAvailable);
    }

    private static boolean hasSuBinaryOnDisk() {
        for (int i = 1; i < SU_CANDIDATES.length; i++) {
            if (new File(SU_CANDIDATES[i]).exists()) return true;
        }
        String path = System.getenv("PATH");
        if (path != null) {
            for (String dir : path.split(":")) {
                if (!dir.isEmpty() && new File(dir, "su").exists()) return true;
            }
        }
        return false;
    }

    boolean probeRoot(boolean force) {
        synchronized (shellLock) {
            if (!force && Boolean.TRUE.equals(rootAvailable)) return true;
            if (!force && Boolean.FALSE.equals(rootAvailable)) {
                if (!suBinaryDetectedOnDisk || System.currentTimeMillis() - lastNegativeProbeMs < NEGATIVE_CACHE_RETRY_MS) {
                    return false;
                }
            }
            if (force) {
                closePersistentLocked();
                rootAvailable = null;
                suBinary = null;
                autoGrantsApplied = false;
            }
            suBinaryDetectedOnDisk = hasSuBinaryOnDisk();
            for (String candidate : SU_CANDIDATES) {
                if (!"su".equals(candidate) && !new File(candidate).exists()) continue;
                try {
                    Process p = new ProcessBuilder(candidate, "-c", "id").redirectErrorStream(true).start();
                    String out = readAllText(p.getInputStream(), ROOT_PROBE_TIMEOUT_MS);
                    boolean exited = waitProcess(p, 2000L);
                    int code = exited ? p.exitValue() : -1;
                    if (exited && code == 0 && out.contains("uid=0")) {
                        suBinary = candidate;
                        rootAvailable = true;
                        lastNegativeProbeMs = 0L;
                        Log.i(TAG, "root available via " + candidate + ": " + out.trim());
                        return true;
                    }
                    try { p.destroy(); } catch (Throwable ignored) {}
                } catch (Throwable ignored) {
                }
            }
            rootAvailable = false;
            lastNegativeProbeMs = System.currentTimeMillis();
            Log.i(TAG, "root not available on this device (suOnDisk=" + suBinaryDetectedOnDisk + ")");
            return false;
        }
    }

    String getSuBinary() {
        String bin = suBinary;
        return bin != null ? bin : "su";
    }

    /**
     * Execute a shell command over the persistent root shell session.
     * Falls back to re-opening the persistent shell once on I/O failure.
     */
    ExecResult exec(String command, long timeoutMs) {
        if (command == null || command.trim().isEmpty()) return new ExecResult(0, "", "");
        if (!isRootAvailable()) return new ExecResult(-1, "", "root unavailable");
        synchronized (shellLock) {
            for (int attempt = 0; attempt < 2; attempt++) {
                try {
                    ensurePersistentLocked();
                    return runOnPersistentLocked(command, timeoutMs);
                } catch (IOException e) {
                    Log.w(TAG, "persistent root shell error (attempt " + attempt + "): " + e.getMessage());
                    closePersistentLocked();
                }
            }
            return new ExecResult(-1, "", "root shell failed");
        }
    }

    /**
     * Run a one-shot root command and return raw stdout bytes (used for binary data such as screencap -p).
     */
    byte[] execBytes(String command, long timeoutMs) {
        if (command == null || command.isEmpty() || !isRootAvailable()) return null;
        Process p = null;
        try {
            p = new ProcessBuilder(getSuBinary(), "-c", command).start();
            final Process proc = p;
            final ByteArrayOutputStream out = new ByteArrayOutputStream();
            Thread reader = new Thread(() -> {
                byte[] buf = new byte[16384];
                try (InputStream in = proc.getInputStream()) {
                    int n;
                    while ((n = in.read(buf)) >= 0) {
                        if (n > 0) out.write(buf, 0, n);
                    }
                } catch (IOException ignored) {}
            }, "rdev-root-bytes");
            reader.start();
            boolean finished = waitProcess(proc, timeoutMs);
            if (!finished) {
                proc.destroy();
                return null;
            }
            reader.join(1000);
            if (proc.exitValue() != 0) return null;
            return out.toByteArray();
        } catch (Throwable t) {
            Log.w(TAG, "execBytes failed", t);
            return null;
        } finally {
            if (p != null) {
                try { p.destroy(); } catch (Throwable ignored) {}
            }
        }
    }

    /**
     * Automatically grant non-intrusive permissions, battery exemptions, MediaProjection appops,
     * and incrementally enable RDev accessibility services without overwriting other apps' services.
     */
    void applyAutoGrants(Context context) {
        if (context == null || !isActive(context)) return;
        String pkg = context.getPackageName();
        StringBuilder script = new StringBuilder();
        script.append("appops set ").append(pkg).append(" PROJECT_MEDIA allow 2>/dev/null || true\n");
        script.append("appops set ").append(pkg).append(" SYSTEM_ALERT_WINDOW allow 2>/dev/null || true\n");
        script.append("appops set ").append(pkg).append(" MANAGE_EXTERNAL_STORAGE allow 2>/dev/null || true\n");
        script.append("appops set ").append(pkg).append(" RUN_IN_BACKGROUND allow 2>/dev/null || true\n");
        script.append("appops set ").append(pkg).append(" RUN_ANY_IN_BACKGROUND allow 2>/dev/null || true\n");
        script.append("dumpsys deviceidle whitelist +").append(pkg).append(" >/dev/null 2>&1 || true\n");
        script.append("pm grant ").append(pkg).append(" android.permission.READ_EXTERNAL_STORAGE 2>/dev/null || true\n");
        script.append("pm grant ").append(pkg).append(" android.permission.WRITE_EXTERNAL_STORAGE 2>/dev/null || true\n");
        script.append("pm grant ").append(pkg).append(" android.permission.WRITE_SECURE_SETTINGS 2>/dev/null || true\n");
        if (Build.VERSION.SDK_INT >= 33) {
            script.append("pm grant ").append(pkg).append(" android.permission.POST_NOTIFICATIONS 2>/dev/null || true\n");
        }
        exec(script.toString(), 8000);

        // Incrementally merge accessibility services so existing user services are never lost.
        ExecResult cur = exec("settings get secure enabled_accessibility_services", 3000);
        if (cur.ok()) {
            List<String> desired = Arrays.asList(
                pkg + "/dev.icepie.rdev.RDevAccessibilityService",
                pkg + "/org.autojs.autojs.core.accessibility.AccessibilityService"
            );
            String merged = mergeAccessibilityServices(cur.stdout, desired);
            if (merged != null) {
                String cmd = "settings put secure enabled_accessibility_services " + shellQuote(merged)
                    + " && settings put secure accessibility_enabled 1";
                ExecResult putRes = exec(cmd, 4000);
                Log.i(TAG, "accessibility auto-grant ok=" + putRes.ok() + " services=" + merged);
            }
        }
        autoGrantsApplied = true;
    }

    boolean isAutoGrantsApplied() {
        return autoGrantsApplied;
    }

    void close() {
        synchronized (shellLock) {
            closePersistentLocked();
        }
    }

    private void ensurePersistentLocked() throws IOException {
        if (persistentProcess != null) {
            try {
                persistentProcess.exitValue();
                // Process already exited; clean up and recreate.
                closePersistentLocked();
            } catch (IllegalThreadStateException stillRunning) {
                return;
            }
        }
        ProcessBuilder pb = new ProcessBuilder(getSuBinary());
        pb.redirectErrorStream(true);
        persistentProcess = pb.start();
        persistentStdin = persistentProcess.getOutputStream();
        persistentStdout = new BufferedReader(new InputStreamReader(persistentProcess.getInputStream(), StandardCharsets.UTF_8));
        // Configure stable PATH inside persistent root shell.
        persistentStdin.write("export PATH=/data/adb/magisk:/data/adb/ksu/bin:/data/adb/ap/bin:/sbin:/system/bin:/system/xbin:/vendor/bin:/product/bin:/apex/com.android.runtime/bin:$PATH\n".getBytes(StandardCharsets.UTF_8));
        persistentStdin.flush();
    }

    private ExecResult runOnPersistentLocked(String command, long timeoutMs) throws IOException {
        final OutputStream stdin = persistentStdin;
        final BufferedReader stdout = persistentStdout;
        if (stdin == null || stdout == null) {
            throw new IOException("persistent root shell streams unavailable");
        }
        String marker = "__RDEV_DONE_" + UUID.randomUUID().toString().replace("-", "") + "__";
        String payload = command + "\nprintf '\\n" + marker + ":%d\\n' $?\n";
        stdin.write(payload.getBytes(StandardCharsets.UTF_8));
        stdin.flush();

        final StringBuilder out = new StringBuilder();
        final int[] exitCode = new int[]{-1};
        final IOException[] readError = new IOException[1];
        final boolean[] completed = new boolean[1];

        Thread reader = new Thread(() -> {
            try {
                String line;
                while ((line = stdout.readLine()) != null) {
                    int idx = line.indexOf(marker + ":");
                    if (idx >= 0) {
                        if (idx > 0) {
                            if (out.length() > 0) out.append('\n');
                            out.append(line, 0, idx);
                        }
                        String codeStr = line.substring(idx + marker.length() + 1).trim();
                        try {
                            exitCode[0] = Integer.parseInt(codeStr);
                        } catch (NumberFormatException ignored) {
                            exitCode[0] = 0;
                        }
                        completed[0] = true;
                        return;
                    }
                    if (out.length() > 0) out.append('\n');
                    out.append(line);
                }
                readError[0] = new IOException("root shell EOF");
            } catch (IOException e) {
                readError[0] = e;
            } catch (Throwable t) {
                readError[0] = new IOException("root shell read error: " + t.getMessage(), t);
            }
        }, "rdev-root-read");
        reader.start();
        try {
            reader.join(Math.max(500L, timeoutMs));
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            closePersistentLocked();
            throw new IOException("root shell interrupted", e);
        }
        if (!completed[0]) {
            closePersistentLocked();
            if (readError[0] != null) throw readError[0];
            throw new IOException("root command timed out after " + timeoutMs + "ms");
        }
        return new ExecResult(exitCode[0], out.toString(), "");
    }

    private void closePersistentLocked() {
        if (persistentStdin != null) {
            try { persistentStdin.close(); } catch (Throwable ignored) {}
            persistentStdin = null;
        }
        if (persistentStdout != null) {
            try { persistentStdout.close(); } catch (Throwable ignored) {}
            persistentStdout = null;
        }
        if (persistentProcess != null) {
            try { persistentProcess.destroy(); } catch (Throwable ignored) {}
            persistentProcess = null;
        }
    }

    /**
     * Pure helper: merge desired accessibility component names into the existing
     * colon-separated Android setting string, deduplicating shorthand vs FQCN forms.
     * Returns null when all desired services are already present.
     */
    static String mergeAccessibilityServices(String currentRaw, List<String> desired) {
        if (desired == null || desired.isEmpty()) return null;
        Set<String> existing = new LinkedHashSet<>();
        Set<String> normalized = new LinkedHashSet<>();
        if (currentRaw != null) {
            String trimmed = currentRaw.trim();
            if (!trimmed.isEmpty() && !"null".equalsIgnoreCase(trimmed)) {
                for (String part : trimmed.split(":")) {
                    String item = part.trim();
                    if (item.isEmpty()) continue;
                    existing.add(item);
                    normalized.add(normalizeComponentName(item));
                }
            }
        }
        boolean changed = false;
        for (String svc : desired) {
            if (svc == null || svc.trim().isEmpty()) continue;
            String norm = normalizeComponentName(svc.trim());
            if (!normalized.contains(norm)) {
                existing.add(svc.trim());
                normalized.add(norm);
                changed = true;
            }
        }
        if (!changed) return null;
        StringBuilder sb = new StringBuilder();
        for (String item : existing) {
            if (sb.length() > 0) sb.append(':');
            sb.append(item);
        }
        return sb.toString();
    }

    static String normalizeComponentName(String component) {
        int slash = component.indexOf('/');
        if (slash <= 0 || slash + 1 >= component.length()) return component;
        String pkg = component.substring(0, slash);
        String cls = component.substring(slash + 1);
        if (cls.startsWith(".")) cls = pkg + cls;
        return pkg + "/" + cls;
    }

    /** POSIX single-quote escaping safe for arbitrary paths and arguments. */
    static String shellQuote(String value) {
        if (value == null) return "''";
        return "'" + value.replace("'", "'\"'\"'") + "'";
    }

    private static String readAllText(InputStream in, long timeoutMs) {
        final StringBuilder sb = new StringBuilder();
        Thread t = new Thread(() -> {
            try (BufferedReader br = new BufferedReader(new InputStreamReader(in, StandardCharsets.UTF_8))) {
                String line;
                while ((line = br.readLine()) != null) {
                    if (sb.length() > 0) sb.append('\n');
                    sb.append(line);
                }
            } catch (IOException ignored) {}
        }, "rdev-root-probe");
        t.start();
        try { t.join(timeoutMs); } catch (InterruptedException e) { Thread.currentThread().interrupt(); }
        return sb.toString();
    }

    private static boolean waitProcess(Process p, long timeoutMs) {
        long deadline = System.currentTimeMillis() + Math.max(500L, timeoutMs);
        while (System.currentTimeMillis() < deadline) {
            try {
                p.exitValue();
                return true;
            } catch (IllegalThreadStateException ignored) {
                try { Thread.sleep(20); } catch (InterruptedException e) { Thread.currentThread().interrupt(); return false; }
            }
        }
        return false;
    }
}
