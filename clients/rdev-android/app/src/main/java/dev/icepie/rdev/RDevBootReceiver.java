package dev.icepie.rdev;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.os.Build;
import android.util.Log;

/**
 * Automatically restarts RDevAgentService after device reboot or silent Root OTA update
 * when a server endpoint has already been configured.
 */
public final class RDevBootReceiver extends BroadcastReceiver {
    private static final String TAG = "RDevBoot";

    @Override
    public void onReceive(Context context, Intent intent) {
        if (context == null || intent == null) return;
        String action = intent.getAction();
        if (!Intent.ACTION_BOOT_COMPLETED.equals(action)
                && !Intent.ACTION_MY_PACKAGE_REPLACED.equals(action)) {
            return;
        }
        SharedPreferences prefs = context.getSharedPreferences("rdev", Context.MODE_PRIVATE);
        String server = prefs.getString("server", "");
        if (server == null || server.trim().isEmpty()) {
            Log.i(TAG, "skipping auto-start on " + action + ": server not configured");
            return;
        }
        Log.i(TAG, "auto-starting RDevAgentService on " + action);
        Intent svc = new Intent(context, RDevAgentService.class);
        svc.setAction(RDevAgentService.ACTION_CONNECT);
        try {
            if (Build.VERSION.SDK_INT >= 26) {
                context.startForegroundService(svc);
            } else {
                context.startService(svc);
            }
        } catch (Throwable t) {
            Log.w(TAG, "failed to start service on " + action, t);
        }
    }
}
