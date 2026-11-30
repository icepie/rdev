package dev.icepie.rdev;

import android.app.ActivityManager;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.net.TrafficStats;
import android.os.BatteryManager;
import android.os.Build;
import android.os.Debug;
import android.os.Environment;
import android.os.StatFs;
import android.os.SystemClock;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.net.InetAddress;
import java.net.NetworkInterface;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Date;
import java.util.Enumeration;
import java.util.List;
import java.util.Locale;
import java.util.TimeZone;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.TimeUnit;

/**
 * Native Android host profile and live metrics collector aligned with RDev's
 * Beszel-style telemetry protocol (host_profile, host_metrics,
 * metrics_subscribe, host_inspect / host_inspect_result).
 */
final class AndroidTelemetryCollector {
    private static final String TAG = "RDevTelemetry";
    private static final long IDLE_INTERVAL_MS = 15_000L;
    private static final long MIN_LIVE_INTERVAL_MS = 1_000L;
    private static final long MAX_LIVE_INTERVAL_MS = 60_000L;

    interface Sender {
        void send(JSONObject message);
    }

    private final Context context;
    private final Sender sender;
    private final Object lock = new Object();
    private ScheduledExecutorService executor;
    private ScheduledFuture<?> periodicFuture;
    private volatile boolean detailMode = false;

    private long lastNetRx = -1L;
    private long lastNetTx = -1L;
    private long lastNetAtMs = 0L;
    private long lastCpuTotal = -1L;
    private long lastCpuBusy = -1L;

    AndroidTelemetryCollector(Context context, Sender sender) {
        this.context = context.getApplicationContext();
        this.sender = sender;
    }

    void start() {
        synchronized (lock) {
            stopLocked();
            detailMode = false;
            lastNetRx = -1L;
            lastNetTx = -1L;
            lastNetAtMs = 0L;
            lastCpuTotal = -1L;
            lastCpuBusy = -1L;
            executor = Executors.newSingleThreadScheduledExecutor(r -> {
                Thread t = new Thread(r, "rdev-telemetry");
                t.setDaemon(true);
                return t;
            });
            executor.execute(this::sendProfileSafe);
            // Seed traffic baseline right away and push an initial sample shortly after connect.
            sampleNetworkBaseline();
            scheduleLocked(1_200L, IDLE_INTERVAL_MS);
        }
    }

    void stop() {
        synchronized (lock) {
            stopLocked();
        }
    }

    void subscribe(int intervalMs, boolean detail) {
        synchronized (lock) {
            if (executor == null || executor.isShutdown()) return;
            if (intervalMs <= 0) {
                detailMode = false;
                scheduleLocked(IDLE_INTERVAL_MS, IDLE_INTERVAL_MS);
            } else {
                long clamped = clampIntervalMs(intervalMs);
                detailMode = detail;
                scheduleLocked(0L, clamped);
            }
        }
    }

    void handleInspect(JSONObject msg) {
        final String requestId = msg.optString("requestId", "");
        final String action = msg.optString("inspectAction", "");
        synchronized (lock) {
            if (executor == null || executor.isShutdown()) return;
            executor.execute(() -> {
                try {
                    JSONObject result = new JSONObject().put("action", action);
                    if ("profile".equals(action)) {
                        JSONObject prof = collectProfile();
                        result.put("profile", prof);
                        sender.send(new JSONObject()
                                .put("type", "host_profile")
                                .put("hostProfile", prof));
                    } else if ("processes".equals(action)) {
                        result.put("processes", collectSelfProcessSummary());
                    } else {
                        result.put("error", "unsupported inspect action: " + action);
                    }
                    sender.send(new JSONObject()
                            .put("type", "host_inspect_result")
                            .put("requestId", requestId)
                            .put("inspectResult", result));
                } catch (Exception e) {
                    Log.w(TAG, "host_inspect failed action=" + action, e);
                }
            });
        }
    }

    private void scheduleLocked(long initialDelayMs, long periodMs) {
        if (periodicFuture != null) {
            periodicFuture.cancel(false);
            periodicFuture = null;
        }
        if (executor == null || executor.isShutdown()) return;
        periodicFuture = executor.scheduleAtFixedRate(
                this::sendMetricsSafe,
                initialDelayMs,
                periodMs,
                TimeUnit.MILLISECONDS
        );
    }

    private void stopLocked() {
        if (periodicFuture != null) {
            periodicFuture.cancel(false);
            periodicFuture = null;
        }
        if (executor != null) {
            executor.shutdownNow();
            executor = null;
        }
    }

    private void sendProfileSafe() {
        try {
            JSONObject profile = collectProfile();
            sender.send(new JSONObject()
                    .put("type", "host_profile")
                    .put("hostProfile", profile));
        } catch (Exception e) {
            Log.w(TAG, "profile collection failed", e);
        }
    }

    private void sendMetricsSafe() {
        try {
            JSONObject metrics = collectMetrics(detailMode);
            sender.send(new JSONObject()
                    .put("type", "host_metrics")
                    .put("hostMetrics", metrics));
        } catch (Exception e) {
            Log.w(TAG, "metrics collection failed", e);
        }
    }

    private void sampleNetworkBaseline() {
        long rx = TrafficStats.getTotalRxBytes();
        long tx = TrafficStats.getTotalTxBytes();
        if (rx >= 0 && tx >= 0) {
            lastNetRx = rx;
            lastNetTx = tx;
            lastNetAtMs = SystemClock.elapsedRealtime();
        }
    }

    private JSONObject collectProfile() throws Exception {
        JSONObject p = new JSONObject();
        SimpleDateFormat iso = new SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ss'Z'", Locale.US);
        iso.setTimeZone(TimeZone.getTimeZone("UTC"));
        p.put("collectedAt", iso.format(new Date()));
        p.put("clientFlavor", "android");
        p.put("os", "android");
        p.put("osName", "Android " + Build.VERSION.RELEASE + " (API " + Build.VERSION.SDK_INT + ")");
        String kernel = System.getProperty("os.version");
        if (kernel != null && !kernel.isEmpty()) p.put("kernel", kernel);
        p.put("arch", canonicalAbi(Build.SUPPORTED_ABIS != null && Build.SUPPORTED_ABIS.length > 0 ? Build.SUPPORTED_ABIS[0] : ""));
        if (Build.MODEL != null && !Build.MODEL.isEmpty()) p.put("hostname", Build.MODEL);
        String hostModel = buildHostModel(Build.MANUFACTURER, Build.MODEL);
        if (!hostModel.isEmpty()) p.put("hostModel", hostModel);

        String cpuModel = readCpuModel();
        if (!cpuModel.isEmpty()) p.put("cpuModel", cpuModel);
        int cores = Math.max(1, Runtime.getRuntime().availableProcessors());
        p.put("cpuCores", cores);
        p.put("cpuThreads", cores);

        ActivityManager am = (ActivityManager) context.getSystemService(Context.ACTIVITY_SERVICE);
        if (am != null) {
            ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
            am.getMemoryInfo(mi);
            if (mi.totalMem > 0) p.put("memoryTotal", mi.totalMem);
        }

        long bootSec = Math.max(0L, (System.currentTimeMillis() - SystemClock.elapsedRealtime()) / 1000L);
        if (bootSec > 0) p.put("bootTime", bootSec);
        p.put("timezone", TimeZone.getDefault().getID());

        List<String> ips = collectLocalIps();
        if (!ips.isEmpty()) {
            JSONArray ipArr = new JSONArray();
            for (String ip : ips) ipArr.put(ip);
            p.put("localIps", ipArr);
        }
        return p;
    }

    private JSONObject collectMetrics(boolean detail) throws Exception {
        long nowWall = System.currentTimeMillis();
        long nowMono = SystemClock.elapsedRealtime();

        JSONObject m = new JSONObject();
        m.put("ts", nowWall);
        m.put("uptimeSec", nowMono / 1000L);
        m.put("cpu", twoDecimals(sampleCpuPercent()));

        // Memory
        ActivityManager am = (ActivityManager) context.getSystemService(Context.ACTIVITY_SERVICE);
        long memTotal = 0L;
        long memUsed = 0L;
        if (am != null) {
            ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
            am.getMemoryInfo(mi);
            memTotal = Math.max(0L, mi.totalMem);
            memUsed = Math.max(0L, memTotal - Math.max(0L, mi.availMem));
        }
        m.put("memTotal", memTotal);
        m.put("memUsed", memUsed);
        m.put("memPct", memTotal > 0 ? twoDecimals(clampPercent((memUsed * 100.0) / memTotal)) : 0.0);

        // Internal storage via StatFs
        try {
            File dataDir = Environment.getDataDirectory();
            StatFs sf = new StatFs(dataDir.getPath());
            long total = sf.getTotalBytes();
            long avail = sf.getAvailableBytes();
            long used = Math.max(0L, total - avail);
            double pct = total > 0 ? twoDecimals(clampPercent((used * 100.0) / total)) : 0.0;
            m.put("diskTotal", total);
            m.put("diskUsed", used);
            m.put("diskPct", pct);
            if (detail && total > 0) {
                JSONArray disks = new JSONArray();
                disks.put(new JSONObject()
                        .put("mountpoint", dataDir.getPath())
                        .put("device", "internal")
                        .put("fsType", "android")
                        .put("total", total)
                        .put("used", used)
                        .put("pct", pct));
                m.put("disks", disks);
            }
        } catch (Exception ignored) {
        }

        // Network via TrafficStats
        long rxTotal = TrafficStats.getTotalRxBytes();
        long txTotal = TrafficStats.getTotalTxBytes();
        long rxBps = 0L;
        long txBps = 0L;
        if (rxTotal >= 0 && txTotal >= 0) {
            if (lastNetRx >= 0 && lastNetTx >= 0 && lastNetAtMs > 0) {
                double elapsedSec = (nowMono - lastNetAtMs) / 1000.0;
                if (elapsedSec > 0.05) {
                    rxBps = (long) (Math.max(0L, rxTotal - lastNetRx) / elapsedSec);
                    txBps = (long) (Math.max(0L, txTotal - lastNetTx) / elapsedSec);
                }
            }
            lastNetRx = rxTotal;
            lastNetTx = txTotal;
            lastNetAtMs = nowMono;
            m.put("netRxBps", rxBps);
            m.put("netTxBps", txBps);
            m.put("netRxTotal", rxTotal);
            m.put("netTxTotal", txTotal);
        }
        if (detail) {
            JSONArray ifaces = collectNetInterfaces(rxBps, txBps, rxTotal, txTotal);
            if (ifaces.length() > 0) m.put("netIfaces", ifaces);
        }

        // Battery & battery temperature
        try {
            Intent batt = context.registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
            if (batt != null) {
                int level = batt.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
                int scale = batt.getIntExtra(BatteryManager.EXTRA_SCALE, -1);
                if (level >= 0 && scale > 0) {
                    m.put("batteryPct", twoDecimals(clampPercent((level * 100.0) / scale)));
                }
                int status = batt.getIntExtra(BatteryManager.EXTRA_STATUS, BatteryManager.BATTERY_STATUS_UNKNOWN);
                m.put("batteryState", mapBatteryStatus(status));

                int tempTenths = batt.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 0);
                if (tempTenths > 0 && tempTenths < 1500) {
                    m.put("temperatures", new JSONObject().put("battery", twoDecimals(tempTenths / 10.0)));
                }
            }
        } catch (Exception ignored) {
        }

        // Client process RSS/PSS
        try {
            Debug.MemoryInfo dmi = new Debug.MemoryInfo();
            Debug.getMemoryInfo(dmi);
            long pssBytes = dmi.getTotalPss() * 1024L;
            if (pssBytes > 0) m.put("clientRss", pssBytes);
        } catch (Exception ignored) {
        }

        return m;
    }

    private double sampleCpuPercent() {
        // On Android 8+ non-root devices /proc/stat is blocked by SELinux; return 0 gracefully.
        try (BufferedReader br = new BufferedReader(new FileReader("/proc/stat"))) {
            String line = br.readLine();
            if (line == null || !line.startsWith("cpu ")) return 0.0;
            long[] parsed = parseProcStatCpuLine(line);
            if (parsed == null) return 0.0;
            long total = parsed[0];
            long busy = parsed[1];
            double pct = 0.0;
            if (lastCpuTotal >= 0 && total > lastCpuTotal && busy >= lastCpuBusy) {
                pct = clampPercent(((busy - lastCpuBusy) * 100.0) / (total - lastCpuTotal));
            }
            lastCpuTotal = total;
            lastCpuBusy = busy;
            return pct;
        } catch (Exception ignored) {
            return 0.0;
        }
    }

    private JSONArray collectSelfProcessSummary() throws Exception {
        JSONArray arr = new JSONArray();
        Debug.MemoryInfo dmi = new Debug.MemoryInfo();
        Debug.getMemoryInfo(dmi);
        long rss = dmi.getTotalPss() * 1024L;
        ActivityManager am = (ActivityManager) context.getSystemService(Context.ACTIVITY_SERVICE);
        double memPct = 0.0;
        if (am != null) {
            ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
            am.getMemoryInfo(mi);
            if (mi.totalMem > 0) memPct = twoDecimals(clampPercent((rss * 100.0) / mi.totalMem));
        }
        arr.put(new JSONObject()
                .put("pid", android.os.Process.myPid())
                .put("name", context.getPackageName())
                .put("cpuPct", 0.0)
                .put("memBytes", rss)
                .put("memPct", memPct)
                .put("command", "RDev Android Agent"));
        return arr;
    }

    private static String readCpuModel() {
        try (BufferedReader br = new BufferedReader(new FileReader("/proc/cpuinfo"))) {
            String line;
            while ((line = br.readLine()) != null) {
                String lower = line.toLowerCase(Locale.US);
                if (lower.startsWith("hardware") || lower.startsWith("model name")) {
                    int colon = line.indexOf(':');
                    if (colon > 0 && colon + 1 < line.length()) {
                        String val = line.substring(colon + 1).trim();
                        if (!val.isEmpty()) return val;
                    }
                }
            }
        } catch (Exception ignored) {
        }
        return Build.HARDWARE != null ? Build.HARDWARE : "";
    }

    private static List<String> collectLocalIps() {
        List<String> out = new ArrayList<>();
        try {
            Enumeration<NetworkInterface> ifaces = NetworkInterface.getNetworkInterfaces();
            while (ifaces != null && ifaces.hasMoreElements()) {
                NetworkInterface nif = ifaces.nextElement();
                if (!nif.isUp() || nif.isLoopback()) continue;
                Enumeration<InetAddress> addrs = nif.getInetAddresses();
                while (addrs.hasMoreElements()) {
                    InetAddress addr = addrs.nextElement();
                    if (addr.isLoopbackAddress() || addr.isLinkLocalAddress()) continue;
                    String host = addr.getHostAddress();
                    if (host != null && !out.contains(host)) out.add(host);
                }
            }
            Collections.sort(out);
            if (out.size() > 8) return out.subList(0, 8);
        } catch (Exception ignored) {
        }
        return out;
    }

    private static JSONArray collectNetInterfaces(long rxBps, long txBps, long rxTotal, long txTotal) {
        JSONArray out = new JSONArray();
        try {
            Enumeration<NetworkInterface> ifaces = NetworkInterface.getNetworkInterfaces();
            boolean attachedTotals = false;
            while (ifaces != null && ifaces.hasMoreElements()) {
                NetworkInterface nif = ifaces.nextElement();
                if (!nif.isUp() || nif.isLoopback()) continue;
                JSONArray addrs = new JSONArray();
                Enumeration<InetAddress> en = nif.getInetAddresses();
                while (en.hasMoreElements()) {
                    InetAddress a = en.nextElement();
                    if (a.isLoopbackAddress() || a.isLinkLocalAddress()) continue;
                    String host = a.getHostAddress();
                    if (host != null) addrs.put(host);
                }
                if (addrs.length() == 0) continue;
                JSONObject item = new JSONObject()
                        .put("name", nif.getName())
                        .put("addrs", addrs);
                if (!attachedTotals && rxTotal >= 0 && txTotal >= 0) {
                    attachedTotals = true;
                    item.put("rxBps", rxBps)
                        .put("txBps", txBps)
                        .put("totalRx", rxTotal)
                        .put("totalTx", txTotal);
                }
                out.put(item);
            }
        } catch (Exception ignored) {
        }
        return out;
    }

    static long clampIntervalMs(int intervalMs) {
        return Math.max(MIN_LIVE_INTERVAL_MS, Math.min(MAX_LIVE_INTERVAL_MS, intervalMs));
    }

    static double clampPercent(double v) {
        if (Double.isNaN(v) || Double.isInfinite(v)) return 0.0;
        return Math.max(0.0, Math.min(100.0, v));
    }

    static double twoDecimals(double v) {
        if (Double.isNaN(v) || Double.isInfinite(v)) return 0.0;
        return Math.round(v * 100.0) / 100.0;
    }

    static String canonicalAbi(String abi) {
        if (abi == null) return "";
        switch (abi) {
            case "arm64-v8a": return "arm64";
            case "armeabi-v7a": return "armv7";
            case "x86_64": return "amd64";
            case "x86": return "386";
            default: return abi;
        }
    }

    static String buildHostModel(String manufacturer, String model) {
        String mfg = manufacturer == null ? "" : manufacturer.trim();
        String mdl = model == null ? "" : model.trim();
        if (mfg.isEmpty()) return mdl;
        if (mdl.isEmpty()) return mfg;
        if (mdl.toLowerCase(Locale.US).startsWith(mfg.toLowerCase(Locale.US))) return mdl;
        return mfg + " " + mdl;
    }

    static String mapBatteryStatus(int status) {
        switch (status) {
            case BatteryManager.BATTERY_STATUS_CHARGING: return "charging";
            case BatteryManager.BATTERY_STATUS_DISCHARGING: return "discharging";
            case BatteryManager.BATTERY_STATUS_FULL: return "full";
            case BatteryManager.BATTERY_STATUS_NOT_CHARGING: return "idle";
            default: return "unknown";
        }
    }

    static long[] parseProcStatCpuLine(String line) {
        if (line == null || !line.startsWith("cpu ")) return null;
        String[] parts = line.trim().split("\\s+");
        if (parts.length < 5) return null;
        long total = 0L;
        long idle = 0L;
        for (int i = 1; i < parts.length; i++) {
            long v = Long.parseLong(parts[i]);
            total += v;
            if (i == 4 || i == 5) idle += v; // idle + iowait
        }
        return new long[]{total, Math.max(0L, total - idle)};
    }
}
