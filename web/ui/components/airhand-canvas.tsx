import { useEffect, useRef } from "react";
import { AudioStream } from "../lib/airhand/audio/audio-decoder";
import { AudioOutput } from "../lib/airhand/audio/audio";
import {
  AIRHAND_KIND_AUDIO,
  AIRHAND_KIND_CURSOR,
  AIRHAND_KIND_VIDEO,
  annexBToAvcc,
  buildAvcCFromAnnexB,
  encodeAirhandAck,
  extractH264CodecString,
  parseAirhandAudioHeader,
  parseAirhandCursorHeader,
  parseAirhandVideoHeader,
  airhandPacketKind,
  airhandPayload,
  supportsWebCodecs,
} from "../lib/airhand/media";

export interface AirhandStats {
  transport: "quic" | "ws" | "";
  codec: string;
  encoder: string;
  fps: number;
  bitrateKbps: number;
  rttMs: number;
  width: number;
  height: number;
}

export interface AirhandDisplayInfo {
  id: string;
  label: string;
  width: number;
  height: number;
  primary: boolean;
}

export type AirhandAudioState = "off" | "starting" | "ready" | "error";

export interface AirhandAudioStatus {
  available: boolean;
  enabled: boolean;
  state: AirhandAudioState;
  message?: string;
}

export interface AirhandCanvasProps {
  wsUrl: string;
  controlEnabled: boolean;
  fit: "fit" | "fill" | "actual";
  quality: {
    fps: number;
    bitrateKbps: number;
    maxShort?: number;
    adaptive: boolean;
    drawCursor?: boolean;
  };
  selectedDisplay?: string;
  onConnected?: () => void;
  onDisconnected?: (reason?: string) => void;
  onFallbackRequired?: (reason: string) => void;
  onDisplays?: (displays: AirhandDisplayInfo[]) => void;
  onStats?: (stats: AirhandStats) => void;
  onAudioStatus?: (status: AirhandAudioStatus) => void;
  onClipboard?: (text: string) => void;
  onReadyApi?: (api: AirhandSessionApi | null) => void;
}

export interface AirhandSessionApi {
  canvas: HTMLCanvasElement;
  requestKeyframe: () => void;
  setAudio: (enabled: boolean) => void;
  sendClipboard: (text: string) => void;
  pullClipboard: () => void;
  sendKeyCombo: (codes: string[]) => void;
  sendPointerMove: (x: number, y: number) => void;
  sendPointerButton: (button: "left" | "middle" | "right", down: boolean, x: number, y: number) => void;
  sendWheel: (dx: number, dy: number) => void;
  sendKey: (code: string, key: string, down: boolean) => void;
  sendText: (text: string) => void;
  releaseAll: () => void;
}

export function AirhandCanvas({
  wsUrl,
  controlEnabled,
  fit,
  quality,
  selectedDisplay,
  onConnected,
  onDisconnected,
  onFallbackRequired,
  onDisplays,
  onStats,
  onAudioStatus,
  onClipboard,
  onReadyApi,
}: AirhandCanvasProps) {
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const wsRef = useRef<WebSocket | null>(null);
  const controlRef = useRef(controlEnabled);
  controlRef.current = controlEnabled;
  const fitRef = useRef(fit);
  fitRef.current = fit;

  const callbacksRef = useRef({
    onConnected,
    onDisconnected,
    onFallbackRequired,
    onDisplays,
    onStats,
    onAudioStatus,
    onClipboard,
    onReadyApi,
  });
  callbacksRef.current = {
    onConnected,
    onDisconnected,
    onFallbackRequired,
    onDisplays,
    onStats,
    onAudioStatus,
    onClipboard,
    onReadyApi,
  };

  useEffect(() => {
    const ws = wsRef.current;
    if (!ws || ws.readyState !== WebSocket.OPEN) return;
    ws.send(
      JSON.stringify({
        type: "quality",
        fps: quality.fps,
        bitrateKbps: quality.bitrateKbps,
        maxShort: quality.maxShort ?? 0,
        adaptive: quality.adaptive,
        codec: "h264",
        drawCursor: Boolean(quality.drawCursor),
      }),
    );
  }, [quality.fps, quality.bitrateKbps, quality.maxShort, quality.adaptive, quality.drawCursor]);

  useEffect(() => {
    const ws = wsRef.current;
    if (!ws || ws.readyState !== WebSocket.OPEN || !selectedDisplay) return;
    ws.send(JSON.stringify({ type: "display", source: selectedDisplay }));
  }, [selectedDisplay]);

  useEffect(() => {
    if (!supportsWebCodecs()) {
      callbacksRef.current.onFallbackRequired?.(
        "Browser does not support WebCodecs hardware decoding",
      );
      return;
    }
    const canvas = canvasRef.current;
    if (!canvas) return;
    const ctx = canvas.getContext("2d", { desynchronized: true, alpha: false });
    if (!ctx) {
      callbacksRef.current.onFallbackRequired?.("Failed to initialize Airhand canvas");
      return;
    }

    let closed = false;
    let decoder: VideoDecoder | null = null;
    let configuredCodec = "";
    let useAvcc = false;
    let waitKeyframe = true;
    const cursorSlots = new Map<number, string>();
    const statsState: AirhandStats = {
      transport: "",
      codec: "h264",
      encoder: "openh264",
      fps: 0,
      bitrateKbps: quality.bitrateKbps,
      rttMs: 0,
      width: 0,
      height: 0,
    };

    const ws = new WebSocket(wsUrl);
    ws.binaryType = "arraybuffer";
    wsRef.current = ws;
    let painted = false;
    const sendJSON = (obj: unknown) => {
      if (ws.readyState === WebSocket.OPEN) {
        ws.send(JSON.stringify(obj));
      }
    };
    const retry = window.setTimeout(() => sendJSON({ type: "keyframe" }), 4000);
    const timeout = window.setTimeout(() => fail("Airhand first-frame timeout"), 12000);
    function stopWaiting() {
      window.clearTimeout(retry);
      window.clearTimeout(timeout);
    }
    function fail(reason: string) {
      if (closed) return;
      closed = true;
      stopWaiting();
      callbacksRef.current.onFallbackRequired?.(reason);
      ws.close();
    }

    let audioAvailable = false;
    let audioEnabled = false;
    let lastAudioUs = -1;
    const audioStream = new AudioStream();
    const audioOutput = new AudioOutput((port) => audioStream.setPort(port));
    const publishAudio = (state: AirhandAudioState, message?: string) => {
      callbacksRef.current.onAudioStatus?.({
        available: audioAvailable,
        enabled: audioEnabled,
        state,
        message,
      });
    };
    const setAudio = (enabled: boolean) => {
      if (enabled && (!audioAvailable || closed)) return;
      audioEnabled = enabled;
      lastAudioUs = -1;
      if (enabled) audioOutput.enable();
      else audioOutput.disable();
      sendJSON({ type: "audio", enabled });
      publishAudio(enabled ? "starting" : "off");
    };
    audioOutput.onUnsupported = () => {
      setAudio(false);
      publishAudio("error", "Browser audio worklet unsupported");
    };

    const api: AirhandSessionApi = {
      canvas,
      requestKeyframe: () => sendJSON({ type: "keyframe" }),
      setAudio,
      sendClipboard: (text: string) => sendJSON({ type: "clipboard", action: "set", text }),
      pullClipboard: () => sendJSON({ type: "clipboard", action: "get" }),
      sendKeyCombo: (codes: string[]) => {
        const events = [
          ...codes.map((code) => ({ type: "key", code, key: code, down: true })),
          ...[...codes].reverse().map((code) => ({ type: "key", code, key: code, down: false })),
        ];
        sendJSON({ type: "input", events });
      },
      sendPointerMove: (x: number, y: number) => {
        sendJSON({ type: "input", events: [{ type: "mouseMove", x, y, stream: 0 }] });
      },
      sendPointerButton: (button: "left" | "middle" | "right", down: boolean, x: number, y: number) => {
        sendJSON({
          type: "input",
          events: [
            { type: "mouseMove", x, y, stream: 0 },
            { type: "mouseButton", button, down },
          ],
        });
      },
      sendWheel: (dx: number, dy: number) => {
        sendJSON({ type: "input", events: [{ type: "wheel", dx, dy }] });
      },
      sendKey: (code: string, key: string, down: boolean) => {
        sendJSON({ type: "input", events: [{ type: "key", code, key, down }] });
      },
      sendText: (text: string) => {
        if (!text) return;
        sendJSON({ type: "input", events: [{ type: "text", text }] });
      },
      releaseAll: () => sendJSON({ type: "input", events: [{ type: "releaseAll" }] }),
    };
    callbacksRef.current.onReadyApi?.(api);

    const ensureDecoder = (
      codecStr: string,
      w: number,
      h: number,
      avcCDesc: Uint8Array | null,
    ) => {
      const key = `${codecStr}:${w}x${h}:${avcCDesc ? avcCDesc.byteLength : 0}`;
      if (decoder && decoder.state === "configured" && configuredCodec === key) {
        return;
      }
      if (decoder && decoder.state !== "closed") {
        try {
          decoder.close();
        } catch {
          /* ignore */
        }
      }
      decoder = new VideoDecoder({
        output: (frame: VideoFrame) => {
          try {
            if (canvas.width !== frame.displayWidth || canvas.height !== frame.displayHeight) {
              canvas.width = frame.displayWidth;
              canvas.height = frame.displayHeight;
              statsState.width = frame.displayWidth;
              statsState.height = frame.displayHeight;
              callbacksRef.current.onStats?.({ ...statsState });
            }
            ctx.drawImage(frame, 0, 0, canvas.width, canvas.height);
            if (!painted && !closed) {
              painted = true;
              stopWaiting();
              callbacksRef.current.onConnected?.();
            }
          } finally {
            frame.close();
          }
        },
        error: () => {
          waitKeyframe = true;
          sendJSON({ type: "keyframe" });
        },
      });
      if (avcCDesc) {
        useAvcc = true;
        decoder.configure({
          codec: codecStr,
          description: avcCDesc,
          codedWidth: w,
          codedHeight: h,
          optimizeForLatency: true,
        });
      } else {
        useAvcc = false;
        decoder.configure({
          codec: codecStr,
          codedWidth: w,
          codedHeight: h,
          optimizeForLatency: true,
          ...({ avc: { format: "annexb" } } as Record<string, unknown>),
        });
      }
      configuredCodec = key;
    };

    ws.addEventListener("open", () => {
      if (closed) return;
      sendJSON({
        type: "hello",
        codecs: ["h264"],
        quality: {
          fps: quality.fps,
          bitrateKbps: quality.bitrateKbps,
          maxShort: quality.maxShort ?? 0,
          adaptive: quality.adaptive,
          codec: "h264",
          drawCursor: Boolean(quality.drawCursor),
        },
      });
      if (selectedDisplay && selectedDisplay !== "auto") {
        sendJSON({ type: "display", source: selectedDisplay });
      }
    });

    ws.addEventListener("message", (ev) => {
      if (closed) return;
      if (typeof ev.data === "string") {
        try {
          const msg = JSON.parse(ev.data) as Record<string, unknown>;
          const mtype = String(msg.type || "");
          if (mtype === "transport") {
            statsState.transport = msg.mode === "quic" ? "quic" : "ws";
            audioAvailable = msg.audio === true;
            publishAudio("off");
            callbacksRef.current.onStats?.({ ...statsState });
          } else if (mtype === "hello") {
            if (Array.isArray(msg.displays)) {
              callbacksRef.current.onDisplays?.(msg.displays as AirhandDisplayInfo[]);
            }
            if (typeof msg.encoder === "string") {
              statsState.encoder = msg.encoder;
              callbacksRef.current.onStats?.({ ...statsState });
            }
          } else if (mtype === "stats") {
            statsState.fps = Number(msg.fps || 0);
            statsState.bitrateKbps = Number(msg.bitrateKbps || statsState.bitrateKbps);
            statsState.rttMs = Number(msg.rttMs || 0);
            if (typeof msg.codec === "string") statsState.codec = msg.codec;
            if (typeof msg.encoder === "string") statsState.encoder = msg.encoder;
            callbacksRef.current.onStats?.({ ...statsState });
          } else if (mtype === "audio" && audioEnabled) {
            const state = msg.state;
            if (state === "ready" || state === "starting" || state === "error") {
              publishAudio(state, typeof msg.message === "string" ? msg.message : undefined);
            }
          } else if (mtype === "clipboard" && typeof msg.text === "string") {
            callbacksRef.current.onClipboard?.(msg.text);
          } else if (mtype === "error" && typeof msg.message === "string") {
            fail(msg.message);
          }
        } catch {
          /* ignore */
        }
        return;
      }

      if (ev.data instanceof ArrayBuffer) {
        const pkt = new Uint8Array(ev.data);
        const dv = new DataView(ev.data);
        const kind = airhandPacketKind(dv);
        if (kind === AIRHAND_KIND_VIDEO) {
          const vh = parseAirhandVideoHeader(dv);
          if (!vh) return;
          if (ws.readyState === WebSocket.OPEN) {
            ws.send(encodeAirhandAck(vh.stream, vh.seq, vh.captureUs).buffer as ArrayBuffer);
          }
          const payload = airhandPayload(pkt, dv);
          if (payload.byteLength === 0) return;

          if (waitKeyframe && !vh.keyframe) return;
          if (vh.keyframe) {
            const parsed = buildAvcCFromAnnexB(payload);
            const codecStr = parsed ? parsed.codec : extractH264CodecString(payload);
            ensureDecoder(codecStr, vh.width, vh.height, parsed ? parsed.avcC : null);
            waitKeyframe = false;
          }
          if (!decoder || decoder.state !== "configured") return;
          if (decoder.decodeQueueSize > 8 && !vh.keyframe) return;
          try {
            const chunkData = useAvcc ? annexBToAvcc(payload) : payload;
            const chunk = new EncodedVideoChunk({
              type: vh.keyframe ? "key" : "delta",
              timestamp: vh.captureUs,
              data: chunkData,
            });
            decoder.decode(chunk);
          } catch {
            waitKeyframe = true;
            sendJSON({ type: "keyframe" });
          }
        } else if (kind === AIRHAND_KIND_AUDIO && audioEnabled) {
          const header = parseAirhandAudioHeader(dv);
          if (header && header.captureUs > lastAudioUs) {
            lastAudioUs = header.captureUs;
            audioStream.push(header.start, header.captureUs, airhandPayload(pkt, dv));
          }
        } else if (kind === AIRHAND_KIND_CURSOR) {
          const ch = parseAirhandCursorHeader(dv);
          if (!ch) return;
          if (!ch.visible) {
            canvas.style.cursor = "none";
          } else if (ch.shape) {
            const rgba = airhandPayload(pkt, dv);
            if (rgba.byteLength >= ch.shape.width * ch.shape.height * 4) {
              const curCanvas = document.createElement("canvas");
              curCanvas.width = ch.shape.width;
              curCanvas.height = ch.shape.height;
              const curCtx = curCanvas.getContext("2d");
              if (curCtx) {
                const imgData = new ImageData(
                  new Uint8ClampedArray(rgba.slice(0, ch.shape.width * ch.shape.height * 4)),
                  ch.shape.width,
                  ch.shape.height,
                );
                curCtx.putImageData(imgData, 0, 0);
                const css = `url(${curCanvas.toDataURL()}) ${ch.shape.hotX} ${ch.shape.hotY}, auto`;
                cursorSlots.set(ch.slot, css);
                canvas.style.cursor = css;
              }
            }
          } else if (ch.cached && cursorSlots.has(ch.slot)) {
            canvas.style.cursor = cursorSlots.get(ch.slot) || "default";
          } else {
            canvas.style.cursor = "default";
          }
        }
      }
    });

    ws.addEventListener("close", (ev) => {
      if (closed) return;
      stopWaiting();
      closed = true;
      callbacksRef.current.onDisconnected?.(ev.reason || undefined);
    });

    ws.addEventListener("error", () => {
      if (closed) return;
      fail("Airhand tunnel connection error");
    });

    const toNormalized = (e: MouseEvent) => {
      const rect = canvas.getBoundingClientRect();
      if (rect.width <= 0 || rect.height <= 0) return { x: 0, y: 0 };
      if (fitRef.current === "fit" && canvas.width > 0 && canvas.height > 0) {
        const scale = Math.min(rect.width / canvas.width, rect.height / canvas.height);
        const contentW = canvas.width * scale;
        const contentH = canvas.height * scale;
        const offsetX = rect.left + (rect.width - contentW) / 2;
        const offsetY = rect.top + (rect.height - contentH) / 2;
        const x = contentW > 0 ? Math.min(1, Math.max(0, (e.clientX - offsetX) / contentW)) : 0;
        const y = contentH > 0 ? Math.min(1, Math.max(0, (e.clientY - offsetY) / contentH)) : 0;
        return { x, y };
      }
      const x = Math.min(1, Math.max(0, (e.clientX - rect.left) / rect.width));
      const y = Math.min(1, Math.max(0, (e.clientY - rect.top) / rect.height));
      return { x, y };
    };

    const btnName = (b: number) => (b === 2 ? "right" : b === 1 ? "middle" : "left");

    const onMouseMove = (e: MouseEvent) => {
      if (!controlRef.current) return;
      const { x, y } = toNormalized(e);
      sendJSON({ type: "input", events: [{ type: "mouseMove", x, y, stream: 0 }] });
    };
    const onMouseDown = (e: MouseEvent) => {
      if (!controlRef.current) return;
      e.preventDefault();
      canvas.focus();
      const { x, y } = toNormalized(e);
      sendJSON({
        type: "input",
        events: [
          { type: "mouseMove", x, y, stream: 0 },
          { type: "mouseButton", button: btnName(e.button), down: true },
        ],
      });
    };
    const onMouseUp = (e: MouseEvent) => {
      if (!controlRef.current) return;
      e.preventDefault();
      sendJSON({
        type: "input",
        events: [{ type: "mouseButton", button: btnName(e.button), down: false }],
      });
    };
    const onWheel = (e: WheelEvent) => {
      if (!controlRef.current) return;
      e.preventDefault();
      sendJSON({
        type: "input",
        events: [{ type: "wheel", dx: e.deltaX, dy: e.deltaY }],
      });
    };
    const onContextMenu = (e: MouseEvent) => {
      e.preventDefault();
    };
    const onKeyDown = (e: KeyboardEvent) => {
      if (!controlRef.current) return;
      e.preventDefault();
      sendJSON({
        type: "input",
        events: [{ type: "key", code: e.code, key: e.key, down: true }],
      });
    };
    const onKeyUp = (e: KeyboardEvent) => {
      if (!controlRef.current) return;
      e.preventDefault();
      sendJSON({
        type: "input",
        events: [{ type: "key", code: e.code, key: e.key, down: false }],
      });
    };
    const onBlur = () => {
      if (!controlRef.current) return;
      sendJSON({ type: "input", events: [{ type: "releaseAll" }] });
    };

    canvas.addEventListener("mousemove", onMouseMove);
    canvas.addEventListener("mousedown", onMouseDown);
    canvas.addEventListener("mouseup", onMouseUp);
    canvas.addEventListener("wheel", onWheel, { passive: false });
    canvas.addEventListener("contextmenu", onContextMenu);
    canvas.addEventListener("keydown", onKeyDown);
    canvas.addEventListener("keyup", onKeyUp);
    window.addEventListener("blur", onBlur);

    return () => {
      closed = true;
      stopWaiting();
      audioOutput.disable();
      audioStream.setPort(null);
      callbacksRef.current.onAudioStatus?.({ available: false, enabled: false, state: "off" });
      callbacksRef.current.onReadyApi?.(null);
      canvas.removeEventListener("mousemove", onMouseMove);
      canvas.removeEventListener("mousedown", onMouseDown);
      canvas.removeEventListener("mouseup", onMouseUp);
      canvas.removeEventListener("wheel", onWheel);
      canvas.removeEventListener("contextmenu", onContextMenu);
      canvas.removeEventListener("keydown", onKeyDown);
      canvas.removeEventListener("keyup", onKeyUp);
      window.removeEventListener("blur", onBlur);
      if (wsRef.current === ws) wsRef.current = null;
      try {
        ws.close();
      } catch {
        /* ignore */
      }
      if (decoder && decoder.state !== "closed") {
        try {
          decoder.close();
        } catch {
          /* ignore */
        }
      }
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [wsUrl]);

  return (
    <canvas
      ref={canvasRef}
      tabIndex={0}
      className={
        fit === "fit"
          ? "h-full w-full object-contain outline-none select-none"
          : fit === "fill"
            ? "h-full w-full object-fill outline-none select-none"
            : "m-auto block max-w-none shrink-0 outline-none select-none"
      }
    />
  );
}
