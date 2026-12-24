import { api } from './api.js';
import { appPath } from './base.js';
import { copyTextViaExecCommand, extractClipboardData, hasHtmlMedia, mimeToExt } from './clipboard-data.js';
import { t } from './i18n.js';
import { formatBytes, uploadPastedFiles } from './transfer-queue.js';

export { extractClipboardData };

const CLIPBOARD_POST_TIMEOUT_MS = 5000;
const CLIPBOARD_GET_TIMEOUT_MS = 10000;
const PASTE_UPLOAD_STALL_TIMEOUT_MS = 10000;

function linkAbort(parentSignal, timeoutMs = 0) {
  const controller = new AbortController();
  let timedOut = false;
  let timer = null;
  const onParentAbort = () => controller.abort(parentSignal.reason);
  if (parentSignal) {
    if (parentSignal.aborted) controller.abort(parentSignal.reason);
    else parentSignal.addEventListener('abort', onParentAbort, { once: true });
  }
  if (timeoutMs > 0 && !controller.signal.aborted) {
    timer = setTimeout(() => { timedOut = true; controller.abort('timeout'); }, timeoutMs);
  }
  return {
    controller,
    isTimedOut: () => timedOut,
    cleanup() {
      if (timer) { clearTimeout(timer); timer = null; }
      if (parentSignal) parentSignal.removeEventListener('abort', onParentAbort);
    },
  };
}

export function installClipboard({
  getCurrent,
  getHostName,
  showTransferToast,
  hideTransferToast,
  showClipboardSurface,
  restoreStageFocus,
}) {
  let lastLocalSig = null;
  let remoteOwnsClipboard = false;
  let leftSinceRemoteOwnership = false;
  let remoteClipboardVersion = 0;
  let localSnapshot = Promise.resolve();
  let clipboardGetInFlight = null;
  let clipboardGetDirty = false;
  let clipboardGetAbort = null;
  let clipboardPostAbort = null;
  let clipboardPostChain = Promise.resolve();
  let clipboardPostInFlight = 0;
  let clipboardPostSessionKey = null;
  let inFlightPostSig = null;
  let inFlightPostEchoConsumed = false;
  const pendingEchoes = [];
  let pendingRemoteAfterPost = false;
  let pendingRemoteAfterPostSessionKey = null;
  let pendingRemoteAfterPostVersion = 0;
  let clipboardWriteInFlight = null;
  let clipboardWriteTimer = null;
  let pendingClipboardWrite = null;
  let lastSessionKey = null;
  let clipboardToastActive = false;
  let pasteHintShown = false;

  function clearActiveClipboardToast(restoreFocus = false) {
    if (!clipboardToastActive) return;
    clipboardToastActive = false;
    hideTransferToast({ restoreFocus });
  }

  function isPostInFlightFor(sessKey) {
    return clipboardPostInFlight > 0 && clipboardPostSessionKey === sessKey;
  }

  function prunePendingEchoes(now = performance.now()) {
    for (let i = pendingEchoes.length - 1; i >= 0; i--) {
      if (pendingEchoes[i].expiresAt <= now) pendingEchoes.splice(i, 1);
    }
  }

  function clearPendingEchoes() {
    pendingEchoes.length = 0;
  }

  function expectPostEcho(sig) {
    if (!sig) return;
    const now = performance.now();
    prunePendingEchoes(now);
    pendingEchoes.push({ sig, expiresAt: now + 500 });
    if (pendingEchoes.length > 16) pendingEchoes.shift();
  }

  function consumeExpectedEcho(sig, sessKey) {
    if (isPostInFlightFor(sessKey) && !inFlightPostEchoConsumed && sig === inFlightPostSig) {
      inFlightPostEchoConsumed = true;
      return true;
    }
    const now = performance.now();
    prunePendingEchoes(now);
    const idx = pendingEchoes.findIndex((entry) => entry.sig === sig);
    if (idx !== -1) {
      pendingEchoes.splice(idx, 1);
      return true;
    }
    return false;
  }

  function cancelPendingClipboardWrite() {
    if (clipboardWriteTimer) {
      clearTimeout(clipboardWriteTimer);
      clipboardWriteTimer = null;
    }
    pendingClipboardWrite = null;
  }

  function drainClipboardWrites() {
    if (clipboardWriteInFlight) return clipboardWriteInFlight;
    const run = (async () => {
      while (pendingClipboardWrite && !clipboardWriteTimer) {
        const next = pendingClipboardWrite;
        pendingClipboardWrite = null;
        await applyRemoteClipboardText(next.text, next.version, next.sessKey, Boolean(next.fromUserGesture));
      }
    })();
    clipboardWriteInFlight = run;
    run.finally(() => {
      if (clipboardWriteInFlight === run) {
        clipboardWriteInFlight = null;
        if (pendingClipboardWrite && !clipboardWriteTimer) {
          void drainClipboardWrites();
        }
      }
    });
    return run;
  }

  async function flushPendingClipboardWrite(sessKey) {
    if (clipboardWriteTimer) {
      clearTimeout(clipboardWriteTimer);
      clipboardWriteTimer = null;
    }
    if (
      pendingClipboardWrite &&
      (pendingClipboardWrite.sessKey !== sessKey || pendingClipboardWrite.version !== remoteClipboardVersion)
    ) {
      pendingClipboardWrite = null;
    }
    if (clipboardWriteInFlight || pendingClipboardWrite) {
      await drainClipboardWrites();
    }
  }

  function sessionKey(sess) {
    if (!sess) return null;
    return sess.id !== undefined ? sess.id : sess;
  }

  function abortClipboardGet() {
    clipboardGetDirty = false;
    try { clipboardGetAbort?.abort(); } catch {}
  }

  function claimRemoteOwnership({ clearEchoes = false } = {}) {
    cancelPendingClipboardWrite();
    clearActiveClipboardToast(true);
    if (clearEchoes) clearPendingEchoes();
    pendingRemoteAfterPost = false;
    pendingRemoteAfterPostSessionKey = null;
    abortClipboardGet();
    snapshotLocalForRemoteOwnership(++remoteClipboardVersion);
  }

  function resetClipboardState(nextKey = null) {
    lastSessionKey = nextKey;
    remoteClipboardVersion++;
    remoteOwnsClipboard = false;
    leftSinceRemoteOwnership = false;
    cancelPendingClipboardWrite();
    clearPendingEchoes();
    inFlightPostEchoConsumed = false;
    pendingRemoteAfterPost = false;
    pendingRemoteAfterPostSessionKey = null;
    pasteHintShown = false;
    clearActiveClipboardToast();
    abortClipboardGet();
    try { clipboardPostAbort?.abort(); } catch {}
  }

  function activeSessionKey() {
    const key = sessionKey(typeof getCurrent === 'function' ? getCurrent() : null);
    if (key !== lastSessionKey) {
      resetClipboardState(key);
    }
    return key;
  }

  function resetSession() {
    resetClipboardState(null);
  }

  window.addEventListener('blur', () => {
    pasteHintShown = false;
    if (remoteOwnsClipboard) leftSinceRemoteOwnership = true;
  });
  document.addEventListener('visibilitychange', () => {
    if (document.hidden) {
      pasteHintShown = false;
      if (remoteOwnsClipboard) leftSinceRemoteOwnership = true;
    }
  });

  const textSig = (text) => `text:${text.length}:${text}`;
  const htmlSig = (html, text) => `html:${html.length}:${html}|${text.length}:${text}`;
  const filesSig = (files) => 'files:' + files.map((f) => `${f.name}:${f.size}:${f.lastModified}`).join('|');

  async function imageSig(blob, type) {
    const head = new Uint8Array(await blob.slice(0, 64).arrayBuffer());
    const tail = new Uint8Array(await blob.slice(Math.max(0, blob.size - 64)).arrayBuffer());
    let hex = '';
    for (const b of head) hex += b.toString(16).padStart(2, '0');
    hex += ':';
    for (const b of tail) hex += b.toString(16).padStart(2, '0');
    return `image:${type}:${blob.size}:${hex}`;
  }

  async function readLocalClipboard() {
    if (!navigator.clipboard) return null;
    try {
      if (navigator.clipboard.read) {
        const items = await navigator.clipboard.read();
        for (const item of items) {
          const imgType =
            item.types.find((type) => type === 'image/png') ||
            item.types.find((type) => type === 'image/jpeg') ||
            item.types.find((type) => type.startsWith('image/'));
          if (imgType) {
            const blob = await item.getType(imgType);
            const ext = mimeToExt(imgType);
            const file = new File([blob], `clipboard-${Date.now()}.${ext}`, { type: imgType });
            return { kind: 'files', files: [file], sig: await imageSig(blob, imgType) };
          }
        }
        for (const item of items) {
          if (item.types.includes('text/html')) {
            const html = await (await item.getType('text/html')).text();
            let text = '';
            if (item.types.includes('text/plain')) {
              text = await (await item.getType('text/plain')).text();
            } else if (navigator.clipboard.readText) {
              try { text = await navigator.clipboard.readText(); } catch {}
            }
            if (html && (hasHtmlMedia(html) || !text)) {
              return { kind: 'html', html, text, sig: htmlSig(html, text) };
            }
          }
        }
      }
      const text = await navigator.clipboard.readText();
      if (text) return { kind: 'text', text, sig: textSig(text) };
      return { kind: 'empty', sig: '' };
    } catch {
      return null;
    }
  }

  async function fetchClipboardJson(method = 'GET', body, { signal, timeoutMs = 0 } = {}) {
    const { controller, isTimedOut, cleanup } = linkAbort(signal, timeoutMs);
    const makeAbortErr = () => (isTimedOut()
      ? Object.assign(new Error(t('transfer.networkError')), { timedOut: true })
      : Object.assign(new Error(t('transfer.cancelled')), { name: 'AbortError', aborted: true }));
    if (controller.signal.aborted) {
      cleanup();
      throw makeAbortErr();
    }
    let onAbort;
    const abortPromise = new Promise((_, reject) => {
      onAbort = () => reject(makeAbortErr());
      controller.signal.addEventListener('abort', onAbort, { once: true });
    });
    try {
      return await Promise.race([
        api('/api/clipboard', method, body, { signal: controller.signal }),
        abortPromise,
      ]);
    } catch (err) {
      if (isTimedOut() && !err?.timedOut) throw makeAbortErr();
      throw err;
    } finally {
      controller.signal.removeEventListener('abort', onAbort);
      cleanup();
    }
  }

  async function commitDroppedFiles(files, autoPaste, stageInteractionSeq) {
    const payload = { files };
    const commitSess = activeSessionKey();
    const sameSession = Boolean(
      commitSess && autoPaste?.sessionKey && commitSess === autoPaste.sessionKey,
    );
    const interacted = Boolean(
      autoPaste && stageInteractionSeq !== autoPaste.interactionSeq,
    );
    const windowTrack = autoPaste?.windowTrack || null;
    if (autoPaste && sameSession && (!interacted || windowTrack)) {
      payload.paste = true;
      payload.x = autoPaste.x;
      payload.y = autoPaste.y;
      if (autoPaste.display) payload.display = autoPaste.display;
      if (windowTrack) {
        payload.windowId = windowTrack.windowId;
        payload.relX = windowTrack.relX;
        payload.relY = windowTrack.relY;
        payload.winW = windowTrack.winW;
        payload.winH = windowTrack.winH;
        payload.interacted = interacted;
      }
    }
    const commitVersion = ++remoteClipboardVersion;
    cancelPendingClipboardWrite();
    pendingRemoteAfterPost = false;
    pendingRemoteAfterPostSessionKey = null;
    abortClipboardGet();
    const commitRes = await api('/api/clipboard', 'POST', payload);
    if (commitSess && activeSessionKey() === commitSess && commitVersion === remoteClipboardVersion) {
      remoteOwnsClipboard = false;
      leftSinceRemoteOwnership = false;
    }
    return Boolean(commitRes?.pasted || commitRes?.dropped || commitRes?.pending);
  }

  async function syncClipboardBeforePaste(pastedPayload, { force = false, signal, keepAlive } = {}) {
    const sessKey = activeSessionKey();
    if (!sessKey || signal?.aborted) return false;
    if (typeof pastedPayload?.then === 'function') {
      pastedPayload = await pastedPayload;
      if (signal?.aborted || activeSessionKey() !== sessKey) return false;
      if (pastedPayload?.cancelled) return false;
    }
    await localSnapshot;
    if (signal?.aborted || activeSessionKey() !== sessKey) return false;
    if (!force && remoteOwnsClipboard && !leftSinceRemoteOwnership) {
      await flushPendingClipboardWrite(sessKey);
      if (signal?.aborted || activeSessionKey() !== sessKey) return false;
      return true;
    }
    cancelPendingClipboardWrite();
    let local;
    if (pastedPayload !== undefined) {
      if (pastedPayload?.kind === 'files' && pastedPayload.files?.length > 0) {
        const { files } = pastedPayload;
        const sig =
          files.length === 1 && files[0].type?.startsWith('image/')
            ? await imageSig(files[0], files[0].type)
            : filesSig(files);
        local = { kind: 'files', files, sig };
      } else if (pastedPayload?.kind === 'html' && pastedPayload.html) {
        const text = pastedPayload.text || '';
        local = { kind: 'html', html: pastedPayload.html, text, sig: htmlSig(pastedPayload.html, text) };
      } else if (pastedPayload?.kind === 'text' && pastedPayload.text) {
        local = { kind: 'text', text: pastedPayload.text, sig: textSig(pastedPayload.text) };
      } else {
        local = { kind: 'empty', sig: '' };
      }
    } else {
      local = await readLocalClipboard();
    }
    if (signal?.aborted || activeSessionKey() !== sessKey) return false;
    if (local === null) {
      if (!pasteHintShown && showClipboardSurface) {
        pasteHintShown = true;
        clipboardToastActive = true;
        const label = t('transfer.pasteTo', { name: getHostName() });
        showTransferToast(label, {
          actionLabel: t('transfer.paste'),
          onAction: () => {
            if (activeSessionKey() !== sessKey) {
              clearActiveClipboardToast();
              return;
            }
            clipboardToastActive = true;
            showClipboardSurface({
              mode: 'paste',
              label,
              placeholder: t('transfer.paste'),
              onPaste: async (dt) => {
                clipboardToastActive = false;
                hideTransferToast();
                restoreStageFocus?.();
                if (activeSessionKey() !== sessKey) return;
                const payload = extractClipboardData(dt);
                if (payload.kind === 'empty') return;
                const ok = await syncClipboardBeforePaste(payload, { force: true });
                if (ok && activeSessionKey() === sessKey) {
                  showTransferToast(t('transfer.copiedToClipboard'), { autoHideMs: 2500 });
                }
              },
              onClose: () => {
                clipboardToastActive = false;
                restoreStageFocus?.();
              },
            });
          },
          autoHideMs: 8000,
        });
      }
      return true;
    }
    if (local.kind === 'empty') return true;
    if (!force && remoteOwnsClipboard && !leftSinceRemoteOwnership) return true;
    if (!force && lastLocalSig !== null && local.sig === lastLocalSig) return true;

    const runPost = async () => {
      if (signal?.aborted || activeSessionKey() !== sessKey) return false;
      await localSnapshot;
      if (clipboardWriteInFlight) {
        try { await clipboardWriteInFlight; } catch {}
      }
      if (signal?.aborted || activeSessionKey() !== sessKey) return false;
      if (!force && remoteOwnsClipboard && !leftSinceRemoteOwnership) return true;
      if (!force && lastLocalSig !== null && local.sig === lastLocalSig) return true;

      const postVersion = ++remoteClipboardVersion;
      cancelPendingClipboardWrite();
      pendingRemoteAfterPost = false;
      pendingRemoteAfterPostSessionKey = null;
      abortClipboardGet();
      const postLink = linkAbort(signal);
      const postCtrl = postLink.controller;
      clipboardPostAbort = postCtrl;
      inFlightPostSig = local.sig;
      inFlightPostEchoConsumed = false;
      clipboardPostSessionKey = sessKey;
      clipboardPostInFlight++;
      try {
        if (local.kind === 'files') {
          await uploadPastedFiles(local.files, { signal: postCtrl.signal, timeoutMs: PASTE_UPLOAD_STALL_TIMEOUT_MS, keepAlive });
        } else if (local.kind === 'html') {
          await fetchClipboardJson('POST', { html: local.html, text: local.text }, { signal: postCtrl.signal, timeoutMs: CLIPBOARD_POST_TIMEOUT_MS });
        } else if (local.kind === 'text') {
          await fetchClipboardJson('POST', { text: local.text }, { signal: postCtrl.signal, timeoutMs: CLIPBOARD_POST_TIMEOUT_MS });
        }
        if (signal?.aborted || postCtrl.signal.aborted || activeSessionKey() !== sessKey) return false;
        if (postVersion === remoteClipboardVersion) {
          remoteOwnsClipboard = false;
          leftSinceRemoteOwnership = false;
          lastLocalSig = local.sig;
          if (!inFlightPostEchoConsumed) expectPostEcho(local.sig);
        }
        return true;
      } catch (err) {
        const silentCancel = !err?.timedOut && (err?.aborted || err?.name === 'AbortError' || signal?.aborted || postCtrl.signal.aborted);
        if (!silentCancel && activeSessionKey() === sessKey) {
          showTransferToast(err.message, { autoHideMs: 4000 });
        }
        return false;
      } finally {
        postLink.cleanup();
        if (clipboardPostAbort === postCtrl) clipboardPostAbort = null;
        if (inFlightPostSig === local.sig) {
          inFlightPostSig = null;
          inFlightPostEchoConsumed = false;
        }
        clipboardPostInFlight--;
        if (clipboardPostInFlight === 0) {
          clipboardPostSessionKey = null;
          if (pendingRemoteAfterPost) {
            const targetSess = pendingRemoteAfterPostSessionKey;
            const targetVersion = pendingRemoteAfterPostVersion;
            pendingRemoteAfterPost = false;
            pendingRemoteAfterPostSessionKey = null;
            if (targetSess && activeSessionKey() === targetSess && targetVersion === remoteClipboardVersion) {
              void scheduleClipboardGet(targetSess);
            }
          }
        }
      }
    };

    const next = clipboardPostChain.then(runPost, runPost);
    clipboardPostChain = next.then(() => {}, () => {});
    return next;
  }

  function snapshotLocalForRemoteOwnership(version) {
    remoteOwnsClipboard = true;
    leftSinceRemoteOwnership = Boolean(document.hidden || (typeof document.hasFocus === 'function' && !document.hasFocus()));
    localSnapshot = (async () => {
      const local = await readLocalClipboard();
      if (version === remoteClipboardVersion && local && local.kind !== 'empty') {
        lastLocalSig = local.sig;
      }
    })();
  }

  function scheduleRemoteClipboardWrite(text, version, sessKey) {
    cancelPendingClipboardWrite();
    const cur = activeSessionKey();
    if (!cur || (sessKey && cur !== sessKey)) return;
    if (version !== remoteClipboardVersion || typeof text !== 'string') return;
    if (isPostInFlightFor(cur)) return;
    const sig = textSig(text);
    if (consumeExpectedEcho(sig, cur)) return;
    clearPendingEchoes();
    remoteOwnsClipboard = true;
    leftSinceRemoteOwnership = Boolean(document.hidden || (typeof document.hasFocus === 'function' && !document.hasFocus()));
    pendingClipboardWrite = { text, version, sessKey: cur };
    clipboardWriteTimer = setTimeout(() => {
      clipboardWriteTimer = null;
      if (activeSessionKey() !== cur) {
        pendingClipboardWrite = null;
        return;
      }
      void drainClipboardWrites();
    }, 25);
  }

  async function applyRemoteClipboardText(text, version, sessKey, fromUserGesture = false) {
    const cur = activeSessionKey();
    if (!cur || (sessKey && cur !== sessKey)) return;
    if (version !== remoteClipboardVersion || typeof text !== 'string') return;
    if (isPostInFlightFor(cur)) return;
    const sig = textSig(text);
    const label = t('transfer.copiedOn', { name: getHostName() });
    const markCopied = () => {
      remoteOwnsClipboard = false;
      leftSinceRemoteOwnership = false;
      lastLocalSig = sig;
    };
    const openCopySurface = () => {
      if (!showClipboardSurface || !text) return;
      clipboardToastActive = true;
      showClipboardSurface({
        mode: 'copy',
        label,
        text,
        onCopied: () => {
          if (activeSessionKey() === cur && version === remoteClipboardVersion) {
            markCopied();
          }
          clipboardToastActive = false;
          hideTransferToast();
          restoreStageFocus?.();
        },
        onClose: () => {
          clipboardToastActive = false;
          restoreStageFocus?.();
        },
      });
    };
    const showCopyToast = () => {
      if (!text) return;
      clipboardToastActive = true;
      showTransferToast(label, {
        actionLabel: t('transfer.copy'),
        onAction: () => {
          if (activeSessionKey() !== cur || version !== remoteClipboardVersion) {
            clearActiveClipboardToast();
            return;
          }
          cancelPendingClipboardWrite();
          if (!navigator.clipboard?.writeText) {
            if (copyTextViaExecCommand(text)) {
              markCopied();
              clipboardToastActive = false;
              hideTransferToast();
              restoreStageFocus?.();
            } else {
              openCopySurface();
            }
            return;
          }
          pendingClipboardWrite = { text, version, sessKey: cur, fromUserGesture: true };
          void drainClipboardWrites();
        },
        autoHideMs: 8000,
      });
    };
    if (
      !navigator.clipboard?.writeText ||
      (!fromUserGesture && (document.hidden || (typeof document.hasFocus === 'function' && !document.hasFocus())))
    ) {
      snapshotLocalForRemoteOwnership(version);
      showCopyToast();
      return;
    }
    try {
      await navigator.clipboard.writeText(text);
      if (activeSessionKey() === cur && version === remoteClipboardVersion) {
        markCopied();
        if (fromUserGesture) {
          clipboardToastActive = false;
          hideTransferToast();
          restoreStageFocus?.();
        }
      }
    } catch {
      if (activeSessionKey() !== cur || version !== remoteClipboardVersion) return;
      snapshotLocalForRemoteOwnership(version);
      if (fromUserGesture) {
        openCopySurface();
      } else {
        showCopyToast();
      }
    }
  }

  function scheduleClipboardGet(sessKey) {
    const cur = sessKey || activeSessionKey();
    if (!cur) return Promise.resolve();
    if (clipboardGetInFlight) {
      clipboardGetDirty = true;
      return clipboardGetInFlight;
    }
    const run = (async () => {
      while (true) {
        if (activeSessionKey() !== cur) break;
        clipboardGetDirty = false;
        const version = remoteClipboardVersion;
        const controller = new AbortController();
        clipboardGetAbort = controller;
        let data;
        try {
          data = await fetchClipboardJson('GET', undefined, { signal: controller.signal, timeoutMs: CLIPBOARD_GET_TIMEOUT_MS });
        } catch (err) {
          if (err?.name !== 'AbortError' && activeSessionKey() === cur && version === remoteClipboardVersion) {
            showTransferToast(err.message, { autoHideMs: 4000 });
          }
          if (!clipboardGetDirty || activeSessionKey() !== cur) break;
          continue;
        } finally {
          if (clipboardGetAbort === controller) clipboardGetAbort = null;
        }
        if (activeSessionKey() !== cur) break;
        if (clipboardGetDirty) continue;
        if (version === remoteClipboardVersion && typeof data?.text === 'string') {
          scheduleRemoteClipboardWrite(data.text, version, cur);
        }
        if (!clipboardGetDirty) break;
      }
    })();
    clipboardGetInFlight = run;
    run.finally(() => {
      if (clipboardGetInFlight === run) {
        clipboardGetInFlight = null;
        if (clipboardGetDirty && activeSessionKey()) {
          void scheduleClipboardGet();
        }
      }
    });
    return run;
  }

  async function handleRemoteMessage(msg) {
    const sessKey = activeSessionKey();
    if (!sessKey) return;
    if (msg.type === 'clipboard-rich') {
      claimRemoteOwnership({ clearEchoes: true });
      return;
    }
    if (msg.type === 'clipboard-text') {
      if (isPostInFlightFor(sessKey)) {
        if (typeof msg.text !== 'string' || !consumeExpectedEcho(textSig(msg.text), sessKey)) {
          pendingRemoteAfterPost = true;
          pendingRemoteAfterPostSessionKey = sessKey;
          pendingRemoteAfterPostVersion = remoteClipboardVersion;
        }
        return;
      }
      cancelPendingClipboardWrite();
      clearActiveClipboardToast(true);
      const version = ++remoteClipboardVersion;
      if (msg.fetch === true && typeof msg.text !== 'string') {
        await scheduleClipboardGet(sessKey);
        return;
      }
      abortClipboardGet();
      scheduleRemoteClipboardWrite(msg.text, version, sessKey);
      return;
    }
    if (msg.type === 'clipboard-file') {
      claimRemoteOwnership({ clearEchoes: true });
      const rawFiles = Array.isArray(msg.files) && msg.files.length > 0 ? msg.files : [msg];
      const files = rawFiles
        .filter((f) => f && typeof f.token === 'string' && f.token && typeof f.name === 'string' && f.name)
        .slice(0, 32);
      if (!files.length) return;
      const totalSize = files.reduce((sum, f) => sum + (Number(f.size) || 0), 0);
      const label = files.length === 1
        ? t('transfer.downloadLabel', { name: files[0].name, size: formatBytes(files[0].size) })
        : `${t('transfer.download')} · ${t('transfer.fileCount', { count: files.length })} (${formatBytes(totalSize)})`;
      clipboardToastActive = true;
      showTransferToast(label, {
        actionLabel: t('transfer.download'),
        onAction: () => {
          clipboardToastActive = false;
          hideTransferToast();
          if (activeSessionKey() !== sessKey) return;
          for (const file of files) {
            const link = document.createElement('a');
            link.href = appPath('/api/files/download?token=' + encodeURIComponent(file.token));
            link.download = file.name;
            document.body.append(link);
            link.click();
            link.remove();
          }
        },
        autoHideMs: 12000,
      });
    }
  }

  function noteRemoteClipboardAction() {
    if (!activeSessionKey()) return;
    claimRemoteOwnership();
  }

  return { activeSessionKey, resetSession, commitDroppedFiles, syncClipboardBeforePaste, noteRemoteClipboardAction, handleRemoteMessage };
}
