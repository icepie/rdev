package dev.icepie.rdev;

import android.content.Context;
import android.util.Base64;
import android.util.Log;

import org.autojs.autojs6.BuildConfig;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Root-powered silent OTA self-updater for Android.
 * Downloads rdev-android-apk-debug.apk + detached Ed25519 .sig from the connected rdev-server
 * (strictly respecting serverUpdateOnly) or GitHub release, verifies the Ed25519 signature against
 * the embedded RDev release public key, and applies the update silently via `su -c "pm install -r -d"`.
 */
final class AndroidRootUpdater {
    private static final String TAG = "RDevRootUpdater";
    private static final String ASSET_NAME = "rdev-android-apk-debug.apk";
    private static final String UPDATE_PUBLIC_KEY_B64 = "Pa4+y7+NfEePgrARhyqEUxQleTgClgUpelbvcoi77Qk=";
    private static final String GITHUB_LATEST_API = "https://api.github.com/repos/icepie/rdev/releases/latest";
    private static final String GITHUB_DL_BASE = "https://github.com/icepie/rdev/releases/download/";
    private static final AtomicBoolean UPDATING = new AtomicBoolean(false);

    interface ResultSender {
        void send(JSONObject result);
    }

    static boolean canSelfUpdate(Context context) {
        return AndroidRootManager.getInstance().isActive(context) && !normalizeVersion(BuildConfig.VERSION_NAME).equals("dev");
    }

    static void handleRemoteUpdate(
            Context context,
            String targetVersion,
            String serverBaseUrl,
            boolean serverOnly,
            ResultSender sender) {
        String current = normalizeVersion(BuildConfig.VERSION_NAME);
        String currentLabel = "android/v" + current;
        if (!AndroidRootManager.getInstance().isActive(context)) {
            sendResult(sender, "unsupported", currentLabel, "", "Android APK requires root for silent self-update");
            return;
        }
        if ("dev".equals(current)) {
            sendResult(sender, "unsupported", "android/dev", "", "Development builds cannot self-update");
            return;
        }
        if (!UPDATING.compareAndSet(false, true)) {
            sendResult(sender, "updating", currentLabel, "", "Update already in progress");
            return;
        }
        new Thread(() -> {
            File tmpApk = null;
            try {
                String baseUrl = normalizeHttpBase(serverBaseUrl);
                String resolvedTag = resolveTag(targetVersion, baseUrl, serverOnly);
                String normLatest = normalizeVersion(resolvedTag);
                if ("dev".equals(normLatest) || normLatest.isEmpty()) {
                    throw new IOException("invalid release tag: " + resolvedTag);
                }
                String formattedTag = resolvedTag.startsWith("v") ? resolvedTag : ("v" + normLatest);
                if (!newerVersion(normLatest, current)) {
                    sendResult(sender, "up_to_date", currentLabel, formattedTag, "Already on latest version");
                    return;
                }

                byte[] apkBytes = downloadAsset(ASSET_NAME, formattedTag, baseUrl, serverOnly);
                byte[] sigBytes = downloadAsset(ASSET_NAME + ".sig", formattedTag, baseUrl, serverOnly);
                String sigB64 = new String(sigBytes, StandardCharsets.UTF_8).trim();
                if (!verifyApkSignature(apkBytes, sigB64)) {
                    throw new IOException("Ed25519 signature verification failed for " + ASSET_NAME);
                }

                File cacheDir = new File(context.getCacheDir(), "ota");
                if (!cacheDir.exists()) cacheDir.mkdirs();
                tmpApk = new File(cacheDir, "rdev-" + formattedTag + ".apk");
                try (FileOutputStream fos = new FileOutputStream(tmpApk)) {
                    fos.write(apkBytes);
                }
                // Notify dashboard BEFORE pm install kills the current app process.
                sendResult(sender, "updating", currentLabel, formattedTag, "Verified APK; installing silently via root");
                try { Thread.sleep(400); } catch (InterruptedException ignored) { Thread.currentThread().interrupt(); }

                // Stage into /data/local/tmp so system_server / pm can read it regardless of SELinux app-data isolation.
                String staged = "/data/local/tmp/rdev-ota-" + formattedTag + ".apk";
                String installCmd = "cp " + AndroidRootManager.shellQuote(tmpApk.getAbsolutePath()) + " " + AndroidRootManager.shellQuote(staged)
                    + " && chmod 644 " + AndroidRootManager.shellQuote(staged)
                    + " && pm install -r -d " + AndroidRootManager.shellQuote(staged)
                    + "; rc=$?; rm -f " + AndroidRootManager.shellQuote(staged) + "; exit $rc";
                AndroidRootManager.ExecResult res = AndroidRootManager.getInstance().exec(installCmd, 90_000);
                if (!res.ok()) {
                    Log.e(TAG, "silent pm install failed rc=" + res.exitCode + " out=" + res.stdout);
                } else {
                    Log.i(TAG, "silent pm install succeeded: " + res.stdout);
                }
            } catch (Throwable t) {
                Log.w(TAG, "root OTA update failed", t);
                sendResult(sender, "error", currentLabel, "", t.getMessage() != null ? t.getMessage() : t.toString());
            } finally {
                if (tmpApk != null) {
                    try { tmpApk.delete(); } catch (Throwable ignored) {}
                }
                UPDATING.set(false);
            }
        }, "rdev-android-ota").start();
    }

    private static String resolveTag(String requested, String baseUrl, boolean serverOnly) throws Exception {
        String req = requested == null ? "" : requested.trim();
        if (!req.isEmpty() && !"latest".equalsIgnoreCase(req)) {
            return req;
        }
        if (baseUrl != null) {
            try {
                String url = baseUrl + "/api/release/latest?asset=" + URLEncoder.encode(ASSET_NAME, "UTF-8");
                String body = new String(httpGetBytes(url, 15_000), StandardCharsets.UTF_8);
                JSONObject json = new JSONObject(body);
                String tag = json.optString("tag", "").trim();
                if (!tag.isEmpty()) return tag;
                throw new IOException("server returned empty release tag");
            } catch (Exception e) {
                if (serverOnly) throw new IOException("server release lookup failed (server-only): " + e.getMessage(), e);
                Log.w(TAG, "server release lookup failed, falling back to GitHub: " + e.getMessage());
            }
        } else if (serverOnly) {
            throw new IOException("server-hosted updates enabled but update server URL is empty");
        }
        String body = new String(httpGetBytes(GITHUB_LATEST_API, 15_000), StandardCharsets.UTF_8);
        JSONObject json = new JSONObject(body);
        return json.optString("tag_name", "").trim();
    }

    private static byte[] downloadAsset(String asset, String tag, String baseUrl, boolean serverOnly) throws Exception {
        if (baseUrl != null) {
            try {
                String url = baseUrl + "/download-release-proxy?asset="
                    + URLEncoder.encode(asset, "UTF-8")
                    + "&tag=" + URLEncoder.encode(tag, "UTF-8");
                return httpGetBytes(url, 120_000);
            } catch (Exception e) {
                if (serverOnly) throw new IOException("server download failed (server-only): " + e.getMessage(), e);
                Log.w(TAG, "server asset download failed, falling back to GitHub: " + e.getMessage());
            }
        } else if (serverOnly) {
            throw new IOException("server-hosted updates enabled but update server URL is empty");
        }
        String direct = GITHUB_DL_BASE + URLEncoder.encode(tag, "UTF-8") + "/" + URLEncoder.encode(asset, "UTF-8");
        return httpGetBytes(direct, 120_000);
    }

    private static byte[] httpGetBytes(String rawUrl, int readTimeoutMs) throws IOException {
        HttpURLConnection conn = (HttpURLConnection) new URL(rawUrl).openConnection();
        conn.setInstanceFollowRedirects(true);
        conn.setConnectTimeout(15_000);
        conn.setReadTimeout(readTimeoutMs);
        conn.setRequestProperty("User-Agent", "rdev-android-updater");
        int code = conn.getResponseCode();
        if (code < 200 || code >= 300) {
            conn.disconnect();
            throw new IOException("HTTP " + code + " for " + rawUrl);
        }
        try (InputStream in = conn.getInputStream(); ByteArrayOutputStream out = new ByteArrayOutputStream()) {
            byte[] buf = new byte[32768];
            int n;
            while ((n = in.read(buf)) >= 0) {
                if (n > 0) out.write(buf, 0, n);
            }
            return out.toByteArray();
        } finally {
            conn.disconnect();
        }
    }

    static boolean verifyApkSignature(byte[] data, String sigB64) {
        if (data == null || sigB64 == null || sigB64.trim().isEmpty()) return false;
        try {
            byte[] pub = decodeBase64Compat(UPDATE_PUBLIC_KEY_B64);
            byte[] sig = decodeBase64Compat(sigB64.trim());
            return Ed25519Verify.verify(pub, data, sig);
        } catch (Throwable t) {
            return false;
        }
    }

    private static byte[] decodeBase64Compat(String s) {
        try {
            return Base64.decode(s, Base64.DEFAULT);
        } catch (RuntimeException jvmTestFallback) {
            return java.util.Base64.getDecoder().decode(s);
        }
    }

    static String normalizeHttpBase(String raw) {
        if (raw == null) return null;
        String s = raw.trim();
        if (s.isEmpty()) return null;
        if (s.startsWith("wss://")) s = "https://" + s.substring(6);
        else if (s.startsWith("ws://")) s = "http://" + s.substring(5);
        if (!s.startsWith("http://") && !s.startsWith("https://")) return null;
        try {
            URL u = new URL(s);
            if (u.getHost() == null || u.getHost().isEmpty()) return null;
            int port = u.getPort();
            return u.getProtocol() + "://" + u.getHost() + (port > 0 ? (":" + port) : "");
        } catch (Exception e) {
            return null;
        }
    }

    static String normalizeVersion(String raw) {
        if (raw == null) return "dev";
        String v = raw.trim();
        int slash = v.lastIndexOf('/');
        if (slash >= 0) v = v.substring(slash + 1);
        while (v.startsWith("v") || v.startsWith("V")) v = v.substring(1);
        int dash = v.indexOf('-');
        if (dash >= 0) v = v.substring(0, dash);
        int plus = v.indexOf('+');
        if (plus >= 0) v = v.substring(0, plus);
        if (v.isEmpty() || !Character.isDigit(v.charAt(0))) return "dev";
        return v;
    }

    static boolean newerVersion(String latest, String current) {
        long[] a = versionParts(normalizeVersion(latest));
        long[] b = versionParts(normalizeVersion(current));
        for (int i = 0; i < 3; i++) {
            if (a[i] != b[i]) return a[i] > b[i];
        }
        return false;
    }

    private static long[] versionParts(String v) {
        long[] out = new long[]{0, 0, 0};
        String[] parts = v.split("\\.");
        for (int i = 0; i < Math.min(3, parts.length); i++) {
            try { out[i] = Long.parseLong(parts[i]); } catch (NumberFormatException ignored) {}
        }
        return out;
    }

    private static void sendResult(ResultSender sender, String status, String current, String target, String message) {
        if (sender == null) return;
        try {
            JSONObject res = new JSONObject()
                .put("status", status)
                .put("currentVersion", current)
                .put("message", message);
            if (target != null && !target.isEmpty()) res.put("targetVersion", target);
            sender.send(res);
        } catch (Exception ignored) {}
    }
}
