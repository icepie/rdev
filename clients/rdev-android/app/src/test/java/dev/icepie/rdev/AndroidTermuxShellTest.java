package dev.icepie.rdev;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertTrue;
import static org.junit.Assert.fail;
import static org.junit.Assume.assumeTrue;

import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.concurrent.TimeUnit;

public class AndroidTermuxShellTest {
    @Rule public TemporaryFolder temp = new TemporaryFolder();

    @Test(timeout = 10000)
    public void carriesInteractivePtyInputResizeInterruptAndExit() throws Exception {
        try (AndroidTermuxShell shell = new AndroidTermuxShell()) {
            Process worker = startPty(shell);
            try {
                InputStream output = shell.output();
                readUntil(output, "rdev-test> ");
                send(shell, "stty size\r");
                readUntil(output, "31 97\r\n");
                readUntil(output, "rdev-test> ");

                send(shell, "trap 'stty size' WINCH\r");
                readUntil(output, "rdev-test> ");
                shell.resize(44, 118);
                readUntil(output, "44 118\r\n");

                send(shell, "bash -c \"printf 'RE%sDY\\\\n' A; exec sleep 60\"\r");
                readUntil(output, "READY\r\n");
                send(shell, "\u0003");
                readUntil(output, "rdev-test> ");

                send(shell, "exit 42\r");
                while (output.read() != -1) { }
                assertEquals(42, shell.exitCode());
                assertTrue(worker.waitFor(2, TimeUnit.SECONDS));
            } finally {
                worker.destroyForcibly();
            }
        }
    }

    @Test(timeout = 10000)
    public void closingConnectionHangsUpTermuxWorker() throws Exception {
        try (AndroidTermuxShell shell = new AndroidTermuxShell()) {
            Process worker = startPty(shell);
            try {
                readUntil(shell.output(), "rdev-test> ");
                shell.close();
                assertTrue("Termux process survived a closed session", worker.waitFor(4, TimeUnit.SECONDS));
            } finally {
                worker.destroyForcibly();
            }
        }
    }

    private Process startPty(AndroidTermuxShell shell) throws IOException {
        File bash = new File("/bin/bash");
        File script = new File("/usr/bin/script");
        assumeTrue(System.getProperty("os.name").equals("Linux") && bash.canExecute() && script.canExecute());
        File prefix = temp.newFolder();
        File bin = new File(prefix, "bin");
        assertTrue(bin.mkdir());
        Files.createSymbolicLink(new File(bin, "script").toPath(), script.toPath());
        Files.createSymbolicLink(new File(bin, "sh").toPath(), new File("/bin/sh").toPath());
        File login = new File(bin, "login");
        Files.write(login.toPath(), ("#!/bin/sh\nexport PS1='rdev-test> '\nexec /bin/bash --norc --noprofile -i\n")
            .getBytes(StandardCharsets.US_ASCII));
        assertTrue(login.setExecutable(true));
        Process[] worker = new Process[1];
        try {
            shell.start(31, 97, args -> {
                // A different local app reaching the listener must not get a shell or the reply secret.
                try (Socket stray = new Socket()) {
                    stray.connect(new InetSocketAddress("127.0.0.1", Integer.parseInt(args[3])));
                    stray.getOutputStream().write("wrong-ticket\n".getBytes(StandardCharsets.US_ASCII));
                }
                ArrayList<String> command = new ArrayList<>();
                command.add(bash.getPath());
                command.addAll(Arrays.asList(args));
                ProcessBuilder builder = new ProcessBuilder(command).redirectErrorStream(true);
                builder.environment().put("PREFIX", prefix.getPath());
                builder.environment().put("HOME", prefix.getPath());
                worker[0] = builder.start();
            });
            return worker[0];
        } catch (IOException e) {
            if (worker[0] != null) worker[0].destroyForcibly();
            throw e;
        }
    }

    private static void send(AndroidTermuxShell shell, String input) throws IOException {
        shell.input().write(input.getBytes(StandardCharsets.US_ASCII));
    }

    private static void readUntil(InputStream output, String marker) throws IOException {
        StringBuilder text = new StringBuilder();
        for (int b; (b = output.read()) != -1; ) {
            text.append((char) b);
            int start = text.length() - marker.length();
            if (start >= 0 && text.indexOf(marker, start) >= 0) return;
        }
        fail("PTY closed before receiving " + marker + ": " + text);
    }
}
