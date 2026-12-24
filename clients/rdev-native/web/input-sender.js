const BIN_MOUSE_MOVE = 0x01;
const BIN_MOUSE_DOWN = 0x02;
const BIN_MOUSE_UP = 0x03;
const BIN_WHEEL = 0x04;
const BIN_KEY_DOWN = 0x05;
const BIN_KEY_UP = 0x06;
const BIN_TEXT = 0x07;
const BIN_MAGNIFY = 0x08;

const BIN_CURSOR_EMBEDDED = 0x10;
const BIN_CURSOR_SHAPE = 0x11;
const BIN_CLIPBOARD_TEXT = 0x12;
const BIN_CLIPBOARD_FILE = 0x13;
const BIN_SAS_RESULT = 0x14;
const BIN_CLIPBOARD_RICH = 0x15;
const BIN_HOST_UPDATE = 0x16;

const HOST_UPDATE_STATES = ['idle', 'checking', 'available', 'downloading', 'verifying', 'installing', 'error'];
const utf8Encoder = new TextEncoder();
const utf8Decoder = new TextDecoder();

export function decodeHostMessage(data) {
  let bytes;
  if (data instanceof ArrayBuffer) {
    bytes = new Uint8Array(data);
  } else if (ArrayBuffer.isView(data)) {
    bytes = new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
  } else {
    return null;
  }
  const len = bytes.byteLength;
  if (len < 1) return null;
  const view = new DataView(bytes.buffer, bytes.byteOffset, len);
  const op = bytes[0];
  if (op === BIN_CURSOR_EMBEDDED) {
    if (len < 2) return null;
    return { type: 'cursor-embedded', embedded: bytes[1] !== 0 };
  }
  if (op === BIN_CURSOR_SHAPE) {
    if (len < 2) return null;
    const slen = bytes[1];
    if (len < 2 + slen) return null;
    return { type: 'cursor-shape', cursor: utf8Decoder.decode(bytes.subarray(2, 2 + slen)) };
  }
  if (op === BIN_CLIPBOARD_TEXT) {
    if (len < 6) return null;
    const flags = bytes[1];
    const tlen = view.getUint32(2, true);
    if (flags & 1) return { type: 'clipboard-text', fetch: true };
    if (len < 6 + tlen) return null;
    return { type: 'clipboard-text', text: utf8Decoder.decode(bytes.subarray(6, 6 + tlen)) };
  }
  if (op === BIN_CLIPBOARD_FILE) {
    if (len < 3) return null;
    const count = Math.min(view.getUint16(1, true), 32);
    let off = 3;
    const files = [];
    for (let i = 0; i < count; i++) {
      if (off + 12 > len) return null;
      const sizeLo = view.getUint32(off, true);
      const sizeHi = view.getUint32(off + 4, true);
      const size = sizeHi * 0x100000000 + sizeLo;
      off += 8;
      const tokenLen = view.getUint16(off, true);
      off += 2;
      if (off + tokenLen + 2 > len) return null;
      const token = utf8Decoder.decode(bytes.subarray(off, off + tokenLen));
      off += tokenLen;
      const nameLen = view.getUint16(off, true);
      off += 2;
      if (off + nameLen > len) return null;
      const name = utf8Decoder.decode(bytes.subarray(off, off + nameLen));
      off += nameLen;
      files.push({ size, token, name });
    }
    return files.length ? { type: 'clipboard-file', files } : null;
  }
  if (op === BIN_SAS_RESULT) {
    if (len < 2) return null;
    return { type: 'sas-result', ok: bytes[1] !== 0 };
  }
  if (op === BIN_CLIPBOARD_RICH) {
    return { type: 'clipboard-rich' };
  }
  if (op === BIN_HOST_UPDATE) {
    if (len < 9) return null;
    const state = HOST_UPDATE_STATES[bytes[1]];
    if (!state) return null;
    const progressPct = bytes[2];
    if (progressPct > 100 && progressPct !== 255) return null;
    let off = 3;
    const availLen = view.getUint16(off, true);
    off += 2;
    if (off + availLen + 2 > len) return null;
    const available = utf8Decoder.decode(bytes.subarray(off, off + availLen));
    off += availLen;
    const errLen = view.getUint16(off, true);
    off += 2;
    if (off + errLen + 2 > len) return null;
    const error = utf8Decoder.decode(bytes.subarray(off, off + errLen));
    off += errLen;
    const notesLen = view.getUint16(off, true);
    off += 2;
    if (off + notesLen > len) return null;
    const notes = utf8Decoder.decode(bytes.subarray(off, off + notesLen));
    return {
      type: 'host-update-state',
      update: {
        state,
        ...(progressPct <= 100 ? { progress: progressPct / 100 } : {}),
        ...(available ? { available } : {}),
        ...(error ? { error } : {}),
        ...(notes ? { notes } : {}),
      },
    };
  }
  return null;
}
const textEncoder = new TextEncoder();
const toU16 = (n) => Math.round(Math.max(0, Math.min(1, n)) * 65535);

let activeSender = null;
let onReliableChannelClose = null;

export function setReliableChannelCloseHandler(handler) {
  onReliableChannelClose = handler;
}

export function clearPendingWheel() {
  activeSender?.clearPendingWheel?.();
}

export function inputSender(channel, mouseChannel) {
  let pendingMove = null;
  let pendingWheel = null;
  let pointerSeq = 0;
  let lastMoveTime = -Infinity;
  let lastDragMoveTime = -Infinity;
  let lastDragArrivalTime = -Infinity;
  let dragArrivalEmaMs = 12.0;
  let lastSendStart = 0;
  let lastRelSendStart = 0;
  let drainEmaMs = 0;
  let relDrainEmaMs = 0;
  let lastSentX = -1;
  let lastSentY = -1;
  let lastSentMods = -1;
  let lastSentOnReliable = false;
  let unreliableSinceBarrier = false;
  let lastHoverEvent = null;
  let movePaceTimer = 0;
  let wheelPaceTimer = 0;
  let settleMove = null;
  let settleStage = 0;
  let settleTimer = 0;
  let settleDueAt = 0;
  let settleNeedsFlush = false;
  let settleSchedule = null;
  const MOVE_BASE_INTERVAL_MS = 1.95;
  const MOVE_MAX_INTERVAL_MS = 8.0;
  const DRAG_STORM_INTERVAL_MS = 14.0;
  const DRAG_MAX_INTERVAL_MS = 32.0;
  const JUMP_BYPASS_U16 = 1000;
  const SETTLE_JUMP_IDLE_MS = 35;
  const WHEEL_MIN_INTERVAL_MS = 8;
  const UNREL_SETTLE_NORMAL_MS = [22, 48, 100, 185];
  const UNREL_SETTLE_JUMP_MS = [4, 12, 28, 70, 160];
  const moveBuf = new ArrayBuffer(10);
  const moveView = new DataView(moveBuf);
  const buttonBuf = new ArrayBuffer(11);
  const buttonView = new DataView(buttonBuf);
  const wheelBuf = new ArrayBuffer(15);
  const wheelView = new DataView(wheelBuf);
  const keyBuf = new ArrayBuffer(260);
  const keyBytes = new Uint8Array(keyBuf);
  const moveChannel = (event) => (!event.buttons && mouseChannel?.readyState === 'open' ? mouseChannel : channel);
  const nextPointerSeq = () => {
    pointerSeq = (pointerSeq + 1) >>> 0;
    if (pointerSeq === 0) pointerSeq = 1;
    return pointerSeq;
  };
  function cancelSettle() {
    if (settleMove && !lastSentOnReliable) {
      lastSentX = -1;
      lastSentY = -1;
    }
    if (settleTimer) {
      clearTimeout(settleTimer);
      settleTimer = 0;
    }
    settleMove = null;
    settleStage = 0;
    settleNeedsFlush = false;
    settleSchedule = null;
  }
  function scheduleSettle(delayMs) {
    if (settleTimer) clearTimeout(settleTimer);
    settleDueAt = performance.now() + delayMs;
    settleTimer = setTimeout(onSettleTimer, delayMs);
  }
  function flushDeferredSettle() {
    if (!settleNeedsFlush || !settleMove || pendingMove) return;
    if (
      mouseChannel?.readyState === 'open' &&
      (mouseChannel.bufferedAmount || 0) === 0 &&
      (channel.bufferedAmount || 0) === 0
    ) {
      settleNeedsFlush = false;
      sendMoveRaw(mouseChannel, settleMove);
    }
  }
  function onSettleTimer() {
    settleTimer = 0;
    if (!settleMove || !settleSchedule || pendingMove) return;
    if (mouseChannel?.readyState !== 'open') {
      cancelSettle();
      return;
    }
    const now = performance.now();
    const wait = settleDueAt - now;
    if (wait > 0.5) {
      settleTimer = setTimeout(onSettleTimer, wait);
      return;
    }
    if (settleStage < settleSchedule.length) {
      if ((mouseChannel.bufferedAmount || 0) === 0 && (channel.bufferedAmount || 0) === 0) {
        settleNeedsFlush = false;
        sendMoveRaw(mouseChannel, settleMove);
      } else {
        settleNeedsFlush = true;
      }
      settleStage++;
      if (settleStage < settleSchedule.length) {
        scheduleSettle(Math.max(1, lastMoveTime + settleSchedule[settleStage] - now));
      } else {
        settleMove = null;
        settleStage = 0;
        settleSchedule = null;
      }
      return;
    }
    cancelSettle();
  }
  function sendMoveRaw(target, event) {
    const ux = toU16(event.x);
    const uy = toU16(event.y);
    const mods = (event.modifiers || 0) & 0xff;
    moveView.setUint8(0, BIN_MOUSE_MOVE);
    moveView.setUint8(1, mods);
    moveView.setUint16(2, ux, true);
    moveView.setUint16(4, uy, true);
    moveView.setUint32(6, nextPointerSeq(), true);
    if (target.bufferedAmount === 0) {
      if (target === mouseChannel) lastSendStart = performance.now();
      else lastRelSendStart = performance.now();
    }
    target.send(moveBuf);
    lastSentX = ux;
    lastSentY = uy;
    lastSentMods = mods;
    lastSentOnReliable = target === channel;
    if (target === mouseChannel) {
      unreliableSinceBarrier = true;
      lastHoverEvent = event;
    } else {
      unreliableSinceBarrier = false;
    }
  }
  function sendMove(target, event) {
    const ux = toU16(event.x);
    const uy = toU16(event.y);
    const mods = (event.modifiers || 0) & 0xff;
    const isReliable = target === channel;
    const atEdge = ux === 0 || ux === 65535 || uy === 0 || uy === 65535;
    if (!atEdge && ux === lastSentX && uy === lastSentY && mods === lastSentMods && (!isReliable || lastSentOnReliable)) return;
    const hadPrevPos = lastSentX >= 0;
    const jumped = target === mouseChannel && isLargeJump(event);
    sendMoveRaw(target, event);
    const now = performance.now();
    if (target === mouseChannel) {
      const idleJump = jumped && (!hadPrevPos || now - lastMoveTime >= SETTLE_JUMP_IDLE_MS);
      lastMoveTime = now;
      settleMove = event;
      settleStage = 0;
      settleSchedule = idleJump ? UNREL_SETTLE_JUMP_MS : UNREL_SETTLE_NORMAL_MS;
      settleDueAt = now + settleSchedule[0];
      if (!settleTimer) {
        settleTimer = setTimeout(onSettleTimer, settleSchedule[0]);
      }
    } else {
      lastDragMoveTime = now;
      cancelSettle();
    }
  }
  function sendButton(event) {
    const ux = toU16(event.x);
    const uy = toU16(event.y);
    const mods = (event.modifiers || 0) & 0xff;
    buttonView.setUint8(0, event.action === 'down' ? BIN_MOUSE_DOWN : BIN_MOUSE_UP);
    buttonView.setUint8(1, mods);
    buttonView.setUint8(2, (event.button || 0) & 0xff);
    buttonView.setUint16(3, ux, true);
    buttonView.setUint16(5, uy, true);
    buttonView.setUint32(7, nextPointerSeq(), true);
    channel.send(buttonBuf);
    lastSentX = ux;
    lastSentY = uy;
    lastSentMods = mods;
    lastSentOnReliable = true;
    unreliableSinceBarrier = false;
  }
  function sendWheel(event) {
    const hasCoords = Number.isFinite(event.x) && Number.isFinite(event.y);
    const flags = (event.pixel === false ? 0 : 1) | (hasCoords ? 2 : 0);
    wheelView.setUint8(0, BIN_WHEEL);
    wheelView.setUint8(1, (event.modifiers || 0) & 0xff);
    wheelView.setUint8(2, flags);
    wheelView.setUint16(3, hasCoords ? toU16(event.x) : 0, true);
    wheelView.setUint16(5, hasCoords ? toU16(event.y) : 0, true);
    wheelView.setFloat32(7, event.dx || 0, true);
    wheelView.setFloat32(11, event.dy || 0, true);
    channel.send(wheelBuf);
    if (hasCoords) {
      lastSentX = -1;
      lastSentY = -1;
      lastSentOnReliable = false;
    }
  }
  function sendKey(event) {
    const { written } = textEncoder.encodeInto(event.code, keyBytes.subarray(4, 259));
    if (written === 0) return;
    keyBytes[0] = event.action === 'down' ? BIN_KEY_DOWN : BIN_KEY_UP;
    keyBytes[1] = (event.modifiers || 0) & 0xff;
    keyBytes[2] = event.repeat ? 1 : 0;
    keyBytes[3] = written;
    channel.send(keyBytes.subarray(0, 4 + written));
  }
  channel.bufferedAmountLowThreshold = 0;
  if (mouseChannel) mouseChannel.bufferedAmountLowThreshold = 0;
  function canSendMove(target) {
    if (target.readyState !== 'open') return false;
    if (target === mouseChannel) {
      return (target.bufferedAmount || 0) === 0 && (channel.bufferedAmount || 0) === 0;
    }
    return (target.bufferedAmount || 0) === 0;
  }
  function moveIntervalMs(isReliable) {
    if (isReliable) {
      const drain = Math.max(drainEmaMs, relDrainEmaMs);
      const bp = drain <= 0.6 ? MOVE_BASE_INTERVAL_MS : Math.min(DRAG_MAX_INTERVAL_MS, Math.max(MOVE_BASE_INTERVAL_MS, drain * 5.0));
      if (dragArrivalEmaMs >= 5.5) return bp;
      const stormT = Math.min(1, (5.5 - dragArrivalEmaMs) / 1.5);
      const storm = MOVE_BASE_INTERVAL_MS + stormT * (DRAG_STORM_INTERVAL_MS - MOVE_BASE_INTERVAL_MS);
      return Math.max(bp, storm);
    }
    if (drainEmaMs <= 0.6) return MOVE_BASE_INTERVAL_MS;
    return Math.min(MOVE_MAX_INTERVAL_MS, Math.max(MOVE_BASE_INTERVAL_MS, drainEmaMs * 2.2));
  }
  function isLargeJump(event) {
    if (lastSentX < 0) return true;
    const dx = toU16(event.x) - lastSentX;
    const dy = toU16(event.y) - lastSentY;
    return dx * dx + dy * dy >= JUMP_BYPASS_U16 * JUMP_BYPASS_U16;
  }
  function flushMove(force = false) {
    if (!pendingMove) return;
    const target = moveChannel(pendingMove);
    if (target.readyState !== 'open') return;
    if (!force && !canSendMove(target)) return;
    const isReliable = target !== mouseChannel;
    const now = performance.now();
    const elapsed = now - (isReliable ? lastDragMoveTime : lastMoveTime);
    const interval = moveIntervalMs(isReliable);
    if (!force && elapsed + 0.05 < interval && (isReliable || !isLargeJump(pendingMove))) {
      if (!movePaceTimer) {
        movePaceTimer = setTimeout(() => {
          movePaceTimer = 0;
          flushMove();
        }, Math.max(0.5, interval - elapsed));
      }
      return;
    }
    if (movePaceTimer) {
      clearTimeout(movePaceTimer);
      movePaceTimer = 0;
    }
    const ev = pendingMove;
    pendingMove = null;
    sendMove(target, ev);
  }
  function flushWheel(force = false) {
    if (!pendingWheel || channel.readyState !== 'open') return;
    if (!force && (channel.bufferedAmount || 0) > 0) return;
    if (wheelPaceTimer) {
      clearTimeout(wheelPaceTimer);
      wheelPaceTimer = 0;
    }
    const ev = pendingWheel;
    pendingWheel = null;
    sendWheel(ev);
  }
  channel.onbufferedamountlow = () => {
    if (lastRelSendStart > 0) {
      const dt = Math.min(32, Math.max(0, performance.now() - lastRelSendStart));
      const alpha = dt < relDrainEmaMs ? 0.5 : 0.2;
      relDrainEmaMs = relDrainEmaMs * (1 - alpha) + dt * alpha;
      lastRelSendStart = 0;
    }
    if (channel.readyState === 'open') {
      flushWheel();
      flushMove();
      flushDeferredSettle();
    }
  };
  if (typeof channel.addEventListener === 'function') {
    channel.addEventListener('close', () => {
      lastRelSendStart = 0;
      cancelPending();
      if (activeSender === sender) {
        activeSender = null;
        onReliableChannelClose?.();
      }
    });
  }
  if (mouseChannel) {
    const onMouseClose = () => {
      cancelSettle();
      lastSendStart = 0;
      if (pendingMove && channel.readyState === 'open') {
        flushMove();
      } else {
        clearMovePending();
      }
    };
    if (typeof mouseChannel.addEventListener === 'function') {
      mouseChannel.addEventListener('close', onMouseClose);
    } else {
      mouseChannel.onclose = onMouseClose;
    }
    mouseChannel.onbufferedamountlow = () => {
      if (lastSendStart > 0) {
        const dt = Math.min(8, Math.max(0, performance.now() - lastSendStart));
        const alpha = dt < drainEmaMs ? 0.5 : 0.2;
        drainEmaMs = drainEmaMs * (1 - alpha) + dt * alpha;
        lastSendStart = 0;
      }
      if (mouseChannel.readyState === 'open') {
        flushMove();
        flushDeferredSettle();
      }
    };
  }
  function clearMovePending() {
    pendingMove = null;
    if (movePaceTimer) {
      clearTimeout(movePaceTimer);
      movePaceTimer = 0;
    }
  }
  function flushOrClearMove() {
    cancelSettle();
    if (pendingMove?.buttons) {
      flushMove(true);
    } else {
      clearMovePending();
    }
  }
  function flushMoveReliable() {
    cancelSettle();
    if (pendingMove) {
      const ev = pendingMove;
      clearMovePending();
      if (channel.readyState === 'open') {
        sendMove(channel, ev);
      }
      return;
    }
    clearMovePending();
    if (unreliableSinceBarrier && lastHoverEvent && channel.readyState === 'open') {
      sendMoveRaw(channel, lastHoverEvent);
    }
  }
  function cancelPending() {
    clearMovePending();
    pendingWheel = null;
    if (wheelPaceTimer) {
      clearTimeout(wheelPaceTimer);
      wheelPaceTimer = 0;
    }
    cancelSettle();
  }
  const sender = (event) => {
    if (channel.readyState === 'open') activeSender = sender;
    if (event.type === 'pointer' && event.action === 'move') {
      const target = moveChannel(event);
      if (target.readyState !== 'open') return false;
      if (pendingWheel) flushWheel(true);
      if (event.buttons) {
        const now = performance.now();
        if (lastDragArrivalTime > -Infinity) {
          const dt = Math.min(50, Math.max(0, now - lastDragArrivalTime));
          const alpha = dt < dragArrivalEmaMs ? 0.5 : 0.25;
          dragArrivalEmaMs = dragArrivalEmaMs * (1 - alpha) + dt * alpha;
        }
        lastDragArrivalTime = now;
      }
      if (pendingMove && pendingMove.buttons && (pendingMove.buttons !== event.buttons || pendingMove.modifiers !== event.modifiers)) {
        flushMove(true);
      }
      pendingMove = event;
      flushMove();
      return true;
    }
    if (channel.readyState !== 'open') return false;
    if (event.type === 'wheel') {
      flushMoveReliable();
      if (
        pendingWheel &&
        pendingWheel.modifiers === event.modifiers &&
        (pendingWheel.pixel !== false) === (event.pixel !== false)
      ) {
        pendingWheel = { ...event, dx: pendingWheel.dx + event.dx, dy: pendingWheel.dy + event.dy };
      } else {
        flushWheel(true);
        pendingWheel = event;
      }
      if ((channel.bufferedAmount || 0) === 0) {
        flushWheel();
      } else if (!wheelPaceTimer) {
        wheelPaceTimer = setTimeout(() => {
          wheelPaceTimer = 0;
          flushWheel();
        }, WHEEL_MIN_INTERVAL_MS);
      }
    } else if (event.type === 'pointer' && (event.action === 'down' || event.action === 'up')) {
      flushOrClearMove();
      if (event.action === 'down') {
        lastDragMoveTime = -Infinity;
        lastDragArrivalTime = -Infinity;
        dragArrivalEmaMs = 12.0;
      }
      flushWheel(true);
      sendButton(event);
    } else if (
      event.type === 'key' &&
      (event.action === 'down' || event.action === 'up') &&
      typeof event.code === 'string' &&
      event.code.length > 0 &&
      event.code.length <= 255
    ) {
      flushMoveReliable();
      flushWheel(true);
      sendKey(event);
    } else if (event.type === 'magnify') {
      flushMoveReliable();
      flushWheel(true);
      const phase = event.phase === 'begin' ? 0 : event.phase === 'change' ? 1 : 2;
      const hasPos = typeof event.x === 'number' && typeof event.y === 'number';
      const buf = new ArrayBuffer(11);
      const view = new DataView(buf);
      view.setUint8(0, BIN_MAGNIFY);
      view.setUint8(1, phase);
      view.setUint8(2, hasPos ? 1 : 0);
      view.setUint16(3, hasPos ? toU16(event.x) : 0, true);
      view.setUint16(5, hasPos ? toU16(event.y) : 0, true);
      view.setFloat32(7, Number.isFinite(event.amount) ? event.amount : 0, true);
      channel.send(buf);
    } else if (event.type === 'text' && typeof event.text === 'string' && event.text.length > 0) {
      flushMoveReliable();
      flushWheel(true);
      const encoded = utf8Encoder.encode(event.text);
      if (encoded.byteLength > 0 && encoded.byteLength <= 0xffff) {
        const buf = new ArrayBuffer(3 + encoded.byteLength);
        const view = new DataView(buf);
        view.setUint8(0, BIN_TEXT);
        view.setUint16(1, encoded.byteLength, true);
        new Uint8Array(buf, 3).set(encoded);
        channel.send(buf);
      }
    }
    return true;
  };
  sender.cancelPending = cancelPending;
  sender.clearPendingWheel = () => {
    pendingWheel = null;
    if (wheelPaceTimer) {
      clearTimeout(wheelPaceTimer);
      wheelPaceTimer = 0;
    }
  };
  activeSender = sender;
  return sender;
}
