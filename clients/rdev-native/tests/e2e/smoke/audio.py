"""Audio track, RTP and tone verification."""

from __future__ import annotations

import argparse
import math
import platform
import shutil
import struct
import subprocess
import threading
import time
import wave
from pathlib import Path
from typing import Any

from . import CheckResult, is_loopback_url
from .cdp import CDPClient


def generate_sine_wav(
    path: Path,
    *,
    freq_hz: float = 440.0,
    duration_s: float = 1.5,
    sample_rate: int = 48000,
    dbfs: float = -12.0,
) -> Path:
    """Generate a stereo 16-bit PCM WAV sine tone using Python stdlib wave+math."""
    amp = 32767.0 * (10.0 ** (dbfs / 20.0))
    total_frames = int(sample_rate * duration_s)
    fade_frames = min(int(sample_rate * 0.015), total_frames // 4)
    two_pi_f = 2.0 * math.pi * freq_hz / sample_rate

    samples = bytearray(total_frames * 4)  # stereo 16-bit LE
    pack_into = struct.pack_into
    for i in range(total_frames):
        env = 1.0
        if i < fade_frames:
            env = i / fade_frames
        elif i >= total_frames - fade_frames:
            env = (total_frames - 1 - i) / fade_frames
        val = int(round(amp * env * math.sin(two_pi_f * i)))
        pack_into("<hh", samples, i * 4, val, val)

    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        wf.writeframes(bytes(samples))
    return path


def play_local_wav(wav_path: Path) -> None:
    """Play a WAV file synchronously on macOS, Windows, or Linux."""
    system = platform.system()
    if system == "Darwin":
        subprocess.run(["afplay", str(wav_path)], check=True)
    elif system == "Windows":
        escaped = str(wav_path).replace("'", "''")
        ps = f"(New-Object System.Media.SoundPlayer '{escaped}').PlaySync()"
        subprocess.run(
            ["powershell", "-NoProfile", "-NonInteractive", "-Command", ps],
            check=True,
        )
    else:
        for cmd in (["paplay", str(wav_path)], ["aplay", "-q", str(wav_path)]):
            if shutil.which(cmd[0]):
                subprocess.run(cmd, check=True)
                return
        raise RuntimeError("No local audio player found (tried paplay, aplay); pass --tone-cmd or --skip-audio-tone.")


def _check_opus_stereo_sdp(cdp: CDPClient, session_id: str) -> dict[str, Any]:
    return cdp.evaluate(
        """(() => {
          const pc = window.__smoke?.peer;
          if (!pc) return { ok: false, localStereo: false, remoteStereo: false };
          const hasStereo = (sdp) => {
            if (!sdp) return false;
            const lines = String(sdp).split(/\\r?\\n/);
            const opusPTs = new Set();
            for (const line of lines) {
              const m = /^a=rtpmap:(\\d+)\\s+opus\\/48000\\/2\\b/i.exec(line);
              if (m) opusPTs.add(m[1]);
            }
            for (const line of lines) {
              const m = /^a=fmtp:(\\d+)\\s+(.*)$/.exec(line);
              if (m && opusPTs.has(m[1]) && /(?:^|;)\\s*stereo=1(?:\\s*;|\\s*$)/i.test(m[2])) {
                return true;
              }
            }
            return false;
          };
          const localStereo = hasStereo(pc.localDescription?.sdp);
          const remoteStereo = hasStereo(pc.remoteDescription?.sdp);
          return { ok: localStereo && remoteStereo, localStereo, remoteStereo };
        })()""",
        session_id,
    ) or {"ok": False, "localStereo": False, "remoteStereo": False}


def _check_sound_mute_toggle(cdp: CDPClient, session_id: str) -> dict[str, Any]:
    return cdp.evaluate(
        """(async () => {
          const btn = document.getElementById('sound');
          const video = document.querySelector('video');
          const pc = window.__smoke?.peer;
          if (!btn || !video || !pc) return { ok: false, reason: 'missing sound/video/peer' };
          try {
            if (btn.getAttribute('aria-pressed') === 'true') btn.click();
            await new Promise((r) => setTimeout(r, 200));
            const mutedOk = video.muted === true && btn.getAttribute('aria-pressed') === 'false';
            const connAfter = pc.connectionState || 'missing';
            return {
              ok: mutedOk && connAfter === 'connected',
              muted: video.muted,
              ariaPressed: btn.getAttribute('aria-pressed'),
              connState: connAfter,
            };
          } finally {
            if (btn.getAttribute('aria-pressed') !== 'true') btn.click();
          }
        })()""",
        session_id,
        user_gesture=True,
        timeout=10.0,
    ) or {"ok": False, "reason": "mute toggle evaluation failed"}


def run_audio_smoke(cdp: CDPClient, session_id: str, args: argparse.Namespace, temp_wav: Path) -> CheckResult:
    # Ensure audio is unmuted / enabled in the viewer
    cdp.evaluate(
        """(async () => {
          const video = document.querySelector('video');
          const btn = document.getElementById('sound');
          if (video && video.muted && btn && btn.getAttribute('aria-pressed') !== 'true') {
            btn.click();
          } else if (video) {
            video.muted = false;
            try { await Promise.race([video.play(), new Promise(r => setTimeout(r, 1500))]); } catch (_) {}
          }
        })()""",
        session_id,
        user_gesture=True,
    )

    # Wait briefly for audio track to appear on peer connection
    audio_ready_deadline = time.monotonic() + 8.0
    has_audio_track = False
    while time.monotonic() < audio_ready_deadline:
        has_audio_track = bool(
            cdp.evaluate(
                """(() => {
                  const pc = window.__smoke?.peer;
                  if (!pc) return false;
                  return pc.getReceivers().some(r => r.track && r.track.kind === 'audio');
                })()""",
                session_id,
            )
        )
        if has_audio_track:
            break
        time.sleep(0.2)

    stereo = _check_opus_stereo_sdp(cdp, session_id)
    stereo_ok = bool(stereo.get("ok"))
    stereo_note = f"stereo=1(L={int(bool(stereo.get('localStereo')))},R={int(bool(stereo.get('remoteStereo')))})"

    should_play_tone = not args.skip_audio_tone and (bool(args.tone_cmd) or is_loopback_url(args.url))

    if not should_play_tone:
        # Wait briefly for audio RTP packets even without tone playback
        time.sleep(1.0)
        audio_stats = cdp.evaluate(
            """(async () => {
              const pc = window.__smoke?.peer;
              if (!pc) return {};
              const stats = await pc.getStats();
              let a = null;
              for (const s of stats.values()) {
                if (s.type === 'inbound-rtp' && s.kind === 'audio') { a = s; break; }
              }
              return {
                packetsReceived: a?.packetsReceived || 0,
                bytesReceived: a?.bytesReceived || 0,
                totalAudioEnergy: a?.totalAudioEnergy || 0,
                audioLevel: a?.audioLevel || 0,
              };
            })()""",
            session_id,
        ) or {}
        pkts = int(audio_stats.get("packetsReceived") or 0)
        nbytes = int(audio_stats.get("bytesReceived") or 0)
        reason = "--skip-audio-tone" if args.skip_audio_tone else "remote host without --tone-cmd"
        c3_ok = has_audio_track and stereo_ok and pkts >= 20 and nbytes > 0
        return CheckResult(
            "3. Audio 440Hz E2E",
            c3_ok,
            f"tone skipped ({reason}); packets={pkts}, bytes={nbytes}, {stereo_note}",
            skipped=True,
        )

    if not args.tone_cmd:
        generate_sine_wav(temp_wav, freq_hz=440.0, duration_s=1.5, sample_rate=48000, dbfs=-12.0)

    # Start in-page Web Audio FFT + RTP energy sampler concurrently with tone playback
    fft_holder: dict[str, Any] = {}
    fft_err: list[Exception] = []

    def run_in_page_sampler() -> None:
        try:
            fft_holder["data"] = cdp.evaluate(
                """(async () => {
                  const pc = window.__smoke?.peer;
                  if (!pc) return { error: 'no-peer' };
                  const recv = pc.getReceivers().find(r => r.track && r.track.kind === 'audio');
                  const track = recv?.track;
                  if (!track) return { error: 'no-audio-track' };

                  const getAudioRtp = async () => {
                    const stats = await pc.getStats();
                    for (const s of stats.values()) {
                      if (s.type === 'inbound-rtp' && s.kind === 'audio') {
                        return {
                          packetsReceived: s.packetsReceived || 0,
                          bytesReceived: s.bytesReceived || 0,
                          totalAudioEnergy: s.totalAudioEnergy || 0,
                          audioLevel: s.audioLevel || 0,
                        };
                      }
                    }
                    return { packetsReceived: 0, bytesReceived: 0, totalAudioEnergy: 0, audioLevel: 0 };
                  };

                  const before = await getAudioRtp();

                  const AudioCtx = window.AudioContext || window.webkitAudioContext;
                  const ctx = new AudioCtx();
                  try { await ctx.resume(); } catch (_) {}
                  const ctxState = ctx.state;
                  const sampleRate = ctx.sampleRate;

                  let bestPeakHz = null;
                  let bestPeakDb = -Infinity;
                  let maxAudioLevel = 0;

                  if (ctxState === 'running') {
                    const stream = new MediaStream([track]);
                    const src = ctx.createMediaStreamSource(stream);
                    const analyser = ctx.createAnalyser();
                    analyser.fftSize = 8192;
                    analyser.smoothingTimeConstant = 0.0;
                    const silentGain = ctx.createGain();
                    silentGain.gain.value = 0.0;
                    src.connect(analyser);
                    analyser.connect(silentGain);
                    silentGain.connect(ctx.destination);

                    const bins = new Float32Array(analyser.frequencyBinCount);
                    const binHz = sampleRate / analyser.fftSize;
                    const minBin = Math.max(1, Math.floor(80 / binHz));
                    const maxBin = Math.min(bins.length - 1, Math.ceil(4000 / binHz));

                    const endAt = performance.now() + 2600;
                    while (performance.now() < endAt) {
                      analyser.getFloatFrequencyData(bins);
                      let localMaxDb = -Infinity;
                      let localMaxIdx = -1;
                      for (let i = minBin; i <= maxBin; i++) {
                        if (bins[i] > localMaxDb) {
                          localMaxDb = bins[i];
                          localMaxIdx = i;
                        }
                      }
                      if (localMaxIdx > 0 && localMaxDb > bestPeakDb) {
                        bestPeakDb = localMaxDb;
                        // Parabolic peak interpolation
                        const y0 = bins[localMaxIdx - 1];
                        const y1 = bins[localMaxIdx];
                        const y2 = bins[localMaxIdx + 1];
                        const denom = (y0 - 2 * y1 + y2);
                        const delta = (Number.isFinite(denom) && denom !== 0) ? 0.5 * (y0 - y2) / denom : 0;
                        bestPeakHz = (localMaxIdx + Math.max(-0.5, Math.min(0.5, delta))) * binHz;
                      }
                      const cur = await getAudioRtp();
                      if (cur.audioLevel > maxAudioLevel) maxAudioLevel = cur.audioLevel;
                      await new Promise(r => setTimeout(r, 60));
                    }
                    src.disconnect();
                    analyser.disconnect();
                    silentGain.disconnect();
                  } else {
                    await new Promise(r => setTimeout(r, 2200));
                  }

                  try { await ctx.close(); } catch (_) {}
                  const after = await getAudioRtp();
                  return {
                    ctxState,
                    sampleRate,
                    packetsReceived: after.packetsReceived,
                    bytesReceived: after.bytesReceived,
                    totalAudioEnergy: after.totalAudioEnergy,
                    deltaPackets: Math.max(0, after.packetsReceived - before.packetsReceived),
                    deltaBytes: Math.max(0, after.bytesReceived - before.bytesReceived),
                    deltaAudioEnergy: Math.max(0, after.totalAudioEnergy - before.totalAudioEnergy),
                    maxAudioLevel: Math.max(maxAudioLevel, after.audioLevel),
                    peakHz: bestPeakHz,
                    peakDb: Number.isFinite(bestPeakDb) ? bestPeakDb : null,
                  };
                })()""",
                session_id,
                timeout=25.0,
            )
        except Exception as exc:
            fft_err.append(exc)

    sampler_thread = threading.Thread(target=run_in_page_sampler, daemon=True)
    sampler_thread.start()
    time.sleep(0.25)

    tone_play_error: str | None = None
    try:
        if args.tone_cmd:
            subprocess.run(args.tone_cmd, shell=True, check=True)
        else:
            play_local_wav(temp_wav)
    except Exception as exc:
        tone_play_error = str(exc)

    sampler_thread.join(timeout=20.0)
    if fft_err:
        raise fft_err[0]
    adata = fft_holder.get("data") or {}

    delta_pkts = int(adata.get("deltaPackets") or 0)
    delta_bytes = int(adata.get("deltaBytes") or 0)
    delta_energy = float(adata.get("deltaAudioEnergy") or 0.0)
    level = float(adata.get("maxAudioLevel") or 0.0)
    peak_hz = adata.get("peakHz")
    peak_db = adata.get("peakDb")
    ctx_state = str(adata.get("ctxState") or "unknown")

    rtp_ok = delta_pkts >= 20 and delta_bytes >= 1000 and (delta_energy > 0.001 or level > 0.01)
    fft_ok = False
    fft_note = ""
    if ctx_state != "running":
        fft_ok = False
        fft_note = f"FFT failed (AudioContext={ctx_state})"
    elif peak_hz is not None and 405.0 <= float(peak_hz) <= 475.0:
        fft_ok = True
        fft_note = f"peak={float(peak_hz):.1f}Hz ({float(peak_db):.1f}dB)"
    else:
        fft_note = f"peak={peak_hz if peak_hz is None else f'{float(peak_hz):.1f}Hz'} (expected 440±35Hz)"

    mute_res: dict[str, Any] = {"ok": True}
    if tone_play_error is None and rtp_ok and fft_ok:
        mute_res = _check_sound_mute_toggle(cdp, session_id)

    mute_ok = bool(mute_res.get("ok"))
    c3_ok = (tone_play_error is None) and stereo_ok and rtp_ok and fft_ok and mute_ok
    c3_detail = (
        f"Δpackets={delta_pkts}, Δbytes={delta_bytes}, Δenergy={delta_energy:.4f}, "
        f"level={level:.3f}, {fft_note}, {stereo_note}, mute={'ok' if mute_ok else mute_res}"
    )
    if tone_play_error:
        c3_detail += f", tone_err={tone_play_error}"
    return CheckResult("3. Audio 440Hz E2E", c3_ok, c3_detail)
