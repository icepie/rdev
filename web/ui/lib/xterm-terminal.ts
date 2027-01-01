import { Terminal as XTermBase, type ITerminalAddon, type ITerminalOptions } from "@xterm/xterm";
import { FitAddon } from "@xterm/addon-fit";
import { WebLinksAddon } from "@xterm/addon-web-links";
import { WebglAddon } from "@xterm/addon-webgl";
import { ImageAddon } from "@xterm/addon-image";
import "@xterm/xterm/css/xterm.css";

export type TerminalAddon = ITerminalAddon;
export { FitAddon, WebLinksAddon, WebglAddon, ImageAddon };

/**
 * Thin wrapper around @xterm/xterm v6 (DOM renderer by default for universal
 * mobile/Android/WebView compatibility, with zero external CDN font fetches).
 * Marks the host pane with data-terminal-ready="true" once mounted.
 */
export class Terminal extends XTermBase {
  private hostEl: HTMLElement | null = null;

  constructor(options?: ITerminalOptions) {
    super(options);
  }

  override open(parent: HTMLElement): void {
    parent.removeAttribute("data-terminal-ready");
    super.open(parent);
    this.hostEl = parent;
    parent.setAttribute("data-terminal-ready", "true");
  }

  override dispose(): void {
    this.hostEl?.removeAttribute("data-terminal-ready");
    this.hostEl = null;
    super.dispose();
  }
}
