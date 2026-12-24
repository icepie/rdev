#!/usr/bin/env python3
"""Cross-platform pre-release E2E smoke gate for TailRemote.

Verifies release-blocking invariants against a running TailRemote host
using Headless Chrome over CDP (zero third-party Python dependencies):

  1. Page & Assets  - 0 JS console.error / pageerror and 0 HTTP >= 400 responses
  2. Video WebRTC   - inbound-rtp video framesDecoded >= 15,
                      frameWidth >= min(1280, expected_pixel_width), and
                      /api/status displays has >= 1 display with positive dimensions
  3. Audio 440Hz    - inbound-rtp audio delta packets >= 20, bytes >= 1000,
                      energy > 0.001 (or audioLevel > 0.01), and Web Audio
                      AnalyserNode FFT peak within 440 Hz +/- 35 Hz
  4. Binary Input   - DataChannel opens, sends a 10-byte 0x01 mouse-move frame
                      cleanly without DataChannel error or session drop, and
                      keeps the stage cursor visible (embedded or CSS != none)
  4b. Video Cadence - 2.0s 1px 0x01 mouse oscillation while sampling rVFC
                      presentationTime deltas (presented >= 15, max_gap <= 500ms)
  5. CLI 0-JSON     - `tailremote status` exits 0 with human-readable output
                      (local host or `--cli <path>`)
  6. Virtual /mode  - Phone-aspect virtual display `/mode` request succeeds
                      without dropping the session (capability-guarded)
  7. Clipboard      - Optional (`--clipboard`): `/api/clipboard` text + live
                      paste-sync preservation (plus native HTML & PNG on local hosts)

Usage:
  python3 tests/e2e/release_smoke.py --url http://127.0.0.1:17581
  python3 tests/e2e/release_smoke.py --url https://<host>.ts.net:7443 --skip-audio-tone
  python3 tests/e2e/release_smoke.py --url https://<host>.ts.net:7443 --tone-cmd "ssh host ..."
"""

from __future__ import annotations

import argparse
import json
import os
import platform
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
import urllib.request
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Callable

if __package__:
    from .smoke import CheckResult, is_loopback_url
    from .smoke.audio import run_audio_smoke
    from .smoke.cdp import CDPClient
    from .smoke.clipboard import run_clipboard_smoke
    from .smoke.video_cadence import run_video_cadence_smoke
    from .smoke.virtual_display import run_virtual_display_smoke
    from .smoke.web_harness import find_chrome, launch_chrome
else:
    from smoke import CheckResult, is_loopback_url
    from smoke.audio import run_audio_smoke
    from smoke.cdp import CDPClient
    from smoke.clipboard import run_clipboard_smoke
    from smoke.video_cadence import run_video_cadence_smoke
    from smoke.virtual_display import run_virtual_display_smoke
    from smoke.web_harness import find_chrome, launch_chrome


def _read_local_key() -> str | None:
    candidates: list[Path] = []
    override = os.environ.get("TAILREMOTE_SETTINGS_PATH")
    if override:
        candidates.append(Path(override).parent / "local.key")
    system = platform.system()
    if system == "Darwin":
        candidates.append(Path.home() / "Library/Application Support/TailRemote/local.key")
    elif system == "Windows":
        prog_data = os.environ.get("PROGRAMDATA", r"C:\ProgramData")
        candidates.append(Path(prog_data) / "TailRemote" / "local.key")
    else:
        xdg = os.environ.get("XDG_CONFIG_HOME")
        base = Path(xdg) if xdg else (Path.home() / ".config")
        candidates.append(base / "tailremote" / "local.key")
    for path in candidates:
        try:
            if path.is_symlink() or not path.is_file():
                continue
            key = path.read_text(encoding="utf-8").strip()
            if len(key) == 64 and all(c in "0123456789abcdef" for c in key):
                return key
        except OSError:
            continue
    return None


def _http_json(url: str, *, method: str = "GET", body: dict[str, Any] | None = None, origin: str | None = None) -> dict[str, Any]:
    headers = {"Accept": "application/json"}
    data = None
    if is_loopback_url(url):
        local_key = _read_local_key()
        if local_key:
            headers["X-TailRemote-Local"] = local_key
    if origin:
        headers["Origin"] = origin
    if body is not None:
        headers["Content-Type"] = "application/json"
        data = json.dumps(body).encode("utf-8")
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    with urllib.request.urlopen(req, timeout=8.0) as resp:
        return json.loads(resp.read().decode("utf-8"))


def resolve_viewer_target(url: str) -> tuple[str, Callable[[], None]]:
    """Resolve the viewer URL and return a callback to restore local Direct Network settings."""
    noop: Callable[[], None] = lambda: None
    if not is_loopback_url(url):
        return url, noop

    parsed = urllib.parse.urlparse(url)
    origin = f"{parsed.scheme}://{parsed.netloc}"
    try:
        status = _http_json(f"{origin}/api/status")
    except Exception:
        return url, noop

    if not (status.get("sameDevice") and status.get("localSettings")):
        return url, noop

    direct = status.get("direct") or {}
    was_enabled = bool(direct.get("enabled"))

    def restore() -> None:
        if not was_enabled:
            try:
                _http_json(
                    f"{origin}/api/direct",
                    method="POST",
                    body={"enabled": False},
                    origin=origin,
                )
            except Exception:
                pass

    mutated = False
    try:
        if not was_enabled or not direct.get("listening"):
            mutated = True
            direct = _http_json(
                f"{origin}/api/direct",
                method="POST",
                body={"enabled": True},
                origin=origin,
            )

        urls = direct.get("urls") or []
        if not urls and direct.get("port") and direct.get("token"):
            urls = [f"http://127.0.0.1:{direct['port']}/?token={direct['token']}"]
        if not urls:
            raise RuntimeError(
                "Local host has sameDevice=true and no Direct Network URLs available after enabling /api/direct."
            )
    except Exception:
        if mutated:
            restore()
        raise

    return str(urls[0]), restore


# ---------------------------------------------------------------------------
# Preload instrumentation injected before page scripts run
# ---------------------------------------------------------------------------

PRELOAD_SCRIPT = r"""
(() => {
  window.__smoke = {
    pointerSeq: 0,
    peer: null,
    sessionId: null,
    channels: {},
    channelErrors: [],
    channelCloses: [],
  };

  const origFetch = window.fetch.bind(window);
  window.fetch = async (...args) => {
    const resp = await origFetch(...args);
    try {
      const url = typeof args[0] === 'string' ? args[0] : (args[0]?.url || '');
      if (url.includes('/api/offer') && resp.ok) {
        const body = await resp.clone().json();
        const sid = body?.sessionID || body?.id;
        if (typeof sid === 'string' && sid) {
          window.__smoke.sessionId = sid;
        }
      }
    } catch (_) {}
    return resp;
  };

  const BasePC = window.RTCPeerConnection;
  window.RTCPeerConnection = class SmokeRTCPeerConnection extends BasePC {
    constructor(...args) {
      super(...args);
      window.__smoke.peer = this;
    }
    createDataChannel(label, options) {
      const ch = super.createDataChannel(label, options);
      window.__smoke.channels[label] = ch;
      ch.addEventListener('error', (ev) => {
        window.__smoke.channelErrors.push({ label, message: ev?.error?.message || String(ev?.message || ev) });
      });
      ch.addEventListener('close', () => {
        window.__smoke.channelCloses.push(label);
      });
      return ch;
    }
  };
})();
"""


@dataclass
class PageDiagnostics:
    console_errors: list[str] = field(default_factory=list)
    page_errors: list[str] = field(default_factory=list)
    http_errors: list[str] = field(default_factory=list)
    lock: threading.Lock = field(default_factory=threading.Lock)

    def handle_event(self, method: str, params: dict[str, Any]) -> None:
        if method == "Runtime.exceptionThrown":
            details = params.get("exceptionDetails") or {}
            text = (details.get("exception") or {}).get("description") or details.get("text") or "Uncaught exception"
            with self.lock:
                self.page_errors.append(str(text).splitlines()[0][:200])
        elif method == "Runtime.consoleAPICalled":
            if params.get("type") == "error":
                args = params.get("args") or []
                parts = []
                for a in args:
                    if "value" in a:
                        parts.append(str(a["value"]))
                    elif "description" in a:
                        parts.append(str(a["description"]))
                msg = " ".join(parts) or "console.error"
                with self.lock:
                    self.console_errors.append(msg.splitlines()[0][:200])
        elif method == "Network.responseReceived":
            resp = params.get("response") or {}
            status = int(resp.get("status") or 0)
            url = str(resp.get("url") or "")
            if status >= 400:
                with self.lock:
                    self.http_errors.append(f"HTTP {status} {url}")


# ---------------------------------------------------------------------------
# Main smoke runner
# ---------------------------------------------------------------------------

RELEASE_CHROME_FLAGS = [
    "--window-size=1920,1080",
    "--autoplay-policy=no-user-gesture-required",
    "--ignore-certificate-errors",
    "--disable-background-timer-throttling",
]


def run_smoke(args: argparse.Namespace) -> list[CheckResult]:
    chrome_path = find_chrome(args.chrome)
    profile_dir = Path(tempfile.mkdtemp(prefix="tailremote-smoke-"))
    temp_wav = profile_dir / "tone_440hz.wav"
    chrome_proc: subprocess.Popen[bytes] | None = None
    cdp: CDPClient | None = None
    restore_direct: Callable[[], None] = lambda: None
    results: list[CheckResult] = []

    try:
        target_url, restore_direct = resolve_viewer_target(args.url)
        chrome_proc, ws_url = launch_chrome(
            chrome_path,
            profile_dir,
            headed=args.headed,
            extra_flags=RELEASE_CHROME_FLAGS,
            startup_timeout=15.0,
        )
        cdp = CDPClient(ws_url)

        targets = cdp.call("Target.getTargets").get("targetInfos") or []
        page_target = next((t for t in targets if t.get("type") == "page"), None)
        if not page_target:
            raise RuntimeError("No page target found in Chrome")
        session_id = cdp.call(
            "Target.attachToTarget",
            {"targetId": page_target["targetId"], "flatten": True},
        )["sessionId"]

        diag = PageDiagnostics()
        cdp.on_event(diag.handle_event)

        cdp.call("Page.enable", session_id=session_id)
        cdp.call("Runtime.enable", session_id=session_id)
        cdp.call("Network.enable", session_id=session_id)
        cdp.call("Page.addScriptToEvaluateOnNewDocument", {"source": PRELOAD_SCRIPT}, session_id=session_id)

        load_event = threading.Event()

        def on_load(method: str, _params: dict[str, Any]) -> None:
            if method == "Page.loadEventFired":
                load_event.set()

        cdp.on_event(on_load)
        cdp.call("Page.navigate", {"url": target_url}, session_id=session_id)
        load_event.wait(timeout=args.timeout)

        # Wait for WebRTC before checking page diagnostics.
        deadline = time.monotonic() + args.timeout
        video_stats: dict[str, Any] = {}
        while time.monotonic() < deadline:
            video_stats = cdp.evaluate(
                """(async () => {
                  const pc = window.__smoke?.peer;
                  if (!pc) return { state: 'no-peer' };
                  const stats = await pc.getStats();
                  let v = null;
                  for (const s of stats.values()) {
                    if (s.type === 'inbound-rtp' && s.kind === 'video') { v = s; break; }
                  }
                  const ch = window.__smoke.channels.mouse;
                  if (ch?.readyState === 'open' && Number(v?.framesDecoded) > 0) {
                    const buf = new ArrayBuffer(10);
                    const v = new DataView(buf);
                    const seq = ++window.__smoke.pointerSeq;
                    v.setUint8(0, 1);
                    v.setUint16(2, seq % 2 ? 32768 : 33024, true);
                    v.setUint16(4, 32768, true);
                    v.setUint32(6, seq, true);
                    ch.send(buf);
                  }
                  const codec = v?.codecId ? stats.get(v.codecId)?.mimeType : null;
                  const el = document.querySelector('video');
                  return {
                    state: pc.connectionState,
                    iceState: pc.iceConnectionState,
                    framesDecoded: v?.framesDecoded || 0,
                    frameWidth: v?.frameWidth || el?.videoWidth || 0,
                    frameHeight: v?.frameHeight || el?.videoHeight || 0,
                    codec: codec || 'unknown',
                  };
                })()""",
                session_id,
            ) or {}
            if (
                video_stats.get("state") == "connected"
                and (video_stats.get("framesDecoded") or 0) >= 15
                and (video_stats.get("frameWidth") or 0) > 0
            ):
                break
            time.sleep(0.25)

        time.sleep(0.3)

        # ---- Check 1: Page & Assets ----
        with diag.lock:
            n_console = len(diag.console_errors)
            n_page = len(diag.page_errors)
            n_http = len(diag.http_errors)
            sample_errs = (diag.http_errors + diag.page_errors + diag.console_errors)[:3]
        c1_ok = (n_console == 0 and n_page == 0 and n_http == 0)
        c1_detail = f"console.error={n_console}, pageerror={n_page}, http>=400={n_http}"
        if sample_errs:
            c1_detail += f" ({'; '.join(sample_errs)})"
        results.append(CheckResult("1. Page & Assets", c1_ok, c1_detail))

        # ---- Check 2: Video WebRTC ----
        expected_pixel_width = 1280
        display_count = 0
        valid_display_count = 0
        try:
            display_info = cdp.evaluate(
                """(async () => {
                  const resp = await fetch('/api/status', { cache: 'no-store' });
                  if (!resp.ok) return null;
                  const data = await resp.json();
                  const displays = Array.isArray(data?.displays) ? data.displays : [];
                  const validDisplays = displays.filter(d =>
                    Number(d?.width) > 0 &&
                    Number(d?.height) > 0 &&
                    Number(d?.pixelWidth) > 0 &&
                    Number(d?.pixelHeight) > 0
                  );
                  const parts = location.pathname.split('/');
                  const routeId = parts[1] === 'display' ? decodeURIComponent(parts[2] || '') : null;
                  const active = (routeId && displays.find(d => d.id === routeId))
                    || displays.find(d => d.primary)
                    || displays[0];
                  return {
                    displayCount: displays.length,
                    validDisplayCount: validDisplays.length,
                    pixelWidth: active ? (active.pixelWidth || active.width || 0) : 0,
                  };
                })()""",
                session_id,
            ) or {}
            display_count = int(display_info.get("displayCount") or 0)
            valid_display_count = int(display_info.get("validDisplayCount") or 0)
            pw = int(display_info.get("pixelWidth") or 0)
            if pw > 0:
                expected_pixel_width = pw
        except Exception:
            pass

        min_width = min(1280, expected_pixel_width)
        frames_decoded = int(video_stats.get("framesDecoded") or 0)
        frame_w = int(video_stats.get("frameWidth") or 0)
        frame_h = int(video_stats.get("frameHeight") or 0)
        conn_state = str(video_stats.get("state") or "unknown")
        codec = str(video_stats.get("codec") or "unknown")
        c2_ok = (
            conn_state == "connected"
            and frames_decoded >= 15
            and frame_w >= min_width
            and valid_display_count >= 1
        )
        c2_detail = (
            f"state={conn_state}, framesDecoded={frames_decoded}, "
            f"resolution={frame_w}x{frame_h} (minWidth>={min_width}), codec={codec}, "
            f"displays={valid_display_count}/{display_count}"
        )
        results.append(CheckResult("2. Video WebRTC", c2_ok, c2_detail))

        # ---- Check 3: Audio 440Hz E2E ----
        results.append(run_audio_smoke(cdp, session_id, args, temp_wav))

        # ---- Check 4: Binary Input ----
        dc_deadline = time.monotonic() + 8.0
        dc_state: dict[str, Any] = {}
        while time.monotonic() < dc_deadline:
            dc_state = cdp.evaluate(
                """(() => {
                  const s = window.__smoke;
                  return {
                    input: s?.channels?.input?.readyState || 'missing',
                    mouse: s?.channels?.mouse?.readyState || 'missing',
                    conn: s?.peer?.connectionState || 'missing',
                  };
                })()""",
                session_id,
            ) or {}
            if dc_state.get("input") == "open" and dc_state.get("mouse") == "open":
                break
            time.sleep(0.15)

        input_res = cdp.evaluate(
            """(async () => {
              const s = window.__smoke;
              const ch = s?.channels?.input;
              if (!ch || ch.readyState !== 'open') {
                return { ok: false, reason: 'input DataChannel not open: ' + (ch?.readyState || 'missing') };
              }
              const mouseCh = s?.channels?.mouse || null;
              if (!mouseCh || mouseCh.readyState !== 'open') {
                return { ok: false, reason: 'mouse DataChannel not open: ' + (mouseCh?.readyState || 'missing') };
              }
              const errBefore = s.channelErrors.length;
              const closeBefore = s.channelCloses.length;
              const sendMove = (target, x, y, seq) => {
                const buf = new ArrayBuffer(10);
                const view = new DataView(buf);
                view.setUint8(0, 0x01);
                view.setUint8(1, 0x00);
                view.setUint16(2, x, true);
                view.setUint16(4, y, true);
                view.setUint32(6, ++s.pointerSeq, true);
                target.send(buf);
              };
              const readCursor = () => {
                const st = document.getElementById('stage');
                const embedded = !!st?.classList.contains('cursor-embedded');
                const css = st ? getComputedStyle(st).cursor : 'missing';
                return { embedded, css, visible: !!st && (embedded || css !== 'none') };
              };
              try {
                sendMove(ch, 32768, 32768, 1);
              } catch (e) {
                return { ok: false, reason: 'send threw: ' + (e?.message || String(e)) };
              }
              await new Promise(r => setTimeout(r, 350));
              let cur = readCursor();
              if (!cur.visible) {
                try {
                  sendMove(ch, 6553, 6553, 2);
                } catch (e) {
                  return { ok: false, reason: 'send threw: ' + (e?.message || String(e)) };
                }
                await new Promise(r => setTimeout(r, 350));
                cur = readCursor();
              }
              let mouseBurstSent = 0;
              try {
                sendMove(mouseCh, 32768, 32768, 10);
                sendMove(mouseCh, 36000, 32768, 11);
                sendMove(mouseCh, 32768, 36000, 12);
                mouseBurstSent = 3;
              } catch (e) {
                return { ok: false, reason: 'mouse burst threw: ' + (e?.message || String(e)) };
              }
              let jsonExtraSent = 0;
              try {
                ch.send(JSON.stringify({ type: 'text', text: ' ' }));
                ch.send(JSON.stringify({ type: 'magnify', phase: 'begin', x: 0.5, y: 0.5, amount: 0 }));
                ch.send(JSON.stringify({ type: 'magnify', phase: 'change', x: 0.5, y: 0.5, amount: 0 }));
                ch.send(JSON.stringify({ type: 'magnify', phase: 'end', x: 0.5, y: 0.5, amount: 0 }));
                jsonExtraSent = 4;
              } catch (e) {
                return { ok: false, reason: 'text/magnify send threw: ' + (e?.message || String(e)) };
              }
              await new Promise(r => setTimeout(r, 150));
              const newErrors = s.channelErrors.slice(errBefore);
              const newCloses = s.channelCloses.slice(closeBefore);
              const connAfter = s.peer?.connectionState || 'missing';
              const readyAfter = ch.readyState;
              const mouseAfter = mouseCh.readyState;
              const mouseOk = mouseAfter === 'open' && mouseBurstSent === 3 && jsonExtraSent === 4;
              return {
                ok: readyAfter === 'open' && mouseOk && connAfter === 'connected' && newErrors.length === 0 && newCloses.length === 0 && cur.visible,
                bytesSent: 10,
                opcode: '0x01',
                channelState: readyAfter,
                mouseState: mouseAfter,
                mouseBurstSent,
                jsonExtraSent,
                connState: connAfter,
                errors: newErrors.length,
                closes: newCloses.length,
                cursorEmbedded: cur.embedded,
                computedCursor: cur.css,
              };
            })()""",
            session_id,
        ) or {}

        c4_ok = bool(input_res.get("ok"))
        if "reason" in input_res:
            c4_detail = str(input_res["reason"])
        else:
            cursor_desc = "embedded" if input_res.get("cursorEmbedded") else str(input_res.get("computedCursor") or "missing")
            mouse_part = (
                f", mouse={input_res.get('mouseState')} (burst={input_res.get('mouseBurstSent')})"
                if input_res.get("mouseState") != "missing"
                else ""
            )
            c4_detail = (
                f"channel=input ({input_res.get('channelState')}){mouse_part}, "
                f"frame={input_res.get('bytesSent')}B ({input_res.get('opcode')}), "
                f"json={input_res.get('jsonExtraSent')}, "
                f"errors={input_res.get('errors')}, conn={input_res.get('connState')}, "
                f"cursor={cursor_desc}"
            )
        results.append(CheckResult("4. Binary Input", c4_ok, c4_detail))

        # ---- Check 4b: Video Cadence (rVFC) ----
        results.append(run_video_cadence_smoke(cdp, session_id))

        # ---- Check 5: CLI 0-JSON ----
        results.append(run_cli_smoke(args))

        # ---- Check 6: Virtual Display /mode ----
        results.append(run_virtual_display_smoke(cdp, session_id))

        # ---- Check 7 (optional): Clipboard Roundtrip & Preservation ----
        if args.clipboard:
            results.append(run_clipboard_smoke(cdp, session_id, args.url))

        return results
    finally:
        if cdp is not None:
            try:
                cdp.call("Browser.close", timeout=3.0)
            except Exception:
                pass
            cdp.close()
        if chrome_proc is not None and chrome_proc.poll() is None:
            try:
                chrome_proc.terminate()
                chrome_proc.wait(timeout=5.0)
            except Exception:
                try:
                    chrome_proc.kill()
                    chrome_proc.wait(timeout=3.0)
                except Exception:
                    pass
        try:
            temp_wav.unlink(missing_ok=True)
        except OSError:
            pass
        restore_direct()
        shutil.rmtree(profile_dir, ignore_errors=True)


def run_cli_smoke(args: argparse.Namespace) -> CheckResult:
    """Verify `tailremote status` outputs human-readable text (never raw JSON)."""
    if not args.cli and not is_loopback_url(args.url):
        return CheckResult(
            "5. CLI 0-JSON",
            True,
            "remote URL without --cli",
            skipped=True,
            status_label="SKIP",
        )

    cli_path = args.cli or shutil.which("tailremote")
    if not cli_path:
        return CheckResult("5. CLI 0-JSON", False, "tailremote binary not found on PATH (pass --cli)")

    try:
        proc = subprocess.run(
            [cli_path, "status"],
            capture_output=True,
            text=True,
            timeout=10.0,
        )
    except Exception as exc:
        return CheckResult("5. CLI 0-JSON", False, f"failed to run {cli_path} status: {exc}")

    stdout = proc.stdout or ""
    stripped = stdout.lstrip()
    required = ("Status:", "Displays:", "Sessions:", "Peers:")
    missing = [token for token in required if token not in stdout]
    is_json = stripped.startswith("{")
    ok = proc.returncode == 0 and not is_json and not missing

    if ok:
        detail = f"exit=0, human-readable ({'/'.join(t.rstrip(':') for t in required)})"
    else:
        reasons = []
        if proc.returncode != 0:
            err_line = (proc.stderr or stdout).strip().splitlines()[:1]
            reasons.append(f"exit={proc.returncode}" + (f" ({err_line[0][:120]})" if err_line else ""))
        if is_json:
            reasons.append("stdout starts with '{' (raw JSON)")
        if missing:
            reasons.append(f"missing {','.join(missing)}")
        detail = "; ".join(reasons)
    return CheckResult("5. CLI 0-JSON", ok, detail)


def print_summary(url: str, results: list[CheckResult], elapsed_s: float, expected_checks: int) -> None:
    print()
    print(f"TailRemote Pre-Release E2E Smoke Gate ({url}) [{elapsed_s:.2f}s]")
    print("-" * 92)
    print(f"{'CHECK':<22} {'STATUS':<8} DETAILS")
    print("-" * 92)
    for r in results:
        if r.status_label:
            status = r.status_label
        else:
            status = "PASS" if r.passed else "FAIL"
            if r.skipped and r.passed:
                status = "PASS*"
        print(f"{r.name:<22} {status:<8} {r.detail}")
    print("-" * 92)
    all_ok = all(r.passed for r in results) and len(results) == expected_checks
    print(f"OVERALL: {'PASS' if all_ok else 'FAIL'} ({sum(1 for r in results if r.passed)}/{len(results)} passed)")
    print()


def main() -> int:
    parser = argparse.ArgumentParser(description="TailRemote pre-release E2E smoke gate")
    parser.add_argument("--url", required=True, help="Viewer URL (e.g. http://127.0.0.1:17581 or https://<host>.ts.net:7443)")
    parser.add_argument("--skip-audio-tone", action="store_true", help="Skip playing the 440Hz tone (e.g. remote host without audio playback)")
    parser.add_argument("--clipboard", action="store_true", help="Run optional Check 7 (/api/clipboard roundtrip and preservation; mutates host clipboard)")
    parser.add_argument("--tone-cmd", default=None, help="Custom shell command to play a 440Hz tone on the host (e.g. over SSH)")
    parser.add_argument("--cli", default=None, help="Explicit path to tailremote CLI binary for Check 5")
    parser.add_argument("--chrome", default=None, help="Explicit path to Chrome/Chromium executable")
    parser.add_argument("--timeout", type=float, default=20.0, help="Connection/page timeout in seconds (default: 20)")
    parser.add_argument("--headed", action="store_true", help="Run Chrome with a visible window for debugging")
    args = parser.parse_args()

    start = time.monotonic()
    try:
        results = run_smoke(args)
    except Exception as exc:
        print(f"\nFATAL: Smoke runner aborted: {exc}\n", file=sys.stderr)
        return 1

    elapsed = time.monotonic() - start
    expected_checks = 8 if args.clipboard else 7
    print_summary(args.url, results, elapsed, expected_checks)
    return 0 if (len(results) == expected_checks and all(r.passed for r in results)) else 1


if __name__ == "__main__":
    sys.exit(main())
