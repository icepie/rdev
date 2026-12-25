import { api } from './api.js';
import { appPath, isNX } from './base.js';
import { copyTextToClipboard } from './clipboard-data.js';
import { getLanguage, localizeError, t } from './i18n.js';
import { formatNetworkPath } from './panels.js';

export const $ = (id) => document.getElementById(id);

const redactToken = (s) => String(s ?? '').replace(/\btoken=[^\s&'"`,;)\]]+/gi, 'token=<redacted>');

const TOUCH_CURSORS = {
  default: {
    cx: 3.8, cy: 2.3,
    svg: '<path d="M4 2.5L4 19.2L8.4 14.9L11.6 21.4L14.2 20.1L11 13.7L17.2 13.7Z" fill="#111114" stroke="#ffffff" stroke-width="1.65" stroke-linejoin="round"/>',
  },
  pointer: {
    cx: 9.2, cy: 2.2,
    svg: '<path d="M8.2 11.2V3.3a1.45 1.45 0 0 1 2.9 0v5.1h.6a1.35 1.35 0 0 1 2.4.7h.5a1.35 1.35 0 0 1 2.3.8h.3a1.35 1.35 0 0 1 2.3 1v3.7c0 3.7-2.4 6.2-5.9 6.2H11c-2.1 0-3.7-1-4.8-2.9l-2.3-3.8a1.45 1.45 0 0 1 2.4-1.6l1.9 2.2Z" fill="#ffffff" stroke="#111114" stroke-width="1.2" stroke-linejoin="round"/><path d="M11.3 9.2v2.9M14.1 9.8v2.5M16.9 10.6v2" fill="none" stroke="#111114" stroke-width="0.95" stroke-linecap="round"/>',
  },
  text: {
    cx: 12, cy: 12,
    svg: '<path d="M9 4h6M9 20h6M12 4v16" fill="none" stroke="#ffffff" stroke-width="3.4" stroke-linecap="round"/><path d="M9 4h6M9 20h6M12 4v16" fill="none" stroke="#111114" stroke-width="1.6" stroke-linecap="round"/>',
  },
  grab: {
    cx: 12, cy: 11,
    svg: '<path d="M7.8 11.8V6.1a1.35 1.35 0 0 1 2.7 0v3.7h.3V4.9a1.35 1.35 0 0 1 2.7 0v4.9h.3V5.8a1.35 1.35 0 0 1 2.7 0v4.4h.3V7.6a1.35 1.35 0 0 1 2.6 0v6.6c0 3.5-2.3 6-5.8 6h-2.4c-2.1 0-3.7-1-4.8-2.8l-1.9-3.1a1.4 1.4 0 0 1 2.3-1.6l1 1.3Z" fill="#ffffff" stroke="#111114" stroke-width="1.15" stroke-linejoin="round"/><path d="M10.6 9.8v2.4M13.6 9.8v2.4M16.6 10.2v2.2" fill="none" stroke="#111114" stroke-width="0.9" stroke-linecap="round"/>',
  },
  grabbing: {
    cx: 12, cy: 12,
    svg: '<path d="M7.5 11.4V9.3a1.35 1.35 0 0 1 2.7 0v-.5a1.35 1.35 0 0 1 2.7 0v.2a1.35 1.35 0 0 1 2.7 0v.6a1.35 1.35 0 0 1 2.6 0v4.8c0 3.2-2.2 5.4-5.5 5.4h-2.4c-2.1 0-3.6-1-4.6-2.7l-1.3-2.3a1.35 1.35 0 0 1 2.3-1.4l.8 1Z" fill="#ffffff" stroke="#111114" stroke-width="1.15" stroke-linejoin="round"/><path d="M10.3 9.8v2.2M13 9.8v2.2M15.7 10.2v2" fill="none" stroke="#111114" stroke-width="0.9" stroke-linecap="round"/>',
  },
  'ew-resize': {
    cx: 12, cy: 12,
    svg: '<path d="M3 12l4-3.5V11h10V8.5L21 12l-4 3.5V13H7v2.5Z" fill="#111114" stroke="#ffffff" stroke-width="1.4" stroke-linejoin="round"/>',
  },
  'ns-resize': {
    cx: 12, cy: 12,
    svg: '<path d="M12 3l3.5 4H13v10h2.5L12 21l-3.5-4H11V7H8.5Z" fill="#111114" stroke="#ffffff" stroke-width="1.4" stroke-linejoin="round"/>',
  },
  'nwse-resize': {
    cx: 12, cy: 12,
    svg: '<g transform="rotate(45 12 12)"><path d="M3 12l4-3.5V11h10V8.5L21 12l-4 3.5V13H7v2.5Z" fill="#111114" stroke="#ffffff" stroke-width="1.4" stroke-linejoin="round"/></g>',
  },
  'nesw-resize': {
    cx: 12, cy: 12,
    svg: '<g transform="rotate(-45 12 12)"><path d="M3 12l4-3.5V11h10V8.5L21 12l-4 3.5V13H7v2.5Z" fill="#111114" stroke="#ffffff" stroke-width="1.4" stroke-linejoin="round"/></g>',
  },
  move: {
    cx: 12, cy: 12,
    svg: '<path d="M12 2.5l3 3.2h-2v4.3h4.3V8l3.2 3-3.2 3v-2H13v4.3h2L12 21.5l-3-3.2h2V14H6.7v2L3.5 13l3.2-3v2H11V5.7H9Z" fill="#111114" stroke="#ffffff" stroke-width="1.25" stroke-linejoin="round"/>',
  },
  crosshair: {
    cx: 12, cy: 12,
    svg: '<path d="M12 4v16M4 12h16" stroke="#ffffff" stroke-width="3.2" stroke-linecap="round"/><path d="M12 4v16M4 12h16" stroke="#111114" stroke-width="1.5" stroke-linecap="round"/>',
  },
  'not-allowed': {
    cx: 12, cy: 12,
    svg: '<circle cx="12" cy="12" r="7.5" fill="rgba(17,17,20,0.85)" stroke="#ffffff" stroke-width="1.7"/><path d="M7.2 7.2l9.6 9.6" stroke="#f87171" stroke-width="2" stroke-linecap="round"/>',
  },
};

export function createWeakNetworkDetector({ warmupTicks = 5, requiredStreak = 4 } = {}) {
  let ticks = 0;
  let streak = 0;
  let triggered = false;
  return {
    reset() {
      ticks = 0;
      streak = 0;
      triggered = false;
    },
    sample({ rttMs = null, lossPct = 0, pktsDelta = 0, framesDroppedDelta = 0, canTrigger = true } = {}) {
      if (triggered) return { trigger: false, congested: false, streak };
      ticks++;
      if (ticks <= warmupTicks) {
        streak = 0;
        return { trigger: false, congested: false, streak: 0 };
      }
      const pkts = Number.isFinite(pktsDelta) ? pktsDelta : 0;
      const loss = Number.isFinite(lossPct) ? lossPct : 0;
      const rtt = Number.isFinite(rttMs) ? rttMs : null;
      const dropped = Number.isFinite(framesDroppedDelta) ? framesDroppedDelta : 0;
      const congested =
        (pkts >= 20 && loss >= 5) ||
        (rtt !== null && rtt >= 220 && pkts >= 10) ||
        (dropped >= 5 && pkts >= 10);
      if (congested) {
        streak++;
        if (streak >= requiredStreak) {
          if (!canTrigger) return { trigger: false, congested: true, streak };
          triggered = true;
          return { trigger: true, congested: true, streak };
        }
        return { trigger: false, congested: true, streak };
      }
      streak = 0;
      return { trigger: false, congested: false, streak: 0 };
    },
  };
}

export function resolveSlowConnectActions({
  ice = 'new',
  pkts = 0,
  decoded = 0,
  codecMime = '',
  codecPref = 'auto',
  dataSaver = false,
  canH264 = true,
} = {}) {
  const iceReady = ice === 'connected' || ice === 'completed';
  const decodeStalled = iceReady && pkts > 0 && decoded === 0;
  const alreadyH264 = codecPref === 'H264' || /h264/i.test(codecMime || '');
  return {
    showDataSaver: !dataSaver,
    showFallbackH264: Boolean(decodeStalled && canH264 && !alreadyH264),
  };
}

const CAPTURE_CAUSE_CONTEXTS = new Set([
  'Web Viewer reconnect',
  'WebRTC video stream',
  'WebRTC session',
  'WebRTC signaling',
]);

export function shouldProbeHostCaptureCause(aiDiag) {
  return Boolean(aiDiag && CAPTURE_CAUSE_CONTEXTS.has(aiDiag.context));
}

export function resolveHostCaptureCause(status) {
  if (status?.lastSessionErrorCode === 'session-locked') {
    return {
      code: 'session-locked',
      message: t('conn.sessionLocked'),
      rawError: typeof status.lastSessionError === 'string' ? status.lastSessionError : '',
    };
  }
  return null;
}

let activeTouchCursorShape = 'default';

export function setTouchCursorShape(shape) {
  const touchCursor = $('touchCursor');
  if (!touchCursor) return;
  if (shape === 'none') {
    activeTouchCursorShape = 'none';
    touchCursor.style.display = 'none';
    return;
  }
  touchCursor.style.display = '';
  const key = TOUCH_CURSORS[shape] ? shape : 'default';
  if (key === activeTouchCursorShape) return;
  activeTouchCursorShape = key;
  const spec = TOUCH_CURSORS[key];
  const svg = touchCursor.querySelector('svg');
  if (!svg) return;
  touchCursor.style.setProperty('--cx', spec.cx + 'px');
  touchCursor.style.setProperty('--cy', spec.cy + 'px');
  svg.innerHTML = spec.svg;
}

export function resetRemoteCursor() {
  const stage = $('stage');
  if (stage) {
    stage.classList.remove('cursor-embedded');
    stage.style.cursor = '';
  }
  setTouchCursorShape('default');
}

export function initOverlay({
  getHost,
  getPrefs,
  getPanels,
  getTransfer,
  session,
  getCurrent = () => session?.current,
  getConnStates = () => session?.getConnStates?.() || { ice: 'none', conn: 'none' },
  getRtcStats = () => session?.getRtcStats?.() ?? null,
  refreshRtcStats = () => session?.snapshotRtcStats?.(),
  recordRtcStats = (stats, pc) => session?.recordRtcStats?.(stats, pc),
  readInboundVideoDiag = (pc) => session?.readInboundVideoDiag?.(pc),
  clearConnectOverlay = () => session?.clearConnectOverlay?.(),
  reveal,
  load,
} = {}) {
  let hostUpdating = false;
  let completedUpdateVersion = sessionStorage.getItem('tailremote-updated-version');
  sessionStorage.removeItem('tailremote-updated-version');
  let updatePollTimer;
  let updatePollGeneration = 0;
  let hudTimer;
  let hudPrev = null;
  let hudPath = '';
  let hudPathSession = null;
  let hudPathFetchedAt = 0;
  const statsListeners = new Set();
  let latestStats = null;
  const weakNet = createWeakNetworkDetector();
  let weakNetSession = null;
  let lastAIDiag = null;
  let aiCopyResetTimer = null;
  let slowConnectTimer;
  let slowConnectPoll;
  let connectionShowSeq = 0;
  let hostCauseProbeInFlight = null;
  let hostCauseProbeAt = 0;
  let hostCauseCached = null;
  activeTouchCursorShape = 'default';

  const probeHostCaptureCause = async (force = false) => {
    const now = Date.now();
    if (!force && now - hostCauseProbeAt < 1500) return hostCauseCached;
    if (hostCauseProbeInFlight) return hostCauseProbeInFlight;
    hostCauseProbeInFlight = (async () => {
      try {
        const status = await api('/api/status');
        hostCauseCached = resolveHostCaptureCause(status);
        hostCauseProbeAt = Date.now();
        return hostCauseCached;
      } catch {
        return null;
      } finally {
        hostCauseProbeInFlight = null;
      }
    })();
    return hostCauseProbeInFlight;
  };

  const clearCompletedUpdateVersion = () => {
    completedUpdateVersion = null;
  };

  const subscribeRtcStats = (listener) => {
    statsListeners.add(listener);
    return () => statsListeners.delete(listener);
  };

  const getLatestRtcStats = (targetSession) =>
    latestStats && latestStats.session === targetSession && performance.now() - latestStats.at < 2000
      ? latestStats.report
      : null;

  const notifyStats = (targetSession, report, error) => {
    for (const listener of statsListeners) {
      try {
        listener(targetSession, report, error);
      } catch {}
    }
  };

  const receiveHostUpdate = (update) => {
    const panels = getPanels();
    panels.refreshUpdate(update);
    if (hostUpdating && ['error', 'available', 'idle'].includes(update?.state)) {
      hostUpdating = false;
      ++updatePollGeneration;
      clearTimeout(updatePollTimer);
      sessionStorage.removeItem('tailremote-updated-version');
      completedUpdateVersion = null;
      const session = getCurrent();
      if (session?.pc.connectionState === 'connected') {
        $('connection').hidden = true;
        $('connectionSub').hidden = true;
        session.armFirstFrameWatchdog?.();
      } else showConnection(update.error ? localizeError(update.error) : t('update.failed'), true, {
        context: 'Host update',
        error: update.error || 'Update failed',
      });
      if (update.state === 'error') getTransfer().showToast(update.error ? localizeError(update.error) : t('update.failed'), 5000);
      return;
    }
    if (update?.state !== 'installing' || hostUpdating) return;
    panels.closePanel();
    sessionStorage.setItem('tailremote-updated-version', update.available || '');
    showConnection(t('update.reconnectingTitle', { version: update.available || '' }));
    hostUpdating = true;
    $('connectionSub').textContent = t('update.reconnectingSub');
    $('connectionSub').hidden = false;
    const expectedVersion = update.available;
    const pollGeneration = ++updatePollGeneration;
    const deadline = Date.now() + 45000;
    const poll = async () => {
      if (!hostUpdating || pollGeneration !== updatePollGeneration) return;
      const remaining = deadline - Date.now();
      if (remaining <= 0) {
        hostUpdating = false;
        showConnection(t('conn.lost'), true, {
          context: 'Host update reconnect',
          error: 'Timed out waiting for host after update',
        });
        return;
      }
      try {
        const response = await fetch(appPath('/api/status'), { cache: 'no-store', signal: AbortSignal.timeout(Math.min(remaining, 2000)) });
        if (!hostUpdating || pollGeneration !== updatePollGeneration) return;
        if (response.ok) {
          const status = await response.json();
          if (!hostUpdating || pollGeneration !== updatePollGeneration) return;
          if (expectedVersion && status.update?.current === expectedVersion) {
            location.reload();
            return;
          }
          receiveHostUpdate(status.update);
        }
      } catch {}
      if (hostUpdating && pollGeneration === updatePollGeneration) {
        updatePollTimer = setTimeout(poll, Math.min(350, Math.max(0, deadline - Date.now())));
      }
    };
    updatePollTimer = setTimeout(poll, 400);
  };

  function setRevealNetState(state) {
    const bar = $('revealBar');
    if (!bar) return;
    if (!state || state === 'ok') delete bar.dataset.net;
    else bar.dataset.net = state;
  }

  function setRevealRelayState(path) {
    const bar = $('revealBar');
    if (!bar) return;
    const isRelay = typeof path === 'string' && path.startsWith('relay:');
    if (isRelay) {
      bar.dataset.relay = 'true';
      bar.title = t('toolbar.showControls') + ' (' + formatNetworkPath(path) + ')';
    } else {
      delete bar.dataset.relay;
      bar.title = t('toolbar.showControls');
    }
  }

  const resetWeakNetworkDetector = () => {
    weakNet.reset();
    weakNetSession = getCurrent() || null;
  };

  const refreshHud = () => {
    clearInterval(hudTimer);
    hudPrev = null;
    const hud = $('statsHud');
    const showHud = Boolean(getPrefs()?.hud);
    hud.hidden = !showHud;
    if (showHud) {
      $('statsHudText').textContent = t('hud.connecting');
      $('statsHudDot').className = 'hudDot';
    }
    const sampleHud = async () => {
      if (document.visibilityState !== 'visible') return;
      const curSession = getCurrent();
      if (!curSession) {
        latestStats = null;
        setRevealNetState('ok');
        setRevealRelayState('');
        hudPath = '';
        hudPathSession = null;
        if (weakNetSession !== null) {
          weakNet.reset();
          weakNetSession = null;
        }
        return;
      }
      if (curSession !== weakNetSession) {
        weakNet.reset();
        weakNetSession = curSession;
      }
      if (curSession.pc.connectionState === 'disconnected' || curSession.pc.connectionState === 'failed') {
        latestStats = null;
        setRevealNetState('err');
        weakNet.reset();
        weakNetSession = null;
        if (statsListeners.size > 0) {
          try {
            const report = await curSession.pc.getStats();
            if (curSession !== getCurrent()) return;
            latestStats = { session: curSession, report, at: performance.now() };
            recordRtcStats?.(report, curSession.pc);
            notifyStats(curSession, report, null);
          } catch (err) {
            if (curSession === getCurrent()) notifyStats(curSession, null, err);
          }
        }
        return;
      }
      if (curSession.id) {
        const nowMs = Date.now();
        if (hudPathSession !== curSession || nowMs - hudPathFetchedAt >= 5000) {
          hudPathSession = curSession;
          hudPathFetchedAt = nowMs;
          api('/api/sessions/' + encodeURIComponent(curSession.id) + '/stats')
            .then((rec) => {
              if (getCurrent() !== curSession) return;
              hudPath = rec.networkPath || '';
              setRevealRelayState(hudPath);
            })
            .catch(() => {});
        }
      }
      try {
        const report = await curSession.pc.getStats();
        if (curSession !== getCurrent()) return;
        latestStats = { session: curSession, report, at: performance.now() };
        recordRtcStats?.(report, curSession.pc);
        notifyStats(curSession, report, null);
        let videoIn, codec, pair;
        for (const s of report.values()) {
          if (s.type === 'inbound-rtp' && s.kind === 'video') videoIn = s;
          if (s.type === 'candidate-pair' && s.nominated && s.state === 'succeeded') pair = s;
        }
        if (videoIn?.codecId) codec = report.get(videoIn.codecId);
        if (!videoIn) return;
        const now = videoIn.timestamp;
        const bytes = videoIn.bytesReceived ?? 0;
        const recv = videoIn.packetsReceived ?? 0;
        const lost = videoIn.packetsLost ?? 0;
        const dropped = videoIn.framesDropped ?? 0;
        let mbps = null, lossPct = 0, pktsDelta = 0, framesDroppedDelta = 0, hasDelta = false;
        if (hudPrev && hudPrev.session === curSession && now > hudPrev.now) {
          hasDelta = true;
          const dt = (now - hudPrev.now) / 1000;
          mbps = ((bytes - hudPrev.bytes) * 8) / (dt * 1e6);
          const dRecv = Math.max(0, recv - hudPrev.recv);
          const dLost = Math.max(0, lost - hudPrev.lost);
          pktsDelta = dRecv + dLost;
          lossPct = pktsDelta > 0 ? (dLost * 100) / pktsDelta : 0;
          framesDroppedDelta = Math.max(0, dropped - hudPrev.dropped);
        }
        hudPrev = { session: curSession, now, bytes, recv, lost, dropped };
        const fps = Number.isFinite(videoIn.framesPerSecond) ? Math.round(videoIn.framesPerSecond) : null;
        const rtt = Number.isFinite(pair?.currentRoundTripTime) ? Math.round(pair.currentRoundTripTime * 1000) : null;
        const barState =
          (rtt !== null && rtt >= 260) || lossPct >= 4
            ? 'err'
            : (rtt !== null && rtt >= 120) || lossPct >= 1
              ? 'warn'
              : 'ok';
        setRevealNetState(barState);
        if (hasDelta && curSession.pc.connectionState === 'connected') {
          const prefs = getPrefs();
          const transfer = getTransfer?.();
          const canShow = Boolean(prefs && transfer && !transfer.hasActionToast?.());
          const check = weakNet.sample({
            rttMs: rtt,
            lossPct,
            pktsDelta,
            framesDroppedDelta,
            canTrigger: canShow,
          });
          if (check.trigger) {
            if (!prefs.dataSaver) {
              transfer.showToast(t('net.slowHint'), {
                actionLabel: t('panel.dataSaver'),
                onAction: () => {
                  getPanels()?.setDataSaver?.(true);
                  transfer.hideToast?.();
                },
                autoHideMs: 12000,
              });
            } else {
              transfer.showToast(t('net.slowHintCheckRelay'), { autoHideMs: 10000 });
            }
          }
        }
        if (!getPrefs()?.hud) return;
        const relayLabel = hudPath.startsWith('relay:') ? formatNetworkPath(hudPath) : null;
        const parts = [
          codec?.mimeType ? codec.mimeType.split('/')[1]?.toUpperCase() : null,
          fps !== null ? fps + ' fps' : null,
          rtt !== null ? rtt + ' ms' : null,
          relayLabel,
          mbps !== null ? mbps.toFixed(1) + ' Mbps' : null,
          lossPct >= 0.1 ? t('hud.loss', { pct: lossPct.toFixed(1) }) : t('hud.loss', { pct: '0' }),
        ].filter(Boolean);
        $('statsHudText').textContent = parts.join(' · ') || t('hud.waiting');
        const state =
          (rtt !== null && rtt >= 100) || lossPct >= 3
            ? 'err'
            : (rtt !== null && rtt >= 40) || lossPct >= 1
              ? 'warn'
              : 'ok';
        $('statsHudDot').className = 'hudDot ' + state;
      } catch (err) {
        if (curSession === getCurrent()) notifyStats(curSession, null, err);
      }
    };
    if (document.visibilityState !== 'visible') return;
    sampleHud();
    hudTimer = setInterval(sampleHud, 1000);
  };

  function buildAIPrompt(diag, rtcStats = null) {
    const lang = getLanguage();
    const isZh = lang === 'zh-Hans' || lang === 'zh-Hant';
    const host = getHost();
    const prefs = getPrefs();
    const platform = `Web Viewer (${navigator.userAgent})`;
    const version = host?.update?.current || host?.version || 'unknown';
    const ctx = redactToken(diag.context || 'Web Viewer');
    const err = redactToken(diag.error || 'Unknown error');
    const session = getCurrent();
    const { ice, conn } = getConnStates();
    const statusParts = [
      `url=${redactToken(location.href)}`,
      `hostPlatform=${host?.platform || 'unknown'}`,
      `ice=${session?.pc?.iceConnectionState || ice}`,
      `conn=${session?.pc?.connectionState || conn}`,
    ];
    if (prefs) statusParts.push(`codec=${prefs.codec}, fps=${prefs.fps}, mode=${prefs.dataSaver ? 'dataSaver' : 'auto'}`);
    if (host?.networkPath) statusParts.push(`path=${host.networkPath}`);
    if (host?.virtualDisplayDriverDisabled) statusParts.push('vdd=disabled');
    if (diag.hostErrorCode) statusParts.push(`hostCause=${diag.hostErrorCode}`);
    if (diag.hostError) statusParts.push(`hostError=${diag.hostError}`);
    if (rtcStats) statusParts.push(rtcStats);
    const status = redactToken(statusParts.join(', '));
    if (isZh) {
      return `${isNX ? '排查 NX 远程桌面问题' : '参考 https://tailremote.com/SKILL.md 排查以下问题'}：\n平台: ${platform}\n版本: ${version}\n场景: ${ctx}\n错误: ${err}\n状态: ${status}`;
    }
    return `${isNX ? 'Troubleshoot NX Remote Desktop' : 'Troubleshoot this issue using https://tailremote.com/SKILL.md'}:\nPlatform: ${platform}\nVersion: ${version}\nContext: ${ctx}\nError: ${err}\nStatus: ${status}`;
  }

  const showConnection = (title, failed = false, aiDiag = null) => {
    if (hostUpdating) return;
    const seq = ++connectionShowSeq;
    $('connectionSub').hidden = true;
    clearConnectOverlay();
    $('connection').hidden = false;
    $('connection').classList.toggle('failed', failed);
    $('connectionTitle').textContent = title;
    $('authForm').hidden = true;
    $('authError').hidden = true;
    $('switchDirection').hidden = true;
    $('keepDirection').hidden = true;
    $('addVirtualButton').hidden = true;
    $('dataSaverButton').hidden = true;
    $('fallbackH264Button').hidden = true;
    $('reconnect').hidden = !failed;
    const copyBtn = $('copyForAI');
    clearTimeout(aiCopyResetTimer);
    aiCopyResetTimer = null;
    copyBtn.classList.remove('copied');
    copyBtn.textContent = t('ai.copy');
    if (failed && aiDiag) {
      lastAIDiag = aiDiag;
      copyBtn.hidden = false;
      void refreshRtcStats?.();
      if (shouldProbeHostCaptureCause(aiDiag)) {
        void probeHostCaptureCause(true).then((cause) => {
          if (seq !== connectionShowSeq || hostUpdating || $('connection').hidden || !$('connection').classList.contains('failed')) return;
          if (!cause) return;
          $('connectionTitle').textContent = cause.message;
          $('dataSaverButton').hidden = true;
          $('fallbackH264Button').hidden = true;
          if (lastAIDiag === aiDiag) {
            lastAIDiag = { ...aiDiag, hostErrorCode: cause.code, hostError: cause.rawError };
          }
        });
      }
    } else {
      lastAIDiag = null;
      copyBtn.hidden = true;
    }
    if (failed) clearSlowConnect();
    reveal();
  };

  const clearSlowConnect = () => {
    clearTimeout(slowConnectTimer);
    clearInterval(slowConnectPoll);
    slowConnectTimer = null;
    slowConnectPoll = null;
    $('dataSaverButton').hidden = true;
    $('fallbackH264Button').hidden = true;
  };

  const startSlowConnectDiag = (curSession) => {
    clearSlowConnect();
    const updateDiag = async () => {
      if (hostUpdating || getCurrent() !== curSession || $('connection').hidden || $('connection').classList.contains('failed')) {
        clearSlowConnect();
        return;
      }
      const ice = curSession.pc.iceConnectionState || 'new';
      const diag = await readInboundVideoDiag?.(curSession.pc);
      const pkts = diag?.packetsReceived || 0;
      const decoded = diag?.framesDecoded || 0;
      const codecMime = diag?.codec || '';
      if (hostUpdating || getCurrent() !== curSession || $('connection').hidden || $('connection').classList.contains('failed')) return;
      const sub = $('connectionSub');
      if (ice !== 'connected' && ice !== 'completed') {
        sub.textContent = t('conn.diagIce');
      } else if (pkts === 0) {
        const cause = await probeHostCaptureCause();
        if (hostUpdating || getCurrent() !== curSession || $('connection').hidden || $('connection').classList.contains('failed')) return;
        if (cause) {
          sub.textContent = cause.message;
          sub.hidden = false;
          $('dataSaverButton').hidden = true;
          $('fallbackH264Button').hidden = true;
          return;
        }
        sub.textContent = t('conn.diagNoVideo');
      } else {
        sub.textContent = t('conn.diagDecode');
      }
      sub.hidden = false;
      const host = getHost();
      const prefs = getPrefs();
      const hostCodecs = Array.isArray(host?.codecs) ? host.codecs : [];
      const canH264 = hostCodecs.length === 0 || hostCodecs.includes('H264');
      const actions = prefs
        ? resolveSlowConnectActions({
            ice,
            pkts,
            decoded,
            codecMime,
            codecPref: prefs.codec,
            dataSaver: prefs.dataSaver,
            canH264,
          })
        : { showDataSaver: false, showFallbackH264: false };
      $('dataSaverButton').hidden = !actions.showDataSaver;
      $('fallbackH264Button').hidden = !actions.showFallbackH264;
    };
    slowConnectTimer = setTimeout(() => {
      slowConnectTimer = null;
      updateDiag();
      slowConnectPoll = setInterval(updateDiag, 1000);
    }, 4000);
  };

  const showAuth = (message = '') => {
    showConnection(t('conn.authPrompt'), true);
    $('reconnect').hidden = true;
    $('authForm').hidden = false;
    $('authError').textContent = message;
    $('authError').hidden = !message;
    $('authSubmit').disabled = false;
    setTimeout(() => $('authToken').focus(), 0);
  };

  $('authForm').onsubmit = async (event) => {
    event.preventDefault();
    const token = $('authToken').value.trim();
    if (!token) return;
    $('authSubmit').disabled = true;
    $('authError').hidden = true;
    try {
      await api('/api/auth', 'POST', { token });
      $('authToken').value = '';
      showConnection(t('conn.connecting'));
      await load();
    } catch (error) {
      showAuth(error.message || t('conn.badToken'));
    }
  };

  $('copyForAI').onclick = async () => {
    const diag = lastAIDiag;
    if (!diag) return;
    const prompt = buildAIPrompt(diag, getRtcStats?.());
    const ok = await copyTextToClipboard(prompt);
    if (!ok) return;
    const btn = $('copyForAI');
    btn.textContent = t('ai.copied');
    btn.classList.add('copied');
    clearTimeout(aiCopyResetTimer);
    aiCopyResetTimer = setTimeout(() => {
      aiCopyResetTimer = null;
      btn.textContent = t('ai.copy');
      btn.classList.remove('copied');
    }, 2000);
  };

  document.addEventListener('visibilitychange', () => {
    if (document.visibilityState !== 'visible') {
      clearInterval(hudTimer);
      hudTimer = null;
      return;
    }
    if (getPrefs?.()) refreshHud();
  });

  return {
    get hostUpdating() {
      return hostUpdating;
    },
    get completedUpdateVersion() {
      return completedUpdateVersion;
    },
    clearCompletedUpdateVersion,
    receiveHostUpdate,
    refreshHud,
    resetWeakNetworkDetector,
    showConnection,
    clearSlowConnect,
    startSlowConnectDiag,
    showAuth,
    subscribeRtcStats,
    getLatestRtcStats,
  };
}
