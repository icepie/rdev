package dev.icepie.rdev;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.media.projection.MediaProjection;
import android.media.projection.MediaProjectionManager;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.os.IBinder;
import android.os.PowerManager;
import android.provider.Settings;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONObject;
import org.autojs.autojs6.BuildConfig;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.security.SecureRandom;
import java.util.HashMap;
import java.util.Map;
import java.util.UUID;

public class RDevAgentService extends Service {
    public static final String ACTION_CONNECT = "dev.icepie.rdev.CONNECT";
    public static final String ACTION_START_CAPTURE = "dev.icepie.rdev.START_CAPTURE";
    public static final String EXTRA_RESULT_CODE = "resultCode";
    public static final String EXTRA_RESULT_DATA = "resultData";
    private static final String TAG = "RDevAgent";
    private static final int NOTIFICATION_ID = 1701;
    private static final String CHANNEL_ID = "rdev-agent";

    private static volatile RootDaemonClient activeRootDaemon;

    static RootDaemonClient getActiveRootDaemon() {
        return activeRootDaemon;
    }

    private ScreenCapturePipeline capture;
    private RootDaemonClient rootDaemon;
    private RDevControlConnection client;
    private RDevGpuTunnel tunnel;
    private RDevAirhandTunnel airhandTunnel;
    private AndroidTerminalManager terminalManager;
    private AndroidFileManager fileManager;
    private volatile String advertisedUpdateServerUrl = "";
    private volatile boolean advertisedServerUpdateOnly;
    private PowerManager.WakeLock wakeLock;
    private WifiManager.WifiLock wifiLock;
    private ConnectivityManager.NetworkCallback networkCallback;
    private volatile Network activeNetwork;
    private volatile int networkGeneration;
    private String instanceId;
    private String deviceIdentity;
    private String reconnectProof;
    private boolean identityReady;
    private String identityServer;
    private String identityClientId;
    private String connectionPassword;
    private volatile boolean stopping;
    private volatile boolean videoDemandActive;
    private int reconnectDelayMs = 1000;
    private volatile int reconnectGeneration;
    private final Map<String, Socket> forwards = new HashMap<>();
    private int captureStopGeneration;
    private AndroidTelemetryCollector telemetryCollector;
    private final SecureRandom reconnectRandom = new SecureRandom();

    @Override public void onCreate() {
        super.onCreate();
        startForeground(NOTIFICATION_ID, notification("RDev Android 正在运行"));
        instanceId = UUID.randomUUID().toString();
        loadIdentity(getSharedPreferences("rdev", MODE_PRIVATE));

        terminalManager = new AndroidTerminalManager(this);
        telemetryCollector = new AndroidTelemetryCollector(this, this::sendText);
        rootDaemon = new RootDaemonClient(this);
        activeRootDaemon = rootDaemon;
        acquireKeepAliveLocks();
        registerNetworkCallback();
        AndroidVideoHub.setDemandListener(this::handleVideoDemandChanged);
        bootstrapRootEnhancements();
    }

    private void bootstrapRootEnhancements() {
        new Thread(() -> {
            if (!AndroidRootManager.getInstance().isActive(this)) return;
            AndroidRootManager.getInstance().applyAutoGrants(this);
            if (capture == null) {
                AndroidVideoHub.setScreenshotProvider(RootDaemonClient::captureRootScreenshot);
            }
            RootDaemonClient daemon = rootDaemon;
            if (daemon != null) {
                boolean ok = daemon.ensureStarted();
                Log.i(TAG, "root bootstrap complete daemonConnected=" + ok);
                if (ok && videoDemandActive && capture == null) {
                    startCaptureIfNeeded();
                }
            }
        }, "rdev-root-bootstrap").start();
    }
    private void loadIdentity(SharedPreferences prefs) {
        identityServer = prefs.getString("server", "");
        identityClientId = prefs.getString("id", "android");
        connectionPassword = prefs.getString("password", "");
        SharedPreferences identityPrefs = getSharedPreferences("rdev_identity", MODE_PRIVATE);
        String identityScope = identityServer + "\u0000" + identityClientId;
        String identityKey = "identity_" + UUID.nameUUIDFromBytes(identityScope.getBytes(java.nio.charset.StandardCharsets.UTF_8)).toString().replace("-", "");
        deviceIdentity = identityPrefs.getString(identityKey, null);
        reconnectProof = identityPrefs.getString(identityKey + "_proof", null);
        if (deviceIdentity == null && reconnectProof == null) {
            deviceIdentity = randomIdentityHex();
            reconnectProof = randomIdentityHex();
        }
        // commit() also retries a failed write retained in SharedPreferences memory.
        identityReady = validIdentityHex(deviceIdentity) && validIdentityHex(reconnectProof)
            && identityPrefs.edit().putString(identityKey, deviceIdentity).putString(identityKey + "_proof", reconnectProof).commit();
        if (!identityReady) Log.e(TAG, "Device identity unavailable; refusing enrollment until durable credentials can be restored");
    }
    private static boolean validIdentityHex(String value) {
        return value != null && value.matches("[0-9a-f]{64}");
    }
    private String randomIdentityHex() {
        byte[] bytes = new byte[32];
        reconnectRandom.nextBytes(bytes);
        StringBuilder out = new StringBuilder(64);
        for (byte value : bytes) out.append(String.format(java.util.Locale.US, "%02x", value & 0xff));
        return out.toString();
    }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        if (!identityReady) {
            stopSelf();
            return START_NOT_STICKY;
        }
        stopping = false;
        if (intent != null && ACTION_CONNECT.equals(intent.getAction())) {
            reconnectNow();
        } else if (client == null) {
            startWebSocket();
        }
        if (intent != null && ACTION_START_CAPTURE.equals(intent.getAction())) {
            startCapture(intent.getIntExtra(EXTRA_RESULT_CODE, 0), intent.getParcelableExtra(EXTRA_RESULT_DATA));
        }
        return START_STICKY;
    }

    @Override public void onDestroy() {
        stopping = true;
        if (telemetryCollector != null) {
            telemetryCollector.stop();
        }
        AndroidVideoHub.setDemandListener(null);
        AndroidVideoHub.setScreenshotProvider(null);
        if (capture != null) {
            capture.releaseProjection();
            capture = null;
        }
        if (rootDaemon != null) {
            rootDaemon.stop();
            if (activeRootDaemon == rootDaemon) activeRootDaemon = null;
            rootDaemon = null;
        }
        if (client != null) {
            client.close();
            client = null;
        }
        if (tunnel != null) {
            tunnel.close();
            tunnel = null;
        }
        if (airhandTunnel != null) {
            airhandTunnel.close();
            airhandTunnel = null;
        }
        if (terminalManager != null) terminalManager.closeAll();
        if (fileManager != null) fileManager.closeAll();
        closeAllForwards();
        unregisterNetworkCallback();
        releaseKeepAliveLocks();
        super.onDestroy();
    }

    @Override public IBinder onBind(Intent intent) { return null; }

    private void acquireKeepAliveLocks() {
        try {
            PowerManager powerManager = (PowerManager) getSystemService(Context.POWER_SERVICE);
            if (powerManager != null && wakeLock == null) {
                wakeLock = powerManager.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "RDev:agent");
                wakeLock.setReferenceCounted(false);
                wakeLock.acquire();
                Log.i(TAG, "wake lock acquired");
            }
        } catch (Throwable t) {
            Log.w(TAG, "acquire wake lock failed", t);
        }
        try {
            WifiManager wifiManager = (WifiManager) getApplicationContext().getSystemService(Context.WIFI_SERVICE);
            if (wifiManager != null && wifiLock == null) {
                int mode = Build.VERSION.SDK_INT >= 12 ? WifiManager.WIFI_MODE_FULL_HIGH_PERF : WifiManager.WIFI_MODE_FULL;
                wifiLock = wifiManager.createWifiLock(mode, "RDev:agent");
                wifiLock.setReferenceCounted(false);
                wifiLock.acquire();
                Log.i(TAG, "wifi lock acquired");
            }
        } catch (Throwable t) {
            Log.w(TAG, "acquire wifi lock failed", t);
        }
    }

    private void releaseKeepAliveLocks() {
        try {
            if (wakeLock != null && wakeLock.isHeld()) wakeLock.release();
        } catch (Throwable ignored) {}
        wakeLock = null;
        try {
            if (wifiLock != null && wifiLock.isHeld()) wifiLock.release();
        } catch (Throwable ignored) {}
        wifiLock = null;
    }

    private void registerNetworkCallback() {
        try {
            ConnectivityManager manager = (ConnectivityManager) getSystemService(Context.CONNECTIVITY_SERVICE);
            if (Build.VERSION.SDK_INT < 24 || manager == null || networkCallback != null) return;
            activeNetwork = manager.getActiveNetwork();
            networkCallback = new ConnectivityManager.NetworkCallback() {
                @Override public void onAvailable(Network network) {
                    Network previous = activeNetwork;
                    activeNetwork = network;
                    if (network.equals(previous)) {
                        Log.i(TAG, "network available");
                        return;
                    }
                    if (client == null) {
                        Log.i(TAG, "network available");
                        return;
                    }
                    Log.i(TAG, "network changed, scheduling reconnect");
                    scheduleNetworkReconnect();
                }
                @Override public void onLost(Network network) {
                    if (network.equals(activeNetwork)) activeNetwork = null;
                    Log.i(TAG, "network lost");
                }
            };
            manager.registerDefaultNetworkCallback(networkCallback);
        } catch (Throwable t) {
            Log.w(TAG, "register network callback failed", t);
        }
    }

    private void unregisterNetworkCallback() {
        try {
            ConnectivityManager manager = (ConnectivityManager) getSystemService(Context.CONNECTIVITY_SERVICE);
            if (manager != null && networkCallback != null) manager.unregisterNetworkCallback(networkCallback);
        } catch (Throwable ignored) {}
        networkCallback = null;
        activeNetwork = null;
    }
    private void scheduleNetworkReconnect() {
        final int generation = ++networkGeneration;
        new Thread(() -> {
            try { Thread.sleep(1000); } catch (InterruptedException e) { Thread.currentThread().interrupt(); }
            if (!stopping && generation == networkGeneration) reconnectNow();
        }, "rdev-agent-network").start();
    }


    private void reconnectNow() {
        if (stopping) return;
        networkGeneration++;
        reconnectGeneration++;
        reconnectDelayMs = 1000;
        if (client != null) client.close();
        if (tunnel != null) {
            tunnel.close();
            tunnel = null;
        }
        if (airhandTunnel != null) {
            airhandTunnel.close();
            airhandTunnel = null;
        }
        closeAllForwards();
        startWebSocket();
    }

    private synchronized void startWebSocket() {
        if (stopping) return;
        final int generation = ++reconnectGeneration;
        if (client != null) client.close();
        if (fileManager != null) fileManager.closeAll();
        final AndroidFileManager files = new AndroidFileManager(this);
        fileManager = files;
        SharedPreferences prefs = getSharedPreferences("rdev", MODE_PRIVATE);
        if (!java.util.Objects.equals(identityServer, prefs.getString("server", "")) || !java.util.Objects.equals(identityClientId, prefs.getString("id", "android")) || !identityReady) {
            if (tunnel != null) { tunnel.close(); tunnel = null; }
            if (airhandTunnel != null) { airhandTunnel.close(); airhandTunnel = null; }
            loadIdentity(prefs);
        }
        if (!identityReady) return;
        connectionPassword = prefs.getString("password", "");
        String server = identityServer;
        if (server == null || server.trim().length() == 0) {
            Log.w(TAG, "server is empty; open app or rdev:// link to configure");
            scheduleReconnect();
            return;
        }
        String endpoint = selectControlEndpoint(server);
        client = newControlConnection(endpoint, new RDevControlConnection.Listener() {
            @Override public void onOpen() {
                if (stopping || generation != reconnectGeneration) return;
                reconnectDelayMs = 1000;
                sendRegister();
            }
            @Override public void onText(String text) { if (!stopping && generation == reconnectGeneration) handleText(text, files); }
            @Override public void onBinary(byte[] data) { if (!stopping && generation == reconnectGeneration) handleBinary(data, files); }
            @Override public void onClosed(Exception error) {
                Log.i(TAG, "connection closed error=" + error);
                if (telemetryCollector != null) telemetryCollector.stop();
                files.closeAll();
                closeAllForwards();
                if (!stopping && generation == reconnectGeneration) scheduleReconnect();
            }
        });
        client.connect();
    }

    private RDevControlConnection newControlConnection(String endpoint, RDevControlConnection.Listener listener) {
        String lower = endpoint == null ? "" : endpoint.trim().toLowerCase();
        if (lower.startsWith("kcp://") || lower.startsWith("udp://")) return new RDevKcpClient(endpoint, listener);
        if (lower.startsWith("tcp://") || !lower.contains("://")) return new RDevTcpClient(endpoint, listener);
        return new RDevWebSocketClient(endpoint, listener);
    }

    private String selectControlEndpoint(String server) {
        String firstWs = "";
        String firstSupported = "";
        for (String part : server.split(",")) {
            String endpoint = part.trim();
            if (endpoint.length() == 0) continue;
            String lower = endpoint.toLowerCase();
            if (lower.startsWith("tcp://") || lower.startsWith("kcp://") || lower.startsWith("udp://") || !lower.contains("://")) return endpoint;
            if (lower.startsWith("ws://") || lower.startsWith("wss://") || lower.startsWith("http://") || lower.startsWith("https://")) {
                if (firstWs.length() == 0) firstWs = endpoint;
            }
            if (firstSupported.length() == 0) firstSupported = endpoint;
        }
        if (firstSupported.length() > 0) return firstSupported;
        if (firstWs.length() > 0) return firstWs;
        return RDevWebSocketClient.deriveWsFromEndpoint(server.split(",")[0].trim());
    }

    private void scheduleReconnect() {
        final int generation = reconnectGeneration;
        final int delay = jitterDelayMs(reconnectDelayMs);
        reconnectDelayMs = Math.min(30000, reconnectDelayMs * 2);
        new Thread(() -> {
            try { Thread.sleep(delay); } catch (InterruptedException e) { Thread.currentThread().interrupt(); }
            if (!stopping && generation == reconnectGeneration) startWebSocket();
        }, "rdev-agent-reconnect").start();
    }

    private int jitterDelayMs(int baseMs) {
        int spread = Math.max(1, baseMs / 5);
        return baseMs - spread + reconnectRandom.nextInt(spread * 2 + 1);
    }

    private String resolveDisplayName(SharedPreferences prefs) {
        String name = prefs.getString("displayName", "");
        if (name != null && !name.trim().isEmpty()) return name.trim();
        try {
            name = Settings.Global.getString(getContentResolver(), "device_name");
            if (name != null && !name.trim().isEmpty()) return name.trim();
        } catch (SecurityException ignored) {
            // Some device policies restrict access to the system device name.
        }
        name = Build.MODEL;
        return name == null || name.trim().isEmpty() ? "Android" : name.trim();
    }

    private void sendRegister() {
        SharedPreferences prefs = getSharedPreferences("rdev", MODE_PRIVATE);
        try {
            boolean rootActive = AndroidRootManager.getInstance().isActive(this);
            boolean inputAvailable = RDevAccessibilityService.isActive()
                || (rootDaemon != null && rootDaemon.isConnected())
                || rootActive;
            JSONArray backends = new JSONArray();
            if (rootActive) backends.put("android-root-surfacecontrol");
            backends.put("android-mediaprojection").put("gpu-desktop-tunnel");
            JSONArray inputBackends = new JSONArray();
            if (rootActive) inputBackends.put("android-root");
            inputBackends.put("android-accessibility");
            JSONObject desktop = new JSONObject()
                .put("platform", "android")
                .put("displayServer", rootActive ? "root-surfacecontrol" : "mediaprojection")
                .put("agentVersion", 1)
                .put("supported", true)
                .put("viewOnly", !inputAvailable)
                .put("input", inputAvailable)
                .put("clipboard", true)
                .put("backends", backends)
                .put("inputBackends", inputBackends)
                .put("videoCodecs", new JSONArray().put("h264"))
                .put("encoderBackends", new JSONArray().put("mediacodec"));
            JSONObject msg = new JSONObject()
                .put("type", "register")
                .put("clientId", identityClientId)
                .put("displayName", resolveDisplayName(prefs))
                .put("clientOS", "android")
                .put("clientVersion", "android/" + BuildConfig.VERSION_NAME)
                .put("canSelfUpdate", AndroidRootUpdater.canSelfUpdate(this))
                .put("instanceId", instanceId)
                .put("deviceIdentity", deviceIdentity)
                .put("reconnectProof", reconnectProof)
                .put("password", connectionPassword)
                .put("desktop", desktop)
                .put("fileOperations", new JSONArray().put("create").put("mkdir").put("delete").put("rename").put("rename_directory").put("stat").put("copy"));
            client.sendText(msg.toString());
            Log.i(TAG, "register sent id=" + prefs.getString("id", "android") + " root=" + rootActive);
        } catch (Exception e) {
            Log.w(TAG, "register send failed", e);
        }
    }

    private void handleText(String text, AndroidFileManager files) {
        try {
            JSONObject msg = new JSONObject(text);
            String type = msg.optString("type", "");
            if ("register".equals(type)) {
                String registeredId = msg.optString("clientId", getSharedPreferences("rdev", MODE_PRIVATE).getString("id", "android"));
                advertisedUpdateServerUrl = msg.optString("updateServerUrl", "");
                advertisedServerUpdateOnly = msg.optBoolean("serverUpdateOnly", false);
                Log.i(TAG, "registered as " + registeredId);
                startTunnel(registeredId);
                if (telemetryCollector != null) telemetryCollector.start();
            } else if ("metrics_subscribe".equals(type)) {
                if (telemetryCollector != null) {
                    telemetryCollector.subscribe(msg.optInt("metricsIntervalMs", 0), msg.optBoolean("metricsDetail", false));
                }
            } else if ("host_inspect".equals(type)) {
                if (telemetryCollector != null) telemetryCollector.handleInspect(msg);
            } else if ("client_update".equals(type)) {
                final String reqId = msg.optString("requestId", "");
                String target = msg.optString("updateTarget", "");
                String srvUrl = msg.optString("updateServerUrl", "");
                if (srvUrl.trim().isEmpty()) srvUrl = advertisedUpdateServerUrl;
                if (srvUrl.trim().isEmpty()) srvUrl = deriveHttpBaseFromServerList(identityServer);
                boolean srvOnly = msg.optBoolean("serverUpdateOnly", false) || advertisedServerUpdateOnly;
                AndroidRootUpdater.handleRemoteUpdate(this, target, srvUrl, srvOnly, res -> {
                    try {
                        sendText(new JSONObject()
                            .put("type", "client_update_result")
                            .put("requestId", reqId)
                            .put("clientUpdateResult", res));
                    } catch (Exception ignored) {}
                });
            } else if ("desktop_start".equals(type)) {
                sendDesktopReady(msg.optString("sessionId", ""));
            } else if ("new_session".equals(type)) {
                if (terminalManager != null) terminalManager.handleNewSession(msg);
            } else if ("stdin_close".equals(type)) {
                if (terminalManager != null) terminalManager.handleStdinClose(msg.optString("sessionId", ""));
            } else if ("resize".equals(type)) {
                if (terminalManager != null) terminalManager.handleResize(msg.optString("sessionId", ""), msg.optInt("rows", 0), msg.optInt("cols", 0));
            } else if ("close".equals(type)) {
                String sessionId = msg.optString("sessionId", "");
                if (terminalManager != null) terminalManager.close(sessionId);
                String taskId = msg.optString("taskId", "");
                if (taskId.length() > 0) files.dispatch(taskId, () -> files.cancel(taskId));
            } else if ("tcp_connect".equals(type)) {
                handleTcpConnect(msg);
            } else if ("tcp_close".equals(type)) {
                handleTcpClose(msg);
            } else if ("file_list".equals(type)) {
                new Thread(() -> files.handleList(msg), "rdev-file-list").start();
            } else if ("file_upload_start".equals(type)) {
                files.dispatch(msg.optString("taskId", ""), () -> files.handleUploadStart(msg));
            } else if ("file_upload_end".equals(type)) {
                files.dispatch(msg.optString("taskId", ""), () -> files.handleUploadEnd(msg));
            } else if ("file_download_start".equals(type)) {
                files.handleDownloadStart(msg);
            } else if ("file_stat".equals(type)) {
                files.handleStat(msg);
            } else if ("file_create".equals(type)) {
                files.handleCreate(msg);
            } else if ("file_mkdir".equals(type)) {
                files.handleMkdir(msg);
            } else if ("file_delete".equals(type)) {
                files.handleDelete(msg);
            } else if ("file_rename".equals(type) || "file_move".equals(type)) {
                files.handleRename(msg);
            } else if ("file_copy".equals(type)) {
                files.handleCopy(msg);
            } else if ("file_transfer_cancel".equals(type)) {
                String taskId = msg.optString("taskId", "");
                files.dispatch(taskId, () -> files.cancel(taskId));
            } else {
                Log.d(TAG, "message type=" + type);
            }
        } catch (Exception e) {
            Log.w(TAG, "invalid websocket text: " + text, e);
        }
    }

    private void handleBinary(byte[] data, AndroidFileManager files) {
        try {
            RDevProtocol frame = RDevProtocol.decode(data);
            if (frame.type == RDevProtocol.BIN_DATA) {
                if (terminalManager != null) terminalManager.handleInput(frame.id, frame.payload);
            } else if (frame.type == RDevProtocol.BIN_TCP_DATA) {
                handleTcpData(frame.id, frame.payload);
            } else if (frame.type == RDevProtocol.BIN_FILE_UPLOAD_CHUNK) {
                files.dispatchUploadChunk(frame.id, frame.offset, frame.offsetPayload);
            } else if (frame.type == RDevProtocol.BIN_FILE_TRANSFER_CANCEL) {
                String taskId = frame.id;
                files.dispatch(taskId, () -> files.cancel(taskId));
            }
        } catch (Exception e) {
            Log.w(TAG, "invalid websocket binary", e);
        }
    }

    void sendText(JSONObject msg) {
        if (client == null) return;
        try {
            client.sendText(msg.toString());
        } catch (IOException e) {
            Log.w(TAG, "send text failed", e);
        }
    }

    void sendBinary(int type, String id, byte[] data, int len) {
        if (client == null) return;
        try {
            client.sendBinary(RDevProtocol.encode(type, id, data, len));
        } catch (Exception e) {
            Log.w(TAG, "send binary failed type=" + type + " id=" + id, e);
        }
    }

    boolean sendBinaryOffset(int type, String id, long offset, byte[] data) {
        return sendBinaryOffset(type, id, offset, data, data == null ? 0 : data.length);
    }

    boolean sendBinaryOffset(int type, String id, long offset, byte[] data, int len) {
        if (client == null) return false;
        try {
            client.sendBinary(RDevProtocol.encodeOffset(type, id, offset, data == null ? new byte[0] : data, len));
            return true;
        } catch (Exception e) {
            Log.w(TAG, "send binary offset failed type=" + type + " id=" + id, e);
            return false;
        }
    }

    // --- TCP port forwarding (frame path; the optional "tunnel" dial-back field is ignored) ---

    private void handleTcpConnect(JSONObject msg) {
        final String forwardId = msg.optString("forwardId", "");
        final String host = msg.optString("host", "");
        final int port = msg.optInt("port", 0);
        Log.i(TAG, "forward: connecting to " + host + ":" + port + " id=" + forwardId);
        new Thread(() -> connectForward(forwardId, host, port), "rdev-forward-dial").start();
    }

    private void connectForward(String forwardId, String host, int port) {
        Socket socket = new Socket();
        try {
            socket.connect(new InetSocketAddress(host, port), 10000);
            socket.setTcpNoDelay(true);
        } catch (Exception e) {
            try { socket.close(); } catch (IOException ignored) {}
            Log.w(TAG, "forward: connect to " + host + ":" + port + " failed id=" + forwardId, e);
            try {
                sendText(new JSONObject()
                    .put("type", "tcp_fail")
                    .put("forwardId", forwardId)
                    .put("error", String.valueOf(e)));
            } catch (Exception buildError) {
                Log.w(TAG, "tcp_fail build failed", buildError);
            }
            return;
        }
        Socket replaced;
        synchronized (forwards) {
            replaced = forwards.put(forwardId, socket);
        }
        if (replaced != null && replaced != socket) {
            try { replaced.close(); } catch (IOException ignored) {}
        }
        try {
            sendText(new JSONObject().put("type", "tcp_open").put("forwardId", forwardId));
        } catch (Exception e) {
            Log.w(TAG, "tcp_open build failed", e);
        }
        Log.i(TAG, "forward: connected to " + host + ":" + port + " id=" + forwardId);
        new Thread(() -> forwardReadLoop(forwardId, socket), "rdev-forward-read").start();
    }

    private void forwardReadLoop(String forwardId, Socket socket) {
        byte[] buffer = new byte[64 * 1024];
        try {
            InputStream in = socket.getInputStream();
            while (true) {
                int n = in.read(buffer);
                if (n < 0) break;
                if (n > 0) sendBinary(RDevProtocol.BIN_TCP_DATA, forwardId, buffer, n);
            }
        } catch (Exception e) {
            Log.d(TAG, "forward: read ended id=" + forwardId + " error=" + e);
        }
        boolean removed;
        synchronized (forwards) {
            removed = forwards.get(forwardId) == socket;
            if (removed) forwards.remove(forwardId);
        }
        try { socket.close(); } catch (IOException ignored) {}
        if (removed) {
            try {
                sendText(new JSONObject().put("type", "tcp_close").put("forwardId", forwardId));
            } catch (Exception e) {
                Log.w(TAG, "tcp_close build failed", e);
            }
        }
    }

    private void handleTcpData(String forwardId, byte[] payload) {
        if (payload == null || payload.length == 0) return;
        Socket socket;
        synchronized (forwards) {
            socket = forwards.get(forwardId);
        }
        if (socket == null) return;
        try {
            OutputStream out = socket.getOutputStream();
            out.write(payload);
            out.flush();
        } catch (Exception e) {
            Log.w(TAG, "forward: write failed id=" + forwardId, e);
        }
    }

    private void handleTcpClose(JSONObject msg) {
        String forwardId = msg.optString("forwardId", "");
        Socket socket;
        synchronized (forwards) {
            socket = forwards.remove(forwardId);
        }
        if (socket != null) {
            try { socket.close(); } catch (IOException ignored) {}
            Log.i(TAG, "forward: closed id=" + forwardId);
        }
    }

    private void closeAllForwards() {
        Map<String, Socket> drained;
        synchronized (forwards) {
            if (forwards.isEmpty()) return;
            drained = new HashMap<>(forwards);
            forwards.clear();
        }
        for (Socket socket : drained.values()) {
            try { socket.close(); } catch (IOException ignored) {}
        }
    }

    void sendExitCode(String sessionId, int code) {
        try {
            sendText(new JSONObject().put("type", "exit_code").put("sessionId", sessionId).put("exitCode", code));
        } catch (Exception e) {
            Log.w(TAG, "exit_code build failed", e);
        }
    }

    void sendError(String sessionId, String error) {
        try {
            sendText(new JSONObject().put("type", "error").put("sessionId", sessionId).put("error", error == null ? "unknown error" : error));
        } catch (Exception e) {
            Log.w(TAG, "error build failed", e);
        }
    }

    void sendClose(String sessionId) {
        try {
            sendText(new JSONObject().put("type", "close").put("sessionId", sessionId));
        } catch (Exception e) {
            Log.w(TAG, "close build failed", e);
        }
    }

    private void startTunnel(String registeredId) {
        if (tunnel != null) tunnel.close();
        if (airhandTunnel != null) airhandTunnel.close();
		tunnel = new RDevGpuTunnel(
			this,
			identityServer,
			registeredId,
			instanceId,
			deviceIdentity,
			reconnectProof,
			connectionPassword
		);
        tunnel.connect();
        airhandTunnel = new RDevAirhandTunnel(
            this,
            identityServer,
            registeredId,
            deviceIdentity,
            reconnectProof
        );
        airhandTunnel.connect();
    }

    private void handleVideoDemandChanged(boolean active) {
        videoDemandActive = active;
        if (active) {
            captureStopGeneration++;
            startCaptureIfNeeded();
            return;
        }
        scheduleCapturePause();
    }

    private static String deriveHttpBaseFromServerList(String serverList) {
        if (serverList == null) return "";
        String httpFallback = "";
        for (String part : serverList.split(",")) {
            String base = AndroidRootUpdater.normalizeHttpBase(part);
            if (base == null) continue;
            if (base.startsWith("https://")) return base;
            if (httpFallback.isEmpty()) httpFallback = base;
        }
        return httpFallback;
    }

    private synchronized void startCaptureIfNeeded() {
        if (capture != null) {
            if (!capture.isRunning()) {
                Log.i(TAG, "video viewer active, starting MediaProjection capture");
                capture.start();
            }
            return;
        }
        RootDaemonClient daemon = rootDaemon;
        if (daemon != null && AndroidRootManager.getInstance().isActive(this) && !daemon.hasCaptureFailed()) {
            if (!daemon.isCaptureActive()) {
                Log.i(TAG, "video viewer active, starting Root SurfaceControl capture (no MediaProjection prompt needed)");
                new Thread(() -> daemon.startScreenCapture(1080, 1920, 30, 4_000_000), "rdev-root-cap-start").start();
            }
            return;
        }
        Log.i(TAG, "video viewer active but neither MediaProjection nor Root capture is available");
    }

    private void scheduleCapturePause() {
        final int generation = ++captureStopGeneration;
        new Thread(() -> {
            try { Thread.sleep(3000); } catch (InterruptedException e) { Thread.currentThread().interrupt(); }
            if (stopping || videoDemandActive || generation != captureStopGeneration) return;
            ScreenCapturePipeline current = capture;
            if (current != null && current.isRunning()) {
                Log.i(TAG, "no video viewers, pausing MediaProjection capture");
                current.stop();
            }
            RootDaemonClient daemon = rootDaemon;
            if (daemon != null && daemon.isCaptureActive()) {
                Log.i(TAG, "no video viewers, pausing Root SurfaceControl capture");
                daemon.stopScreenCapture();
            }
        }, "rdev-capture-idle-stop").start();
    }

    private void sendDesktopReady(String sessionId) {
        if (client == null) return;
        try {
            RootDaemonClient daemon = rootDaemon;
            boolean rootCap = capture == null && daemon != null && daemon.isCaptureActive();
            int w = capture != null ? capture.width() : (rootCap ? daemon.captureWidth() : 0);
            int h = capture != null ? capture.height() : (rootCap ? daemon.captureHeight() : 0);
            JSONObject msg = new JSONObject()
                .put("type", "desktop_ready")
                .put("sessionId", sessionId)
                .put("width", w)
                .put("height", h)
                .put("format", "h264")
                .put("source", rootCap ? "android-root-surfacecontrol" : "android-mediaprojection");
            client.sendText(msg.toString());
        } catch (IOException e) {
            Log.w(TAG, "desktop_ready send failed", e);
        } catch (Exception e) {
            Log.w(TAG, "desktop_ready build failed", e);
        }
    }

    private void startCapture(int resultCode, Intent resultData) {
        SharedPreferences prefs = getSharedPreferences("rdev", MODE_PRIVATE);
        Log.i(TAG, "start capture server=" + prefs.getString("server", "") + " id=" + prefs.getString("id", ""));
        if (resultCode == 0 || resultData == null) {
            Log.w(TAG, "missing MediaProjection grant");
            return;
        }
        MediaProjectionManager manager = (MediaProjectionManager) getSystemService(Context.MEDIA_PROJECTION_SERVICE);
        MediaProjection projection = manager.getMediaProjection(resultCode, resultData);
        if (projection == null) {
            Log.w(TAG, "MediaProjection is null");
            return;
        }
        if (capture != null) capture.releaseProjection();
        capture = new ScreenCapturePipeline(this, projection);
        AndroidVideoHub.setScreenshotProvider(capture::screenshot);
        if (AndroidVideoHub.hasListeners()) {
            startCaptureIfNeeded();
        } else {
            Log.i(TAG, "MediaProjection grant stored; capture will start when viewer subscribes");
        }
    }

    private Notification notification(String text) {
        NotificationManager manager = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
        PendingIntent pendingIntent = PendingIntent.getActivity(
            this,
            0,
            new Intent(this, MainActivity.class).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP | Intent.FLAG_ACTIVITY_CLEAR_TOP),
            Build.VERSION.SDK_INT >= 23 ? PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE : PendingIntent.FLAG_UPDATE_CURRENT
        );
        if (Build.VERSION.SDK_INT >= 26) {
            NotificationChannel channel = new NotificationChannel(CHANNEL_ID, "RDev Agent", NotificationManager.IMPORTANCE_LOW);
            manager.createNotificationChannel(channel);
            return new Notification.Builder(this, CHANNEL_ID)
                .setContentTitle("RDev Android")
                .setContentText(text)
                .setSmallIcon(android.R.drawable.stat_sys_upload)
                .setContentIntent(pendingIntent)
                .setOngoing(true)
                .build();
        }
        return new Notification.Builder(this)
            .setContentTitle("RDev Android")
            .setContentText(text)
            .setSmallIcon(android.R.drawable.stat_sys_upload)
            .setContentIntent(pendingIntent)
            .setOngoing(true)
            .build();
    }
}
