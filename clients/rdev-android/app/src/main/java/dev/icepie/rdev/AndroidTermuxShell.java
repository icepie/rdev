package dev.icepie.rdev;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;

import android.os.Build;
import java.io.Closeable;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.UUID;
import java.util.concurrent.TimeUnit;

final class AndroidTermuxShell implements Closeable {
    static final String PREFERENCE = "terminal_termux";
    static final String PERMISSION = "com.termux.permission.RUN_COMMAND";
    private static final String ACTION = "com.termux.RUN_COMMAND";
    private static final String PACKAGE = "com.termux";
    private static final String SERVICE = "com.termux.app.RunCommandService";
    private static final int STARTUP_MS = 5000;

    // RunCommandService starts this as the Termux UID. script gives the user's login shell a real
    // PTY. The separate control stream handles window size, exit status, and hangup even in raw mode.
    private static final String START_PTY = String.join("\n",
        "[[ -x $PREFIX/bin/login && -x $PREFIX/bin/script ]] || exit 1",
        "exec 3<>/dev/tcp/127.0.0.1/\"$1\" || exit 1",
        "printf '%s\\n' \"$2\" >&3; IFS= read -rt 5 reply <&3 && [[ $reply == \"$4\" ]] || exit 1",
        "exec 4<>/dev/tcp/127.0.0.1/\"$1\" || exit 1",
        "printf '%s\\n' \"$3\" >&4; IFS= read -rt 5 reply <&4 && [[ $reply == \"$4\" ]] || exit 1",
        "export TERM=xterm-256color SHELL=\"$PREFIX/bin/sh\" RDEV_ROWS=\"$5\" RDEV_COLS=\"$6\"",
        "set -m",
        "script -qefc 'stty rows \"$RDEV_ROWS\" cols \"$RDEV_COLS\" || exit; unset RDEV_ROWS RDEV_COLS; tty >&4 || exit; exec 4>&-; exec \"$PREFIX/bin/login\"' /dev/null <&3 >&3 2>&1 3>&- &",
        "pty=$!",
        "(",
        "  if IFS= read -r tty <&4 && [[ $tty =~ ^/dev/pts/[0-9]+$ ]]; then",
        "    while IFS=' ' read -r rows cols <&4; do",
        "      [[ $rows =~ ^[0-9]{1,5}$ && $cols =~ ^[0-9]{1,5}$ ]] || continue",
        "      stty -F \"$tty\" rows \"$rows\" cols \"$cols\" 2>/dev/null",
        "    done",
        "  fi",
        "  kill -TERM \"$pty\" 2>/dev/null",
        ") 3>&- & watcher=$!",
        "exec 3>&-",
        "wait \"$pty\"; status=$?",
        "kill \"$watcher\" 2>/dev/null",
        "printf '%s\\n' \"$status\" >&4");

    static boolean hasCommandService(Context context) {
        try {
            android.content.pm.ServiceInfo info = context.getPackageManager().getServiceInfo(new ComponentName(PACKAGE, SERVICE), 0);
            return info.exported && info.enabled && PERMISSION.equals(info.permission);
        } catch (PackageManager.NameNotFoundException e) {
            return false;
        }
    }

    static boolean hasPermission(Context context) {
        return context.checkSelfPermission(PERMISSION) == PackageManager.PERMISSION_GRANTED;
    }

    private ServerSocket listener;
    private volatile Socket data;
    private volatile Socket control;
    private boolean closed;

    interface Launcher {
        void launch(String[] arguments) throws IOException;
    }

    void start(Context context, int rows, int cols) throws IOException {
        start(rows, cols, arguments -> {
            String base = ACTION + "_";
            Intent launch = new Intent(ACTION).setClassName(PACKAGE, SERVICE)
                .putExtra(base + "PATH", "$PREFIX/bin/bash")
                .putExtra(base + "ARGUMENTS", arguments)
                .putExtra(base + "BACKGROUND", true)
                .putExtra(base + "COMMAND_LABEL", "RDev Termux terminal");
            // RunCommandService calls startForeground() on Android 8+. startService()
            // can be rejected when the Termux process isn't already running.
            ComponentName started = Build.VERSION.SDK_INT >= 26
                ? context.startForegroundService(launch) : context.startService(launch);
            if (started == null) throw new IOException("Termux service not found");
        });
    }

    void start(int rows, int cols, Launcher launcher) throws IOException {
        String dataProof = UUID.randomUUID().toString();
        String controlProof = UUID.randomUUID().toString();
        String appProof = UUID.randomUUID().toString();
        try (ServerSocket server = new ServerSocket()) {
            synchronized (this) {
                if (closed) throw new IOException("Session closed");
                listener = server;
            }
            server.bind(new InetSocketAddress(InetAddress.getByAddress(new byte[] {127, 0, 0, 1}), 0));
            long deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(STARTUP_MS);
            launcher.launch(new String[] {"-c", START_PTY, "rdev-termux",
                Integer.toString(server.getLocalPort()), dataProof, controlProof, appProof,
                Integer.toString(dimension(rows, 24)), Integer.toString(dimension(cols, 80))});
            accept(server, dataProof, appProof, deadline, false);
            Socket channel = accept(server, controlProof, appProof, deadline, true);
            channel.setSoTimeout(remaining(deadline));
            String tty = readLine(channel.getInputStream());
            if (tty == null || !tty.matches("/dev/pts/[0-9]+")) throw new IOException("Termux PTY did not start");
            writeLine(channel.getOutputStream(), tty);
            channel.setSoTimeout(1000);
        }
    }

    private Socket accept(ServerSocket server, String peerProof, String appProof, long deadline, boolean isControl) throws IOException {
        while (true) {
            server.setSoTimeout(remaining(deadline));
            Socket peer = server.accept();
            boolean accepted = false;
            try {
                peer.setSoTimeout(Math.min(remaining(deadline), 500));
                String proof;
                try {
                    proof = readLine(peer.getInputStream());
                } catch (IOException e) {
                    continue;
                }
                if (!peerProof.equals(proof)) continue;
                synchronized (this) {
                    if (closed) throw new IOException("Session closed");
                    if (isControl) control = peer;
                    else data = peer;
                    accepted = true;
                }
                peer.setTcpNoDelay(true);
                peer.setSoTimeout(0);
                writeLine(peer.getOutputStream(), appProof);
                return peer;
            } finally {
                if (!accepted) closeSocket(peer);
            }
        }
    }

    InputStream output() throws IOException {
        return data.getInputStream();
    }

    OutputStream input() throws IOException {
        return data.getOutputStream();
    }

    void closeInput() throws IOException {
        // A terminal stdin EOF is VEOF, not a TCP half-close (script needs a live input fd).
        data.getOutputStream().write(4);
    }

    void resize(int rows, int cols) throws IOException {
        writeLine(control.getOutputStream(), dimension(rows, 24) + " " + dimension(cols, 80));
    }

    int exitCode() {
        try {
            String code = readLine(control.getInputStream());
            return code == null ? -1 : Integer.parseInt(code);
        } catch (IOException | NumberFormatException e) {
            return -1;
        }
    }

    @Override public synchronized void close() {
        closed = true;
        closeSocket(listener);
        closeSocket(control);
        closeSocket(data);
    }

    private static void closeSocket(Closeable socket) {
        if (socket != null) try { socket.close(); } catch (IOException ignored) {}
    }

    private static int dimension(int size, int fallback) {
        return size <= 0 ? fallback : Math.min(size, 65535);
    }

    private static int remaining(long deadline) throws IOException {
        long nanos = deadline - System.nanoTime();
        if (nanos <= 0) throw new IOException("Termux startup timed out");
        return (int) Math.max(1, TimeUnit.NANOSECONDS.toMillis(nanos));
    }

    private static String readLine(InputStream input) throws IOException {
        StringBuilder line = new StringBuilder();
        for (int i = 0; i < 64; i++) {
            int b = input.read();
            if (b < 0) return null;
            if (b == '\n') return line.toString();
            line.append((char) b);
        }
        throw new IOException("Invalid Termux control line");
    }

    private static void writeLine(OutputStream output, String value) throws IOException {
        output.write((value + '\n').getBytes(StandardCharsets.US_ASCII));
    }
}
