import { createTerminalLayout } from "../../lib/terminal-layout";
import type { TerminalRTC } from "../../lib/terminal-webrtc";
import type { KittyImageWriter } from "../../lib/terminal-images";
import type {
  Terminal as XTerm,
  TerminalRendererMode,
  ActiveTerminalEngine,
} from "../../lib/xterm-terminal";

export type TabStatus = "disconnected" | "connecting" | "authing" | "connected";

export interface TermTab {
  id: number;
  deviceId: string;
  rtc: TerminalRTC | null;
  ws: WebSocket | null;
  term: XTerm;
  layout: ReturnType<typeof createTerminalLayout>;
  imageWriter: KittyImageWriter;
  decoder: TextDecoder;
  status: TabStatus;
  needAuth: boolean;
  authOpen: boolean;
  authRound: number;
  pendingPassword: string;
  opened: boolean;
  pane: HTMLElement | null;
  handlersBound: boolean;
}

export interface TabMeta {
  id: number;
  deviceId: string;
  status: TabStatus;
  authOpen: boolean;
  authError: string;
  /** Bumped on every `auth` op so the overlay remounts (and re-auto-submits a
   * remembered password), matching the legacy page rebuilding its DOM box. */
  authRound: number;
}

export const SPLIT_LAYOUT_KEY = "rdev.terminal.splitLayout";
export const MAX_TERMINAL_PANES = 8;

export const RENDERER_OPTIONS: { mode: TerminalRendererMode; key: string }[] = [
  { mode: "auto", key: "terminal.rendererAuto" },
  { mode: "restty", key: "terminal.rendererRestty" },
  { mode: "xterm-webgl", key: "terminal.rendererWebgl" },
  { mode: "xterm-dom", key: "terminal.rendererDom" },
];

export function engineBadgeKey(engine: ActiveTerminalEngine): string {
  switch (engine) {
    case "restty":
      return "terminal.rendererBadgeRestty";
    case "xterm-webgl":
      return "terminal.rendererBadgeWebgl";
    default:
      return "terminal.rendererBadgeDom";
  }
}

/* One pane's tab strip: ordered tab ids plus which one is shown. */
export interface PaneTabs {
  tabs: number[];
  active: number | null;
}

export function closeTerminalRTC(tab: TermTab) {
  tab.rtc?.close();
  tab.rtc = null;
}

const terminalInputEncoder = new TextEncoder();

/* ── Layout helpers (ported from terminal.html) ── */

export function refreshTerminalLayout(tab: TermTab, invalidateAtlas = false) {
  if (tab.opened) tab.layout.request(invalidateAtlas);
}

export function doResize(tab: TermTab | undefined) {
  if (!tab) return;
  const pane = tab.pane;
  if (pane && (pane.clientWidth === 0 || pane.clientHeight === 0)) return;
  refreshTerminalLayout(tab);
}

export function prepareTerminalInput(tab: TermTab, resize: () => void) {
  const textarea = tab.pane?.querySelector("textarea");
  if (!textarea) return;
  textarea.setAttribute("inputmode", "text");
  textarea.setAttribute("enterkeyhint", "enter");
  textarea.setAttribute("autocapitalize", "off");
  textarea.setAttribute("autocomplete", "off");
  textarea.setAttribute("autocorrect", "off");
  textarea.setAttribute("spellcheck", "false");
  textarea.addEventListener("compositionend", () => setTimeout(resize, 30));
  textarea.addEventListener("focus", () => setTimeout(resize, 80));
}

export function sendTerminalData(tab: TermTab | undefined, data: string) {
  if (!tab || tab.status !== "connected" || tab.needAuth) return;
  if (tab.rtc) tab.rtc.send(terminalInputEncoder.encode(data));
  else if (tab.ws?.readyState === WebSocket.OPEN) tab.ws.send(terminalInputEncoder.encode(data));
}
