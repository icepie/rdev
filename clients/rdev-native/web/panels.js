import { api } from './api.js';
import { appPath } from './base.js';
import { displayModeControls, getDisplayModeVersion, resolveOfferMaxSize, sameOfferMaxSize, viewerMatchTarget, windowsDisplayModes } from './display-mode.js';
import { localizeError, t } from './i18n.js';
import { el, formatNetworkPath, renderStreamPanel, segmentedField } from './panel-stream.js';

export { formatNetworkPath };

const $ = (id) => document.getElementById(id);

function formatDisplayMeta(d) {
  const scaleText = Number((d.pixelWidth / d.width).toFixed(2)) + '×';
  return `${d.width} × ${d.height} · ${scaleText}`;
}

function rowIconSvg(d) {
  const ns = 'http://www.w3.org/2000/svg';
  const svg = document.createElementNS(ns, 'svg');
  svg.setAttribute('viewBox', '0 0 16 16');
  svg.setAttribute('width', '14');
  svg.setAttribute('height', '14');
  svg.setAttribute('fill', 'none');
  svg.setAttribute('stroke', 'currentColor');
  svg.setAttribute('stroke-width', '1.75');
  svg.setAttribute('stroke-linecap', 'round');
  svg.setAttribute('stroke-linejoin', 'round');
  svg.setAttribute('aria-hidden', 'true');
  const path = document.createElementNS(ns, 'path');
  path.setAttribute('d', d);
  svg.append(path);
  return svg;
}

export function installPanels({
  panel,
  toolbar,
  zoom,
  touchViewer,
  input,
  getHost,
  setHost,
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
  connect,
  load,
  refreshBadges,
  refreshHud,
  subscribeRtcStats,
  getLatestRtcStats,
  scheduleHide,
  clearHideTimer,
  onHostUpdate,
  onCodecChange,
  showToast,
  restoreStageFocus,
}) {
  const content = $('panelContent');
  let activeTrigger = null;
  let disposeStream = null;
  let streamUpdates = Promise.resolve();
  let disposeModes = () => {};
  let syncDataSaverUi = null;
  let syncOpenDisplayPanel = null;
  let creatingVirtualDisplay = false;

  let update = null;
  const updateButton = $('updateButton');
  const busyUpdate = () => ['downloading', 'verifying', 'installing'].includes(update?.state);

  function refreshUpdate(next) {
    update = next;
    const state = update?.state || 'available';
    updateButton.hidden = !update || !(update.available || ['available', 'downloading', 'verifying', 'installing', 'error'].includes(state));
    updateButton.dataset.state = state;
    const pct = Math.round(Math.min(1, Math.max(0, Number(update?.progress) || 0)) * 100);
    updateButton.style.setProperty('--update-progress', state === 'downloading' ? pct : 30);
    updateButton.title = t('update.buttonTitle', { version: update?.available || '' });
    if (panel.open && activeTrigger === updateButton) {
      if (update) renderUpdate();
      else closePanel();
    }
  }

  function renderUpdate() {
    if (!update) return;
    content.replaceChildren();
    const card = el('div', null, 'updateCard');
    const header = el('div', null, 'updateHeader');
    header.append(el('span', t('update.panelTitle'), 'updateTitle'),
      el('span', update.available ? `v${update.available}` : '', 'updateVersion'));
    card.append(header);
    if (update.notes) card.append(el('div', update.notes, 'updateNotes'));
    if (busyUpdate()) {
      const wrap = el('div', null, 'updateProgressWrap');
      const track = el('div', null, 'updateProgressTrack');
      const fill = el('div', null, 'updateProgressFill');
      const pct = Math.round(Math.min(1, Math.max(0, Number(update.progress) || 0)) * 100);
      if (update.state === 'downloading') fill.style.transform = `scaleX(${pct / 100})`;
      else fill.classList.add('indeterminate');
      track.append(fill);
      wrap.append(track, el('div', t('update.' + update.state, { version: update.available, pct }), 'updateStatus'));
      card.append(wrap);
    }
    if (update.state === 'error') card.append(el('div', update.error ? localizeError(update.error) : t('update.failed'), 'updateError'));
    if (!busyUpdate()) {
      const button = el('button', t('update.action'), 'updatePrimary');
      button.onclick = async () => {
        button.disabled = true;
        try {
          const result = await api('/api/update/install', 'POST');
          onHostUpdate(result.update);
          if (result?.ok && result.update?.state === 'available') closePanel();
        } catch (error) {
          onHostUpdate({ ...update, state: 'error', error: error.detail || error.message });
        }
      };
      card.append(button);
    }
    content.append(card);
  }

  updateButton.onclick = () => {
    if (update && openPanel(t('update.panelTitle'), updateButton)) renderUpdate();
  };

  function closePanel() {
    if (!panel.open) return;
    disposeModes();
    panel.close();
  }

  function openPanel(title, trigger, kind = '') {
    if (!getPrefs() || !getDisplay()) return false;
    if (panel.open && activeTrigger === trigger) {
      closePanel();
      return false;
    }
    if (activeTrigger) activeTrigger.setAttribute('aria-expanded', 'false');
    disposeStream?.();
    disposeStream = null;
    input.releaseAll();
    disposeModes();
    syncDataSaverUi = null;
    syncOpenDisplayPanel = null;
    content.replaceChildren();
    if (kind) panel.dataset.kind = kind;
    else delete panel.dataset.kind;
    panel.setAttribute('aria-label', title);
    activeTrigger = trigger || null;
    if (activeTrigger) activeTrigger.setAttribute('aria-expanded', 'true');
    if (!panel.open) panel.show();
    clearHideTimer();
    return true;
  }

  panel.addEventListener('close', () => {
    if (panel.open) return;
    delete panel.dataset.kind;
    disposeModes();
    syncDataSaverUi = null;
    syncOpenDisplayPanel = null;
    disposeStream?.();
    disposeStream = null;
    const trigger = activeTrigger;
    if (activeTrigger) {
      activeTrigger.setAttribute('aria-expanded', 'false');
      activeTrigger = null;
    }
    restoreStageFocus?.(panel);
    if (trigger) restoreStageFocus?.(trigger);
    scheduleHide();
  });
  document.addEventListener('pointerdown', (e) => {
    if (!panel.open) return;
    if (panel.contains(e.target) || toolbar.contains(e.target)) return;
    closePanel();
  });
  document.addEventListener('keydown', (e) => {
    if (e.key === 'Escape' && panel.open) {
      e.preventDefault();
      closePanel();
    }
  });

  async function openDisplayPanel(trigger = $('displayButton')) {
    if (!openPanel(t('toolbar.display'), trigger, 'display')) return;
    const listBox = el('div', null, 'displaySection');
    content.append(listBox);

    const hostSnapshot = getHost();
    const clearDisplayError = () => listBox.querySelectorAll('.displayError').forEach((n) => n.remove());
    const showDisplayError = (msg) => {
      clearDisplayError();
      listBox.append(el('p', msg, 'sub displayError'));
    };

    const renderDisplayList = (hostData) => {
      const nodes = [];
      const activeDisplay = getDisplay();
      for (const d of hostData.displays || []) {
        const isCurrent = d.id === activeDisplay?.id;
        const row = el('div', null, 'displayRow' + (isCurrent ? ' active' : ''));
        const main = el('button', null, 'displayRowMain');
        main.type = 'button';
        main.disabled = isCurrent;
        if (isCurrent) main.setAttribute('aria-current', 'true');
        const info = el('span', null, 'rowInfo');
        info.append(
          el('span', d.name, 'rowTitle'),
          el('span', formatDisplayMeta(d), 'rowMeta'),
        );
        main.append(info);
        main.onclick = () => {
          if (d.id === getDisplay()?.id) return;
          closePanel();
          selectDisplay(d, true);
        };

        const actions = el('div', null, 'displayRowActions');
        if (d.isVirtual) {
          const remove = el('button', null, 'rowIconBtn danger');
          remove.type = 'button';
          remove.title = t('panel.removeVirtual');
          remove.setAttribute('aria-label', t('panel.removeVirtual'));
          remove.append(rowIconSvg('M4.5 4.5l7 7M11.5 4.5l-7 7'));
          remove.onclick = async () => {
            clearDisplayError();
            remove.disabled = true;
            const removalGeneration = getSelectionGeneration();
            try {
              await api('/api/displays/' + encodeURIComponent(d.id), 'DELETE');
              if (!isSelectionCurrent(removalGeneration)) return;
              closePanel();
              if (getDisplay()?.id === d.id) {
                const refreshed = await api('/api/status');
                if (!isSelectionCurrent(removalGeneration)) return;
                setHost(refreshed);
                const fallback = refreshed.displays.find((item) => item.primary) || refreshed.displays[0];
                if (fallback) await selectDisplay(fallback, true);
                else {
                  history.replaceState(null, '', appPath('/'));
                  await load();
                }
              }
            } catch (error) {
              remove.disabled = false;
              showDisplayError(error.message);
            }
          };
          actions.append(remove);
        }

        const link = el('a', null, 'rowIconBtn');
        link.href = appPath('/display/' + encodeURIComponent(d.id));
        link.target = '_blank';
        link.rel = 'noopener';
        link.title = t('panel.openNewTab');
        link.setAttribute('aria-label', t('panel.openNamedNewTab', { name: d.name }));
        link.append(rowIconSvg('M5.5 4.5h6v6M11.5 4.5l-7 7'));
        actions.append(link);
        row.append(main, actions);
        nodes.push(row);
      }

      if (hostData.virtualDisplays !== false && !(hostData.displays || []).some((d) => d.isVirtual)) {
        const add = el('button', t('panel.addVirtualRow'), 'addVirtualRow');
        add.type = 'button';
        add.title = t('panel.addVirtualTitle');
        add.disabled = creatingVirtualDisplay;
        add.onclick = async () => {
          if (creatingVirtualDisplay) return;
          clearDisplayError();
          creatingVirtualDisplay = true;
          add.disabled = true;
          const creationGeneration = beginSelection();
          closePanel();
          const driverHintTimer =
            hostData.platform === 'windows' && showToast
              ? setTimeout(() => {
                  if (isSelectionCurrent(creationGeneration)) showToast(t('panel.addingVirtualDriver'), 8000);
                }, 1000)
              : null;
          try {
            const created = await api('/api/displays', 'POST', viewerMatchTarget(hostData.platform, { virtual: true }));
            if (!isSelectionCurrent(creationGeneration)) return;
            await selectDisplay(created, true, creationGeneration);
          } catch (error) {
            if (!isSelectionCurrent(creationGeneration)) return;
            if (showToast) showToast(error.message, 5000);
            else showDisplayError(error.message);
          } finally {
            creatingVirtualDisplay = false;
            if (driverHintTimer) clearTimeout(driverHintTimer);
            const activeAdd = content.querySelector('.addVirtualRow');
            if (activeAdd) activeAdd.disabled = false;
          }
        };
        nodes.push(add);
      }
      listBox.replaceChildren(...nodes);
    };

    // Render cached displays immediately on open.
    renderDisplayList(hostSnapshot);

    const showModes =
      hostSnapshot.displayModes !== false &&
      (hostSnapshot.platform !== 'linux' || Boolean(getDisplay()?.isVirtual));
    let modeHost = null;
    const geometryChanged = (a, b) =>
      !a || !b || a.width !== b.width || a.height !== b.height || a.pixelWidth !== b.pixelWidth || a.pixelHeight !== b.pixelHeight;
    const renderModeControls = (hostData) => {
      if (!modeHost || !showModes) return;
      disposeModes();
      modeHost.replaceChildren();
      const generation = getSelectionGeneration();
      const modeChanged = (updated, applied) => {
        const prevDisplay = getDisplay();
        if (!isSelectionCurrent(generation) || prevDisplay?.id !== updated.id) return;
        const resized = geometryChanged(prevDisplay, updated);
        const currentHost = getHost();
        if (currentHost?.displays) {
          setHost({
            ...currentHost,
            displays: currentHost.displays.map((d) => (d.id === updated.id ? updated : d)),
          });
        }
        setDisplay(updated);
        refreshBadges();
        if (!touchViewer && getPrefs() && (applied || resized)) zoom.setViewMode(getPrefs().view);
        if (listBox.isConnected) {
          const activeMeta = listBox.querySelector('.displayRow.active .rowMeta');
          if (activeMeta) activeMeta.textContent = formatDisplayMeta(updated);
        } else if (applied) {
          syncOpenDisplayPanel?.(updated);
        }
        const connState = getCurrent()?.pc?.connectionState;
        if (applied && (updated.reconnectRequired || !getCurrent()?.id || connState === 'failed' || connState === 'disconnected' || connState === 'closed')) return connect();
      };
      if (hostData.platform === 'windows') {
        disposeModes = windowsDisplayModes(modeHost, getDisplay(), modeChanged, () => getCurrent()?.id);
      } else {
        disposeModes = displayModeControls(modeHost, getDisplay().id, modeChanged, hostData);
      }
    };
    syncOpenDisplayPanel = (updated) => {
      if (!listBox.isConnected || getDisplay()?.id !== updated.id) return;
      const activeMeta = listBox.querySelector('.displayRow.active .rowMeta');
      if (activeMeta) activeMeta.textContent = formatDisplayMeta(updated);
      if (!modeHost?.querySelector('fieldset:disabled')) renderModeControls(getHost());
    };
    if (!touchViewer || showModes) {
      content.append(el('div', null, 'panelDivider'));

      const controlsBox = el('div', null, 'controlsSection');
      content.append(controlsBox);
      if (!touchViewer) {
        segmentedField(
          controlsBox,
          t('panel.scale'),
          [
            ['fit', t('panel.fit')],
            ['actual', t('panel.actual')],
          ],
          zoom.viewMode,
          (mode) => {
            const prefs = getPrefs();
            if (!prefs || (prefs.view === mode && zoom.viewMode === mode)) return;
            prefs.view = mode;
            save();
            zoom.setViewMode(mode);
          },
        );
      }
      if (showModes) {
        modeHost = el('div', null, 'modeHost');
        controlsBox.append(modeHost);
        renderModeControls(hostSnapshot);
      }
    }
    const generation = getSelectionGeneration();
    const listSignature = (h) =>
      JSON.stringify([
        h.virtualDisplays !== false,
        (h.displays || []).map((d) => [d.id, d.name, d.width, d.height, d.pixelWidth, d.pixelHeight, Boolean(d.isVirtual), Boolean(d.canRestore)]),
      ]);
    const initialSignature = listSignature(hostSnapshot);

    const statusVersion = getDisplayModeVersion();
    let latestHost;
    try {
      latestHost = await api('/api/status');
      if (!isSelectionCurrent(generation) || !listBox.isConnected) return;
      if (statusVersion !== getDisplayModeVersion() || modeHost?.querySelector('fieldset:disabled')) return;
      setHost(latestHost);
    } catch (error) {
      if (listBox.isConnected) listBox.append(el('p', error.message, 'sub'));
      return;
    }
    const prevDisplay = getDisplay();
    if (!prevDisplay) return;
    const latestDisplay = (latestHost.displays || []).find((d) => d.id === prevDisplay.id);
    const resized = Boolean(latestDisplay && geometryChanged(prevDisplay, latestDisplay));
    const displayChanged =
      resized ||
      (latestDisplay &&
        (Boolean(latestDisplay.canRestore) !== Boolean(prevDisplay.canRestore) ||
          Boolean(latestDisplay.isVirtual) !== Boolean(prevDisplay.isVirtual)));
    if (displayChanged) {
      setDisplay(latestDisplay);
      refreshBadges();
      if (!touchViewer && resized && getPrefs()) zoom.setViewMode(getPrefs().view);
    }
    if (listSignature(latestHost) !== initialSignature) {
      renderDisplayList(latestHost);
    }
    if (displayChanged) {
      renderModeControls(latestHost);
    }
  }
  $('displayButton').onclick = () => openDisplayPanel($('displayButton'));

  function preference(key, value) {
    const prefs = getPrefs();
    if (prefs[key] === value) return;
    prefs[key] = value;
    if (key === 'codec') onCodecChange?.();
    save();
    refreshBadges();
    connect();
  }

  function updateLiveStream(payload) {
    const session = getCurrent();
    streamUpdates = streamUpdates.then(async () => {
      if (getCurrent() !== session) return;
      await applyLiveStream(payload);
    });
  }

  async function applyLiveStream(payload) {
    const current = getCurrent();
    if (current?.id) {
      try {
        await api('/api/sessions/' + encodeURIComponent(current.id) + '/stream', 'POST', payload);
        return;
      } catch {
      }
    }
    if (current !== getCurrent()) return;
    connect();
  }

  function setDataSaver(enabled) {
    const currentPrefs = getPrefs();
    if (!currentPrefs) return;
    currentPrefs.dataSaver = Boolean(enabled);
    const mode = streamMode(currentPrefs);
    currentPrefs.fps = mode.fps;
    save();
    refreshBadges();
    syncDataSaverUi?.(currentPrefs.dataSaver);
    const current = getCurrent();
    const nextMaxSize = resolveOfferMaxSize(touchViewer, getDisplay(), currentPrefs.dataSaver);
    if (current && !sameOfferMaxSize(current.offerMaxSize, nextMaxSize)) {
      connect();
      return;
    }
    updateLiveStream({
      fps: mode.fps,
      updateBitrate: true,
      maxBitrateMbps: mode.maxBitrateMbps,
    });
  }

  $('qualityButton').onclick = () => {
    if (!openPanel(t('toolbar.stream'), $('qualityButton'))) return;
    const streamPanel = renderStreamPanel({
      panel,
      content,
      touchViewer,
      input,
      getHost,
      getDisplay,
      getPrefs,
      getSwapCtrlCmd,
      setSwapCtrlCmd,
      getCurrent,
      save,
      codecName,
      preference,
      setDataSaver,
      refreshHud,
      subscribeRtcStats,
      getLatestRtcStats,
      closePanel,
      showToast,
    });
    syncDataSaverUi = streamPanel.syncDataSaverUi;
    disposeStream = streamPanel.dispose;
  };

  return { closePanel, openDisplayPanel, refreshUpdate, setDataSaver };
}
