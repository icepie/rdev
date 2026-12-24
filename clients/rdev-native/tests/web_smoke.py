#!/usr/bin/env python3
"""Headless Chromium runtime smoke test for TailRemote's minified web UI.

Zero third-party Python dependencies. Stages and minifies web/ into a temp
directory using scripts/minify-web.py, serves it on 127.0.0.1:0 with mock
/api/status and /api/config endpoints, launches an isolated headless Chrome
instance via CDP, exercises page boot + UI/keyboard/pointer interactions, and
fails on any app console error, uncaught exception, or HTTP >= 400 response.
"""

from __future__ import annotations

import functools
import http.server
import json
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path
from typing import Any

if __package__:
    from .e2e.smoke.cdp import CDPClient
    from .e2e.smoke.web_checks import run_direct_touch_pan_and_drag_check, run_display_panel_scroll_check, run_folder_drop_error_check, run_touch_cursor_pulse_check
    from .e2e.smoke.web_desktop_checks import run_desktop_and_orientation_checks
    from .e2e.smoke.web_harness import MOCK_STATUS, Diagnostics, SmokeHTTPHandler, find_chrome, launch_chrome, run_presentation_watchdog_check, run_swap_ctrl_cmd_check
else:
    from e2e.smoke.cdp import CDPClient
    from e2e.smoke.web_checks import run_direct_touch_pan_and_drag_check, run_display_panel_scroll_check, run_folder_drop_error_check, run_touch_cursor_pulse_check
    from e2e.smoke.web_desktop_checks import run_desktop_and_orientation_checks
    from e2e.smoke.web_harness import MOCK_STATUS, Diagnostics, SmokeHTTPHandler, find_chrome, launch_chrome, run_presentation_watchdog_check, run_swap_ctrl_cmd_check


REPO_ROOT = Path(__file__).resolve().parent.parent
WEB_SRC_DIR = REPO_ROOT / "web"
MINIFY_SCRIPT = REPO_ROOT / "scripts" / "minify-web.py"


def main() -> int:
    start = time.monotonic()
    chrome_path = find_chrome()

    with tempfile.TemporaryDirectory(prefix="tailremote-web-smoke-") as td:
        tmp = Path(td)
        web_dir = tmp / "web"
        profile_dir = tmp / "chrome-profile"
        profile_dir.mkdir()

        shutil.copytree(WEB_SRC_DIR, web_dir)
        subprocess.run([sys.executable, str(MINIFY_SCRIPT), str(web_dir)], check=True)

        status_state = dict(MOCK_STATUS)
        mode_requests: list[tuple[str, dict[str, Any]]] = []
        offer_requests: list[dict[str, Any]] = []
        win_modes: list[dict[str, int]] = []
        race_hooks: dict[str, Any] = {"lock": threading.Lock(), "stale_held": 0, "stale_sent": 0}
        handler_cls = type(
            "BoundSmokeHTTPHandler",
            (SmokeHTTPHandler,),
            {
                "status_state": status_state,
                "mode_requests": mode_requests,
                "offer_requests": offer_requests,
                "win_modes": win_modes,
                "race_hooks": race_hooks,
            },
        )
        handler = functools.partial(handler_cls, directory=str(web_dir))
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        port = server.server_address[1]
        server_thread = threading.Thread(target=server.serve_forever, daemon=True)
        server_thread.start()

        proc: subprocess.Popen[bytes] | None = None
        cdp: CDPClient | None = None
        try:
            proc, ws_url = launch_chrome(chrome_path, profile_dir)
            cdp = CDPClient(ws_url, timeout=15.0, handshake_timeout=15.0)
            diag = Diagnostics()
            cdp.on_event(diag.handle_event)

            target_id = cdp.call("Target.createTarget", {"url": "about:blank"})["targetId"]
            session_id = cdp.call("Target.attachToTarget", {"targetId": target_id, "flatten": True})["sessionId"]

            cdp.call("Page.enable", session_id=session_id)
            cdp.call("Runtime.enable", session_id=session_id)
            cdp.call("Network.enable", session_id=session_id)

            cdp.call("Page.navigate", {"url": f"http://127.0.0.1:{port}/"}, session_id=session_id)

            # Wait for app.js to boot, fetch /api/status, and render the no-display state
            deadline = time.monotonic() + 10.0
            booted = False
            while time.monotonic() < deadline:
                state = cdp.evaluate(
                    """(() => {
                      const viewer = document.getElementById('viewer');
                      const addBtn = document.getElementById('addVirtualButton');
                      const title = document.getElementById('connectionTitle');
                      return {
                        ready: document.readyState === 'complete',
                        viewerVisible: Boolean(viewer && !viewer.hidden),
                        addBtnVisible: Boolean(addBtn && !addBtn.hidden),
                        titleText: title ? title.textContent.trim() : '',
                      };
                    })()""",
                    session_id,
                )
                if state and state["ready"] and state["viewerVisible"] and state["addBtnVisible"] and state["titleText"]:
                    booted = True
                    break
                time.sleep(0.05)

            if not booted:
                raise RuntimeError("Timed out waiting for minified web app to boot and process /api/status")

            # Exercise toolbar pin toggle and reveal button, plus stage key/pointer/wheel events
            ui_ok = cdp.evaluate(
                """(() => {
                  const pin = document.getElementById('pinBarButton');
                  const beforePin = pin.getAttribute('aria-pressed');
                  pin.click();
                  const afterPin = pin.getAttribute('aria-pressed');
                  pin.click();

                  const reveal = document.getElementById('revealBar');
                  reveal.click();
                  const toolbarVisible = !document.getElementById('toolbar').classList.contains('collapsed');

                  return {
                    pinToggled: beforePin !== afterPin,
                    toolbarVisible,
                  };
                })()""",
                session_id,
            )
            if not ui_ok or not ui_ok.get("pinToggled") or not ui_ok.get("toolbarVisible"):
                raise RuntimeError(f"UI interaction check failed: {ui_ok!r}")

            # Focus stage and exercise keyboard + IME Process/229 key + pointer + wheel handlers
            cdp.evaluate("document.getElementById('stage').focus()", session_id)
            cdp.call("Input.dispatchKeyEvent", {"type": "keyDown", "key": "a", "code": "KeyA", "windowsVirtualKeyCode": 65}, session_id=session_id)
            cdp.call("Input.dispatchKeyEvent", {"type": "keyUp", "key": "a", "code": "KeyA", "windowsVirtualKeyCode": 65}, session_id=session_id)
            ime_prevented = cdp.evaluate(
                """(() => {
                  const stage = document.getElementById('stage');
                  const ev = new KeyboardEvent('keydown', { key: 'Process', code: 'KeyA', keyCode: 229, bubbles: true, cancelable: true });
                  stage.dispatchEvent(ev);
                  const up = new KeyboardEvent('keyup', { key: 'Process', code: 'KeyA', keyCode: 229, bubbles: true, cancelable: true });
                  stage.dispatchEvent(up);
                  return { downPrevented: ev.defaultPrevented, upPrevented: up.defaultPrevented };
                })()""",
                session_id,
            )
            if ime_prevented != {"downPrevented": True, "upPrevented": True}:
                raise RuntimeError(f"Stage IME Process/229 key forwarding check failed: {ime_prevented!r}")
            cdp.call("Input.dispatchKeyEvent", {"type": "keyDown", "key": "Escape", "code": "Escape", "windowsVirtualKeyCode": 27}, session_id=session_id)
            cdp.call("Input.dispatchKeyEvent", {"type": "keyUp", "key": "Escape", "code": "Escape", "windowsVirtualKeyCode": 27}, session_id=session_id)
            cdp.call("Input.dispatchMouseEvent", {"type": "mouseMoved", "x": 400, "y": 300}, session_id=session_id)
            cdp.call("Input.dispatchMouseEvent", {"type": "mouseWheel", "x": 400, "y": 300, "deltaX": 0, "deltaY": -60}, session_id=session_id)

            # Corrupted localStorage prefs recovery, update-panel null refresh, and display-gone stale prefs
            cdp.evaluate("localStorage.setItem('tailremote.display.disp-1', '{bad-json')", session_id)
            status_state["displays"] = [
                {
                    "id": "disp-1",
                    "name": "Built-in Display",
                    "width": 1440,
                    "height": 900,
                    "pixelWidth": 2880,
                    "pixelHeight": 1800,
                    "refreshRate": 60,
                    "primary": True,
                    "isVirtual": False,
                    "canRestore": False,
                },
                {
                    "id": "disp-2",
                    "name": "External Display",
                    "width": 1920,
                    "height": 1080,
                    "pixelWidth": 1920,
                    "pixelHeight": 1080,
                    "refreshRate": 60,
                    "primary": False,
                    "isVirtual": False,
                    "canRestore": False,
                },
            ]
            status_state["codecs"] = ["H264"]
            status_state["update"] = {"current": "1.0.0", "available": "1.1.0", "state": "available"}
            cdp.evaluate("document.getElementById('reconnect').click()", session_id)
            deadline = time.monotonic() + 5.0
            while time.monotonic() < deadline:
                if cdp.evaluate("location.pathname === '/display/disp-1'", session_id):
                    break
                time.sleep(0.05)
            else:
                raise RuntimeError("Failed to recover from corrupted localStorage prefs and select display")

            # Switching displays pushes history, while mouse Back/Forward on #stage does not navigate
            cdp.evaluate(
                """(() => {
                  window.__popstateCount = 0;
                  window.addEventListener('popstate', () => { window.__popstateCount++; });
                  document.getElementById('displayButton').click();
                  const btn = [...document.querySelectorAll('#panel button')].find((b) => b.textContent.includes('External Display'));
                  if (!btn) throw new Error('External Display button not found');
                  btn.click();
                })()""",
                session_id,
            )
            deadline = time.monotonic() + 5.0
            while time.monotonic() < deadline:
                if cdp.evaluate("location.pathname === '/display/disp-2'", session_id):
                    break
                time.sleep(0.05)
            else:
                raise RuntimeError("Failed to switch to disp-2 via Display panel")

            # Bypass the mock connecting overlay so #stage receives pointer events as in an active session
            cdp.evaluate("document.getElementById('connection').style.display = 'none'", session_id)
            cdp.call("Input.dispatchMouseEvent", {"type": "mousePressed", "x": 400, "y": 300, "button": "back", "clickCount": 1}, session_id=session_id)
            cdp.call("Input.dispatchMouseEvent", {"type": "mouseReleased", "x": 400, "y": 300, "button": "back", "clickCount": 1}, session_id=session_id)
            time.sleep(0.1)
            back_check = cdp.evaluate("(() => { const e = document.elementFromPoint(400, 300); return { path: location.pathname, pops: window.__popstateCount, el: e ? e.id : null }; })()", session_id)
            if back_check["path"] != "/display/disp-2" or back_check["pops"] != 0 or back_check["el"] not in ("stage", "screen"):
                raise RuntimeError(f"Mouse Back button triggered unexpected browser navigation: {back_check!r}")

            # Step back programmatically so a real forward history entry exists, then test Forward button
            cdp.evaluate("history.back()", session_id)
            deadline = time.monotonic() + 5.0
            while time.monotonic() < deadline:
                if cdp.evaluate("location.pathname === '/display/disp-1'", session_id):
                    break
                time.sleep(0.05)
            else:
                raise RuntimeError("Failed to navigate back to /display/disp-1 before testing Forward button")
            cdp.evaluate("window.__popstateCount = 0", session_id)
            cdp.call("Input.dispatchMouseEvent", {"type": "mousePressed", "x": 400, "y": 300, "button": "forward", "clickCount": 1}, session_id=session_id)
            cdp.call("Input.dispatchMouseEvent", {"type": "mouseReleased", "x": 400, "y": 300, "button": "forward", "clickCount": 1}, session_id=session_id)
            time.sleep(0.1)
            fwd_check = cdp.evaluate("(() => { const e = document.elementFromPoint(400, 300); const ok = { path: location.pathname, pops: window.__popstateCount, el: e ? e.id : null }; document.getElementById('connection').style.display = ''; return ok; })()", session_id)
            if fwd_check["path"] != "/display/disp-1" or fwd_check["pops"] != 0 or fwd_check["el"] not in ("stage", "screen"):
                raise RuntimeError(f"Mouse Forward button triggered unexpected browser navigation: {fwd_check!r}")

            panel_ok = cdp.evaluate(
                """(() => {
                  const panel = document.getElementById('panel');
                  document.getElementById('qualityButton').click();
                  const qualOpen = panel.open;
                  document.getElementById('updateButton').click();
                  const updOpen = panel.open;
                  // Leave Display panel open before display removal to verify reconnect closes it
                  document.getElementById('displayButton').click();
                  const dispOpen = panel.open;
                  return { dispOpen, qualOpen, updOpen };
                })()""",
                session_id,
            )
            if not panel_ok or not all(panel_ok.values()):
                raise RuntimeError(f"Panel open regression check failed: {panel_ok!r}")

            # Host drops update and displays while Display panel is open -> reload state via reconnect
            status_state["displays"] = []
            status_state["update"] = None
            cdp.evaluate("document.getElementById('reconnect').click()", session_id)
            deadline = time.monotonic() + 5.0
            while time.monotonic() < deadline:
                if cdp.evaluate(
                    "document.getElementById('connection').classList.contains('failed') && !document.getElementById('reconnect').hidden",
                    session_id,
                ):
                    break
                time.sleep(0.05)
            else:
                raise RuntimeError("Timed out waiting for display-gone state after display removal")

            # Existing Display panel must close on reload, and toolbar buttons must stay blocked with display === null
            stale_ok = cdp.evaluate(
                """(() => {
                  const panel = document.getElementById('panel');
                  const closedOnReload = !panel.open;
                  document.getElementById('displayButton').click();
                  const dispBlocked = !panel.open;
                  document.getElementById('qualityButton').click();
                  const qualBlocked = !panel.open;
                  document.getElementById('sound').click();
                  return { closedOnReload, dispBlocked, qualBlocked };
                })()""",
                session_id,
            )
            if not stale_ok or not all(stale_ok.values()):
                raise RuntimeError(f"Stale display/update regression check failed: {stale_ok!r}")

            # Notch-aware fullscreen Match Screen check (macOS host, Windows host, external 1080p)
            def wait_until(pred, err_msg: Any, timeout: float = 10.0) -> None:
                dl = time.monotonic() + timeout
                while time.monotonic() < dl:
                    if pred():
                        return
                    time.sleep(0.05)
                msg = err_msg() if callable(err_msg) else err_msg
                raise RuntimeError(msg)

            def read_match_state() -> dict[str, Any]:
                return cdp.evaluate(
                    """(() => {
                      const btn = document.querySelector('#panel [data-match]');
                      const dot = document.getElementById('displayMismatchDot');
                      return { label: btn?.textContent?.trim(), disabled: btn?.disabled, dotHidden: dot?.hidden };
                    })()""",
                    session_id,
                )

            def match_diag() -> dict[str, Any]:
                return {
                    "modeRequests": len(mode_requests),
                    "lastRequest": mode_requests[-1] if mode_requests else None,
                    "ui": cdp.evaluate(
                        """(() => {
                          const panel = document.getElementById('panel');
                          const btn = document.querySelector('#panel [data-match]');
                          const fieldset = document.querySelector('#panel fieldset');
                          const dot = document.getElementById('displayMismatchDot');
                          return {
                            path: location.pathname,
                            panelOpen: Boolean(panel?.open),
                            label: btn?.textContent?.trim() ?? null,
                            disabled: btn?.disabled ?? null,
                            hidden: btn?.hidden ?? null,
                            fieldsetDisabled: fieldset?.disabled ?? null,
                            dotHidden: dot?.hidden ?? null,
                          };
                        })()""",
                        session_id,
                    ),
                }

            def load_display_and_open_panel(disp_id: str) -> None:
                expected_name = next(
                    (d["name"] for d in status_state.get("displays") or [] if d.get("id") == disp_id),
                    "",
                )
                cdp.evaluate("document.getElementById('reconnect').click()", session_id)
                wait_until(
                    lambda: cdp.evaluate(
                        f"location.pathname === '/display/{disp_id}' && document.getElementById('displayButton')?.textContent?.trim() === {json.dumps(expected_name)}",
                        session_id,
                    ),
                    lambda: f"Timed out loading {disp_id} for notched fullscreen test: {match_diag()!r}",
                )
                cdp.evaluate("document.getElementById('displayButton').click()", session_id)
                wait_until(
                    lambda: cdp.evaluate(
                        "document.getElementById('panel')?.open === true && Boolean(document.querySelector('#panel [data-match]'))",
                        session_id,
                    ),
                    lambda: f"Timed out opening Display panel for {disp_id}: {match_diag()!r}",
                )

            cdp.evaluate(
                """(() => {
                  window.__trMock = { sw: 1280, sh: 832, dpr: 2, stageW: 1280, stageH: 800, fs: true };
                  Object.defineProperty(window, 'screen', {
                    configurable: true,
                    get: () => ({ width: window.__trMock.sw, height: window.__trMock.sh, availWidth: window.__trMock.sw, availHeight: window.__trMock.sh }),
                  });
                  Object.defineProperty(window, 'devicePixelRatio', {
                    configurable: true,
                    get: () => window.__trMock.dpr,
                  });
                  const viewer = document.getElementById('viewer');
                  const stage = document.getElementById('stage');
                  Object.defineProperty(document, 'fullscreenElement', {
                    configurable: true,
                    get: () => (window.__trMock.fs ? viewer : null),
                  });
                  stage.getBoundingClientRect = () => ({ left: 0, top: 0, width: window.__trMock.stageW, height: window.__trMock.stageH });
                })()""",
                session_id,
            )

            # 1) Notched MacBook fullscreen against macOS host
            status_state["platform"] = "macos"
            status_state["displays"] = [
                {
                    "id": "mac-1",
                    "name": "Mac Display",
                    "width": 1280,
                    "height": 832,
                    "pixelWidth": 2560,
                    "pixelHeight": 1664,
                    "primary": True,
                    "isVirtual": False,
                    "modes": [[1280, 832, 2], [1280, 800, 2], [1920, 1080, 1]],
                }
            ]
            mode_requests.clear()
            load_display_and_open_panel("mac-1")
            mac_before = read_match_state()
            if mac_before != {"label": "Match my screen (1280 × 800)", "disabled": False, "dotHidden": False}:
                raise RuntimeError(f"Notched macOS fullscreen pre-match mismatch: {mac_before!r}")

            cdp.evaluate("document.querySelector('#panel [data-match]').click()", session_id)
            wait_until(
                lambda: len(mode_requests) >= 1 and cdp.evaluate("document.querySelector('#panel [data-match]')?.disabled === true", session_id),
                lambda: f"Timed out waiting for notched macOS Match Screen POST: {match_diag()!r}",
            )
            if mode_requests[-1] != ("/api/displays/mac-1/mode", {"width": 1280, "height": 800, "hiDPI": True}):
                raise RuntimeError(f"Unexpected macOS mode POST payload: {mode_requests[-1]!r}")
            mac_after = read_match_state()
            if mac_after != {"label": "Matched (1280 × 800)", "disabled": True, "dotHidden": True}:
                raise RuntimeError(f"Notched macOS fullscreen post-match mismatch: {mac_after!r}")

            # 2) Notched MacBook fullscreen against Windows host
            status_state["platform"] = "windows"
            win_modes[:] = [{"width": 2560, "height": 1664}, {"width": 2560, "height": 1600}]
            status_state["displays"] = [
                {
                    "id": "win-1",
                    "name": "Win Display",
                    "width": 2560,
                    "height": 1664,
                    "pixelWidth": 2560,
                    "pixelHeight": 1664,
                    "primary": True,
                    "isVirtual": False,
                    "modes": list(win_modes),
                }
            ]
            mode_requests.clear()
            load_display_and_open_panel("win-1")
            win_before = read_match_state()
            if win_before != {"label": "Match my screen (2560 × 1600)", "disabled": False, "dotHidden": False}:
                raise RuntimeError(f"Notched Windows fullscreen pre-match mismatch: {win_before!r}")

            cdp.evaluate("document.querySelector('#panel [data-match]').click()", session_id)
            wait_until(
                lambda: len(mode_requests) >= 1 and cdp.evaluate("document.querySelector('#panel [data-match]')?.disabled === true", session_id),
                lambda: f"Timed out waiting for notched Windows Match Screen POST: {match_diag()!r}",
            )
            win_path, win_body = mode_requests[-1]
            if win_path != "/api/displays/win-1/mode" or win_body.get("width") != 2560 or win_body.get("height") != 1600:
                raise RuntimeError(f"Unexpected Windows mode POST payload: {mode_requests[-1]!r}")
            if not cdp.evaluate("document.getElementById('displayMismatchDot').hidden === true", session_id):
                raise RuntimeError("Windows #displayMismatchDot stayed visible after matching 2560x1600")

            # 3) External 1920x1080 display fullscreen (already matched)
            cdp.evaluate(
                """(() => {
                  window.__trMock = { sw: 1920, sh: 1080, dpr: 1, stageW: 1920, stageH: 1080, fs: true };
                  window.dispatchEvent(new Event('resize'));
                  document.dispatchEvent(new Event('fullscreenchange'));
                })()""",
                session_id,
            )
            status_state["platform"] = "macos"
            status_state["displays"] = [
                {
                    "id": "ext-1",
                    "name": "External 1080p",
                    "width": 1920,
                    "height": 1080,
                    "pixelWidth": 1920,
                    "pixelHeight": 1080,
                    "primary": True,
                    "isVirtual": False,
                    "modes": [[1920, 1080, 1]],
                }
            ]
            load_display_and_open_panel("ext-1")
            ext_state = read_match_state()
            if ext_state != {"label": "Matched (1920 × 1080)", "disabled": True, "dotHidden": True}:
                raise RuntimeError(f"External 1080p fullscreen match check failed: {ext_state!r}")

            # 4) Delayed stale /api/status across panel close + reopen while mode POST is in flight
            cdp.evaluate(
                """(() => {
                  window.__trMock = { sw: 1280, sh: 832, dpr: 2, stageW: 1280, stageH: 800, fs: true };
                  window.dispatchEvent(new Event('resize'));
                  document.dispatchEvent(new Event('fullscreenchange'));
                })()""",
                session_id,
            )
            status_state["platform"] = "macos"
            status_state["displays"] = [
                {
                    "id": "mac-race",
                    "name": "Mac Race Display",
                    "width": 1280,
                    "height": 832,
                    "pixelWidth": 2560,
                    "pixelHeight": 1664,
                    "primary": True,
                    "isVirtual": False,
                    "modes": [[1280, 832, 2], [1280, 800, 2]],
                }
            ]
            mode_requests.clear()
            load_display_and_open_panel("mac-race")
            post_gate = threading.Event()
            post_seen = threading.Event()
            stale_gate = threading.Event()
            race_hooks["mode_post_gate"] = post_gate
            race_hooks["mode_post_seen"] = post_seen
            cdp.evaluate("document.querySelector('#panel [data-match]').click()", session_id)
            if not post_seen.wait(timeout=5.0):
                raise RuntimeError("Timed out waiting for in-flight mode POST in panel-reopen race test")
            with race_hooks["lock"]:
                race_hooks["stale_held"] = 0
                race_hooks["stale_sent"] = 0
            race_hooks["stale_status_gate"] = stale_gate
            cdp.evaluate("document.getElementById('displayButton').click()", session_id)
            cdp.evaluate("document.getElementById('displayButton').click()", session_id)
            wait_until(
                lambda: race_hooks["stale_held"] >= 2,
                lambda: f"Timed out holding reopened panel stale /api/status responses: {race_hooks['stale_held']}",
            )
            post_gate.set()
            wait_until(
                lambda: len(mode_requests) >= 1 and cdp.evaluate("document.querySelector('#panel [data-match]')?.disabled === true && document.getElementById('displayMismatchDot')?.hidden === true", session_id),
                lambda: f"Reopened panel failed to reflect completed mode POST: {match_diag()!r}",
            )
            stale_gate.set()
            wait_until(
                lambda: race_hooks["stale_sent"] >= 2,
                "Timed out releasing held stale /api/status responses",
            )
            cdp.evaluate("fetch('/api/config', { cache: 'no-store' }).then(() => true)", session_id)
            race_hooks.pop("mode_post_gate", None)
            race_hooks.pop("mode_post_seen", None)
            race_hooks.pop("stale_status_gate", None)
            race_after = read_match_state()
            if race_after != {"label": "Matched (1280 × 800)", "disabled": True, "dotHidden": True}:
                raise RuntimeError(f"Stale /api/status overwrote applied mode after panel reopen: {race_after!r}")

            # 5) Connected Windows mode change stays on existing WebRTC session unless reconnectRequired
            cdp.evaluate(
                """(() => {
                  RTCPeerConnection.prototype.setRemoteDescription = () => Promise.resolve();
                  Object.defineProperty(RTCPeerConnection.prototype, 'connectionState', {
                    configurable: true,
                    get() { return 'connected'; },
                  });
                })()""",
                session_id,
            )
            status_state["platform"] = "windows"
            win_modes[:] = [{"width": 2560, "height": 1664}, {"width": 2560, "height": 1600}]
            status_state["displays"] = [
                {
                    "id": "win-seam",
                    "name": "Win Seamless",
                    "width": 2560,
                    "height": 1600,
                    "pixelWidth": 2560,
                    "pixelHeight": 1600,
                    "primary": True,
                    "isVirtual": True,
                    "modes": list(win_modes),
                }
            ]
            offers_before_load = len(offer_requests)
            load_display_and_open_panel("win-seam")
            wait_until(
                lambda: len(offer_requests) > offers_before_load,
                "Timed out waiting for initial connected Windows offer",
            )
            wait_until(
                lambda: cdp.evaluate("Boolean(document.querySelector('#panel select'))", session_id),
                "Timed out waiting for Windows resolution <select>",
            )
            cdp.evaluate("fetch('/api/config', { cache: 'no-store' }).then(() => true)", session_id)
            mode_requests.clear()
            offers_connected = len(offer_requests)
            cdp.evaluate(
                """(() => {
                  const sel = document.querySelector('#panel select');
                  if (!sel) throw new Error('Windows resolution <select> not found');
                  sel.value = '2560 × 1664';
                  sel.dispatchEvent(new Event('change'));
                })()""",
                session_id,
            )
            wait_until(
                lambda: len(mode_requests) >= 1,
                "Timed out waiting for seamless Windows mode POST",
            )
            seam_path, seam_body = mode_requests[-1]
            if seam_path != "/api/displays/win-seam/mode" or seam_body.get("sessionID") != "smoke-1" or seam_body.get("height") != 1664:
                raise RuntimeError(f"Unexpected seamless Windows mode POST: {mode_requests[-1]!r}")
            wait_until(
                lambda: cdp.evaluate(
                    "document.querySelector('#panel select')?.disabled === false && document.querySelector('#panel fieldset')?.disabled === false",
                    session_id,
                ),
                "Timed out waiting for seamless Windows mode POST to settle",
            )
            cdp.evaluate("fetch('/api/config', { cache: 'no-store' }).then(() => true)", session_id)
            if len(offer_requests) != offers_connected:
                raise RuntimeError(f"Seamless Windows mode change unexpectedly reconnected: {offers_connected} -> {len(offer_requests)}")

            race_hooks["mode_reconnect_required"] = True
            cdp.evaluate(
                """(() => {
                  const sel = document.querySelector('#panel select');
                  if (!sel) throw new Error('Windows resolution <select> not found');
                  sel.value = '2560 × 1600';
                  sel.dispatchEvent(new Event('change'));
                })()""",
                session_id,
            )
            wait_until(
                lambda: len(offer_requests) == offers_connected + 1,
                lambda: f"Expected fallback reconnect when reconnectRequired=true: offers={len(offer_requests)} expected={offers_connected + 1}",
            )
            race_hooks.pop("mode_reconnect_required", None)

            kb_check = cdp.evaluate(
                """(() => {
                  const lockCalls = [];
                  let unlockCalls = 0;
                  let fsEl = null;
                  const origFsDesc = Object.getOwnPropertyDescriptor(Document.prototype, 'fullscreenElement');
                  const origKbDesc = Object.getOwnPropertyDescriptor(Navigator.prototype, 'keyboard');
                  try {
                    Object.defineProperty(document, 'fullscreenElement', {
                      configurable: true,
                      get: () => fsEl,
                    });
                    Object.defineProperty(navigator, 'keyboard', {
                      configurable: true,
                      value: {
                        lock(...args) {
                          lockCalls.push(args);
                          return Promise.reject(new DOMException('simulated', 'AbortError'));
                        },
                        unlock() {
                          unlockCalls += 1;
                        },
                      },
                    });
                    fsEl = document.getElementById('viewer');
                    document.dispatchEvent(new Event('fullscreenchange'));
                    const stage = document.getElementById('stage');
                    stage.focus();
                    const altDown = new KeyboardEvent('keydown', { code: 'AltLeft', key: 'Alt', altKey: true, cancelable: true, bubbles: true });
                    const tabDown = new KeyboardEvent('keydown', { code: 'Tab', key: 'Tab', altKey: true, cancelable: true, bubbles: true });
                    const tabUp = new KeyboardEvent('keyup', { code: 'Tab', key: 'Tab', altKey: true, cancelable: true, bubbles: true });
                    const altUp = new KeyboardEvent('keyup', { code: 'AltLeft', key: 'Alt', altKey: false, cancelable: true, bubbles: true });
                    stage.dispatchEvent(altDown);
                    stage.dispatchEvent(tabDown);
                    stage.dispatchEvent(tabUp);
                    stage.dispatchEvent(altUp);
                    fsEl = null;
                    document.dispatchEvent(new Event('fullscreenchange'));

                    Object.defineProperty(navigator, 'keyboard', { configurable: true, value: undefined });
                    fsEl = document.getElementById('viewer');
                    document.dispatchEvent(new Event('fullscreenchange'));
                    fsEl = null;
                    document.dispatchEvent(new Event('fullscreenchange'));

                    return {
                      lockCalls,
                      unlockCalls,
                      tabPrevented: tabDown.defaultPrevented,
                    };
                  } finally {
                    if (origFsDesc) Object.defineProperty(document, 'fullscreenElement', origFsDesc);
                    else delete document.fullscreenElement;
                    if (origKbDesc) Object.defineProperty(navigator, 'keyboard', origKbDesc);
                    else delete navigator.keyboard;
                  }
                })()""",
                session_id,
            )
            if kb_check != {"lockCalls": [[]], "unlockCalls": 1, "tabPrevented": True}:
                raise RuntimeError(f"Unexpected fullscreen Keyboard Lock check result: {kb_check!r}")

            # 6) Cross-OS Swap Ctrl / Cmd toggles and swaps ControlLeft <-> MetaLeft in binary DataChannel frames
            run_swap_ctrl_cmd_check(cdp, session_id, status_state, wait_until)

            # 7) Real-browser rVFC + srcObject rebind recovery check
            run_presentation_watchdog_check(cdp, session_id)

            # 8-13) Display scroll, touch cursor pulse, direct touch pan/drag, folder-drop, orientation, desktop 1:1 scaling
            run_display_panel_scroll_check(cdp, session_id, status_state, wait_until)
            run_touch_cursor_pulse_check(cdp, f"http://127.0.0.1:{port}", status_state, wait_until)
            run_direct_touch_pan_and_drag_check(cdp, f"http://127.0.0.1:{port}", status_state, wait_until)
            run_folder_drop_error_check(cdp, f"http://127.0.0.1:{port}", status_state, wait_until)
            run_desktop_and_orientation_checks(cdp, f"http://127.0.0.1:{port}", status_state, mode_requests, wait_until)

            cdp.evaluate("new Promise((r) => requestAnimationFrame(() => requestAnimationFrame(() => r(true))))", session_id)

            with diag.lock:
                errors = (
                    [f"console.error: {e}" for e in diag.console_errors]
                    + [f"pageerror: {e}" for e in diag.page_errors]
                    + [f"http: {e}" for e in diag.http_errors]
                )
            if errors:
                print("web_smoke.py: FAIL", file=sys.stderr)
                for err in errors:
                    print(f"  - {err}", file=sys.stderr)
                return 1

            elapsed = time.monotonic() - start
            print(f"web_smoke.py: PASS ({elapsed:.2f}s, 0 console/page/HTTP errors)")
            return 0
        finally:
            if cdp is not None:
                try:
                    cdp.call("Browser.close")
                except Exception:
                    pass
                cdp.close()
            if proc is not None and proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3.0)
                except subprocess.TimeoutExpired:
                    proc.kill()
            server.shutdown()
            server.server_close()


if __name__ == "__main__":
    sys.exit(main())
