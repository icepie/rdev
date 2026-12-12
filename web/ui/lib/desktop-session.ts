import { useRef, type RefObject } from "react";
import type { DesktopCanvasInput } from "./desktop-input";
import type { ConnMode } from "./desktop-model";

type Ref<T> = RefObject<T>;

// Each pane owns its timer and backoff. Callers also use the same timer
// when a source/size change supersedes a pending reconnect.
export function useDesktopReconnect({
  manual, sequence, mode, device, visible,
}: {
  manual: Ref<boolean>;
  sequence: Ref<number>;
  mode: Ref<ConnMode>;
  device: Ref<string>;
  visible?: Ref<boolean>;
}) {
  const reconnectTimerRef = useRef<number | undefined>(undefined);
  const desktopReconnectDelayRef = useRef(1000);

  function schedule(dev: string, id: number, connect: (mode: ConnMode) => void) {
    const originalMode = mode.current;
    const current = () => !manual.current && sequence.current === id &&
      mode.current === originalMode && device.current === dev;
    if (!originalMode || !current()) return;
    const base = desktopReconnectDelayRef.current;
    desktopReconnectDelayRef.current = Math.min(30000, base * 2);
    const spread = Math.max(1, Math.floor(base / 5));
    const delay = base - spread + Math.floor(Math.random() * (spread * 2 + 1));
    clearTimeout(reconnectTimerRef.current);
    reconnectTimerRef.current = window.setTimeout(() => {
      if (current() && (visible?.current ?? true)) connect(originalMode);
    }, delay);
  }
  return { reconnectTimerRef, desktopReconnectDelayRef, schedule };
}

export function desktopKeyboardRelease({
  socket, mode, input, held, sendGPU, onError,
}: {
  socket: Ref<WebSocket | null>;
  mode: Ref<ConnMode>;
  input: DesktopCanvasInput;
  held: Ref<Map<string, Record<string, unknown>>>;
  sendGPU: (message: unknown) => void;
  onError: (error: unknown) => void;
}) {
  function desktopReleaseKeyboard() {
    const ws = socket.current;
    if (mode.current !== "desktop" || !ws || ws.readyState !== WebSocket.OPEN) {
      input.clear();
      return;
    }
    try {
      input.release(event => ws.send(JSON.stringify({ op: "input", ...event })));
    } catch (error) {
      input.clear();
      onError(error);
    }
  }

  function gpuReleaseKeyboard() {
    try {
      const ws = socket.current;
      if (mode.current !== "gpu" || !ws || ws.readyState !== WebSocket.OPEN) return;
      for (const key of held.current.values()) {
        sendGPU({ KeyboardEvent: { ...key, event_type: "up", ctrl: false, alt: false, shift: false, meta: false } });
      }
      sendGPU("ReleaseKeyboard");
    } catch (error) {
      onError(error);
    } finally {
      held.current.clear();
    }
  }

  return { desktopReleaseKeyboard, gpuReleaseKeyboard };
}

// Keep a handle to the object URL even after React detaches the video node.
export function useDesktopVideoResources(video: Ref<HTMLVideoElement | null>) {
  const gpuMediaSourceRef = useRef<MediaSource | null>(null);
  const gpuMediaCleanupRef = useRef<(() => void) | null>(null);
  const gpuSourceBufferRef = useRef<SourceBuffer | null>(null);
  const gpuQueueRef = useRef<ArrayBuffer[]>([]);
  const gpuVideoDecoderRef = useRef<VideoDecoder | null>(null);
  const gpuVideoModeRef = useRef<"mse" | "webcodecs">("mse");
  const gpuNeedKeyFrameRef = useRef(false);
  const url = useRef("");

  function attachMedia(source: MediaSource) {
    if (!video.current) return;
    url.current = URL.createObjectURL(source);
    video.current.src = url.current;
  }

  function disposeVideo() {
    gpuMediaCleanupRef.current?.();
    gpuMediaCleanupRef.current = null;
    gpuQueueRef.current = [];
    gpuSourceBufferRef.current = null;
    const ms = gpuMediaSourceRef.current;
    if (ms?.readyState === "open") {
      try { ms.endOfStream(); } catch { /* a source buffer may still be updating */ }
    }
    try { gpuVideoDecoderRef.current?.close(); } catch { /* already closed */ }
    gpuVideoDecoderRef.current = null;
    gpuVideoModeRef.current = "mse";
    gpuNeedKeyFrameRef.current = false;
    gpuMediaSourceRef.current = null;
    if (url.current) URL.revokeObjectURL(url.current);
    url.current = "";
    if (video.current?.hasAttribute("src")) {
      video.current.removeAttribute("src");
      video.current.load();
    }
  }

  return {
    gpuMediaSourceRef, gpuMediaCleanupRef, gpuSourceBufferRef, gpuQueueRef,
    gpuVideoDecoderRef, gpuVideoModeRef, gpuNeedKeyFrameRef, attachMedia, disposeVideo,
  };
}
