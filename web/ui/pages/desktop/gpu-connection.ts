import type { MutableRefObject, RefObject } from "react";
import {
  attachDesktopMediaSource,
  desktopEncoderStatus,
  desktopRuntimeEncoderStatus,
} from "../../lib/desktop-media";
import {
  connectDesktopRTC,
  type DesktopRTCConnection,
} from "../../lib/desktop-webrtc";
import {
  androidVideoPacket,
  startWebCodecsVideo,
  type DesktopFrameCounters,
} from "../../lib/desktop-gpu-video";
import {
  errMessage,
  type ClipCaps,
  type ClipItem,
  type ConnMode,
  type DesktopDevice,
  type SelectOption,
  type StatusCls,
} from "../../lib/desktop-model";
import { wsURL } from "../../lib/api";
import type { Settings } from "./settings";

export interface GpuVideoContext {
  videoRef: RefObject<HTMLVideoElement | null>;
  gpuCanvasRef: RefObject<HTMLCanvasElement | null>;
  gpuMediaSourceRef: MutableRefObject<MediaSource | null>;
  gpuMediaCleanupRef: MutableRefObject<(() => void) | null>;
  gpuSourceBufferRef: MutableRefObject<SourceBuffer | null>;
  gpuQueueRef: MutableRefObject<ArrayBuffer[]>;
  gpuVideoDecoderRef: MutableRefObject<VideoDecoder | null>;
  gpuVideoModeRef: MutableRefObject<"mse" | "webcodecs">;
  gpuNeedKeyFrameRef: MutableRefObject<boolean>;
  gpuFrameCounters: DesktopFrameCounters;
  statsStartedAtRef: MutableRefObject<number>;
  attachMedia: (ms: MediaSource) => void;
  closeGPUVideo: () => void;
  setGpuDisplay: (mode: "none" | "video" | "canvas") => void;
  setGpuEmpty: (empty: { title: string; hint: string } | null) => void;
  setStatus: (text: string, cls?: StatusCls) => void;
  gpuUpdateFrameInfo: () => void;
  t: () => (k: string) => string;
}

export function trimGpuBuffer(ctx: GpuVideoContext): void {
  const sb = ctx.gpuSourceBufferRef.current;
  const ms = ctx.gpuMediaSourceRef.current;
  const video = ctx.videoRef.current;
  if (!sb || sb.updating || !ms || ms.readyState !== "open" || !video) return;
  const buffered = sb.buffered;
  if (buffered.length === 0) return;
  const start = buffered.start(0);
  const removeUntil = video.currentTime - 10;
  if (removeUntil - start > 20) {
    try {
      sb.remove(start, removeUntil);
    } catch {
      /* ignore */
    }
  }
}

export function updateGpuBuffer(ctx: GpuVideoContext): void {
  const sb = ctx.gpuSourceBufferRef.current;
  const ms = ctx.gpuMediaSourceRef.current;
  if (!sb || sb.updating || !ms || ms.readyState !== "open" || ctx.gpuQueueRef.current.length === 0) {
    return;
  }
  trimGpuBuffer(ctx);
  if (sb.updating) return;
  try {
    sb.appendBuffer(ctx.gpuQueueRef.current.shift() as ArrayBuffer);
  } catch (err) {
    ctx.gpuQueueRef.current = [];
    ctx.setStatus(errMessage(err), "err");
  }
}

export function startGpuMedia(ctx: GpuVideoContext): void {
  const win = window as unknown as { ManagedMediaSource?: typeof MediaSource };
  const MS = win.ManagedMediaSource || window.MediaSource;
  if (!MS) {
    ctx.setStatus(ctx.t()("desktop.gpu.mediaSourceUnsupported"), "err");
    return;
  }
  ctx.closeGPUVideo();
  ctx.gpuVideoModeRef.current = "mse";
  const ms = new MS();
  ctx.gpuMediaSourceRef.current = ms;
  ctx.gpuFrameCounters.count.current = 0;
  ctx.gpuFrameCounters.bytes.current = 0;
  ctx.statsStartedAtRef.current = performance.now();
  ctx.gpuFrameCounters.lastAt.current = 0;
  ctx.setGpuDisplay("video");
  ctx.attachMedia(ms);
  ctx.gpuMediaCleanupRef.current = attachDesktopMediaSource(ms, {
    current: () =>
      ctx.gpuMediaSourceRef.current === ms && ctx.gpuVideoModeRef.current === "mse",
    supported: (mime) => MS.isTypeSupported(mime),
    ready: (buffer) => {
      ctx.gpuSourceBufferRef.current = buffer;
    },
    update: () => updateGpuBuffer(ctx),
    error: (cause) => ctx.setStatus(errMessage(cause), "err"),
  });
}

export function startGpuWebCodecsVideo(
  ctx: GpuVideoContext,
  config: { codec?: string; width?: number; height?: number },
): void {
  const started = startWebCodecsVideo(config, {
    canvas: ctx.gpuCanvasRef.current,
    decoder: ctx.gpuVideoDecoderRef,
    mode: ctx.gpuVideoModeRef,
    needKeyframe: ctx.gpuNeedKeyFrameRef,
    frames: ctx.gpuFrameCounters,
    startedAt: ctx.statsStartedAtRef,
    reset: ctx.closeGPUVideo,
    showCanvas: () => ctx.setGpuDisplay("canvas"),
    onPainted: () => ctx.setGpuEmpty(null),
    onFrame: ctx.gpuUpdateFrameInfo,
    fail: (cause) => ctx.setStatus(errMessage(cause), "err"),
    onReady: () => ctx.setStatus(ctx.t()("index.desktopReady"), "ok"),
  });
  if (!started) ctx.setStatus(ctx.t()("desktop.gpu.webCodecsUnsupported"), "err");
}

export interface GpuConnectContext extends GpuVideoContext {
  wsRef: MutableRefObject<WebSocket | null>;
  rtcRef: MutableRefObject<DesktopRTCConnection | null>;
  rtcSessionRef: MutableRefObject<string>;
  rtcDispatchRef: MutableRefObject<boolean>;
  connSeqRef: MutableRefObject<number>;
  manualDisconnectRef: MutableRefObject<boolean>;
  remoteInputRef: MutableRefObject<boolean>;
  lastCloseMsgRef: MutableRefObject<string>;
  desktopReconnectDelayRef: MutableRefObject<number>;
  controlPreferenceSet: MutableRefObject<boolean>;
  settingsRef: MutableRefObject<Settings>;
  passwordRef: MutableRefObject<string>;
  gpuRTCSourceNamesRef: MutableRefObject<string[] | null>;
  gpuHeldKeysRef: MutableRefObject<Map<string, Record<string, unknown>>>;
  setConnMode: (mode: ConnMode) => void;
  setControlDisabled: (disabled: boolean) => void;
  setControlActive: (active: boolean) => void;
  setCursorHidden: (hidden: boolean) => void;
  setCanvasShown: (shown: boolean) => void;
  setGpuEncoderStatus: (status: string) => void;
  setClipboardCapabilities: (caps: ClipCaps | null) => void;
  handleRemoteClipboard: (payload: { items?: ClipItem[]; text?: string }) => void;
  failRemoteClipboard: (message: string) => void;
  stopClipboardSync: () => void;
  updateSettings: (patch: Partial<Settings>) => void;
  resetFrameStats: () => void;
  gpuSend: (message: unknown) => void;
  gpuSendConfig: () => void;
  gpuSetSources: (list: string[]) => void;
  gpuSetEncoders: (options: SelectOption[]) => void;
  gpuSetInputCapabilities: (capabilities: {
    pointerOptions?: SelectOption[];
    keyboardOptions?: SelectOption[];
    options?: SelectOption[];
  }) => void;
  gpuReleaseKeyboard: () => void;
  selectedDevice: () => DesktopDevice | undefined;
  scheduleDesktopReconnect: (dev: string, connID: number) => void;
}

export function connectGPUDesktopSession(
  ctx: GpuConnectContext,
  dev: string,
  reconnecting = false,
): void {
  const tt = ctx.t();
  ctx.setConnMode("gpu");
  ctx.remoteInputRef.current = true;
  ctx.setControlDisabled(false);
  let control = ctx.settingsRef.current.control;
  if (!ctx.controlPreferenceSet.current) {
    control = true;
    ctx.updateSettings({ control: true });
  }
  ctx.setControlActive(control);
  ctx.setCursorHidden(ctx.settingsRef.current.showCursor);
  ctx.setCanvasShown(false);
  ctx.setGpuEmpty({
    title: tt("desktop.gpu.connecting"),
    hint: tt("desktop.gpu.connectingHint"),
  });
  ctx.resetFrameStats();

  const params = new URLSearchParams();
  if (ctx.passwordRef.current) params.set("password", ctx.passwordRef.current);
  const path = `/gpu-desktop/${encodeURIComponent(dev)}/ws`;
  const ws = new WebSocket(wsURL(path + (params.toString() ? "?" + params.toString() : "")));
  ctx.wsRef.current = ws;
  const connID = reconnecting ? ctx.connSeqRef.current : ++ctx.connSeqRef.current;
  ctx.lastCloseMsgRef.current = "";
  ws.binaryType = "arraybuffer";
  ctx.setStatus(tt("common.connecting"));

  ws.onopen = async () => {
    if (connID !== ctx.connSeqRef.current || ctx.wsRef.current !== ws) return;
    ctx.desktopReconnectDelayRef.current = 1000;
    ctx.setStatus(ctx.t()("desktop.starting"));
    ctx.gpuSend("GetCapturableList");
    if (reconnecting) return;
    const rtcSession = `gpu-${connID}-${crypto.randomUUID()}`;
    ctx.rtcSessionRef.current = rtcSession;
    let rtcWasOpen = false;
    const rtc: DesktopRTCConnection | null = await connectDesktopRTC({
      device: dev,
      session: rtcSession,
      password: ctx.passwordRef.current,
      supported: ctx.selectedDevice()?.desktop?.rtc === true,
      gpuFraming: true,
      isCurrent: () =>
        connID === ctx.connSeqRef.current &&
        ctx.wsRef.current === ws &&
        ws.readyState === WebSocket.OPEN,
      onMessage: (event) => {
        if (rtc && ctx.rtcRef.current === rtc && connID === ctx.connSeqRef.current) {
          ctx.rtcDispatchRef.current = true;
          try {
            ws.onmessage?.(event);
          } finally {
            ctx.rtcDispatchRef.current = false;
          }
        }
      },
      onState: (state) => {
        if (
          !rtc ||
          ctx.rtcRef.current !== rtc ||
          connID !== ctx.connSeqRef.current ||
          ctx.wsRef.current !== ws
        ) {
          return;
        }
        if (state === "open") {
          rtcWasOpen = true;
          ctx.gpuRTCSourceNamesRef.current = null;
          ctx.gpuReleaseKeyboard();
          ctx.closeGPUVideo();
          ws.send(JSON.stringify("PauseVideo"));
          rtc.send(JSON.stringify("GetCapturableList"));
        } else if (state === "failed" || state === "closed") {
          if (ctx.rtcRef.current !== rtc) return;
          ctx.rtcRef.current = null;
          ctx.rtcSessionRef.current = "";
          ctx.gpuRTCSourceNamesRef.current = null;
          rtc.close();
          if (rtcWasOpen && !ctx.manualDisconnectRef.current && connID === ctx.connSeqRef.current) {
            ctx.closeGPUVideo();
            ctx.gpuSendConfig();
          }
        }
      },
    });
    if (connID === ctx.connSeqRef.current && ctx.wsRef.current === ws) ctx.rtcRef.current = rtc;
    else rtc?.close();
  };

  ws.onerror = () => {
    if (connID !== ctx.connSeqRef.current || ctx.wsRef.current !== ws) return;
    ctx.setStatus(ctx.t()("common.error"), "err");
  };

  ws.onclose = () => {
    if (connID !== ctx.connSeqRef.current || ctx.wsRef.current !== ws) return;
    ctx.gpuHeldKeysRef.current.clear();
    const rtc = ctx.rtcRef.current;
    ctx.rtcRef.current = null;
    ctx.rtcSessionRef.current = "";
    rtc?.close();
    ctx.wsRef.current = null;
    ctx.stopClipboardSync();
    ctx.setGpuEncoderStatus("");
    ctx.setClipboardCapabilities(null);
    ctx.setStatus(
      ctx.lastCloseMsgRef.current || ctx.t()("desktop.closed"),
      ctx.lastCloseMsgRef.current ? "err" : "warn",
    );
    ctx.scheduleDesktopReconnect(dev, connID);
  };

  ws.onmessage = (evt) => {
    if (connID !== ctx.connSeqRef.current || ctx.wsRef.current !== ws) return;
    const relayDuringRTC =
      ctx.rtcRef.current?.dataChannel.readyState === "open" && !ctx.rtcDispatchRef.current;
    if (evt.data instanceof ArrayBuffer && relayDuringRTC) return;
    if (evt.data instanceof ArrayBuffer) {
      if (
        androidVideoPacket(
          evt.data,
          ctx.gpuVideoDecoderRef.current,
          ctx.gpuNeedKeyFrameRef,
          ctx.gpuFrameCounters,
          (cause) => ctx.setStatus(errMessage(cause), "err"),
        )
      ) {
        return;
      }
      ctx.gpuFrameCounters.count.current++;
      ctx.gpuFrameCounters.bytes.current += evt.data.byteLength || 0;
      ctx.gpuFrameCounters.lastAt.current = performance.now();
      if (ctx.gpuQueueRef.current.length > 30) {
        ctx.gpuQueueRef.current.splice(0, ctx.gpuQueueRef.current.length - 30);
      }
      ctx.gpuQueueRef.current.push(evt.data);
      updateGpuBuffer(ctx);
      ctx.gpuUpdateFrameInfo();
      const video = ctx.videoRef.current;
      if (video && video.seekable.length > 0) {
        const end = video.seekable.end(video.seekable.length - 1);
        if (Number.isFinite(end)) {
          const keep = ctx.settingsRef.current.gpuLowLatency ? 0.15 : 0.75;
          if (end - video.currentTime > keep + 0.75) video.currentTime = end - keep;
        }
      }
      return;
    }
    const msg = JSON.parse(evt.data);
    if (relayDuringRTC && (msg === "NewVideo" || msg?.AndroidVideoConfig || msg?.RuntimeStatus)) {
      return;
    }
    if (
      ctx.rtcDispatchRef.current &&
      (msg?.InputCapabilities || msg?.ClipboardCapabilities || msg?.ClipboardContent)
    ) {
      return;
    }
    if (msg === "NewVideo") {
      startGpuMedia(ctx);
      ctx.setGpuEmpty(null);
    } else if (msg && msg.AndroidVideoConfig) {
      startGpuWebCodecsVideo(ctx, msg.AndroidVideoConfig);
      ctx.setGpuEncoderStatus(
        desktopEncoderStatus(
          { encoderBackend: "mediacodec-h264", ...msg.AndroidVideoConfig },
          ctx.t(),
        ),
      );
      ctx.setGpuEmpty(null);
    } else if (msg === "ConfigOk") {
      ctx.setGpuEmpty(null);
      ctx.setStatus(ctx.t()("index.desktopReady"), "ok");
    } else if (msg && msg.CapturableList) {
      if (ctx.rtcDispatchRef.current) {
        if (
          !Array.isArray(msg.CapturableList) ||
          !msg.CapturableList.every((name: unknown) => typeof name === "string")
        ) {
          ctx.rtcRef.current?.close();
          return;
        }
        ctx.gpuRTCSourceNamesRef.current = msg.CapturableList;
        ctx.gpuSendConfig();
      } else ctx.gpuSetSources(msg.CapturableList);
    } else if (msg && msg.EncoderCapabilities) {
      ctx.gpuSetEncoders(msg.EncoderCapabilities.options || []);
    } else if (msg && msg.InputCapabilities) {
      ctx.gpuSetInputCapabilities(msg.InputCapabilities);
    } else if (msg && msg.ClipboardCapabilities) {
      ctx.setClipboardCapabilities(msg.ClipboardCapabilities);
    } else if (msg && msg.ClipboardContent) {
      ctx.handleRemoteClipboard(msg.ClipboardContent);
    } else if (msg && msg.RuntimeStatus) {
      const encoder = desktopRuntimeEncoderStatus(msg.RuntimeStatus, ctx.t());
      if (encoder !== undefined) ctx.setGpuEncoderStatus(encoder);
    } else if (msg && msg.ConfigError) {
      if (ctx.rtcDispatchRef.current) {
        ctx.rtcRef.current?.close();
        return;
      }
      ctx.lastCloseMsgRef.current = msg.ConfigError;
      ctx.setStatus(msg.ConfigError, "err");
    } else if (msg && msg.Error) {
      if (String(msg.Error).startsWith("clipboard:")) {
        ctx.failRemoteClipboard(msg.Error);
      } else {
        if (ctx.rtcDispatchRef.current) {
          ctx.rtcRef.current?.close();
          return;
        }
        ctx.lastCloseMsgRef.current = msg.Error;
        ctx.setStatus(msg.Error, "err");
      }
    }
  };
}
