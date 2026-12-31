/* TailRemote-style mobile touch interaction engine for RDev remote desktop.
 * Provides velocity-accelerated virtual trackpad ("mouse") and direct touch
 * ("direct") modes, pinch-to-zoom & pan transforms, momentum scroll/pan,
 * edge auto-pan while dragging, and unified input adapters for Airhand,
 * GPU Desktop (Weylus), and legacy WS/WebRTC canvas sessions. */

export type DesktopTouchMode = "mouse" | "direct";

export interface TouchModifiers {
  ctrl: boolean;
  alt: boolean;
  shift: boolean;
  meta: boolean;
}

export interface DesktopTouchAdapter {
  /** Normalized cursor position (0..1, 0..1) */
  movePointer: (x: number, y: number, mods: TouchModifiers) => void;
  /** button: 0 = left, 1 = middle, 2 = right */
  buttonDown: (button: 0 | 1 | 2, x: number, y: number, mods: TouchModifiers) => void;
  buttonUp: (button: 0 | 1 | 2, x: number, y: number, mods: TouchModifiers) => void;
  wheel: (dx: number, dy: number, x: number, y: number, mods: TouchModifiers) => void;
  keyDown: (code: string, key: string, mods: TouchModifiers) => void;
  keyUp: (code: string, key: string, mods: TouchModifiers) => void;
  sendText: (text: string) => void;
  /** Returns the currently rendered video/canvas content rectangle in viewport px. */
  getContentRect: () => DOMRect | null;
}

export interface DesktopZoomState {
  scale: number;
  tx: number;
  ty: number;
}

export const TOUCH_MODE_STORAGE_KEY = "rdevDesktop.touchMode";
export const MAX_TOUCH_ZOOM = 4;
export const MIN_TOUCH_ZOOM = 1;

export const clamp01 = (n: number): number => Math.max(0, Math.min(1, n));

/** TailRemote velocity-accelerated virtual mouse gain curve.
 * Fine movements stay 1:1 for precision; faster flicks smoothly accelerate
 * so a single thumb swipe can cross wide desktop displays. */
export function mouseGain(frameWidth: number, speedPxPerMs: number): number {
  if (!Number.isFinite(frameWidth) || !Number.isFinite(speedPxPerMs)) return 1;
  const zoomT = clamp01((frameWidth - 400) / 800);
  const base = 1 + 0.5 * zoomT;
  const accel = 1.0 - 0.2 * zoomT;
  const t = clamp01((speedPxPerMs - 0.14) / 0.96);
  return base + accel * t * t * (3 - 2 * t);
}

/** TailRemote wheel velocity acceleration curve for the vertical scroll wheel. */
export function wheelAccel(speedPxPerMs: number): number {
  if (!Number.isFinite(speedPxPerMs)) return 1;
  const t = clamp01((speedPxPerMs - 0.18) / 1.32);
  return 1 + 1.4 * t * t * (3 - 2 * t);
}

/** Detect whether the current device should default to touch desktop controls. */
export function detectTouchViewer(): boolean {
  if (typeof window === "undefined" || typeof navigator === "undefined") return false;
  if (window.matchMedia?.("(pointer: coarse)").matches) return true;
  return (
    (navigator.maxTouchPoints ?? 0) > 0 &&
    Boolean(window.matchMedia?.("(max-width: 1024px)").matches) &&
    !Boolean(window.matchMedia?.("(pointer: fine)").matches)
  );
}

export function loadTouchMode(): DesktopTouchMode {
  try {
    return localStorage.getItem(TOUCH_MODE_STORAGE_KEY) === "direct" ? "direct" : "mouse";
  } catch {
    return "mouse";
  }
}

export function saveTouchMode(mode: DesktopTouchMode): void {
  try {
    localStorage.setItem(TOUCH_MODE_STORAGE_KEY, mode);
  } catch {
    /* ignore storage errors */
  }
}

/** Clamp pan offsets so the zoomed viewport cannot drift past its edges. */
export function clampZoomState(
  state: DesktopZoomState,
  viewportWidth: number,
  viewportHeight: number,
): DesktopZoomState {
  const scale = Math.max(MIN_TOUCH_ZOOM, Math.min(MAX_TOUCH_ZOOM, state.scale));
  if (scale <= 1.001 || viewportWidth <= 0 || viewportHeight <= 0) {
    return { scale: 1, tx: 0, ty: 0 };
  }
  const minTx = viewportWidth * (1 - scale);
  const minTy = viewportHeight * (1 - scale);
  return {
    scale,
    tx: Math.max(minTx, Math.min(0, state.tx)),
    ty: Math.max(minTy, Math.min(0, state.ty)),
  };
}

/** Zoom around an anchor point (in viewport-local coordinates) and optionally pan. */
export function zoomAroundPoint(
  prev: DesktopZoomState,
  nextScale: number,
  anchorLocalX: number,
  anchorLocalY: number,
  panDx: number,
  panDy: number,
  viewportWidth: number,
  viewportHeight: number,
): DesktopZoomState {
  const clampedScale = Math.max(MIN_TOUCH_ZOOM, Math.min(MAX_TOUCH_ZOOM, nextScale));
  if (clampedScale <= 1.001) return { scale: 1, tx: 0, ty: 0 };
  const ratio = clampedScale / Math.max(0.01, prev.scale);
  const tx = anchorLocalX - (anchorLocalX - prev.tx) * ratio + panDx;
  const ty = anchorLocalY - (anchorLocalY - prev.ty) * ratio + panDy;
  return clampZoomState({ scale: clampedScale, tx, ty }, viewportWidth, viewportHeight);
}

/** Compute the actual painted content rect for an object-fit: contain canvas/video. */
export function computeFittedContentRect(
  el: HTMLElement | null,
  naturalWidth: number,
  naturalHeight: number,
  fit: "fit" | "fill" | "actual",
): DOMRect | null {
  if (!el) return null;
  const rect = el.getBoundingClientRect();
  if (rect.width <= 0 || rect.height <= 0) return null;
  if (fit !== "fit" || naturalWidth <= 0 || naturalHeight <= 0) return rect;
  const scale = Math.min(rect.width / naturalWidth, rect.height / naturalHeight);
  const w = naturalWidth * scale;
  const h = naturalHeight * scale;
  return new DOMRect(
    rect.left + (rect.width - w) / 2,
    rect.top + (rect.height - h) / 2,
    w,
    h,
  );
}

/** Map a special DOM KeyboardEvent.code to its logical KeyboardEvent.key name. */
export function keyNameForCode(code: string): string {
  switch (code) {
    case "ControlLeft":
    case "ControlRight":
      return "Control";
    case "AltLeft":
    case "AltRight":
      return "Alt";
    case "ShiftLeft":
    case "ShiftRight":
      return "Shift";
    case "MetaLeft":
    case "MetaRight":
      return "Meta";
    case "Escape":
    case "Tab":
    case "Enter":
    case "Backspace":
    case "Delete":
    case "ArrowUp":
    case "ArrowDown":
    case "ArrowLeft":
    case "ArrowRight":
      return code;
    default:
      if (code.startsWith("Key") && code.length === 4) return code.slice(3).toLowerCase();
      if (code.startsWith("Digit") && code.length === 6) return code.slice(5);
      return code;
  }
}

export function modsFromLatched(latched: ReadonlySet<string>): TouchModifiers {
  return {
    ctrl: latched.has("ControlLeft") || latched.has("ControlRight"),
    alt: latched.has("AltLeft") || latched.has("AltRight"),
    shift: latched.has("ShiftLeft") || latched.has("ShiftRight"),
    meta: latched.has("MetaLeft") || latched.has("MetaRight"),
  };
}

/** Convert a remote OS string into a keybar platform family. */
export function hostPlatformFromOS(os?: string): "macos" | "windows" | "linux" {
  const s = (os || "").toLowerCase();
  if (s.includes("darwin") || s.includes("mac")) return "macos";
  if (s.includes("win")) return "windows";
  return "linux";
}
