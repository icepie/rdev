"""Real-browser requestVideoFrameCallback (rVFC) cadence smoke check."""

from __future__ import annotations

from typing import Any

from . import CheckResult
from .cdp import CDPClient


def run_video_cadence_smoke(cdp: CDPClient, session_id: str) -> CheckResult:
    """Measure live presented frame cadence while oscillating 1px 0x01 mouse moves for 2.0s."""
    res: dict[str, Any] = cdp.evaluate(
        """(async () => {
          const video = document.querySelector('video');
          if (!video || typeof video.requestVideoFrameCallback !== 'function') {
            return { ok: false, reason: 'video.requestVideoFrameCallback unavailable' };
          }
          const s = window.__smoke;
          const ch = (s?.channels?.mouse?.readyState === 'open')
            ? s.channels.mouse
            : s?.channels?.input;
          if (!ch || ch.readyState !== 'open') {
            return { ok: false, reason: 'input/mouse DataChannel not open' };
          }

          const step = Math.max(1, Math.round(65535 / Math.max(1, video.videoWidth || 1920)));
          s.pointerSeq = Math.max(s.pointerSeq || 0, 1000);
          let toggle = false;
          let totalFrames = 0;
          const allNows = [];
          const times = [];
          let rvfcId = null;
          let running = true;

          const sendTinyMove = () => {
            if (!running || ch.readyState !== 'open') return;
            const buf = new ArrayBuffer(10);
            const view = new DataView(buf);
            view.setUint8(0, 0x01);
            view.setUint8(1, 0x00);
            view.setUint16(2, toggle ? (32768 + step) : 32768, true);
            view.setUint16(4, 32768, true);
            view.setUint32(6, ++s.pointerSeq, true);
            toggle = !toggle;
            try { ch.send(buf); } catch (_) {}
          };

          const onFrame = (now, meta) => {
            if (!running) return;
            totalFrames += 1;
            allNows.push(now);
            if (totalFrames > 2) {
              const t = typeof meta?.presentationTime === 'number' ? meta.presentationTime : now;
              times.push(t);
            }
            rvfcId = video.requestVideoFrameCallback(onFrame);
          };

          const windowStart = performance.now();
          rvfcId = video.requestVideoFrameCallback(onFrame);
          sendTinyMove();
          const timer = setInterval(sendTinyMove, 16);
          await new Promise((r) => setTimeout(r, 2000));
          const windowEnd = performance.now();
          running = false;
          clearInterval(timer);
          if (rvfcId !== null && typeof video.cancelVideoFrameCallback === 'function') {
            try { video.cancelVideoFrameCallback(rvfcId); } catch (_) {}
          }

          const deltas = [];
          for (let i = 1; i < times.length; i++) {
            deltas.push(times[i] - times[i - 1]);
          }
          let maxWindowGapMs = allNows.length === 0 ? (windowEnd - windowStart) : 0;
          let prev = windowStart;
          for (const t of allNows) {
            maxWindowGapMs = Math.max(maxWindowGapMs, Math.max(0, t - prev));
            prev = t;
          }
          maxWindowGapMs = Math.max(maxWindowGapMs, Math.max(0, windowEnd - prev));
          const spanMs = times.length >= 2 ? (times[times.length - 1] - times[0]) : 0;
          return { ok: true, presentedFrames: times.length, deltas, spanMs, maxWindowGapMs };
        })()""",
        session_id,
    ) or {}

    if not res.get("ok"):
        return CheckResult("4b. Video Cadence", False, str(res.get("reason") or "cadence probe failed"))

    presented = int(res.get("presentedFrames") or 0)
    deltas = sorted(float(d) for d in (res.get("deltas") or []))
    span_ms = float(res.get("spanMs") or 0.0)
    max_window_gap_ms = float(res.get("maxWindowGapMs") or 0.0)
    p95_gap_ms = deltas[min(len(deltas) - 1, int((len(deltas) - 1) * 0.95))] if deltas else 0.0
    max_interframe_ms = deltas[-1] if deltas else 0.0
    max_gap_ms = max(max_interframe_ms, max_window_gap_ms)
    fps = (len(deltas) * 1000.0 / span_ms) if span_ms > 0 else 0.0

    passed = presented >= 15 and bool(deltas) and max_gap_ms <= 500.0
    detail = f"frames={presented}, fps={fps:.1f}, p95_gap={p95_gap_ms:.1f}ms, max_gap={max_gap_ms:.1f}ms"
    return CheckResult("4b. Video Cadence", passed, detail)
