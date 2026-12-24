import { api } from './api.js';
import { appPath } from './base.js';
import { t } from './i18n.js';
import { installInput } from './input.js';
import { $ } from './overlay.js';

// The Windows capture backend sends RDev frames. Feed the same video element
// used by the native viewer so scaling, touch input and fullscreen stay shared.
export function connectRDev({ stage, video, zoom, touchViewer, restoreStageFocus, onPicture }) {
  const canvas = document.createElement('canvas');
  const context = canvas.getContext('2d', { alpha: false });
  video.srcObject = canvas.captureStream(60);
  const connection = $('connection');
  let host, socket, decoder, timeout;
  let source = 'auto';
  let saver = false;
  let useH264 = typeof VideoDecoder === 'function';
  let copying = false;

  function send(message) {
    if (socket?.readyState !== WebSocket.OPEN) return false;
    socket.send(JSON.stringify(message));
    return true;
  }

  const input = installInput({
    stage, zoom, touchViewer, touchCursor: $('touchCursor'), softKeyboard: $('softKeyboard'),
    mode: () => 'mouse', getHost: () => host, getSwapCtrlCmd: () => false,
    send(event) {
      if (!host?.input || !connection.hidden) return false;
      const { type, action, code, modifiers, button } = event;
      const x = Math.round(event.x * (canvas.width - 1));
      const y = Math.round(event.y * (canvas.height - 1));
      if (type === 'pointer') return send({ op: 'input', inputType: 'mouse_' + action, x, y, button });
      if (type === 'wheel') return send({ op: 'input', inputType: 'wheel', x, y, deltaX: event.dx, deltaY: event.dy });
      if (type === 'key') {
        return send({
          op: 'input', inputType: 'key_' + action, code,
          shiftKey: Boolean(modifiers & 1), ctrlKey: Boolean(modifiers & 2),
          altKey: Boolean(modifiers & 4), metaKey: Boolean(modifiers & 8),
        });
      }
      if (type === 'text' && host.clipboard) {
        send({ op: 'clipboard_set', text: event.text });
        for (const inputType of ['key_down', 'key_up']) {
          send({ op: 'input', inputType, code: 'KeyV', ctrlKey: true });
        }
        return true;
      }
      return false;
    },
    onRemoteClipboardAction() {
      if (host?.clipboard) copying = send({ op: 'clipboard_get' });
    },
    async onBeforePaste(payload) {
      const data = await payload;
      if (!host?.clipboard) return true;
      const text = data?.text || await navigator.clipboard?.readText().catch(() => '');
      return !text || send({ op: 'clipboard_set', text });
    },
  });

  function stop() {
    clearTimeout(timeout);
    input.releaseAll();
    copying = false;
    if (decoder && decoder.state !== 'closed') decoder.close();
    decoder = null;
    socket?.close();
    socket = null;
  }

  function fail(message) {
    stop();
    connection.hidden = false;
    connection.classList.add('failed');
    $('connectionTitle').textContent = message || t('conn.reconnect');
    $('reconnect').hidden = false;
  }

  function connect() {
    stop();
    connection.hidden = false;
    connection.classList.remove('failed');
    $('connectionTitle').textContent = t('conn.connecting');
    $('reconnect').hidden = true;
    const url = new URL(appPath('/api/desktop'), location.href);
    url.protocol = location.protocol === 'https:' ? 'wss:' : 'ws:';
    url.search = new URLSearchParams({
      source, format: useH264 ? 'h264' : 'mjpeg', fps: saver ? 15 : 60,
      quality: saver ? 55 : 90, showCursor: true,
    });
    const ws = socket = new WebSocket(url);
    ws.binaryType = 'arraybuffer';
    let timestamp = 0;
    let frameDuration = 33333;
    let needKey = true;
    let jpeg, decoding = false;
    const fallback = () => {
      if (ws !== socket) return;
      useH264 = false;
      connect();
    };
    timeout = setTimeout(() => useH264 ? fallback() : fail(), 15000);
    ws.onclose = () => { if (socket === ws) fail(); };

    function paint(image, width, height) {
      if (ws !== socket) return;
      if (canvas.width !== width) canvas.width = width;
      if (canvas.height !== height) canvas.height = height;
      context.drawImage(image, 0, 0);
      if (!connection.hidden) {
        clearTimeout(timeout);
        connection.hidden = true;
        video.play().catch(() => {});
        stage.focus({ preventScroll: true });
        onPicture();
      }
    }

    async function paintJPEG(data) {
      jpeg = data;
      if (decoding) return;
      decoding = true;
      try {
        while (jpeg && ws === socket) {
          const blob = new Blob([jpeg], { type: 'image/jpeg' });
          jpeg = null;
          const image = await createImageBitmap(blob);
          paint(image, image.width, image.height);
          image.close();
        }
      } catch (error) {
        if (ws === socket) fail(error.message);
      } finally {
        decoding = false;
      }
    }

    ws.onmessage = ({ data }) => {
      if (ws !== socket) return;
      if (typeof data === 'string') {
        const msg = JSON.parse(data);
        if (msg.op === 'error' || msg.op === 'closed' || msg.op === 'auth') return fail(msg.message);
        if (msg.op === 'clipboard_content' && copying) {
          copying = false;
          if (msg.text) navigator.clipboard?.writeText(msg.text).catch(() => {});
        }
        if (msg.op !== 'ready' || msg.format !== 'h264') return;
        try {
          frameDuration = Math.round(1000000 / (msg.fps || 30));
          decoder = new VideoDecoder({
            output(frame) {
              try { paint(frame, frame.displayWidth, frame.displayHeight); }
              finally { frame.close(); }
            },
            error: fallback,
          });
          decoder.configure({
            codec: msg.codec, optimizeForLatency: true,
            description: Uint8Array.from(atob(msg.description), c => c.charCodeAt(0)),
          });
        } catch {
          fallback();
        }
        return;
      }
      if (!decoder) return paintJPEG(data);
      if (data.byteLength < 5) return;
      const key = Boolean(new Uint8Array(data, 0, 1)[0] & 1);
      if (decoder.decodeQueueSize > 2) needKey = true;
      if (!key && needKey) return;
      needKey = false;
      try {
        decoder.decode(new EncodedVideoChunk({
          type: key ? 'key' : 'delta', timestamp, data: new Uint8Array(data, 1),
        }));
        timestamp += frameDuration;
      } catch {
        fallback();
      }
    };
  }

  function select(button, choices, selected, choose) {
    const label = button.querySelector('.btnLabel');
    label.textContent = choices.find(item => item.id === selected).label;
    button.onclick = () => {
      const panel = $('panel');
      $('panelContent').replaceChildren(...choices.map(item => {
        const option = document.createElement('button');
        option.textContent = item.label;
        option.setAttribute('aria-pressed', String(selected === item.id));
        option.onclick = () => {
          panel.close();
          restoreStageFocus(button);
          if (selected === item.id) return;
          selected = item.id;
          label.textContent = item.label;
          choose(item.id);
          connect();
        };
        return option;
      }));
      panel.showModal();
    };
  }

  $('sound').hidden = true;
  $('reconnect').onclick = connect;
  $('dockKeyboard').onclick = () => input.openSoftKeyboard();
  $('mouseButton').onclick = () => { $('mouseDock').hidden = !$('mouseDock').hidden; };
  window.addEventListener('pagehide', stop);
  window.addEventListener('pageshow', event => { if (event.persisted) connect(); });
  api('/api/status').then(status => {
    host = status;
    useH264 = useH264 && host.videoCodecs?.includes('h264');
    const displays = [{ id: 'auto', label: t('panel.auto') }, ...(host.sources || []).filter(s => s.kind === 'screen' && s.id !== 'auto')];
    select($('displayButton'), displays, source, id => { source = id; });
    select($('qualityButton'), [
      { id: false, label: t('panel.auto') }, { id: true, label: t('panel.dataSaver') },
    ], saver, value => { saver = value; });
    connect();
  }).catch(error => fail(error.message));
  return input;
}
