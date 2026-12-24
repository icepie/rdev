import { api } from './api.js';
import { appPath, appRoute } from './base.js';
import { setAudioOffer } from './codec.js';
import { resolveOfferMaxSize, sameOfferMaxSize, viewerMatchTarget } from './display-mode.js';
import { installDisplaySwitcher } from './display-switcher.js';
import { initLanguage, onLanguageChange, t } from './i18n.js';
import { createZoom, createDesktopView } from './zoom.js';
import { installInput } from './input.js';
import { installTransfer } from './transfer.js';
import { installMobileUI } from './mobile-ui.js';
import { installPanels } from './panels.js';
import { $, initOverlay } from './overlay.js';
import { codecName, initSession } from './session.js';

function measureViewerHz() {
  return new Promise((resolve) => {
    let done = false;
    const finish = (hz) => {
      if (done) return;
      done = true;
      resolve(hz);
    };
    const fallback = setTimeout(() => finish(60), 400);
    const deltas = [];
    let last = 0;
    const step = (now) => {
      if (done) return;
      if (last) deltas.push(now - last);
      last = now;
      if (deltas.length < 14) {
        requestAnimationFrame(step);
        return;
      }
      clearTimeout(fallback);
      deltas.sort((a, b) => a - b);
      const median = deltas[Math.floor(deltas.length / 2)];
      const hz = median > 0 ? 1000 / median : 60;
      finish(hz >= 110 ? 120 : hz >= 82 ? 90 : 60);
    };
    requestAnimationFrame(step);
  });
}

const DEFAULTS = {
  codec: 'auto',
  dataSaver: false,
  audio: true,
  touch: 'mouse',
  view: 'fit',
  hud: false,
  hdr: false,
};

startViewer();

async function startViewer() {
  initLanguage();
  document.body.classList.add('view-mode');
  const video = $('screen');
  const touchViewer =
    matchMedia('(pointer: coarse)').matches ||
    (navigator.maxTouchPoints > 0 && matchMedia('(max-width: 1024px)').matches && !matchMedia('(pointer: fine)').matches);
  const phoneViewer = touchViewer && Math.min(screen.width, screen.height) < 600;
  document.body.classList.toggle('touch-mode', touchViewer);
  $('viewer').hidden = false;
  $('viewer').classList.remove('booting');
  const stage = $('stage');
  const toolbar = $('toolbar');
  const panel = $('panel');
  let host, display, prefs, input, panels, transfer, displaySwitcher, session, overlay;
  let hideTimer;
  let viewerHz = 60;
  let selectionGeneration = 0;

  const getHost = () => host;
  const getDisplay = () => display;
  const syncCursorBaked = () => {
    stage.classList.toggle('cursor-baked', !touchViewer && Boolean(display?.cursorBaked));
  };
  const setDisplay = (next) => {
    display = next;
    syncCursorBaked();
    displaySwitcher?.refresh();
  };
  const getPrefs = () => prefs;
  let swapCtrlCmd = false;
  try {
    swapCtrlCmd = localStorage.getItem('tailremote.swapCtrlCmd') === '1';
  } catch {}
  const getSwapCtrlCmd = () => swapCtrlCmd;
  const setSwapCtrlCmd = (enabled) => {
    swapCtrlCmd = Boolean(enabled);
    try {
      localStorage.setItem('tailremote.swapCtrlCmd', swapCtrlCmd ? '1' : '0');
    } catch {}
    input?.releaseAll?.();
  };
  const getCurrent = () => session?.current;
  const beginSelection = () => ++selectionGeneration;
  const getSelectionGeneration = () => selectionGeneration;
  const isSelectionCurrent = (generation) => generation === selectionGeneration;

  function availableFps() {
    const rawHost = Number(display?.refreshRate) || 60;
    const hostHz = rawHost >= 110 ? 120 : rawHost >= 82 ? 90 : 60;
    const cap = Math.min(hostHz, viewerHz);
    return [30, 60, 90, 120].filter((f) => f <= cap);
  }
  function streamMode(p = prefs) {
    const dataSaver = Boolean(p?.dataSaver);
    const tiers = availableFps();
    return {
      fps: dataSaver ? 30 : tiers[tiers.length - 1] || 60,
      maxBitrateMbps: dataSaver ? 3 : null,
    };
  }

  const viewerHzReady = measureViewerHz().then((hz) => {
    viewerHz = hz;
    if (display && prefs && !prefs.dataSaver) {
      const nextFps = streamMode(prefs).fps;
      if (nextFps > prefs.fps) {
        prefs.fps = nextFps;
        refreshBadges();
        const cur = getCurrent();
        if (cur?.id && cur.pc?.connectionState === 'connected') {
          api('/api/sessions/' + encodeURIComponent(cur.id) + '/stream', 'POST', {
            fps: nextFps,
            updateBitrate: true,
            maxBitrateMbps: null,
          }).catch(() => {});
        }
      }
    }
    return hz;
  });

  const prefKey = () => 'tailremote.display.' + display.id;
  function save() {
    if (!display || !prefs) return;
    try {
      localStorage.setItem(prefKey(), JSON.stringify(prefs));
    } catch {}
  }
  const setLabel = (id, text) => {
    const el = $(id);
    const label = el.querySelector('.btnLabel');
    if (label) label.textContent = text;
    else el.textContent = text;
  };

  function refreshBadges() {
    if (!display || !prefs) return;
    const isWin = host?.platform === 'windows';
    const target = viewerMatchTarget(host?.platform);
    const curW = isWin ? (display.pixelWidth || display.width) : display.width;
    const curH = isWin ? (display.pixelHeight || display.height) : display.height;
    const mismatch = !phoneViewer && (curW !== target.width || curH !== target.height);
    $('displayMismatchDot').hidden = !mismatch;
    setLabel('qualityButton', prefs.dataSaver ? t('panel.dataSaver') : t('panel.auto'));
    $('qualityButton').title = t('toolbar.streamTitle');
  }

  function restoreStageFocus(expectedEl) {
    if (panel.open || !$('connection').hidden) return;
    const active = document.activeElement;
    if (
      !active ||
      active === document.body ||
      active === document.documentElement ||
      (expectedEl && (active === expectedEl || expectedEl.contains?.(active)))
    ) {
      stage.focus({ preventScroll: true });
    }
  }

  function refreshSound() {
    if (!prefs) return;
    const active = prefs.audio && !video.muted;
    setLabel('sound', t('toolbar.sound'));
    $('sound').setAttribute('aria-pressed', String(active));
    $('sound').title = active ? t('toolbar.mute') : t('toolbar.unmute');
  }

  $('sound').onclick = async () => {
    const activeSession = getCurrent();
    if (!prefs || !activeSession?.id) return;
    const enable = !(prefs.audio && !video.muted);
    prefs.audio = enable;
    save();
    video.muted = !enable;
    refreshSound();
    if (!enable) {
      restoreStageFocus($('sound'));
      return;
    }
    const sound = $('sound');
    sound.title = t('toolbar.sound');
    const playing = video.play().then(() => null, (error) => error);
    try {
      if (!activeSession.audio) {
        sound.disabled = true;
        activeSession.pc.addTransceiver('audio', { direction: 'recvonly' });
        await setAudioOffer(activeSession.pc);
        const answer = await api('/api/sessions/' + encodeURIComponent(activeSession.id) + '/audio', 'POST', {
          sdp: activeSession.pc.localDescription.sdp,
        });
        if (getCurrent() !== activeSession) return;
        await activeSession.pc.setRemoteDescription({ type: 'answer', sdp: answer.sdp });
        activeSession.audio = true;
      }
      const playbackError = await playing;
      if (playbackError) throw playbackError;
    } catch (error) {
      if (getCurrent() !== activeSession) return;
      video.muted = true;
      prefs.audio = false;
      save();
      refreshSound();
      sound.title = t('toolbar.unmute');
    } finally {
      if (getCurrent() === activeSession) sound.disabled = false;
      restoreStageFocus(sound);
    }
  };

  // Hide the toolbar fullscreen toggle in macOS standalone --app= windows; keep it on Windows.
  const isMacClient = /Mac/i.test(navigator.platform || navigator.userAgent) && !/iPhone|iPad|iPod/i.test(navigator.userAgent);
  const isMacStandalone = () =>
    isMacClient &&
    window.matchMedia('(display-mode: standalone), (display-mode: minimal-ui), (display-mode: window-controls-overlay)').matches;
  const isOsFullscreen = () =>
    !document.fullscreenElement &&
    (window.matchMedia('(display-mode: fullscreen)').matches ||
      (window.innerWidth >= screen.width - 2 && window.innerHeight >= screen.availHeight - 2));
  const syncFullscreenButton = () => {
    const active = Boolean(document.fullscreenElement);
    const hideFull = !document.fullscreenEnabled || isMacStandalone() || (!active && isOsFullscreen());
    setLabel('full', active ? t('toolbar.exitFullscreen') : t('toolbar.fullscreen'));
    $('full').dataset.fullscreen = String(active);
    $('full').hidden = hideFull;
    const prev = $('full').previousElementSibling;
    if (prev?.classList.contains('divider')) prev.hidden = hideFull;
  };
  document.addEventListener('fullscreenchange', () => {
    const active = Boolean(document.fullscreenElement);
    syncFullscreenButton();
    refreshBadges();
    if (active) navigator.keyboard?.lock?.()?.catch?.(() => {});
    else {
      navigator.keyboard?.unlock?.();
      input?.releaseAll?.();
    }
  });
  const onViewportChange = () => {
    syncFullscreenButton();
    refreshBadges();
  };
  window.addEventListener('resize', onViewportChange);
  screen?.orientation?.addEventListener?.('change', onViewportChange);
  syncFullscreenButton();
  $('full').onclick = async () => {
    if (document.fullscreenElement) await document.exitFullscreen();
    else if (!isMacStandalone() && !isOsFullscreen()) await $('viewer').requestFullscreen();
    stage.focus({ preventScroll: true });
  };

  let hasPlayedFirstFrame = false;
  let initialHideUntil = 0;
  let toolbarPinned = localStorage.getItem('tailremote.pinBar') === '1';
  function refreshPin() {
    const btn = $('pinBarButton');
    btn.setAttribute('aria-pressed', String(toolbarPinned));
    btn.title = toolbarPinned ? t('toolbar.unpinTitle') : t('toolbar.pinTitle');
    if (toolbarPinned) {
      clearTimeout(hideTimer);
      toolbar.classList.remove('collapsed');
      $('revealBar').classList.remove('visible');
    } else {
      scheduleHide();
    }
  }
  $('pinBarButton').onclick = () => {
    toolbarPinned = !toolbarPinned;
    localStorage.setItem('tailremote.pinBar', toolbarPinned ? '1' : '0');
    refreshPin();
    restoreStageFocus($('pinBarButton'));
  };
  function reveal(delay = 2400) {
    toolbar.classList.remove('collapsed');
    $('revealBar').classList.remove('visible');
    scheduleHide(delay);
  }
  function collapse() {
    clearTimeout(hideTimer);
    if (!hasPlayedFirstFrame || toolbarPinned || panel.open || !$('connection').hidden) return;
    toolbar.classList.add('collapsed');
    $('revealBar').classList.add('visible');
  }
  function scheduleHide(delay = 2400) {
    clearTimeout(hideTimer);
    if (!hasPlayedFirstFrame || toolbarPinned || panel.open || !$('connection').hidden) return;
    const baseMs = typeof delay === 'number' ? delay : 2400;
    const waitMs = Math.max(baseMs, initialHideUntil - performance.now());
    hideTimer = setTimeout(() => {
      if (toolbarPinned || toolbar.matches(':focus-within') || panel.open) return;
      collapse();
    }, waitMs);
  }
  refreshPin();

  if (window.__trRdev) {
    const zoom = touchViewer ? createZoom(stage, video) : createDesktopView(stage, video, $('desktopExtent'), () => 1);
    const { connectRDev } = await import('./rdev-desktop.js');
    input = connectRDev({
      stage, video, zoom, touchViewer, restoreStageFocus,
      onPicture() {
        hasPlayedFirstFrame = true;
        reveal(2800);
      },
    });
    toolbar.onpointerenter = () => clearTimeout(hideTimer);
    toolbar.onpointerleave = () => scheduleHide();
    stage.addEventListener('pointerdown', collapse);
    $('revealBar').onclick = () => reveal();
    return;
  }

  async function load() {
    const generation = beginSelection();
    panels?.closePanel();
    session.stopSession();
    display = null;
    syncCursorBaked();
    displaySwitcher?.refresh();
    prefs = null;
    session.setSuppressAutoReconnect(true);
    try {
      const status = await api('/api/status');
      if (!isSelectionCurrent(generation)) return;
      host = status;
      if (overlay.completedUpdateVersion && status.update?.current !== overlay.completedUpdateVersion) {
        overlay.clearCompletedUpdateVersion();
      }
      overlay.receiveHostUpdate(host.update);
      if (overlay.hostUpdating) return;
      if (host.sameDevice) {
        overlay.showConnection(t('conn.sameDevice'), true);
        $('reconnect').hidden = true;
        return;
      }
      const routeParts = appRoute(location.pathname).split('/');
      const routeID =
        routeParts[1] === 'display'
          ? decodeURIComponent(routeParts[2] || '')
          : null;
      const id = routeID ?? localStorage.getItem('tailremote.lastDisplay');
      let next = host.displays.find((d) => d.id === id);
      const fellBackFromRoute = Boolean(routeID && !next);
      next ??= host.displays.find((d) => d.primary) || host.displays[0];
      if (!host.screenRecording && host.platform === 'macos')
        throw new Error(t('conn.needScreenPerm'));
      if (!next) {
        overlay.showConnection(t('conn.noDisplay'), true);
        $('addVirtualButton').hidden = host.virtualDisplays === false;
        return;
      }
      if (fellBackFromRoute) {
        history.replaceState(null, '', appPath('/display/' + encodeURIComponent(next.id)));
      }
      await selectDisplay(next, false, generation);
    } catch (error) {
      if (!isSelectionCurrent(generation)) return;
      if (error.status === 401 || error.authRequired) {
        overlay.showAuth();
        return;
      }
      const isPrereq = error.message === t('conn.needScreenPerm') || error.message === t('conn.displayGone');
      if (isPrereq) overlay.showConnection(error.message, true);
      else overlay.showConnection(t('conn.failed'), true, { context: 'Web Viewer status', error: error.detail || error.message || String(error) });
    }
  }

  async function selectDisplay(next, push, generation = beginSelection(), matchViewer = true) {
    if (!isSelectionCurrent(generation)) return;
    await viewerHzReady;
    if (!isSelectionCurrent(generation)) return;
    if (next.isVirtual && matchViewer && !phoneViewer) {
      const isWin = host.platform === 'windows';
      const target = viewerMatchTarget(host.platform, { virtual: true });
      const curW = isWin ? (next.pixelWidth || next.width) : next.width;
      const curH = isWin ? (next.pixelHeight || next.height) : next.height;
      const curHiDPI = !isWin && (next.pixelWidth || next.width) > next.width;
      if (curW !== target.width || curH !== target.height || curHiDPI !== target.hiDPI) {
        try {
          next = await api('/api/displays/' + encodeURIComponent(next.id) + '/mode', 'POST', target);
        } catch {
          // Keep current virtual mode if the host cannot apply this geometry.
        }
      }
    }
    if (!isSelectionCurrent(generation)) return;
    const prevSession = getCurrent();
    const prevCodec = prefs?.codec;
    const prevHdrActive = Boolean(prefs?.hdr && display?.hdr);
    display = next;
    syncCursorBaked();
    let saved = {};
    try {
      const parsed = JSON.parse(localStorage.getItem(prefKey()) || '{}');
      if (parsed && typeof parsed === 'object') saved = parsed;
    } catch {}
    prefs = Object.fromEntries(Object.entries(DEFAULTS).map(([key, value]) => [key, saved[key] ?? value]));
    if (saved.dataSaver === undefined) {
      const oldBitrate = String(saved.maxBitrate ?? '');
      prefs.dataSaver = oldBitrate === '1' || oldBitrate === '6' || (typeof saved.fps === 'number' && saved.fps <= 30);
    } else {
      prefs.dataSaver = Boolean(prefs.dataSaver);
    }
    prefs.hdr = Boolean(prefs.hdr);
    prefs.fps = streamMode(prefs).fps;
    const hostCodecs = Array.isArray(host.codecs) ? host.codecs : [];
    if (prefs.codec !== 'auto' && !hostCodecs.includes(prefs.codec)) prefs.codec = 'auto';
    localStorage.setItem('tailremote.lastDisplay', display.id);
    const path = appPath('/display/' + encodeURIComponent(display.id));
    if (push) history.pushState(null, '', path);
    else if (location.pathname !== path) history.replaceState(null, '', path);
    document.title =
      host.displays.length > 1
        ? host.name + ' · ' + display.name + ' · TailRemote'
        : host.name + ' · TailRemote';
    if (!touchViewer) zoom.setViewMode(prefs.view);
    setLabel('displayButton', display.name);
    $('displayButton').title = t('toolbar.displayTitle');
    displaySwitcher?.refresh();
    refreshBadges();
    refreshTouchMode();
    refreshSound();
    overlay.resetWeakNetworkDetector();
    overlay.refreshHud();
    if (
      prevSession?.id &&
      getCurrent() === prevSession &&
      prevSession.pc?.connectionState === 'connected' &&
      !overlay.hostUpdating &&
      prevCodec === prefs.codec &&
      prevHdrActive === Boolean(prefs.hdr && display.hdr) &&
      !(prefs.audio && !prevSession.audio) &&
      sameOfferMaxSize(prevSession.offerMaxSize, resolveOfferMaxSize(touchViewer, display, Boolean(prefs.dataSaver)))
    ) {
      try {
        while (prevSession.switching) {
          await prevSession.switching;
          if (!isSelectionCurrent(generation) || getCurrent() !== prevSession) return;
        }
        const mode = streamMode(prefs);
        const switchReq = api('/api/sessions/' + encodeURIComponent(prevSession.id) + '/display', 'POST', {
          displayId: display.id,
          fps: mode.fps,
          maxBitrateMbps: mode.maxBitrateMbps,
          updateBitrate: true,
          showCursor: touchViewer && prefs.touch === 'touch',
        });
        prevSession.switching = switchReq.catch(() => {});
        try {
          await switchReq;
        } finally {
          if (prevSession.switching) prevSession.switching = null;
        }
        if (!isSelectionCurrent(generation) || getCurrent() !== prevSession) return;
        session.claimTab(display.id);
        prevSession.applyAudio?.();
        prevSession.sendRaw?.('request-keyframe');
        return;
      } catch {
        if (!isSelectionCurrent(generation)) return;
      }
    }
    session.stopSession();
    await session.connect();
  }

  function createDisplayConfigHandler(activeSession) {
    return async () => {
      if (getCurrent() !== activeSession) return;
      const gen = selectionGeneration;
      try {
        const status = await api('/api/status');
        if (getCurrent() !== activeSession || !isSelectionCurrent(gen)) return;
        host = status;
        const next = display ? status.displays.find((d) => d.id === display.id) : null;
        if (next) {
          await selectDisplay(next, false, beginSelection(), false);
        } else {
          const fallback = status.displays.find((d) => d.primary) || status.displays[0];
          if (fallback) {
            history.replaceState(null, '', appPath('/display/' + encodeURIComponent(fallback.id)));
            await selectDisplay(fallback, false, beginSelection(), false);
          } else {
            panels?.closePanel();
            session.stopSession();
            display = null;
            syncCursorBaked();
            displaySwitcher?.refresh();
            prefs = null;
            session.setSuppressAutoReconnect(true);
            overlay.showConnection(t('conn.noDisplay'), true);
            $('addVirtualButton').hidden = status.virtualDisplays === false;
          }
        }
      } catch (err) {
        if (getCurrent() === activeSession && isSelectionCurrent(gen)) {
          overlay.showConnection(t('conn.failed'), true, { context: 'Display refresh', error: err.detail || err.message || String(err) });
        }
      }
    };
  }

  session = initSession({
    touchViewer,
    getHost,
    getDisplay,
    getPrefs,
    refreshSound,
    scheduleHide,
    onFirstFrame: () => {
      if (!hasPlayedFirstFrame) {
        hasPlayedFirstFrame = true;
        initialHideUntil = performance.now() + 2800;
        reveal(2800);
      } else {
        scheduleHide();
      }
    },
    onDisplayChange: createDisplayConfigHandler,
    getInput: () => input,
    getTransfer: () => transfer,
    getOverlay: () => overlay,
  });
  overlay = initOverlay({
    getHost,
    getPrefs,
    getPanels: () => panels,
    getTransfer: () => transfer,
    session,
    reveal,
    load,
  });

  $('revealBar').onclick = (e) => {
    reveal();
    if (e?.detail > 0) restoreStageFocus($('revealBar'));
  };
  $('switchDirection').onclick = () => session.connect(true);
  $('keepDirection').onclick = () => overlay.showConnection(t('conn.kept'), true);
  $('reconnect').onclick = load;
  $('dataSaverButton').onclick = () => {
    if (overlay.hostUpdating || !display || !prefs) return;
    session.resetStartupRecovery();
    prefs.dataSaver = true;
    prefs.fps = streamMode(prefs).fps;
    save();
    refreshBadges();
    session.connect();
  };
  $('fallbackH264Button').onclick = () => {
    if (overlay.hostUpdating || !display || !prefs) return;
    session.resetStartupRecovery();
    session.resetHevcAutoFallback();
    prefs.codec = 'H264';
    save();
    refreshBadges();
    session.connect();
  };
  $('addVirtualButton').onclick = async () => {
    const button = $('addVirtualButton');
    button.disabled = true;
    const generation = beginSelection();
    try {
      const created = await api('/api/displays', 'POST', viewerMatchTarget(host?.platform, { virtual: true }));
      await selectDisplay(created, true, generation);
    } catch (error) {
      if (!isSelectionCurrent(generation)) return;
      if (error.code === 'vdd-not-installed') overlay.showConnection(error.message, true);
      else overlay.showConnection(t('conn.failed'), true, { context: 'Add virtual display', error: error.detail || error.message || String(error) });
      button.hidden = false;
    } finally {
      button.disabled = false;
    }
  };
  toolbar.onpointerenter = () => clearTimeout(hideTimer);
  toolbar.onpointerleave = () => scheduleHide();
  toolbar.addEventListener('keydown', (e) => {
    if (e.key === 'Escape' && !panel.open) {
      e.preventDefault();
      stage.focus({ preventScroll: true });
      collapse();
    }
  });
  stage.addEventListener('pointerdown', () => {
    if (!toolbar.classList.contains('collapsed') && !panel.open) collapse();
  });

  const zoom = touchViewer ? createZoom(stage, video) : createDesktopView(stage, video, $('desktopExtent'), () => (
    display && display.width > 0 ? display.pixelWidth / display.width : 1
  ));
  transfer = installTransfer({
    stage,
    zoom,
    getCurrent,
    getDisplay,
    getHostName: () => host?.name || 'host',
    restoreStageFocus,
  });
  input = installInput({
    zoom,
    touchViewer,
    stage,
    touchCursor: $('touchCursor'),
    softKeyboard: $('softKeyboard'),
    mode: () => (prefs?.touch === 'direct' ? 'direct' : 'mouse'),
    getHost,
    getSwapCtrlCmd,
    send: (data) => getCurrent()?.sendInput(data) ?? false,
    cancelPending: () => getCurrent()?.sendInput.cancelPending?.(),
    onBeforePaste: transfer.syncClipboardBeforePaste,
    onRemoteClipboardAction: transfer.noteRemoteClipboardAction,
  });
  panels = installPanels({
    panel,
    toolbar,
    zoom,
    touchViewer,
    input,
    getHost,
    setHost: (next) => {
      host = next;
      displaySwitcher?.refresh();
    },
    getDisplay,
    setDisplay,
    getPrefs,
    getSwapCtrlCmd,
    setSwapCtrlCmd,
    getCurrent,
    save,
    streamMode,
    codecName,
    selectDisplay,
    beginSelection,
    getSelectionGeneration,
    isSelectionCurrent,
    connect: session.connect,
    load,
    refreshBadges,
    refreshHud: overlay.refreshHud,
    subscribeRtcStats: overlay.subscribeRtcStats,
    getLatestRtcStats: overlay.getLatestRtcStats,
    scheduleHide,
    clearHideTimer: () => clearTimeout(hideTimer),
    onHostUpdate: overlay.receiveHostUpdate,
    onCodecChange: session.resetHevcAutoFallback,
    showToast: (msg, ms) => transfer.showToast(msg, ms),
    restoreStageFocus,
  });
  displaySwitcher = installDisplaySwitcher({
    toolbar,
    container: $('displaySwitcher'),
    items: $('displaySwitcherItems'),
    moreButton: $('displayMoreButton'),
    getHost,
    getDisplay,
    phoneViewer,
    onSelectDisplay: (nextDisplay) => selectDisplay(nextDisplay, true),
    onOpenPanel: (trigger) => panels.openDisplayPanel(trigger),
    onClosePanel: () => panels.closePanel(),
    restoreStageFocus,
    getMoreLabel: () => t('toolbar.displayTitle'),
  });
  const { refreshTouchMode } = installMobileUI({
    touchViewer,
    zoom,
    input,
    getHost,
    getPrefs,
    save,
    closePanel: panels.closePanel,
    restoreStageFocus,
  });

  window.addEventListener('popstate', load);
  window.addEventListener('pagehide', () => {
    beginSelection();
    session.retireOnPageHide();
  });
  window.addEventListener('pageshow', (event) => {
    if (event.persisted) load();
  });
  onLanguageChange(() => {
    if (display) {
      setLabel('displayButton', display.name);
      $('displayButton').title = t('toolbar.displayTitle');
    }
    displaySwitcher?.refresh();
    refreshBadges();
    if (prefs) refreshSound();
    refreshPin();
    const activeFS = Boolean(document.fullscreenElement);
    setLabel('full', activeFS ? t('toolbar.exitFullscreen') : t('toolbar.fullscreen'));
    if (panel.open) panels.closePanel();
  });
  load();
}
