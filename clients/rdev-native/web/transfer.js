import { t } from './i18n.js';
import { appPath } from './base.js';
import { installClipboard } from './transfer-clipboard.js';
import { createTransferQueue } from './transfer-queue.js';

const $ = (id) => document.getElementById(id);

const DROP_PROBE_THROTTLE_MS = 130;
const DROP_PROBE_MOVE_PX = 12;
const DROP_STALE_PX = 16;
const DROP_FINAL_PROBE_TIMEOUT_MS = 280;

async function readAllDirectoryEntries(dirEntry) {
  const reader = dirEntry.createReader();
  const entries = [];
  while (true) {
    const batch = await new Promise((resolve, reject) => reader.readEntries(resolve, reject));
    if (!batch || batch.length === 0) break;
    entries.push(...batch);
  }
  return entries;
}

async function walkEntry(entry, prefix, topLevel, isTopDir, out) {
  if (entry.isFile) {
    const file = await new Promise((resolve, reject) => entry.file(resolve, reject));
    const relPath = prefix ? `${prefix}/${entry.name}` : (file.name || entry.name || 'file');
    out.push({
      isDir: false,
      file,
      name: file.name || entry.name || 'file',
      relPath,
      topLevel,
      isTopDir,
      size: Number(file.size) || 0,
      uploadedBytes: 0,
      status: 'pending',
    });
    return;
  }
  if (entry.isDirectory) {
    const children = await readAllDirectoryEntries(entry);
    const nextPrefix = prefix ? `${prefix}/${entry.name}` : entry.name;
    if (children.length === 0) {
      out.push({
        isDir: true,
        file: null,
        name: entry.name || 'folder',
        relPath: nextPrefix,
        topLevel,
        isTopDir: true,
        size: 0,
        uploadedBytes: 0,
        status: 'pending',
      });
      return;
    }
    for (const child of children) {
      await walkEntry(child, nextPrefix, topLevel, true, out);
    }
  }
}

async function collectDroppedItems(entries, fallbackFiles) {
  const items = [];
  const topLevelNames = [];
  if (entries.length > 0) {
    for (const entry of entries) {
      const name = entry.name || 'file';
      const isDir = Boolean(entry.isDirectory);
      topLevelNames.push({ name, isDir });
      await walkEntry(entry, '', name, isDir, items);
    }
    return { items, topLevelNames };
  }

  const seenTop = new Set();
  for (const file of fallbackFiles) {
    const relPath = file.webkitRelativePath || file.name || 'file';
    const slash = relPath.indexOf('/');
    const isTopDir = slash > 0;
    const topLevel = isTopDir ? relPath.slice(0, slash) : relPath;
    if (!seenTop.has(topLevel)) {
      seenTop.add(topLevel);
      topLevelNames.push({ name: topLevel, isDir: isTopDir });
    }
    items.push({
      file,
      relPath,
      topLevel,
      isTopDir,
      size: Number(file.size) || 0,
      uploadedBytes: 0,
      status: 'pending',
    });
  }
  return { items, topLevelNames };
}

export function installTransfer({ stage, zoom, getCurrent, getDisplay, getHostName, restoreStageFocus }) {
  let toastTimer = null;
  let toastHideTimer = null;
  let stageInteractionSeq = 0;
  let surfaceOpen = false;
  let surfaceCleanup = null;

  const noteStageInteraction = () => {
    stageInteractionSeq++;
  };
  stage?.addEventListener?.('pointerdown', noteStageInteraction, { capture: true, passive: true });
  stage?.addEventListener?.('keydown', noteStageInteraction, { capture: true, passive: true });
  stage?.addEventListener?.('wheel', noteStageInteraction, { capture: true, passive: true });

  function clearClipboardSurface() {
    if (surfaceCleanup) {
      const cleanup = surfaceCleanup;
      surfaceCleanup = null;
      cleanup();
    }
    surfaceOpen = false;
    $('transferToast')?.classList?.remove('clipboard-surface');
  }

  const restoreToastFocus = () => restoreStageFocus?.($('transferToast'));

  function hideTransferToast({ restoreFocus = false } = {}) {
    const active = document.activeElement;
    const toast = $('transferToast');
    const hadToastFocus = Boolean(restoreFocus && active && toast?.contains?.(active));
    clearClipboardSurface();
    clearTimeout(toastTimer);
    clearTimeout(toastHideTimer);
    if (!toast.hidden) {
      toast.classList.remove('visible');
      toastHideTimer = setTimeout(() => {
        toast.hidden = true;
        $('transferToastAction').hidden = true;
        $('transferToastAction').onclick = null;
      }, 230);
    }
    if (hadToastFocus) restoreToastFocus();
  }

  function showTransferToast(text, { actionLabel, onAction, autoHideMs } = {}) {
    clearClipboardSurface();
    clearTimeout(toastTimer);
    clearTimeout(toastHideTimer);
    $('transferToastText').textContent = text;
    const action = $('transferToastAction');
    if (actionLabel && onAction) {
      action.textContent = actionLabel;
      action.hidden = false;
      action.onclick = () => {
        onAction();
      };
    } else {
      action.hidden = true;
      action.onclick = null;
    }
    const toast = $('transferToast');
    if (toast.hidden) {
      toast.hidden = false;
      void toast.offsetWidth;
    }
    toast.classList.add('visible');
    if (autoHideMs) {
      toastTimer = setTimeout(hideTransferToast, autoHideMs);
    }
  }

  function showClipboardSurface({ mode, label, text = '', placeholder = '', onCopied, onPaste, onClose } = {}) {
    clearClipboardSurface();
    clearTimeout(toastTimer);
    clearTimeout(toastHideTimer);
    const toast = $('transferToast');
    const dismiss = $('transferToastDismiss');
    $('transferToastText').textContent = label || '';
    const action = $('transferToastAction');
    action.hidden = true;
    action.onclick = null;

    const isCopy = mode === 'copy';
    const field = document.createElement(isCopy ? 'textarea' : 'div');
    const onKey = (e) => {
      if (e.key === 'Escape') {
        e.preventDefault();
        hideTransferToast();
        onClose?.();
      }
    };
    if (isCopy) {
      field.className = 'toastClipField';
      field.rows = 2;
      field.readOnly = true;
      field.setAttribute?.('readonly', '');
      field.value = text;
      const onCopy = (e) => {
        const start = typeof field.selectionStart === 'number' ? field.selectionStart : 0;
        const end = typeof field.selectionEnd === 'number' ? field.selectionEnd : field.value.length;
        const selectedText = end > start ? field.value.slice(start, end) : field.value;
        if (e?.clipboardData?.setData) {
          e.clipboardData.setData('text/plain', selectedText);
          e.preventDefault?.();
          onCopied?.();
        } else {
          setTimeout(() => onCopied?.(), 0);
        }
      };
      field.addEventListener?.('copy', onCopy);
      field.addEventListener?.('keydown', onKey);
      surfaceCleanup = () => {
        field.removeEventListener?.('copy', onCopy);
        field.removeEventListener?.('keydown', onKey);
        field.value = '';
        field.remove?.();
      };
    } else {
      field.className = 'toastClipField toastPasteField';
      field.contentEditable = 'true';
      field.setAttribute?.('contenteditable', 'true');
      field.setAttribute?.('role', 'textbox');
      if (placeholder) field.dataset.placeholder = placeholder;
      const onPasteEvent = (e) => {
        e.preventDefault();
        const dt = e.clipboardData;
        field.textContent = '';
        onPaste?.(dt);
      };
      field.addEventListener?.('paste', onPasteEvent);
      field.addEventListener?.('keydown', onKey);
      surfaceCleanup = () => {
        field.removeEventListener?.('paste', onPasteEvent);
        field.removeEventListener?.('keydown', onKey);
        field.textContent = '';
        field.remove?.();
      };
    }

    if (typeof toast.insertBefore === 'function' && dismiss) {
      toast.insertBefore(field, dismiss);
    } else {
      toast.append(field);
    }
    surfaceOpen = true;
    toast.classList.add('clipboard-surface');
    if (toast.hidden) {
      toast.hidden = false;
      void toast.offsetWidth;
    }
    toast.classList.add('visible');
    field.focus?.({ preventScroll: true });
    if (isCopy) {
      field.select?.();
      field.setSelectionRange?.(0, text.length);
    }
  }

  $('transferToastDismiss').onclick = () => {
    hideTransferToast({ restoreFocus: true });
    restoreToastFocus();
  };

  const clipboard = installClipboard({
    getCurrent,
    getHostName,
    showTransferToast,
    hideTransferToast,
    showClipboardSurface,
    restoreStageFocus: restoreToastFocus,
  });
  const enqueueDropJob = createTransferQueue(showTransferToast, (files, autoPaste) =>
    clipboard.commitDroppedFiles(files, autoPaste, stageInteractionSeq));

  // Non-blocking compact bottom drop dock + dynamic cursor-following target badge
  const dropDock = $('dropDock');
  const dropZones = [...dropDock.querySelectorAll('.dropZone')];
  const defaultZone = dropZones.find((z) => z.dataset.dest === 'downloads') || dropZones[0] || null;
  const cursorBadge = $('dropCursorBadge');
  const cursorBadgeLabel = $('dropCursorLabel');
  let dragDepth = 0;
  let probedTarget = null;
  let lastProbeAt = 0;
  let lastProbeX = -1e9;
  let lastProbeY = -1e9;
  let probeTimer = null;
  let probeAbort = null;
  let probeInFlight = false;
  let lastDragClient = null;
  let hoveringDock = false;

  function clientToNormalized(clientX, clientY) {
    const frame = zoom?.frame || stage?.getBoundingClientRect?.();
    if (!frame || !frame.width || !frame.height) return null;
    const x = (clientX - frame.left) / frame.width;
    const y = (clientY - frame.top) / frame.height;
    if (x < 0 || x > 1 || y < 0 || y > 1) return null;
    return { x, y };
  }

  function formatBadgeLabel(target) {
    if (!target) return '';
    if (target.kind === 'folder' && target.label) return t('drop.copyToFolder', { name: target.label });
    if (target.kind === 'desktop') return t('drop.copyToDesktop');
    if (target.kind === 'app' && target.label) return t('drop.pasteInto', { name: target.label });
    return t('drop.copyToDownloads');
  }

  let badgeWidth = 168;
  let badgeHeight = 30;

  if (cursorBadge && typeof ResizeObserver === 'function') {
    const badgeObserver = new ResizeObserver((entries) => {
      const box = entries[0]?.borderBoxSize?.[0];
      const w = box ? box.inlineSize : entries[0]?.contentRect?.width;
      const h = box ? box.blockSize : entries[0]?.contentRect?.height;
      if (w > 0 && h > 0) {
        badgeWidth = w;
        badgeHeight = h;
        if (lastDragClient && !cursorBadge.hidden) {
          positionCursorBadge(lastDragClient.x, lastDragClient.y);
        }
      }
    });
    badgeObserver.observe(cursorBadge);
  }

  function positionCursorBadge(clientX, clientY) {
    if (!cursorBadge || cursorBadge.hidden) return;
    const x = Math.min(Math.max(8, clientX + 16), Math.max(8, window.innerWidth - badgeWidth - 8));
    const y = Math.min(Math.max(8, clientY + 18), Math.max(8, window.innerHeight - badgeHeight - 8));
    cursorBadge.style.transform = `translate3d(${Math.round(x)}px,${Math.round(y)}px,0)`;
  }

  function hideCursorBadge() {
    if (!cursorBadge) return;
    cursorBadge.classList.remove('visible');
    cursorBadge.hidden = true;
  }

  function updateCursorBadge(target) {
    if (!cursorBadge || !cursorBadgeLabel) return;
    if (dragDepth === 0 || hoveringDock || !target || !lastDragClient) {
      hideCursorBadge();
      return;
    }
    const kind = target.kind || 'downloads';
    const nextText = formatBadgeLabel(target);
    if (cursorBadge.dataset.kind !== kind) cursorBadge.dataset.kind = kind;
    if (cursorBadgeLabel.textContent !== nextText) cursorBadgeLabel.textContent = nextText;
    if (cursorBadge.hidden) cursorBadge.hidden = false;
    positionCursorBadge(lastDragClient.x, lastDragClient.y);
    cursorBadge.classList.add('visible');
  }

  function highlightZone(target) {
    const hovered = target?.closest?.('.dropZone') || null;
    hoveringDock = Boolean(target?.closest?.('#dropDock'));
    const hasDynamic = Boolean(probedTarget && probedTarget.kind && probedTarget.kind !== 'downloads');
    const active = hovered || (dragDepth > 0 && !hasDynamic ? defaultZone : null);
    for (const zone of dropZones) zone.classList.toggle('active', zone === active);
    if (hoveringDock) {
      hideCursorBadge();
    } else if (probedTarget) {
      updateCursorBadge(probedTarget);
    }
  }

  async function fetchDropTarget(norm, displayId, signal) {
    const params = new URLSearchParams({
      x: norm.x.toFixed(4),
      y: norm.y.toFixed(4),
    });
    if (displayId) params.set('display', displayId);
    const res = await fetch(appPath('/api/drop-target?' + params.toString()), {
      cache: 'no-store',
      signal,
    });
    if (!res.ok) return null;
    const data = await res.json();
    if (!data || typeof data.kind !== 'string') return null;
    return {
      kind: data.kind,
      label: typeof data.label === 'string' ? data.label : '',
      path: typeof data.path === 'string' ? data.path : '',
      pasteShortcut: typeof data.pasteShortcut === 'string' ? data.pasteShortcut : '',
      trackWindow: Boolean(data.trackWindow),
      windowId: typeof data.windowId === 'string' ? data.windowId : '',
      relX: Number.isFinite(data.relX) ? data.relX : null,
      relY: Number.isFinite(data.relY) ? data.relY : null,
      winW: Number.isFinite(data.winW) ? data.winW : 0,
      winH: Number.isFinite(data.winH) ? data.winH : 0,
      norm,
      display: displayId,
    };
  }

  async function runDropProbe(clientX, clientY) {
    if (dragDepth === 0 || hoveringDock || probeInFlight) return;
    const norm = clientToNormalized(clientX, clientY);
    if (!norm) {
      probedTarget = null;
      hideCursorBadge();
      return;
    }
    lastProbeAt = performance.now();
    lastProbeX = clientX;
    lastProbeY = clientY;
    probeInFlight = true;
    const controller = new AbortController();
    probeAbort = controller;
    const displayId = getDisplay?.()?.id || '';
    try {
      const target = await fetchDropTarget(norm, displayId, controller.signal);
      if (!target || dragDepth === 0 || controller.signal.aborted) return;
      probedTarget = { ...target, clientX, clientY };
      if (!hoveringDock) {
        for (const zone of dropZones) {
          zone.classList.toggle('active', probedTarget.kind === 'downloads' && zone === defaultZone);
        }
        updateCursorBadge(probedTarget);
      }
    } catch {
      // Ignore transient/aborted probe errors and keep current target.
    } finally {
      if (probeAbort === controller) probeAbort = null;
      probeInFlight = false;
    }
  }

  function scheduleDropProbe(clientX, clientY) {
    if (hoveringDock) return;
    const dx = clientX - lastProbeX;
    const dy = clientY - lastProbeY;
    const distSq = dx * dx + dy * dy;
    const elapsed = performance.now() - lastProbeAt;
    if (probedTarget && distSq < DROP_PROBE_MOVE_PX * DROP_PROBE_MOVE_PX && elapsed < 1000) {
      return;
    }
    if (elapsed >= DROP_PROBE_THROTTLE_MS && !probeInFlight) {
      clearTimeout(probeTimer);
      probeTimer = null;
      void runDropProbe(clientX, clientY);
      return;
    }
    if (!probeTimer) {
      const wait = Math.max(20, DROP_PROBE_THROTTLE_MS - elapsed);
      probeTimer = setTimeout(() => {
        probeTimer = null;
        if (dragDepth > 0 && !hoveringDock && lastDragClient) {
          void runDropProbe(lastDragClient.x, lastDragClient.y);
        }
      }, wait);
    }
  }

  function hasFiles(event) {
    return Array.from(event.dataTransfer?.types || []).includes('Files');
  }

  function clearDragVisuals() {
    dragDepth = 0;
    hoveringDock = false;
    lastDragClient = null;
    probedTarget = null;
    lastProbeAt = 0;
    lastProbeX = -1e9;
    lastProbeY = -1e9;
    lastDragPointerMoveAt = 0;
    clearTimeout(probeTimer);
    probeTimer = null;
    try { probeAbort?.abort(); } catch {}
    probeAbort = null;
    probeInFlight = false;
    dropDock.hidden = true;
    stage.classList.remove('drag-active');
    hideCursorBadge();
    highlightZone(null);
  }

  let lastDragPointerMoveAt = 0;
  function syncDragHoverPointer(clientX, clientY) {
    if (hoveringDock) return;
    const now = performance.now();
    if (now - lastDragPointerMoveAt < 16) return;
    const norm = clientToNormalized(clientX, clientY);
    if (!norm) return;
    lastDragPointerMoveAt = now;
    getCurrent()?.sendInput?.({
      type: 'pointer',
      action: 'move',
      x: norm.x,
      y: norm.y,
      buttons: 0,
      modifiers: 0,
    });
  }

  window.addEventListener('dragenter', (e) => {
    if (!hasFiles(e) || !getCurrent()) return;
    e.preventDefault();
    dragDepth++;
    dropDock.hidden = false;
    stage.classList.add('drag-active');
    lastDragClient = { x: e.clientX, y: e.clientY };
    highlightZone(e.target);
    syncDragHoverPointer(e.clientX, e.clientY);
    scheduleDropProbe(e.clientX, e.clientY);
  });
  window.addEventListener('dragover', (e) => {
    if (!hasFiles(e) || !getCurrent()) return;
    e.preventDefault();
    e.dataTransfer.dropEffect = 'copy';
    lastDragClient = { x: e.clientX, y: e.clientY };
    highlightZone(e.target);
    if (!hoveringDock) {
      positionCursorBadge(e.clientX, e.clientY);
      syncDragHoverPointer(e.clientX, e.clientY);
      scheduleDropProbe(e.clientX, e.clientY);
    }
  });
  window.addEventListener('dragleave', (e) => {
    if (!hasFiles(e)) return;
    dragDepth = Math.max(0, dragDepth - 1);
    if (dragDepth === 0) clearDragVisuals();
  });
  async function probeDropTargetOnce(norm, displayId, timeoutMs = DROP_FINAL_PROBE_TIMEOUT_MS) {
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), timeoutMs);
    try {
      return await fetchDropTarget(norm, displayId, controller.signal);
    } catch {
      return null;
    } finally {
      clearTimeout(timer);
    }
  }

  window.addEventListener('drop', async (e) => {
    if (!hasFiles(e) || !getCurrent()) return;
    e.preventDefault();
    // Synchronously snapshot DataTransfer entries/files and drop coordinates before any await.
    const entries = Array.from(e.dataTransfer?.items || [])
      .map((item) => (typeof item.webkitGetAsEntry === 'function' ? item.webkitGetAsEntry() : null))
      .filter(Boolean);
    const fallbackFiles = Array.from(e.dataTransfer?.files || []);
    const zone = e.target?.closest?.('.dropZone');
    const dropX = e.clientX;
    const dropY = e.clientY;
    const dropInteractionSeq = stageInteractionSeq;
    const dropSessionKey = clipboard.activeSessionKey();
    const dropNorm = zone ? null : clientToNormalized(dropX, dropY);
    const displayId = getDisplay?.()?.id || '';
    const cachedTarget = zone ? null : probedTarget;
    const wasProbeInFlight = probeInFlight;
    clearDragVisuals();

    const dropDist =
      cachedTarget &&
      Number.isFinite(cachedTarget.clientX) &&
      Number.isFinite(cachedTarget.clientY)
        ? Math.hypot(dropX - cachedTarget.clientX, dropY - cachedTarget.clientY)
        : Infinity;
    const targetIsFresh = Boolean(
      !zone &&
      dropNorm &&
      !wasProbeInFlight &&
      cachedTarget &&
      !cachedTarget.trackWindow &&
      cachedTarget.display === displayId &&
      dropDist <= DROP_STALE_PX
    );

    let items;
    let topLevelNames;
    let freshTarget;
    try {
      [{ items, topLevelNames }, freshTarget] = await Promise.all([
        collectDroppedItems(entries, fallbackFiles),
        !zone && dropNorm
          ? (targetIsFresh ? Promise.resolve(cachedTarget) : probeDropTargetOnce(dropNorm, displayId))
          : Promise.resolve(null),
      ]);
    } catch {
      showTransferToast(t('transfer.uploadFailed'), { autoHideMs: 3000 });
      return;
    }

    if (items.length === 0) {
      if (topLevelNames.length > 0) {
        showTransferToast(t('transfer.emptyFolder'), { autoHideMs: 3000 });
      }
      return;
    }

    let destination = zone?.dataset.dest || 'downloads';
    let jobOpts = {};
    const resolvedTarget = zone ? null : freshTarget;
    if (!zone && resolvedTarget) {
      if (resolvedTarget.kind === 'folder' && resolvedTarget.path) {
        destination = 'folder';
        jobOpts = { destPath: resolvedTarget.path, targetLabel: resolvedTarget.label };
      } else if (resolvedTarget.kind === 'desktop') {
        destination = 'desktop';
      } else if (resolvedTarget.kind === 'app') {
        destination = 'clipboard';
        const pt = dropNorm || resolvedTarget.norm;
        const windowTrack =
          resolvedTarget.trackWindow &&
          resolvedTarget.windowId &&
          Number.isFinite(resolvedTarget.relX) &&
          Number.isFinite(resolvedTarget.relY) &&
          resolvedTarget.winW > 0 &&
          resolvedTarget.winH > 0
            ? {
                windowId: resolvedTarget.windowId,
                relX: resolvedTarget.relX,
                relY: resolvedTarget.relY,
                winW: resolvedTarget.winW,
                winH: resolvedTarget.winH,
              }
            : null;
        jobOpts = {
          autoPaste: pt ? {
            x: pt.x,
            y: pt.y,
            display: displayId || resolvedTarget.display || '',
            appLabel: resolvedTarget.label || 'App',
            pasteShortcut: resolvedTarget.pasteShortcut || '',
            interactionSeq: dropInteractionSeq,
            sessionKey: dropSessionKey,
            windowTrack,
          } : null,
        };
      }
    }
    enqueueDropJob(items, topLevelNames, destination, jobOpts);
    if (destination === 'clipboard') {
      stage.focus({ preventScroll: true });
    }
  });

  return {
    showToast: (text, opts) =>
      showTransferToast(text, typeof opts === 'number' ? { autoHideMs: opts } : (opts || {})),
    hideToast: hideTransferToast,
    resetSession: clipboard.resetSession,
    hasActionToast: () => !$('transferToast').hidden && (!$('transferToastAction').hidden || surfaceOpen),
    syncClipboardBeforePaste: clipboard.syncClipboardBeforePaste,
    noteRemoteClipboardAction: clipboard.noteRemoteClipboardAction,
    handleRemoteMessage: clipboard.handleRemoteMessage,
  };
}
