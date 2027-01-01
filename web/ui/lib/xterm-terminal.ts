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

export type TerminalAddon = ITerminalAddon;

export type TerminalRendererMode = "auto" | "restty" | "xterm-webgl" | "xterm-dom";
export type ActiveTerminalEngine = "restty" | "xterm-webgl" | "xterm-dom";

export const TERMINAL_RENDERER_STORAGE_KEY = "rdevTerminal.renderer";
export const TERMINAL_RENDERER_EVENT = "rdev-terminal-renderer-change";

const RESTTY_WASM_READY_PROBE = "\u0000__rdev_wasm_ready_probe__";
const RESTTY_READY_TIMEOUT_MS = 3500;

export interface TerminalCapabilities {
  isMobile: boolean;
  isWebView: boolean;
  hasWebGPU: boolean;
  hasWebGL2: boolean;
  hasHardwareWebGL2: boolean;
  resttyRecommended: boolean;
  gpuRendererLabel: string;
}

let cachedCaps: TerminalCapabilities | null = null;
let resttySessionFailed = false;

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
 * Inspects browser & GPU capabilities to decide whether GPU-accelerated
 * Restty / xterm-webgl is safe or whether xterm DOM should be used.
 */
export function detectTerminalCapabilities(): TerminalCapabilities {
  if (cachedCaps) return cachedCaps;
  if (typeof window === "undefined" || typeof navigator === "undefined") {
    return {
      isMobile: false,
      isWebView: false,
      hasWebGPU: false,
      hasWebGL2: false,
      hasHardwareWebGL2: false,
      resttyRecommended: false,
      gpuRendererLabel: "",
    };
  }
  const ua = navigator.userAgent || "";
  const isAndroid = /Android/i.test(ua);
  const isIOS = /iPhone|iPad|iPod/i.test(ua) || (navigator.platform === "MacIntel" && navigator.maxTouchPoints > 1);
  const isWebView =
    /\bwv\b|WebView|MicroMessenger|WeChat|DingTalk|QQ\/|UCBrowser|Quark|VivoBrowser|HeyTapBrowser|MiuiBrowser/i.test(ua);
  const isCoarse = window.matchMedia?.("(pointer: coarse)").matches ?? false;
  const isSmallScreen = Math.min(window.screen?.width || 1024, window.screen?.height || 1024) <= 900;
  const isMobile = isAndroid || isIOS || isWebView || (isCoarse && isSmallScreen);

  const hasWebGPU = typeof (navigator as Navigator & { gpu?: unknown }).gpu !== "undefined";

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

  // Restty requires hardware GPU (WebGPU or WebGL2) on non-mobile desktop
  // browsers. Android/iOS/WebView browsers frequently exhibit black WebGPU
  // swapchains or fail remote font fetches without window.queryLocalFonts().
  const resttyRecommended = !isMobile && !isWebView && (hasHardwareWebGL2 || hasWebGPU);

  cachedCaps = {
    isMobile,
    isWebView,
    hasWebGPU,
    hasWebGL2,
    hasHardwareWebGL2,
    resttyRecommended,
    gpuRendererLabel,
  };
  return cachedCaps;
}

export function resetTerminalCapabilityCacheForTests() {
  cachedCaps = null;
  resttySessionFailed = false;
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
    resttySessionFailed = false;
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
    if (!caps.hasWebGPU && !caps.hasWebGL2) return "xterm-dom";
    return "restty";
  }
  // Auto mode: GPU accelerated by default where compatible, DOM fallback on mobile/incompatible.
  if (caps.isMobile || caps.isWebView) return "xterm-dom";
  if (caps.resttyRecommended && !resttySessionFailed) return "restty";
  if (caps.hasHardwareWebGL2) return "xterm-webgl";
  return "xterm-dom";
}

interface ResttyTerminalLike {
  cols: number;
  rows: number;
  element: HTMLElement | null;
  options: Record<string, unknown>;
  restty?: {
    sendInput(text: string, source?: string): void;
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
  private resttyReady = false;
  private resttyProbeTimer: ReturnType<typeof setInterval> | null = null;
  private resttyWatchdogTimer: ReturnType<typeof setTimeout> | null = null;
  private preReadyWrites: string[] = [];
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
  }

  private teardownBackend() {
    this.mountGen += 1;
    this.clearResttyTimers();
    this.resttyReady = false;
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

  private fallbackFromRestty(reason: string) {
    if (this.disposed || !this.hostEl) return;
    console.warn(`[RDev Terminal] Restty unavailable (${reason}); falling back to xterm.js`);
    resttySessionFailed = true;
    const caps = detectTerminalCapabilities();
    const fallbackEngine: ActiveTerminalEngine =
      !caps.isMobile && !caps.isWebView && caps.hasHardwareWebGL2
        ? "xterm-webgl"
        : "xterm-dom";
    this.teardownBackend();
    this.engine = fallbackEngine;
    this.mountXterm(this.hostEl, fallbackEngine === "xterm-webgl");
    this.emitEngineChange(reason);
  }

  private async mountRestty(parent: HTMLElement, gen: number) {
    parent.removeAttribute("data-terminal-ready");
    parent.replaceChildren();
    try {
      const mod = await import("restty/xterm");
      if (this.disposed || gen !== this.mountGen || this.hostEl !== parent) return;
      const GhosttyTerminal = mod.Terminal as unknown as new (
        opts?: Record<string, unknown>,
      ) => ResttyTerminalLike;

      let markReady: (() => void) | null = null;
      const instance = new GhosttyTerminal({
        ...this.initOptions,
        cols: this._cols,
        rows: this._rows,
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
        this.resttyReady = true;
        this.clearResttyTimers();
        // Verify canvas actually attached & has non-zero context; otherwise fallback.
        const canvas = parent.querySelector("canvas");
        if (!canvas) {
          this.fallbackFromRestty("Restty canvas did not initialize");
          return;
        }
        const onContextLost = (ev: Event) => {
          ev.preventDefault();
          if (!this.disposed && gen === this.mountGen) {
            this.fallbackFromRestty("Restty GPU context lost");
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
            instance.write(chunk);
          }
        }
        this.fitCurrent();
        this.emitEngineChange();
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

      const probe = () => {
        if (this.resttyReady || this.disposed || gen !== this.mountGen) {
          this.clearResttyTimers();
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
        this.resttyWatchdogTimer = setTimeout(() => {
          if (!this.resttyReady && !this.disposed && gen === this.mountGen) {
            this.fallbackFromRestty("Restty GPU/WASM initialization timed out");
          }
        }, RESTTY_READY_TIMEOUT_MS);
      }
    } catch (err) {
      if (this.disposed || gen !== this.mountGen) return;
      this.fallbackFromRestty(err instanceof Error ? err.message : String(err));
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
    if (this.xterm) this.xterm.focus();
    else this.resttyTerm?.focus();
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
