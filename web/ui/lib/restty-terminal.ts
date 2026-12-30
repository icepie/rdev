import { Terminal as GhosttyTerminal } from "restty/xterm";
import type { TerminalAddon } from "restty/xterm";

export type { TerminalAddon };

export class Terminal extends GhosttyTerminal {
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
