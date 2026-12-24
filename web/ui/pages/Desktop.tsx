import { desktopKeyboardRelease, useDesktopReconnect, useDesktopVideoResources } from "../lib/desktop-session";
import {
  attachDesktopMediaSource,
  desktopDecoderStatus,
  desktopEncoderRecoveryFormat,
  desktopEncoderStatus,
  desktopRuntimeEncoderStatus,
  desktopStreamRates,
  goDesktopHardwareBackends,
  resolveGoDesktopCodecRequest,
} from "../lib/desktop-media";
import { connectDesktopRTC, sendGPUDesktopMessage, type DesktopRTCConnection } from "../lib/desktop-webrtc";
import { DesktopCanvasInput } from "../lib/desktop-input";
import { isImeComposing } from "../lib/keyboard";
import { useDesktopClipboard } from "../lib/desktop-clipboard";
import { paintDesktopImage } from "../lib/desktop-frame";
import { androidVideoPacket, startWebCodecsVideo, type DesktopFrameCounters } from "../lib/desktop-gpu-video";
import { attachDesktopCaptureListeners, attachDesktopStageInput } from "../lib/desktop-stage-input";
import { saveDesktopScreenshot } from "../lib/desktop-shot";
import { DesktopH264Decoder } from "../lib/desktop-h264";
import {
  adaptiveDesktopSize,
  clampInt,
  desktopFrameLine,
  desktopFrameRates,
  errMessage,
  gpuDesktopFrameRate,
  gpuDesktopMaxVideoSize,
  inputBackendLabel,
  loadDesktopSettings,
  persistDesktopSettings,
  persistGpuDesktopSettings,
  sourceLabel,
  type ClipCaps,
  type ConnMode,
  type DesktopCaps,
  type DesktopDevice,
  type DesktopSettingsBase,
  type DesktopSource,
  type InputOption,
  type SelectOption,
  type StatusCls,
} from "../lib/desktop-model";
import {
  gpuKeyMessage,
  gpuPointerMessage as buildGpuPointerMessage,
  gpuPointerTypes as readGpuPointerTypes,
  gpuVideoContentRect as computeGpuVideoContentRect,
} from "../lib/desktop-gpu-input";
import { DisclosureBody } from "../components/disclosure-body";
import { DesktopSessionBar } from "../components/desktop-session-bar";
import { DesktopFullscreenBar } from "../components/desktop-fullscreen-bar";
import {
  DesktopScaleControl,
  DesktopSvgIcon,
  type DesktopScaleMode,
} from "../components/desktop-scale-control";
import {
  AirhandCanvas,
  type AirhandAudioStatus,
  type AirhandDisplayInfo,
  type AirhandSessionApi,
  type AirhandStats,
} from "../components/airhand-canvas";
import { supportsWebCodecs } from "../lib/airhand/media";
import { Icon } from "../components/icon";
import { useEffect, useRef, useState, type ReactNode } from "react";
import { useSearchParams } from "react-router-dom";
import { SplitPageShell, MobileSidebarTrigger } from "../components/split-layout";
import { DeviceDropTarget } from "../components/device-rail";
import { useI18n } from "../lib/i18n";
import {
  apiFetch,
  apiJSON,
  authURL,
  wsURL,
  getDevicePassword,
  rememberDevicePassword,
  forgetDevicePassword,
} from "../lib/api";
import { useServerCapabilities } from "../lib/server-capabilities";
import { cn } from "../lib/utils";
import { Button } from "../components/button";
import { Input } from "../components/input";
import { Switch } from "../components/switch";
import {
  Select,
  SelectContent,
  SelectItem,
  SelectTrigger,
  SelectValue,
} from "../components/select";
import { OsIcon } from "../components/os-icon";
import { deviceOsProps } from "../components/os-icon-paths";

/* Port of web/desktop.html + web/src/desktop.ts (vanilla remote desktop page).
 * Both stream modes are preserved: the legacy JPEG/H264 canvas stream over
 * /desktop and the GPU stream (MSE or WebCodecs) over /gpu-desktop/<id>/ws,
 * including input control, clipboard sync, screenshots and VNC sync.
 * localStorage keys (rdevDesktop.* / rdevGpuDesktop.*) are unchanged. */

const P = "rdevDesktop.";
const GP = "rdevGpuDesktop.";
const EMPTY_PARAMS = new URLSearchParams();

interface Settings extends DesktopSettingsBase {
  mode: string;
  maxWidth: string;
  maxHeight: string;
  gpuAdvancedOpen: boolean;
}

function loadSettings(): Settings {
  const mode = localStorage.getItem(P + "mode");
  const rates = desktopStreamRates(localStorage.getItem(P + "fps"), localStorage.getItem(P + "quality"));
  return {
    ...loadDesktopSettings(P, GP),
    mode: mode === "auto" || mode === "manual" ? mode : "auto",
    fps: String(rates.fps),
    quality: String(rates.quality),
    maxWidth: localStorage.getItem(P + "width") ?? "0",
    maxHeight: localStorage.getItem(P + "height") ?? "0",
    gpuAdvancedOpen: localStorage.getItem(GP + "advanced") === "true",
  };
}

/* ── Page ── */

/* One desktop session = one split leaf. Only the primary (first) pane syncs
 * ?device= to the URL and reuses the persisted device selection. */
function DesktopSession({
  primary,
  deviceRequest,
  onDeviceChange,
}: {
  primary: boolean;
  onDeviceChange?: (device: string) => void;
  /* Rail click/drop requests: {id, seq} identity change → connect. */
  deviceRequest?: { id: string; seq: number };
}) {
  const { devicePasswordInputsHidden } = useServerCapabilities();
  const { t } = useI18n();
  const [urlParams, setUrlParams] = useSearchParams();
  const searchParams = primary ? urlParams : EMPTY_PARAMS;

  const [settingsOpen, setSettingsOpen] = useState(false);
  const [settingsState, setSettingsState] = useState<Settings>(loadSettings);
  const [device, setDeviceState] = useState("");
  useEffect(() => { onDeviceChange?.(device); }, [device, onDeviceChange]);
  const [password, setPassword] = useState("");
  const [devices, setDevices] = useState<DesktopDevice[]>([]);
  const [status, setStatusState] = useState<{ text: string; cls: StatusCls }>({
    text: "",
    cls: "",
  });
  const [frameInfo, setFrameInfo] = useState("");
  const [sessionInfo, setSessionInfo] = useState("");
  const [sessionReady, setSessionReady] = useState(false);
  const [gpuEncoderStatus, setGpuEncoderStatus] = useState("");
  const [clipStatus, setClipStatus] = useState("");
  const [clipCaps, setClipCapsState] = useState<ClipCaps | null>(null);
  const [isGpuDevice, setIsGpuDevice] = useState(false);
  const [isAirhandDevice, setIsAirhandDevice] = useState(false);
  const [desktopProtocol, setDesktopProtocol] = useState<"auto" | "airhand" | "gpu">(() => {
    const saved = localStorage.getItem(P + "protocol");
    return saved === "airhand" || saved === "gpu" ? saved : "auto";
  });
  const desktopProtocolRef = useRef(desktopProtocol);
  desktopProtocolRef.current = desktopProtocol;
  const [nxUrl, setNxUrl] = useState("");
  const [airhandWsUrl, setAirhandWsUrl] = useState<string | null>(null);
  const [airhandSessionKey, setAirhandSessionKey] = useState(0);
  const [airhandStats, setAirhandStats] = useState<AirhandStats | null>(null);
  const [airhandDisplays, setAirhandDisplays] = useState<AirhandDisplayInfo[]>([]);
  const [airhandDisplay, setAirhandDisplay] = useState("auto");
  const [airhandFps, setAirhandFps] = useState(60);
  const [airhandBitrateKbps, setAirhandBitrateKbps] = useState(8000);
  const [airhandAdaptive, setAirhandAdaptive] = useState(true);
  const [airhandAudio, setAirhandAudio] = useState<AirhandAudioStatus>({
    available: false,
    enabled: false,
    state: "off",
  });
  const airhandApiRef = useRef<AirhandSessionApi | null>(null);
  const [sourceOptions, setSourceOptions] = useState<DesktopSource[]>([]);
  const [inputOptions, setInputOptions] = useState<SelectOption[]>([
    { value: "auto", label: "" },
  ]);
  const [inputDisabled, setInputDisabled] = useState(true);
  const [gpuSourceNames, setGpuSourceNamesState] = useState<string[] | null>(null);
  const [gpuEncoderOptions, setGpuEncoderOptions] = useState<SelectOption[]>([
    { value: "auto", label: "" },
  ]);
  const [gpuPointerOptions, setGpuPointerOptions] = useState<SelectOption[]>([
    { value: "auto", label: "" },
  ]);
  const [gpuKeyboardOptions, setGpuKeyboardOptions] = useState<SelectOption[]>([
    { value: "auto", label: "" },
  ]);
  const [connMode, setConnModeState] = useState<ConnMode>("");
  const [canvasShown, setCanvasShown] = useState(false);
  const [gpuDisplay, setGpuDisplay] = useState<"none" | "video" | "canvas">("none");
  const [gpuEmpty, setGpuEmpty] = useState<{ title: string; hint: string } | null>(null);
  const [controlActive, setControlActive] = useState(() => loadSettings().control);
  const [cursorHidden, setCursorHidden] = useState(() => loadSettings().showCursor);
  const [controlDisabled, setControlDisabled] = useState(false);
  const [gpuScaleOut, setGpuScaleOut] = useState("auto");
  const [gpuFrameRateOut, setGpuFrameRateOut] = useState("30");

  /* ── Refs (mutable connection state, mirrors of state the logic reads) ── */

  const settingsRef = useRef(settingsState);
  const deviceRef = useRef(device);
  const passwordRef = useRef(password);
  const devicesRef = useRef(devices);
  const gpuSourceNamesRef = useRef<string[] | null>(null);
  const gpuRTCSourceNamesRef = useRef<string[] | null>(null);
  const tRef = useRef(t);
  tRef.current = t;

  const stageRef = useRef<HTMLDivElement>(null);
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const viewerRef = useRef<HTMLDivElement>(null);
  const videoRef = useRef<HTMLVideoElement>(null);
  const gpuCanvasRef = useRef<HTMLCanvasElement>(null);
  const overlayRef = useRef<HTMLDivElement>(null);

  const wsRef = useRef<WebSocket | null>(null);
  const rtcRef = useRef<DesktopRTCConnection | null>(null);
  const rtcSessionRef = useRef("");
  const rtcDispatchRef = useRef(false);
  const connSeqRef = useRef(0);
  const connModeRef = useRef<ConnMode>("");
  const manualDisconnectRef = useRef(false);
  const remoteInputRef = useRef(false);
  const lastCloseMsgRef = useRef("");
  const forcedFormatRef = useRef<string | null>(null);
  const controlPreferenceSet = useRef(localStorage.getItem(P + "control") !== null);

  const drawingRef = useRef(false);
  const pendingFrameRef = useRef<{ data: ArrayBuffer; connection: number; socket: WebSocket | null } | null>(null);
  const { reconnectTimerRef, desktopReconnectDelayRef, schedule } = useDesktopReconnect({
    manual: manualDisconnectRef, sequence: connSeqRef, mode: connModeRef, device: deviceRef,
  });
  const resizeTimerRef = useRef<number | undefined>(undefined);
  const lastAdaptiveSizeRef = useRef<{ width: number; height: number } | null>(null);

  const frameCountRef = useRef(0);
  const frameBytesRef = useRef(0);
  const statsStartedAtRef = useRef(0);
  const lastFrameAtRef = useRef(0);
  const currentSourceRef = useRef("");

  const h264Ref = useRef<DesktopH264Decoder | null>(null);
  const h264 = () => (h264Ref.current ??= new DesktopH264Decoder(paintImage, fallbackToMjpeg));
  const [desktopInput] = useState(() => new DesktopCanvasInput());

  const {
    gpuMediaSourceRef, gpuMediaCleanupRef, gpuSourceBufferRef, gpuQueueRef,
    gpuVideoDecoderRef, gpuVideoModeRef, gpuNeedKeyFrameRef, attachMedia, disposeVideo,
  } = useDesktopVideoResources(videoRef);
  const gpuLastPointerRef = useRef(new Map<number, { x: number; y: number }>());
  const gpuHeldKeysRef = useRef(new Map<string, Record<string, unknown>>());
  const gpuLastStatsAtRef = useRef(0);
  const frameStatsAtRef = useRef(0);
  const gpuComposingRef = useRef(false);
  const gpuIgnoreNextTextInputRef = useRef(false);
  /* Grouped for the shared GPU video helpers (androidVideoPacket/WebCodecs). */
  const gpuFrameCounters: DesktopFrameCounters = {
    count: frameCountRef,
    bytes: frameBytesRef,
    lastAt: lastFrameAtRef,
  };

  /* ── State helpers (keep refs in sync, synchronously) ── */

  const updateSettings = (patch: Partial<Settings>) => {
    settingsRef.current = { ...settingsRef.current, ...patch };
    setSettingsState(settingsRef.current);
  };
  const settings = settingsState;

  const setStatus = (text: string, cls: StatusCls = "") => setStatusState({ text, cls });
  const setGpuVideoError = (cause: unknown) => setStatus(errMessage(cause), "err");

  const setConnMode = (mode: ConnMode) => {
    connModeRef.current = mode;
    setConnModeState(mode);
  };

  const setGpuSourceNames = (names: string[] | null) => {
    gpuSourceNamesRef.current = names;
    setGpuSourceNamesState(names);
  };

  /* ── Persistence (unchanged localStorage contract) ── */

  const saveDesktopSettings = () => {
    const s = settingsRef.current;
    if (deviceRef.current) localStorage.setItem(P + "device", deviceRef.current);
    localStorage.setItem(P + "mode", s.mode);
    persistDesktopSettings(P, s);
    const rates = desktopStreamRates(s.fps, s.quality);
    localStorage.setItem(P + "fps", String(rates.fps));
    localStorage.setItem(P + "quality", String(rates.quality));
    localStorage.setItem(P + "width", String(clampInt(s.maxWidth, 0, 15360, 0)));
    localStorage.setItem(P + "height", String(clampInt(s.maxHeight, 0, 8640, 0)));
  };

  const saveGpuDesktopSettings = () => {
    const s = settingsRef.current;
    persistGpuDesktopSettings(GP, s);
    localStorage.setItem(GP + "advanced", String(s.gpuAdvancedOpen));
  };

  /* ── Derived device/stream parameters ── */

  const selectedDevice = (): DesktopDevice | undefined =>
    devicesRef.current.find((d) => d.id === deviceRef.current);

  const isAndroidGpuDevice = () => {
    const desktop = selectedDevice()?.desktop || {};
    return desktop.platform === "android" || desktop.displayServer === "mediaprojection";
  };

  const gpuFrameRate = () =>
    gpuDesktopFrameRate(settingsRef.current.gpuFrameRate, isAndroidGpuDevice());

  const gpuMaxVideoSize = () => {
    const parsedScale = Number(settingsRef.current.gpuScale);
    return gpuDesktopMaxVideoSize({
      android: isAndroidGpuDevice(),
      scale: Number.isFinite(parsedScale) ? parsedScale : 1.5,
      ratio: Math.min(window.devicePixelRatio || 1, 3),
      viewer: viewerRef.current,
      viewportWidth: window.innerWidth,
      viewportHeight: window.innerHeight,
    });
  };

  const updateGpuRangeLabels = () => {
    const size = gpuMaxVideoSize();
    setGpuScaleOut(size.width === 0 || size.height === 0 ? "native" : `${size.width}×${size.height}`);
    setGpuFrameRateOut(String(Math.round(gpuFrameRate())));
  };

  const gpuPointerTypes = () => readGpuPointerTypes(settingsRef.current);

  const adaptiveSize = () =>
    adaptiveDesktopSize(
      stageRef.current?.getBoundingClientRect(),
      window.innerWidth,
      window.innerHeight,
      window.devicePixelRatio,
    );

  const desktopOptions = () => {
    const s = settingsRef.current;
    const manual = s.mode === "manual";
    const adaptive = adaptiveSize();
    const videoCodecs = selectedDevice()?.desktop?.videoCodecs;
    const codecReq = resolveGoDesktopCodecRequest({
      encoderBackend: s.encoderBackend,
      decoderMode: s.decoderMode,
      forcedFormat: forcedFormatRef.current,
      videoCodecs,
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
  };

  const desktopQuery = () => {
    const opts = desktopOptions();
    const q = new URLSearchParams({
      device: deviceRef.current,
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
  };

  /* ── Option lists ── */

  const updateInputBackendOptions = (desktop: DesktopCaps) => {
    const backends: (InputOption | string)[] =
      desktop.inputOptions && desktop.inputOptions.length
        ? desktop.inputOptions
        : (desktop.inputBackends || []).map((b) => ({ id: b }));
    const saved = localStorage.getItem(P + "inputBackend") || "auto";
    const automatic = backends[0] ? inputBackendLabel(backends[0]) : "";
    const options: SelectOption[] = [
      {
        value: "auto",
        label: automatic
          ? `${tRef.current("desktop.inputAuto")} · ${automatic}`
          : tRef.current("desktop.inputAuto"),
      },
    ].concat(
      backends.map((b) => ({
        value: (typeof b === "string" ? b : b.id) || "",
        label: inputBackendLabel(b),
      })),
    );
    setInputOptions(options.filter((o) => o.value));
    setInputDisabled(backends.length === 0);
    const value = options.some((o) => o.value === saved) ? saved : "auto";
    if (value !== settingsRef.current.inputBackend) updateSettings({ inputBackend: value });
  };

  const updateSourceOptions = () => {
    const d = selectedDevice() || ({} as DesktopDevice);
    setIsGpuDevice(!!d.gpuDesktop);
    setIsAirhandDevice(!!d.airhandDesktop);
    const sources =
      d.desktop && d.desktop.sources && d.desktop.sources.length
        ? d.desktop.sources
        : [
            { id: "auto", label: tRef.current("desktop.sourceAuto"), kind: "screen" },
            { id: "screen:all", label: tRef.current("desktop.sourceAll"), kind: "screen" },
          ];
    const saved = localStorage.getItem(P + "source") || "";
    let current = settingsRef.current.source || saved || "auto";
    if (current === "virtual" || current === "screen:virtual" || current === "screen:root")
      current = "screen:all";
    if (current === "primary") current = "screen:primary";
    setSourceOptions(sources);
    updateInputBackendOptions(d.desktop || {});
    const value = sources.some((s) => s.id === current) ? current : "auto";
    if (value !== settingsRef.current.source) updateSettings({ source: value });
    saveDesktopSettings();
  };

  /* ── Frame stats ── */

  const resetFrameStats = () => {
    frameCountRef.current = 0;
    frameBytesRef.current = 0;
    statsStartedAtRef.current = 0;
    lastFrameAtRef.current = 0;
    currentSourceRef.current = "";
    setFrameInfo("");
    setSessionInfo("");
  };

  const updateFrameInfo = () => {
    const canvas = canvasRef.current;
    if (!canvas || !canvas.width || !canvas.height) return;
    const now = performance.now();
    // Frame counters advance every frame; refresh the label at most twice a
    // second so the status bar does not re-render the page per frame.
    if (now - frameStatsAtRef.current < 500) return;
    frameStatsAtRef.current = now;
    const { fps, kbps } = desktopFrameRates({
      count: frameCountRef.current,
      bytes: frameBytesRef.current,
      startedAt: statsStartedAtRef.current,
      now,
    });
    const age = lastFrameAtRef.current
      ? Math.max(0, (now - lastFrameAtRef.current) / 1000).toFixed(1)
      : "0.0";
    setFrameInfo(
      desktopFrameLine({ fps, kbps, bytes: frameBytesRef.current, age }),
    );
  };

  const gpuUpdateFrameInfo = () => {
    const now = performance.now();
    if (now - gpuLastStatsAtRef.current < 500) return;
    gpuLastStatsAtRef.current = now;
    const { fps, kbps } = desktopFrameRates({
      count: frameCountRef.current,
      bytes: frameBytesRef.current,
      startedAt: statsStartedAtRef.current,
      now,
    });
    setFrameInfo(desktopFrameLine({ fps, kbps, bytes: frameBytesRef.current }));
  };

  /* ── H264 (legacy desktop stream) ── */

  const paintImage = (image: CanvasImageSource, width: number, height: number) => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    if (canvas.width !== width || canvas.height !== height) {
      canvas.width = width;
      canvas.height = height;
    }
    setCanvasShown(true);
    canvas.getContext("2d")?.drawImage(image, 0, 0);
  };

  const fallbackToMjpeg = () => {
    if (forcedFormatRef.current === "mjpeg") return;
    forcedFormatRef.current = "mjpeg";
    pendingFrameRef.current = null;
    h264Ref.current?.close();
    const socket = wsRef.current;
    if (!socket || socket.readyState !== WebSocket.OPEN) return;
    clearTimeout(reconnectTimerRef.current);
    reconnectTimerRef.current = window.setTimeout(() => {
      if (wsRef.current === socket) connect(false);
    }, 150);
  };

  const decodeImage = (blob: Blob): Promise<HTMLImageElement> => {
    const { promise, resolve, reject } = Promise.withResolvers<HTMLImageElement>();
    const url = URL.createObjectURL(blob);
    const img = new Image();
    img.onload = () => {
      URL.revokeObjectURL(url);
      resolve(img);
    };
    img.onerror = () => {
      URL.revokeObjectURL(url);
      reject(new Error("image decode failed"));
    };
    img.src = url;
    return promise;
  };

  const drawFrame = (data: ArrayBuffer) => {
    // H.264 frames form one prediction chain. Feed every access unit in
    // arrival order; the latest-frame coalescing below is safe only for JPEG.
    if (h264Ref.current?.format === "h264") {
      if (h264().feed(data)) {
        frameCountRef.current++;
        frameBytesRef.current += data.byteLength || 0;
        if (!statsStartedAtRef.current) statsStartedAtRef.current = performance.now();
        lastFrameAtRef.current = performance.now();
        updateFrameInfo();
      }
      return;
    }
    pendingFrameRef.current = { data, connection: connSeqRef.current, socket: wsRef.current };
    if (drawingRef.current) return;
    drawingRef.current = true;
    requestAnimationFrame(async () => {
      const pending = pendingFrameRef.current;
      pendingFrameRef.current = null;
      const format = h264Ref.current?.format;
      const current = () => !!pending && pending.connection === connSeqRef.current &&
        pending.socket === wsRef.current && h264Ref.current?.format === format;
      const frame = current() ? pending?.data : null;
      try {
        if (frame) {
          const blob = new Blob([frame], { type: "image/jpeg" });
          if (await paintDesktopImage(blob, current, paintImage, decodeImage)) {
            frameCountRef.current++;
            frameBytesRef.current += frame.byteLength || 0;
            if (!statsStartedAtRef.current) statsStartedAtRef.current = performance.now();
            lastFrameAtRef.current = performance.now();
            updateFrameInfo();
          }
        }
      } catch (e) {
        console.error(e);
      }
      drawingRef.current = false;
      // New socket frames can arrive while decoding awaits.
      const next = pendingFrameRef.current as typeof pending;
      if (next && next.connection === connSeqRef.current && next.socket === wsRef.current) drawFrame(next.data);
      else pendingFrameRef.current = null;
    });
  };

  /* ── GPU video output (MSE + WebCodecs) ── */

  const closeGPUVideo = () => {
    setGpuEncoderStatus("");
    disposeVideo();
    setGpuDisplay("none");
  };

  const gpuUpdateBuffer = () => {
    const sb = gpuSourceBufferRef.current;
    const ms = gpuMediaSourceRef.current;
    if (!sb || sb.updating || !ms || ms.readyState !== "open" || gpuQueueRef.current.length === 0)
      return;
    gpuTrimBuffer();
    if (sb.updating) return;
    try {
      sb.appendBuffer(gpuQueueRef.current.shift() as ArrayBuffer);
    } catch (err) {
      gpuQueueRef.current = [];
      setStatus(errMessage(err), "err");
    }
  };

  // Long sessions would otherwise grow the buffered ranges without bound;
  // keep a sliding window behind the playhead.
  const gpuTrimBuffer = () => {
    const sb = gpuSourceBufferRef.current;
    const ms = gpuMediaSourceRef.current;
    const video = videoRef.current;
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
  };

  const gpuStartMedia = () => {
    // ManagedMediaSource (Safari) is not in the TS DOM lib yet.
    const win = window as unknown as { ManagedMediaSource?: typeof MediaSource };
    const MS = win.ManagedMediaSource || window.MediaSource;
    if (!MS) {
      setStatus(tRef.current("desktop.gpu.mediaSourceUnsupported"), "err");
      return;
    }
    closeGPUVideo();
    gpuVideoModeRef.current = "mse";
    const ms = new MS();
    gpuMediaSourceRef.current = ms;
    frameCountRef.current = 0;
    frameBytesRef.current = 0;
    statsStartedAtRef.current = performance.now();
    lastFrameAtRef.current = 0;
    setGpuDisplay("video");
    attachMedia(ms);
    gpuMediaCleanupRef.current = attachDesktopMediaSource(ms, {
      current: () => gpuMediaSourceRef.current === ms && gpuVideoModeRef.current === "mse",
      supported: (mime) => MS.isTypeSupported(mime),
      ready: (buffer) => {
        gpuSourceBufferRef.current = buffer;
      },
      update: gpuUpdateBuffer,
      error: (cause) => setStatus(errMessage(cause), "err"),
    });
  };

  const gpuStartWebCodecsVideo = (config: { codec?: string; width?: number; height?: number }) => {
    const started = startWebCodecsVideo(config, {
      canvas: gpuCanvasRef.current,
      decoder: gpuVideoDecoderRef,
      mode: gpuVideoModeRef,
      needKeyframe: gpuNeedKeyFrameRef,
      frames: gpuFrameCounters,
      startedAt: statsStartedAtRef,
      reset: closeGPUVideo,
      showCanvas: () => setGpuDisplay("canvas"),
      onPainted: () => setGpuEmpty(null),
      onFrame: gpuUpdateFrameInfo,
      fail: setGpuVideoError,
      onReady: () => setStatus(tRef.current("index.desktopReady"), "ok"),
    });
    if (!started) setStatus(tRef.current("desktop.gpu.webCodecsUnsupported"), "err");
  };

  const gpuHandleAndroidVideoPacket = (buffer: ArrayBuffer): boolean =>
    androidVideoPacket(buffer, gpuVideoDecoderRef.current, gpuNeedKeyFrameRef, gpuFrameCounters, setGpuVideoError);

  /* ── GPU protocol ── */

  const gpuSend = (message: unknown) => {
    let rtcSource: number | undefined;
    if (rtcRef.current?.dataChannel.readyState === "open" && message && typeof message === "object" && "Config" in message) {
      const names = gpuRTCSourceNamesRef.current;
      // Wait for the fresh RTC list rather than applying a relay-local index.
      if (!names) return;
      const name = gpuSourceNamesRef.current?.[Number(settingsRef.current.gpuSource)];
      const index = name ? names.indexOf(name) : -1;
      if (!name || index < 0 || names.lastIndexOf(name) !== index || gpuSourceNamesRef.current?.filter(value => value === name).length !== 1) {
        rtcRef.current.close(); // Missing/ambiguous identity safely retains the relay.
      } else rtcSource = index;
    }
    sendGPUDesktopMessage(wsRef.current, rtcRef.current, message, rtcSource);
  };

  const gpuSendConfig = () => {
    const s = settingsRef.current;
    if (connModeRef.current !== "gpu" || !s.gpuSource) return;
    saveGpuDesktopSettings();
    updateGpuRangeLabels();
    const size = gpuMaxVideoSize();
    lastAdaptiveSizeRef.current = size;
    gpuSend({
      Config: {
        capturable_id: Number(s.gpuSource),
        capture_cursor: s.showCursor,
        max_width: size.width,
        max_height: size.height,
        client_name: "rdev-browser",
        frame_rate: s.gpuEnableVideo ? gpuFrameRate() : 0,
        encoder: s.gpuEncoder || "auto",
        pointer_backend: s.gpuPointerBackend || "auto",
        keyboard_backend: s.gpuKeyboardBackend || "auto",
      },
    });
    gpuSend(s.gpuEnableVideo ? "ResumeVideo" : "PauseVideo");
  };

  const gpuSetSources = (list: string[]) => {
    const saved = localStorage.getItem(GP + "source") || settingsRef.current.gpuSource || "";
    const names = gpuSourceNamesRef.current;
    const currentIdx = Number(settingsRef.current.gpuSource);
    const previousName = names && Number.isInteger(currentIdx) ? names[currentIdx] || "" : "";
    if (!list || list.length === 0) {
      setGpuSourceNames([]);
      setGpuEmpty({
        title: tRef.current("desktop.gpu.noSources"),
        hint: tRef.current("desktop.gpu.noSourcesHint"),
      });
      setStatus(tRef.current("desktop.gpu.noDesktopSource"), "err");
      return;
    }
    setGpuSourceNames(list);
    let value: string;
    if (saved && String(Number(saved)) === saved && list[Number(saved)] !== undefined) {
      value = saved;
    } else if (previousName && list.includes(previousName)) {
      value = String(list.indexOf(previousName));
    } else {
      value = String(Math.max(0, list.findIndex((name) => /\(GDI\)/.test(name))));
    }
    currentSourceRef.current = list[Number(value)] || "";
    updateSettings({ gpuSource: value });
    gpuSendConfig();
  };

  const setSelectOptions = (
    options: SelectOption[] | undefined,
    current: string,
    apply: (list: SelectOption[], value: string) => void,
  ) => {
    const list = (options || []).filter((o) => o && o.value && o.value !== "auto");
    const withAuto: SelectOption[] = [
      { value: "auto", label: tRef.current("desktop.gpu.auto") },
      ...list,
    ];
    const value = withAuto.some((o) => o.value === current) ? current : "auto";
    apply(withAuto, value);
  };

  const gpuSetEncoders = (options: SelectOption[]) => {
    const current =
      localStorage.getItem(GP + "encoder") || settingsRef.current.gpuEncoder || "auto";
    setSelectOptions(options, current, (list, value) => {
      setGpuEncoderOptions(list);
      updateSettings({ gpuEncoder: value });
    });
  };

  const gpuSetInputCapabilities = (capabilities: {
    pointerOptions?: SelectOption[];
    keyboardOptions?: SelectOption[];
    options?: SelectOption[];
  }) => {
    setSelectOptions(
      capabilities.pointerOptions || capabilities.options || [],
      localStorage.getItem(GP + "pointerBackend") || settingsRef.current.gpuPointerBackend || "auto",
      (list, value) => {
        setGpuPointerOptions(list);
        updateSettings({ gpuPointerBackend: value });
      },
    );
    setSelectOptions(
      capabilities.keyboardOptions || capabilities.options || [],
      localStorage.getItem(GP + "keyboardBackend") || settingsRef.current.gpuKeyboardBackend || "auto",
      (list, value) => {
        setGpuKeyboardOptions(list);
        updateSettings({ gpuKeyboardBackend: value });
      },
    );
  };

  /* ── Clipboard sync ── */

  const clipboard = useDesktopClipboard({
    active: () => true,
    mode: () => settingsRef.current.clipboardMode,
    connMode: () => connModeRef.current,
    socket: () => wsRef.current,
    send: (message) => wsRef.current?.send(JSON.stringify(message)),
    gpuSend,
    setClipStatus,
    setCaps: setClipCapsState,
    t: (key) => tRef.current(key),
  });
  const pollClipboardSync = clipboard.poll;
  const startClipboardSync = clipboard.start;
  const stopClipboardSync = clipboard.stop;
  const setClipboardCapabilities = clipboard.setCapabilities;
  const handleRemoteClipboard = clipboard.handleRemote;

  /* ── Connect / disconnect ── */

  const scheduleDesktopReconnect = (dev: string, connID: number) => {
    schedule(dev, connID, mode => {
      if (mode === "gpu") connectGPUDesktop(dev, true);
      else void connect(false, true);
    });
  };

  const { desktopReleaseKeyboard, gpuReleaseKeyboard } = desktopKeyboardRelease({
    socket: wsRef, mode: connModeRef, input: desktopInput, held: gpuHeldKeysRef,
    sendGPU: gpuSend, onError: error => setStatus(errMessage(error), "err"),
  });

  function disconnect() {
    manualDisconnectRef.current = true;
    desktopReleaseKeyboard();
    gpuReleaseKeyboard();
    connSeqRef.current++;
    clearTimeout(reconnectTimerRef.current);
    clearTimeout(resizeTimerRef.current);
    rtcSessionRef.current = "";
    gpuRTCSourceNamesRef.current = null;
    rtcRef.current?.close();
    rtcRef.current = null;
    if (wsRef.current) {
      wsRef.current.close();
      wsRef.current = null;
    }
    h264Ref.current?.close();
    closeGPUVideo();
    remoteInputRef.current = false;
    stopClipboardSync();
    setClipboardCapabilities(null);
    setControlDisabled(false);
    setConnMode("");
    setNxUrl("");
    setAirhandWsUrl(null);
    setAirhandStats(null);
    airhandApiRef.current = null;
    setCanvasShown(false);
    setGpuEmpty(null);
    lastCloseMsgRef.current = "";
    desktopReconnectDelayRef.current = 1000;
    resetFrameStats();
    setStatus(tRef.current("desktop.closed"), "warn");
  }

  const airhandURL = (dev: string) => {
    const params = new URLSearchParams();
    if (passwordRef.current) params.set("password", passwordRef.current);
    const path = `/airhand-desktop/${encodeURIComponent(dev)}/ws`;
    return wsURL(path + (params.toString() ? "?" + params.toString() : ""));
  };

  function connectAirhandDesktop(dev: string) {
    const tt = tRef.current;
    setConnMode("airhand");
    remoteInputRef.current = true;
    setControlDisabled(false);
    let control = settingsRef.current.control;
    if (!controlPreferenceSet.current) {
      control = true;
      updateSettings({ control: true });
    }
    setControlActive(control);
    setCanvasShown(false);
    setGpuEmpty(null);
    setAirhandStats(null);
    setAirhandDisplays([]);
    resetFrameStats();
    setStatus(tt("common.connecting"));
    setAirhandSessionKey((k) => k + 1);
    setAirhandWsUrl(airhandURL(dev));
  }

  const gpuURL = (dev: string) => {
    const params = new URLSearchParams();
    if (passwordRef.current) params.set("password", passwordRef.current);
    const path = `/gpu-desktop/${encodeURIComponent(dev)}/ws`;
    return wsURL(path + (params.toString() ? "?" + params.toString() : ""));
  };

  function connectGPUDesktop(dev: string, reconnecting = false) {
    const tt = tRef.current;
    setConnMode("gpu");
    remoteInputRef.current = true;
    setControlDisabled(false);
    let control = settingsRef.current.control;
    if (!controlPreferenceSet.current) {
      control = true;
      updateSettings({ control: true });
    }
    setControlActive(control);
    setCursorHidden(settingsRef.current.showCursor);
    setCanvasShown(false);
    setGpuEmpty({ title: tt("desktop.gpu.connecting"), hint: tt("desktop.gpu.connectingHint") });
    resetFrameStats();
    const ws = new WebSocket(gpuURL(dev));
    wsRef.current = ws;
    const connID = reconnecting ? connSeqRef.current : ++connSeqRef.current;
    lastCloseMsgRef.current = "";
    ws.binaryType = "arraybuffer";
    setStatus(tt("common.connecting"));
    ws.onopen = async () => {
      if (connID !== connSeqRef.current || wsRef.current !== ws) return;
      desktopReconnectDelayRef.current = 1000;
      setStatus(tRef.current("desktop.starting"));
      gpuSend("GetCapturableList");
      // CapturableList initializes this local session before Config selects a source.
      if (reconnecting) return; // Failed RTC stays on the relay until an explicit reconnect.
      const rtcSession = `gpu-${connID}-${crypto.randomUUID()}`;
      rtcSessionRef.current = rtcSession;
      let rtcWasOpen = false;
      const rtc: DesktopRTCConnection | null = await connectDesktopRTC({
        device: dev,
        session: rtcSession,
        password: passwordRef.current,
        supported: selectedDevice()?.desktop?.rtc === true,
        gpuFraming: true,
        isCurrent: () => connID === connSeqRef.current && wsRef.current === ws && ws.readyState === WebSocket.OPEN,
        onMessage: (event) => {
          if (rtc && rtcRef.current === rtc && connID === connSeqRef.current) {
            rtcDispatchRef.current = true;
            try {
              ws.onmessage?.(event);
            } finally {
              rtcDispatchRef.current = false;
            }
          }
        },
        onState: (state) => {
          if (!rtc || rtcRef.current !== rtc || connID !== connSeqRef.current || wsRef.current !== ws) return;
          if (state === "open") {
            rtcWasOpen = true;
            gpuRTCSourceNamesRef.current = null;
            // The RTC bridge has its own fresh local /ws session, not the relay's encoder.
            gpuReleaseKeyboard();
            closeGPUVideo();
            ws.send(JSON.stringify("PauseVideo"));
            rtc.send(JSON.stringify("GetCapturableList"));
          } else if (state === "failed" || state === "closed") {
            if (rtcRef.current !== rtc) return;
            rtcRef.current = null;
            rtcSessionRef.current = "";
            gpuRTCSourceNamesRef.current = null;
            rtc.close();
            if (rtcWasOpen && !manualDisconnectRef.current && connID === connSeqRef.current) {
              closeGPUVideo();
              gpuSendConfig();
            }
          }
        },
      });
      if (connID === connSeqRef.current && wsRef.current === ws) rtcRef.current = rtc;
      else rtc?.close();
    };
    ws.onerror = () => {
      if (connID !== connSeqRef.current || wsRef.current !== ws) return;
      setStatus(tRef.current("common.error"), "err");
    };
    ws.onclose = () => {
      if (connID !== connSeqRef.current || wsRef.current !== ws) return;
      gpuHeldKeysRef.current.clear();
      const rtc = rtcRef.current;
      rtcRef.current = null;
      rtcSessionRef.current = "";
      rtc?.close();
      wsRef.current = null;
      stopClipboardSync();
      setGpuEncoderStatus("");
      setClipboardCapabilities(null);
      setStatus(
        lastCloseMsgRef.current || tRef.current("desktop.closed"),
        lastCloseMsgRef.current ? "err" : "warn",
      );
      scheduleDesktopReconnect(dev, connID);
    };
    ws.onmessage = (evt) => {
      if (connID !== connSeqRef.current || wsRef.current !== ws) return;
      const relayDuringRTC = rtcRef.current?.dataChannel.readyState === "open" && !rtcDispatchRef.current;
      if (evt.data instanceof ArrayBuffer && relayDuringRTC) return;
      if (evt.data instanceof ArrayBuffer) {
        if (gpuHandleAndroidVideoPacket(evt.data)) return;
        frameCountRef.current++;
        frameBytesRef.current += evt.data.byteLength || 0;
        lastFrameAtRef.current = performance.now();
        if (gpuQueueRef.current.length > 30)
          gpuQueueRef.current.splice(0, gpuQueueRef.current.length - 30);
        gpuQueueRef.current.push(evt.data);
        gpuUpdateBuffer();
        gpuUpdateFrameInfo();
        const video = videoRef.current;
        if (video && video.seekable.length > 0) {
          const end = video.seekable.end(video.seekable.length - 1);
          if (Number.isFinite(end)) {
            // Chase the live edge while keeping a small playback buffer;
            // bounds latency even when decoding briefly stalls and
            // readyState drops.
            const keep = settingsRef.current.gpuLowLatency ? 0.15 : 0.75;
            if (end - video.currentTime > keep + 0.75) video.currentTime = end - keep;
          }
        }
        return;
      }
      const msg = JSON.parse(evt.data);
      if (relayDuringRTC && (msg === "NewVideo" || msg?.AndroidVideoConfig || msg?.RuntimeStatus)) return;
      if (rtcDispatchRef.current && (msg?.InputCapabilities || msg?.ClipboardCapabilities || msg?.ClipboardContent)) return;
      if (msg === "NewVideo") {
        gpuStartMedia();
        setGpuEmpty(null);
      } else if (msg && msg.AndroidVideoConfig) {
        gpuStartWebCodecsVideo(msg.AndroidVideoConfig);
        setGpuEncoderStatus(desktopEncoderStatus({ encoderBackend: "mediacodec-h264", ...msg.AndroidVideoConfig }, tt));
        setGpuEmpty(null);
      } else if (msg === "ConfigOk") {
        setGpuEmpty(null);
        setStatus(tRef.current("index.desktopReady"), "ok");
      } else if (msg && msg.CapturableList) {
        if (rtcDispatchRef.current) {
          if (!Array.isArray(msg.CapturableList) || !msg.CapturableList.every((name: unknown) => typeof name === "string")) {
            rtcRef.current?.close();
            return;
          }
          gpuRTCSourceNamesRef.current = msg.CapturableList;
          gpuSendConfig();
        } else gpuSetSources(msg.CapturableList);
      }
      else if (msg && msg.EncoderCapabilities) gpuSetEncoders(msg.EncoderCapabilities.options || []);
      else if (msg && msg.InputCapabilities) gpuSetInputCapabilities(msg.InputCapabilities);
      else if (msg && msg.ClipboardCapabilities) setClipboardCapabilities(msg.ClipboardCapabilities);
      else if (msg && msg.ClipboardContent) handleRemoteClipboard(msg.ClipboardContent);
      else if (msg && msg.RuntimeStatus) {
        const encoder = desktopRuntimeEncoderStatus(msg.RuntimeStatus, tt);
        if (encoder !== undefined) setGpuEncoderStatus(encoder);
      }
      else if (msg && msg.ConfigError) {
        if (rtcDispatchRef.current) {
          rtcRef.current?.close();
          return;
        }
        lastCloseMsgRef.current = msg.ConfigError;
        setStatus(msg.ConfigError, "err");
      } else if (msg && msg.Error) {
        if (String(msg.Error).startsWith("clipboard:")) {
          clipboard.failRemote(msg.Error);
        } else {
          if (rtcDispatchRef.current) {
            rtcRef.current?.close();
            return;
          }
          lastCloseMsgRef.current = msg.Error;
          setStatus(msg.Error, "err");
        }
      }
    };
  }

  async function connect(resetFormat = true, retry = false) {
    const retryDelay = desktopReconnectDelayRef.current;
    disconnect();
    if (retry) desktopReconnectDelayRef.current = retryDelay;
    if (resetFormat) forcedFormatRef.current = null;
    manualDisconnectRef.current = false;
    const dev = deviceRef.current;
    if (!dev) {
      setStatus(tRef.current("common.noDevices"), "err");
      return;
    }
    const sel = devicesRef.current.find((d) => d.id === dev);
    if (sel?.nativeDesktop?.supported) {
      const params = new URLSearchParams();
      const pass = passwordRef.current || getDevicePassword(dev);
      if (!devicePasswordInputsHidden && pass) params.set("password", pass);
      const path = `/native-desktop/${encodeURIComponent(dev)}/`;
      setConnMode("nx");
      setSettingsOpen(false);
      setStatus(sel.nativeTransport ? `NX · ${sel.nativeTransport.toUpperCase()}` : "NX");
      setNxUrl(authURL(params.size ? `${path}?${params}` : path));
      return;
    }
    const proto = desktopProtocolRef.current;
    const preferAirhand =
      !!sel?.airhandDesktop &&
      (proto === "airhand" ||
        (proto === "auto" && (supportsWebCodecs() || !sel?.gpuDesktop)));
    if (preferAirhand) {
      connectAirhandDesktop(dev);
      return;
    }
    if (sel?.gpuDesktop) {
      connectGPUDesktop(dev);
      return;
    }
    setConnMode("desktop");
    remoteInputRef.current = false;
    h264Ref.current?.close();
    resetFrameStats();
    const ws = new WebSocket(wsURL("/desktop?" + desktopQuery()));
    wsRef.current = ws;
    const connID = ++connSeqRef.current;
    lastCloseMsgRef.current = "";
    ws.binaryType = "arraybuffer";
    setStatus(tRef.current("common.connecting"));
    let retryAfterClose = true;
    ws.onmessage = async (evt) => {
      if (connID !== connSeqRef.current || wsRef.current !== ws) return;
      if (evt.data instanceof ArrayBuffer) {
        if (rtcRef.current?.dataChannel.readyState === "open") return;
        drawFrame(evt.data);
        return;
      }
      const msg = JSON.parse(evt.data);
      const tt = tRef.current;
      if (msg.op === "auth") {
        setStatus(msg.message || tt("desktop.authRequired"), "warn");
        const saved = getDevicePassword(dev);
        if (saved && !passwordRef.current) {
          passwordRef.current = saved;
          setPassword(saved);
        }
        if (passwordRef.current)
          ws.send(JSON.stringify({ op: "auth", password: passwordRef.current, ...desktopOptions() }));
      } else if (msg.op === "auth_ok") {
        if (passwordRef.current) rememberDevicePassword(dev, passwordRef.current);
        setStatus(tt("desktop.starting"));
        if (typeof msg.session === "string" && msg.session) {
          rtcRef.current?.close();
          rtcSessionRef.current = msg.session;
          const session = msg.session;
          const rtc: DesktopRTCConnection | null = await connectDesktopRTC({
            device: dev,
            session,
            password: passwordRef.current,
            supported: sel?.desktop?.rtc === true,
            isCurrent: () => connID === connSeqRef.current && wsRef.current === ws && rtcSessionRef.current === session,
            onMessage: (event) => {
              if (!rtc || rtcRef.current !== rtc || rtcSessionRef.current !== session) return;
              if (event.data instanceof ArrayBuffer) drawFrame(event.data);
            },
            onState: (state) => {
              if (rtc && (state === "failed" || state === "closed") && rtcRef.current === rtc) {
                rtcRef.current = null;
                rtcSessionRef.current = "";
                rtc.close();
              }
            },
          });
          if (connID === connSeqRef.current && wsRef.current === ws && rtcSessionRef.current === session) rtcRef.current = rtc;
          else rtc?.close();
        }
      } else if (msg.op === "auth_fail") {
        retryAfterClose = false;
        forgetDevicePassword(dev);
        setStatus(msg.message || tt("common.passwordWrong"), "err");
      } else if (msg.op === "starting") {
        setSessionReady(false);
        setStatus(tt("desktop.starting"));
      } else if (msg.op === "ready") {
        setSessionReady(true);
        desktopReleaseKeyboard();
        desktopReconnectDelayRef.current = 1000;
        const canvas = canvasRef.current;
        if (canvas) {
          canvas.width = msg.width || 1;
          canvas.height = msg.height || 1;
        }
        setCanvasShown(true);
        currentSourceRef.current = msg.source || "";
        const rawDecMode = settingsRef.current.decoderMode;
        const h264DecoderMode =
          rawDecMode === "webcodecs-hw" || rawDecMode === "webcodecs-sw" ? rawDecMode : "auto";
        if (msg.format === "h264" && !h264().setup({ ...msg, decoderMode: h264DecoderMode })) fallbackToMjpeg();
        if (msg.inputBackend && msg.inputBackend !== settingsRef.current.inputBackend)
          updateSettings({ inputBackend: msg.inputBackend });
        remoteInputRef.current = !!(msg.desktop && msg.desktop.input);
        setControlDisabled(!remoteInputRef.current);
        let control = settingsRef.current.control;
        if (remoteInputRef.current && !controlPreferenceSet.current) control = true;
        if (!remoteInputRef.current) control = false;
        if (control !== settingsRef.current.control) updateSettings({ control });
        setControlActive(control && remoteInputRef.current);
        setCursorHidden(settingsRef.current.showCursor);
        if (remoteInputRef.current && !controlPreferenceSet.current) saveDesktopSettings();
        updateFrameInfo();
        const source = currentSourceRef.current ? ` · ${currentSourceRef.current}` : "";
        const encoder = desktopEncoderStatus(msg, tt);
        const decoder = desktopDecoderStatus(msg.format, rawDecMode, tt);
        const w = canvas?.width || 0;
        const h = canvas?.height || 0;
        setSessionInfo(
          `${w}×${h}${source}${encoder ? ` · ${encoder}` : ""}${decoder ? ` · ${tt("desktop.decoder")}: ${decoder}` : ""}`,
        );
        setStatus(tt("index.desktopReady"), "ok");
        setClipboardCapabilities(
          msg.desktop && msg.desktop.clipboard
            ? {
                supported: true,
                read: true,
                write: true,
                formats: ["text/plain", "text/html", "image/png", "text/uri-list"],
                maxBytes: 16777216,
              }
            : null,
        );
      } else if (msg.op === "error") {
        retryAfterClose = msg.retryable === true;
        lastCloseMsgRef.current = msg.message || tt("common.error");
        setStatus(lastCloseMsgRef.current, "err");
      } else if (msg.op === "closed") {
        setSessionReady(false);
        desktopInput.clear();
        remoteInputRef.current = false;
        const recoveryFormat = desktopEncoderRecoveryFormat(msg.format, msg.encoderBackend);
        if (recoveryFormat) {
          forcedFormatRef.current = recoveryFormat;
          retryAfterClose = true;
          desktopReconnectDelayRef.current = 1000;
        }
        lastCloseMsgRef.current = msg.message || tt("desktop.closed");
        setStatus(lastCloseMsgRef.current, msg.message ? "err" : "warn");
      } else if (msg.op === "clipboard_content") {
        handleRemoteClipboard({ items: msg.clipboardItems || [], text: msg.text || "" });
      } else if (msg.op === "clipboard_error") {
        clipboard.failRemote(msg.message || tt("desktop.clipboardRemoteError"));
      } else if (msg.op === "input_error") {
        setStatus(msg.message || tt("common.error"), "err");
      }
    };
    ws.onclose = () => {
      if (connID !== connSeqRef.current || wsRef.current !== ws) return;
      setSessionReady(false);
      desktopInput.clear();
      rtcRef.current?.close();
      rtcRef.current = null;
      rtcSessionRef.current = "";
      wsRef.current = null;
      stopClipboardSync();
      setClipboardCapabilities(null);
      h264Ref.current?.close();
      setStatus(
        lastCloseMsgRef.current || tRef.current("desktop.closed"),
        lastCloseMsgRef.current ? "err" : "warn",
      );
      if (retryAfterClose) scheduleDesktopReconnect(dev, connID);
    };
  }

  const scheduleReconnectIfActive = () => {
    if (!wsRef.current) return;
    if (connModeRef.current === "gpu") {
      gpuSendConfig();
      return;
    }
    clearTimeout(reconnectTimerRef.current);
    reconnectTimerRef.current = window.setTimeout(() => connect(false), 150);
  };

  const scheduleAdaptiveReconnect = () => {
    if (!wsRef.current) return;
    clearTimeout(resizeTimerRef.current);
    resizeTimerRef.current = window.setTimeout(() => {
      if (!wsRef.current) return;
      if (connModeRef.current === "gpu") {
        const next = gpuMaxVideoSize();
        const last = lastAdaptiveSizeRef.current;
        if (last && Math.abs(next.width - last.width) < 64 && Math.abs(next.height - last.height) < 64)
          return;
        lastAdaptiveSizeRef.current = next;
        gpuSendConfig();
        return;
      }
      if (settingsRef.current.mode !== "auto") return;
      const next = adaptiveSize();
      const last = lastAdaptiveSizeRef.current;
      if (last && Math.abs(next.width - last.width) < 64 && Math.abs(next.height - last.height) < 64)
        return;
      lastAdaptiveSizeRef.current = next;
      connect(false);
    }, 300);
  };

  /* ── Actions ── */

  const syncVNCSettings = async () => {
    if (!deviceRef.current) {
      setStatus(tRef.current("desktop.selectDeviceFirst"), "warn");
      return;
    }
    saveDesktopSettings();
    const opts = desktopOptions();
    try {
      const r = await apiFetch("/api/vnc/settings", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ device: deviceRef.current, ...opts }),
      });
      const data = await r.json().catch(() => ({}));
      if (!r.ok || !data.ok) throw new Error(data.message || data.error || `HTTP ${r.status}`);
      const suffix = data.closedSessions
        ? tRef.current("desktop.vncReconnectSuffix", { n: data.closedSessions })
        : "";
      setStatus(
        data.vncAddr
          ? `${tRef.current("desktop.vncSynced")}: ${data.vncAddr}${suffix}`
          : `${tRef.current("desktop.vncSynced")}${suffix}`,
        "ok",
      );
    } catch (e) {
      setStatus(errMessage(e), "err");
    }
  };

  const saveScreenshot = () =>
    saveDesktopScreenshot({
      gpu: connModeRef.current === "gpu",
      videoMode: gpuVideoModeRef.current,
      gpuCanvas: gpuCanvasRef.current,
      video: videoRef.current,
      canvas: canvasRef.current,
      canvasShown,
      device: deviceRef.current,
    });

  const [isFullscreen, setIsFullscreen] = useState(false);
  const scaleMode: DesktopScaleMode =
    settings.fit === "actual" ? "actual" : settings.gpuStretch ? "fill" : "fit";

  const handleScaleModeChange = (next: DesktopScaleMode) => {
    if (next === "actual") {
      updateSettings({ fit: "actual", gpuStretch: false });
    } else if (next === "fill") {
      updateSettings({ fit: "fit", gpuStretch: true });
    } else {
      updateSettings({ fit: "fit", gpuStretch: false });
    }
    saveDesktopSettings();
  };

  useEffect(() => {
    const onFsChange = () => {
      const active = Boolean(document.fullscreenElement && stageRef.current && document.fullscreenElement === stageRef.current);
      setIsFullscreen(active);
      if (!active) {
        airhandApiRef.current?.sendKeyCombo?.([]);
      }
    };
    document.addEventListener("fullscreenchange", onFsChange);
    return () => document.removeEventListener("fullscreenchange", onFsChange);
  }, []);

  const toggleFullscreen = () => {
    if (document.fullscreenElement) {
      if (document.exitFullscreen) void document.exitFullscreen();
      return;
    }
    if (stageRef.current?.requestFullscreen) {
      void stageRef.current.requestFullscreen().then(() => {
        // The fullscreen button owned focus; return it to the remote input
        // surface so optional Keyboard Lock can capture supported shortcuts.
        const surface =
          connModeRef.current === "gpu"
            ? overlayRef.current
            : connModeRef.current === "airhand"
              ? airhandApiRef.current?.canvas
              : canvasRef.current;
        surface?.focus({ preventScroll: true });
      }).catch(() => { /* Fullscreen may be denied by browser policy. */ });
    }
  };

  /* ── GPU input ── */

  const gpuVideoContentRect = () =>
    computeGpuVideoContentRect({
      rect: overlayRef.current?.getBoundingClientRect() || new DOMRect(),
      videoWidth:
        gpuVideoModeRef.current === "webcodecs"
          ? gpuCanvasRef.current?.width || 0
          : videoRef.current?.videoWidth || 0,
      videoHeight:
        gpuVideoModeRef.current === "webcodecs"
          ? gpuCanvasRef.current?.height || 0
          : videoRef.current?.videoHeight || 0,
      stretch: settingsRef.current.gpuStretch,
      fit: settingsRef.current.fit,
    });

  const gpuPointerMessage = (
    event: PointerEvent,
    eventType = event.type,
    point?: { x: number; y: number },
  ) => {
    const previous = gpuLastPointerRef.current.get(event.pointerId) || {
      x: event.clientX,
      y: event.clientY,
    };
    gpuLastPointerRef.current.set(event.pointerId, { x: event.clientX, y: event.clientY });
    return buildGpuPointerMessage(event, {
      rect: gpuVideoContentRect(),
      previous,
      minPressure: settingsRef.current.gpuMinPressure,
      eventType,
      point,
    });
  };

  const gpuTextInput = (text: string | null) => {
    if (!text || connModeRef.current !== "gpu" || !settingsRef.current.control || !remoteInputRef.current)
      return;
    gpuSend({ TextInputEvent: { text } });
  };

  const gpuInputAllowed = () =>
    connModeRef.current === "gpu" && settingsRef.current.control && remoteInputRef.current;

  /* ── Keep latest logic reachable from stable native listeners ── */

  const apiRef = useRef({
    connect,
    disconnect,
    gpuSendConfig,
    gpuPointerMessage,
    gpuKeyMessage,
    gpuTextInput,
    gpuInputAllowed,
    gpuPointerTypes,
    gpuSend,
    gpuReleaseKeyboard,
    desktopReleaseKeyboard,
    pollClipboardSync,
    scheduleAdaptiveReconnect,
    updateGpuRangeLabels,
  });
  apiRef.current = {
    connect,
    disconnect,
    gpuSendConfig,
    gpuPointerMessage,
    gpuKeyMessage,
    gpuTextInput,
    gpuInputAllowed,
    gpuPointerTypes,
    gpuSend,
    gpuReleaseKeyboard,
    desktopReleaseKeyboard,
    pollClipboardSync,
    scheduleAdaptiveReconnect,
    updateGpuRangeLabels,
  };

  /* ── Canvas/overlay listeners: elements unmount with connMode, so re-attach. ── */

  useEffect(
    () =>
      attachDesktopStageInput({
        canvas: canvasRef.current,
        overlay: overlayRef.current,
        input: desktopInput,
        api: () => apiRef.current,
        composing: gpuComposingRef,
        ignoreNextTextInput: gpuIgnoreNextTextInputRef,
        heldKeys: gpuHeldKeysRef,
        socket: () => wsRef.current,
        pointerLock: () => settingsRef.current.pointerLock,
        globalMouse: () => settingsRef.current.globalMouse,
        mode: () => {
          if (connModeRef.current !== "desktop") return null;
          if (settingsRef.current.control && remoteInputRef.current) return "control";
          return settingsRef.current.showCursor ? "cursor" : null;
        },
        mouseEnabled: () => settingsRef.current.gpuEnableMouse,
        socketOpen: () => wsRef.current?.readyState === WebSocket.OPEN,
        fail: setGpuVideoError,
      }),
    // eslint-disable-next-line react-hooks/exhaustive-deps
    [connMode],
  );

  /* ── Window-level listeners + ResizeObserver (mount once) ── */

  useEffect(() => {
    const capture = attachDesktopCaptureListeners({
      overlay: overlayRef,
      api: () => apiRef.current,
      composing: gpuComposingRef,
      ignoreNextTextInput: gpuIgnoreNextTextInputRef,
      streaming: () => connModeRef.current === "gpu",
      resumeVideo: () => settingsRef.current.gpuEnableVideo,
    });
    const unload = () => apiRef.current.disconnect();
    window.addEventListener("beforeunload", unload);
    const stage = stageRef.current;
    const observer = new ResizeObserver(() => apiRef.current.scheduleAdaptiveReconnect());
    if (stage) observer.observe(stage);
    apiRef.current.updateGpuRangeLabels();

    return () => {
      capture();
      window.removeEventListener("beforeunload", unload);
      observer.disconnect();
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  /* ── Device loading + auto-connect (vanilla loadDevices) ── */

  useEffect(() => {
    let cancelled = false;
    apiJSON<DesktopDevice[]>("/api/devices")
      .then((list) => {
        if (cancelled) return;
        devicesRef.current = list;
        setDevices(list);
        const selected =
          searchParams.get("device") ||
          (primary ? localStorage.getItem(P + "device") : "") ||
          "";
        const chosen = list.some((d) => d.id === selected) ? selected : "";
        if (chosen) {
          deviceRef.current = chosen;
          setDeviceState(chosen);
        }
        updateSourceOptions();
        if (chosen) connect();
      })
      .catch((e) => setStatus(errMessage(e), "err"));
    return () => {
      cancelled = true;
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  /* Unmount: close everything. */
  useEffect(
    () => () => {
      manualDisconnectRef.current = true;
      apiRef.current.desktopReleaseKeyboard();
      apiRef.current.gpuReleaseKeyboard();
      connSeqRef.current++;
      clearTimeout(reconnectTimerRef.current);
      clearTimeout(resizeTimerRef.current);
      clipboard.stop();
      h264Ref.current?.close();
      disposeVideo();
      if (wsRef.current) {
        wsRef.current.close();
        wsRef.current = null;
      }
      rtcRef.current?.close();
      rtcRef.current = null;
    },
    [],
  );

  /* ── UI event handlers ── */

  const setDevice = (id: string) => {
    deviceRef.current = id;
    setDeviceState(id);
    if (primary) {
      setUrlParams(
        (prev) => {
          const next = new URLSearchParams(prev);
          if (id) next.set("device", id);
          else next.delete("device");
          return next;
        },
        { replace: true },
      );
    }
    updateSourceOptions();
    saveDesktopSettings();
    scheduleReconnectIfActive();
  };

  /* Rail pick/drop → connect this pane to the requested device. */
  useEffect(() => {
    if (!deviceRequest) return;
    setDevice(deviceRequest.id);
    connect();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [deviceRequest]);

  const onControlChange = (checked: boolean) => {
    controlPreferenceSet.current = true;
    if (!checked) {
      desktopReleaseKeyboard();
      gpuReleaseKeyboard();
    }
    updateSettings({ control: checked });
    setControlActive(checked && remoteInputRef.current);
    if (checked) {
      const target = connModeRef.current === "gpu" ? overlayRef.current : canvasRef.current;
      target?.focus();
    }
    saveDesktopSettings();
  };

  const onShowCursorChange = (checked: boolean) => {
    updateSettings({ showCursor: checked });
    setCursorHidden(checked);
    saveDesktopSettings();
    scheduleReconnectIfActive();
  };

  const gpuObjectFit =
    settings.fit === "actual" ? "none" : settings.gpuStretch ? "fill" : "contain";

  const canvasCursor = cursorHidden ? "none" : controlActive ? "crosshair" : undefined;

  const sourceOptionLabel = (s: DesktopSource) =>
    s.label ||
    (s.id === "auto"
      ? t("desktop.sourceAuto")
      : s.id === "screen:all"
        ? t("desktop.sourceAll")
        : sourceLabel(s));

  /* ── Render ── */

  return (
    <div className="page-workspace overflow-hidden">
      {/* Controls bar */}
      <div className="page-toolbar">
        <MobileSidebarTrigger />
        {/* Device comes from the left rail; the bar only shows it. */}
        <div className="flex h-8 items-center gap-1.5 rounded-md border border-border-seam px-2.5 text-xs text-muted-foreground select-none">
          <OsIcon
            {...deviceOsProps(devices.find((d) => d.id === device))}
            className="shrink-0"
          />
          <span className="max-w-48 truncate">
            {device || t("terminal.devicePlaceholder")}
          </span>
        </div>
        {!devicePasswordInputsHidden && <Input
          type="password"
          aria-label={t("common.password")}
          autoComplete="current-password"
          value={password}
          onChange={(e) => {
            passwordRef.current = e.target.value;
            setPassword(e.target.value);
          }}
          onKeyDown={(e) => {
            if (e.key === "Enter" && !isImeComposing(e.nativeEvent)) connect();
          }}
          placeholder={t("terminal.passwordPlaceholder")}
          className="h-8 min-w-24 w-36 flex-1 sm:flex-none text-xs"
        />}
        <Button size="sm" disabled={!device} onClick={() => connect()}>
          {t("common.connect")}
        </Button>
        <Button size="sm" variant="outline" disabled={!connMode} onClick={() => disconnect()}>
          {t("desktop.disconnect")}
        </Button>
        {connMode !== "nx" && <Button size="sm" variant="ghost" aria-expanded={settingsOpen} onClick={() => setSettingsOpen((open) => !open)}>
          <Icon name="Settings" />{t("desktop.settings")}
        </Button>}
        {connMode !== "nx" && isAirhandDevice && (
          <Select
            value={desktopProtocol}
            onValueChange={(v) => {
              const next = v === "airhand" || v === "gpu" ? v : "auto";
              setDesktopProtocol(next);
              desktopProtocolRef.current = next;
              localStorage.setItem(P + "protocol", next);
              if (connModeRef.current) {
                void connect();
              }
            }}
          >
            <SelectTrigger aria-label="Desktop Protocol" className="h-8 w-auto text-xs">
              <SelectValue />
            </SelectTrigger>
            <SelectContent>
              <SelectItem value="auto">Auto (Airhand)</SelectItem>
              <SelectItem value="airhand">Airhand (QUIC)</SelectItem>
              {isGpuDevice && <SelectItem value="gpu">GPU Desktop (Weylus)</SelectItem>}
            </SelectContent>
          </Select>
        )}
        {connMode === "airhand" && airhandAudio.available && (
          <Button
            size="sm"
            variant={airhandAudio.enabled ? "default" : "outline"}
            onClick={() => airhandApiRef.current?.setAudio(!airhandAudio.enabled)}
          >
            {airhandAudio.enabled ? "Audio On" : "Audio Off"}
          </Button>
        )}
        <span
          role="status"
          className={cn(
            "break-words text-xs",
            status.cls === "ok" && "text-success-foreground",
            status.cls === "warn" && "text-warning-text",
            status.cls === "err" && "text-destructive-text",
            !status.cls && "text-muted-foreground",
          )}
        >
          {status.text || t("desktop.idle")}
          {connMode === "gpu" && status.cls === "ok" && settings.gpuEnableVideo && gpuEncoderStatus ? ` · ${gpuEncoderStatus}` : ""}
          {connMode === "airhand" && airhandStats
            ? ` · Airhand ${airhandStats.transport ? airhandStats.transport.toUpperCase() : ""} · ${airhandStats.width}×${airhandStats.height} · ${airhandStats.fps} fps · ${(airhandStats.bitrateKbps / 1000).toFixed(1)} Mbps · ${airhandStats.rttMs} ms`
            : ""}
        </span>
      </div>

      {/* Settings remain mounted so toggling the panel never resets a connection. */}
      <DisclosureBody open={settingsOpen} forceMount className="shrink-0">
      <div className="flex max-h-[35dvh] flex-wrap items-center gap-x-3 gap-y-2 overflow-auto border-b border-border-seam bg-sidebar px-3 py-3 text-xs text-muted-foreground">
        {!isGpuDevice && (
          <>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>{t("desktop.mode")}</span>
              <Select
                value={settings.mode}
                onValueChange={(v) => {
                  updateSettings({ mode: v });
                  saveDesktopSettings();
                  scheduleReconnectIfActive();
                }}
              >
                <SelectTrigger aria-label={t("desktop.mode")} className="h-7 w-auto text-xs">
                  <SelectValue />
                </SelectTrigger>
                <SelectContent>
                  <SelectItem value="auto">{t("desktop.modeAuto")}</SelectItem>
                  <SelectItem value="manual">{t("desktop.modeManual")}</SelectItem>
                </SelectContent>
              </Select>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>{t("desktop.source")}</span>
              <Select
                value={settings.source}
                onValueChange={(v) => {
                  updateSettings({ source: v });
                  saveDesktopSettings();
                  scheduleReconnectIfActive();
                }}
              >
                <SelectTrigger aria-label={t("desktop.source")} className="h-7 w-auto max-w-48 text-xs">
                  <SelectValue />
                </SelectTrigger>
                <SelectContent>
                  {sourceOptions.map((s) => (
                    <SelectItem key={s.id} value={s.id}>
                      {sourceOptionLabel(s)}
                    </SelectItem>
                  ))}
                </SelectContent>
              </Select>
            </label>
            {(() => {
              const hwBackends = goDesktopHardwareBackends(selectedDevice()?.desktop?.encoderBackends);
              const hwLabel = hwBackends.length > 0
                ? `${t("desktop.encoderH264HW")} (${hwBackends.join("/")})`
                : t("desktop.encoderH264HW");
              const hasWebCodecs = typeof VideoDecoder === "function";
              return (
                <>
                  <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
                    <span>{t("desktop.encoder")}</span>
                    <Select
                      value={settings.encoderBackend}
                      onValueChange={(v) => {
                        forcedFormatRef.current = null;
                        updateSettings({ encoderBackend: v });
                        saveDesktopSettings();
                        scheduleReconnectIfActive();
                      }}
                    >
                      <SelectTrigger aria-label={t("desktop.encoder")} className="h-7 w-auto text-xs">
                        <SelectValue />
                      </SelectTrigger>
                      <SelectContent>
                        <SelectItem value="auto">{t("desktop.modeAuto")}</SelectItem>
                        <SelectItem value="hardware">{hwLabel}</SelectItem>
                        <SelectItem value="cpu">{t("desktop.encoderH264CPU")}</SelectItem>
                        <SelectItem value="mjpeg">{t("desktop.encoderMJPEG")}</SelectItem>
                      </SelectContent>
                    </Select>
                  </label>
                  <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
                    <span>{t("desktop.decoder")}</span>
                    <Select
                      value={settings.decoderMode}
                      onValueChange={(v) => {
                        forcedFormatRef.current = null;
                        updateSettings({ decoderMode: v });
                        saveDesktopSettings();
                        scheduleReconnectIfActive();
                      }}
                    >
                      <SelectTrigger aria-label={t("desktop.decoder")} className="h-7 w-auto text-xs">
                        <SelectValue />
                      </SelectTrigger>
                      <SelectContent>
                        <SelectItem value="auto">{t("desktop.modeAuto")}</SelectItem>
                        <SelectItem value="webcodecs-hw" disabled={!hasWebCodecs}>{t("desktop.decoderWebCodecsHW")}</SelectItem>
                        <SelectItem value="webcodecs-sw" disabled={!hasWebCodecs}>{t("desktop.decoderWebCodecsSW")}</SelectItem>
                        <SelectItem value="mjpeg">{t("desktop.decoderMJPEG")}</SelectItem>
                      </SelectContent>
                    </Select>
                  </label>
                </>
              );
            })()}
            <div className="flex min-w-0 flex-wrap items-center gap-x-3 gap-y-2">
              <label className="inline-flex items-center gap-1 whitespace-nowrap">
                <span>{t("desktop.fps")}</span>
                <Input
                  type="number"
                  min={1}
                  max={240}
                  value={settings.fps}
                  onChange={(e) => updateSettings({ fps: e.target.value })}
                  onBlur={() => {
                    updateSettings({ fps: String(desktopStreamRates(settings.fps, settings.quality).fps) });
                    saveDesktopSettings();
                    scheduleReconnectIfActive();
                  }}
                  className="h-7 w-16 px-2 text-xs"
                />
              </label>
              <label className="inline-flex items-center gap-1 whitespace-nowrap">
                <span>{t("desktop.quality")}</span>
                <Input
                  type="number"
                  min={1}
                  max={100}
                  value={settings.quality}
                  onChange={(e) => updateSettings({ quality: e.target.value })}
                  onBlur={() => {
                    updateSettings({ quality: String(desktopStreamRates(settings.fps, settings.quality).quality) });
                    saveDesktopSettings();
                    scheduleReconnectIfActive();
                  }}
                  className="h-7 w-16 px-2 text-xs"
                />
              </label>
              <fieldset
                disabled={settings.mode !== "manual"}
                aria-label={t("desktop.modeManual")}
                className={cn(
                  "flex min-w-0 flex-wrap items-center gap-x-3 gap-y-2",
                  settings.mode !== "manual" && "opacity-45",
                )}
              >
                <label className="inline-flex items-center gap-1 whitespace-nowrap">
                  <span>{t("desktop.maxWidth")}</span>
                  <Input
                    type="number"
                    min={0}
                    max={15360}
                    placeholder="0"
                    value={settings.maxWidth}
                    onChange={(e) => updateSettings({ maxWidth: e.target.value })}
                    onBlur={() => {
                      updateSettings({ maxWidth: String(clampInt(settings.maxWidth, 0, 15360, 0)) });
                      saveDesktopSettings();
                      scheduleReconnectIfActive();
                    }}
                    className="h-7 w-20 px-2 text-xs"
                  />
                </label>
                <label className="inline-flex items-center gap-1 whitespace-nowrap">
                  <span>{t("desktop.maxHeight")}</span>
                  <Input
                    type="number"
                    min={0}
                    max={8640}
                    placeholder="0"
                    value={settings.maxHeight}
                    onChange={(e) => updateSettings({ maxHeight: e.target.value })}
                    onBlur={() => {
                      updateSettings({ maxHeight: String(clampInt(settings.maxHeight, 0, 8640, 0)) });
                      saveDesktopSettings();
                      scheduleReconnectIfActive();
                    }}
                    className="h-7 w-20 px-2 text-xs"
                  />
                </label>
              </fieldset>
            </div>
          </>
        )}

        {connMode === "airhand" && (
          <>
            {airhandDisplays.length > 0 && (
              <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
                <span>{t("desktop.source")}</span>
                <Select value={airhandDisplay} onValueChange={setAirhandDisplay}>
                  <SelectTrigger aria-label={t("desktop.source")} className="h-7 w-auto max-w-48 text-xs">
                    <SelectValue />
                  </SelectTrigger>
                  <SelectContent>
                    {airhandDisplays.map((d) => (
                      <SelectItem key={d.id} value={d.id}>
                        {d.label || d.id}
                      </SelectItem>
                    ))}
                  </SelectContent>
                </Select>
              </label>
            )}
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>帧率</span>
              <Select value={String(airhandFps)} onValueChange={(v) => setAirhandFps(Number(v))}>
                <SelectTrigger aria-label="Airhand FPS" className="h-7 w-auto text-xs">
                  <SelectValue />
                </SelectTrigger>
                <SelectContent>
                  <SelectItem value="30">30 FPS</SelectItem>
                  <SelectItem value="60">60 FPS</SelectItem>
                  <SelectItem value="120">120 FPS</SelectItem>
                </SelectContent>
              </Select>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>码率</span>
              <Select
                value={String(airhandBitrateKbps)}
                onValueChange={(v) => setAirhandBitrateKbps(Number(v))}
              >
                <SelectTrigger aria-label="Airhand Bitrate" className="h-7 w-auto text-xs">
                  <SelectValue />
                </SelectTrigger>
                <SelectContent>
                  <SelectItem value="2000">2 Mbps</SelectItem>
                  <SelectItem value="4000">4 Mbps</SelectItem>
                  <SelectItem value="8000">8 Mbps</SelectItem>
                  <SelectItem value="12000">12 Mbps</SelectItem>
                  <SelectItem value="20000">20 Mbps</SelectItem>
                </SelectContent>
              </Select>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <Switch checked={airhandAdaptive} onCheckedChange={setAirhandAdaptive} />
              <span>自适应码率</span>
            </label>
            <Button
              size="sm"
              variant="outline"
              className="h-7 gap-1 text-xs"
              onClick={() => airhandApiRef.current?.requestKeyframe()}
            >
              <Icon name="RefreshCw" className="size-3" />
              <span>刷新关键帧</span>
            </Button>
          </>
        )}

        {isGpuDevice && connMode !== "airhand" && (
          <>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>{t("desktop.source")}</span>
              <Select
                value={settings.gpuSource}
                onValueChange={(v) => {
                  updateSettings({ gpuSource: v });
                  gpuSendConfig();
                }}
              >
                <SelectTrigger aria-label={t("desktop.source")} className="h-7 w-auto max-w-48 text-xs">
                  <SelectValue placeholder={t("desktop.gpu.loadingSources")} />
                </SelectTrigger>
                <SelectContent>
                  {gpuSourceNames === null ? (
                    <SelectItem value="__loading" disabled>
                      {t("desktop.gpu.loadingSources")}
                    </SelectItem>
                  ) : gpuSourceNames.length === 0 ? (
                    <SelectItem value="__none" disabled>
                      {t("desktop.gpu.noSourcesOption")}
                    </SelectItem>
                  ) : (
                    gpuSourceNames.map((name, index) => (
                      <SelectItem key={index} value={String(index)}>
                        {name}
                      </SelectItem>
                    ))
                  )}
                </SelectContent>
              </Select>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>{t("desktop.gpu.video")}</span>
              <Select
                value={settings.gpuEncoder}
                onValueChange={(v) => {
                  updateSettings({ gpuEncoder: v });
                  gpuSendConfig();
                }}
              >
                <SelectTrigger aria-label={t("desktop.gpu.video")} className="h-7 w-auto text-xs">
                  <SelectValue />
                </SelectTrigger>
                <SelectContent>
                  {gpuEncoderOptions.map((o) => (
                    <SelectItem key={o.value} value={o.value}>
                      {o.label || (o.value === "auto" ? t("desktop.gpu.auto") : o.value)}
                    </SelectItem>
                  ))}
                </SelectContent>
              </Select>
            </label>
            <Button
              size="sm"
              variant="outline"
              className="h-7 text-xs"
              onClick={() => gpuSend("GetCapturableList")}
            >
              {t("desktop.gpu.refreshSources")}
            </Button>
            <Button
              size="sm"
              variant="outline"
              className="h-7 text-xs"
              aria-expanded={settings.gpuAdvancedOpen}
              onClick={() => {
                updateSettings({ gpuAdvancedOpen: !settingsRef.current.gpuAdvancedOpen });
                saveGpuDesktopSettings();
              }}
            >
              {t("desktop.gpu.advanced")}
            </Button>
          </>
        )}

        <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
          <Switch
            checked={settings.control}
            disabled={controlDisabled}
            onCheckedChange={onControlChange}
          />
          <span>{t("desktop.control")}</span>
        </label>
        <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
          <Switch checked={settings.showCursor} onCheckedChange={onShowCursorChange} />
          <span>{t("desktop.showCursor")}</span>
        </label>
        <label className="inline-flex items-center gap-1.5 whitespace-nowrap" title={t("desktop.pointerLockHint")}>
          <Switch
            checked={settings.pointerLock}
            onCheckedChange={(checked) => {
              updateSettings({ pointerLock: checked, ...(checked ? { globalMouse: false } : {}) });
              saveDesktopSettings();
            }}
          />
          <span>{t("desktop.pointerLock")}</span>
        </label>
        <label className="inline-flex items-center gap-1.5 whitespace-nowrap" title={t("desktop.globalMouseHint")}>
          <Switch
            checked={settings.globalMouse}
            onCheckedChange={(checked) => {
              updateSettings({ globalMouse: checked, ...(checked ? { pointerLock: false } : {}) });
              saveDesktopSettings();
            }}
          />
          <span>{t("desktop.globalMouse")}</span>
        </label>


        {!isGpuDevice && (
          <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
            <span>{t("desktop.inputBackend")}</span>
            <Select
              value={settings.inputBackend}
              disabled={inputDisabled}
              onValueChange={(v) => {
                updateSettings({ inputBackend: v });
                saveDesktopSettings();
                scheduleReconnectIfActive();
              }}
            >
              <SelectTrigger aria-label={t("desktop.inputBackend")} className="h-7 w-auto max-w-48 text-xs">
                <SelectValue />
              </SelectTrigger>
              <SelectContent>
                {inputOptions.map((o) => (
                  <SelectItem key={o.value} value={o.value}>
                    {o.label || (o.value === "auto" ? t("desktop.inputAuto") : o.value)}
                  </SelectItem>
                ))}
              </SelectContent>
            </Select>
          </label>
        )}

        <DesktopScaleControl mode={scaleMode} onChange={handleScaleModeChange} />

        <Button size="sm" variant="outline" className="h-7 text-xs" onClick={syncVNCSettings}>
          {t("desktop.syncVNC")}
        </Button>
        <Button size="sm" variant="outline" className="h-7 gap-1 text-xs" onClick={saveScreenshot}>
          <DesktopSvgIcon name="camera" size={13} />
          <span>{t("desktop.screenshot")}</span>
        </Button>
        <Button size="sm" variant="outline" className="h-7 gap-1 text-xs" onClick={toggleFullscreen}>
          <DesktopSvgIcon name={isFullscreen ? "minimize" : "maximize"} size={13} />
          <span>{t("desktop.fullscreen")}</span>
        </Button>

        <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
          <span>{t("desktop.clipboardSync")}</span>
          <Select
            value={settings.clipboardMode}
            disabled={!clipCaps}
            onValueChange={(v) => {
              updateSettings({ clipboardMode: v });
              saveDesktopSettings();
              startClipboardSync();
            }}
          >
            <SelectTrigger aria-label={t("desktop.clipboardSync")} className="h-7 w-auto max-w-48 text-xs">
              <SelectValue />
            </SelectTrigger>
            <SelectContent>
              <SelectItem value="off">{t("desktop.clipboardOff")}</SelectItem>
              <SelectItem value="remote-to-local">{t("desktop.clipboardRemoteToLocal")}</SelectItem>
              <SelectItem value="local-to-remote">{t("desktop.clipboardLocalToRemote")}</SelectItem>
              <SelectItem value="bidirectional">{t("desktop.clipboardBidirectional")}</SelectItem>
            </SelectContent>
          </Select>
        </label>
        {clipStatus && (
          <span className="text-xs text-muted-foreground" aria-live="polite">
            {clipStatus}
          </span>
        )}

        {isGpuDevice && settings.gpuAdvancedOpen && (
          <div className="flex w-full flex-wrap items-center gap-x-3 gap-y-2 border-t border-border-seam pt-2">
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <Switch
                checked={settings.gpuEnableVideo}
                onCheckedChange={(v) => {
                  updateSettings({ gpuEnableVideo: v });
                  updateGpuRangeLabels();
                  saveGpuDesktopSettings();
                  gpuSendConfig();
                }}
              />
              <span>{t("desktop.gpu.video")}</span>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <Switch
                checked={settings.gpuLowLatency}
                onCheckedChange={(v) => {
                  updateSettings({ gpuLowLatency: v });
                  saveGpuDesktopSettings();
                  gpuSendConfig();
                }}
              />
              <span>{t("desktop.gpu.lowLatency")}</span>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <Switch
                checked={settings.gpuStretch}
                onCheckedChange={(v) => {
                  updateSettings({ gpuStretch: v });
                  saveGpuDesktopSettings();
                  gpuSendConfig();
                }}
              />
              <span>{t("desktop.gpu.stretch")}</span>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <Switch
                checked={settings.gpuEnableMouse}
                onCheckedChange={(v) => {
                  updateSettings({ gpuEnableMouse: v });
                  saveGpuDesktopSettings();
                  gpuSendConfig();
                }}
              />
              <span>{t("desktop.gpu.mouse")}</span>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <Switch
                checked={settings.gpuEnablePen}
                onCheckedChange={(v) => {
                  updateSettings({ gpuEnablePen: v });
                  saveGpuDesktopSettings();
                  gpuSendConfig();
                }}
              />
              <span>{t("desktop.gpu.pen")}</span>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <Switch
                checked={settings.gpuEnableTouch}
                onCheckedChange={(v) => {
                  updateSettings({ gpuEnableTouch: v });
                  saveGpuDesktopSettings();
                  gpuSendConfig();
                }}
              />
              <span>{t("desktop.gpu.touch")}</span>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>{t("desktop.gpu.resolution")}</span>
              <input
                type="range"
                min={0}
                max={4}
                step={0.05}
                value={settings.gpuScale}
                onChange={(e) => {
                  updateSettings({ gpuScale: e.target.value });
                  updateGpuRangeLabels();
                  saveGpuDesktopSettings();
                }}
                onPointerUp={gpuSendConfig}
                onKeyUp={gpuSendConfig}
                className="w-28 accent-primary"
              />
              <output className="min-w-10 text-foreground">{gpuScaleOut}</output>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>{t("desktop.gpu.frameRate")}</span>
              <input
                type="range"
                min={0}
                max={240}
                step={1}
                value={settings.gpuFrameRate}
                onChange={(e) => {
                  updateSettings({ gpuFrameRate: e.target.value });
                  updateGpuRangeLabels();
                  saveGpuDesktopSettings();
                }}
                onPointerUp={gpuSendConfig}
                onKeyUp={gpuSendConfig}
                className="w-28 accent-primary"
              />
              <output className="min-w-8 text-foreground">{gpuFrameRateOut}</output>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>{t("desktop.gpu.pointerInput")}</span>
              <Select
                value={settings.gpuPointerBackend}
                onValueChange={(v) => {
                  updateSettings({ gpuPointerBackend: v });
                  saveGpuDesktopSettings();
                  gpuSendConfig();
                }}
              >
                <SelectTrigger aria-label={t("desktop.gpu.pointerInput")} className="h-7 w-auto max-w-48 text-xs">
                  <SelectValue />
                </SelectTrigger>
                <SelectContent>
                  {gpuPointerOptions.map((o) => (
                    <SelectItem key={o.value} value={o.value}>
                      {o.label || (o.value === "auto" ? t("desktop.gpu.auto") : o.value)}
                    </SelectItem>
                  ))}
                </SelectContent>
              </Select>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>{t("desktop.gpu.keyboardInput")}</span>
              <Select
                value={settings.gpuKeyboardBackend}
                onValueChange={(v) => {
                  updateSettings({ gpuKeyboardBackend: v });
                  saveGpuDesktopSettings();
                  gpuSendConfig();
                }}
              >
                <SelectTrigger aria-label={t("desktop.gpu.keyboardInput")} className="h-7 w-auto max-w-48 text-xs">
                  <SelectValue />
                </SelectTrigger>
                <SelectContent>
                  {gpuKeyboardOptions.map((o) => (
                    <SelectItem key={o.value} value={o.value}>
                      {o.label || (o.value === "auto" ? t("desktop.gpu.auto") : o.value)}
                    </SelectItem>
                  ))}
                </SelectContent>
              </Select>
            </label>
            <label className="inline-flex items-center gap-1.5 whitespace-nowrap">
              <span>{t("desktop.gpu.minPressure")}</span>
              <input
                type="range"
                min={0}
                max={1}
                step={0.01}
                value={settings.gpuMinPressure}
                onChange={(e) => {
                  updateSettings({ gpuMinPressure: e.target.value });
                  saveGpuDesktopSettings();
                }}
                onPointerUp={gpuSendConfig}
                onKeyUp={gpuSendConfig}
                className="w-28 accent-primary"
              />
            </label>
          </div>
        )}
      </div>
      </DisclosureBody>

      {/* Stage */}
      <div
        ref={stageRef}
        className={cn(
          "relative flex min-h-0 min-w-0 flex-1 overscroll-contain",
          isFullscreen ? "bg-black p-0" : "bg-surface-recessed p-2 sm:p-3",
          connMode === "nx" || connMode === "gpu" || connMode === "airhand"
            ? "flex-col items-stretch justify-start gap-2 overflow-hidden"
            : cn(
                "overflow-auto",
                scaleMode === "actual"
                  ? "items-start justify-start"
                  : "items-center justify-center",
              ),
        )}
      >
        <DesktopFullscreenBar
          visible={isFullscreen}
          deviceName={device || "Remote Desktop"}
          frameLine={
            connMode === "airhand" && airhandStats
              ? `${airhandStats.width}×${airhandStats.height} · ${airhandStats.fps} fps · ${Math.round(airhandStats.rttMs)} ms`
              : ""
          }
          controlling={controlActive}
          onToggleControl={() => {
            updateSettings({ control: !settings.control });
            saveDesktopSettings();
          }}
          scaleMode={scaleMode}
          onScaleModeChange={handleScaleModeChange}
          showAudio={connMode === "airhand"}
          audioEnabled={airhandAudio.enabled}
          audioDisabled={!airhandAudio.available}
          onToggleAudio={() => airhandApiRef.current?.setAudio(!airhandAudio.enabled)}
          showKeyframe={connMode === "airhand"}
          onRequestKeyframe={() => airhandApiRef.current?.requestKeyframe()}
          onScreenshot={saveScreenshot}
          connected={Boolean(airhandWsUrl || connMode === "gpu" || canvasShown)}
          onExitFullscreen={toggleFullscreen}
          onDisconnect={() => {
            disconnect();
            if (document.fullscreenElement && document.exitFullscreen) {
              void document.exitFullscreen();
            }
          }}
        />
        {connMode === "nx" && nxUrl && (
          <iframe
            key={nxUrl}
            title={`NX · ${device}`}
            src={nxUrl}
            allow="fullscreen; autoplay; clipboard-read; clipboard-write"
            allowFullScreen
            referrerPolicy="no-referrer"
            className="h-full w-full min-h-0 flex-1 rounded-lg border-0"
          />
        )}
        {connMode !== "nx" && connMode !== "gpu" && connMode !== "airhand" && (
          <canvas
            ref={canvasRef}
            tabIndex={0}
            aria-label={t("title.desktop")}
            className={cn(
              "bg-black outline-none focus-visible:ring-2 focus-visible:ring-ring",
              isFullscreen ? "" : "rounded-lg border border-border-seam",
              scaleMode === "fit"
                ? "h-full w-full object-contain"
                : scaleMode === "fill"
                  ? "h-full w-full object-fill"
                  : "max-w-none",
            )}
            style={{
              display: canvasShown ? "block" : "none",
              cursor: canvasCursor,
              touchAction: controlActive ? "none" : undefined,
            }}
          />
        )}
        {connMode === "airhand" && airhandWsUrl && (
          <div
            className={cn(
              "relative flex min-h-0 w-full flex-1 items-center justify-center bg-black",
              scaleMode === "actual" ? "overflow-auto" : "overflow-hidden",
              isFullscreen ? "" : "rounded-lg border border-border-seam",
            )}
          >
            <AirhandCanvas
              key={airhandSessionKey}
              wsUrl={airhandWsUrl}
              controlEnabled={controlActive}
              fit={scaleMode}
              quality={{
                fps: airhandFps,
                bitrateKbps: airhandBitrateKbps,
                adaptive: airhandAdaptive,
                drawCursor: settings.showCursor,
              }}
              selectedDisplay={airhandDisplay}
              onConnected={() => setStatus(tRef.current("desktop.connected"), "ok")}
              onDisconnected={(reason) => {
                if (!manualDisconnectRef.current) {
                  setStatus(reason || tRef.current("desktop.closed"), "warn");
                }
              }}
              onFallbackRequired={(reason) => {
                const dev = deviceRef.current;
                const sel = devicesRef.current.find((d) => d.id === dev);
                if (sel?.gpuDesktop && dev) {
                  setNxUrl("");
    setAirhandWsUrl(null);
                  setStatus(`${reason} — falling back to GPU Desktop`, "warn");
                  connectGPUDesktop(dev);
                } else {
                  setStatus(reason, "err");
                }
              }}
              onDisplays={setAirhandDisplays}
              onStats={setAirhandStats}
              onAudioStatus={setAirhandAudio}
              onClipboard={(text) => {
                void navigator.clipboard?.writeText(text).catch(() => {});
              }}
              onReadyApi={(api) => {
                airhandApiRef.current = api;
              }}
            />
          </div>
        )}
        {connMode === "gpu" && (
          <div
            ref={viewerRef}
            className="relative min-h-0 w-full flex-1 overflow-hidden rounded-lg border border-border-seam bg-black"
          >
            <video
              ref={videoRef}
              autoPlay
              muted
              playsInline
              className="block h-full w-full bg-black"
              style={{ objectFit: gpuObjectFit, display: gpuDisplay === "video" ? "block" : "none" }}
            />
            <canvas
              ref={gpuCanvasRef}
              className="block h-full w-full bg-black"
              style={{ objectFit: gpuObjectFit, display: gpuDisplay === "canvas" ? "block" : "none" }}
            />
            <div
              ref={overlayRef}
              tabIndex={0}
              aria-label={t("title.desktop")}
              className="absolute inset-0 touch-none outline-none focus-visible:ring-2 focus-visible:ring-inset focus-visible:ring-ring"
              style={{ cursor: controlActive ? "crosshair" : undefined }}
            />
            {gpuEmpty && (
              <div
                className="pointer-events-none absolute inset-0 flex flex-col items-center justify-center p-6 text-center leading-loose text-white/75"
                style={{
                  background:
                    "radial-gradient(circle at center, color-mix(in oklab, var(--timeline-accent) 18%, transparent), transparent 48%)",
                }}
              >
                <strong className="mb-1 text-base text-white">{gpuEmpty.title}</strong>
                <span>{gpuEmpty.hint}</span>
              </div>
            )}
          </div>
        )}
        {connMode !== "nx" && connMode !== "gpu" && !canvasShown && (
          <div className="text-center leading-loose text-muted-foreground">
            {!connMode && status.text && status.text !== t("desktop.idle") ? status.text : t("desktop.empty")}
          </div>
        )}
      </div>
      {connMode !== "nx" && <DesktopSessionBar
        controlling={controlActive && sessionReady && !controlDisabled}
        onReleaseControl={() => onControlChange(false)}
        info={sessionInfo}
        frame={frameInfo}
        t={t}
      />}
    </div>
  );
}

/* ── Single-pane wrapper: the page IS the rail + desktop columns. ── */

export function DesktopPage() {
  const [selectedDevice, setSelectedDevice] = useState("");
  const seqRef = useRef(0);
  const [requests, setRequests] = useState<
    Map<number, { id: string; seq: number }>
  >(new Map());

  const requestDevice = (leafId: number, deviceId: string) => {
    setRequests((prev) =>
      new Map(prev).set(leafId, { id: deviceId, seq: ++seqRef.current }),
    );
  };

  return (
    <SplitPageShell
      storageKey="rdev.split.desktop.rail"
      selectedDevice={selectedDevice}
      onDevicePick={(id) => requestDevice(0, id)}
    >
      <DeviceDropTarget
        className="h-full min-h-0"
        onDropDevice={(id) => requestDevice(0, id)}
      >
        <DesktopSession onDeviceChange={setSelectedDevice} primary deviceRequest={requests.get(0)} />
      </DeviceDropTarget>
    </SplitPageShell>
  );
}
