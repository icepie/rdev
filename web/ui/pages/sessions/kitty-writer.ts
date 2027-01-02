import type { Terminal } from "../../lib/xterm-terminal";
import { payloadToDataURL } from "../../lib/terminal-images";

/* ── Kitty graphics protocol writer ──
 * Port of web/public/terminal-images.js: intercepts APC ESC_G ... ESC\
 * sequences in the output stream and renders them as <img> overlays. */

export interface KittyWriter {
  write(data: string | ArrayBuffer | Uint8Array): void;
}

export function createKittyWriter(term: Terminal): KittyWriter {
  const ESC = "\x1b";
  const START = ESC + "_G";
  const END = ESC + "\\";
  const PLACEHOLDER = 0x10eeee;
  const maxSequence = 24 * 1024 * 1024;
  const maxStorage = 64;
  const decoder = new TextDecoder();
  let pending = "";
  const chunks = new Map<string, { params: Record<string, string>; payload: string }>();
  let currentChunkKey = "_default";
  let rendered: HTMLImageElement[] = [];
  const virtualCursor = { row: 0, col: 0 };
  let activePlaceholderImage: HTMLImageElement | null = null;

  function parseParams(raw: string): Record<string, string> {
    const params: Record<string, string> = {};
    if (!raw) return params;
    raw.split(",").forEach((part) => {
      const idx = part.indexOf("=");
      if (idx <= 0) return;
      params[part.slice(0, idx)] = part.slice(idx + 1);
    });
    return params;
  }

  function getCellSize(): { width: number; height: number } {
    const core = term as unknown as {
      _core?: { _renderService?: { dimensions?: { css?: { cell?: { width: number; height: number } } } } };
    };
    const dims = core?._core?._renderService?.dimensions?.css?.cell;
    if (dims && dims.width && dims.height) return { width: dims.width, height: dims.height };
    const row = term.element?.querySelector(".xterm-rows > div");
    if (row) {
      const rect = row.getBoundingClientRect();
      const cols = Math.max(1, term.cols || 80);
      return { width: rect.width / cols, height: rect.height || 17 };
    }
    return { width: 8, height: 17 };
  }

  function ensureLayer(): HTMLElement | null {
    if (!term.element) return null;
    term.element.style.position = term.element.style.position || "relative";
    let layer = term.element.querySelector<HTMLElement>(".rdev-kitty-image-layer");
    if (layer) return layer;
    layer = document.createElement("div");
    layer.className = "rdev-kitty-image-layer";
    layer.style.cssText =
      "position:absolute;inset:0;pointer-events:none;overflow:hidden;z-index:4;";
    term.element.appendChild(layer);
    return layer;
  }

  function fitImageToPlaceholder(
    img: HTMLImageElement,
    bounds: { top: number; left: number; bottom: number; right: number },
  ) {
    const cell = getCellSize();
    img.style.left = Math.max(0, bounds.left * cell.width) + "px";
    img.style.top = Math.max(0, bounds.top * cell.height) + "px";
    img.style.width = Math.max(1, bounds.right - bounds.left + 1) * cell.width + "px";
    img.style.height = Math.max(1, bounds.bottom - bounds.top + 1) * cell.height + "px";
  }

  function notePlaceholder(row: number, col: number) {
    const img = activePlaceholderImage || rendered[rendered.length - 1];
    if (!img) return;
    const imgAny = img as HTMLImageElement & {
      _rdevPlaceholderBounds?: { top: number; left: number; bottom: number; right: number };
    };
    const bounds = imgAny._rdevPlaceholderBounds || { top: row, left: col, bottom: row, right: col };
    bounds.top = Math.min(bounds.top, row);
    bounds.left = Math.min(bounds.left, col);
    bounds.bottom = Math.max(bounds.bottom, row);
    bounds.right = Math.max(bounds.right, col);
    imgAny._rdevPlaceholderBounds = bounds;
    fitImageToPlaceholder(img, bounds);
  }

  function observeTerminalLayout(text: string) {
    let idx = 0;
    while (idx < text.length) {
      if (text.charCodeAt(idx) === 0x1b && text[idx + 1] === "[") {
        const match = /^\x1b\[([0-9;?]*)([@-~])/.exec(text.slice(idx));
        if (match) {
          const args = match[1]
            .replace(/^\?/, "")
            .split(";")
            .filter(Boolean)
            .map((value) => parseInt(value, 10));
          const cmd = match[2];
          if (cmd === "H" || cmd === "f") {
            virtualCursor.row = Math.max(0, (args[0] || 1) - 1);
            virtualCursor.col = Math.max(0, (args[1] || 1) - 1);
          } else if (cmd === "A") {
            virtualCursor.row = Math.max(0, virtualCursor.row - (args[0] || 1));
          } else if (cmd === "B") {
            virtualCursor.row += args[0] || 1;
          } else if (cmd === "C") {
            virtualCursor.col += args[0] || 1;
          } else if (cmd === "D") {
            virtualCursor.col = Math.max(0, virtualCursor.col - (args[0] || 1));
          }
          idx += match[0].length;
          continue;
        }
      }
      const code = text.codePointAt(idx)!;
      const char = String.fromCodePoint(code);
      const charLength = char.length;
      if (code === PLACEHOLDER) {
        notePlaceholder(virtualCursor.row, virtualCursor.col);
        virtualCursor.col += 1;
      } else if (char === "\r") {
        virtualCursor.col = 0;
      } else if (char === "\n") {
        virtualCursor.row += 1;
      } else if (!/\p{Mark}/u.test(char) && code >= 0x20) {
        virtualCursor.col += 1;
      }
      idx += charLength;
    }
  }

  function writePlain(text: string) {
    if (text) {
      observeTerminalLayout(text);
      term.write(text);
    }
  }

  function trimRendered() {
    while (rendered.length > maxStorage) {
      const node = rendered.shift();
      node?.parentNode?.removeChild(node);
    }
  }

  function deleteImages(params: Record<string, string>) {
    if (params.d === "A" || (!params.i && !params.I)) {
      rendered.forEach((node) => node.parentNode?.removeChild(node));
      rendered = [];
      activePlaceholderImage = null;
      chunks.clear();
      currentChunkKey = "_default";
      return;
    }
    const id = params.i || params.I;
    rendered = rendered.filter((node) => {
      if (node.dataset.rdevKittyId !== id) return true;
      if (activePlaceholderImage === node) activePlaceholderImage = null;
      node.parentNode?.removeChild(node);
      return false;
    });
    chunks.delete(id);
    if (currentChunkKey === id) currentChunkKey = "_default";
  }

  function render(params: Record<string, string>, payload: string) {
    if (!payload || params.t === "f" || params.t === "t") {
      writePlain("\r\n\x1b[33m[RDev: kitty image path mode is not supported yet]\x1b[0m\r\n");
      return;
    }
    const layer = ensureLayer();
    if (!layer) return;
    const cell = getCellSize();
    const cursorX = term.buffer?.active?.cursorX ?? virtualCursor.col ?? 0;
    const cursorY = term.buffer?.active?.cursorY ?? virtualCursor.row ?? 0;
    const img = document.createElement("img");
    if (params.i || params.I) img.dataset.rdevKittyId = params.i || params.I;
    img.decoding = "async";
    img.loading = "eager";
    img.style.cssText = "position:absolute;object-fit:contain;image-rendering:auto;";
    img.style.left = Math.max(0, cursorX * cell.width) + "px";
    img.style.top = Math.max(0, cursorY * cell.height) + "px";
    if (params.c) img.style.width = Math.max(1, parseInt(params.c, 10)) * cell.width + "px";
    else if (params.s) img.style.width = Math.max(1, parseInt(params.s, 10)) + "px";
    if (params.r) img.style.height = Math.max(1, parseInt(params.r, 10)) * cell.height + "px";
    else if (params.v) img.style.height = Math.max(1, parseInt(params.v, 10)) + "px";
    payloadToDataURL(params, payload)
      .then((src) => {
        img.src = src;
      })
      .catch((err) => {
        if (img.parentNode) img.parentNode.removeChild(img);
        writePlain(
          "\r\n\x1b[31m[RDev: kitty image decode failed: " + err.message + "]\x1b[0m\r\n",
        );
      });
    layer.appendChild(img);
    rendered.push(img);
    if (params.U === "1") activePlaceholderImage = img;
    trimRendered();
    if (params.r) writePlain("\n".repeat(Math.max(1, parseInt(params.r, 10))));
  }

  function handleSequence(body: string) {
    const sep = body.indexOf(";");
    const params = parseParams(sep >= 0 ? body.slice(0, sep) : body);
    const payload = sep >= 0 ? body.slice(sep + 1) : "";
    const key = params.i || params.I || currentChunkKey || "_default";
    if (params.a === "d") {
      deleteImages(params);
      return;
    }
    if (params.a && params.a !== "T" && params.a !== "t") return;
    if (params.m === "1") {
      const existing = chunks.get(key) || { params: {}, payload: "" };
      chunks.set(key, {
        params: { ...existing.params, ...params },
        payload: existing.payload + payload,
      });
      currentChunkKey = key;
      return;
    }
    const existing = chunks.get(key);
    const fullPayload = (existing?.payload || "") + payload;
    const fullParams = { ...(existing?.params || {}), ...params };
    chunks.delete(key);
    if (chunks.size === 0 || key === currentChunkKey) currentChunkKey = "_default";
    render(fullParams, fullPayload);
  }

  function processText(text: string) {
    pending += text;
    while (pending) {
      const start = pending.indexOf(START);
      if (start < 0) {
        const keep =
          pending.endsWith(ESC) || pending.endsWith(ESC + "_")
            ? pending.length - (pending.endsWith(ESC) ? 1 : 2)
            : pending.length;
        writePlain(pending.slice(0, keep));
        pending = pending.slice(keep);
        return;
      }
      writePlain(pending.slice(0, start));
      const sequence = pending.slice(start + START.length);
      const end = sequence.indexOf(END);
      if (end < 0) {
        pending = pending.slice(start);
        if (pending.length > maxSequence) {
          writePlain("\r\n\x1b[31m[RDev: kitty image sequence too large]\x1b[0m\r\n");
          pending = "";
        }
        return;
      }
      const body = sequence.slice(0, end);
      pending = sequence.slice(end + END.length);
      handleSequence(body);
    }
  }

  return {
    write(data) {
      if (typeof data === "string") {
        processText(data);
      } else if (ArrayBuffer.isView(data)) {
        processText(
          decoder.decode(new Uint8Array(data.buffer, data.byteOffset, data.byteLength), {
            stream: true,
          }),
        );
      } else {
        processText(decoder.decode(new Uint8Array(data), { stream: true }));
      }
    },
  };
}
