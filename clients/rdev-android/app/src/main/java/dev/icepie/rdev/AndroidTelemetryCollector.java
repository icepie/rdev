package dev.icepie.rdev;

import android.app.ActivityManager;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.Drawable;
import android.net.TrafficStats;
import android.os.BatteryManager;
import android.os.Build;
import android.os.Debug;
import android.os.Environment;
import android.os.StatFs;
import android.os.SystemClock;
import android.util.Base64;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileReader;
import java.net.InetAddress;
import java.net.NetworkInterface;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Date;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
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
    private final Map<Integer, long[]> lastCoreCpu = new HashMap<>();
    private final Map<String, String> appIconCache = new LinkedHashMap<String, String>(64, 0.75f, true) {
        @Override protected boolean removeEldestEntry(Map.Entry<String, String> eldest) {
            return size() > 160;
        }
    };
    private volatile String cachedGpuName;
    private volatile Map<String, String> cachedThermalZones;
    private volatile boolean thermalZonesProbed;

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
                        populateProcessesInspect(result);
                    } else if ("process_detail".equals(action)) {
                        int pid = msg.optInt("inspectPid", 0);
                        populateProcessDetailInspect(result, pid);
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
        JSONArray perCore = new JSONArray();
        m.put("cpu", twoDecimals(sampleCpuPercent(detail ? perCore : null)));
        if (detail && perCore.length() > 0) {
            m.put("cpuPerCore", perCore);
        }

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

        // Battery & thermal sensors
        JSONObject temps = new JSONObject();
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
                    temps.put("battery", twoDecimals(tempTenths / 10.0));
                }
            }
        } catch (Exception ignored) {
        }

        if (isRootTelemetryEnabled()) {
            collectRootThermalsAndGpu(m, temps, detail);
        }
        if (temps.length() > 0) {
            m.put("temperatures", temps);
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

    private boolean isRootTelemetryEnabled() {
        return AndroidRootManager.getInstance().isActive(context);
    }

    private double sampleCpuPercent(JSONArray perCoreOut) {
        String procStat = readProcStatDirect();
        if ((procStat == null || procStat.isEmpty()) && isRootTelemetryEnabled()) {
            AndroidRootManager.ExecResult res = AndroidRootManager.getInstance().exec("head -n 33 /proc/stat", 2000);
            if (res.ok()) procStat = res.stdout;
        }
        if (procStat == null || procStat.isEmpty()) return 0.0;
        double totalPct = 0.0;
        for (String line : procStat.split("\n")) {
            if (line.startsWith("cpu ")) {
                long[] parsed = parseProcStatCpuLine(line);
                if (parsed != null) {
                    long total = parsed[0];
                    long busy = parsed[1];
                    if (lastCpuTotal >= 0 && total > lastCpuTotal && busy >= lastCpuBusy) {
                        totalPct = clampPercent(((busy - lastCpuBusy) * 100.0) / (total - lastCpuTotal));
                    }
                    lastCpuTotal = total;
                    lastCpuBusy = busy;
                }
            } else if (perCoreOut != null && line.startsWith("cpu") && line.length() > 3 && Character.isDigit(line.charAt(3))) {
                int space = line.indexOf(' ');
                if (space > 3) {
                    try {
                        int coreIdx = Integer.parseInt(line.substring(3, space));
                        long[] parsed = parseProcStatAnyCpuLine(line);
                        if (parsed != null) {
                            long[] prev = lastCoreCpu.get(coreIdx);
                            double corePct = 0.0;
                            if (prev != null && parsed[0] > prev[0] && parsed[1] >= prev[1]) {
                                corePct = clampPercent(((parsed[1] - prev[1]) * 100.0) / (parsed[0] - prev[0]));
                            }
                            lastCoreCpu.put(coreIdx, parsed);
                            try { perCoreOut.put(twoDecimals(corePct)); } catch (Exception ignored) {}
                        }
                    } catch (NumberFormatException ignored) {}
                }
            }
        }
        return totalPct;
    }

    private static String readProcStatDirect() {
        try (BufferedReader br = new BufferedReader(new FileReader("/proc/stat"))) {
            StringBuilder sb = new StringBuilder();
            String line;
            int count = 0;
            while ((line = br.readLine()) != null && count < 33) {
                if (sb.length() > 0) sb.append('\n');
                sb.append(line);
                count++;
            }
            return sb.toString();
        } catch (Exception ignored) {
            return null;
        }
    }

    private void collectRootThermalsAndGpu(JSONObject metrics, JSONObject temps, boolean detail) {
        try {
            if (!thermalZonesProbed) {
                discoverRootThermalZones();
            }
            Map<String, String> zones = cachedThermalZones;
            StringBuilder cmd = new StringBuilder();
            if (zones != null && !zones.isEmpty()) {
                for (Map.Entry<String, String> e : zones.entrySet()) {
                    String path = e.getKey();
                    String type = e.getValue();
                    cmd.append("read v < ").append(AndroidRootManager.shellQuote(path + "/temp"))
                        .append(" 2>/dev/null && printf 'T:%s=%s\\n' ")
                        .append(AndroidRootManager.shellQuote(type)).append(" \"$v\"; ");
                }
            }
            cmd.append("if [ -r /sys/class/kgsl/kgsl-3d0/gpu_busy_percentage ]; then ")
                .append("read g < /sys/class/kgsl/kgsl-3d0/gpu_busy_percentage 2>/dev/null && printf 'G:Adreno=%s\\n' \"$g\"; ")
                .append("elif [ -r /sys/class/misc/mali0/device/utilization ]; then ")
                .append("read g < /sys/class/misc/mali0/device/utilization 2>/dev/null && printf 'G:Mali=%s\\n' \"$g\"; ")
                .append("fi");
            AndroidRootManager.ExecResult res = AndroidRootManager.getInstance().exec(cmd.toString(), 2500);
            if (!res.ok() || res.stdout.isEmpty()) return;
            Map<String, Double> parsedTemps = parseRootThermalLines(res.stdout);
            for (Map.Entry<String, Double> e : parsedTemps.entrySet()) {
                if (!temps.has(e.getKey())) temps.put(e.getKey(), twoDecimals(e.getValue()));
            }
            double[] gpu = parseRootGpuLine(res.stdout);
            if (gpu != null) {
                String gpuName = cachedGpuName != null ? cachedGpuName : (gpu[1] == 1.0 ? "Qualcomm Adreno" : "ARM Mali");
                cachedGpuName = gpuName;
                JSONArray gpus = new JSONArray();
                gpus.put(new JSONObject()
                    .put("id", "gpu0")
                    .put("name", gpuName)
                    .put("usagePct", twoDecimals(clampPercent(gpu[0]))));
                metrics.put("gpus", gpus);
            }
        } catch (Exception ignored) {
        }
    }

    private void discoverRootThermalZones() {
        thermalZonesProbed = true;
        // Pure-shell scan (zero cat subprocess forks) to find representative CPU/GPU/SoC/skin/battery zones once.
        String discoverCmd = "for z in /sys/class/thermal/thermal_zone*; do "
            + "read t < \"$z/type\" 2>/dev/null || continue; "
            + "[ -r \"$z/temp\" ] && printf 'Z:%s=%s\\n' \"$z\" \"$t\"; "
            + "done";
        AndroidRootManager.ExecResult res = AndroidRootManager.getInstance().exec(discoverCmd, 4000);
        if (!res.ok() || res.stdout.isEmpty()) return;
        Map<String, String> selected = new LinkedHashMap<>();
        int cpuCount = 0;
        int gpuCount = 0;
        int socCount = 0;
        int batCount = 0;
        for (String raw : res.stdout.split("\n")) {
            String line = raw.trim();
            if (!line.startsWith("Z:")) continue;
            int eq = line.indexOf('=');
            if (eq <= 2 || eq + 1 >= line.length()) continue;
            String path = line.substring(2, eq).trim();
            String type = line.substring(eq + 1).trim();
            String lower = type.toLowerCase(Locale.ROOT);
            if (lower.contains("cpu") || lower.contains("tsens") || lower.contains("big") || lower.contains("little")) {
                if (cpuCount < 3) {
                    selected.put(path, type);
                    cpuCount++;
                }
            } else if (lower.contains("gpu")) {
                if (gpuCount < 2) {
                    selected.put(path, type);
                    gpuCount++;
                }
            } else if (lower.contains("soc") || lower.contains("skin") || lower.contains("quiet") || lower.contains("xo-therm")) {
                if (socCount < 2) {
                    selected.put(path, type);
                    socCount++;
                }
            } else if (lower.contains("battery") || lower.contains("bms")) {
                if (batCount < 1) {
                    selected.put(path, type);
                    batCount++;
                }
            }
            if (selected.size() >= 8) break;
        }
        cachedThermalZones = selected;
    }

    private void populateProcessesInspect(JSONObject result) throws Exception {
        if (!isRootTelemetryEnabled()) {
            result.put("processes", collectSelfProcessSummary());
            return;
        }
        long totalMem = getTotalMemoryBytes();
        AndroidRootManager.ExecResult res = AndroidRootManager.getInstance().exec(
            "ps -A -o PID,PPID,USER,RSS,PCPU,S,NAME,ARGS 2>/dev/null || ps -A -o PID,PPID,USER,RSS,S,NAME,ARGS 2>/dev/null",
            4000
        );
        if (!res.ok() || res.stdout.trim().isEmpty()) {
            result.put("processes", collectSelfProcessSummary());
            return;
        }
        List<JSONObject> rows = parseAndroidRootPsOutput(res.stdout, totalMem);
        if (rows.isEmpty()) {
            result.put("processes", collectSelfProcessSummary());
            return;
        }
        int totalCount = rows.size();
        int limit = Math.min(250, rows.size());
        JSONArray procs = new JSONArray();
        JSONObject icons = new JSONObject();
        int iconBudget = 0;
        for (int i = 0; i < limit; i++) {
            JSONObject row = rows.get(i);
            String pkgCandidate = row.optString("name", "");
            if (iconBudget < 72 && looksLikePackageName(pkgCandidate)) {
                String iconKey = "pkg:" + pkgCandidate;
                if (!icons.has(iconKey)) {
                    String dataUri = resolveAndroidAppIcon(pkgCandidate);
                    if (dataUri != null && !dataUri.isEmpty()) {
                        icons.put(iconKey, dataUri);
                        iconBudget++;
                    }
                }
                if (icons.has(iconKey)) {
                    row.put("iconKey", iconKey);
                }
            }
            procs.put(row);
        }
        result.put("processes", procs);
        result.put("totalCount", totalCount);
        if (icons.length() > 0) result.put("icons", icons);
    }

    private void populateProcessDetailInspect(JSONObject result, int pid) throws Exception {
        if (pid <= 0) {
            result.put("error", "invalid pid");
            return;
        }
        if (!isRootTelemetryEnabled()) {
            result.put("error", "process_detail requires root on Android");
            return;
        }
        long totalMem = getTotalMemoryBytes();
        AndroidRootManager.ExecResult psRes = AndroidRootManager.getInstance().exec(
            "ps -A -o PID,PPID,USER,RSS,PCPU,S,NAME,ARGS 2>/dev/null",
            3000
        );
        List<JSONObject> all = psRes.ok() ? parseAndroidRootPsOutput(psRes.stdout, totalMem) : Collections.emptyList();
        JSONObject target = null;
        Map<Integer, JSONObject> byPid = new HashMap<>();
        for (JSONObject row : all) {
            int p = row.optInt("pid", 0);
            byPid.put(p, row);
            if (p == pid) target = row;
        }
        if (target == null) {
            result.put("error", "process " + pid + " not found");
            return;
        }
        JSONObject icons = new JSONObject();
        attachIconIfPackage(target, icons);

        AndroidRootManager.ExecResult detailRes = AndroidRootManager.getInstance().exec(
            "printf 'CMD='; tr '\\0' ' ' < /proc/" + pid + "/cmdline 2>/dev/null; echo ''; "
                + "printf 'CWD='; readlink /proc/" + pid + "/cwd 2>/dev/null; echo ''; "
                + "printf 'FDS='; ls /proc/" + pid + "/fd 2>/dev/null | wc -l; "
                + "grep -E '^(Threads|VmSize):' /proc/" + pid + "/status 2>/dev/null || true",
            2500
        );
        String cmdFull = target.optString("command", "");
        String cwd = "";
        int openFds = 0;
        long memVms = 0L;
        if (detailRes.ok()) {
            for (String line : detailRes.stdout.split("\n")) {
                if (line.startsWith("CMD=")) {
                    String v = line.substring(4).trim();
                    if (!v.isEmpty()) cmdFull = v;
                } else if (line.startsWith("CWD=")) {
                    cwd = line.substring(4).trim();
                } else if (line.startsWith("FDS=")) {
                    try { openFds = Integer.parseInt(line.substring(4).trim()); } catch (NumberFormatException ignored) {}
                } else if (line.startsWith("Threads:")) {
                    try { target.put("threads", Integer.parseInt(line.substring(8).trim())); } catch (NumberFormatException ignored) {}
                } else if (line.startsWith("VmSize:")) {
                    String num = line.substring(7).replaceAll("[^0-9]", "");
                    if (!num.isEmpty()) {
                        try { memVms = Long.parseLong(num) * 1024L; } catch (NumberFormatException ignored) {}
                    }
                }
            }
        }
        JSONObject detail = new JSONObject()
            .put("process", target)
            .put("commandFull", cmdFull);
        if (!cwd.isEmpty()) detail.put("cwd", cwd);
        if (memVms > 0) detail.put("memVms", memVms);
        if (openFds > 0) detail.put("openFds", openFds);
        int ppid = target.optInt("ppid", 0);
        if (ppid > 0 && ppid != pid && byPid.containsKey(ppid)) {
            JSONObject parent = byPid.get(ppid);
            attachIconIfPackage(parent, icons);
            detail.put("parent", parent);
        }
        JSONArray children = new JSONArray();
        for (JSONObject row : all) {
            if (row.optInt("ppid", 0) == pid && row.optInt("pid", 0) != pid) {
                attachIconIfPackage(row, icons);
                children.put(row);
                if (children.length() >= 128) break;
            }
        }
        if (children.length() > 0) detail.put("children", children);
        result.put("processDetail", detail);
        if (icons.length() > 0) result.put("icons", icons);
    }

    private void attachIconIfPackage(JSONObject row, JSONObject icons) {
        if (row == null) return;
        String pkg = row.optString("name", "");
        if (!looksLikePackageName(pkg)) return;
        String key = "pkg:" + pkg;
        try {
            if (!icons.has(key)) {
                String dataUri = resolveAndroidAppIcon(pkg);
                if (dataUri != null && !dataUri.isEmpty()) icons.put(key, dataUri);
            }
            if (icons.has(key)) row.put("iconKey", key);
        } catch (Exception ignored) {}
    }

    private String resolveAndroidAppIcon(String packageName) {
        synchronized (appIconCache) {
            if (appIconCache.containsKey(packageName)) return appIconCache.get(packageName);
        }
        String result = "";
        try {
            PackageManager pm = context.getPackageManager();
            ApplicationInfo info = pm.getApplicationInfo(packageName, 0);
            Drawable drawable = pm.getApplicationIcon(info);
            Bitmap bmp = Bitmap.createBitmap(32, 32, Bitmap.Config.ARGB_8888);
            try {
                Canvas canvas = new Canvas(bmp);
                drawable.setBounds(0, 0, 32, 32);
                drawable.draw(canvas);
                ByteArrayOutputStream out = new ByteArrayOutputStream();
                if (bmp.compress(Bitmap.CompressFormat.PNG, 90, out)) {
                    byte[] png = out.toByteArray();
                    if (png.length > 0 && png.length <= 24 * 1024) {
                        result = "data:image/png;base64," + Base64.encodeToString(png, Base64.NO_WRAP);
                    }
                }
            } finally {
                bmp.recycle();
            }
        } catch (Throwable ignored) {
        }
        synchronized (appIconCache) {
            appIconCache.put(packageName, result);
        }
        return result;
    }

    private long getTotalMemoryBytes() {
        ActivityManager am = (ActivityManager) context.getSystemService(Context.ACTIVITY_SERVICE);
        if (am == null) return 0L;
        ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
        am.getMemoryInfo(mi);
        return Math.max(0L, mi.totalMem);
    }

    static boolean looksLikePackageName(String name) {
        if (name == null || name.length() < 4 || name.indexOf('.') <= 0) return false;
        if (name.startsWith("[") || name.contains("/") || name.contains(":")) return false;
        return Character.isLetter(name.charAt(0));
    }

    static Map<String, Double> parseRootThermalLines(String stdout) {
        Map<String, Double> out = new LinkedHashMap<>();
        if (stdout == null) return out;
        for (String line : stdout.split("\n")) {
            if (!line.startsWith("T:")) continue;
            int eq = line.indexOf('=');
            if (eq <= 2 || eq + 1 >= line.length()) continue;
            String rawType = line.substring(2, eq).trim().toLowerCase(Locale.US);
            String rawTemp = line.substring(eq + 1).trim();
            if (rawType.isEmpty() || rawTemp.isEmpty()) continue;
            try {
                double val = Double.parseDouble(rawTemp);
                if (val > 1000.0) val /= 1000.0;
                else if (val > 200.0) val /= 10.0;
                if (val <= 5.0 || val >= 130.0) continue;
                String key;
                if (rawType.contains("cpu") || rawType.contains("tsens") || rawType.contains("cluster")) key = "cpu";
                else if (rawType.contains("gpu") || rawType.contains("gpuss")) key = "gpu";
                else if (rawType.contains("batt")) key = "battery";
                else if (rawType.contains("soc") || rawType.contains("ap")) key = "soc";
                else continue;
                Double prev = out.get(key);
                if (prev == null || val > prev) out.put(key, val);
            } catch (NumberFormatException ignored) {}
        }
        return out;
    }

    static double[] parseRootGpuLine(String stdout) {
        if (stdout == null) return null;
        for (String line : stdout.split("\n")) {
            if (!line.startsWith("G:")) continue;
            int eq = line.indexOf('=');
            if (eq <= 2 || eq + 1 >= line.length()) continue;
            String kind = line.substring(2, eq).trim();
            String valStr = line.substring(eq + 1).replace("%", "").trim();
            try {
                double pct = Double.parseDouble(valStr);
                return new double[]{pct, "Adreno".equalsIgnoreCase(kind) ? 1.0 : 2.0};
            } catch (NumberFormatException ignored) {}
        }
        return null;
    }

    static List<JSONObject> parseAndroidRootPsOutput(String stdout, long totalMemBytes) {
        List<JSONObject> rows = new ArrayList<>();
        if (stdout == null || stdout.trim().isEmpty()) return rows;
        String[] lines = stdout.split("\n");
        boolean hasPcpu = false;
        int startIdx = 0;
        if (lines.length > 0 && lines[0].toUpperCase(Locale.US).contains("PID")) {
            hasPcpu = lines[0].toUpperCase(Locale.US).contains("CPU");
            startIdx = 1;
        }
        for (int i = startIdx; i < lines.length; i++) {
            String line = lines[i].trim();
            if (line.isEmpty()) continue;
            String[] cols = line.split("\\s+", hasPcpu ? 8 : 7);
            if (cols.length < (hasPcpu ? 7 : 6)) continue;
            try {
                int pid = Integer.parseInt(cols[0]);
                int ppid = Integer.parseInt(cols[1]);
                if (pid <= 0) continue;
                String user = cols[2];
                long rssKb = Long.parseLong(cols[3]);
                long rssBytes = Math.max(0L, rssKb) * 1024L;
                double cpuPct = 0.0;
                String stateRaw;
                String name;
                String args;
                if (hasPcpu) {
                    cpuPct = Double.parseDouble(cols[4]);
                    stateRaw = cols[5];
                    name = cols[6];
                    args = cols.length >= 8 ? cols[7] : name;
                } else {
                    stateRaw = cols[4];
                    name = cols[5];
                    args = cols.length >= 7 ? cols[6] : name;
                }
                // Toybox ps often truncates NAME to 15 chars while ARGS holds the full Android package name.
                String firstArg = args.trim().split("\\s+", 2)[0];
                if (looksLikePackageName(firstArg)) {
                    name = firstArg;
                }
                double memPct = totalMemBytes > 0 ? twoDecimals(clampPercent((rssBytes * 100.0) / totalMemBytes)) : 0.0;
                String cmdPreview = args.length() > 200 ? args.substring(0, 200) + "…" : args;
                JSONObject row = new JSONObject()
                    .put("pid", pid)
                    .put("ppid", ppid)
                    .put("name", name)
                    .put("user", user)
                    .put("state", mapProcState(stateRaw))
                    .put("cpuPct", twoDecimals(clampPercent(cpuPct)))
                    .put("memBytes", rssBytes)
                    .put("memPct", memPct)
                    .put("command", cmdPreview);
                rows.add(row);
            } catch (Exception ignored) {
            }
        }
        Collections.sort(rows, (a, b) -> {
            int c = Double.compare(b.optDouble("cpuPct", 0), a.optDouble("cpuPct", 0));
            if (c != 0) return c;
            int m = Long.compare(b.optLong("memBytes", 0), a.optLong("memBytes", 0));
            if (m != 0) return m;
            return Integer.compare(a.optInt("pid", 0), b.optInt("pid", 0));
        });
        return rows;
    }

    private static String mapProcState(String raw) {
        if (raw == null || raw.isEmpty()) return "";
        switch (Character.toUpperCase(raw.charAt(0))) {
            case 'R': return "Running";
            case 'S': case 'I': return "Sleeping";
            case 'D': return "Disk";
            case 'T': return "Stopped";
            case 'Z': return "Zombie";
            default: return raw;
        }
    }

    static long[] parseProcStatAnyCpuLine(String line) {
        if (line == null || !line.startsWith("cpu")) return null;
        String[] parts = line.trim().split("\\s+");
        if (parts.length < 5) return null;
        long total = 0L;
        long idle = 0L;
        for (int i = 1; i < parts.length; i++) {
            long v = Long.parseLong(parts[i]);
            total += v;
            if (i == 4 || i == 5) idle += v;
        }
        return new long[]{total, Math.max(0L, total - idle)};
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
