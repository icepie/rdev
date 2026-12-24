"""Focused real-browser E2E checks invoked from tests/web_smoke.py."""

from __future__ import annotations

import time
from typing import Any

from .web_harness import open_cdp_target


def run_display_panel_scroll_check(
    cdp: Any,
    session_id: str,
    status_state: dict[str, Any],
    wait_until: Any,
) -> None:
    """Verify opening Display & resolution and window focus preserve 1:1 scroll."""
    prev_status = dict(status_state)
    display_id = "scroll-1"
    base_display = {
        "id": display_id,
        "name": "Studio Display",
        "width": 2560,
        "height": 1440,
        "pixelWidth": 2560,
        "pixelHeight": 1440,
        "isMain": True,
        "isVirtual": False,
        "canRestore": False,
    }
    status_state.clear()
    status_state.update({
        "name": "smoke-host",
        "platform": "darwin",
        "codecs": ["H264"],
        "screenRecording": True,
        "accessibility": True,
        "virtualDisplays": True,
        "displayModes": True,
        "sameDevice": False,
        "displays": [dict(base_display)],
        "language": "en",
        "update": None,
    })
    cdp.evaluate(
        """(async () => {
          localStorage.setItem('tailremote.display.scroll-1', JSON.stringify({
            codec: 'auto', bitrate: 12000000, fps: 60, view: 'actual',
          }));
          window.__scrollCheckStatusDone = 0;
          window.__scrollCheckOrigFetch = window.fetch;
          window.fetch = (...args) => {
            const url = typeof args[0] === 'string' ? args[0] : args[0]?.url || '';
            const pending = window.__scrollCheckOrigFetch.apply(window, args);
            if (!url.includes('/api/status')) return pending;
            return pending.then((res) => {
              const origText = res.text.bind(res);
              res.text = () => origText().then((data) => {
                queueMicrotask(() => setTimeout(() => { window.__scrollCheckStatusDone += 1; }, 0));
                return data;
              });
              return res;
            });
          };
          const canvas = document.createElement('canvas');
          canvas.width = 2560;
          canvas.height = 1440;
          canvas.getContext('2d').fillRect(0, 0, 2560, 1440);
          const stream = canvas.captureStream(5);
          window.__scrollCheckStream = stream;
          document.getElementById('reconnect').click();
        })()""",
        session_id,
    )
    try:
        wait_until(
            lambda: cdp.evaluate(f"location.pathname === '/display/{display_id}'", session_id),
            "Timed out loading scroll-1 display",
        )
        setup = cdp.evaluate(
            """(async () => {
              const video = document.getElementById('screen');
              const stage = document.getElementById('stage');
              video.srcObject = window.__scrollCheckStream;
              await video.play();
              video.dispatchEvent(new Event('resize'));
              await new Promise((r) => requestAnimationFrame(() => requestAnimationFrame(r)));
              stage.scrollTo(800, 450);
              return { x: Math.round(stage.scrollLeft), y: Math.round(stage.scrollTop) };
            })()""",
            session_id,
        )
        if setup != {"x": 800, "y": 450}:
            raise RuntimeError(f"Failed to establish initial 1:1 scroll position: {setup!r}")

        before_open = cdp.evaluate("window.__scrollCheckStatusDone", session_id)
        cdp.evaluate("document.getElementById('displayButton').click()", session_id)
        wait_until(
            lambda: cdp.evaluate(
                f"document.getElementById('panel').open && window.__scrollCheckStatusDone >= {before_open + 2}",
                session_id,
            ),
            "Timed out waiting for Display & resolution status refreshes",
        )
        after_open = cdp.evaluate(
            "({ x: Math.round(document.getElementById('stage').scrollLeft), y: Math.round(document.getElementById('stage').scrollTop) })",
            session_id,
        )
        if after_open != {"x": 800, "y": 450}:
            raise RuntimeError(f"Opening Display & resolution reset scroll: {after_open!r}")

        # Focus refresh with unchanged status must preserve scroll
        before_focus = cdp.evaluate("window.__scrollCheckStatusDone", session_id)
        cdp.evaluate("window.dispatchEvent(new Event('focus'))", session_id)
        wait_until(
            lambda: cdp.evaluate(f"window.__scrollCheckStatusDone > {before_focus}", session_id),
            "Timed out waiting for focus status refresh",
        )
        after_focus = cdp.evaluate(
            "({ x: Math.round(document.getElementById('stage').scrollLeft), y: Math.round(document.getElementById('stage').scrollTop) })",
            session_id,
        )
        if after_focus != {"x": 800, "y": 450}:
            raise RuntimeError(f"Window focus reset scroll on unchanged status: {after_focus!r}")

        # Metadata-only change (canRestore) must still preserve scroll
        meta_display = dict(base_display, canRestore=True)
        status_state["displays"] = [meta_display]
        before_meta = cdp.evaluate("window.__scrollCheckStatusDone", session_id)
        cdp.evaluate("window.dispatchEvent(new Event('focus'))", session_id)
        wait_until(
            lambda: cdp.evaluate(f"window.__scrollCheckStatusDone > {before_meta}", session_id),
            "Timed out waiting for metadata-only focus refresh",
        )
        after_meta = cdp.evaluate(
            "({ x: Math.round(document.getElementById('stage').scrollLeft), y: Math.round(document.getElementById('stage').scrollTop) })",
            session_id,
        )
        if after_meta != {"x": 800, "y": 450}:
            raise RuntimeError(f"Metadata-only refresh reset scroll: {after_meta!r}")

        # Real backing-scale / geometry change must reapply layout and reset scroll to (0, 0)
        scaled_display = dict(meta_display, pixelWidth=5120, pixelHeight=2880)
        status_state["displays"] = [scaled_display]
        before_scale = cdp.evaluate("window.__scrollCheckStatusDone", session_id)
        cdp.evaluate("window.dispatchEvent(new Event('focus'))", session_id)
        wait_until(
            lambda: cdp.evaluate(
                f"window.__scrollCheckStatusDone > {before_scale} && Math.round(document.getElementById('stage').scrollLeft) === 0 && Math.round(document.getElementById('stage').scrollTop) === 0",
                session_id,
            ),
            "Expected backing-scale change to reapply layout and reset scroll to (0, 0)",
        )
    finally:
        status_state.clear()
        status_state.update(prev_status)
        cdp.evaluate(
            """(() => {
              document.getElementById('panel')?.close?.();
              if (window.__scrollCheckOrigFetch) {
                window.fetch = window.__scrollCheckOrigFetch;
                delete window.__scrollCheckOrigFetch;
              }
              if (window.__scrollCheckStream) {
                for (const t of window.__scrollCheckStream.getTracks()) t.stop();
                delete window.__scrollCheckStream;
              }
              localStorage.removeItem('tailremote.display.scroll-1');
            })()""",
            session_id,
        )


def run_touch_cursor_pulse_check(
    cdp: Any,
    base_url: str,
    status_state: dict[str, Any],
    wait_until: Any,
) -> None:
    """Verify trackpad tap pulse restores cursor scale to 1 and holds stay pressed."""
    prev_status = dict(status_state)
    status_state.clear()
    status_state.update({
        "name": "smoke-host",
        "platform": "darwin",
        "codecs": ["H264"],
        "screenRecording": True,
        "accessibility": True,
        "virtualDisplays": True,
        "sameDevice": False,
        "displays": [
            {
                "id": "touch-1",
                "name": "Main",
                "width": 1920,
                "height": 1080,
                "pixelWidth": 1920,
                "pixelHeight": 1080,
                "isMain": True,
                "isVirtual": False,
                "canRestore": False,
            }
        ],
        "language": "en",
        "update": None,
    })
    target_id = cdp.call("Target.createTarget", {"url": "about:blank"})["targetId"]
    touch_sid = cdp.call("Target.attachToTarget", {"targetId": target_id, "flatten": True})["sessionId"]
    try:
        cdp.call("Target.activateTarget", {"targetId": target_id})
        cdp.call("Page.enable", session_id=touch_sid)
        cdp.call("Runtime.enable", session_id=touch_sid)
        cdp.call(
            "Emulation.setDeviceMetricsOverride",
            {
                "width": 400,
                "height": 800,
                "deviceScaleFactor": 2,
                "mobile": True,
            },
            session_id=touch_sid,
        )
        cdp.call(
            "Emulation.setTouchEmulationEnabled",
            {"enabled": True, "maxTouchPoints": 5},
            session_id=touch_sid,
        )
        cdp.call(
            "Page.addScriptToEvaluateOnNewDocument",
            {
                "source": """(() => {
                  window.__touchBtnEvents = [];
                  window.__touchInputOpen = false;
                  RTCPeerConnection.prototype.createOffer = () => new Promise(() => {});
                  const origCreateDC = RTCPeerConnection.prototype.createDataChannel;
                  RTCPeerConnection.prototype.createDataChannel = function (label, opts) {
                    if (label === 'input') {
                      window.__touchInputOpen = true;
                      return {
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
                          if (u8 && u8.length >= 3 && (u8[0] === 2 || u8[0] === 3)) {
                            window.__touchBtnEvents.push({ op: u8[0], button: u8[2] });
                          }
                        },
                      };
                    }
                    return origCreateDC.call(this, label, opts);
                  };
                })()""",
            },
            session_id=touch_sid,
        )
        cdp.call("Page.navigate", {"url": f"{base_url}/display/touch-1"}, session_id=touch_sid)
        wait_until(
            lambda: cdp.evaluate("window.__touchInputOpen === true && !!document.getElementById('touchCursor')", touch_sid),
            "Timed out loading touch-1 in mobile emulator",
        )
        cdp.evaluate(
            """(async () => {
              const canvas = document.createElement('canvas');
              canvas.width = 1920;
              canvas.height = 1080;
              canvas.getContext('2d').fillRect(0, 0, 1920, 1080);
              const video = document.getElementById('screen');
              video.srcObject = canvas.captureStream(5);
              await video.play();
              video.dispatchEvent(new Event('resize'));
            })()""",
            touch_sid,
        )
        wait_until(
            lambda: cdp.evaluate("!document.getElementById('touchCursor').hidden", touch_sid),
            "Timed out waiting for touchCursor to become visible",
        )

        def cursor_state() -> dict[str, Any]:
            return cdp.evaluate(
                """(() => {
                  const el = document.getElementById('touchCursor');
                  const svg = el.querySelector('svg');
                  const rawScale = getComputedStyle(svg).scale;
                  const scale = rawScale === 'none' ? 1 : Number(rawScale);
                  return {
                    pressed: el.classList.contains('pressed'),
                    scale,
                    pulses: window.__touchPressedPulses || 0,
                  };
                })()""",
                touch_sid,
            )

        def touch_tap(x: int, y: int, hold_s: float = 0.02) -> None:
            cdp.call(
                "Input.dispatchTouchEvent",
                {"type": "touchStart", "touchPoints": [{"x": x, "y": y, "id": 1}]},
                session_id=touch_sid,
            )
            time.sleep(hold_s)
            cdp.call(
                "Input.dispatchTouchEvent",
                {"type": "touchEnd", "touchPoints": []},
                session_id=touch_sid,
            )

        cdp.evaluate(
            """(() => {
              const el = document.getElementById('touchCursor');
              window.__touchPressedPulses = 0;
              let wasPressed = el.classList.contains('pressed');
              new MutationObserver(() => {
                const isPressed = el.classList.contains('pressed');
                if (isPressed && !wasPressed) window.__touchPressedPulses += 1;
                wasPressed = isPressed;
              }).observe(el, { attributes: true, attributeFilter: ['class'] });
            })()""",
            touch_sid,
        )

        initial = cursor_state()
        if initial["pressed"] or abs(initial["scale"] - 1.0) > 0.01:
            raise RuntimeError(f"Expected initial cursor scale 1, got {initial!r}")

        # Tap 1: pulses pressed (observed in-page) and restores to scale 1 after pulse + transition
        before_tap1 = cursor_state()["pulses"]
        touch_tap(200, 400)
        wait_until(
            lambda: (s := cursor_state())["pulses"] > before_tap1
            and not s["pressed"]
            and abs(s["scale"] - 1.0) < 0.01,
            "Cursor did not pulse and restore to scale 1 after first trackpad tap",
            timeout=2.0,
        )

        # Tap 2: pulses again (observed in-page) and restores to scale 1
        before_tap2 = cursor_state()["pulses"]
        touch_tap(200, 400)
        wait_until(
            lambda: (s := cursor_state())["pulses"] > before_tap2
            and not s["pressed"]
            and abs(s["scale"] - 1.0) < 0.01,
            "Cursor did not pulse and restore to scale 1 after second trackpad tap",
            timeout=2.0,
        )

        # Long-press hold (> 480ms): stays pressed past pulse expiry, restores on release
        cdp.call(
            "Input.dispatchTouchEvent",
            {"type": "touchStart", "touchPoints": [{"x": 200, "y": 400, "id": 1}]},
            session_id=touch_sid,
        )
        wait_until(
            lambda: (s := cursor_state())["pressed"] and abs(s["scale"] - 0.90) <= 0.02,
            "Long-press hold did not enter and hold pressed scale 0.90",
            timeout=1.5,
        )
        time.sleep(0.15)
        held = cursor_state()
        if not held["pressed"] or abs(held["scale"] - 0.90) > 0.02:
            raise RuntimeError(f"Held cursor did not stay shrunken at 0.90: {held!r}")
        cdp.call(
            "Input.dispatchTouchEvent",
            {"type": "touchEnd", "touchPoints": []},
            session_id=touch_sid,
        )
        wait_until(
            lambda: (s := cursor_state()) and not s["pressed"] and abs(s["scale"] - 1.0) < 0.01,
            "Cursor did not restore after releasing long-press hold",
            timeout=2.0,
        )

        # Balanced mouse down (op=2) and up (op=3) events: 2 taps + 1 hold = 3 pairs
        events = cdp.evaluate("window.__touchBtnEvents", touch_sid)
        downs = [e for e in events if e["op"] == 2]
        ups = [e for e in events if e["op"] == 3]
        if len(downs) != 3 or len(ups) != 3:
            raise RuntimeError(f"Expected 3 balanced down/up pairs, got {events!r}")
    finally:
        status_state.clear()
        status_state.update(prev_status)
        try:
            cdp.call("Target.closeTarget", {"targetId": target_id})
        except Exception:
            pass


def run_direct_touch_pan_and_drag_check(
    cdp: Any,
    base_url: str,
    status_state: dict[str, Any],
    wait_until: Any,
) -> None:
    """Verify Direct mode 1-finger pan, quick tap, and long-press drag via real CDP touch."""
    prev_status = dict(status_state)
    status_state.clear()
    status_state.update(_desktop_status("touch-direct-1"))
    target_id = cdp.call("Target.createTarget", {"url": "about:blank"})["targetId"]
    sid = cdp.call("Target.attachToTarget", {"targetId": target_id, "flatten": True})["sessionId"]
    try:
        cdp.call("Target.activateTarget", {"targetId": target_id})
        cdp.call("Page.enable", session_id=sid)
        cdp.call("Runtime.enable", session_id=sid)
        cdp.call(
            "Emulation.setDeviceMetricsOverride",
            {"width": 400, "height": 800, "deviceScaleFactor": 2, "mobile": True},
            session_id=sid,
        )
        cdp.call(
            "Emulation.setTouchEmulationEnabled",
            {"enabled": True, "maxTouchPoints": 5},
            session_id=sid,
        )
        from .web_desktop_checks import DIRECT_TOUCH_INIT_SCRIPT
        cdp.call(
            "Page.addScriptToEvaluateOnNewDocument",
            {"source": DIRECT_TOUCH_INIT_SCRIPT},
            session_id=sid,
        )
        cdp.call("Page.navigate", {"url": f"{base_url}/display/touch-direct-1"}, session_id=sid)
        wait_until(
            lambda: cdp.evaluate(
                "window.__directInputOpen === true && !!document.getElementById('mouseButton')",
                sid,
            ),
            "Timed out loading touch-direct-1 in mobile emulator",
        )
        cdp.evaluate(
            """(async () => {
              const canvas = document.createElement('canvas');
              canvas.width = 1920;
              canvas.height = 1080;
              canvas.getContext('2d').fillRect(0, 0, 1920, 1080);
              const video = document.getElementById('screen');
              video.srcObject = canvas.captureStream(5);
              await video.play();
              video.dispatchEvent(new Event('resize'));
            })()""",
            sid,
        )
        wait_until(
            lambda: cdp.evaluate("!document.getElementById('touchCursor').hidden", sid),
            "Timed out waiting for touchCursor before switching to Direct mode",
        )
        cdp.evaluate("document.getElementById('mouseButton').click()", sid)
        wait_until(
            lambda: cdp.evaluate(
                "document.getElementById('mouseButton').getAttribute('aria-pressed') === 'false' && document.getElementById('touchCursor').hidden",
                sid,
            ),
            "Timed out switching mobile viewer to Direct mode",
        )

        def video_rect() -> dict[str, float]:
            return cdp.evaluate(
                "(() => { const r = document.getElementById('screen').getBoundingClientRect(); return { left: r.left, top: r.top, width: r.width, height: r.height }; })()",
                sid,
            )

        def touch(kind: str, pts: list[dict[str, int]]) -> None:
            cdp.call("Input.dispatchTouchEvent", {"type": kind, "touchPoints": pts}, session_id=sid)

        base_rect = video_rect()
        touch("touchStart", [{"x": 140, "y": 400, "id": 1}])
        touch("touchMove", [{"x": 260, "y": 400, "id": 1}])
        touch("touchEnd", [])
        unzoomed_rect = video_rect()
        if abs(unzoomed_rect["left"] - base_rect["left"]) >= 1.0 or abs(unzoomed_rect["top"] - base_rect["top"]) >= 1.0:
            raise RuntimeError(f"1x view drifted on swipe: before={base_rect!r} after={unzoomed_rect!r}")
        # Pinch-zoom canvas to >= 1.8x using real 2-finger CDP touch events
        touch("touchStart", [{"x": 170, "y": 400, "id": 1}, {"x": 230, "y": 400, "id": 2}])
        for step in range(1, 7):
            dx = step * 15
            touch("touchMove", [{"x": 170 - dx, "y": 400, "id": 1}, {"x": 230 + dx, "y": 400, "id": 2}])
            time.sleep(0.01)
        touch("touchEnd", [])
        zoomed_rect = video_rect()
        if zoomed_rect["width"] < base_rect["width"] * 1.8:
            raise RuntimeError(f"Pinch zoom did not reach >= 1.8x: base={base_rect!r} zoomed={zoomed_rect!r}")

        # 1) 1-finger swipe without holding: pans canvas, sends 0 mouse down/move/up frames
        cdp.evaluate("window.__directInputEvents = []", sid)
        pan_before = video_rect()
        touch("touchStart", [{"x": 240, "y": 400, "id": 1}])
        for step in range(1, 6):
            touch("touchMove", [{"x": 240 - step * 20, "y": 400, "id": 1}])
            time.sleep(0.01)
        touch("touchEnd", [])
        pan_after = video_rect()
        pan_events = cdp.evaluate("window.__directInputEvents", sid)
        if abs(pan_after["left"] - pan_before["left"]) < 40:
            raise RuntimeError(f"1-finger swipe did not pan zoomed canvas: before={pan_before!r} after={pan_after!r}")
        if pan_events:
            raise RuntimeError(f"1-finger pan unexpectedly emitted mouse frames: {pan_events!r}")
        wait_until(
            lambda: video_rect()["left"] < pan_after["left"] - 10,
            "1-finger flick did not continue gliding with pan inertia",
            timeout=0.6,
        )
        # Catch-tap during fast inertia stops glide without emitting a remote click
        cdp.evaluate("window.__directInputEvents = []", sid)
        touch("touchStart", [{"x": 200, "y": 400, "id": 1}])
        time.sleep(0.02)
        touch("touchEnd", [])
        braked = video_rect()
        time.sleep(0.08)
        if abs(video_rect()["left"] - braked["left"]) >= 1.5 or cdp.evaluate("window.__directInputEvents", sid):
            raise RuntimeError(f"Catch-tap did not brake inertia cleanly: braked={braked!r} after={video_rect()!r}")
        # Fast drag followed by slow release (< 140 px/s) stops immediately with zero drift
        touch("touchStart", [{"x": 140, "y": 400, "id": 1}])
        for step in range(1, 5):
            touch("touchMove", [{"x": 140 + step * 24, "y": 400, "id": 1}])
            time.sleep(0.01)
        time.sleep(0.04)
        touch("touchMove", [{"x": 238, "y": 400, "id": 1}])
        touch("touchEnd", [])
        slow_end = video_rect()
        time.sleep(0.08)
        if abs(video_rect()["left"] - slow_end["left"]) >= 1.5:
            raise RuntimeError(f"Slow release drifted after fast drag: end={slow_end!r} after={video_rect()!r}")

        # 2) 1-finger quick tap (after settled): sends 1 balanced op=2 + op=3 pair
        cdp.evaluate("window.__directInputEvents = []", sid)
        touch("touchStart", [{"x": 200, "y": 400, "id": 1}])
        time.sleep(0.02)
        touch("touchEnd", [])
        wait_until(
            lambda: len(cdp.evaluate("window.__directInputEvents", sid)) >= 2,
            "Timed out waiting for direct quick-tap mouse frames",
            timeout=2.0,
        )
        tap_ops = [e["op"] for e in cdp.evaluate("window.__directInputEvents", sid) if e["op"] in (2, 3)]
        if tap_ops != [2, 3]:
            raise RuntimeError(f"Expected 1 balanced down/up pair on quick tap, got {tap_ops!r}")

        # 3) 1-finger long-press (~430ms) + drag: emits down -> move -> up without panning
        cdp.evaluate("window.__directInputEvents = []", sid)
        drag_before = video_rect()
        touch("touchStart", [{"x": 200, "y": 400, "id": 1}])
        wait_until(
            lambda: any(e["op"] == 2 for e in cdp.evaluate("window.__directInputEvents", sid)),
            "Timed out waiting for op=2 down after long-press",
            timeout=1.2,
        )
        for step in range(1, 5):
            touch("touchMove", [{"x": 200 + step * 18, "y": 400 + step * 10, "id": 1}])
            time.sleep(0.02)
        touch("touchEnd", [])
        wait_until(
            lambda: any(e["op"] == 3 for e in cdp.evaluate("window.__directInputEvents", sid)),
            "Timed out waiting for op=3 up after touchEnd",
            timeout=1.0,
        )
        drag_after = video_rect()
        if abs(drag_after["left"] - drag_before["left"]) >= 1.0 or abs(drag_after["top"] - drag_before["top"]) >= 1.0:
            raise RuntimeError(f"Long-press drag unexpectedly panned canvas: before={drag_before!r} after={drag_after!r}")
        drag_ops = [e["op"] for e in cdp.evaluate("window.__directInputEvents", sid)]
        if 2 not in drag_ops or 3 not in drag_ops:
            raise RuntimeError(f"Long-press drag missing down/up frames: {drag_ops!r}")
        down_idx = drag_ops.index(2)
        up_idx = len(drag_ops) - 1 - drag_ops[::-1].index(3)
        if not (down_idx < up_idx and 1 in drag_ops[down_idx + 1 : up_idx]):
            raise RuntimeError(f"Expected op=2 -> op=1 -> op=3 sequence on long-press drag, got {drag_ops!r}")

        # 4) Top, bottom, and side overscroll clearance in zoomed Direct mode
        stage_bounds = cdp.evaluate(
            "(() => { const r = document.getElementById('stage').getBoundingClientRect(); return { left: r.left, top: r.top, bottom: r.bottom, right: r.right }; })()",
            sid,
        )
        for _ in range(3):
            cdp.call("Input.dispatchTouchEvent", {"type": "touchStart", "touchPoints": [{"x": 50, "y": 150, "id": 1}]}, session_id=sid)
            for step in range(1, 7):
                cdp.call("Input.dispatchTouchEvent", {"type": "touchMove", "touchPoints": [{"x": 50 + step * 50, "y": 150 + step * 50, "id": 1}]}, session_id=sid)
                time.sleep(0.01)
            cdp.call("Input.dispatchTouchEvent", {"type": "touchEnd", "touchPoints": []}, session_id=sid)
        top_pulled = video_rect()
        if top_pulled["top"] - stage_bounds["top"] < 40 or top_pulled["left"] - stage_bounds["left"] < 24:
            raise RuntimeError(f"Top/left overscroll did not clear edges: video={top_pulled!r} stage={stage_bounds!r}")

        cdp.call("Input.dispatchTouchEvent", {"type": "touchStart", "touchPoints": [{"x": 200, "y": 650, "id": 1}]}, session_id=sid)
        for step in range(1, 11):
            cdp.call("Input.dispatchTouchEvent", {"type": "touchMove", "touchPoints": [{"x": 200, "y": 650 - step * 50, "id": 1}]}, session_id=sid)
            time.sleep(0.01)
        cdp.call("Input.dispatchTouchEvent", {"type": "touchEnd", "touchPoints": []}, session_id=sid)
        bottom_pulled = video_rect()
        if (bottom_pulled["top"] + bottom_pulled["height"]) > stage_bounds["bottom"] - 50:
            raise RuntimeError(f"Bottom overscroll did not clear dock (<= stageBottom - 50px): video={bottom_pulled!r} stage={stage_bounds!r}")

        # 5) Edge auto-pan during long-press drag near right edge
        cdp.evaluate("window.__directInputEvents = []", sid)
        cdp.call("Input.dispatchTouchEvent", {"type": "touchStart", "touchPoints": [{"x": 200, "y": 400, "id": 1}]}, session_id=sid)
        wait_until(
            lambda: any(e["op"] == 2 for e in cdp.evaluate("window.__directInputEvents", sid)),
            "Timed out waiting for op=2 before edge auto-pan check",
            timeout=1.2,
        )
        edge_x = int(stage_bounds["right"] - 12)
        cdp.call("Input.dispatchTouchEvent", {"type": "touchMove", "touchPoints": [{"x": edge_x, "y": 400, "id": 1}]}, session_id=sid)
        edge_before = video_rect()
        cdp.evaluate("window.__directInputEvents = []", sid)
        time.sleep(0.32)
        edge_after = video_rect()
        hold_ops = [e["op"] for e in cdp.evaluate("window.__directInputEvents", sid)]
        if edge_after["left"] >= edge_before["left"] - 15:
            raise RuntimeError(f"Edge auto-pan did not pan leftward during hold: before={edge_before!r} after={edge_after!r}")
        if 1 not in hold_ops:
            raise RuntimeError(f"Edge auto-pan did not emit op=1 move frames during hold: {hold_ops!r}")
        touch("touchEnd", [])
        if 3 not in [e["op"] for e in cdp.evaluate("window.__directInputEvents", sid)]:
            raise RuntimeError("Edge auto-pan release missing op=3 frame")
        settled_before = video_rect()
        time.sleep(0.12)
        if abs(video_rect()["left"] - settled_before["left"]) >= 1.5:
            raise RuntimeError(f"Edge auto-pan continued after touchEnd: before={settled_before!r} after={video_rect()!r}")
        from .web_desktop_checks import run_direct_touch_thumb_zoom_and_bounce_check
        run_direct_touch_thumb_zoom_and_bounce_check(cdp, sid, video_rect, wait_until)
    finally:
        status_state.clear()
        status_state.update(prev_status)
        try:
            cdp.call("Target.closeTarget", {"targetId": target_id})
        except Exception:
            pass


def _desktop_status(display_id: str) -> dict[str, Any]:
    return {
        "name": "smoke-host", "platform": "macos", "codecs": ["H264"],
        "screenRecording": True, "accessibility": True, "virtualDisplays": True, "sameDevice": False,
        "displays": [{
            "id": display_id, "name": "Main", "width": 1920, "height": 1080,
            "pixelWidth": 1920, "pixelHeight": 1080, "isMain": True, "isVirtual": False, "canRestore": False,
        }],
        "language": "en", "update": None,
    }


def run_folder_drop_error_check(
    cdp: Any,
    base_url: str,
    status_state: dict[str, Any],
    wait_until: Any,
) -> None:
    """Verify folder drag-and-drop mid-traversal read error aborts with 0 uploads and error toast."""
    prev_status = dict(status_state)
    status_state.clear()
    status_state.update(_desktop_status("drop-1"))
    target_id, sid = open_cdp_target(cdp)
    try:
        cdp.call(
            "Page.addScriptToEvaluateOnNewDocument",
            {
                "source": """(() => {
                  window.__dropUploadCount = 0;
                  window.__dropSessionReady = false;
                  RTCPeerConnection.prototype.createOffer = () => {
                    window.__dropSessionReady = true;
                    return new Promise(() => {});
                  };
                  const origFetch = window.fetch;
                  window.fetch = (...args) => {
                    const url = typeof args[0] === 'string' ? args[0] : args[0]?.url || '';
                    if (url.includes('/api/files/upload')) window.__dropUploadCount += 1;
                    if (url.includes('/api/drop-target')) {
                      return Promise.resolve(new Response(JSON.stringify({ kind: 'downloads' }), {
                        status: 200, headers: { 'Content-Type': 'application/json' },
                      }));
                    }
                    return origFetch.apply(window, args);
                  };
                  const origXhrOpen = XMLHttpRequest.prototype.open;
                  XMLHttpRequest.prototype.open = function (method, url, ...rest) {
                    if (String(url || '').includes('/api/files/upload')) window.__dropUploadCount += 1;
                    return origXhrOpen.call(this, method, url, ...rest);
                  };
                })()""",
            },
            session_id=sid,
        )
        cdp.call("Page.navigate", {"url": f"{base_url}/display/drop-1"}, session_id=sid)
        wait_until(
            lambda: cdp.evaluate(
                "window.__dropSessionReady === true && !!document.getElementById('stage') && !!document.getElementById('transferToast')",
                sid,
            ),
            "Timed out loading drop-1 for folder drag-and-drop error check",
        )
        cdp.evaluate(
            """(() => {
              window.__dropReadCalls = 0;
              const dirEntry = {
                isFile: false, isDirectory: true, name: 'broken-folder',
                createReader() {
                  return {
                    readEntries(onSuccess, onError) {
                      window.__dropReadCalls += 1;
                      if (window.__dropReadCalls === 1) {
                        onSuccess([{
                          isFile: true, isDirectory: false, name: 'first.txt',
                          file(cb) { cb(new File(['hello'], 'first.txt', { type: 'text/plain' })); },
                        }]);
                        return;
                      }
                      onError(new DOMException('Simulated read error', 'NotReadableError'));
                    },
                  };
                },
              };
              const ev = new Event('drop', { bubbles: true, cancelable: true });
              Object.defineProperty(ev, 'dataTransfer', {
                value: { types: ['Files'], items: [{ webkitGetAsEntry: () => dirEntry }], files: [] },
              });
              document.getElementById('stage').dispatchEvent(ev);
            })()""",
            sid,
        )
        wait_until(
            lambda: cdp.evaluate(
                "(() => { const el = document.getElementById('transferToast'); return Boolean(el && !el.hidden && el.classList.contains('visible')); })()",
                sid,
            ),
            "Timed out waiting for #transferToast error state on folder drop read error",
            timeout=5.0,
        )
        time.sleep(0.1)
        state = cdp.evaluate(
            """(() => {
              const el = document.getElementById('transferToast');
              return {
                uploads: window.__dropUploadCount,
                reads: window.__dropReadCalls,
                visible: Boolean(el && !el.hidden && el.classList.contains('visible')),
                text: document.getElementById('transferToastText')?.textContent?.trim() || '',
              };
            })()""",
            sid,
        )
        if state.get("uploads") != 0 or state.get("reads") != 2 or not state.get("visible") or "failed" not in state.get("text", "").lower():
            raise RuntimeError(f"Folder drop mid-traversal error check failed: {state!r}")
    finally:
        status_state.clear()
        status_state.update(prev_status)
        try:
            cdp.call("Target.closeTarget", {"targetId": target_id})
        except Exception:
            pass
