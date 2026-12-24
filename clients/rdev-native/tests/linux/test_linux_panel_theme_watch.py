#!/usr/bin/env python3
"""Check live Wayland panel theme changes, watch stability, and idle CPU use."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import signal
import subprocess
import tempfile
import time

from test_linux_panel_smoke_fuzz import (
    MockHostState,
    build_isolated_env,
    hypr_window_exists,
    kill_process_group,
    start_mock_host,
)


def watches(pid: int) -> tuple[int, ...]:
    result = []
    for info in Path(f"/proc/{pid}/fdinfo").iterdir():
        try:
            text = info.read_text()
        except FileNotFoundError:
            continue
        for line in text.splitlines():
            if line.startswith("inotify wd:"):
                result.append(int(line.split()[1].split(":")[1], 16))
    return tuple(sorted(result))


def cpu_ticks(pid: int) -> int:
    fields = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
    return int(fields[11]) + int(fields[12])


def check_idle(proc: subprocess.Popen, expected: tuple[int, ...], label: str) -> None:
    start_ticks = cpu_ticks(proc.pid)
    start = time.monotonic()
    for _ in range(20):
        time.sleep(0.1)
        assert proc.poll() is None, f"{label}: panel exited"
        actual = watches(proc.pid)
        assert actual == expected, f"{label}: watches changed: {expected} -> {actual}"
    cpu = (cpu_ticks(proc.pid) - start_ticks) / os.sysconf("SC_CLK_TCK")
    percent = 100 * cpu / (time.monotonic() - start)
    assert percent < 5, f"{label}: idle CPU {percent:.2f}%"
    print(f"PASS {label}: watches={expected}, idle CPU={percent:.2f}%", flush=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", required=True, type=Path)
    args = parser.parse_args()
    server, port = start_mock_host(MockHostState())
    try:
        with tempfile.TemporaryDirectory(prefix="tailremote-theme-test-") as temp:
            root = Path(temp)
            env = build_isolated_env(root)
            env["XDG_STATE_HOME"] = str(root / "state")
            env["XDG_CURRENT_DESKTOP"] = "Hyprland"
            current = Path(env["XDG_CONFIG_HOME"]) / "omarchy/current"
            current.mkdir(parents=True)
            first = root / "first"
            second = root / "second"
            for theme, bg in ((first, "#121316"), (second, "#203040")):
                theme.mkdir()
                (theme / "colors.toml").write_text(
                    f'background = "{bg}"\nforeground = "#F4F5F7"\naccent = "#1D6CE0"\n'
                )
            link = current / "theme"
            link.symlink_to(first)
            with tempfile.TemporaryFile() as output:
                proc = subprocess.Popen(
                    [str(args.bin.resolve()), "panel", "--port", str(port)],
                    env=env, stdout=output, stderr=output, start_new_session=True,
                )
                try:
                    deadline = time.monotonic() + 5
                    while not hypr_window_exists(proc.pid, env):
                        assert proc.poll() is None, "Panel exited before mapping"
                        assert time.monotonic() < deadline, "Panel did not map"
                        time.sleep(0.05)
                    time.sleep(0.5)
                    initial = watches(proc.pid)
                    assert len(initial) == 3, f"Expected three theme watches: {initial}"
                    check_idle(proc, initial, "initial")

                    def change(label, action, rearmed=1):
                        before = watches(proc.pid)
                        kill_process_group(proc.pid, signal.SIGSTOP)
                        try:
                            action()
                        finally:
                            kill_process_group(proc.pid, signal.SIGCONT)
                        deadline = time.monotonic() + 3
                        while watches(proc.pid) == before:
                            assert time.monotonic() < deadline, f"{label}: no watch update"
                            time.sleep(0.01)
                        time.sleep(0.1)
                        after = watches(proc.pid)
                        assert len(after) == 3, f"{label}: missing watches: {after}"
                        assert max(after) == max(before) + rearmed, f"{label}: repeated re-arm: {after}"
                        check_idle(proc, after, label)

                    change("theme write", lambda: (first / "colors.toml").write_text(
                        'background = "#302010"\nforeground = "#FFFFFF"\n'
                    ))
                    change("theme touch", lambda: (first / "colors.toml").touch())

                    def switch():
                        replacement = current / "next"
                        replacement.symlink_to(second)
                        replacement.replace(link)

                    change("theme symlink replacement", switch)

                    def move_theme(source, target):
                        source.rename(target)
                        link.unlink()
                        link.symlink_to(target)

                    change("theme directory move", lambda: move_theme(second, root / "moved"))
                    change("theme directory restoration", lambda: move_theme(root / "moved", second))

                    def delete_and_restore():
                        (second / "colors.toml").unlink()
                        second.rmdir()
                        second.mkdir()
                        (second / "colors.toml").write_text('background = "#405060"\n')
                        os.utime(link, follow_symlinks=False)

                    change("theme directory deletion", delete_and_restore)

                    def move_current():
                        current.rename(root / "old-current")
                        current.mkdir()
                        link.symlink_to(first)

                    change("current directory move", move_current, rearmed=2)

                    def delete_current():
                        link.unlink()
                        current.rmdir()
                        current.mkdir()
                        link.symlink_to(second)

                    change("current directory deletion", delete_current, rearmed=2)

                    # Live removal and delayed recreation while the panel stays running
                    current.rename(root / "delayed-current")
                    deadline = time.monotonic() + 3
                    while len(watches(proc.pid)) != 1:
                        assert time.monotonic() < deadline, f"delayed removal: watches stayed {watches(proc.pid)}"
                        time.sleep(0.02)
                    check_idle(proc, watches(proc.pid), "live current removal (parent watch kept)")
                    current.mkdir()
                    link.symlink_to(first)
                    deadline = time.monotonic() + 3
                    while len(watches(proc.pid)) != 3:
                        assert time.monotonic() < deadline, f"delayed recreation: watches stayed {watches(proc.pid)}"
                        time.sleep(0.02)
                    check_idle(proc, watches(proc.pid), "live current recreation")

                    kill_process_group(proc.pid, signal.SIGTERM)
                    assert proc.wait(timeout=5) == 0, "Panel exit failed"
                finally:
                    if proc.poll() is None:
                        kill_process_group(proc.pid, signal.SIGKILL)
                        proc.wait(timeout=5)
    finally:
        server.shutdown()
        server.server_close()


if __name__ == "__main__":
    main()
