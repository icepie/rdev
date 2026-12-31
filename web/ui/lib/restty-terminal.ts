import { Terminal as GhosttyTerminal } from "restty/xterm";
import type { TerminalAddon } from "restty/xterm";

export type { TerminalAddon };

// Zero-effect probe text used solely to detect when Restty's async Ghostty WASM
// runtime has finished initializing. Intercepted and suppressed (returns null)
// inside beforeRenderOutput, which Restty only invokes once wasmReady && wasmHandle.
const WASM_READY_PROBE = "\u0000__rdev_wasm_ready_probe__";

type GhosttyOptions = ConstructorParameters<typeof GhosttyTerminal>[0];

export class Terminal extends GhosttyTerminal {
  private wasmReady = false;
  private preReadyWrites: string[] = [];
  private readyProbeTimer: ReturnType<typeof setInterval> | null = null;
  private onWasmReady: () => void = () => {};

  constructor(options: GhosttyOptions = {}) {
    const userServices = options?.services;
    let notifyReady: (() => void) | null = null;
    super({
      ...options,
      services: (ctx) => {
        const resolved =
          typeof userServices === "function" ? userServices(ctx) : (userServices ?? {});
        const userBeforeRenderOutput = resolved.beforeRenderOutput;
        return {
          ...resolved,
          beforeRenderOutput: (payload) => {
            notifyReady?.();
            if (payload.text === WASM_READY_PROBE) {
              return null;
            }
            return userBeforeRenderOutput?.(payload);
          },
        };
      },
    });
    this.onWasmReady = () => this.markWasmReady();
    notifyReady = () => this.onWasmReady();
  }

  private markWasmReady() {
    if (this.wasmReady) return;
    this.wasmReady = true;
    this.stopReadyProbe();
    this.element?.setAttribute("data-terminal-ready", "true");
    if (this.preReadyWrites.length > 0) {
      const queued = this.preReadyWrites.splice(0, this.preReadyWrites.length);
      for (const chunk of queued) {
        super.write(chunk);
      }
    }
  }

  private stopReadyProbe() {
    if (this.readyProbeTimer !== null) {
      clearInterval(this.readyProbeTimer);
      this.readyProbeTimer = null;
    }
  }

  open(parent: HTMLElement) {
    parent.removeAttribute("data-terminal-ready");
    super.open(parent);
    this.stopReadyProbe();
    // Probe periodically until Ghostty WASM finishes loading so buffered writes
    // flush promptly and callers can observe data-terminal-ready="true".
    const probe = () => {
      if (this.wasmReady) {
        this.stopReadyProbe();
        return;
      }
      this.restty?.sendInput(WASM_READY_PROBE, "pty");
    };
    probe();
    if (!this.wasmReady) {
      this.readyProbeTimer = setInterval(probe, 25);
    }
  }

  write(data: string, callback?: () => void) {
    if (this.restty && !this.wasmReady) {
      if (data) this.preReadyWrites.push(data);
      callback?.();
      return;
    }
    super.write(data, callback);
  }

  dispose() {
    this.stopReadyProbe();
    this.preReadyWrites.length = 0;
    this.wasmReady = false;
    super.dispose();
  }

  refresh(_start: number, _end: number) {}
  clearTextureAtlas() {}
}

export class FitAddon implements TerminalAddon {
  private terminal: GhosttyTerminal | null = null;
  activate(terminal: GhosttyTerminal) { this.terminal = terminal; }
  fit() {
    const terminal = this.terminal;
    const root = terminal?.element;
    if (!terminal || !root || root.clientWidth <= 0 || root.clientHeight <= 0) return;
    const fontSize = Number(terminal.options.fontSize) || 12;
    terminal.resize(
      Math.max(2, Math.floor(root.clientWidth / Math.max(1, fontSize * 0.6))),
      Math.max(1, Math.floor(root.clientHeight / Math.max(1, fontSize * 1.35))),
    );
  }
  dispose() { this.terminal = null; }
}

export class WebLinksAddon implements TerminalAddon {
  activate(_terminal: GhosttyTerminal) {}
  dispose() {}
}

export class WebglAddon implements TerminalAddon {
  activate(_terminal: GhosttyTerminal) {}
  onContextLoss(_handler: () => void) {}
  dispose() {}
}

export class ImageAddon implements TerminalAddon {
  constructor(_options?: Record<string, unknown>) {}
  activate(_terminal: GhosttyTerminal) {}
  dispose() {}
}
