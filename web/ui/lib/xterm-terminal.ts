import {
  Terminal as XTermBase,
  type IDisposable,
  type ITerminalAddon,
  type ITerminalInitOnlyOptions,
  type ITerminalOptions,
} from "@xterm/xterm";
import { FitAddon as XTermFitAddon } from "@xterm/addon-fit";
import { WebLinksAddon as XTermWebLinksAddon } from "@xterm/addon-web-links";
import { WebglAddon as XTermWebglAddon } from "@xterm/addon-webgl";
import { ImageAddon as XTermImageAddon } from "@xterm/addon-image";
import "@xterm/xterm/css/xterm.css";
import {
  installResttyMobileImePatch,
  shouldPatchResttyIme,
} from "./restty-ime-patch";

export type TerminalAddon = ITerminalAddon;

export type TerminalRendererMode = "auto" | "restty" | "xterm-webgl" | "xterm-dom";
export type ActiveTerminalEngine = "restty" | "xterm-webgl" | "xterm-dom";

export const TERMINAL_RENDERER_STORAGE_KEY = "rdevTerminal.renderer";
export const TERMINAL_RENDERER_EVENT = "rdev-terminal-renderer-change";
const RESTTY_SESSION_FAILED_KEY = "rdevTerminal.resttyFailed";

const RESTTY_WASM_READY_PROBE = "\u0000__rdev_wasm_ready_probe__";
const RESTTY_INIT_TIMEOUT_MS = 4500;
const RESTTY_FRAME_VERIFY_TIMEOUT_MS = 1200;
const RESTTY_RECOVERY_BUFFER_MAX_BYTES = 64 * 1024;

export interface TerminalCapabilities {
  hasWasm: boolean;
  hasWebGPU: boolean;
  hasWebGL2: boolean;
  hasHardwareWebGL2: boolean;
  resttySupported: boolean;
  gpuRendererLabel: string;
}

let cachedCaps: TerminalCapabilities | null = null;
let resttySessionFailed = false;

function isResttySessionFailed(): boolean {
  if (resttySessionFailed) return true;
  try {
    if (typeof sessionStorage !== "undefined" && sessionStorage.getItem(RESTTY_SESSION_FAILED_KEY) === "1") {
      resttySessionFailed = true;
      return true;
    }
  } catch {
    /* sessionStorage unavailable */
  }
  return false;
}

function markResttySessionFailed(failed: boolean): void {
  resttySessionFailed = failed;
  try {
    if (typeof sessionStorage !== "undefined") {
      if (failed) {
        sessionStorage.setItem(RESTTY_SESSION_FAILED_KEY, "1");
      } else {
        sessionStorage.removeItem(RESTTY_SESSION_FAILED_KEY);
      }
    }
  } catch {
    /* sessionStorage unavailable */
  }
}

function isSoftwareRenderer(renderer: string): boolean {
  const lower = renderer.toLowerCase();
  return (
    lower.includes("swiftshader") ||
    lower.includes("llvmpipe") ||
    lower.includes("softpipe") ||
    lower.includes("software") ||
    lower.includes("microsoft basic render") ||
    lower.includes("mesa offscreen")
  );
}

/**
 * Inspects actual browser & GPU capabilities (device/OS-agnostic) to decide
 * whether GPU-accelerated Restty / xterm-webgl can be used or whether xterm
 * DOM compatibility mode should be selected immediately.
 */
export function detectTerminalCapabilities(): TerminalCapabilities {
  if (cachedCaps) return cachedCaps;
  if (typeof window === "undefined" || typeof navigator === "undefined") {
    return {
      hasWasm: false,
      hasWebGPU: false,
      hasWebGL2: false,
      hasHardwareWebGL2: false,
      resttySupported: false,
      gpuRendererLabel: "",
    };
  }

  const hasWasm = typeof WebAssembly !== "undefined";
  const gpuObj = (navigator as Navigator & { gpu?: { requestAdapter?: unknown } }).gpu;
  const hasWebGPU = typeof gpuObj?.requestAdapter === "function";

  let hasWebGL2 = false;
  let hasHardwareWebGL2 = false;
  let gpuRendererLabel = "";
  try {
    const canvas = document.createElement("canvas");
    const gl = canvas.getContext("webgl2", {
      antialias: false,
      alpha: false,
      failIfMajorPerformanceCaveat: true,
    }) as WebGL2RenderingContext | null;
    if (gl) {
      hasWebGL2 = true;
      const dbg = gl.getExtension("WEBGL_debug_renderer_info");
      if (dbg) {
        gpuRendererLabel = String(gl.getParameter(dbg.UNMASKED_RENDERER_WEBGL) || "");
      }
      hasHardwareWebGL2 = !gpuRendererLabel || !isSoftwareRenderer(gpuRendererLabel);
      gl.getExtension("WEBGL_lose_context")?.loseContext();
    } else {
      const anyGl = canvas.getContext("webgl2") as WebGL2RenderingContext | null;
      if (anyGl) {
        hasWebGL2 = true;
        const dbg = anyGl.getExtension("WEBGL_debug_renderer_info");
        if (dbg) {
          gpuRendererLabel = String(anyGl.getParameter(dbg.UNMASKED_RENDERER_WEBGL) || "");
        }
        anyGl.getExtension("WEBGL_lose_context")?.loseContext();
      }
    }
  } catch {
    /* WebGL2 unavailable */
  }

  // Feature-based eligibility: any browser/device with WASM + real GPU (WebGPU
  // or hardware WebGL2) can run Restty; runtime health verification will
  // automatically fall back to xterm.js if GPU/font/frame rendering fails.
  const resttySupported = hasWasm && (hasWebGPU || hasHardwareWebGL2);

  cachedCaps = {
    hasWasm,
    hasWebGPU,
    hasWebGL2,
    hasHardwareWebGL2,
    resttySupported,
    gpuRendererLabel,
  };
  return cachedCaps;
}

export function resetTerminalCapabilityCacheForTests() {
  cachedCaps = null;
  markResttySessionFailed(false);
}

export function normalizeRendererMode(raw: string | null | undefined): TerminalRendererMode {
  switch ((raw || "").trim().toLowerCase()) {
    case "restty":
      return "restty";
    case "xterm-webgl":
    case "webgl":
      return "xterm-webgl";
    case "xterm-dom":
    case "dom":
    case "xterm":
      return "xterm-dom";
    default:
      return "auto";
  }
}

export function getTerminalRendererPreference(): TerminalRendererMode {
  try {
    const stored = localStorage.getItem(TERMINAL_RENDERER_STORAGE_KEY);
    if (stored) return normalizeRendererMode(stored);
  } catch {
    /* storage unavailable */
  }
  return "auto";
}

export function setTerminalRendererPreference(mode: TerminalRendererMode): void {
  const normalized = normalizeRendererMode(mode);
  if (normalized === "restty") {
    markResttySessionFailed(false);
  }
  try {
    localStorage.setItem(TERMINAL_RENDERER_STORAGE_KEY, normalized);
  } catch {
    /* storage unavailable */
  }
  if (typeof window !== "undefined") {
    window.dispatchEvent(
      new CustomEvent(TERMINAL_RENDERER_EVENT, { detail: normalized }),
    );
  }
}

export function resolveInitialEngine(
  mode: TerminalRendererMode,
  caps: TerminalCapabilities = detectTerminalCapabilities(),
): ActiveTerminalEngine {
  if (mode === "xterm-dom") return "xterm-dom";
  if (mode === "xterm-webgl") return caps.hasWebGL2 ? "xterm-webgl" : "xterm-dom";
  if (mode === "restty") {
    if (!caps.hasWasm || (!caps.hasWebGPU && !caps.hasWebGL2)) return "xterm-dom";
    return "restty";
  }
  // Auto mode (device/OS-agnostic): GPU-accelerated Restty when supported and
  // not previously failed in this browser session; otherwise xterm WebGL GPU
  // if hardware WebGL2 is available, falling back to universal xterm DOM.
  if (caps.resttySupported && !isResttySessionFailed()) return "restty";
  if (caps.hasHardwareWebGL2) return "xterm-webgl";
  return "xterm-dom";
}

interface ResttyRuntimeEvent {
  type: string;
  backend?: "webgpu" | "webgl2" | "none";
  state?: "initializing" | "ready" | "failed" | "destroyed";
  cols?: number;
  rows?: number;
}

interface ResttyPaneLike {
  canvas?: HTMLCanvasElement;
  imeInput?: HTMLTextAreaElement;
  getBackend?: () => "webgpu" | "webgl2" | "none";
  runtime?: {
    events?: {
      subscribe?: (listener: (event: ResttyRuntimeEvent) => void) => () => void;
    };
  };
}

interface ResttyTerminalLike {
  cols: number;
  rows: number;
  element: HTMLElement | null;
  options: Record<string, unknown>;
  restty?: {
    sendInput(text: string, source?: string): void;
    getActivePane?: () => ResttyPaneLike | null | undefined;
  } | null;
  open(parent: HTMLElement): void;
  write(data: string, callback?: () => void): void;
  writeln(data?: string, callback?: () => void): void;
  resize(cols: number, rows: number): void;
  focus(): void;
  blur(): void;
  clear(): void;
  reset(): void;
  onData(listener: (data: string) => void): IDisposable;
  onResize(listener: (size: { cols: number; rows: number }) => void): IDisposable;
  dispose(): void;
}

export interface ManagedTerminalAddon {
  activate(terminal: Terminal): void;
  dispose(): void;
}

/**
 * Unified dual-engine Terminal facade supporting:
 * - Restty (GPU WebGPU/WebGL2, lazily imported only when compatible/selected)
 * - @xterm/xterm v6 + @xterm/addon-webgl (GPU WebGL2 with automatic DOM fallback)
 * - @xterm/xterm v6 DOM renderer (universal Android/WebView/offline compatibility)
 */
export class Terminal {
  private initOptions: ITerminalOptions;
  private hostEl: HTMLElement | null = null;
  private mode: TerminalRendererMode;
  private engine: ActiveTerminalEngine;
  private xterm: XTermBase | null = null;
  private xtermFit: XTermFitAddon | null = null;
  private xtermWebgl: XTermWebglAddon | null = null;
  private resttyTerm: ResttyTerminalLike | null = null;
  private resttyImeInput: HTMLTextAreaElement | null = null;
  private resttyReady = false;
  private resttyFrameVerified = false;
  private resttyProbeTimer: ReturnType<typeof setInterval> | null = null;
  private resttyWatchdogTimer: ReturnType<typeof setTimeout> | null = null;
  private resttyFrameVerifyTimer: ReturnType<typeof setTimeout> | null = null;
  private preReadyWrites: string[] = [];
  private resttyRecoveryReplay: string[] = [];
  private resttyRecoveryBytes = 0;
  private dataListeners = new Set<(data: string) => void>();
  private resizeListeners = new Set<(size: { cols: number; rows: number }) => void>();
  private engineListeners = new Set<(engine: ActiveTerminalEngine, fallbackReason?: string) => void>();
  private addons = new Set<ManagedTerminalAddon>();
  private backendDisposables: IDisposable[] = [];
  private disposed = false;
  private mountGen = 0;
  private _cols: number;
  private _rows: number;
  private imageAddonOptions: Record<string, unknown> | null = null;
  private hasWebLinksAddon = false;
  private hasFitAddon = false;

  public options: ITerminalOptions;

  constructor(
    options: ITerminalOptions & ITerminalInitOnlyOptions = {},
    rendererMode?: TerminalRendererMode,
  ) {
    this.initOptions = { ...options };
    this._cols = typeof options.cols === "number" && options.cols > 0 ? options.cols : 80;
    this._rows = typeof options.rows === "number" && options.rows > 0 ? options.rows : 24;
    this.mode = rendererMode ?? getTerminalRendererPreference();
    this.engine = resolveInitialEngine(this.mode);

    const self = this;
    this.options = new Proxy(this.initOptions, {
      get(target, prop) {
        if (self.xterm) {
          return (self.xterm.options as Record<PropertyKey, unknown>)[prop];
        }
        return (target as Record<PropertyKey, unknown>)[prop];
      },
      set(target, prop, value) {
        (target as Record<PropertyKey, unknown>)[prop] = value;
        if (self.xterm) {
          (self.xterm.options as Record<PropertyKey, unknown>)[prop] = value;
        }
        if (self.resttyTerm) {
          try {
            self.resttyTerm.options = { [String(prop)]: value };
          } catch {
            /* restty ignores some dynamic option updates */
          }
        }
        return true;
      },
    });
  }

  get activeEngine(): ActiveTerminalEngine {
    return this.engine;
  }

  get rendererMode(): TerminalRendererMode {
    return this.mode;
  }

  get element(): HTMLElement | undefined {
    return this.xterm?.element ?? this.resttyTerm?.element ?? this.hostEl ?? undefined;
  }

  get cols(): number {
    return this.xterm?.cols ?? this.resttyTerm?.cols ?? this._cols;
  }

  get rows(): number {
    return this.xterm?.rows ?? this.resttyTerm?.rows ?? this._rows;
  }

  get buffer(): XTermBase["buffer"] | undefined {
    return this.xterm?.buffer;
  }

  get _core(): unknown {
    return (this.xterm as unknown as { _core?: unknown } | null)?._core;
  }

  onEngineChange(
    listener: (engine: ActiveTerminalEngine, fallbackReason?: string) => void,
  ): IDisposable {
    this.engineListeners.add(listener);
    return {
      dispose: () => {
        this.engineListeners.delete(listener);
      },
    };
  }

  private emitEngineChange(reason?: string) {
    if (this.hostEl) {
      this.hostEl.setAttribute("data-terminal-engine", this.engine);
    }
    for (const fn of this.engineListeners) {
      try {
        fn(this.engine, reason);
      } catch {
        /* listener isolation */
      }
    }
  }

  onData(listener: (data: string) => void): IDisposable {
    this.dataListeners.add(listener);
    return {
      dispose: () => {
        this.dataListeners.delete(listener);
      },
    };
  }

  onResize(listener: (size: { cols: number; rows: number }) => void): IDisposable {
    this.resizeListeners.add(listener);
    return {
      dispose: () => {
        this.resizeListeners.delete(listener);
      },
    };
  }

  loadAddon(addon: ManagedTerminalAddon | ITerminalAddon): void {
    if (addon instanceof FitAddon) {
      this.hasFitAddon = true;
      addon.activate(this);
      this.addons.add(addon);
      return;
    }
    if (addon instanceof WebLinksAddon) {
      this.hasWebLinksAddon = true;
      addon.activate(this);
      this.addons.add(addon);
      if (this.xterm) {
        try {
          this.xterm.loadAddon(new XTermWebLinksAddon());
        } catch {
          /* ignore */
        }
      }
      return;
    }
    if (addon instanceof ImageAddon) {
      this.imageAddonOptions = addon.imageOptions;
      addon.activate(this);
      this.addons.add(addon);
      if (this.xterm) {
        try {
          this.xterm.loadAddon(new XTermImageAddon(this.imageAddonOptions as never));
        } catch {
          /* ignore */
        }
      }
      return;
    }
    if (addon instanceof WebglAddon) {
      // Explicit WebglAddon load (legacy callers) upgrades xterm to WebGL when active.
      addon.activate(this);
      this.addons.add(addon);
      if (this.xterm && !this.xtermWebgl) {
        this.attachXtermWebgl(addon);
      }
      return;
    }
    if ("activate" in addon && typeof addon.activate === "function") {
      if (this.xterm) {
        (addon as ITerminalAddon).activate(this.xterm);
      }
    }
  }

  open(parent: HTMLElement): void {
    this.hostEl = parent;
    this.mountBackend(this.engine);
  }

  /**
   * Hot-swaps the active terminal renderer in-place without disconnecting the
   * underlying WebSocket / WebRTC shell session.
   */
  switchRenderer(nextMode: TerminalRendererMode): void {
    if (this.disposed) return;
    if (nextMode === "restty") {
      markResttySessionFailed(false);
    }
    this.mode = nextMode;
    const nextEngine = resolveInitialEngine(nextMode);
    if (!this.hostEl) {
      this.engine = nextEngine;
      return;
    }
    if (nextEngine === this.engine && (this.xterm || this.resttyTerm)) {
      return;
    }
    const snapshot = this.captureVisibleTextSnapshot();
    this.teardownBackend();
    this.engine = nextEngine;
    if (snapshot) {
      this.preReadyWrites.push(snapshot);
    }
    this.mountBackend(nextEngine);
    this.emitEngineChange();
  }

  private captureVisibleTextSnapshot(): string {
    if (!this.xterm) return "";
    try {
      const buf = this.xterm.buffer.active;
      const lines: string[] = [];
      const start = Math.max(0, buf.viewportY);
      const end = Math.min(buf.length, start + this.xterm.rows);
      for (let i = start; i < end; i++) {
        const line = buf.getLine(i);
        if (line) lines.push(line.translateToString(true));
      }
      while (lines.length > 0 && lines[lines.length - 1] === "") {
        lines.pop();
      }
      return lines.length > 0 ? lines.join("\r\n") + "\r\n" : "";
    } catch {
      return "";
    }
  }

  private clearResttyTimers() {
    if (this.resttyProbeTimer !== null) {
      clearInterval(this.resttyProbeTimer);
      this.resttyProbeTimer = null;
    }
    if (this.resttyWatchdogTimer !== null) {
      clearTimeout(this.resttyWatchdogTimer);
      this.resttyWatchdogTimer = null;
    }
    if (this.resttyFrameVerifyTimer !== null) {
      clearTimeout(this.resttyFrameVerifyTimer);
      this.resttyFrameVerifyTimer = null;
    }
  }

  private recordResttyRecoveryChunk(chunk: string) {
    if (!chunk || this.resttyFrameVerified) return;
    this.resttyRecoveryReplay.push(chunk);
    this.resttyRecoveryBytes += chunk.length;
    while (
      this.resttyRecoveryBytes > RESTTY_RECOVERY_BUFFER_MAX_BYTES &&
      this.resttyRecoveryReplay.length > 1
    ) {
      const dropped = this.resttyRecoveryReplay.shift() || "";
      this.resttyRecoveryBytes -= dropped.length;
    }
  }

  private clearResttyRecoveryBuffer() {
    this.resttyRecoveryReplay.length = 0;
    this.resttyRecoveryBytes = 0;
  }

  private teardownBackend() {
    this.mountGen += 1;
    this.clearResttyTimers();
    this.resttyReady = false;
    this.resttyFrameVerified = false;
    for (const d of this.backendDisposables.splice(0)) {
      try {
        d.dispose();
      } catch {
        /* ignore */
      }
    }
    if (this.xtermWebgl) {
      try {
        this.xtermWebgl.dispose();
      } catch {
        /* ignore */
      }
      this.xtermWebgl = null;
    }
    if (this.xtermFit) {
      try {
        this.xtermFit.dispose();
      } catch {
        /* ignore */
      }
      this.xtermFit = null;
    }
    if (this.xterm) {
      try {
        this.xterm.dispose();
      } catch {
        /* ignore */
      }
      this.xterm = null;
    }
    if (this.resttyTerm) {
      try {
        this.resttyTerm.dispose();
      } catch {
        /* ignore */
      }
      this.resttyTerm = null;
    }
    this.resttyImeInput = null;
    if (this.hostEl) {
      this.hostEl.removeAttribute("data-terminal-ready");
      this.hostEl.replaceChildren();
    }
  }

  private mountBackend(engine: ActiveTerminalEngine) {
    const parent = this.hostEl;
    if (!parent || this.disposed) return;
    this.engine = engine;
    parent.setAttribute("data-terminal-engine", engine);

    if (engine === "restty") {
      void this.mountRestty(parent, ++this.mountGen);
      return;
    }
    this.mountXterm(parent, engine === "xterm-webgl");
  }

  private mountXterm(parent: HTMLElement, enableWebgl: boolean) {
    parent.removeAttribute("data-terminal-ready");
    parent.replaceChildren();

    const term = new XTermBase({
      ...this.initOptions,
      cols: this._cols,
      rows: this._rows,
    });
    this.xterm = term;

    const fit = new XTermFitAddon();
    this.xtermFit = fit;
    term.loadAddon(fit);

    if (this.hasWebLinksAddon) {
      try {
        term.loadAddon(new XTermWebLinksAddon());
      } catch {
        /* ignore */
      }
    }
    if (this.imageAddonOptions) {
      try {
        term.loadAddon(new XTermImageAddon(this.imageAddonOptions as never));
      } catch {
        /* ignore */
      }
    }

    this.backendDisposables.push(
      term.onData((data) => {
        for (const fn of this.dataListeners) fn(data);
      }),
      term.onResize((size) => {
        this._cols = size.cols;
        this._rows = size.rows;
        for (const fn of this.resizeListeners) fn(size);
      }),
    );

    term.open(parent);
    if (enableWebgl) {
      this.attachXtermWebgl();
    }

    parent.setAttribute("data-terminal-engine", this.engine);
    parent.setAttribute("data-terminal-ready", "true");

    if (this.preReadyWrites.length > 0) {
      const queued = this.preReadyWrites.splice(0);
      for (const chunk of queued) {
        term.write(chunk);
      }
    }
    try {
      fit.fit();
    } catch {
      /* layout may still be 0x0 until visible */
    }
    this.emitEngineChange();
  }

  private attachXtermWebgl(legacyWrapper?: WebglAddon) {
    if (!this.xterm) return;
    try {
      const webgl = new XTermWebglAddon();
      webgl.onContextLoss(() => {
        try {
          webgl.dispose();
        } catch {
          /* ignore */
        }
        if (this.xtermWebgl === webgl) {
          this.xtermWebgl = null;
          this.engine = "xterm-dom";
          this.emitEngineChange("WebGL context lost; switched to DOM renderer");
        }
        legacyWrapper?.triggerContextLoss();
      });
      this.xterm.loadAddon(webgl);
      this.xtermWebgl = webgl;
      this.engine = "xterm-webgl";
      if (this.hostEl) {
        this.hostEl.setAttribute("data-terminal-engine", "xterm-webgl");
      }
    } catch {
      this.xtermWebgl = null;
      this.engine = "xterm-dom";
      this.emitEngineChange("WebGL unavailable; switched to DOM renderer");
    }
  }

  private fallbackFromRestty(reason: string, allowWebgl = true) {
    if (this.disposed || !this.hostEl) return;
    console.warn(`[RDev Terminal] Restty unavailable (${reason}); falling back to xterm.js`);
    markResttySessionFailed(true);
    const caps = detectTerminalCapabilities();
    const fallbackEngine: ActiveTerminalEngine =
      allowWebgl && caps.hasHardwareWebGL2 ? "xterm-webgl" : "xterm-dom";
    const replay = this.resttyRecoveryReplay.splice(0);
    this.resttyRecoveryBytes = 0;
    if (replay.length > 0) {
      this.preReadyWrites = [...replay, ...this.preReadyWrites];
    }
    this.teardownBackend();
    this.engine = fallbackEngine;
    this.mountXterm(this.hostEl, fallbackEngine === "xterm-webgl");
    this.emitEngineChange(reason);
  }

  private async mountRestty(parent: HTMLElement, gen: number) {
    parent.removeAttribute("data-terminal-ready");
    parent.replaceChildren();
    this.resttyFrameVerified = false;
    this.clearResttyRecoveryBuffer();
    try {
      const mod = await import("restty/xterm");
      if (this.disposed || gen !== this.mountGen || this.hostEl !== parent) return;
      const GhosttyTerminal = mod.Terminal as unknown as new (
        opts?: Record<string, unknown>,
      ) => ResttyTerminalLike;

      let markReady: (() => void) | null = null;
      let observedBackend: "webgpu" | "webgl2" | "none" | null = null;
      let attachedPane: ResttyPaneLike | null = null;
      let frameVerifyArmed = false;

      const scheduleWhenVisible = (cb: () => void) => {
        if (
          typeof document === "undefined" ||
          document.visibilityState === "visible"
        ) {
          cb();
          return;
        }
        const onVisible = () => {
          if (document.visibilityState !== "visible") return;
          document.removeEventListener("visibilitychange", onVisible);
          if (!this.disposed && gen === this.mountGen) {
            cb();
          }
        };
        document.addEventListener("visibilitychange", onVisible);
        this.backendDisposables.push({
          dispose: () => document.removeEventListener("visibilitychange", onVisible),
        });
      };

      const armFrameVerification = () => {
        if (frameVerifyArmed || this.resttyFrameVerified || this.disposed || gen !== this.mountGen) {
          return;
        }
        frameVerifyArmed = true;
        scheduleWhenVisible(() => {
          if (this.resttyFrameVerified || this.disposed || gen !== this.mountGen) return;
          this.resttyFrameVerifyTimer = setTimeout(() => {
            if (this.resttyFrameVerified || this.disposed || gen !== this.mountGen) return;
            // If container is hidden (0x0), defer rather than falsely falling back.
            if (parent.clientWidth <= 0 || parent.clientHeight <= 0) {
              frameVerifyArmed = false;
              return;
            }
            const backend = attachedPane?.getBackend?.() ?? observedBackend;
            if (backend !== "webgpu" && backend !== "webgl2") {
              this.fallbackFromRestty("Restty GPU backend inactive", false);
              return;
            }
            this.fallbackFromRestty(
              "Restty rendered no frame (font load failed or GPU incompatible)",
              true,
            );
          }, RESTTY_FRAME_VERIFY_TIMEOUT_MS);
        });
      };

      const attachPane = (pane: ResttyPaneLike | null | undefined) => {
        if (!pane || attachedPane === pane || this.disposed || gen !== this.mountGen) return;
        attachedPane = pane;
        if (pane.imeInput && pane.canvas && shouldPatchResttyIme()) {
          this.resttyImeInput = pane.imeInput;
          const imePatch = installResttyMobileImePatch({
            canvas: pane.canvas,
            imeInput: pane.imeInput,
            sendData: (data) => {
              for (const fn of this.dataListeners) fn(data);
            },
          });
          this.backendDisposables.push(imePatch);
        }
        const currentBackend = pane.getBackend?.();
        if (currentBackend) {
          observedBackend = currentBackend;
        }
        const unsubscribe = pane.runtime?.events?.subscribe?.((ev) => {
          if (this.disposed || gen !== this.mountGen) return;
          if (ev.type === "backend") {
            observedBackend = ev.backend ?? null;
            if (ev.backend === "none") {
              this.fallbackFromRestty("Restty GPU backend unavailable (backend=none)", false);
            }
            return;
          }
          if (ev.type === "state") {
            if (ev.state === "failed") {
              this.fallbackFromRestty("Restty runtime initialization failed", true);
              return;
            }
            if (ev.state === "ready") {
              const backend = pane.getBackend?.() ?? observedBackend;
              if (backend !== "webgpu" && backend !== "webgl2") {
                this.fallbackFromRestty("Restty has no active GPU backend", false);
                return;
              }
              armFrameVerification();
            }
            return;
          }
          if (ev.type === "term-size" && (ev.cols ?? 0) > 0 && (ev.rows ?? 0) > 0) {
            // Restty only emits term-size inside tickWebGPU/tickWebGL AFTER
            // GPU backend, parsed font (fontState.font), and WASM all succeed.
            const backend = pane.getBackend?.() ?? observedBackend;
            if (backend === "webgpu" || backend === "webgl2") {
              this.resttyFrameVerified = true;
              this.clearResttyRecoveryBuffer();
              if (this.resttyFrameVerifyTimer !== null) {
                clearTimeout(this.resttyFrameVerifyTimer);
                this.resttyFrameVerifyTimer = null;
              }
              if (this.resttyWatchdogTimer !== null) {
                clearTimeout(this.resttyWatchdogTimer);
                this.resttyWatchdogTimer = null;
              }
              markReady?.();
            }
          }
        });
        if (typeof unsubscribe === "function") {
          this.backendDisposables.push({ dispose: unsubscribe });
        }
      };

      const instance = new GhosttyTerminal({
        ...this.initOptions,
        cols: this._cols,
        rows: this._rows,
        surface: {
          events: {
            onPaneCreated: (pane: ResttyPaneLike) => {
              attachPane(pane);
            },
          },
        },
        services: {
          beforeRenderOutput: (payload: { text: string }) => {
            markReady?.();
            if (payload.text === RESTTY_WASM_READY_PROBE) {
              return null;
            }
            return payload.text;
          },
        },
      });
      this.resttyTerm = instance;

      const onReady = () => {
        if (this.resttyReady || this.disposed || gen !== this.mountGen) return;
        const backend = attachedPane?.getBackend?.() ?? observedBackend;
        if (backend === "none") {
          this.fallbackFromRestty("Restty GPU backend unavailable (backend=none)", false);
          return;
        }
        this.resttyReady = true;
        if (this.resttyProbeTimer !== null) {
          clearInterval(this.resttyProbeTimer);
          this.resttyProbeTimer = null;
        }
        // Verify canvas actually attached; otherwise fallback.
        const canvas = parent.querySelector("canvas");
        if (!canvas) {
          this.fallbackFromRestty("Restty canvas did not initialize", false);
          return;
        }
        const onContextLost = (ev: Event) => {
          ev.preventDefault();
          if (!this.disposed && gen === this.mountGen) {
            this.fallbackFromRestty("Restty GPU context lost", false);
          }
        };
        canvas.addEventListener("webglcontextlost", onContextLost, { once: true });
        this.backendDisposables.push({
          dispose: () => canvas.removeEventListener("webglcontextlost", onContextLost),
        });
        parent.setAttribute("data-terminal-engine", "restty");
        parent.setAttribute("data-terminal-ready", "true");
        if (this.preReadyWrites.length > 0) {
          const queued = this.preReadyWrites.splice(0);
          for (const chunk of queued) {
            this.recordResttyRecoveryChunk(chunk);
            instance.write(chunk);
          }
        }
        this.fitCurrent();
        this.emitEngineChange();
        if (attachedPane && !this.resttyFrameVerified) {
          armFrameVerification();
        }
      };
      markReady = onReady;

      this.backendDisposables.push(
        instance.onData((data) => {
          for (const fn of this.dataListeners) fn(data);
        }),
        instance.onResize((size) => {
          this._cols = size.cols;
          this._rows = size.rows;
          for (const fn of this.resizeListeners) fn(size);
        }),
      );

      instance.open(parent);
      attachPane(instance.restty?.getActivePane?.());

      const probe = () => {
        if (this.resttyReady || this.disposed || gen !== this.mountGen) {
          if (this.resttyProbeTimer !== null) {
            clearInterval(this.resttyProbeTimer);
            this.resttyProbeTimer = null;
          }
          return;
        }
        try {
          instance.restty?.sendInput(RESTTY_WASM_READY_PROBE, "pty");
        } catch {
          /* retry until watchdog */
        }
      };
      probe();
      if (!this.resttyReady) {
        this.resttyProbeTimer = setInterval(probe, 40);
      }
      if (!this.resttyFrameVerified) {
        scheduleWhenVisible(() => {
          if (this.resttyFrameVerified || this.disposed || gen !== this.mountGen) return;
          this.resttyWatchdogTimer = setTimeout(() => {
            if (this.disposed || gen !== this.mountGen) return;
            if (!this.resttyReady) {
              this.fallbackFromRestty("Restty GPU/WASM initialization timed out", true);
            } else if (attachedPane && !this.resttyFrameVerified && parent.clientWidth > 0 && parent.clientHeight > 0) {
              this.fallbackFromRestty("Restty failed to produce a rendered frame", true);
            }
          }, RESTTY_INIT_TIMEOUT_MS);
        });
      }
    } catch (err) {
      if (this.disposed || gen !== this.mountGen) return;
      this.fallbackFromRestty(err instanceof Error ? err.message : String(err), true);
    }
  }

  fitCurrent() {
    if (this.disposed) return;
    if (this.xtermFit && this.xterm) {
      try {
        this.xtermFit.fit();
      } catch {
        /* ignore while hidden */
      }
      return;
    }
    const root = this.hostEl;
    if (!this.resttyTerm || !root || root.clientWidth <= 0 || root.clientHeight <= 0) return;
    const fontSize = Number(this.initOptions.fontSize) || 12;
    this.resize(
      Math.max(2, Math.floor(root.clientWidth / Math.max(1, fontSize * 0.6))),
      Math.max(1, Math.floor(root.clientHeight / Math.max(1, fontSize * 1.35))),
    );
  }

  write(data: string, callback?: () => void): void {
    if (this.disposed) {
      callback?.();
      return;
    }
    if (this.xterm) {
      this.xterm.write(data, callback);
      return;
    }
    if (this.resttyTerm && this.resttyReady) {
      this.recordResttyRecoveryChunk(data);
      this.resttyTerm.write(data, callback);
      return;
    }
    if (data) this.preReadyWrites.push(data);
    callback?.();
  }

  writeln(data = "", callback?: () => void): void {
    this.write(`${data}\r\n`, callback);
  }

  resize(cols: number, rows: number): void {
    if (this.disposed) return;
    const nextCols = Math.max(2, Math.trunc(cols));
    const nextRows = Math.max(1, Math.trunc(rows));
    this._cols = nextCols;
    this._rows = nextRows;
    if (this.xterm) {
      this.xterm.resize(nextCols, nextRows);
    } else if (this.resttyTerm) {
      this.resttyTerm.resize(nextCols, nextRows);
    }
  }

  focus(): void {
    if (this.disposed) return;
    if (this.xterm) {
      this.xterm.focus();
    } else if (this.resttyImeInput) {
      try {
        this.resttyImeInput.focus({ preventScroll: true });
      } catch {
        this.resttyImeInput.focus();
      }
    } else {
      this.resttyTerm?.focus();
    }
  }

  blur(): void {
    if (this.disposed) return;
    if (this.xterm) this.xterm.blur();
    else this.resttyTerm?.blur();
  }

  clear(): void {
    if (this.disposed) return;
    this.preReadyWrites.length = 0;
    if (this.xterm) this.xterm.clear();
    else this.resttyTerm?.clear();
  }

  reset(): void {
    if (this.disposed) return;
    this.preReadyWrites.length = 0;
    if (this.xterm) this.xterm.reset();
    else this.resttyTerm?.reset();
  }

  scrollToBottom(): void {
    if (this.disposed) return;
    this.xterm?.scrollToBottom();
  }

  refresh(start: number, end: number): void {
    if (this.disposed) return;
    this.xterm?.refresh(start, end);
  }

  clearTextureAtlas(): void {
    if (this.disposed) return;
    this.xterm?.clearTextureAtlas();
  }

  dispose(): void {
    if (this.disposed) return;
    this.disposed = true;
    this.teardownBackend();
    for (const addon of this.addons) {
      try {
        addon.dispose();
      } catch {
        /* ignore */
      }
    }
    this.addons.clear();
    this.dataListeners.clear();
    this.resizeListeners.clear();
    this.engineListeners.clear();
    this.preReadyWrites.length = 0;
    this.hostEl = null;
  }
}

export class FitAddon implements ManagedTerminalAddon {
  private terminal: Terminal | null = null;
  activate(terminal: Terminal) {
    this.terminal = terminal;
  }
  fit() {
    this.terminal?.fitCurrent();
  }
  dispose() {
    this.terminal = null;
  }
}

export class WebLinksAddon implements ManagedTerminalAddon {
  activate(_terminal: Terminal) {}
  dispose() {}
}

export class WebglAddon implements ManagedTerminalAddon {
  private lossHandler: (() => void) | null = null;
  activate(_terminal: Terminal) {}
  onContextLoss(handler: () => void) {
    this.lossHandler = handler;
  }
  triggerContextLoss() {
    this.lossHandler?.();
  }
  dispose() {
    this.lossHandler = null;
  }
}

export class ImageAddon implements ManagedTerminalAddon {
  public readonly imageOptions: Record<string, unknown>;
  constructor(options: Record<string, unknown> = {}) {
    this.imageOptions = options;
  }
  activate(_terminal: Terminal) {}
  dispose() {}
}
