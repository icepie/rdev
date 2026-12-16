package dev.icepie.rdev;

import android.Manifest;
import android.app.Activity;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.content.res.Configuration;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.media.projection.MediaProjectionManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.PowerManager;
import android.provider.Settings;
import android.text.InputType;
import android.view.Gravity;
import android.view.View;
import android.view.inputmethod.InputMethodManager;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

public class MainActivity extends Activity {
    private static final int REQUEST_MEDIA_PROJECTION = 1001;
    private static final int REQUEST_TERMUX = 1004;
    private EditText serverField;
    private EditText idField;
    private EditText displayNameField;
    private EditText passwordField;
    private TextView statusView;
    private TextView termuxStatusView;
    private android.widget.Switch termuxSwitch;
    private SharedPreferences prefs;
    private String statusMessage = "本机可作为 RDev 被控端，支持终端、文件管理和远程桌面。";
    private boolean pendingAutoConnect;

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        prefs = getSharedPreferences("rdev", MODE_PRIVATE);
        setContentView(createContentView());
        applyDeepLink(getIntent());
        requestNotificationPermissionIfNeeded();
    }

    @Override protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        applyDeepLink(intent);
    }

    private void applyDeepLink(Intent intent) {
        DeepLinkConfig config = DeepLinkConfig.parse(intent == null ? null : intent.getData());
        if (config == null) return;
        serverField.setText(config.server);
        idField.setText(config.id);
        displayNameField.setText(config.displayName);
        passwordField.setText(config.password);
        saveConfig(false);
        if (config.connect) {
            pendingAutoConnect = true;
            setStatus("已从链接保存连接配置，正在启动在线服务");
            startOnlineService();
        } else {
            setStatus("已从链接填充并保存连接配置");
        }
    }

    static final class DeepLinkConfig {
        final String server;
        final String id;
        final String displayName;
        final String password;
        final boolean connect;

        DeepLinkConfig(String server, String id, String displayName, String password, boolean connect) {
            this.server = server;
            this.id = id;
            this.displayName = displayName;
            this.password = password;
            this.connect = connect;
        }

        static DeepLinkConfig parse(Uri uri) {
            return parse(uri == null ? null : uri.toString());
        }

        static DeepLinkConfig parse(String rawUri) {
            if (rawUri == null) return null;
            try {
                java.net.URI uri = new java.net.URI(rawUri);
                if (!"rdev".equalsIgnoreCase(uri.getScheme()) || !"connect".equalsIgnoreCase(uri.getHost())) return null;
                java.util.Map<String, String> query = parseQuery(uri.getRawQuery());
                String server = firstNonEmpty(query.get("server"), query.get("s"));
                String id = firstNonEmpty(query.get("id"), query.get("device"));
                if (server == null || id == null) return null;
                String displayName = query.get("displayName");
                if (displayName == null) displayName = query.get("name");
                if (displayName == null) displayName = "";
                String password = query.containsKey("password") ? query.get("password") : query.get("p");
                if (password == null) password = "";
                String action = query.get("action");
                boolean connect = action == null || action.length() == 0 || "connect".equalsIgnoreCase(action) || "start".equalsIgnoreCase(action);
                return new DeepLinkConfig(server.trim(), id.trim(), displayName.trim(), password, connect);
            } catch (Exception ignored) {
                return null;
            }
        }

        private static java.util.Map<String, String> parseQuery(String rawQuery) throws java.io.UnsupportedEncodingException {
            java.util.Map<String, String> values = new java.util.LinkedHashMap<>();
            if (rawQuery == null || rawQuery.length() == 0) return values;
            for (String part : rawQuery.split("&", -1)) {
                int equals = part.indexOf('=');
                String rawKey = equals < 0 ? part : part.substring(0, equals);
                String rawValue = equals < 0 ? "" : part.substring(equals + 1);
                String key = java.net.URLDecoder.decode(rawKey, "UTF-8");
                if (!values.containsKey(key)) values.put(key, java.net.URLDecoder.decode(rawValue, "UTF-8"));
            }
            return values;
        }

        private static String firstNonEmpty(String a, String b) {
            if (a != null && a.trim().length() > 0) return a;
            if (b != null && b.trim().length() > 0) return b;
            return null;
        }
    }

    private View createContentView() {
        Colors colors = colors();
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setBackgroundColor(colors.background);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(dp(18), dp(20), dp(18), dp(24));
        scroll.addView(root, matchWrap());

        TextView title = text("RDev Android", 26, colors.text, Typeface.BOLD);
        title.setGravity(Gravity.CENTER_HORIZONTAL);
        root.addView(title, matchWrap());

        TextView subtitle = text("被控端 · 终端 / 文件 / 桌面控制", 14, colors.muted, Typeface.NORMAL);
        subtitle.setGravity(Gravity.CENTER_HORIZONTAL);
        subtitle.setPadding(0, dp(4), 0, dp(14));
        root.addView(subtitle, matchWrap());

        LinearLayout config = card("连接配置", "保存后启动在线服务，空密码表示开放模式。", colors);
        serverField = addInput(config, "服务器", "例如 wss://rdev.singzer.cn（可用 rdev:// 链接填充）", prefs.getString("server", ""), false, colors);
        idField = addInput(config, "设备 ID", "例如 PDA3109", prefs.getString("id", defaultDeviceId()), false, colors);
        displayNameField = addInput(config, "显示名称", "留空使用系统设备名称或型号（不改变设备 ID）", prefs.getString("displayName", ""), false, colors);
        displayNameField.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_CAP_WORDS);
        passwordField = addInput(config, "访问密码", "留空为无密码", prefs.getString("password", ""), true, colors);
        root.addView(config, sectionParams());

        LinearLayout quick = card("快速操作", "先启动在线服务；需要远程桌面时再授权录屏。", colors);
        LinearLayout firstRow = row();
        Button start = button("启动在线", true, colors);
        start.setOnClickListener(v -> startOnlineService());
        Button capture = button("授权桌面", true, colors);
        capture.setOnClickListener(v -> requestProjection());
        firstRow.addView(start, weighted());
        firstRow.addView(capture, weightedWithStartMargin());
        quick.addView(firstRow, matchWrap());

        LinearLayout secondRow = row();
        Button save = button("保存配置", false, colors);
        save.setOnClickListener(v -> saveConfig());
        Button link = button("复制填充链接", false, colors);
        link.setOnClickListener(v -> copySchemeLink());
        secondRow.addView(save, weighted());
        secondRow.addView(link, weightedWithStartMargin());
        quick.addView(secondRow, topMarginParams(dp(10)));
        Button stop = button("停止服务", false, colors);
        stop.setOnClickListener(v -> {
            stopService(new Intent(this, RDevAgentService.class));
            setStatus("在线服务已停止");
        });
        quick.addView(stop, topMarginParams(dp(10)));
        root.addView(quick, sectionParams());

        LinearLayout permissions = card("权限与输入", "远程触控启用 RDev Remote Input；脚本控制启用 RDev AutoJs Scripts。两者都在本 APK 内，无需另装 AutoJs。", colors);
        Button accessibility = button("触控 / AutoJs 无障碍权限", false, colors);
        accessibility.setOnClickListener(v -> startActivity(new Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS)));
        permissions.addView(accessibility, matchWrap());

        LinearLayout keyboardRow = row();
        Button inputMethod = button("键盘设置", false, colors);
        inputMethod.setOnClickListener(v -> startActivity(new Intent(Settings.ACTION_INPUT_METHOD_SETTINGS)));
        Button chooseInput = button("切换键盘", false, colors);
        chooseInput.setOnClickListener(v -> {
            InputMethodManager imm = (InputMethodManager) getSystemService(Context.INPUT_METHOD_SERVICE);
            if (imm != null) imm.showInputMethodPicker();
        });
        keyboardRow.addView(inputMethod, weighted());
        keyboardRow.addView(chooseInput, weightedWithStartMargin());
        permissions.addView(keyboardRow, topMarginParams(dp(10)));

        LinearLayout systemRow = row();
        Button filesAccess = button("文件权限", false, colors);
        filesAccess.setOnClickListener(v -> requestFileAccess());
        Button battery = button("后台保活", false, colors);
        battery.setOnClickListener(v -> requestIgnoreBatteryOptimizations());
        systemRow.addView(filesAccess, weighted());
        systemRow.addView(battery, weightedWithStartMargin());
        permissions.addView(systemRow, topMarginParams(dp(10)));

        Button appSettings = button("打开系统应用设置", false, colors);
        appSettings.setOnClickListener(v -> startActivity(new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:" + getPackageName()))));
        permissions.addView(appSettings, topMarginParams(dp(10)));
        root.addView(permissions, sectionParams());

        LinearLayout terminal = card("终端", "授权后，新打开的交互终端优先使用 Termux；不可用时使用非 Root 系统 Shell。", colors);
        termuxSwitch = new android.widget.Switch(this);
        termuxSwitch.setText("优先使用 Termux Shell");
        termuxSwitch.setTextColor(colors.text);
        termuxSwitch.setChecked(prefs.getBoolean(AndroidTermuxShell.PREFERENCE, false));
        termuxSwitch.setOnCheckedChangeListener((btn, checked) -> {
            prefs.edit().putBoolean(AndroidTermuxShell.PREFERENCE, checked).apply();
            if (checked && AndroidTermuxShell.hasCommandService(this) && !AndroidTermuxShell.hasPermission(this)) {
                requestPermissions(new String[] {AndroidTermuxShell.PERMISSION}, REQUEST_TERMUX);
            }
            updateTermuxStatus();
        });
        terminal.addView(termuxSwitch, matchWrap());
        termuxStatusView = text("", 13, colors.text, Typeface.NORMAL);
        terminal.addView(termuxStatusView, topMarginParams(dp(6)));
        root.addView(terminal, sectionParams());

        LinearLayout rootCard = card("Root 增强（Magisk / KernelSU）", "已 Root 设备可免弹窗桌面、免无障碍触控、Root 终端、完整进程/CPU 监控及远程静默 OTA 更新。", colors);
        android.widget.Switch rootEnableSwitch = new android.widget.Switch(this);
        rootEnableSwitch.setText("启用 Root 增强");
        rootEnableSwitch.setTextColor(colors.text);
        rootEnableSwitch.setChecked(AndroidRootManager.isRootEnabled(this));
        rootEnableSwitch.setOnCheckedChangeListener((btn, checked) -> {
            AndroidRootManager.setRootEnabled(this, checked);
            updateStatus();
        });
        rootCard.addView(rootEnableSwitch, matchWrap());

        android.widget.Switch rootShellSwitch = new android.widget.Switch(this);
        rootShellSwitch.setText("终端默认使用 Root Shell (#)");
        rootShellSwitch.setTextColor(colors.text);
        rootShellSwitch.setChecked(AndroidRootManager.isRootShellEnabled(this));
        rootShellSwitch.setOnCheckedChangeListener((btn, checked) -> AndroidRootManager.setRootShellEnabled(this, checked));
        rootCard.addView(rootShellSwitch, topMarginParams(dp(6)));

        android.widget.Switch rootFilesSwitch = new android.widget.Switch(this);
        rootFilesSwitch.setText("允许文件管理 Root 访问系统目录");
        rootFilesSwitch.setTextColor(colors.text);
        rootFilesSwitch.setChecked(AndroidRootManager.isRootFilesEnabled(this));
        rootFilesSwitch.setOnCheckedChangeListener((btn, checked) -> AndroidRootManager.setRootFilesEnabled(this, checked));
        rootCard.addView(rootFilesSwitch, topMarginParams(dp(6)));

        Button rootGrantBtn = button("检测 Root 并一键自动授权", false, colors);
        rootGrantBtn.setOnClickListener(v -> {
            setStatus("正在检测 Root 权限并执行自动授权…");
            new Thread(() -> {
                boolean hasRoot = AndroidRootManager.getInstance().probeRoot(true);
                if (hasRoot && AndroidRootManager.isRootEnabled(this)) {
                    AndroidRootManager.getInstance().applyAutoGrants(this);
                    RootDaemonClient daemon = RDevAgentService.getActiveRootDaemon();
                    if (daemon != null) daemon.ensureStarted();
                    runOnUiThread(() -> setStatus("Root 授权完成：已自动配置无障碍、录屏权限、存储与后台保活"));
                } else if (!hasRoot) {
                    runOnUiThread(() -> setStatus("未检测到 Root 权限（设备未 Root 或拒绝了 su 授权）"));
                } else {
                    runOnUiThread(() -> setStatus("Root 增强开关已关闭"));
                }
            }, "rdev-ui-root-grant").start();
        });
        rootCard.addView(rootGrantBtn, topMarginParams(dp(10)));
        root.addView(rootCard, sectionParams());

        LinearLayout status = card("当前状态", "刷新页面或返回应用时自动更新权限状态。", colors);
        statusView = text("", 14, colors.text, Typeface.NORMAL);
        statusView.setLineSpacing(dp(2), 1.0f);
        status.addView(statusView, matchWrap());
        Button refresh = button("刷新状态", false, colors);
        refresh.setOnClickListener(v -> updateStatus());
        status.addView(refresh, topMarginParams(dp(12)));
        root.addView(status, sectionParams());
        updateStatus();
        return scroll;
    }

    private LinearLayout card(String title, String hint, Colors colors) {
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(dp(16), dp(14), dp(16), dp(16));
        card.setBackground(rounded(colors.surface, dp(18), colors.stroke));

        TextView titleView = text(title, 17, colors.text, Typeface.BOLD);
        card.addView(titleView, matchWrap());
        TextView hintView = text(hint, 13, colors.muted, Typeface.NORMAL);
        hintView.setPadding(0, dp(4), 0, dp(12));
        card.addView(hintView, matchWrap());
        return card;
    }

    private EditText addInput(LinearLayout parent, String label, String hint, String value, boolean password, Colors colors) {
        TextView labelView = text(label, 13, colors.muted, Typeface.BOLD);
        parent.addView(labelView, topMarginParams(parent.getChildCount() > 2 ? dp(10) : 0));

        EditText field = new EditText(this);
        field.setHint(hint);
        field.setSingleLine(true);
        field.setText(value);
        field.setTextColor(colors.text);
        field.setHintTextColor(colors.placeholder);
        field.setTextSize(15);
        field.setPadding(dp(12), 0, dp(12), 0);
        field.setMinHeight(dp(46));
        field.setBackground(rounded(colors.input, dp(12), colors.stroke));
        field.setInputType(password ? InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD : InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
        parent.addView(field, topMarginParams(dp(6)));
        return field;
    }

    private Button button(String text, boolean primary, Colors colors) {
        Button button = new Button(this);
        button.setText(text);
        button.setAllCaps(false);
        button.setTextSize(15);
        button.setMinHeight(dp(48));
        button.setTextColor(primary ? Color.WHITE : colors.text);
        button.setBackground(rounded(primary ? colors.accent : colors.button, dp(14), primary ? colors.accent : colors.stroke));
        return button;
    }

    private TextView text(String value, int sp, int color, int style) {
        TextView view = new TextView(this);
        view.setText(value);
        view.setTextSize(sp);
        view.setTextColor(color);
        view.setTypeface(Typeface.DEFAULT, style);
        return view;
    }

    private LinearLayout row() {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        return row;
    }

    private LinearLayout.LayoutParams matchWrap() {
        return new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
    }

    private LinearLayout.LayoutParams sectionParams() {
        LinearLayout.LayoutParams params = matchWrap();
        params.topMargin = dp(14);
        return params;
    }

    private LinearLayout.LayoutParams topMarginParams(int margin) {
        LinearLayout.LayoutParams params = matchWrap();
        params.topMargin = margin;
        return params;
    }

    private LinearLayout.LayoutParams weighted() {
        return new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
    }

    private LinearLayout.LayoutParams weightedWithStartMargin() {
        LinearLayout.LayoutParams params = weighted();
        params.leftMargin = dp(10);
        return params;
    }

    private GradientDrawable rounded(int fill, int radius, int stroke) {
        GradientDrawable drawable = new GradientDrawable();
        drawable.setColor(fill);
        drawable.setCornerRadius(radius);
        drawable.setStroke(dp(1), stroke);
        return drawable;
    }

    private int dp(int value) {
        return (int) (value * getResources().getDisplayMetrics().density + 0.5f);
    }

    private void saveConfig() {
        saveConfig(true);
    }

    private void saveConfig(boolean showStatus) {
        prefs.edit()
            .putString("server", serverField.getText().toString().trim())
            .putString("id", idField.getText().toString().trim())
            .putString("displayName", displayNameField.getText().toString().trim())
            .putString("password", passwordField.getText().toString())
            .apply();
        if (showStatus) setStatus("配置已保存");
    }

    private void copySchemeLink() {
        saveConfig(false);
        Uri.Builder builder = new Uri.Builder().scheme("rdev").authority("connect");
        String server = serverField.getText().toString().trim();
        String id = idField.getText().toString().trim();
        String displayName = displayNameField.getText().toString().trim();
        String password = passwordField.getText().toString();
        if (server.length() > 0) builder.appendQueryParameter("server", server);
        if (id.length() > 0) builder.appendQueryParameter("id", id);
        if (displayName.length() > 0) builder.appendQueryParameter("displayName", displayName);
        builder.appendQueryParameter("password", password);
        builder.appendQueryParameter("action", "connect");
        String link = builder.build().toString();
        ClipboardManager cm = (ClipboardManager) getSystemService(Context.CLIPBOARD_SERVICE);
        if (cm != null) cm.setPrimaryClip(ClipData.newPlainText("RDev Android", link));
        setStatus("已复制连接链接：" + link);
    }

    private void startOnlineService() {
        saveConfig(false);
        if (serverField.getText().toString().trim().length() == 0 || idField.getText().toString().trim().length() == 0) {
            pendingAutoConnect = false;
            setStatus("请填写服务器地址和设备 ID，或打开完整的 rdev://connect 链接。");
            return;
        }
        requestStoragePermissionIfNeeded();
        Intent intent = new Intent(this, RDevAgentService.class);
        intent.setAction(RDevAgentService.ACTION_CONNECT);
        if (Build.VERSION.SDK_INT >= 26) {
            startForegroundService(intent);
        } else {
            startService(intent);
        }
        setStatus(pendingAutoConnect ? "连接链接已应用，在线服务正在连接" : "在线服务已启动：终端和文件可用；桌面控制需要录屏授权。");
        pendingAutoConnect = false;
    }

    private void requestProjection() {
        saveConfig();
        requestStoragePermissionIfNeeded();
        MediaProjectionManager manager = (MediaProjectionManager) getSystemService(Context.MEDIA_PROJECTION_SERVICE);
        startActivityForResult(manager.createScreenCaptureIntent(), REQUEST_MEDIA_PROJECTION);
    }

    @Override protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQUEST_MEDIA_PROJECTION) return;
        if (resultCode != RESULT_OK || data == null) {
            setStatus("录屏授权已取消");
            return;
        }
        Intent intent = new Intent(this, RDevAgentService.class);
        intent.setAction(RDevAgentService.ACTION_START_CAPTURE);
        intent.putExtra(RDevAgentService.EXTRA_RESULT_CODE, resultCode);
        intent.putExtra(RDevAgentService.EXTRA_RESULT_DATA, data);
        if (Build.VERSION.SDK_INT >= 26) {
            startForegroundService(intent);
        } else {
            startService(intent);
        }
        setStatus("录屏授权已完成：有人观看桌面时会自动启动编码。当前可在 Web 端打开桌面控制。");
    }

    @Override protected void onResume() {
        super.onResume();
        updateStatus();
        if (AndroidRootManager.isRootEnabled(this) && !AndroidRootManager.getInstance().isRootAvailableCached()) {
            new Thread(() -> {
                if (AndroidRootManager.getInstance().probeRoot(false)) {
                    runOnUiThread(this::updateStatus);
                }
            }, "rdev-ui-root-probe").start();
        }
    }

    private void setStatus(String message) {
        statusMessage = message;
        updateStatus();
    }

    @Override public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQUEST_TERMUX) updateTermuxStatus();
    }

    private void updateTermuxStatus() {
        if (termuxStatusView == null) return;
        boolean installed = AndroidTermuxShell.hasCommandService(this);
        termuxSwitch.setEnabled(installed || termuxSwitch.isChecked());
        if (!installed) {
            termuxStatusView.setText("未检测到支持外部命令的 Termux。请先安装并打开 Termux 完成初始化。");
        } else if (!AndroidTermuxShell.hasPermission(this)) {
            termuxStatusView.setText("已检测到 Termux。请授予 RDev「在 Termux 环境中运行命令」权限。");
        } else {
            termuxStatusView.setText("已授权。还需在 Termux 的 ~/.termux/termux.properties 中设置 allow-external-apps=true。");
        }
    }

    private void updateStatus() {
        updateTermuxStatus();
        if (statusView == null) return;
        statusView.setText(statusText(statusMessage));
    }

    private String statusText(String message) {
        RootDaemonClient daemon = RDevAgentService.getActiveRootDaemon();
        boolean rootEnabled = AndroidRootManager.isRootEnabled(this);
        boolean rootOk = rootEnabled && AndroidRootManager.getInstance().isRootAvailableCached();
        String rootLine = !rootEnabled ? "已手动关闭" : (rootOk ? "已就绪 (" + (daemon != null ? daemon.statusSummary() : "待连接") + ")" : "未 Root / 未授权");
        return message
            + "\n\nRoot 增强：" + rootLine
            + "\n触控控制：" + ((daemon != null && daemon.isConnected()) ? "已开启 (Root InputManager)" : (RDevAccessibilityService.isActive() ? "已开启 (无障碍)" : "未开启，需 Root 或启用 RDev Remote Input"))
            + "\nAutoJs 6.8.0：" + (new org.autojs.autojs.core.accessibility.AccessibilityTool(this).isOperational() ? "脚本控件操作已就绪" : "引擎已内置；控件操作需启用 RDev AutoJs Scripts")
            + "\n键盘输入：" + ((daemon != null && daemon.isConnected()) ? "Root 底层按键注入已就绪" : (RDevInputMethodService.isActive() ? "RDev HID Keyboard 已连接" : "可选，启用后文本和特殊按键更稳定"))
            + "\n文件访问：" + fileAccessStatus()
            + "\n后台保活：" + batteryStatus();
    }

    private String fileAccessStatus() {
        if (Build.VERSION.SDK_INT >= 30) return Environment.isExternalStorageManager() ? "已允许全部文件" : "建议允许全部文件访问";
        if (Build.VERSION.SDK_INT >= 23) return checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED ? "已允许公开存储" : "需要存储权限";
        return "已允许";
    }

    private String batteryStatus() {
        PowerManager powerManager = (PowerManager) getSystemService(Context.POWER_SERVICE);
        if (Build.VERSION.SDK_INT >= 23 && powerManager != null) return powerManager.isIgnoringBatteryOptimizations(getPackageName()) ? "已忽略电池优化" : "建议允许忽略电池优化";
        return "系统默认";
    }

    private void requestIgnoreBatteryOptimizations() {
        try {
            PowerManager powerManager = (PowerManager) getSystemService(Context.POWER_SERVICE);
            if (Build.VERSION.SDK_INT >= 23 && powerManager != null && !powerManager.isIgnoringBatteryOptimizations(getPackageName())) {
                Intent intent = new Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS);
                intent.setData(Uri.parse("package:" + getPackageName()));
                startActivity(intent);
            } else {
                startActivity(new Intent(Settings.ACTION_IGNORE_BATTERY_OPTIMIZATION_SETTINGS));
            }
        } catch (Exception e) {
            startActivity(new Intent(Settings.ACTION_IGNORE_BATTERY_OPTIMIZATION_SETTINGS));
        }
    }

    private void requestFileAccess() {
        try {
            if (Build.VERSION.SDK_INT >= 30 && !Environment.isExternalStorageManager()) {
                Intent intent = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION);
                intent.setData(Uri.parse("package:" + getPackageName()));
                startActivity(intent);
                return;
            }
        } catch (Exception ignored) {}
        requestStoragePermissionIfNeeded();
    }

    private void requestNotificationPermissionIfNeeded() {
        if (Build.VERSION.SDK_INT >= 33
            && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[] {Manifest.permission.POST_NOTIFICATIONS}, 1002);
        }
    }

    private void requestStoragePermissionIfNeeded() {
        if (Build.VERSION.SDK_INT >= 23 && Build.VERSION.SDK_INT <= 32
            && checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[] {Manifest.permission.READ_EXTERNAL_STORAGE}, 1003);
        }
    }

    private String defaultDeviceId() {
        String model = android.os.Build.MODEL == null ? "android" : android.os.Build.MODEL.replaceAll("\\s+", "-");
        return model.length() == 0 ? "android" : model;
    }

    private boolean isNight() {
        int mode = getResources().getConfiguration().uiMode & Configuration.UI_MODE_NIGHT_MASK;
        return mode == Configuration.UI_MODE_NIGHT_YES;
    }

    private Colors colors() {
        if (isNight()) {
            return new Colors(
                Color.rgb(15, 18, 24),
                Color.rgb(30, 35, 46),
                Color.rgb(37, 44, 57),
                Color.rgb(47, 55, 70),
                Color.rgb(235, 240, 248),
                Color.rgb(160, 170, 185),
                Color.rgb(114, 126, 145),
                Color.rgb(86, 128, 255));
        }
        return new Colors(
            Color.rgb(245, 247, 251),
            Color.WHITE,
            Color.rgb(248, 250, 253),
            Color.rgb(222, 228, 238),
            Color.rgb(24, 32, 44),
            Color.rgb(91, 103, 120),
            Color.rgb(136, 148, 166),
            Color.rgb(31, 102, 255));
    }

    private static final class Colors {
        final int background;
        final int surface;
        final int input;
        final int stroke;
        final int text;
        final int muted;
        final int placeholder;
        final int accent;
        final int button;

        Colors(int background, int surface, int input, int stroke, int text, int muted, int placeholder, int accent) {
            this.background = background;
            this.surface = surface;
            this.input = input;
            this.stroke = stroke;
            this.text = text;
            this.muted = muted;
            this.placeholder = placeholder;
            this.accent = accent;
            this.button = input;
        }
    }
}
