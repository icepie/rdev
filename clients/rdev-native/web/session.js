import { codecName, createHevcFallbackTracker, createJitterBufferController, hasMain10HEVC, isHevcDecodeFailure, setViewerOffer, sortVideoCodecs, supportsEfficientHEVC } from './codec.js';
export { codecName, createHevcFallbackTracker, isHevcDecodeFailure };
import { api, getClientId } from './api.js';
import { resolveOfferMaxSize } from './display-mode.js';
import { t } from './i18n.js';
import { inputSender } from './input.js';
import { decodeHostMessage } from './input-sender.js';
import {
  $,
  resetRemoteCursor,
  resolveSlowConnectActions,
  setTouchCursorShape,
} from './overlay.js';
import { createPresentationWatchdog } from './presentation-watchdog.js';

const AUTO_RECONNECT_DELAYS = [250, 500, 1000, 2000, 3500, 5000];
const AUTO_RECONNECT_STEADY_DELAY_MS = 5000;
const AUTO_RECONNECT_MAX_MS = 120000;
const ALLOWED_CURSOR_SHAPES = new Set([
  'default', 'none', 'text', 'pointer', 'ew-resize', 'ns-resize', 'nwse-resize',
  'nesw-resize', 'move', 'wait', 'progress', 'crosshair', 'not-allowed', 'grab', 'grabbing',
]);

export function summarizeRtcStats(stats) {
  if (!stats) return null;
  let rxBytes = 0;
  let decFrames = 0;
  let selectedPairId = null;
  let bestPair = null;
  let bestRank = -1;
  const local = new Set();
  const remote = new Set();
  const pairRank = (p) => {
    if (p.selected) return 6;
    if (p.nominated && p.state === 'succeeded') return 5;
    if (p.state === 'succeeded') return 4;
    if (p.nominated) return 3;
    if (p.state === 'in-progress') return 2;
    if (p.state === 'failed') return 1;
    return 0;
  };
  for (const r of stats.values()) {
    if (r.type === 'inbound-rtp' && (r.kind === 'video' || r.mediaType === 'video')) {
      rxBytes = Number(r.bytesReceived || 0);
      decFrames = Number(r.framesDecoded || 0);
    } else if (r.type === 'transport' && r.selectedCandidatePairId) {
      selectedPairId = r.selectedCandidatePairId;
    } else if (r.type === 'candidate-pair') {
      const rank = pairRank(r);
      if (rank > bestRank) {
        bestRank = rank;
        bestPair = r;
      }
    } else if (r.type === 'local-candidate') {
      local.add(`${r.candidateType || '?'}/${r.protocol || '?'}`);
    } else if (r.type === 'remote-candidate') {
      remote.add(`${r.candidateType || '?'}/${r.protocol || '?'}`);
    }
  }
  const pair = (selectedPairId && stats.get?.(selectedPairId)) || bestPair;
  let pairStr = 'none';
  if (pair) {
    const lc = pair.localCandidateId ? stats.get?.(pair.localCandidateId) : null;
    const rc = pair.remoteCandidateId ? stats.get?.(pair.remoteCandidateId) : null;
    const proto = lc?.protocol || rc?.protocol || '?';
    pairStr = `${pair.state || 'unknown'}(${lc?.candidateType || '?'}->${rc?.candidateType || '?'},${proto})`;
  }
  return [
    `rxBytes=${rxBytes}`,
    `decFrames=${decFrames}`,
    `pair=${pairStr}`,
    `local=${local.size ? [...local].join('+') : 'none'}`,
    `remote=${remote.size ? [...remote].join('+') : 'none'}`,
  ].join(', ');
}

export async function readInboundVideoDiag(pc, onStats) {
  try {
    const stats = await pc.getStats();
    onStats?.(stats, pc);
    for (const report of stats.values()) {
      if (report.type === 'inbound-rtp' && (report.kind === 'video' || report.mediaType === 'video')) {
        const codec = report.codecId ? stats.get?.(report.codecId)?.mimeType || '' : '';
        return {
          framesDecoded: typeof report.framesDecoded === 'number' ? report.framesDecoded : null,
          framesReceived: Number(report.framesReceived || 0),
          packetsReceived: Number(report.packetsReceived || 0),
          packetsLost: Number(report.packetsLost || 0),
          codec,
        };
      }
    }
  } catch {}
  return null;
}

export function initSession({
  touchViewer,
  getHost,
  getDisplay,
  getPrefs,
  refreshSound,
  scheduleHide,
  onFirstFrame,
  onDisplayChange,
  getInput,
  getTransfer,
  getOverlay,
  overlay,
}) {
  const ov = () => overlay || getOverlay?.();
  const video = $('screen');
  const stage = $('stage');
  const panel = $('panel');
  let current = null;
  let lastIceState = 'none';
  let lastConnState = 'none';
  let lastRtcStats = null;
  let version = 0;
  let connectOverlayTimer;
  let autoReconnectTimer = null;
  let disconnectTimer = null;
  let autoReconnectAttempts = 0;
  let autoReconnectStartedAt = 0;
  let pendingReconnect = false;
  let suppressAutoReconnect = false;
  let startupRecoveryAttempts = 0;
  let hevcAutoFallback = false;
  const hevcTracker = createHevcFallbackTracker();
  let foregroundWatchdog = null;
  let pauseResumeTimer = null;
  let pauseResumeAttempts = 0;

  const recordRtcStats = (stats, pc = current?.pc) => {
    const summary = summarizeRtcStats(stats);
    if (summary && (!current || current.pc === pc)) lastRtcStats = summary;
    return summary;
  };

  const snapshotRtcStats = async (pc = current?.pc, timeoutMs = 250) => {
    if (!pc || pc.connectionState === 'closed') return lastRtcStats;
    let timer;
    try {
      const stats = await Promise.race([
        pc.getStats(),
        new Promise((resolve) => { timer = setTimeout(() => resolve(null), timeoutMs); }),
      ]);
      return (stats ? recordRtcStats(stats, pc) : null) || lastRtcStats;
    } catch {
      return lastRtcStats;
    } finally {
      clearTimeout(timer);
    }
  };

  const readSessionVideoDiag = (pc) => readInboundVideoDiag(pc, recordRtcStats);

  const clearConnectOverlay = () => clearTimeout(connectOverlayTimer);
  const setSuppressAutoReconnect = (value) => { suppressAutoReconnect = value; };
  const resetStartupRecovery = () => {
    startupRecoveryAttempts = 0;
    hevcTracker.reset();
  };
  const resetHevcAutoFallback = () => {
    hevcAutoFallback = false;
    hevcTracker.reset();
  };

  function clearAutoReconnect(resetAttempts = false) {
    clearTimeout(autoReconnectTimer);
    autoReconnectTimer = null;
    clearTimeout(disconnectTimer);
    disconnectTimer = null;
    pendingReconnect = false;
    if (resetAttempts) {
      autoReconnectAttempts = 0;
      autoReconnectStartedAt = 0;
    }
  }

  function scheduleAutoReconnect(fallbackMessage) {
    if (ov()?.hostUpdating || suppressAutoReconnect || !getDisplay()) return false;
    clearTimeout(autoReconnectTimer);
    autoReconnectTimer = null;
    clearTimeout(disconnectTimer);
    disconnectTimer = null;
    if (document.visibilityState !== 'visible') {
      pendingReconnect = true;
      return true;
    }
    const now = Date.now();
    if (!autoReconnectStartedAt) autoReconnectStartedAt = now;
    const delay = autoReconnectAttempts < AUTO_RECONNECT_DELAYS.length
      ? AUTO_RECONNECT_DELAYS[autoReconnectAttempts]
      : AUTO_RECONNECT_STEADY_DELAY_MS;
    if (autoReconnectAttempts > 0 && (now - autoReconnectStartedAt) + delay > AUTO_RECONNECT_MAX_MS) {
      clearAutoReconnect(true);
      ov()?.showConnection(t('conn.lost'), true, {
        context: 'Web Viewer reconnect',
        error: fallbackMessage || 'Auto-reconnect exhausted',
      });
      return false;
    }
    autoReconnectAttempts++;
    const host = getHost();
    ov()?.showConnection(host?.name ? t('conn.connectingTo', { name: host.name }) : t('conn.connecting'), false);
    autoReconnectTimer = setTimeout(() => {
      autoReconnectTimer = null;
      if (!ov()?.hostUpdating && !suppressAutoReconnect && getDisplay()) connect();
    }, delay);
    return true;
  }

  function clearFirstFrameWatchdog(session, resetAttempts = false) {
    if (session?.firstFrameTimer) {
      clearTimeout(session.firstFrameTimer);
      session.firstFrameTimer = null;
    }
    if (resetAttempts) {
      startupRecoveryAttempts = 0;
      hevcTracker.reset();
    }
  }

  function retire(session, { pageExit = false, deleteRemote = true } = {}) {
    if (!session) return;
    session.stopJb?.();
    session.stopPresentationWatchdog?.();
    clearFirstFrameWatchdog(session, false);
    session.sendInput?.cancelPending?.();
    if (session === current) {
      clearTimeout(pauseResumeTimer);
      pauseResumeTimer = null;
      pauseResumeAttempts = 0;
      getInput().releaseAll();
      getTransfer?.()?.resetSession?.();
    }
    session.pc.close();
    if (deleteRemote && session.id) {
      const path = '/api/sessions/' + encodeURIComponent(session.id);
      fetch(path, { method: 'DELETE', keepalive: pageExit }).catch(() => {});
    }
  }

  function stopSession({ deleteRemote = true } = {}) {
    ov()?.clearSlowConnect();
    clearAutoReconnect(true);
    clearFirstFrameWatchdog(current, true);
    clearTimeout(foregroundWatchdog);
    foregroundWatchdog = null;
    clearTimeout(pauseResumeTimer);
    pauseResumeTimer = null;
    pauseResumeAttempts = 0;
    ++version;
    clearTimeout(connectOverlayTimer);
    retire(current, { deleteRemote });
    current = null;
    resetRemoteCursor();
    video.srcObject = null;
    $('sound').disabled = true;
  }

  const retireOnPageHide = () => {
    ++version;
    retire(current, { pageExit: true });
    current = null;
    resetRemoteCursor();
  };

  const tabId = Math.random().toString(36).slice(2);
  const tabChannel = typeof BroadcastChannel === 'function' ? new BroadcastChannel('tailremote.sessions') : null;
  const claimTab = (displayId) => tabChannel?.postMessage({ type: 'claim', tabId, displayId });
  if (tabChannel) {
    tabChannel.onmessage = ({ data }) => {
      if (!data || data.type !== 'claim' || data.tabId === tabId) return;
      const display = getDisplay();
      if (!display || data.displayId !== display.id || !current) return;
      suppressAutoReconnect = true;
      stopSession();
      ov()?.showConnection(t('conn.activeOtherTab'), true);
    };
  }

  async function connect(switchDirection = false) {
    suppressAutoReconnect = false;
    clearAutoReconnect(false);
    const generation = ++version;
    const hadPicture = Boolean(video.srcObject && video.videoWidth > 0 && $('connection').hidden);
    clearTimeout(connectOverlayTimer);
    retire(current);
    current = null;
    lastRtcStats = null;
    resetRemoteCursor();
    if (!hadPicture) video.srcObject = null;
    $('sound').disabled = true;
    const host = getHost();
    const display = getDisplay();
    const prefs = getPrefs();
    if (!display || !prefs) return;
    claimTab(display.id);
    if (hadPicture) {
      connectOverlayTimer = setTimeout(() => {
        if (generation === version) ov()?.showConnection(t('conn.connectingTo', { name: host.name }));
      }, 1500);
    } else if (ov()?.completedUpdateVersion) {
      ov().showConnection(t('update.reconnectingTitle', { version: ov().completedUpdateVersion }));
      $('connectionSub').textContent = t('update.reconnectingSub');
      $('connectionSub').hidden = false;
    } else {
      ov()?.showConnection(t('conn.connectingTo', { name: host.name }));
    }
    try {
      if (!window.RTCPeerConnection) throw new Error(t('conn.noWebRTC'));
      let iceConfig = {};
      try {
        const cfg = await api('/api/webrtc-config', 'GET');
        if (cfg && Array.isArray(cfg.iceServers)) iceConfig.iceServers = cfg.iceServers;
        if (cfg && cfg.iceTransportPolicy === 'relay') iceConfig.iceTransportPolicy = 'relay';
      } catch {}
      const pc = new RTCPeerConnection(iceConfig);
      const channel = pc.createDataChannel('input');
      channel.binaryType = 'arraybuffer';
      const mouseChannel = pc.createDataChannel('mouse', { ordered: false, maxRetransmits: 0 });
      const session = {
        pc,
        sendInput: inputSender(channel, mouseChannel),
        sendRaw: (text) => {
          if (channel.readyState !== 'open') return false;
          channel.send(text);
          return true;
        },
        audio: prefs.audio,
        id: null,
        offerMaxSize: null,
      };
      current = session;
      ov()?.startSlowConnectDiag(session);
      const onDisplayConfigChanged = onDisplayChange(session);
      const directionSwitched = (reason = t('conn.directionSwitched')) => {
        if (current !== session) return;
        suppressAutoReconnect = true;
        stopSession({ deleteRemote: false });
        ov()?.showConnection(reason, true);
      };
      channel.onmessage = async ({ data }) => {
        if (session !== current) return;
        if (data instanceof ArrayBuffer || ArrayBuffer.isView(data)) {
          const msg = decodeHostMessage(data);
          if (!msg || current !== session) return;
          if (msg.type === 'host-update-state') {
            ov()?.receiveHostUpdate(msg.update);
            return;
          }
          if (msg.type === 'sas-result') {
            if (msg.ok === false) getTransfer?.()?.showToast(t('sas.requiresUnlock'), 5000);
            return;
          }
          if (msg.type === 'cursor-embedded') {
            stage.classList.toggle('cursor-embedded', !!msg.embedded);
            return;
          }
          if (msg.type === 'cursor-shape' && typeof msg.cursor === 'string') {
            const valid = ALLOWED_CURSOR_SHAPES.has(msg.cursor);
            const nextCursor = valid ? msg.cursor : 'default';
            stage.style.cursor = valid ? msg.cursor : '';
            setTouchCursorShape(nextCursor);
            return;
          }
          await getTransfer().handleRemoteMessage(msg);
          return;
        }
        if (data === 'display-configuration-changed') {
          await onDisplayConfigChanged();
          return;
        }
        if (data === 'direction-switched' || data === 'session-replaced') directionSwitched(data === 'session-replaced' ? t('conn.lost') : t('conn.directionSwitched'));
      };
      const stream = new MediaStream();
      let firstFrameReady = false;
      const isStreamReady = () => video.srcObject === stream && video.videoWidth > 0 && video.readyState >= 2;
      const markFirstFrameReady = () => {
        if (firstFrameReady) return;
        firstFrameReady = true;
        clearFirstFrameWatchdog(session, true);
        const acknowledge = () => session.sendRaw('video-ready');
        if (channel.readyState === 'open') acknowledge();
        else channel.addEventListener('open', acknowledge, { once: true });
      };
      session.onFirstFrame = () => {
        if (video.srcObject === stream && video.videoWidth > 0) markFirstFrameReady();
      };
      const scheduleFirstFrameWatchdog = () => {
        if (firstFrameReady || session.firstFrameTimer || current !== session ||
            document.visibilityState !== 'visible' || ov()?.hostUpdating || suppressAutoReconnect) return;
        session.firstFrameTimer = setTimeout(async () => {
          session.firstFrameTimer = null;
          if (current !== session || firstFrameReady || document.visibilityState !== 'visible' || ov()?.hostUpdating || suppressAutoReconnect) return;
          if (isStreamReady()) {
            markFirstFrameReady();
            ensureVideoPlaying();
            return;
          }
          const diagBefore = await readSessionVideoDiag(pc);
          if (current !== session || firstFrameReady || document.visibilityState !== 'visible' || ov()?.hostUpdating || suppressAutoReconnect) return;
          const keyframeRequested = (!diagBefore || !diagBefore.framesDecoded) &&
            Boolean(session.sendRaw('request-keyframe'));
          if (!keyframeRequested && (!diagBefore || !diagBefore.framesDecoded) && channel.readyState !== 'open') {
            channel.addEventListener('open', () => {
              if (current === session && !firstFrameReady) session.sendRaw('request-keyframe');
            }, { once: true });
          }
          ensureVideoPlaying();
          const retryWaitMs = 2500 + startupRecoveryAttempts * 2000;
          session.firstFrameTimer = setTimeout(async () => {
            session.firstFrameTimer = null;
            if (current !== session || firstFrameReady || document.visibilityState !== 'visible' || ov()?.hostUpdating || suppressAutoReconnect) return;
            if (isStreamReady()) {
              markFirstFrameReady();
              ensureVideoPlaying();
              return;
            }
            const diagAfter = await readSessionVideoDiag(pc);
            if (current !== session || firstFrameReady || document.visibilityState !== 'visible' || ov()?.hostUpdating || suppressAutoReconnect) return;
            const hostCodecs = Array.isArray(getHost()?.codecs) ? getHost().codecs : [];
            const hostSupportsH264 = hostCodecs.length === 0 || hostCodecs.includes('H264');
            if (hevcTracker.record({
              diagBefore,
              diagAfter,
              keyframeRequested,
              codecPref: getPrefs()?.codec,
              hostSupportsH264,
              alreadyFellBack: hevcAutoFallback,
              streamReady: isStreamReady(),
            })) {
              hevcAutoFallback = true;
              hevcTracker.reset();
              startupRecoveryAttempts = 0;
              clearAutoReconnect(false);
              const transfer = getTransfer?.();
              if (transfer && !transfer.hasActionToast?.()) {
                transfer.showToast(t('net.switchedH264'), 6000);
              }
              connect();
              return;
            }
            if (!diagAfter || !diagAfter.framesDecoded || !isStreamReady()) {
              if (startupRecoveryAttempts < 2) {
                startupRecoveryAttempts++;
                clearAutoReconnect(false);
                connect();
              } else {
                stopSession();
                ov()?.showConnection(t('conn.lost'), true, {
                  context: 'WebRTC video stream',
                  error: 'No video frames decoded after recovery retries',
                });
                const prefsNow = getPrefs();
                if (prefsNow) {
                  const actions = resolveSlowConnectActions({
                    ice: 'connected',
                    pkts: diagAfter?.packetsReceived || 0,
                    decoded: diagAfter?.framesDecoded ?? 0,
                    codecMime: diagAfter?.codec || '',
                    codecPref: prefsNow.codec,
                    dataSaver: prefsNow.dataSaver,
                    canH264: hostSupportsH264,
                  });
                  $('dataSaverButton').hidden = !actions.showDataSaver;
                  $('fallbackH264Button').hidden = !actions.showFallbackH264;
                }
              }
            } else {
              ensureVideoPlaying();
            }
          }, retryWaitMs);
        }, 1500);
      };
      session.armFirstFrameWatchdog = scheduleFirstFrameWatchdog;
      video.onloadeddata = () => {
        if (current !== session || video.srcObject !== stream || !video.videoWidth) return;
        clearTimeout(connectOverlayTimer);
        video.onloadeddata = null;
        markFirstFrameReady();
      };
      let autoplayBlocked = false;
      const ensureVideoPlaying = () => {
        if (current !== session || video.srcObject !== stream) return;
        video.muted = autoplayBlocked || !getPrefs()?.audio;
        refreshSound();
        video.play().catch(() => {
          if (current === session && !video.muted) {
            autoplayBlocked = true;
            video.muted = true;
            refreshSound();
            video.play().catch(() => {});
          }
        });
      };
      session.resumeVideo = ensureVideoPlaying;
      session.applyAudio = () => {
        autoplayBlocked = false;
        ensureVideoPlaying();
        refreshSound();
      };
      session.tryAutoUnmute = () => {
        if (!autoplayBlocked || current !== session || !getPrefs()?.audio || !video.muted || !video.srcObject) return;
        autoplayBlocked = false;
        video.muted = false;
        refreshSound();
        video.play().catch(() => {
          if (current === session) {
            autoplayBlocked = true;
            video.muted = true;
            refreshSound();
          }
        });
      };
      const jb = createJitterBufferController(pc, () => current === session);
      session.stopJb = jb.stop;
      const presentationWatchdog = createPresentationWatchdog({
        video,
        isSessionActive: () => current === session && session.pc?.connectionState === 'connected',
        isSuppressed: () => Boolean(ov()?.hostUpdating || suppressAutoReconnect),
        readDiag: () => readSessionVideoDiag(pc),
        onResumeVideo: () => session.resumeVideo?.(),
        onRequestKeyframe: () => session.sendRaw('request-keyframe'),
        onReconnect: () => {
          clearAutoReconnect(true);
          connect();
        },
      });
      session.stopPresentationWatchdog = presentationWatchdog.stop;
      session.resetPresentationWatchdog = presentationWatchdog.reset;
      session.onPresentationPause = presentationWatchdog.onPause;
      session.onPresentationPlaying = presentationWatchdog.onPlaying;
      pc.ontrack = ({ track, receiver }) => {
        if (current !== session) return;
        stream.addTrack(track);
        if (track.kind === 'video') {
          jb.setReceiver(receiver);
          video.srcObject = stream;
          ensureVideoPlaying();
          track.onunmute = () => {
            if (current === session && video.paused) ensureVideoPlaying();
          };
        }
      };
      pc.oniceconnectionstatechange = () => {
        if (current !== session) return;
        lastIceState = pc.iceConnectionState || 'none';
        if (lastIceState === 'failed' || lastIceState === 'disconnected') snapshotRtcStats(pc);
      };
      pc.onconnectionstatechange = () => {
        if (current !== session) return;
        lastConnState = pc.connectionState || 'none';
        lastIceState = pc.iceConnectionState || lastIceState;
        if (pc.connectionState === 'connected') {
          clearAutoReconnect(true);
          if (!video.srcObject && stream.getVideoTracks().length > 0) video.srcObject = stream;
          ensureVideoPlaying();
          scheduleFirstFrameWatchdog();
          scheduleHide();
          jb.start();
          presentationWatchdog.start();
        } else if (pc.connectionState === 'disconnected') {
          jb.stop();
          presentationWatchdog.stop();
          snapshotRtcStats(pc);
          if (ov()?.hostUpdating) return;
          clearTimeout(disconnectTimer);
          disconnectTimer = setTimeout(() => {
            if (ov()?.hostUpdating || current !== session || pc.connectionState !== 'disconnected') return;
            scheduleAutoReconnect(t('conn.lost'));
          }, 1500);
        } else if (pc.connectionState === 'failed') {
          jb.stop();
          presentationWatchdog.stop();
          snapshotRtcStats(pc);
          if (ov()?.hostUpdating) return;
          if (!scheduleAutoReconnect(t('conn.lost'))) {
            video.pause();
            video.srcObject = null;
            ov()?.showConnection(t('conn.lost'), true, {
              context: 'WebRTC session',
              error: `PeerConnection failed (ice=${pc.iceConnectionState || 'unknown'})`,
            });
          }
        }
      };
      const transceiver = pc.addTransceiver('video', { direction: 'recvonly' });
      const localCodecs = RTCRtpReceiver.getCapabilities?.('video')?.codecs || [];
      const streamGeometry = {
        pixelWidth: Math.max(2, Math.floor(Math.round(display.pixelWidth) / 2) * 2),
        pixelHeight: Math.max(2, Math.floor(Math.round(display.pixelHeight) / 2) * 2),
      };
      const effectiveCodec = hevcAutoFallback && prefs.codec === 'auto' ? 'H264' : prefs.codec;
      const wantHdr = Boolean(prefs.hdr && display.hdr && (host.codecs || []).includes('H265') && effectiveCodec !== 'H264');
      const preferHdr = wantHdr && hasMain10HEVC(localCodecs);
      const autoHEVC = !preferHdr && effectiveCodec === 'auto' &&
        await supportsEfficientHEVC(host.codecs, localCodecs, streamGeometry, prefs.fps);
      const preferred = codecName(preferHdr ? 'H265' : (effectiveCodec === 'auto' ? (autoHEVC ? 'H265' : 'H264') : effectiveCodec));
      if (localCodecs.length && transceiver.setCodecPreferences) {
        transceiver.setCodecPreferences(sortVideoCodecs(localCodecs, preferred, autoHEVC, preferHdr));
      }
      if (prefs.audio) pc.addTransceiver('audio', { direction: 'recvonly' });
      const offerMeta = await setViewerOffer(pc, streamGeometry, prefs.fps, effectiveCodec, preferHdr);
      // The browser connects to the private UDP candidate in the host answer.
      if (generation !== version) return;
      const request = {
        sdp: pc.localDescription.sdp,
        displayID: display.id,
        fps: prefs.fps,
        audio: prefs.audio,
        showCursor: false,
        clientId: getClientId(),
      };
      if (prefs.dataSaver) request.maxBitrateMbps = 3;
      if (prefs.codec !== 'auto') request.codec = prefs.codec;
      if (preferHdr) {
        request.hdr = true;
        if (prefs.codec === 'auto') request.preferredCodec = 'H265';
      } else if (autoHEVC) request.preferredCodec = 'H265';
      else if (hevcAutoFallback && prefs.codec === 'auto') request.preferredCodec = 'H264';
      if (offerMeta?.hevcLevel) request.hevcLevel = offerMeta.hevcLevel;
      if (switchDirection) request.switchDirection = true;
      const maxSize = resolveOfferMaxSize(touchViewer, streamGeometry, Boolean(prefs.dataSaver));
      if (maxSize) {
        request.maxWidth = maxSize.maxWidth;
        request.maxHeight = maxSize.maxHeight;
      }
      session.offerMaxSize = maxSize ? { maxWidth: maxSize.maxWidth, maxHeight: maxSize.maxHeight } : null;
      const answer = await api('/api/offer', 'POST', request);
      session.id = answer.sessionID;
      if (generation !== version) {
        retire(session);
        return;
      }
      await pc.setRemoteDescription({ type: 'answer', sdp: answer.sdp });
      if (generation !== version) return;
      $('sound').disabled = false;
      ensureVideoPlaying();
    } catch (error) {
      if (generation !== version) return;
      retire(current);
      current = null;
      resetRemoteCursor();
      if (error.status === 401 || error.authRequired) {
        suppressAutoReconnect = true;
        clearAutoReconnect(true);
        ov()?.showAuth();
      } else if (error.code === 'reverse-control') {
        suppressAutoReconnect = true;
        clearAutoReconnect(true);
        ov()?.showConnection(t('conn.reverseControl', { name: host.name }), true);
        $('reconnect').hidden = $('addVirtualButton').hidden = true;
        $('switchDirection').hidden = $('keepDirection').hidden = false;
      } else if (error.status && error.status >= 400 && error.status < 500) {
        suppressAutoReconnect = true;
        clearAutoReconnect(true);
        ov()?.showConnection(t('conn.failed'), true, {
          context: 'WebRTC signaling',
          error: error.detail || error.message || `HTTP ${error.status}`,
        });
      } else if (!scheduleAutoReconnect(error.detail || error.message)) {
        ov()?.showConnection(t('conn.failed'), true, {
          context: 'WebRTC signaling',
          error: error.detail || error.message || String(error),
        });
      }
    }
  }

  const unlockAutoplayAudio = () => {
    current?.tryAutoUnmute?.();
    if (current?.pc?.connectionState === 'connected' && video.paused && video.srcObject) {
      clearTimeout(pauseResumeTimer);
      pauseResumeAttempts = 0;
      current.resumeVideo?.();
    }
  };
  stage.addEventListener('pointerdown', unlockAutoplayAudio, { capture: true, passive: true });
  window.addEventListener('keydown', unlockAutoplayAudio, { capture: true, passive: true });
  video.addEventListener('pause', () => {
    const session = current;
    session?.onPresentationPause?.();
    clearTimeout(pauseResumeTimer);
    if (!session || session.pc?.connectionState !== 'connected' || document.visibilityState !== 'visible' || !video.srcObject || ov()?.hostUpdating || suppressAutoReconnect || pauseResumeAttempts >= 2) return;
    pauseResumeTimer = setTimeout(() => {
      if (current !== session || session.pc?.connectionState !== 'connected' || document.visibilityState !== 'visible' || !video.paused || !video.srcObject || ov()?.hostUpdating || suppressAutoReconnect) return;
      pauseResumeAttempts++;
      session.resumeVideo?.();
    }, 250);
  });

  video.onplaying = () => {
    clearTimeout(pauseResumeTimer);
    if (pauseResumeAttempts > 0) {
      pauseResumeTimer = setTimeout(() => {
        if (!video.paused) pauseResumeAttempts = 0;
      }, 2000);
    }
    if (ov()?.hostUpdating) return;
    current?.onFirstFrame?.();
    current?.onPresentationPlaying?.();
    clearAutoReconnect(true);
    const updatedVersion = ov()?.completedUpdateVersion ?? null;
    if (updatedVersion !== null) {
      getTransfer().showToast(t('update.completedToast', { version: updatedVersion }), 5000);
      ov()?.clearCompletedUpdateVersion();
    }
    clearTimeout(connectOverlayTimer);
    ov()?.clearSlowConnect();
    $('connection').hidden = true;
    refreshSound();
    if (!panel.open) stage.focus({ preventScroll: true });
    onFirstFrame();
  };

  const recoverConnection = (event) => {
    if (event?.type === 'visibilitychange') current?.resetPresentationWatchdog?.();
    if (document.visibilityState !== 'visible' || ov()?.hostUpdating || suppressAutoReconnect || !getDisplay()) return;
    const state = current?.pc?.connectionState;
    if (pendingReconnect || !current || state === 'disconnected' || state === 'failed' || state === 'closed') {
      clearAutoReconnect(true);
      connect();
      return;
    }
    if (state === 'connected') {
      current.armFirstFrameWatchdog?.();
    }
    if (state === 'connected' && video.srcObject) {
      const session = current;
      clearTimeout(pauseResumeTimer);
      pauseResumeAttempts = 0;
      const playVideo = () => session.resumeVideo?.();
      if (event?.type === 'visibilitychange') {
        session.sendRaw('request-keyframe');
        if (touchViewer) {
          const activeStream = video.srcObject;
          video.srcObject = null;
          requestAnimationFrame(() => {
            if (current !== session || document.visibilityState !== 'visible') return;
            if (!video.srcObject) video.srcObject = activeStream;
            playVideo();
          });
        } else if (video.paused) {
          playVideo();
        }
        clearTimeout(foregroundWatchdog);
        readSessionVideoDiag(session.pc).then((before) => {
          if (before?.framesDecoded == null || current !== session) return;
          foregroundWatchdog = setTimeout(async () => {
            if (current !== session || document.visibilityState !== 'visible' || ov()?.hostUpdating || suppressAutoReconnect) return;
            const after = await readSessionVideoDiag(session.pc);
            if (current !== session || document.visibilityState !== 'visible') return;
            if (after?.framesDecoded != null && after.framesDecoded <= before.framesDecoded) {
              clearAutoReconnect(true);
              connect();
            }
          }, 1200);
        });
      } else if (video.paused) {
        playVideo();
      }
    }
  };
  document.addEventListener('visibilitychange', recoverConnection);
  window.addEventListener('online', recoverConnection);

  return {
    get current() { return current; },
    getConnStates: () => ({ ice: lastIceState, conn: lastConnState }),
    getRtcStats: () => lastRtcStats,
    snapshotRtcStats,
    recordRtcStats,
    readInboundVideoDiag: readSessionVideoDiag,
    clearConnectOverlay,
    setSuppressAutoReconnect,
    resetStartupRecovery,
    resetHevcAutoFallback,
    claimTab,
    stopSession,
    connect,
    retireOnPageHide,
  };
}
