import {
  desktopKeyboardRelease,
  useDesktopReconnect,
  useDesktopVideoResources,
} from "../lib/desktop-session";
import { type DesktopRTCConnection } from "../lib/desktop-webrtc";
import { DesktopCanvasInput } from "../lib/desktop-input";
import { useDesktopClipboard } from "../lib/desktop-clipboard";
import { type DesktopFrameCounters } from "../lib/desktop-gpu-video";
import {
  attachDesktopCaptureListeners,
  attachDesktopStageInput,
} from "../lib/desktop-stage-input";
import { saveDesktopScreenshot } from "../lib/desktop-shot";
import { DesktopH264Decoder } from "../lib/desktop-h264";
import {
  adaptiveDesktopSize,
  errMessage,
  type ClipCaps,
  type ConnMode,
  type DesktopCaps,
  type DesktopDevice,
  type DesktopSource,
  type SelectOption,
  type StatusCls,
} from "../lib/desktop-model";
import {
  gpuKeyMessage,
  gpuPointerTypes as readGpuPointerTypes,
} from "../lib/desktop-gpu-input";
import { DesktopSessionBar } from "../components/desktop-session-bar";
import { type DesktopScaleMode } from "../components/desktop-scale-control";
import {
  type AirhandAudioStatus,
  type AirhandDisplayInfo,
  type AirhandSessionApi,
  type AirhandStats,
} from "../components/airhand-canvas";
import { supportsWebCodecs } from "../lib/airhand/media";
import {
  computeFittedContentRect,
  detectTouchViewer,
  hostPlatformFromOS,
  loadTouchMode,
  saveTouchMode,
  type DesktopTouchAdapter,
  type DesktopTouchMode,
  type DesktopZoomState,
} from "../lib/desktop-touch";
import { useEffect, useRef, useState } from "react";
import { useSearchParams } from "react-router-dom";
import { SplitPageShell } from "../components/split-layout";
import { DeviceDropTarget } from "../components/device-rail";
import { useI18n } from "../lib/i18n";
import { apiJSON, authURL, wsURL, getDevicePassword } from "../lib/api";
import { useServerCapabilities } from "../lib/server-capabilities";
import {
  buildInputBackendOptions,
  EMPTY_PARAMS,
  GP,
  loadSettings,
  P,
  saveDesktopSettingsToStorage,
  saveGpuDesktopSettingsToStorage,
  withAutoSelectOptions,
  type DesktopProtocol,
  type Settings,
} from "./desktop/settings";
import {
  buildDesktopGpuPointerMessage,
  buildDesktopOptions,
  buildDesktopQuery,
  computeDesktopFrameInfo,
  computeGpuFrameRate,
  computeGpuMaxVideoSize,
  drawLegacyDesktopFrame,
  resolveGpuSourceSelection,
  sendGpuMessage,
} from "./desktop/stream-helpers";
import { DesktopToolbar } from "./desktop/DesktopToolbar";
import { DesktopSettingsPanel } from "./desktop/DesktopSettingsPanel";
import { DesktopStage } from "./desktop/DesktopStage";
import { connectGPUDesktopSession } from "./desktop/gpu-connection";
import { connectLegacyDesktopSession } from "./desktop/legacy-connection";

/* Port of web/desktop.html + web/src/desktop.ts (vanilla remote desktop page).
 * Both stream modes are preserved: the legacy JPEG/H264 canvas stream over
 * /desktop and the GPU stream (MSE or WebCodecs) over /gpu-desktop/<id>/ws,
 * including input control, clipboard sync and screenshots.
 * localStorage keys (rdevDesktop.* / rdevGpuDesktop.*) are unchanged. */

function DesktopSession({
  primary,
  deviceRequest,
  onDeviceChange,
}: {
  primary: boolean;
  onDeviceChange?: (device: string) => void;
  deviceRequest?: { id: string; seq: number };
}) {
  const { devicePasswordInputsHidden } = useServerCapabilities();
  const { t } = useI18n();
  const [urlParams, setUrlParams] = useSearchParams();
  const searchParams = primary ? urlParams : EMPTY_PARAMS;

  const [settingsOpen, setSettingsOpen] = useState(false);
  const [settingsState, setSettingsState] = useState<Settings>(loadSettings);
  const [device, setDeviceState] = useState("");
  useEffect(() => {
    onDeviceChange?.(device);
  }, [device, onDeviceChange]);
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
  const [desktopProtocol, setDesktopProtocol] = useState<DesktopProtocol>(() => {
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
  const [inputOptions, setInputOptions] = useState<SelectOption[]>([{ value: "auto", label: "" }]);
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
  const [touchViewer, setTouchViewer] = useState(() => detectTouchViewer());
  const [touchMode, setTouchMode] = useState<DesktopTouchMode>(() => loadTouchMode());
  const [touchZoom, setTouchZoom] = useState<DesktopZoomState>({ scale: 1, tx: 0, ty: 0 });
  const touchButtonsMaskRef = useRef(0);
  const touchLastClientRef = useRef<{ x: number; y: number }>({ x: 0.5, y: 0.5 });

  useEffect(() => {
    const sync = () => setTouchViewer(detectTouchViewer());
    const mq = window.matchMedia?.("(pointer: coarse)");
    mq?.addEventListener?.("change", sync);
    window.addEventListener("resize", sync, { passive: true });
    return () => {
      mq?.removeEventListener?.("change", sync);
      window.removeEventListener("resize", sync);
    };
  }, []);

  useEffect(() => {
    setTouchZoom({ scale: 1, tx: 0, ty: 0 });
  }, [connMode, device, settingsState.fit, settingsState.gpuStretch]);

  const toggleTouchMode = () => {
    setTouchMode((prev) => {
      const next: DesktopTouchMode = prev === "direct" ? "mouse" : "direct";
      saveTouchMode(next);
      return next;
    });
  };

  const sessionConnected = Boolean(
    (connMode === "airhand" && airhandWsUrl) ||
      connMode === "gpu" ||
      (connMode === "desktop" && canvasShown),
  );
  const touchControlsActive = Boolean(
    touchViewer && connMode !== "nx" && sessionConnected && controlActive,
  );
  const touchControlsActiveRef = useRef(touchControlsActive);
  touchControlsActiveRef.current = touchControlsActive;

  /* ── Refs ── */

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
  const pendingFrameRef = useRef<{
    data: ArrayBuffer;
    connection: number;
    socket: WebSocket | null;
  } | null>(null);
  const { reconnectTimerRef, desktopReconnectDelayRef, schedule } = useDesktopReconnect({
    manual: manualDisconnectRef,
    sequence: connSeqRef,
    mode: connModeRef,
    device: deviceRef,
  });
  const resizeTimerRef = useRef<number | undefined>(undefined);
  const lastAdaptiveSizeRef = useRef<{ width: number; height: number } | null>(null);

  const frameCountRef = useRef(0);
  const frameBytesRef = useRef(0);
  const statsStartedAtRef = useRef(0);
  const lastFrameAtRef = useRef(0);
  const currentSourceRef = useRef("");

  const h264Ref = useRef<DesktopH264Decoder | null>(null);
  const h264 = () =>
    (h264Ref.current ??= new DesktopH264Decoder(paintImage, fallbackToMjpeg));
  const [desktopInput] = useState(() => new DesktopCanvasInput());

  const {
    gpuMediaSourceRef,
    gpuMediaCleanupRef,
    gpuSourceBufferRef,
    gpuQueueRef,
    gpuVideoDecoderRef,
    gpuVideoModeRef,
    gpuNeedKeyFrameRef,
    attachMedia,
    disposeVideo,
  } = useDesktopVideoResources(videoRef);
  const gpuLastPointerRef = useRef(new Map<number, { x: number; y: number }>());
  const gpuHeldKeysRef = useRef(new Map<string, Record<string, unknown>>());
  const gpuLastStatsAtRef = useRef(0);
  const frameStatsAtRef = useRef(0);
  const gpuComposingRef = useRef(false);
  const gpuIgnoreNextTextInputRef = useRef(false);
  const gpuFrameCounters: DesktopFrameCounters = {
    count: frameCountRef,
    bytes: frameBytesRef,
    lastAt: lastFrameAtRef,
  };

  /* ── State & settings helpers ── */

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

  const saveDesktopSettings = () =>
    saveDesktopSettingsToStorage(deviceRef.current, settingsRef.current);
  const saveGpuDesktopSettings = () => saveGpuDesktopSettingsToStorage(settingsRef.current);
  const selectedDevice = (): DesktopDevice | undefined =>
    devicesRef.current.find((d) => d.id === deviceRef.current);

  const gpuMaxVideoSize = () =>
    computeGpuMaxVideoSize(settingsRef.current, selectedDevice(), viewerRef.current);
  const gpuFrameRate = () => computeGpuFrameRate(settingsRef.current, selectedDevice());
  const updateGpuRangeLabels = () => {
    const size = gpuMaxVideoSize();
    setGpuScaleOut(
      size.width === 0 || size.height === 0 ? "native" : `${size.width}×${size.height}`,
    );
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
  const desktopOptions = () =>
    buildDesktopOptions({
      settings: settingsRef.current,
      stageEl: stageRef.current,
      device: selectedDevice(),
      forcedFormat: forcedFormatRef.current,
    });
  const desktopQuery = () => buildDesktopQuery(deviceRef.current, desktopOptions());

  /* ── Option lists ── */

  const updateInputBackendOptions = (desktop: DesktopCaps) => {
    const { options, disabled, value } = buildInputBackendOptions(desktop, tRef.current);
    setInputOptions(options);
    setInputDisabled(disabled);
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
    if (current === "virtual" || current === "screen:virtual" || current === "screen:root") {
      current = "screen:all";
    }
    if (current === "primary") current = "screen:primary";
    setSourceOptions(sources);
    updateInputBackendOptions(d.desktop || {});
    const value = sources.some((s) => s.id === current) ? current : "auto";
    if (value !== settingsRef.current.source) updateSettings({ source: value });
    saveDesktopSettings();
  };

  /* ── Frame stats & canvas drawing ── */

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
    const line = computeDesktopFrameInfo({
      count: frameCountRef.current,
      bytes: frameBytesRef.current,
      startedAt: statsStartedAtRef.current,
      lastFrameAt: lastFrameAtRef.current,
      lastStatsAtRef: frameStatsAtRef,
      includeAge: true,
    });
    if (line !== null) setFrameInfo(line);
  };

  const gpuUpdateFrameInfo = () => {
    const line = computeDesktopFrameInfo({
      count: frameCountRef.current,
      bytes: frameBytesRef.current,
      startedAt: statsStartedAtRef.current,
      lastFrameAt: lastFrameAtRef.current,
      lastStatsAtRef: gpuLastStatsAtRef,
      includeAge: false,
    });
    if (line !== null) setFrameInfo(line);
  };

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
      if (wsRef.current === socket) void connect(false);
    }, 150);
  };

  const drawFrame = (data: ArrayBuffer) =>
    drawLegacyDesktopFrame(data, {
      h264Ref,
      h264,
      pendingFrameRef,
      drawingRef,
      connSeqRef,
      wsRef,
      frameCountRef,
      frameBytesRef,
      statsStartedAtRef,
      lastFrameAtRef,
      paintImage,
      updateFrameInfo,
    });

  /* ── GPU protocol helpers ── */

  const closeGPUVideo = () => {
    setGpuEncoderStatus("");
    disposeVideo();
    setGpuDisplay("none");
  };

  const gpuSend = (message: unknown) =>
    sendGpuMessage({
      ws: wsRef.current,
      rtc: rtcRef.current,
      message,
      gpuSource: settingsRef.current.gpuSource,
      gpuSourceNames: gpuSourceNamesRef.current,
      gpuRTCSourceNames: gpuRTCSourceNamesRef.current,
    });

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
    if (!list || list.length === 0) {
      setGpuSourceNames([]);
      setGpuEmpty({
        title: tRef.current("desktop.gpu.noSources"),
        hint: tRef.current("desktop.gpu.noSourcesHint"),
      });
      setStatus(tRef.current("desktop.gpu.noDesktopSource"), "err");
      return;
    }
    const value = resolveGpuSourceSelection(
      list,
      settingsRef.current.gpuSource,
      gpuSourceNamesRef.current,
    );
    setGpuSourceNames(list);
    currentSourceRef.current = list[Number(value)] || "";
    updateSettings({ gpuSource: value });
    gpuSendConfig();
  };

  const gpuSetEncoders = (options: SelectOption[]) => {
    const current =
      localStorage.getItem(GP + "encoder") || settingsRef.current.gpuEncoder || "auto";
    const { list, value } = withAutoSelectOptions(
      options,
      current,
      tRef.current("desktop.gpu.auto"),
    );
    setGpuEncoderOptions(list);
    updateSettings({ gpuEncoder: value });
  };

  const gpuSetInputCapabilities = (capabilities: {
    pointerOptions?: SelectOption[];
    keyboardOptions?: SelectOption[];
    options?: SelectOption[];
  }) => {
    const autoLabel = tRef.current("desktop.gpu.auto");
    const pointer = withAutoSelectOptions(
      capabilities.pointerOptions || capabilities.options || [],
      localStorage.getItem(GP + "pointerBackend") ||
        settingsRef.current.gpuPointerBackend ||
        "auto",
      autoLabel,
    );
    setGpuPointerOptions(pointer.list);
    updateSettings({ gpuPointerBackend: pointer.value });

    const keyboard = withAutoSelectOptions(
      capabilities.keyboardOptions || capabilities.options || [],
      localStorage.getItem(GP + "keyboardBackend") ||
        settingsRef.current.gpuKeyboardBackend ||
        "auto",
      autoLabel,
    );
    setGpuKeyboardOptions(keyboard.list);
    updateSettings({ gpuKeyboardBackend: keyboard.value });
  };

  /* ── Clipboard sync & session lifecycle ── */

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

  const scheduleDesktopReconnect = (dev: string, connID: number) => {
    schedule(dev, connID, (mode) => {
      if (mode === "gpu") connectGPUDesktop(dev, true);
      else void connect(false, true);
    });
  };

  const { desktopReleaseKeyboard, gpuReleaseKeyboard } = desktopKeyboardRelease({
    socket: wsRef,
    mode: connModeRef,
    input: desktopInput,
    held: gpuHeldKeysRef,
    sendGPU: gpuSend,
    onError: (error) => setStatus(errMessage(error), "err"),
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
    clipboard.stop();
    clipboard.setCapabilities(null);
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
    const params = new URLSearchParams();
    if (passwordRef.current) params.set("password", passwordRef.current);
    const path = `/airhand-desktop/${encodeURIComponent(dev)}/ws`;
    setAirhandWsUrl(wsURL(path + (params.toString() ? "?" + params.toString() : "")));
  }

  function connectGPUDesktop(dev: string, reconnecting = false) {
    connectGPUDesktopSession(
      {
        videoRef,
        gpuCanvasRef,
        gpuMediaSourceRef,
        gpuMediaCleanupRef,
        gpuSourceBufferRef,
        gpuQueueRef,
        gpuVideoDecoderRef,
        gpuVideoModeRef,
        gpuNeedKeyFrameRef,
        gpuFrameCounters,
        statsStartedAtRef,
        attachMedia,
        closeGPUVideo,
        setGpuDisplay,
        setGpuEmpty,
        setStatus,
        gpuUpdateFrameInfo,
        wsRef,
        rtcRef,
        rtcSessionRef,
        rtcDispatchRef,
        connSeqRef,
        manualDisconnectRef,
        remoteInputRef,
        lastCloseMsgRef,
        desktopReconnectDelayRef,
        controlPreferenceSet,
        settingsRef,
        passwordRef,
        gpuRTCSourceNamesRef,
        gpuHeldKeysRef,
        setConnMode,
        setControlDisabled,
        setControlActive,
        setCursorHidden,
        setCanvasShown,
        setGpuEncoderStatus,
        setClipboardCapabilities: clipboard.setCapabilities,
        handleRemoteClipboard: clipboard.handleRemote,
        failRemoteClipboard: clipboard.failRemote,
        stopClipboardSync: clipboard.stop,
        updateSettings,
        resetFrameStats,
        gpuSend,
        gpuSendConfig,
        gpuSetSources,
        gpuSetEncoders,
        gpuSetInputCapabilities,
        gpuReleaseKeyboard,
        selectedDevice,
        scheduleDesktopReconnect,
        t: () => tRef.current,
      },
      dev,
      reconnecting,
    );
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
      (proto === "airhand" || (proto === "auto" && (supportsWebCodecs() || !sel?.gpuDesktop)));
    if (preferAirhand) {
      connectAirhandDesktop(dev);
      return;
    }
    if (sel?.gpuDesktop) {
      connectGPUDesktop(dev);
      return;
    }
    connectLegacyDesktopSession(
      {
        wsRef,
        rtcRef,
        rtcSessionRef,
        connSeqRef,
        remoteInputRef,
        lastCloseMsgRef,
        forcedFormatRef,
        desktopReconnectDelayRef,
        controlPreferenceSet,
        currentSourceRef,
        settingsRef,
        passwordRef,
        canvasRef,
        h264Ref,
        h264,
        desktopInput,
        desktopOptions,
        desktopQuery,
        setConnMode,
        setPassword,
        setStatus,
        setSessionReady,
        setCanvasShown,
        setControlDisabled,
        setControlActive,
        setCursorHidden,
        setSessionInfo,
        setClipboardCapabilities: clipboard.setCapabilities,
        handleRemoteClipboard: clipboard.handleRemote,
        failRemoteClipboard: clipboard.failRemote,
        stopClipboardSync: clipboard.stop,
        updateSettings,
        saveDesktopSettings,
        resetFrameStats,
        updateFrameInfo,
        drawFrame,
        fallbackToMjpeg,
        desktopReleaseKeyboard,
        scheduleDesktopReconnect,
        t: () => tRef.current,
      },
      dev,
      sel,
    );
  }

  const scheduleReconnectIfActive = () => {
    if (!wsRef.current) return;
    if (connModeRef.current === "gpu") {
      gpuSendConfig();
      return;
    }
    clearTimeout(reconnectTimerRef.current);
    reconnectTimerRef.current = window.setTimeout(() => void connect(false), 150);
  };

  const scheduleAdaptiveReconnect = () => {
    if (!wsRef.current) return;
    clearTimeout(resizeTimerRef.current);
    resizeTimerRef.current = window.setTimeout(() => {
      if (!wsRef.current) return;
      if (connModeRef.current === "gpu") {
        const next = gpuMaxVideoSize();
        const last = lastAdaptiveSizeRef.current;
        if (last && Math.abs(next.width - last.width) < 64 && Math.abs(next.height - last.height) < 64) {
          return;
        }
        lastAdaptiveSizeRef.current = next;
        gpuSendConfig();
        return;
      }
      if (settingsRef.current.mode !== "auto") return;
      const next = adaptiveSize();
      const last = lastAdaptiveSizeRef.current;
      if (last && Math.abs(next.width - last.width) < 64 && Math.abs(next.height - last.height) < 64) {
        return;
      }
      lastAdaptiveSizeRef.current = next;
      void connect(false);
    }, 300);
  };

  /* ── Actions, fullscreen & GPU input ── */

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
    if (next === "actual") updateSettings({ fit: "actual", gpuStretch: false });
    else if (next === "fill") updateSettings({ fit: "fit", gpuStretch: true });
    else updateSettings({ fit: "fit", gpuStretch: false });
    saveDesktopSettings();
  };

  useEffect(() => {
    const onFsChange = () => {
      const active = Boolean(
        document.fullscreenElement &&
          stageRef.current &&
          document.fullscreenElement === stageRef.current,
      );
      setIsFullscreen(active);
      if (!active) airhandApiRef.current?.sendKeyCombo?.([]);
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
      void stageRef.current
        .requestFullscreen()
        .then(() => {
          const surface =
            connModeRef.current === "gpu"
              ? overlayRef.current
              : connModeRef.current === "airhand"
                ? airhandApiRef.current?.canvas
                : canvasRef.current;
          surface?.focus({ preventScroll: true });
        })
        .catch(() => {});
    }
  };

  const gpuPointerMessage = (
    event: PointerEvent,
    eventType = event.type,
    point?: { x: number; y: number },
  ) =>
    buildDesktopGpuPointerMessage({
      event,
      eventType,
      point,
      overlayRef,
      gpuCanvasRef,
      videoRef,
      gpuVideoMode: gpuVideoModeRef.current,
      settings: settingsRef.current,
      lastPointerMap: gpuLastPointerRef.current,
    });

  const gpuTextInput = (text: string | null) => {
    if (
      !text ||
      connModeRef.current !== "gpu" ||
      !settingsRef.current.control ||
      !remoteInputRef.current
    ) {
      return;
    }
    gpuSend({ TextInputEvent: { text } });
  };

  const gpuInputAllowed = () =>
    connModeRef.current === "gpu" && settingsRef.current.control && remoteInputRef.current;

  /* ── Native stage/window listeners & device loading ── */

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
    pollClipboardSync: clipboard.poll,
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
    pollClipboardSync: clipboard.poll,
    scheduleAdaptiveReconnect,
    updateGpuRangeLabels,
  };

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
        ignoreTouchPointers: () => touchControlsActiveRef.current,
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
        if (chosen) void connect();
      })
      .catch((e) => setStatus(errMessage(e), "err"));
    return () => {
      cancelled = true;
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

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

  useEffect(() => {
    if (!deviceRequest) return;
    setDevice(deviceRequest.id);
    void connect();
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

  const touchAdapterRef = useRef<DesktopTouchAdapter | null>(null);
  touchAdapterRef.current = {
    getContentRect: () => {
      const mode = connModeRef.current;
      if (mode === "airhand") {
        const c = airhandApiRef.current?.canvas ?? null;
        return computeFittedContentRect(c, c?.width ?? 0, c?.height ?? 0, scaleMode);
      }
      if (mode === "gpu") {
        const useCanvas = gpuVideoModeRef.current === "webcodecs";
        const mediaEl = useCanvas ? gpuCanvasRef.current : videoRef.current;
        const nw = useCanvas
          ? gpuCanvasRef.current?.width ?? 0
          : videoRef.current?.videoWidth ?? 0;
        const nh = useCanvas
          ? gpuCanvasRef.current?.height ?? 0
          : videoRef.current?.videoHeight ?? 0;
        return computeFittedContentRect(mediaEl ?? overlayRef.current, nw, nh, scaleMode);
      }
      if (mode === "desktop") {
        const c = canvasRef.current;
        return computeFittedContentRect(c, c?.width ?? 0, c?.height ?? 0, scaleMode);
      }
      return null;
    },
    movePointer: (x, y, mods) => {
      const mode = connModeRef.current;
      if (mode === "airhand") {
        airhandApiRef.current?.sendPointerMove(x, y);
        return;
      }
      if (mode === "gpu") {
        const prev = touchLastClientRef.current;
        touchLastClientRef.current = { x, y };
        gpuSend({
          PointerEvent: {
            event_type: "pointermove",
            pointer_id: 1,
            timestamp: Math.round(performance.now() * 1000),
            is_primary: true,
            pointer_type: "mouse",
            button: 0,
            buttons: touchButtonsMaskRef.current,
            x,
            y,
            movement_x: Math.round((x - prev.x) * 1000),
            movement_y: Math.round((y - prev.y) * 1000),
            pressure: touchButtonsMaskRef.current ? 0.5 : 0,
            tilt_x: 0,
            tilt_y: 0,
            twist: 0,
            width: 0.01,
            height: 0.01,
          },
        });
        return;
      }
      if (mode === "desktop") {
        const ws = wsRef.current;
        const c = canvasRef.current;
        if (!ws || ws.readyState !== WebSocket.OPEN || !c || !c.width || !c.height) return;
        ws.send(
          JSON.stringify({
            op: "input",
            inputType: "mouse_move",
            x: Math.max(0, Math.min(c.width - 1, Math.round(x * (c.width - 1)))),
            y: Math.max(0, Math.min(c.height - 1, Math.round(y * (c.height - 1)))),
            pointerType: "mouse",
            pointerId: 1,
            pressure: touchButtonsMaskRef.current ? 0.5 : 0,
            button: -1,
            ctrlKey: mods.ctrl,
            altKey: mods.alt,
            shiftKey: mods.shift,
            metaKey: mods.meta,
          }),
        );
      }
    },
    buttonDown: (button, x, y, mods) => {
      const bit = button === 2 ? 2 : button === 1 ? 4 : 1;
      touchButtonsMaskRef.current |= bit;
      const mode = connModeRef.current;
      if (mode === "airhand") {
        const name = button === 2 ? "right" : button === 1 ? "middle" : "left";
        airhandApiRef.current?.sendPointerButton(name, true, x, y);
        return;
      }
      if (mode === "gpu") {
        touchLastClientRef.current = { x, y };
        gpuSend({
          PointerEvent: {
            event_type: "pointerdown",
            pointer_id: 1,
            timestamp: Math.round(performance.now() * 1000),
            is_primary: true,
            pointer_type: "mouse",
            button: bit,
            buttons: touchButtonsMaskRef.current,
            x,
            y,
            movement_x: 0,
            movement_y: 0,
            pressure: 0.5,
            tilt_x: 0,
            tilt_y: 0,
            twist: 0,
            width: 0.01,
            height: 0.01,
          },
        });
        return;
      }
      if (mode === "desktop") {
        const ws = wsRef.current;
        const c = canvasRef.current;
        if (!ws || ws.readyState !== WebSocket.OPEN || !c || !c.width || !c.height) return;
        ws.send(
          JSON.stringify({
            op: "input",
            inputType: "mouse_down",
            x: Math.max(0, Math.min(c.width - 1, Math.round(x * (c.width - 1)))),
            y: Math.max(0, Math.min(c.height - 1, Math.round(y * (c.height - 1)))),
            pointerType: "mouse",
            pointerId: 1,
            pressure: 0.5,
            button,
            ctrlKey: mods.ctrl,
            altKey: mods.alt,
            shiftKey: mods.shift,
            metaKey: mods.meta,
          }),
        );
      }
    },
    buttonUp: (button, x, y, mods) => {
      const bit = button === 2 ? 2 : button === 1 ? 4 : 1;
      touchButtonsMaskRef.current &= ~bit;
      const mode = connModeRef.current;
      if (mode === "airhand") {
        const name = button === 2 ? "right" : button === 1 ? "middle" : "left";
        airhandApiRef.current?.sendPointerButton(name, false, x, y);
        return;
      }
      if (mode === "gpu") {
        touchLastClientRef.current = { x, y };
        gpuSend({
          PointerEvent: {
            event_type: "pointerup",
            pointer_id: 1,
            timestamp: Math.round(performance.now() * 1000),
            is_primary: true,
            pointer_type: "mouse",
            button: bit,
            buttons: touchButtonsMaskRef.current,
            x,
            y,
            movement_x: 0,
            movement_y: 0,
            pressure: 0,
            tilt_x: 0,
            tilt_y: 0,
            twist: 0,
            width: 0.01,
            height: 0.01,
          },
        });
        return;
      }
      if (mode === "desktop") {
        const ws = wsRef.current;
        const c = canvasRef.current;
        if (!ws || ws.readyState !== WebSocket.OPEN || !c || !c.width || !c.height) return;
        ws.send(
          JSON.stringify({
            op: "input",
            inputType: "mouse_up",
            x: Math.max(0, Math.min(c.width - 1, Math.round(x * (c.width - 1)))),
            y: Math.max(0, Math.min(c.height - 1, Math.round(y * (c.height - 1)))),
            pointerType: "mouse",
            pointerId: 1,
            pressure: 0,
            button,
            ctrlKey: mods.ctrl,
            altKey: mods.alt,
            shiftKey: mods.shift,
            metaKey: mods.meta,
          }),
        );
      }
    },
    wheel: (dx, dy, x, y, mods) => {
      const mode = connModeRef.current;
      if (mode === "airhand") {
        airhandApiRef.current?.sendWheel(dx, dy);
        return;
      }
      if (mode === "gpu") {
        gpuSend({
          WheelEvent: {
            dx: Math.round(dx),
            dy: -Math.round(dy),
            timestamp: Math.round(performance.now() * 1000),
          },
        });
        return;
      }
      if (mode === "desktop") {
        const ws = wsRef.current;
        const c = canvasRef.current;
        if (!ws || ws.readyState !== WebSocket.OPEN || !c || !c.width || !c.height) return;
        const deltaX = Math.trunc(dx);
        const deltaY = Math.trunc(dy);
        if (!deltaX && !deltaY) return;
        ws.send(
          JSON.stringify({
            op: "input",
            inputType: "wheel",
            x: Math.max(0, Math.min(c.width - 1, Math.round(x * (c.width - 1)))),
            y: Math.max(0, Math.min(c.height - 1, Math.round(y * (c.height - 1)))),
            deltaX,
            deltaY,
            ctrlKey: mods.ctrl,
            altKey: mods.alt,
            shiftKey: mods.shift,
            metaKey: mods.meta,
          }),
        );
      }
    },
    keyDown: (code, key, mods) => {
      const mode = connModeRef.current;
      if (mode === "airhand") {
        airhandApiRef.current?.sendKey(code, key, true);
        return;
      }
      if (mode === "gpu") {
        gpuSend({
          KeyboardEvent: {
            event_type: "down",
            code,
            key,
            location: 0,
            alt: mods.alt,
            ctrl: mods.ctrl,
            shift: mods.shift,
            meta: mods.meta,
          },
        });
        return;
      }
      if (mode === "desktop") {
        const ws = wsRef.current;
        if (!ws || ws.readyState !== WebSocket.OPEN) return;
        ws.send(
          JSON.stringify({
            op: "input",
            inputType: "key_down",
            key,
            code,
            ctrlKey: mods.ctrl,
            altKey: mods.alt,
            shiftKey: mods.shift,
            metaKey: mods.meta,
          }),
        );
      }
    },
    keyUp: (code, key, mods) => {
      const mode = connModeRef.current;
      if (mode === "airhand") {
        airhandApiRef.current?.sendKey(code, key, false);
        return;
      }
      if (mode === "gpu") {
        gpuSend({
          KeyboardEvent: {
            event_type: "up",
            code,
            key,
            location: 0,
            alt: mods.alt,
            ctrl: mods.ctrl,
            shift: mods.shift,
            meta: mods.meta,
          },
        });
        return;
      }
      if (mode === "desktop") {
        const ws = wsRef.current;
        if (!ws || ws.readyState !== WebSocket.OPEN) return;
        ws.send(
          JSON.stringify({
            op: "input",
            inputType: "key_up",
            key,
            code,
            ctrlKey: mods.ctrl,
            altKey: mods.alt,
            shiftKey: mods.shift,
            metaKey: mods.meta,
          }),
        );
      }
    },
    sendText: (text) => {
      if (!text) return;
      const mode = connModeRef.current;
      if (mode === "airhand") {
        airhandApiRef.current?.sendText(text);
        return;
      }
      if (mode === "gpu") {
        gpuTextInput(text);
        return;
      }
      if (mode === "desktop") {
        const ws = wsRef.current;
        if (!ws || ws.readyState !== WebSocket.OPEN) return;
        for (const ch of text) {
          ws.send(
            JSON.stringify({
              op: "input",
              inputType: "key_down",
              key: ch,
              code: "",
              ctrlKey: false,
              altKey: false,
              shiftKey: false,
              metaKey: false,
            }),
          );
          ws.send(
            JSON.stringify({
              op: "input",
              inputType: "key_up",
              key: ch,
              code: "",
              ctrlKey: false,
              altKey: false,
              shiftKey: false,
              metaKey: false,
            }),
          );
        }
      }
    },
  };

  const currentDesktopDevice = devices.find((d) => d.id === device);
  const hostPlatform = hostPlatformFromOS(
    currentDesktopDevice?.desktop?.platform || currentDesktopDevice?.os,
  );

  const gpuObjectFit =
    settings.fit === "actual" ? "none" : settings.gpuStretch ? "fill" : "contain";
  const canvasCursor = cursorHidden ? "none" : controlActive ? "crosshair" : undefined;

  return (
    <div className="page-workspace overflow-hidden">
      <DesktopToolbar
        device={device}
        deviceInfo={currentDesktopDevice}
        password={password}
        devicePasswordInputsHidden={devicePasswordInputsHidden}
        connMode={connMode}
        settingsOpen={settingsOpen}
        isAirhandDevice={isAirhandDevice}
        isGpuDevice={isGpuDevice}
        desktopProtocol={desktopProtocol}
        airhandAudio={airhandAudio}
        airhandStats={airhandStats}
        status={status}
        gpuEnableVideo={settings.gpuEnableVideo}
        gpuEncoderStatus={gpuEncoderStatus}
        touchViewer={touchViewer}
        touchMode={touchMode}
        onToggleTouchMode={toggleTouchMode}
        onPasswordChange={(val) => {
          passwordRef.current = val;
          setPassword(val);
        }}
        onConnect={() => void connect()}
        onDisconnect={() => disconnect()}
        onToggleSettings={() => setSettingsOpen((open) => !open)}
        onProtocolChange={(next) => {
          setDesktopProtocol(next);
          desktopProtocolRef.current = next;
          localStorage.setItem(P + "protocol", next);
          if (connModeRef.current) void connect();
        }}
        onToggleAirhandAudio={() => airhandApiRef.current?.setAudio(!airhandAudio.enabled)}
        t={t}
      />

      <DesktopSettingsPanel
        open={settingsOpen}
        connMode={connMode}
        isGpuDevice={isGpuDevice}
        settings={settings}
        encoderBackends={selectedDevice()?.desktop?.encoderBackends}
        sourceOptions={sourceOptions}
        inputOptions={inputOptions}
        inputDisabled={inputDisabled}
        controlDisabled={controlDisabled}
        scaleMode={scaleMode}
        isFullscreen={isFullscreen}
        clipCaps={clipCaps}
        clipStatus={clipStatus}
        airhandDisplays={airhandDisplays}
        airhandDisplay={airhandDisplay}
        airhandFps={airhandFps}
        airhandBitrateKbps={airhandBitrateKbps}
        airhandAdaptive={airhandAdaptive}
        onAirhandDisplayChange={setAirhandDisplay}
        onAirhandFpsChange={setAirhandFps}
        onAirhandBitrateChange={setAirhandBitrateKbps}
        onAirhandAdaptiveChange={setAirhandAdaptive}
        onAirhandKeyframe={() => airhandApiRef.current?.requestKeyframe()}
        gpuSourceNames={gpuSourceNames}
        gpuEncoderOptions={gpuEncoderOptions}
        gpuPointerOptions={gpuPointerOptions}
        gpuKeyboardOptions={gpuKeyboardOptions}
        gpuScaleOut={gpuScaleOut}
        gpuFrameRateOut={gpuFrameRateOut}
        updateSettings={updateSettings}
        saveDesktopSettings={saveDesktopSettings}
        saveGpuDesktopSettings={saveGpuDesktopSettings}
        scheduleReconnectIfActive={scheduleReconnectIfActive}
        onResetForcedFormat={() => {
          forcedFormatRef.current = null;
        }}
        gpuSend={gpuSend}
        gpuSendConfig={gpuSendConfig}
        updateGpuRangeLabels={updateGpuRangeLabels}
        onControlChange={onControlChange}
        onShowCursorChange={onShowCursorChange}
        onScaleModeChange={handleScaleModeChange}
        onSaveScreenshot={saveScreenshot}
        onToggleFullscreen={toggleFullscreen}
        onStartClipboardSync={clipboard.start}
        t={t}
      />

      <DesktopStage
        stageRef={stageRef}
        canvasRef={canvasRef}
        viewerRef={viewerRef}
        videoRef={videoRef}
        gpuCanvasRef={gpuCanvasRef}
        overlayRef={overlayRef}
        device={device}
        connMode={connMode}
        nxUrl={nxUrl}
        isFullscreen={isFullscreen}
        scaleMode={scaleMode}
        controlActive={controlActive}
        showCursor={settings.showCursor}
        canvasShown={canvasShown}
        canvasCursor={canvasCursor}
        gpuDisplay={gpuDisplay}
        gpuObjectFit={gpuObjectFit}
        gpuEmpty={gpuEmpty}
        status={status}
        airhandWsUrl={airhandWsUrl}
        airhandSessionKey={airhandSessionKey}
        airhandFps={airhandFps}
        airhandBitrateKbps={airhandBitrateKbps}
        airhandAdaptive={airhandAdaptive}
        airhandDisplay={airhandDisplay}
        airhandStats={airhandStats}
        airhandAudio={airhandAudio}
        onAirhandConnected={() => setStatus(tRef.current("desktop.connected"), "ok")}
        onAirhandDisconnected={(reason) => {
          if (!manualDisconnectRef.current) {
            setStatus(reason || tRef.current("desktop.closed"), "warn");
          }
        }}
        onAirhandFallbackRequired={(reason) => {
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
        onAirhandDisplays={setAirhandDisplays}
        onAirhandStats={setAirhandStats}
        onAirhandAudioStatus={setAirhandAudio}
        onAirhandReadyApi={(api) => {
          airhandApiRef.current = api;
        }}
        onAirhandToggleAudio={() => airhandApiRef.current?.setAudio(!airhandAudio.enabled)}
        onAirhandKeyframe={() => airhandApiRef.current?.requestKeyframe()}
        touchControlsActive={touchControlsActive}
        touchMode={touchMode}
        onToggleTouchMode={toggleTouchMode}
        touchZoom={touchZoom}
        onTouchZoomChange={setTouchZoom}
        touchAdapterRef={touchAdapterRef}
        hostPlatform={hostPlatform}
        onToggleControlInFullscreen={() => {
          updateSettings({ control: !settings.control });
          saveDesktopSettings();
        }}
        onScaleModeChange={handleScaleModeChange}
        onScreenshot={saveScreenshot}
        onExitFullscreen={toggleFullscreen}
        onDisconnectFromFullscreen={() => {
          disconnect();
          if (document.fullscreenElement && document.exitFullscreen) {
            void document.exitFullscreen();
          }
        }}
        t={t}
      />

      {connMode !== "nx" && (
        <DesktopSessionBar
          controlling={controlActive && sessionReady && !controlDisabled}
          onReleaseControl={() => onControlChange(false)}
          info={sessionInfo}
          frame={frameInfo}
          t={t}
        />
      )}
    </div>
  );
}

/* ── Single-pane wrapper: the page IS the rail + desktop columns. ── */

export function DesktopPage() {
  const [selectedDevice, setSelectedDevice] = useState("");
  const seqRef = useRef(0);
  const [requests, setRequests] = useState<Map<number, { id: string; seq: number }>>(new Map());

  const requestDevice = (leafId: number, deviceId: string) => {
    setRequests((prev) => new Map(prev).set(leafId, { id: deviceId, seq: ++seqRef.current }));
  };

  return (
    <SplitPageShell
      storageKey="rdev.split.desktop.rail"
      selectedDevice={selectedDevice}
      onDevicePick={(id) => requestDevice(0, id)}
    >
      <DeviceDropTarget className="h-full min-h-0" onDropDevice={(id) => requestDevice(0, id)}>
        <DesktopSession
          onDeviceChange={setSelectedDevice}
          primary
          deviceRequest={requests.get(0)}
        />
      </DeviceDropTarget>
    </SplitPageShell>
  );
}
