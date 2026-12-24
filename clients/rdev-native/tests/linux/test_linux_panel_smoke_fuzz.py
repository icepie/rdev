#!/usr/bin/env python3
"""Suite 3: Linux Wayland Hub UI L1 (Lifecycle Smoke) + L2 (Seeded Interactive Fuzzer)."""

from __future__ import annotations

import argparse
import http.server
import json
import math
import os
import re
import shutil
import signal
import socket
import stat
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

DEFAULT_SEED = 0x5441494C52454D31
DEFAULT_L1_CYCLES = 20
DEFAULT_L2_STEPS = 240
DEFAULT_TIMEOUT_S = 60.0

FATAL_RE = re.compile(
    r"(Segmentation fault|Aborted|Assertion|SIGSEGV|SIGABRT|AddressSanitizer|"
    r"UndefinedBehaviorSanitizer|runtime error:|double free|corrupted size|"
    r"wl_display@\d+: error|protocol error|Wayland compositor missing|"
    r"Could not connect to Wayland)",
    re.IGNORECASE,
)

PASS_RE = re.compile(r"\[panel-fuzz\] PASS seed=(\d+) steps=(\d+) frames=(\d+)")


class MockHostState:
    def __init__(self) -> None:
        self.lock = threading.Lock()
        self.direct_enabled = False
        self.direct_port = 7444
        self.direct_token = "a8f3c92e1b4d7065"
        self.token_seq = 0
        self.status_hits = 0
        self.direct_toggles = 0
        self.direct_rotates = 0


def start_mock_host(state: MockHostState) -> tuple[http.server.ThreadingHTTPServer, int]:
    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt: str, *args: object) -> None:
            return

        def _send_json(self, code: int, payload: dict[str, object]) -> None:
            raw = json.dumps(payload).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(raw)

        def do_GET(self) -> None:
            if self.path.startswith("/api/status"):
                with state.lock:
                    state.status_hits += 1
                    payload = {
                        "name": "omarchy-fuzz-host",
                        "url": "https://omarchy-fuzz-host.tail9a2f.ts.net:7443",
                        "connections": 0,
                        "direct": {
                            "enabled": state.direct_enabled,
                            "port": state.direct_port,
                            "token": state.direct_token,
                        },
                        "update": {"current": "1.3.0-dev"},
                        "displays": [{"id": "eDP-1", "isVirtual": False, "headless": False}],
                    }
                self._send_json(200, payload)
                return
            self._send_json(404, {"error": "not found"})

        def do_POST(self) -> None:
            length = int(self.headers.get("Content-Length", "0") or "0")
            body = self.rfile.read(max(0, min(length, 65536)))
            if self.path.startswith("/api/direct"):
                try:
                    data = json.loads(body.decode("utf-8") or "{}")
                except json.JSONDecodeError:
                    self._send_json(400, {"error": "invalid json"})
                    return
                with state.lock:
                    if isinstance(data.get("enabled"), bool):
                        state.direct_enabled = data["enabled"]
                        state.direct_toggles += 1
                    if data.get("rotate") is True:
                        state.token_seq += 1
                        state.direct_token = f"rot{state.token_seq:013x}"
                        state.direct_rotates += 1
                    payload = {
                        "enabled": state.direct_enabled,
                        "port": state.direct_port,
                        "token": state.direct_token,
                    }
                self._send_json(200, payload)
                return
            self._send_json(404, {"error": "not found"})

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    port = int(server.server_address[1])
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return server, port


def read_proc_metrics(pid: int) -> tuple[int, int] | None:
    try:
        fd_count = len(os.listdir(f"/proc/{pid}/fd"))
        rss_kb = 0
        with open(f"/proc/{pid}/status", "r", encoding="utf-8") as fh:
            for line in fh:
                if line.startswith("VmRSS:"):
                    parts = line.split()
                    if len(parts) >= 2:
                        rss_kb = int(parts[1])
                    break
        return fd_count, rss_kb
    except (FileNotFoundError, ProcessLookupError, PermissionError, ValueError):
        return None


def detect_hyprland_sig(env: dict[str, str]) -> str | None:
    if env.get("HYPRLAND_INSTANCE_SIGNATURE"):
        return env["HYPRLAND_INSTANCE_SIGNATURE"]
    xdg_rt = env.get("XDG_RUNTIME_DIR") or f"/run/user/{os.getuid()}"
    hypr_dir = Path(xdg_rt) / "hypr"
    if not hypr_dir.is_dir():
        return None
    entries = sorted(p.name for p in hypr_dir.iterdir() if p.is_dir())
    return entries[0] if entries else None


def hypr_window_exists(pid: int, env: dict[str, str]) -> bool:
    if not shutil.which("hyprctl") or not env.get("HYPRLAND_INSTANCE_SIGNATURE"):
        return False
    try:
        out = subprocess.check_output(
            ["hyprctl", "clients", "-j"],
            env=env,
            stderr=subprocess.DEVNULL,
            timeout=2.0,
            text=True,
        )
        clients = json.loads(out)
        return any(int(c.get("pid", -1)) == pid for c in clients)
    except Exception:
        return False


def hypr_close_window(pid: int, env: dict[str, str]) -> bool:
    if not shutil.which("hyprctl") or not env.get("HYPRLAND_INSTANCE_SIGNATURE"):
        return False
    try:
        r = subprocess.run(
            ["hyprctl", "dispatch", "closewindow", f"pid:{pid}"],
            env=env,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            timeout=2.0,
            check=False,
        )
        return r.returncode == 0
    except Exception:
        return False


def kill_process_group(pid: int, sig: int) -> None:
    try:
        os.killpg(pid, sig)
    except (ProcessLookupError, PermissionError):
        pass


def build_isolated_env(tmp_dir: Path) -> dict[str, str]:
    env = os.environ.copy()
    cfg_dir = tmp_dir / "config"
    bin_dir = tmp_dir / "bin"
    cfg_dir.mkdir(parents=True, exist_ok=True)
    bin_dir.mkdir(parents=True, exist_ok=True)

    stub_tools = (
        "wl-copy",
        "xdg-open",
        "omarchy-launch-webapp",
        "google-chrome-stable",
        "google-chrome",
        "chromium",
        "brave",
        "notify-send",
        "xdg-terminal-exec",
        "ghostty",
        "alacritty",
        "kitty",
        "foot",
        "wezterm",
        "konsole",
        "gnome-terminal",
        "xterm",
        "claude",
        "codex",
        "opencode",
        "gemini",
        "copilot",
    )
    for tool in stub_tools:
        stub = bin_dir / tool
        if tool == "omarchy-launch-webapp":
            stub.write_text(
                f"#!/bin/sh\nprintf '%s\\n' \"$1\" >> '{tmp_dir / 'webapp_launches.log'}'\nexit 0\n",
                encoding="utf-8",
            )
        else:
            stub.write_text("#!/bin/sh\ncat >/dev/null 2>&1 || true\nexit 0\n", encoding="utf-8")
        stub.chmod(stub.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)

    env["XDG_CONFIG_HOME"] = str(cfg_dir)
    env["PATH"] = f"{bin_dir}:{env.get('PATH', '')}"
    env["TAILREMOTE_PANEL_TRACE_MAPPED"] = "1"
    env["TAILREMOTE_PANEL_NO_PEER_PROBE"] = "1"
    sig = detect_hyprland_sig(env)
    if sig:
        env["HYPRLAND_INSTANCE_SIGNATURE"] = sig
    return env


def run_l1_lifecycle(
    binary: Path,
    mock_port: int,
    cycles: int,
    env: dict[str, str],
    state: MockHostState,
    deadline: float,
) -> dict[str, object]:
    t0 = time.monotonic()
    has_hypr = bool(shutil.which("hyprctl") and env.get("HYPRLAND_INSTANCE_SIGNATURE"))
    fd_samples: list[int] = []
    rss_samples: list[int] = []
    status_before = state.status_hits

    for idx in range(cycles):
        if time.monotonic() >= deadline:
            raise RuntimeError(f"L1 timed out before cycle {idx + 1}/{cycles}")
        with tempfile.TemporaryFile(mode="w+b") as out_f, tempfile.TemporaryFile(mode="w+b") as err_f:
            proc = subprocess.Popen(
                [str(binary), "panel", "--port", str(mock_port)],
                env=env,
                stdout=out_f,
                stderr=err_f,
                start_new_session=True,
            )
            try:
                mapped = False
                wait_deadline = min(time.monotonic() + 3.0, deadline)
                while time.monotonic() < wait_deadline:
                    if proc.poll() is not None:
                        break
                    if has_hypr:
                        if hypr_window_exists(proc.pid, env):
                            mapped = True
                            break
                        time.sleep(0.025)
                    else:
                        out_f.seek(0)
                        if b"[panel] mapped\n" in out_f.read():
                            mapped = True
                            break
                        time.sleep(0.025)

                if proc.poll() is not None:
                    proc.wait(timeout=2.0)
                    out_f.seek(0)
                    err_f.seek(0)
                    out = out_f.read().decode("utf-8", errors="replace")
                    err = err_f.read().decode("utf-8", errors="replace")
                    raise RuntimeError(
                        f"L1 cycle {idx + 1}/{cycles} exited early (rc={proc.returncode}): {(err or out).strip()}"
                    )
                if not mapped:
                    raise RuntimeError(f"L1 cycle {idx + 1}/{cycles} Wayland window did not map before timeout")

                time.sleep(min(0.05, max(0.0, deadline - time.monotonic())))
                metrics = read_proc_metrics(proc.pid)
                if metrics is not None:
                    fd_samples.append(metrics[0])
                    rss_samples.append(metrics[1])

                if proc.poll() is not None:
                    raise RuntimeError(
                        f"L1 cycle {idx + 1}/{cycles} exited before close (rc={proc.returncode})"
                    )

                closed = False
                if has_hypr and (idx % 2 == 0):
                    closed = hypr_close_window(proc.pid, env)
                if not closed:
                    kill_process_group(proc.pid, signal.SIGTERM)

                rem = max(0.05, deadline - time.monotonic())
                try:
                    proc.wait(timeout=min(4.0, rem))
                except subprocess.TimeoutExpired:
                    method = "closewindow" if closed else "SIGTERM"
                    raise RuntimeError(f"L1 cycle {idx + 1}/{cycles} did not exit after {method}")
            finally:
                if proc.poll() is None:
                    kill_process_group(proc.pid, signal.SIGKILL)
                    proc.wait(timeout=2.0)
                else:
                    kill_process_group(proc.pid, signal.SIGKILL)

            out_f.seek(0)
            err_f.seek(0)
            out = out_f.read().decode("utf-8", errors="replace")
            err = err_f.read().decode("utf-8", errors="replace")
            if proc.returncode != 0:
                raise RuntimeError(
                    f"L1 cycle {idx + 1}/{cycles} non-zero exit (rc={proc.returncode}): {(err or out).strip()}"
                )
            if FATAL_RE.search(err) or FATAL_RE.search(out):
                raise RuntimeError(f"L1 cycle {idx + 1}/{cycles} fatal output: {(err or out).strip()}")

    if not fd_samples:
        raise RuntimeError("L1 failed to collect /proc/<pid>/fd samples")

    fd_delta = max(fd_samples) - min(fd_samples)
    rss_delta_kb = max(rss_samples) - min(rss_samples)
    status_delta = state.status_hits - status_before

    if fd_delta > 4:
        raise RuntimeError(f"L1 FD instability: min={min(fd_samples)} max={max(fd_samples)} delta={fd_delta}")
    if rss_delta_kb > 24576:
        raise RuntimeError(f"L1 RSS instability: min={min(rss_samples)}KiB max={max(rss_samples)}KiB")
    if status_delta < cycles:
        raise RuntimeError(f"L1 expected >= {cycles} /api/status hits, got {status_delta}")

    return {
        "cycles": cycles,
        "elapsed_s": time.monotonic() - t0,
        "fd_min": min(fd_samples),
        "fd_max": max(fd_samples),
        "fd_delta": fd_delta,
        "rss_min_kb": min(rss_samples),
        "rss_max_kb": max(rss_samples),
        "rss_delta_kb": rss_delta_kb,
        "status_hits": status_delta,
    }


def run_l2_fuzz(
    binary: Path,
    mock_port: int,
    seed: int,
    total_steps: int,
    env: dict[str, str],
    state: MockHostState,
    deadline: float,
) -> dict[str, object]:
    t0 = time.monotonic()
    if total_steps >= 3:
        reopen_steps = max(1, total_steps // 10)
        primary_steps = total_steps - 2 * reopen_steps
        sessions = [
            (seed, primary_steps),
            (seed ^ 0x1111, reopen_steps),
            (seed ^ 0x2222, reopen_steps),
        ]
    else:
        sessions = [(seed, total_steps)]

    total_done = 0
    total_frames = 0
    primary_sampled = False
    start_fd = end_fd = peak_fd = 0
    start_rss = end_rss = peak_rss = 0
    toggles_before = state.direct_toggles
    rotates_before = state.direct_rotates

    for s_idx, (s_seed, s_steps) in enumerate(sessions):
        if time.monotonic() >= deadline:
            raise RuntimeError(f"L2 timed out before session {s_idx + 1}/{len(sessions)}")
        s_fds: list[int] = []
        s_rss: list[int] = []
        with tempfile.TemporaryFile(mode="w+b") as out_f, tempfile.TemporaryFile(mode="w+b") as err_f:
            proc = subprocess.Popen(
                [
                    str(binary),
                    "panel",
                    "--port",
                    str(mock_port),
                    "--fuzz-seed",
                    str(s_seed),
                    "--fuzz-steps",
                    str(s_steps),
                ],
                env=env,
                stdout=out_f,
                stderr=err_f,
                start_new_session=True,
            )
            try:
                while proc.poll() is None:
                    m = read_proc_metrics(proc.pid)
                    if m is not None:
                        s_fds.append(m[0])
                        s_rss.append(m[1])
                    if time.monotonic() >= deadline:
                        kill_process_group(proc.pid, signal.SIGKILL)
                        raise RuntimeError(f"L2 session {s_idx + 1} exceeded total timeout budget")
                    time.sleep(0.015)
                rem = max(0.05, deadline - time.monotonic())
                proc.wait(timeout=min(3.0, rem))
            finally:
                if proc.poll() is None:
                    kill_process_group(proc.pid, signal.SIGKILL)
                    proc.wait(timeout=2.0)
                else:
                    kill_process_group(proc.pid, signal.SIGKILL)
            out_f.seek(0)
            err_f.seek(0)
            out = out_f.read().decode("utf-8", errors="replace")
            err = err_f.read().decode("utf-8", errors="replace")

        if proc.returncode != 0:
            raise RuntimeError(
                f"L2 session {s_idx + 1} failed (rc={proc.returncode}): {(err or out).strip()}"
            )
        if FATAL_RE.search(err or "") or FATAL_RE.search(out or ""):
            raise RuntimeError(f"L2 session {s_idx + 1} fatal output: {(err or out).strip()}")

        match = PASS_RE.search(out or "")
        if not match:
            raise RuntimeError(f"L2 session {s_idx + 1} missing PASS marker in stdout: {(out or '').strip()}")
        done_seed = int(match.group(1))
        done_steps = int(match.group(2))
        done_frames = int(match.group(3))
        if done_seed != s_seed or done_steps != s_steps or done_frames <= 0:
            raise RuntimeError(
                f"L2 session {s_idx + 1} unexpected marker: "
                f"seed={done_seed}/{s_seed}, steps={done_steps}/{s_steps}, frames={done_frames}"
            )

        total_done += done_steps
        total_frames += done_frames
        if s_idx == 0:
            if len(s_fds) < 2 or len(s_rss) < 2:
                raise RuntimeError(
                    f"L2 collected insufficient /proc/<pid> samples: fd={len(s_fds)}, rss={len(s_rss)}"
                )
            steady = [(f, r) for f, r in zip(s_fds, s_rss) if f >= 5 and r >= 8192]
            samples = steady if len(steady) >= 2 else list(zip(s_fds, s_rss))
            start_fd, start_rss = samples[0]
            end_fd, end_rss = samples[-1]
            peak_fd = max(f for f, _ in samples)
            peak_rss = max(r for _, r in samples)
            primary_sampled = True

    if not primary_sampled:
        raise RuntimeError("L2 failed to record primary session resource samples")

    fd_delta = end_fd - start_fd
    rss_delta_kb = end_rss - start_rss
    direct_toggles = state.direct_toggles - toggles_before
    direct_rotates = state.direct_rotates - rotates_before

    if total_done < 200:
        raise RuntimeError(f"L2 executed only {total_done} steps (< 200)")
    if fd_delta > 4 or (peak_fd - start_fd) > 8:
        raise RuntimeError(f"L2 FD leak detected: start={start_fd} peak={peak_fd} end={end_fd}")
    if rss_delta_kb > 32768:
        raise RuntimeError(f"L2 RSS growth exceeded 32 MiB: start={start_rss}KiB end={end_rss}KiB")
    if direct_toggles <= 0:
        raise RuntimeError("L2 did not exercise Direct Network toggle endpoint")
    launch_log = Path(env["XDG_CONFIG_HOME"]).parent / "webapp_launches.log"
    webapp_launches = [
        line.strip() for line in launch_log.read_text(encoding="utf-8").splitlines() if line.strip()
    ] if launch_log.is_file() else []
    if not webapp_launches or not all(u.startswith("https://") for u in webapp_launches):
        raise RuntimeError(f"L2 expected valid https:// peer Connect launches, got {webapp_launches!r}")

    return {
        "sessions": len(sessions),
        "steps": total_done,
        "frames": total_frames,
        "elapsed_s": time.monotonic() - t0,
        "fd_start": start_fd,
        "fd_peak": peak_fd,
        "fd_end": end_fd,
        "fd_delta": fd_delta,
        "rss_start_kb": start_rss,
        "rss_peak_kb": peak_rss,
        "rss_end_kb": end_rss,
        "rss_delta_kb": rss_delta_kb,
        "direct_toggles": direct_toggles,
        "direct_rotates": direct_rotates,
        "webapp_launches": len(webapp_launches),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Linux Wayland Hub UI L1+L2 Smoke & Seeded Fuzzer.")
    parser.add_argument("--bin", default="/tmp/tailremote-build/tailremote", help="Path to tailremote binary")
    parser.add_argument("--l1-cycles", type=int, default=DEFAULT_L1_CYCLES, help="L1 open/close cycle count")
    parser.add_argument("--l2-steps", type=int, default=DEFAULT_L2_STEPS, help="L2 seeded fuzz action count")
    parser.add_argument("--seed", type=int, default=DEFAULT_SEED, help="Deterministic 64-bit PRNG seed")
    parser.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT_S, help="Total timeout budget in seconds")
    parser.add_argument("--mode", choices=("all", "l1", "l2"), default="all", help="Layers to execute")
    ns = parser.parse_args()

    binary = Path(ns.bin).resolve()
    if not binary.is_file():
        sys.stderr.write(f"FAIL: tailremote binary not found at {binary}\n")
        return 1
    if not os.environ.get("WAYLAND_DISPLAY"):
        sys.stderr.write("FAIL: WAYLAND_DISPLAY is not set\n")
        return 1
    if ns.mode in ("all", "l2") and ns.l2_steps < 200:
        sys.stderr.write(f"FAIL: --l2-steps must be >= 200 (got {ns.l2_steps})\n")
        return 1
    if not math.isfinite(ns.timeout) or ns.timeout <= 0:
        sys.stderr.write(f"FAIL: --timeout must be a finite number > 0 (got {ns.timeout})\n")
        return 1

    state = MockHostState()
    server, mock_port = start_mock_host(state)
    tmp_dir = Path(tempfile.mkdtemp(prefix="tailremote-linux-panel-test-"))
    env = build_isolated_env(tmp_dir)
    t_total = time.monotonic()
    deadline = t_total + ns.timeout

    try:
        if ns.mode in ("all", "l1"):
            print(f"==> L1: Linux Wayland Panel Lifecycle Smoke ({ns.l1_cycles}x open/close)")
            l1 = run_l1_lifecycle(binary, mock_port, ns.l1_cycles, env, state, deadline)
            print(
                f"    L1 PASS: cycles={l1['cycles']}/{l1['cycles']} "
                f"fd={l1['fd_min']}..{l1['fd_max']} (delta={l1['fd_delta']}) "
                f"rss={l1['rss_min_kb']}..{l1['rss_max_kb']}KiB (delta={l1['rss_delta_kb']}KiB) "
                f"status_hits={l1['status_hits']} ({l1['elapsed_s']:.2f}s)"
            )

        if ns.mode in ("all", "l2"):
            print(f"==> L2: Linux Wayland Panel Seeded Fuzzer (seed={ns.seed}, steps={ns.l2_steps})")
            l2 = run_l2_fuzz(binary, mock_port, ns.seed, ns.l2_steps, env, state, deadline)
            print(
                f"    L2 PASS: sessions={l2['sessions']} steps={l2['steps']} frames={l2['frames']} "
                f"fd={l2['fd_start']}->{l2['fd_end']} (peak={l2['fd_peak']}, delta={l2['fd_delta']:+d}) "
                f"rss={l2['rss_start_kb']}->{l2['rss_end_kb']}KiB "
                f"(peak={l2['rss_peak_kb']}KiB, delta={l2['rss_delta_kb']:+d}KiB) "
                f"direct_toggles={l2['direct_toggles']} direct_rotates={l2['direct_rotates']} "
                f"({l2['elapsed_s']:.2f}s)"
            )
    except Exception as exc:
        sys.stderr.write(f"FAIL: {exc}\n")
        return 1
    finally:
        server.shutdown()
        server.server_close()
        shutil.rmtree(tmp_dir, ignore_errors=True)

    total_elapsed = time.monotonic() - t_total
    if total_elapsed > ns.timeout:
        sys.stderr.write(f"FAIL: total runtime {total_elapsed:.2f}s exceeded {ns.timeout:.1f}s budget\n")
        return 1
    print(f"Linux Wayland Panel L1+L2 PASS (total {total_elapsed:.2f}s, 0 crashes).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
