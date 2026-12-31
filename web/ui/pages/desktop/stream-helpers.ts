import type { MutableRefObject, RefObject } from "react";
import { desktopStreamRates, resolveGoDesktopCodecRequest } from "../../lib/desktop-media";
import { paintDesktopImage } from "../../lib/desktop-frame";
import type { DesktopH264Decoder } from "../../lib/desktop-h264";
import {
  adaptiveDesktopSize,
  clampInt,
  desktopFrameLine,
  desktopFrameRates,
  gpuDesktopFrameRate,
  gpuDesktopMaxVideoSize,
  type DesktopDevice,
} from "../../lib/desktop-model";
import {
  gpuPointerMessage as buildGpuPointerMessage,
  gpuVideoContentRect as computeGpuVideoContentRect,
} from "../../lib/desktop-gpu-input";
import { sendGPUDesktopMessage, type DesktopRTCConnection } from "../../lib/desktop-webrtc";
import { decodeDesktopImage, GP, type Settings } from "./settings";

export function buildDesktopOptions(params: {
  settings: Settings;
  stageEl: HTMLDivElement | null;
  device: DesktopDevice | undefined;
  forcedFormat: string | null;
}) {
  const { settings: s, stageEl, device, forcedFormat } = params;
  const manual = s.mode === "manual";
  const adaptive = adaptiveDesktopSize(
    stageEl?.getBoundingClientRect(),
    window.innerWidth,
    window.innerHeight,
    window.devicePixelRatio,
  );
  const codecReq = resolveGoDesktopCodecRequest({
    encoderBackend: s.encoderBackend,
    decoderMode: s.decoderMode,
    forcedFormat,
    videoCodecs: device?.desktop?.videoCodecs,
    hasVideoDecoder: typeof VideoDecoder === "function",
  });
  return {
    mode: s.mode,
    source: s.source,
    ...desktopStreamRates(s.fps, s.quality, false),
    width: manual ? clampInt(s.maxWidth, 0, 15360, 0) : adaptive.width,
    height: manual ? clampInt(s.maxHeight, 0, 8640, 0) : adaptive.height,
    inputBackend: s.inputBackend || "auto",
    showCursor: s.showCursor,
    format: codecReq.format,
    encoderBackend: codecReq.encoderBackend,
  };
}

export function buildDesktopQuery(
  deviceId: string,
  opts: ReturnType<typeof buildDesktopOptions>,
): string {
  const q = new URLSearchParams({
    device: deviceId,
    mode: opts.mode,
    source: opts.source,
    fps: String(opts.fps),
    quality: String(opts.quality),
    width: String(opts.width),
    height: String(opts.height),
    inputBackend: opts.inputBackend,
    showCursor: String(opts.showCursor),
    format: opts.format,
  });
  if (opts.encoderBackend) q.set("encoderBackend", opts.encoderBackend);
  return q.toString();
}

export function isAndroidGpuDevice(device: DesktopDevice | undefined): boolean {
  const desktop = device?.desktop || {};
  return desktop.platform === "android" || desktop.displayServer === "mediaprojection";
}

export function computeGpuMaxVideoSize(
  settings: Settings,
  device: DesktopDevice | undefined,
  viewer: HTMLDivElement | null,
) {
  const parsedScale = Number(settings.gpuScale);
  return gpuDesktopMaxVideoSize({
    android: isAndroidGpuDevice(device),
    scale: Number.isFinite(parsedScale) ? parsedScale : 1.5,
    ratio: Math.min(window.devicePixelRatio || 1, 3),
    viewer,
    viewportWidth: window.innerWidth,
    viewportHeight: window.innerHeight,
  });
}

export function computeGpuFrameRate(
  settings: Settings,
  device: DesktopDevice | undefined,
): number {
  return gpuDesktopFrameRate(settings.gpuFrameRate, isAndroidGpuDevice(device));
}

export function computeDesktopFrameInfo(params: {
  count: number;
  bytes: number;
  startedAt: number;
  lastFrameAt: number;
  lastStatsAtRef: MutableRefObject<number>;
  includeAge: boolean;
}): string | null {
  const now = performance.now();
  if (now - params.lastStatsAtRef.current < 500) return null;
  params.lastStatsAtRef.current = now;
  const { fps, kbps } = desktopFrameRates({
    count: params.count,
    bytes: params.bytes,
    startedAt: params.startedAt,
    now,
  });
  if (!params.includeAge) {
    return desktopFrameLine({ fps, kbps, bytes: params.bytes });
  }
  const age = params.lastFrameAt
    ? Math.max(0, (now - params.lastFrameAt) / 1000).toFixed(1)
    : "0.0";
  return desktopFrameLine({ fps, kbps, bytes: params.bytes, age });
}

export function drawLegacyDesktopFrame(
  data: ArrayBuffer,
  ctx: {
    h264Ref: MutableRefObject<DesktopH264Decoder | null>;
    h264: () => DesktopH264Decoder;
    pendingFrameRef: MutableRefObject<{
      data: ArrayBuffer;
      connection: number;
      socket: WebSocket | null;
    } | null>;
    drawingRef: MutableRefObject<boolean>;
    connSeqRef: MutableRefObject<number>;
    wsRef: MutableRefObject<WebSocket | null>;
    frameCountRef: MutableRefObject<number>;
    frameBytesRef: MutableRefObject<number>;
    statsStartedAtRef: MutableRefObject<number>;
    lastFrameAtRef: MutableRefObject<number>;
    paintImage: (image: CanvasImageSource, width: number, height: number) => void;
    updateFrameInfo: () => void;
  },
): void {
  if (ctx.h264Ref.current?.format === "h264") {
    if (ctx.h264().feed(data)) {
      ctx.frameCountRef.current++;
      ctx.frameBytesRef.current += data.byteLength || 0;
      if (!ctx.statsStartedAtRef.current) ctx.statsStartedAtRef.current = performance.now();
      ctx.lastFrameAtRef.current = performance.now();
      ctx.updateFrameInfo();
    }
    return;
  }
  ctx.pendingFrameRef.current = {
    data,
    connection: ctx.connSeqRef.current,
    socket: ctx.wsRef.current,
  };
  if (ctx.drawingRef.current) return;
  ctx.drawingRef.current = true;
  requestAnimationFrame(async () => {
    const pending = ctx.pendingFrameRef.current;
    ctx.pendingFrameRef.current = null;
    const format = ctx.h264Ref.current?.format;
    const current = () =>
      !!pending &&
      pending.connection === ctx.connSeqRef.current &&
      pending.socket === ctx.wsRef.current &&
      ctx.h264Ref.current?.format === format;
    const frame = current() ? pending?.data : null;
    try {
      if (frame) {
        const blob = new Blob([frame], { type: "image/jpeg" });
        if (await paintDesktopImage(blob, current, ctx.paintImage, decodeDesktopImage)) {
          ctx.frameCountRef.current++;
          ctx.frameBytesRef.current += frame.byteLength || 0;
          if (!ctx.statsStartedAtRef.current) ctx.statsStartedAtRef.current = performance.now();
          ctx.lastFrameAtRef.current = performance.now();
          ctx.updateFrameInfo();
        }
      }
    } catch (e) {
      console.error(e);
    }
    ctx.drawingRef.current = false;
    const next = ctx.pendingFrameRef.current as typeof pending;
    if (next && next.connection === ctx.connSeqRef.current && next.socket === ctx.wsRef.current) {
      drawLegacyDesktopFrame(next.data, ctx);
    } else {
      ctx.pendingFrameRef.current = null;
    }
  });
}

export function sendGpuMessage(params: {
  ws: WebSocket | null;
  rtc: DesktopRTCConnection | null;
  message: unknown;
  gpuSource: string;
  gpuSourceNames: string[] | null;
  gpuRTCSourceNames: string[] | null;
}): void {
  const { ws, rtc, message, gpuSource, gpuSourceNames, gpuRTCSourceNames } = params;
  let rtcSource: number | undefined;
  if (
    rtc?.dataChannel.readyState === "open" &&
    message &&
    typeof message === "object" &&
    "Config" in message
  ) {
    if (!gpuRTCSourceNames) return;
    const name = gpuSourceNames?.[Number(gpuSource)];
    const index = name ? gpuRTCSourceNames.indexOf(name) : -1;
    if (
      !name ||
      index < 0 ||
      gpuRTCSourceNames.lastIndexOf(name) !== index ||
      gpuSourceNames?.filter((value) => value === name).length !== 1
    ) {
      rtc.close();
    } else {
      rtcSource = index;
    }
  }
  sendGPUDesktopMessage(ws, rtc, message, rtcSource);
}

export function resolveGpuSourceSelection(
  list: string[],
  currentGpuSource: string,
  previousNames: string[] | null,
): string {
  const saved = localStorage.getItem(GP + "source") || currentGpuSource || "";
  const currentIdx = Number(currentGpuSource);
  const previousName =
    previousNames && Number.isInteger(currentIdx) ? previousNames[currentIdx] || "" : "";
  if (saved && String(Number(saved)) === saved && list[Number(saved)] !== undefined) {
    return saved;
  }
  if (previousName && list.includes(previousName)) {
    return String(list.indexOf(previousName));
  }
  return String(Math.max(0, list.findIndex((name) => /\(GDI\)/.test(name))));
}

export function buildDesktopGpuPointerMessage(params: {
  event: PointerEvent;
  eventType?: string;
  point?: { x: number; y: number };
  overlayRef: RefObject<HTMLDivElement | null>;
  gpuCanvasRef: RefObject<HTMLCanvasElement | null>;
  videoRef: RefObject<HTMLVideoElement | null>;
  gpuVideoMode: "mse" | "webcodecs";
  settings: Settings;
  lastPointerMap: Map<number, { x: number; y: number }>;
}) {
  const { event, eventType = event.type, point, lastPointerMap, settings } = params;
  const previous = lastPointerMap.get(event.pointerId) || {
    x: event.clientX,
    y: event.clientY,
  };
  lastPointerMap.set(event.pointerId, { x: event.clientX, y: event.clientY });
  const rect = computeGpuVideoContentRect({
    rect: params.overlayRef.current?.getBoundingClientRect() || new DOMRect(),
    videoWidth:
      params.gpuVideoMode === "webcodecs"
        ? params.gpuCanvasRef.current?.width || 0
        : params.videoRef.current?.videoWidth || 0,
    videoHeight:
      params.gpuVideoMode === "webcodecs"
        ? params.gpuCanvasRef.current?.height || 0
        : params.videoRef.current?.videoHeight || 0,
    stretch: settings.gpuStretch,
    fit: settings.fit,
  });
  return buildGpuPointerMessage(event, {
    rect,
    previous,
    minPressure: settings.gpuMinPressure,
    eventType,
    point,
  });
}
