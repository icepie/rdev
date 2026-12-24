"""Real-browser CDP checks for Match Screen orientation and desktop 1:1 scaling."""

from __future__ import annotations

import time
from typing import Any

from .web_harness import close_cdp_target, open_cdp_target


def run_match_screen_orientation_check(
    cdp: Any,
    base_url: str,
    status_state: dict[str, Any],
    mode_requests: list[tuple[str, dict[str, Any]]],
    wait_until: Any,
) -> None:
    """Verify Match Screen posts landscape width>height and portrait height>width under mobile CDP emulation."""
    prev_status = dict(status_state)
    status_state.clear()
    status_state.update({
        "name": "smoke-host",
        "platform": "macos",
        "codecs": ["H264"],
        "screenRecording": True,
        "accessibility": True,
        "virtualDisplays": True,
        "displayModes": True,
        "sameDevice": False,
        "displays": [
            {
                "id": "orient-1",
                "name": "Virtual Display",
                "width": 1920,
                "height": 1080,
                "pixelWidth": 1920,
                "pixelHeight": 1080,
                "primary": True,
                "isVirtual": False,
                "canRestore": False,
            }
        ],
        "language": "en",
        "update": None,
    })
    target_id, sid = open_cdp_target(cdp)
    try:
        cdp.call(
            "Emulation.setTouchEmulationEnabled",
            {"enabled": True, "maxTouchPoints": 5},
            session_id=sid,
        )
        cdp.call(
            "Emulation.setDeviceMetricsOverride",
            {
                "width": 1180,
                "height": 820,
                "deviceScaleFactor": 2,
                "mobile": True,
                "screenWidth": 1180,
                "screenHeight": 820,
                "screenOrientation": {"type": "landscapePrimary", "angle": 90},
            },
            session_id=sid,
        )
        cdp.call("Page.navigate", {"url": f"{base_url}/display/orient-1"}, session_id=sid)
        wait_until(
            lambda: cdp.evaluate(
                "document.readyState === 'complete' && location.pathname === '/display/orient-1' && document.getElementById('displayButton')?.textContent?.trim() === 'Virtual Display'",
                sid,
            ),
            "Timed out loading orient-1 in landscape mobile emulation",
        )
        cdp.evaluate("document.getElementById('displayButton').click()", sid)
        wait_until(
            lambda: cdp.evaluate(
                "(() => { const p = document.getElementById('panel'); const fs = p?.querySelector('fieldset'); const b = p?.querySelector('[data-match]'); return Boolean(p?.open && fs && !fs.disabled && b && !b.disabled && /\\d+\\s*×\\s*\\d+/.test(b.textContent || '')); })()",
                sid,
            ),
            "Timed out waiting for landscape Match Screen button",
        )
        mode_requests.clear()
        cdp.evaluate("document.querySelector('#panel [data-match]').click()", sid)
        wait_until(
            lambda: len(mode_requests) >= 1,
            lambda: (
                f"Timed out waiting for landscape Match Screen POST /mode: "
                f"{cdp.evaluate('(() => { const b = document.querySelector(\"#panel [data-match]\"); const m = document.querySelector(\"#panel [data-message]\"); const fs = document.querySelector(\"#panel fieldset\"); return { text: b?.textContent, disabled: b?.disabled, fsDisabled: fs?.disabled, msg: m?.textContent }; })()', sid)!r}"
            ),
        )
        land_path, land_body = mode_requests[-1]
        if land_path != "/api/displays/orient-1/mode" or not (
            int(land_body.get("width") or 0) > int(land_body.get("height") or 0)
        ):
            raise RuntimeError(f"Expected landscape width > height in Match Screen POST: {mode_requests[-1]!r}")
        wait_until(
            lambda: cdp.evaluate("document.querySelector('#panel [data-match]')?.disabled === true", sid),
            "Timed out waiting for landscape Match Screen POST to settle",
        )

        cdp.call(
            "Emulation.setDeviceMetricsOverride",
            {
                "width": 393,
                "height": 852,
                "deviceScaleFactor": 3,
                "mobile": True,
                "screenWidth": 393,
                "screenHeight": 852,
                "screenOrientation": {"type": "portraitPrimary", "angle": 0},
            },
            session_id=sid,
        )
        cdp.evaluate(
            """(() => {
              document.getElementById('panel')?.close?.();
              window.dispatchEvent(new Event('resize'));
              document.getElementById('displayButton').click();
            })()""",
            sid,
        )
        wait_until(
            lambda: cdp.evaluate(
                "(() => { const p = document.getElementById('panel'); const fs = p?.querySelector('fieldset'); const b = p?.querySelector('[data-match]'); return Boolean(p?.open && fs && !fs.disabled && b && !b.disabled && /\\d+\\s*×\\s*\\d+/.test(b.textContent || '')); })()",
                sid,
            ),
            "Timed out waiting for portrait Match Screen button",
        )
        mode_requests.clear()
        cdp.evaluate("document.querySelector('#panel [data-match]').click()", sid)
        wait_until(
            lambda: len(mode_requests) >= 1,
            "Timed out waiting for portrait Match Screen POST /mode",
        )
        port_path, port_body = mode_requests[-1]
        if port_path != "/api/displays/orient-1/mode" or not (
            int(port_body.get("height") or 0) > int(port_body.get("width") or 0)
        ):
            raise RuntimeError(f"Expected portrait height > width in Match Screen POST: {mode_requests[-1]!r}")
    finally:
        status_state.clear()
        status_state.update(prev_status)
        close_cdp_target(cdp, target_id, sid, clear_touch=True)


def run_desktop_actual_scaling_check(
    cdp: Any,
    base_url: str,
    status_state: dict[str, Any],
    wait_until: Any,
) -> None:
    """Verify desktop 1:1 (actual) scaling at DPR 2 renders 1x 1920px at 1920 CSS px and 2x 2880px at 1440 CSS px."""
    prev_status = dict(status_state)
    target_id, sid = open_cdp_target(cdp)
    try:
        cdp.call(
            "Emulation.setDeviceMetricsOverride",
            {"width": 1600, "height": 1000, "deviceScaleFactor": 2, "mobile": False},
            session_id=sid,
        )
        cases = [
            ("scale-1x", "Scale 1x", 1920, 1080, 1920, 1080, 1920),
            ("scale-2x", "Scale 2x", 1440, 900, 2880, 1800, 1440),
        ]
        for disp_id, disp_name, logical_w, logical_h, pixel_w, pixel_h, expected_css_w in cases:
            status_state.clear()
            status_state.update({
                "name": "smoke-host",
                "platform": "macos",
                "codecs": ["H264"],
                "screenRecording": True,
                "accessibility": True,
                "virtualDisplays": True,
                "displayModes": True,
                "sameDevice": False,
                "displays": [
                    {
                        "id": disp_id,
                        "name": disp_name,
                        "width": logical_w,
                        "height": logical_h,
                        "pixelWidth": pixel_w,
                        "pixelHeight": pixel_h,
                        "primary": True,
                        "isVirtual": False,
                        "canRestore": False,
                    }
                ],
                "language": "en",
                "update": None,
            })
            cdp.call("Page.navigate", {"url": f"{base_url}/display/{disp_id}"}, session_id=sid)
            wait_until(
                lambda did=disp_id, dname=disp_name: cdp.evaluate(
                    f"location.pathname === '/display/{did}' && document.getElementById('displayButton')?.textContent?.trim() === '{dname}'",
                    sid,
                ),
                f"Timed out loading {disp_id} for desktop 1:1 scaling check",
            )
            cdp.evaluate(
                f"""(async () => {{
                  const canvas = document.createElement('canvas');
                  canvas.width = {pixel_w};
                  canvas.height = {pixel_h};
                  canvas.getContext('2d').fillRect(0, 0, {pixel_w}, {pixel_h});
                  const video = document.getElementById('screen');
                  if (window.__scaleStream) {{
                    for (const t of window.__scaleStream.getTracks()) t.stop();
                  }}
                  window.__scaleStream = canvas.captureStream(5);
                  video.srcObject = window.__scaleStream;
                  await video.play();
                  video.dispatchEvent(new Event('resize'));
                  document.getElementById('displayButton').click();
                }})()""",
                sid,
            )
            wait_until(
                lambda: cdp.evaluate(
                    "document.getElementById('panel')?.open === true && [...document.querySelectorAll('#panel button')].some((b) => b.textContent.trim() === '1:1')",
                    sid,
                ),
                f"Timed out opening Display panel 1:1 button for {disp_id}",
            )
            cdp.evaluate(
                """(() => {
                  const btn = [...document.querySelectorAll('#panel button')].find((b) => b.textContent.trim() === '1:1');
                  btn.click();
                  document.getElementById('panel')?.close?.();
                })()""",
                sid,
            )
            wait_until(
                lambda exp=expected_css_w: cdp.evaluate(
                    f"document.getElementById('stage').classList.contains('actualPixels') && Math.round(document.getElementById('screen').getBoundingClientRect().width) === {exp}",
                    sid,
                ),
                lambda exp=expected_css_w, did=disp_id: (
                    f"Desktop 1:1 scaling mismatch for {did} (expected {exp}): "
                    f"{cdp.evaluate('({ dpr: window.devicePixelRatio, rectW: document.getElementById(\"screen\").getBoundingClientRect().width, videoW: document.getElementById(\"screen\").videoWidth })', sid)!r}"
                ),
            )
    finally:
        try:
            cdp.evaluate(
                """(() => {
                  if (window.__scaleStream) {
                    for (const t of window.__scaleStream.getTracks()) t.stop();
                    delete window.__scaleStream;
                  }
                  localStorage.removeItem('tailremote.display.scale-1x');
                  localStorage.removeItem('tailremote.display.scale-2x');
                })()""",
                sid,
            )
        except Exception:
            pass
        status_state.clear()
        status_state.update(prev_status)
        close_cdp_target(cdp, target_id, sid)


DIRECT_TOUCH_INIT_SCRIPT = """(() => {
  window.__directInputEvents = [];
  window.__directInputOpen = false;
  RTCPeerConnection.prototype.createOffer = async () => ({ type: 'offer', sdp: 'v=0\\r\\n' });
  RTCPeerConnection.prototype.setLocalDescription = async function (desc) {
    Object.defineProperty(this, 'localDescription', { configurable: true, value: desc });
    Object.defineProperty(this, 'iceGatheringState', { configurable: true, value: 'complete' });
  };
  RTCPeerConnection.prototype.setRemoteDescription = () => new Promise(() => {});
  const origOfferFetch = window.fetch;
  window.fetch = (input, init) => {
    const u = typeof input === 'string' ? input : (input?.url || '');
    if (u.endsWith('/api/offer')) {
      return Promise.resolve(new Response(JSON.stringify({ sessionID: 'mock-touch-1', sdp: 'v=0\\r\\n' }), {
        status: 200,
        headers: { 'Content-Type': 'application/json' },
      }));
    }
    return origOfferFetch(input, init);
  };
  const origCreateDC = RTCPeerConnection.prototype.createDataChannel;
  RTCPeerConnection.prototype.createDataChannel = function (label, opts) {
    if (label === 'input') {
      window.__directInputOpen = true;
      return (window.__directInputCh = {
        label,
        readyState: 'open',
        bufferedAmount: 0,
        bufferedAmountLowThreshold: 0,
        addEventListener() {},
        removeEventListener() {},
        close() {},
        send(data) {
          const u8 = data instanceof Uint8Array
            ? data
            : ArrayBuffer.isView(data)
              ? new Uint8Array(data.buffer, data.byteOffset, data.byteLength)
              : data instanceof ArrayBuffer
                ? new Uint8Array(data)
                : null;
          if (u8 && u8.length >= 1 && u8[0] >= 1 && u8[0] <= 7) {
            window.__directInputEvents.push({ op: u8[0], button: u8.length >= 3 ? u8[2] : 0 });
          }
        },
      });
    }
    return origCreateDC.call(this, label, opts);
  };
})()"""


def run_direct_touch_thumb_zoom_and_bounce_check(
    cdp: Any,
    sid: str,
    video_rect: Any,
    wait_until: Any,
) -> None:
    """Verify one-handed tap+drag zoom and rubber-band overscroll spring-back in Direct touch mode."""
    def touch(kind: str, pts: list[dict[str, int]]) -> None:
        cdp.call("Input.dispatchTouchEvent", {"type": kind, "touchPoints": pts}, session_id=sid)

    # 1) Rubber-band pull past left edge stretches beyond bound and springs back after touchEnd
    for _ in range(3):
        touch("touchStart", [{"x": 40, "y": 400, "id": 1}])
        for step in range(1, 7):
            touch("touchMove", [{"x": 40 + step * 55, "y": 400, "id": 1}])
            time.sleep(0.01)
        if _ < 2:
            touch("touchEnd", [])
    pulled = video_rect()
    touch("touchEnd", [])
    wait_until(
        lambda: video_rect()["left"] < pulled["left"] - 8,
        lambda: f"Rubber-band left pull did not spring back: pulled={pulled!r} now={video_rect()!r}",
        timeout=1.2,
    )
    time.sleep(0.35)

    # 2) One-handed thumb zoom: quick tap + immediate vertical drag down zooms in with ZERO mouse frames
    before_zoom = video_rect()
    cdp.evaluate("window.__directInputEvents = []", sid)
    touch("touchStart", [{"x": 200, "y": 320, "id": 1}])
    time.sleep(0.02)
    touch("touchEnd", [])
    time.sleep(0.05)
    touch("touchStart", [{"x": 200, "y": 320, "id": 1}])
    for step in range(1, 8):
        touch("touchMove", [{"x": 200, "y": 320 + step * 16, "id": 1}])
        time.sleep(0.01)
    touch("touchEnd", [])
    after_zoom = video_rect()
    if after_zoom["width"] <= before_zoom["width"] * 1.25:
        raise RuntimeError(f"One-handed thumb zoom did not zoom in: before={before_zoom!r} after={after_zoom!r}")
    time.sleep(0.30)
    if cdp.evaluate("window.__directInputEvents", sid):
        raise RuntimeError(f"One-handed thumb zoom emitted mouse frames: {cdp.evaluate('window.__directInputEvents', sid)!r}")

    # 2b) Isolated direct tap emits one left-click after the disambiguation window
    cdp.evaluate("window.__directInputEvents = []", sid)
    touch("touchStart", [{"x": 200, "y": 320, "id": 1}])
    time.sleep(0.02)
    touch("touchEnd", [])
    wait_until(
        lambda: [e["op"] for e in cdp.evaluate("window.__directInputEvents", sid) if e["op"] in (2, 3)] == [2, 3],
        lambda: f"Isolated direct tap did not emit one left-click: {cdp.evaluate('window.__directInputEvents', sid)!r}",
        timeout=0.8,
    )

    # 2c) Direct tap immediately followed by mode switch or keyboard button (<150ms) flushes the tap
    cdp.evaluate("window.__directInputEvents = []", sid)
    touch("touchStart", [{"x": 200, "y": 320, "id": 1}])
    time.sleep(0.02)
    touch("touchEnd", [])
    time.sleep(0.03)
    cdp.evaluate("document.getElementById('mouseButton')?.click()", sid)
    wait_until(
        lambda: [e["op"] for e in cdp.evaluate("window.__directInputEvents", sid) if e["op"] in (2, 3)] == [2, 3],
        lambda: f"Direct tap before mode switch was dropped: {cdp.evaluate('window.__directInputEvents', sid)!r}",
        timeout=0.5,
    )
    cdp.evaluate("document.getElementById('mouseButton')?.click()", sid)
    cdp.evaluate("window.__directInputEvents = []", sid)
    touch("touchStart", [{"x": 200, "y": 320, "id": 1}])
    time.sleep(0.02)
    touch("touchEnd", [])
    time.sleep(0.03)
    cdp.evaluate("document.getElementById('dockKeyboard')?.click()", sid)
    wait_until(
        lambda: [e["op"] for e in cdp.evaluate("window.__directInputEvents", sid) if e["op"] in (2, 3)] == [2, 3],
        lambda: f"Direct tap before keyboard button was dropped: {cdp.evaluate('window.__directInputEvents', sid)!r}",
        timeout=0.5,
    )

    # 2d) With keyboard open, direct tap followed by text, Backspace, or Enter (<150ms) delivers click first
    cdp.evaluate("window.__directInputEvents = []", sid)
    touch("touchStart", [{"x": 200, "y": 320, "id": 1}])
    time.sleep(0.02)
    touch("touchEnd", [])
    time.sleep(0.03)
    cdp.call("Input.insertText", {"text": "a"}, session_id=sid)
    wait_until(
        lambda: (
            (ops := [e["op"] for e in cdp.evaluate("window.__directInputEvents", sid) if e["op"] in (2, 3, 7)])
            and ops == [2, 3, 7]
        ),
        lambda: f"Keyboard text input overtook pending direct tap: {cdp.evaluate('window.__directInputEvents', sid)!r}",
        timeout=0.5,
    )
    for key_name, key_code, extra in (("Backspace", 8, {}), ("Enter", 13, {"text": "\r"})):
        cdp.evaluate("window.__directInputEvents = []", sid)
        touch("touchStart", [{"x": 200, "y": 320, "id": 1}])
        time.sleep(0.02)
        touch("touchEnd", [])
        time.sleep(0.03)
        cdp.call("Input.dispatchKeyEvent", {"type": "keyDown", "key": key_name, "code": key_name, "windowsVirtualKeyCode": key_code, **extra}, session_id=sid)
        cdp.call("Input.dispatchKeyEvent", {"type": "keyUp", "key": key_name, "code": key_name, "windowsVirtualKeyCode": key_code}, session_id=sid)
        wait_until(
            lambda: (
                (ops := [e["op"] for e in cdp.evaluate("window.__directInputEvents", sid) if e["op"] in (2, 3, 5, 6)])
                and ops == [2, 3, 5, 6]
            ),
            lambda kn=key_name: f"{kn} key overtook pending direct tap: {cdp.evaluate('window.__directInputEvents', sid)!r}",
            timeout=0.5,
        )

    # 2e) Pending clipboard sync: flushed tap survives keyboard-open blur and precedes queued text/Enter
    cdp.evaluate("""(() => {
        window.__origClipDescForTap = Object.getOwnPropertyDescriptor(navigator, 'clipboard');
        window.__holdClipboardSync = () => {
            window.__syncResolvers = [];
            Object.defineProperty(navigator, 'clipboard', {
                configurable: true,
                value: {
                    readText: () => new Promise((resolve) => window.__syncResolvers.push(() => resolve(''))),
                },
            });
        };
        window.__releaseClipboardSync = () => {
            const list = window.__syncResolvers || [];
            window.__syncResolvers = [];
            for (const r of list) r();
        };
        window.__restoreClipForTap = () => {
            window.__releaseClipboardSync();
            if (window.__origClipDescForTap) Object.defineProperty(navigator, 'clipboard', window.__origClipDescForTap);
            else delete navigator.clipboard;
        };
        window.__clickPasteCombo = () => {
            const btn = [...document.querySelectorAll('#keyBar button')].find((b) => b.textContent === '^V' || b.textContent === '⌘V');
            if (!btn) throw new Error('Missing paste button in keyBar');
            btn.click();
        };
    })()""", sid)
    try:
        cdp.evaluate("window.__holdClipboardSync()", sid)
        # 2e-i: keyboard open + held paste -> tap + insertText -> resolve sync -> click precedes text
        cdp.evaluate("window.__directInputEvents = []", sid)
        cdp.evaluate("window.__clickPasteCombo()", sid)
        wait_until(
            lambda: bool(cdp.evaluate("(window.__syncResolvers || []).length > 0", sid)),
            "Timed out waiting for held clipboard sync on keyBar paste",
            timeout=0.8,
        )
        touch("touchStart", [{"x": 200, "y": 320, "id": 1}])
        time.sleep(0.02)
        touch("touchEnd", [])
        time.sleep(0.03)
        cdp.call("Input.insertText", {"text": "a"}, session_id=sid)
        cdp.evaluate("window.__releaseClipboardSync()", sid)
        wait_until(
            lambda: (
                (ops := [e["op"] for e in cdp.evaluate("window.__directInputEvents", sid) if e["op"] in (2, 3, 7)])
                and ops == [2, 3, 7]
            ),
            lambda: f"Queued text overtook pending tap behind clipboard sync: {cdp.evaluate('window.__directInputEvents', sid)!r}",
            timeout=0.8,
        )
        # 2e-ii: stage focused + held paste -> tap + dockKeyboard click (blur) -> resolve sync -> click survives
        cdp.evaluate("window.__directInputEvents = []", sid)
        cdp.evaluate("window.__clickPasteCombo()", sid)
        wait_until(
            lambda: bool(cdp.evaluate("(window.__syncResolvers || []).length > 0", sid)),
            "Timed out waiting for held clipboard sync before stage blur",
            timeout=0.8,
        )
        cdp.evaluate("document.getElementById('stage')?.focus()", sid)
        touch("touchStart", [{"x": 200, "y": 320, "id": 1}])
        time.sleep(0.02)
        touch("touchEnd", [])
        time.sleep(0.03)
        cdp.evaluate("document.getElementById('dockKeyboard')?.click()", sid)
        cdp.evaluate("window.__releaseClipboardSync()", sid)
        wait_until(
            lambda: [e["op"] for e in cdp.evaluate("window.__directInputEvents", sid) if e["op"] in (2, 3)] == [2, 3],
            lambda: f"Flushed tap lost across blur cancellation with pending clipboard sync: {cdp.evaluate('window.__directInputEvents', sid)!r}",
            timeout=0.8,
        )
    finally:
        cdp.evaluate("window.__restoreClipForTap?.(); document.getElementById('softKeyboard')?.blur()", sid)

    # 3) Tap + 2nd touch long-press (>380ms) + vertical move stays a drag (does not enter thumb zoom)
    drag_before = video_rect()
    touch("touchStart", [{"x": 200, "y": 320, "id": 1}])
    time.sleep(0.02)
    touch("touchEnd", [])
    time.sleep(0.05)
    cdp.evaluate("window.__directInputEvents = []", sid)
    touch("touchStart", [{"x": 200, "y": 320, "id": 1}])
    wait_until(
        lambda: any(e["op"] == 2 for e in cdp.evaluate("window.__directInputEvents", sid)),
        "Timed out waiting for op=2 on 2nd-touch long press",
        timeout=1.2,
    )
    for step in range(1, 5):
        touch("touchMove", [{"x": 200, "y": 320 + step * 16, "id": 1}])
        time.sleep(0.015)
    touch("touchEnd", [])
    wait_until(
        lambda: any(e["op"] == 3 for e in cdp.evaluate("window.__directInputEvents", sid)),
        "Timed out waiting for op=3 on 2nd-touch long press release",
        timeout=1.0,
    )
    drag_ops = [e["op"] for e in cdp.evaluate("window.__directInputEvents", sid)]
    drag_after = video_rect()
    if abs(drag_after["width"] - drag_before["width"]) >= 1.5 or 1 not in drag_ops:
        raise RuntimeError(f"2nd-touch long-press entered thumb zoom instead of drag: before={drag_before!r} after={drag_after!r} ops={drag_ops!r}")

    # 4) 2-finger scroll flick emits decaying op=4 wheel frames after touchEnd, and catch-tap brakes it
    cdp.evaluate("window.__directInputEvents = []", sid)
    touch("touchStart", [{"x": 180, "y": 500, "id": 1}, {"x": 230, "y": 500, "id": 2}])
    for step in range(1, 6):
        y = 500 - step * 28
        touch("touchMove", [{"x": 180, "y": y, "id": 1}, {"x": 230, "y": y, "id": 2}])
        time.sleep(0.01)
    touch("touchEnd", [])
    cdp.evaluate("window.__directInputEvents = []", sid)
    wait_until(
        lambda: sum(1 for e in cdp.evaluate("window.__directInputEvents", sid) if e["op"] == 4) >= 3,
        "2-finger scroll flick did not emit post-release inertia wheel frames",
        timeout=0.6,
    )
    touch("touchStart", [{"x": 200, "y": 400, "id": 1}])
    time.sleep(0.02)
    touch("touchEnd", [])
    cdp.evaluate("window.__directInputEvents = []", sid)
    time.sleep(0.08)
    after_brake = cdp.evaluate("window.__directInputEvents", sid)
    if after_brake:
        raise RuntimeError(f"Catch-tap did not brake 2-finger scroll inertia cleanly: {after_brake!r}")

    # 5) Backpressured scroll inertia clears pendingWheel on catch-tap before channel drains
    touch("touchStart", [{"x": 180, "y": 500, "id": 1}, {"x": 230, "y": 500, "id": 2}])
    for step in range(1, 6):
        y = 500 - step * 28
        touch("touchMove", [{"x": 180, "y": y, "id": 1}, {"x": 230, "y": y, "id": 2}])
        time.sleep(0.01)
    cdp.evaluate("window.__directInputCh.bufferedAmount = 4096", sid)
    touch("touchEnd", [])
    time.sleep(0.06)
    cdp.evaluate("window.__directInputEvents = []", sid)
    touch("touchStart", [{"x": 200, "y": 400, "id": 1}])
    time.sleep(0.02)
    touch("touchEnd", [])
    cdp.evaluate("window.__directInputCh.bufferedAmount = 0; window.__directInputCh.onbufferedamountlow?.()", sid)
    time.sleep(0.08)
    drained = cdp.evaluate("window.__directInputEvents", sid)
    if drained:
        raise RuntimeError(f"Queued scroll inertia wheel flushed after catch-tap brake: {drained!r}")

    # 6) Zoom back to 1x via thumb zoom up, then thumb-zoom from empty bottom letterbox with 0 clicks
    touch("touchStart", [{"x": 200, "y": 560, "id": 1}])
    time.sleep(0.02)
    touch("touchEnd", [])
    time.sleep(0.05)
    touch("touchStart", [{"x": 200, "y": 560, "id": 1}])
    for step in range(1, 12):
        touch("touchMove", [{"x": 200, "y": 560 - step * 35, "id": 1}])
        time.sleep(0.01)
    touch("touchEnd", [])
    wait_until(lambda: video_rect()["width"] <= 405, "Failed to zoom back to 1x", timeout=1.2)
    base_1x = video_rect()
    letterbox_y = int(base_1x["top"] + base_1x["height"] + 80)
    cdp.evaluate("window.__directInputEvents = []", sid)
    touch("touchStart", [{"x": 320, "y": letterbox_y, "id": 1}])
    time.sleep(0.02)
    touch("touchEnd", [])
    time.sleep(0.05)
    touch("touchStart", [{"x": 320, "y": letterbox_y, "id": 1}])
    for step in range(1, 8):
        touch("touchMove", [{"x": 320, "y": letterbox_y + step * 16, "id": 1}])
        time.sleep(0.01)
    touch("touchEnd", [])
    zoomed_from_bar = video_rect()
    center_before = base_1x["left"] + base_1x["width"] / 2
    center_after = zoomed_from_bar["left"] + zoomed_from_bar["width"] / 2
    if zoomed_from_bar["width"] <= base_1x["width"] * 1.4 or abs(center_after - center_before) > 3.0:
        raise RuntimeError(f"Thumb zoom from bottom letterbox did not zoom around center: base={base_1x!r} after={zoomed_from_bar!r}")
    if cdp.evaluate("window.__directInputEvents", sid):
        raise RuntimeError(f"Letterbox thumb zoom emitted remote clicks: {cdp.evaluate('window.__directInputEvents', sid)!r}")


def run_desktop_and_orientation_checks(
    cdp: Any,
    base_url: str,
    status_state: dict[str, Any],
    mode_requests: list[tuple[str, dict[str, Any]]],
    wait_until: Any,
) -> None:
    run_match_screen_orientation_check(cdp, base_url, status_state, mode_requests, wait_until)
    run_desktop_actual_scaling_check(cdp, base_url, status_state, wait_until)
