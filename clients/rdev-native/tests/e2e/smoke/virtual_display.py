"""Virtual display phone-aspect /mode smoke check."""

from __future__ import annotations

from typing import Any

from . import CheckResult
from .cdp import CDPClient


def run_virtual_display_smoke(cdp: CDPClient, session_id: str) -> CheckResult:
    """Verify a phone-aspect virtual display /mode request succeeds without dropping the session."""
    res: dict[str, Any] = cdp.evaluate(
        """(async () => {
          const s = window.__smoke;
          const statusResp = await fetch('/api/status', { cache: 'no-store' });
          if (!statusResp.ok) {
            return { ok: false, reason: 'GET /api/status failed: HTTP ' + statusResp.status };
          }
          const status = await statusResp.json();
          const platform = String(status?.platform || '').toLowerCase();
          if (status?.virtualDisplays === false) {
            return { skipped: true, reason: 'virtual displays unsupported on host' };
          }
          if (
            platform === 'windows' &&
            (status?.virtualDisplayDriverInstalled !== true || status?.virtualDisplayDriverDisabled === true)
          ) {
            return { skipped: true, reason: 'Windows virtual display driver unavailable' };
          }

          const displays = Array.isArray(status?.displays) ? status.displays : [];
          const sessions = Array.isArray(status?.sessions) ? status.sessions : [];
          const activeSessionId = s?.sessionId || null;
          const activeSess = activeSessionId
            ? (sessions.find((row) => row && row.id === activeSessionId) || null)
            : null;

          const existing = displays.find((d) => d && d.isVirtual);
          let vdispId = existing?.id || null;
          let created = false;
          let origSpec = null;
          let expectedHz = 0;

          if (existing) {
            const ew = Number(existing.width) || 1280;
            const eh = Number(existing.height) || 720;
            const epw = Number(existing.pixelWidth) || ew;
            const origHz = Number(existing.refreshRate ?? existing.refreshHz ?? 0);
            origSpec = {
              width: ew,
              height: eh,
              hiDPI: epw / Math.max(1, ew) >= 1.5,
              ...(origHz > 0 ? { refreshRate: origHz } : {}),
            };
            if (origHz > 0) expectedHz = origHz;
          } else {
            const createResp = await fetch('/api/displays', {
              method: 'POST',
              headers: { 'Content-Type': 'application/json' },
              body: JSON.stringify({ width: 1280, height: 720, hiDPI: platform === 'macos' }),
            });
            if (!createResp.ok) {
              if (createResp.status === 404 || createResp.status === 412) {
                return { skipped: true, reason: 'virtual display unavailable (HTTP ' + createResp.status + ')' };
              }
              return { ok: false, reason: 'POST /api/displays failed: HTTP ' + createResp.status };
            }
            const createdRow = await createResp.json().catch(() => ({}));
            vdispId = createdRow?.id || 'virtual';
            created = true;
            const createdHz = Number(createdRow?.refreshRate ?? createdRow?.refreshHz ?? 0);
            if (createdHz > 0) expectedHz = createdHz;
          }

          const parts = location.pathname.split('/');
          const routeId = parts[1] === 'display' ? decodeURIComponent(parts[2] || '') : null;
          const activeDisp = (routeId && displays.find((d) => d && d.id === routeId))
            || displays.find((d) => d && d.primary)
            || displays[0]
            || null;
          const origDisplayId = activeDisp?.id || null;
          let streamingVdisp = Boolean(origDisplayId && vdispId && origDisplayId === vdispId);
          let switchedToVdisp = false;

          const readVideoStats = async () => {
            const pc = s?.peer;
            const el = document.querySelector('video');
            if (!pc) return { framesDecoded: 0, frameWidth: el?.videoWidth || 0, frameHeight: el?.videoHeight || 0 };
            const stats = await pc.getStats();
            let v = null;
            for (const row of stats.values()) {
              if (row.type === 'inbound-rtp' && row.kind === 'video') { v = row; break; }
            }
            return {
              framesDecoded: Number(v?.framesDecoded || 0),
              frameWidth: Number(v?.frameWidth || el?.videoWidth || 0),
              frameHeight: Number(v?.frameHeight || el?.videoHeight || 0),
            };
          };

          const nudgeInput = (seq) => {
            const ch = s?.channels?.input;
            if (!ch || ch.readyState !== 'open') return;
            const buf = new ArrayBuffer(10);
            const view = new DataView(buf);
            const x = seq % 2 === 0 ? 32768 : 33024;
            const y = seq % 2 === 0 ? 32768 : 33024;
            view.setUint8(0, 0x01);
            view.setUint8(1, 0x00);
            view.setUint16(2, x, true);
            view.setUint16(4, y, true);
            view.setUint32(6, ++s.pointerSeq, true);
            try { ch.send(buf); } catch {}
          };

          let result = null;
          try {
            const pcBefore = s?.peer || null;
            const errBefore = (s?.channelErrors || []).length;
            const closeBefore = (s?.channelCloses || []).length;
            const reqBody = platform === 'macos'
              ? { width: 393, height: 852, hiDPI: true }
              : { width: 720, height: 1560, hiDPI: false };

            const modeResp = await fetch('/api/displays/' + encodeURIComponent(vdispId) + '/mode', {
              method: 'POST',
              headers: { 'Content-Type': 'application/json' },
              body: JSON.stringify(reqBody),
            });
            if (!modeResp.ok) {
              const errText = await modeResp.text().catch(() => '');
              result = {
                ok: false,
                reason: 'POST /mode failed: HTTP ' + modeResp.status + (errText ? ' ' + errText.slice(0, 120) : ''),
              };
            } else {
              const row = await modeResp.json().catch(() => ({}));
              const w = Number(row?.width || row?.pixelWidth || 0);
              const h = Number(row?.height || row?.pixelHeight || 0);
              const portraitOk = w > 0 && h > 0 && h > w;
              const floorOk = platform !== 'macos' || (w >= 640 && h >= 600);
              let appliedHz = Number(row?.refreshRate ?? row?.refreshHz ?? 0);
              if (expectedHz > 0 && !(appliedHz > 0)) {
                const postResp = await fetch('/api/status', { cache: 'no-store' }).catch(() => null);
                if (postResp?.ok) {
                  const postStatus = await postResp.json().catch(() => null);
                  const postDisp = (postStatus?.displays || []).find((d) => d && d.id === vdispId);
                  appliedHz = Number(postDisp?.refreshRate ?? postDisp?.refreshHz ?? 0);
                }
              }
              const hzOk = !(expectedHz > 0) || (appliedHz > 0 && Math.abs(appliedHz - expectedHz) <= 1.0);

              let switchError = '';
              if (!streamingVdisp) {
                if (!activeSessionId) {
                  switchError = 'no active session ID in /api/status to target virtual display';
                } else {
                  const switchResp = await fetch(
                    '/api/sessions/' + encodeURIComponent(activeSessionId) + '/display',
                    {
                      method: 'POST',
                      headers: { 'Content-Type': 'application/json' },
                      body: JSON.stringify({ displayId: vdispId }),
                    },
                  );
                  if (!switchResp.ok) {
                    const errText = await switchResp.text().catch(() => '');
                    switchError =
                      'POST /api/sessions/' + activeSessionId + '/display failed: HTTP ' +
                      switchResp.status + (errText ? ' ' + errText.slice(0, 120) : '');
                  } else {
                    switchedToVdisp = true;
                    streamingVdisp = true;
                  }
                }
              }

              if (switchError) {
                result = { ok: false, reason: switchError };
              } else {
                const waitDeadline = Date.now() + 5000;
                let vBefore = await readVideoStats();
                let seq = 500;
                while (Date.now() < waitDeadline) {
                  if (vBefore.frameWidth > 0 && vBefore.frameHeight > vBefore.frameWidth) {
                    break;
                  }
                  nudgeInput(seq++);
                  await new Promise((r) => setTimeout(r, 200));
                  vBefore = await readVideoStats();
                }

                const flowDeadline = Date.now() + 2400;
                let vAfter = vBefore;
                while (Date.now() < flowDeadline) {
                  nudgeInput(seq++);
                  await new Promise((r) => setTimeout(r, 200));
                  vAfter = await readVideoStats();
                  if (
                    vAfter.framesDecoded - vBefore.framesDecoded >= 3 &&
                    vAfter.frameWidth > 0 &&
                    vAfter.frameHeight > vAfter.frameWidth
                  ) {
                    break;
                  }
                }

                const deltaFramesDecoded = Math.max(0, vAfter.framesDecoded - vBefore.framesDecoded);
                const samePeer = !pcBefore || s?.peer === pcBefore;
                const connAfter = s?.peer?.connectionState || 'missing';
                const inputAfter = s?.channels?.input?.readyState || 'missing';
                const newErrors = (s?.channelErrors || []).slice(errBefore).length;
                const newCloses = (s?.channelCloses || []).slice(closeBefore).length;
                const sessionAlive =
                  samePeer && connAfter === 'connected' && inputAfter === 'open' && newErrors === 0 && newCloses === 0;
                const videoFlowOk = deltaFramesDecoded >= 3;
                const videoPortraitOk = vAfter.frameWidth > 0 && vAfter.frameHeight > vAfter.frameWidth;

                result = {
                  ok: portraitOk && floorOk && hzOk && sessionAlive && videoFlowOk && videoPortraitOk,
                  platform,
                  requested: reqBody.width + 'x' + reqBody.height,
                  applied: w + 'x' + h,
                  expectedHz,
                  appliedHz,
                  hzOk,
                  portraitOk,
                  floorOk,
                  streamingVdisp,
                  switchedToVdisp,
                  deltaFramesDecoded,
                  videoRes: vAfter.frameWidth + 'x' + vAfter.frameHeight,
                  videoPortraitOk,
                  samePeer,
                  connState: connAfter,
                  inputState: inputAfter,
                  errors: newErrors,
                  closes: newCloses,
                };
              }
            }
          } finally {
            const cleanupErrors = [];
            if (switchedToVdisp && activeSessionId && origDisplayId && origDisplayId !== vdispId) {
              try {
                const backResp = await fetch(
                  '/api/sessions/' + encodeURIComponent(activeSessionId) + '/display',
                  {
                    method: 'POST',
                    headers: { 'Content-Type': 'application/json' },
                    body: JSON.stringify({ displayId: origDisplayId }),
                  },
                );
                if (!backResp.ok) {
                  cleanupErrors.push('restore session display failed: HTTP ' + backResp.status);
                }
              } catch (err) {
                cleanupErrors.push('restore session display error: ' + String(err?.message || err));
              }
            }
            if (created && vdispId) {
              try {
                const delResp = await fetch('/api/displays/' + encodeURIComponent(vdispId), { method: 'DELETE' });
                if (!delResp.ok) {
                  cleanupErrors.push('DELETE /api/displays failed: HTTP ' + delResp.status);
                } else {
                  let stillPresent = true;
                  const cleanDeadline = Date.now() + 3000;
                  while (Date.now() < cleanDeadline) {
                    const checkResp = await fetch('/api/status', { cache: 'no-store' }).catch(() => null);
                    if (checkResp?.ok) {
                      const checkStatus = await checkResp.json().catch(() => null);
                      const checkDisplays = Array.isArray(checkStatus?.displays) ? checkStatus.displays : [];
                      if (!checkDisplays.some((d) => d &&
                        (d.id === vdispId || !displays.some((old) => old && old.id === d.id)))) {
                        stillPresent = false;
                        break;
                      }
                    }
                    await new Promise((r) => setTimeout(r, 200));
                  }
                  if (stillPresent) {
                    cleanupErrors.push('virtual display still present after DELETE');
                  }
                }
              } catch (err) {
                cleanupErrors.push('DELETE /api/displays error: ' + String(err?.message || err));
              }
            } else if (origSpec && vdispId) {
              try {
                const restResp = await fetch('/api/displays/' + encodeURIComponent(vdispId) + '/mode', {
                  method: 'POST',
                  headers: { 'Content-Type': 'application/json' },
                  body: JSON.stringify(origSpec),
                });
                if (!restResp.ok) {
                  cleanupErrors.push('restore POST /mode failed: HTTP ' + restResp.status);
                }
              } catch (err) {
                cleanupErrors.push('restore POST /mode error: ' + String(err?.message || err));
              }
            }
            const cleanupError = cleanupErrors.join('; ');
            if (cleanupError) {
              if (!result) result = { ok: false, reason: cleanupError };
              else {
                result.ok = false;
                result.cleanupError = cleanupError;
              }
            }
          }
          return result || { ok: false, reason: 'unexpected virtual display check termination' };
        })()""",
        session_id,
        timeout=30.0,
    ) or {}

    if res.get("skipped"):
        return CheckResult(
            "6. Virtual /mode",
            True,
            str(res.get("reason") or "skipped"),
            skipped=True,
            status_label="SKIP",
        )

    ok = bool(res.get("ok"))
    if "reason" in res:
        detail = str(res["reason"])
    else:
        hz_part = (
            f", hz={res.get('appliedHz')}/{res.get('expectedHz')}"
            if (res.get("expectedHz") or 0) > 0
            else ""
        )
        detail = (
            f"platform={res.get('platform')}, req={res.get('requested')}, "
            f"applied={res.get('applied')}{hz_part}, Δframes={res.get('deltaFramesDecoded')}, "
            f"video={res.get('videoRes')}, conn={res.get('connState')}, "
            f"input={res.get('inputState')}, errors={res.get('errors')}"
        )
    if res.get("cleanupError"):
        detail = f"{detail}; cleanup={res['cleanupError']}"
    return CheckResult("6. Virtual /mode", ok, detail)
