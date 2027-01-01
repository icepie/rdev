import { createTerminalRTC, type TerminalRTC } from "../lib/terminal-webrtc";
import { terminalMayTakeFocus } from "../lib/terminal-focus";
import { createTerminalLayout } from "../lib/terminal-layout";
import { useDevicePassword } from "../hooks/use-device-password";
import {
  useCallback,
  useEffect,
  useRef,
  useState,
} from "react";
import { createPortal } from "react-dom";
import { useSearchParams } from "react-router-dom";
import {
  Terminal as XTerm,
  FitAddon,
  WebLinksAddon,
  ImageAddon,
  getTerminalRendererPreference,
  setTerminalRendererPreference,
  resolveInitialEngine,
  TERMINAL_RENDERER_EVENT,
  type TerminalRendererMode,
  type ActiveTerminalEngine,
} from "../lib/xterm-terminal";
import {
  TerminalMobileBar,
  TERMINAL_KEYBOARD_BAR_STORAGE_KEY,
  applyMobileTerminalModifiers,
  detectTouchKeyboardDefault,
  type MobileTerminalModifiers,
} from "../components/terminal-mobile-bar";
import {
  DropdownMenu,
  DropdownMenuContent,
  DropdownMenuItem,
  DropdownMenuLabel,
  DropdownMenuSeparator,
  DropdownMenuTrigger,
} from "../components/dropdown-menu";
import { useI18n } from "../lib/i18n";
import { useDevices } from "../lib/devices";
import {
  wsURL,
  rememberDevicePassword,
  forgetDevicePassword,
} from "../lib/api";
import { useServerCapabilities } from "../lib/server-capabilities";
import {
  createKittyImageWriter,
  hasTerminalImageSequence,
  type KittyImageWriter,
} from "../lib/terminal-images";
import { readXtermTheme, readTerminalFontFamily } from "../lib/xterm-theme";
import { cn } from "../lib/utils";
import { Button } from "../components/button";
import { Input } from "../components/input";
import {
  Select,
  SelectContent,
  SelectItem,
  SelectTrigger,
  SelectValue,
} from "../components/select";
import { Icon } from "../components/icon";
import { OsIcon } from "../components/os-icon";
import { SplitPageShell, MobileSidebarTrigger } from "../components/split-layout";
import {
  clampSplitPairFraction,
  countPanes,
  listPanes,
  parseLayout,
  removePane,
  resizeSplit,
  serializeLayout,
  setFocus,
  singlePaneLayout,
  splitPane,
  type PaneNode,
  type SplitLayout,
} from "../lib/split-layout";
import { useIsCompactViewport } from "../components/hooks/use-compact-viewport";
import { SplitContainer } from "../components/agent/split-panes";
import { DeviceDropTarget } from "../components/device-rail";
import { COARSE_POINTER_HEADER_ICON_BUTTON_CLASS } from "../components/coarse-pointer-sizing";

/* ── Tab model ── */

type TabStatus = "disconnected" | "connecting" | "authing" | "connected";

interface TermTab {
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

interface TabMeta {
  id: number;
  deviceId: string;
  status: TabStatus;
  authOpen: boolean;
  authError: string;
  /** Bumped on every `auth` op so the overlay remounts (and re-auto-submits a
   * remembered password), matching the legacy page rebuilding its DOM box. */
  authRound: number;
}

const SPLIT_LAYOUT_KEY = "rdev.terminal.splitLayout";
const MAX_TERMINAL_PANES = 8;

const RENDERER_OPTIONS: { mode: TerminalRendererMode; key: string }[] = [
  { mode: "auto", key: "terminal.rendererAuto" },
  { mode: "restty", key: "terminal.rendererRestty" },
  { mode: "xterm-webgl", key: "terminal.rendererWebgl" },
  { mode: "xterm-dom", key: "terminal.rendererDom" },
];

function engineBadgeKey(engine: ActiveTerminalEngine): string {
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
interface PaneTabs {
  tabs: number[];
  active: number | null;
}


function closeTerminalRTC(tab: TermTab) {
  tab.rtc?.close();
  tab.rtc = null;
}
const terminalInputEncoder = new TextEncoder();

/* ── Layout helpers (ported from terminal.html) ── */

function refreshTerminalLayout(tab: TermTab, invalidateAtlas = false) {
  if (tab.opened) tab.layout.request(invalidateAtlas);
}

function doResize(tab: TermTab | undefined) {
  if (!tab) return;
  const pane = tab.pane;
  if (pane && (pane.clientWidth === 0 || pane.clientHeight === 0)) return;
  refreshTerminalLayout(tab);
}

function prepareTerminalInput(tab: TermTab, resize: () => void) {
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

function sendTerminalData(tab: TermTab | undefined, data: string) {
  if (!tab || tab.status !== "connected" || tab.needAuth) return;
  if (tab.rtc) tab.rtc.send(terminalInputEncoder.encode(data));
  else if (tab.ws?.readyState === WebSocket.OPEN) tab.ws.send(terminalInputEncoder.encode(data));
}

/* ── Page ── */

export function TerminalPage() {
  const { t } = useI18n();
  const { devices } = useDevices();
  const compact = useIsCompactViewport();
  const [searchParams] = useSearchParams();

  const [metas, setMetas] = useState<TabMeta[]>([]);
  const [rendererMode, setRendererMode] = useState<TerminalRendererMode>(
    () => getTerminalRendererPreference(),
  );
  const [activeEngine, setActiveEngine] = useState<ActiveTerminalEngine>(
    () => resolveInitialEngine(getTerminalRendererPreference()),
  );
  const [mobileModifiers, setMobileModifiers] = useState<MobileTerminalModifiers>({
    ctrl: false,
    alt: false,
  });
  const mobileModifiersRef = useRef<MobileTerminalModifiers>(mobileModifiers);
  mobileModifiersRef.current = mobileModifiers;
  const [touchKeyboardDefault, setTouchKeyboardDefault] = useState<boolean>(() =>
    detectTouchKeyboardDefault(),
  );
  const [keyboardBarOverride, setKeyboardBarOverride] = useState<"show" | "hide" | null>(() => {
    try {
      const saved = localStorage.getItem(TERMINAL_KEYBOARD_BAR_STORAGE_KEY);
      return saved === "show" || saved === "hide" ? saved : null;
    } catch {
      return null;
    }
  });
  const showKeyboardBar = keyboardBarOverride
    ? keyboardBarOverride === "show"
    : touchKeyboardDefault;

  useEffect(() => {
    const sync = () => setTouchKeyboardDefault(detectTouchKeyboardDefault());
    const mqCoarse = window.matchMedia?.("(pointer: coarse)");
    const mqAnyCoarse = window.matchMedia?.("(any-pointer: coarse)");
    mqCoarse?.addEventListener?.("change", sync);
    mqAnyCoarse?.addEventListener?.("change", sync);
    window.addEventListener("resize", sync, { passive: true });
    return () => {
      mqCoarse?.removeEventListener?.("change", sync);
      mqAnyCoarse?.removeEventListener?.("change", sync);
      window.removeEventListener("resize", sync);
    };
  }, []);

  const toggleKeyboardBar = useCallback(() => {
    const nextVisible = !showKeyboardBar;
    const nextOverride: "show" | "hide" = nextVisible ? "show" : "hide";
    setKeyboardBarOverride(nextOverride);
    try {
      localStorage.setItem(TERMINAL_KEYBOARD_BAR_STORAGE_KEY, nextOverride);
    } catch {
      /* storage unavailable */
    }
    requestAnimationFrame(() => {
      for (const tab of tabsRef.current.values()) {
        if (tab.opened) tab.layout.request();
      }
    });
  }, [showKeyboardBar]);

  const tabsRef = useRef(new Map<number, TermTab>());
  const counterRef = useRef(0);
  const resizeTimer = useRef<number | undefined>(undefined);

  /* Panes come from the shared split-tree (same system as the agent page):
   * each pane owns a tab strip; only the active tab's xterm is shown (a DOM
   * node can only live in one place), the rest stay connected in the
   * hidden parking container. The layout persists in localStorage. */
  const [splitLayout, setSplitLayout] = useState<SplitLayout>(
    () => parseLayout(localStorage.getItem(SPLIT_LAYOUT_KEY)) ?? singlePaneLayout(),
  );
  const splitLayoutRef = useRef(splitLayout);
  splitLayoutRef.current = splitLayout;
  useEffect(() => {
    localStorage.setItem(SPLIT_LAYOUT_KEY, serializeLayout(splitLayout));
  }, [splitLayout]);
  const [paneTabs, setPaneTabs] = useState<Map<string, PaneTabs>>(new Map());
  const focusedPane = splitLayout.focusedPaneId;
  const paneTabsRef = useRef(paneTabs);
  paneTabsRef.current = paneTabs;
  const focusedLeafRef = useRef(focusedPane);
  focusedLeafRef.current = focusedPane;
  const activeTabId = paneTabs.get(focusedPane)?.active ?? null;
  const activeTabIdRef = useRef<number | null>(null);
  activeTabIdRef.current = activeTabId;
  const leafHostsRef = useRef(new Map<string, HTMLDivElement>());
  const parkingRef = useRef<HTMLDivElement>(null);

  const patchMeta = useCallback(
    (id: number, patch: Partial<Omit<TabMeta, "id">>) => {
      setMetas((prev) => {
        const idx = prev.findIndex((m) => m.id === id);
        if (idx === -1) return prev;
        const cur = prev[idx];
        const nextMeta = { ...cur, ...patch };
        if (
          cur.status === nextMeta.status &&
          cur.authOpen === nextMeta.authOpen &&
          cur.authError === nextMeta.authError &&
          cur.authRound === nextMeta.authRound &&
          cur.deviceId === nextMeta.deviceId
        ) {
          return prev;
        }
        const next = prev.slice();
        next[idx] = nextMeta;
        return next;
      });
    },
    [],
  );

  const removeAuthOverlay = useCallback(
    (tab: TermTab) => {
      if (!tab.authOpen) return;
      tab.authOpen = false;
      patchMeta(tab.id, { authOpen: false });
    },
    [patchMeta],
  );

  const handleTerminalBytes = useCallback(
    (tab: TermTab, data: ArrayBuffer) => {
      if (tab.status === "disconnected") return;
      removeAuthOverlay(tab);
      if (tab.status !== "connected") {
        tab.status = "connected";
        patchMeta(tab.id, { status: "connected" });
      }
      const bytes = new Uint8Array(data);
      const text = tab.decoder.decode(bytes, { stream: true });
      if (
        tab.imageWriter.hasPending() ||
        hasTerminalImageSequence(bytes) ||
        text.endsWith("\x1b") ||
        text.endsWith("\x1b_")
      ) {
        tab.imageWriter.write(text);
      } else {
        tab.term.write(text);
      }
    },
    [patchMeta, removeAuthOverlay],
  );

  const connectTab = useCallback(
    (tab: TermTab) => {
      if (tab.ws) {
        tab.ws.onopen = null;
        tab.ws.onmessage = null;
        tab.ws.onclose = null;
        tab.ws.onerror = null;
        tab.ws.close();
        tab.ws = null;
      }
      tab.decoder = new TextDecoder();
      tab.imageWriter.reset();
      closeTerminalRTC(tab);
      tab.decoder = new TextDecoder();
      tab.status = "connecting";
      tab.needAuth = false;
      tab.authOpen = false;
      tab.pendingPassword = "";
      tab.term.reset();
      patchMeta(tab.id, { status: "connecting", authOpen: false, authError: "" });

      const ws = new WebSocket(
        wsURL("/terminal?rtc=1&device=" + encodeURIComponent(tab.deviceId)),
      );
      tab.ws = ws;
      ws.binaryType = "arraybuffer";

      ws.onopen = () => {
        if (tab.ws !== ws || tab.status === "disconnected") return;
        tab.status = "authing";
        patchMeta(tab.id, { status: "authing" });
      };

      ws.onmessage = (evt) => {
        if (tab.ws !== ws || tab.status === "disconnected") return;
        if (evt.data instanceof ArrayBuffer) {
          handleTerminalBytes(tab, evt.data);
          return;
        }
        if (evt.data instanceof Blob) {
          evt.data.arrayBuffer().then((buf) => {
            if (tab.ws === ws) handleTerminalBytes(tab, buf);
          });
          return;
        }
        // Text = JSON control
        let msg: Record<string, unknown>;
        try {
          msg = JSON.parse(String(evt.data));
        } catch {
          return;
        }
        if (msg.op === "rtc_start") {
          closeTerminalRTC(tab);
          tab.rtc = createTerminalRTC(ws, String(msg.sessionId ?? ""),
            Array.isArray(msg.iceServers) ? msg.iceServers as RTCIceServer[] : [],
            (data) => { if (tab.ws === ws) handleTerminalBytes(tab, data); },
            (message) => { if (tab.ws === ws) tab.term.write("\r\n\x1b[33m[" + message + "]\x1b[0m\r\n"); });
          return;
        }
        if (msg.op === "rtc_signal" || msg.op === "rtc_fallback") {
          tab.rtc?.signal(msg);
          return;
        }
        if (msg.op === "auth") {
          tab.needAuth = true;
          tab.status = "authing";
          tab.authOpen = true;
          patchMeta(tab.id, {
            status: "authing",
            authOpen: true,
            authError: "",
            authRound: ++tab.authRound,
          });
        } else if (msg.op === "auth_ok" || msg.op === "ready") {
          if (tab.pendingPassword) {
            rememberDevicePassword(tab.deviceId, tab.pendingPassword);
            tab.pendingPassword = "";
          }
          tab.needAuth = false;
          if (msg.op === "auth_ok") return;
          tab.rtc?.ready();
          tab.authOpen = false;
          tab.status = "connected";
          patchMeta(tab.id, { status: "connected", authOpen: false, authError: "" });
          if (tab.id === activeTabIdRef.current && terminalMayTakeFocus(tab.pane)) tab.term.focus();
          doResize(tab);
          tab.layout.flush();
          ws.send(JSON.stringify({ op: "resize", rows: tab.term.rows, cols: tab.term.cols }));
        } else if (msg.op === "auth_fail") {
          forgetDevicePassword(tab.deviceId);
          tab.pendingPassword = "";
          patchMeta(tab.id, {
            authError:
              typeof msg.message === "string" && msg.message
                ? msg.message
                : t("common.passwordWrong"),
          });
        } else if (msg.op === "exit") {
          closeTerminalRTC(tab);
          removeAuthOverlay(tab);
          tab.term.write(
            "\r\n\x1b[33m[" +
              t("terminal.exitCode", { code: String(msg.code ?? "") }) +
              "]\x1b[0m\r\n",
          );
          tab.status = "disconnected";
          patchMeta(tab.id, { status: "disconnected" });
          ws.close();
          if (tab.ws === ws) tab.ws = null;
        } else if (msg.op === "error") {
          removeAuthOverlay(tab);
          tab.term.write(
            "\r\n\x1b[31m[" +
              t("terminal.error", { message: String(msg.message ?? "") }) +
              "]\x1b[0m\r\n",
          );
          tab.status = "disconnected";
          patchMeta(tab.id, { status: "disconnected" });
        }
      };

      ws.onclose = () => {
        if (tab.ws !== ws) return;
        closeTerminalRTC(tab);
        removeAuthOverlay(tab);
        if (tab.ws === ws) tab.ws = null;
        if (tab.status !== "disconnected") {
          tab.status = "disconnected";
          tab.term.write(
            "\r\n\x1b[31m[" + t("terminal.closed") + "]\x1b[0m\r\n",
          );
          patchMeta(tab.id, { status: "disconnected" });
        }
      };
      ws.onerror = () => {
        if (tab.ws !== ws) return;
        closeTerminalRTC(tab);
        removeAuthOverlay(tab);
        tab.status = "disconnected";
        patchMeta(tab.id, { status: "disconnected" });
      };

      // Only send input when authenticated and connected
      if (!tab.handlersBound) {
        tab.handlersBound = true;
        tab.term.onData((data) => {
          const mods = mobileModifiersRef.current;
          if (mods.ctrl || mods.alt) {
            const { out, consumed } = applyMobileTerminalModifiers(data, mods);
            if (consumed) {
              mobileModifiersRef.current = { ctrl: false, alt: false };
              setMobileModifiers({ ctrl: false, alt: false });
            }
            sendTerminalData(tab, out);
            return;
          }
          sendTerminalData(tab, data);
        });
        tab.term.onResize(({ cols, rows }) => {
          if (tab.ws && tab.ws.readyState === WebSocket.OPEN && tab.status === "connected" && !tab.needAuth) {
            tab.ws.send(JSON.stringify({ op: "resize", rows, cols }));
          }
        });
      }
    },
    [handleTerminalBytes, patchMeta, removeAuthOverlay, t],
  );

  const createTab = useCallback(
    (deviceId: string, paneId?: string): number => {
      const id = ++counterRef.current;
      /* Pane host created imperatively (not React-rendered) so the node can
       * be re-parented between the parking container and split leaves
       * without React remounting it — the xterm instance survives moves. */
      const pane = document.createElement("div");
      pane.dataset.pane = String(id);
      pane.className =
        "absolute inset-0 touch-manipulation p-2 max-md:p-1 [&>.xterm]:h-full [&>.xterm]:w-full [&_.xterm-screen]:box-content [&_.xterm-viewport]:box-content [&_.xterm-viewport]:!bg-transparent [&_.xterm-screen_canvas]:block invisible pointer-events-none";
      const isCompact = window.matchMedia?.("(pointer: coarse)").matches ?? false;
      const term = new XTerm({
        cursorBlink: true,
        fontSize: isCompact ? 13 : 12,
        convertEol: true,
        fontFamily: readTerminalFontFamily(),
        letterSpacing: 0,
        theme: readXtermTheme(),
        allowProposedApi: true,
      });
      const fitAddon = new FitAddon();
      term.loadAddon(fitAddon);
      term.loadAddon(new WebLinksAddon());
      try {
        term.loadAddon(
          new ImageAddon({
            sixelSupport: true,
            iipSupport: true,
            sixelScrolling: true,
            pixelLimit: 8192 * 8192,
            sixelSizeLimit: 16 * 1024 * 1024,
            iipSizeLimit: 16 * 1024 * 1024,
            storageLimit: 64,
            showPlaceholder: false,
          }),
        );
      } catch (e) {
        console.warn("RDev image addon disabled:", e);
      }

      const tab: TermTab = {
        id,
        deviceId,
        rtc: null,
        ws: null,
        term,
        layout: createTerminalLayout({
          visible: () => tab.opened && pane.isConnected && !pane.classList.contains("invisible") && pane.clientWidth > 0 && pane.clientHeight > 0,
          fit: () => fitAddon.fit(),
          repaint: () => term.refresh(0, Math.max(0, term.rows - 1)),
          invalidate: () => term.clearTextureAtlas(),
        }),
        imageWriter: createKittyImageWriter(term),
        decoder: new TextDecoder(),
        status: "disconnected",
        needAuth: false,
        authOpen: false,
        authRound: 0,
        pendingPassword: "",
        opened: false,
        pane,
        handlersBound: false,
      };
      tabsRef.current.set(id, tab);
      setMetas((prev) => [
        ...prev,
        {
          id,
          deviceId,
          status: "disconnected",
          authOpen: false,
          authError: "",
          authRound: 0,
        },
      ]);
      const target = paneId ?? focusedLeafRef.current;
      setPaneTabs((prev) => {
        const next = new Map(prev);
        const pane = next.get(target) ?? { tabs: [], active: null };
        next.set(target, { tabs: [...pane.tabs, id], active: id });
        return next;
      });
      return id;
    },
    [],
  );

  /* Activate a tab within its pane; the pane takes focus (clicking a tab in
   * another pane is also how that pane gets focused). */
  const activateTab = useCallback((paneId: string, id: number) => {
    setSplitLayout((l) => setFocus(l, paneId));
    setPaneTabs((prev) => {
      const pane = prev.get(paneId);
      if (!pane || pane.active === id || !pane.tabs.includes(id)) return prev;
      const next = new Map(prev);
      next.set(paneId, { ...pane, active: id });
      return next;
    });
    const tab = tabsRef.current.get(id);
    if (tab) {
      refreshTerminalLayout(tab);
      setTimeout(() => tab.term.focus(), 0);
    }
  }, []);

  const closeTab = useCallback(
    (id: number) => {
      const idx = metas.findIndex((m) => m.id === id);
      if (idx === -1) return;
      const tab = tabsRef.current.get(id);
      if (tab) {
        if (tab.ws) {
          tab.ws.onopen = null;
          tab.ws.onmessage = null;
          tab.ws.onclose = null;
          tab.ws.onerror = null;
          tab.ws.close();
          tab.ws = null;
        }
        closeTerminalRTC(tab);
        tab.layout.dispose();
        tab.opened = false;
        tab.term.dispose();
        tab.pane?.remove();
        tabsRef.current.delete(id);
      }
      const next = metas.filter((m) => m.id !== id);
      setMetas(next);
      /* Remove from its pane strip: activate the sibling tab. Closing the
       * last tab immediately opens a fresh one on the same device — a pane
       * is never left empty. */
      const paneEntry = [...paneTabsRef.current.entries()].find(([, p]) =>
        p.tabs.includes(id),
      );
      if (paneEntry) {
        const [paneId, pane] = paneEntry;
        const idxInPane = pane.tabs.indexOf(id);
        const remaining = pane.tabs.filter((t) => t !== id);
        if (remaining.length === 0) {
          setPaneTabs((prev) => {
            const nextMap = new Map(prev);
            nextMap.delete(paneId);
            return nextMap;
          });
          /* Last tab gone: with multiple panes the pane itself closes; a
           * lone pane immediately opens a fresh tab on the same device — a
           * pane is never left empty. */
          if (countPanes(splitLayoutRef.current.root) > 1) {
            setSplitLayout((l) => removePane(l, paneId));
          } else {
            createTab(metas[idx].deviceId, paneId);
          }
          return;
        }
        const active =
          pane.active === id
            ? (remaining[Math.min(idxInPane, remaining.length - 1)] ?? null)
            : pane.active;
        setPaneTabs((prev) => {
          const nextMap = new Map(prev);
          nextMap.set(paneId, { tabs: remaining, active });
          return nextMap;
        });
        if (pane.active === id && focusedLeafRef.current === paneId) {
          const tab2 = active != null ? tabsRef.current.get(active) : undefined;
          if (tab2) setTimeout(() => tab2.term.focus(), 0);
        }
      }
    },
    [metas, createTab],
  );

  /* ── Split-tree pane management ── */

  const focusLeaf = useCallback((paneId: string) => {
    setSplitLayout((l) => setFocus(l, paneId));
    const tabId = paneTabsRef.current.get(paneId)?.active ?? null;
    if (tabId != null) {
      const tab = tabsRef.current.get(tabId);
      if (tab) setTimeout(() => tab.term.focus(), 0);
    }
  }, []);

  /* Rail drag-and-drop: the dropped device opens as a new tab in that
   * pane's strip. */
  const dropDeviceOnLeaf = useCallback(
    (paneId: string, deviceId: string) => {
      createTab(deviceId, paneId);
      setSplitLayout((l) => setFocus(l, paneId));
    },
    [createTab],
  );

  const handleLeafResize = useCallback((paneId: string) => {
    const tabId = paneTabsRef.current.get(paneId)?.active ?? null;
    const tab = tabId != null ? tabsRef.current.get(tabId) : undefined;
    if (tab) doResize(tab);
  }, []);

  /* Split a pane (agent-page style): the new pane immediately opens a tab
   * on the source pane's current device — no empty pane is ever shown. */
  const splitCurrentPane = useCallback(
    (paneId: string, side: "right" | "bottom") => {
      const l = splitLayoutRef.current;
      if (countPanes(l.root) >= MAX_TERMINAL_PANES) return;
      const before = new Set(listPanes(l.root).map((p) => p.paneId));
      const next = splitPane(l, paneId, side, null);
      const added = listPanes(next.root).find((p) => !before.has(p.paneId));
      setSplitLayout(
        added ? { ...next, focusedPaneId: added.paneId } : next,
      );
      if (added) {
        const srcActive = paneTabsRef.current.get(paneId)?.active ?? null;
        const deviceId =
          (srcActive != null
            ? tabsRef.current.get(srcActive)?.deviceId
            : undefined) ?? devices[0]?.id;
        if (deviceId) createTab(deviceId, added.paneId);
      }
    },
    [createTab, devices],
  );

  /* Close a pane outright: every tab in it is disposed, the pane leaves
   * the tree. Disposal is inlined (not a closeTab loop) because batched
   * updates would race on the shared pane map. */
  const closePane = useCallback((paneId: string) => {
    if (countPanes(splitLayoutRef.current.root) <= 1) return;
    const pane = paneTabsRef.current.get(paneId);
    if (!pane) return;
    for (const id of pane.tabs) {
      const tab = tabsRef.current.get(id);
      if (tab) {
        if (tab.ws) {
          tab.ws.onopen = null;
          tab.ws.onmessage = null;
          tab.ws.onclose = null;
          tab.ws.onerror = null;
          tab.ws.close();
          tab.ws = null;
        }
        closeTerminalRTC(tab);
        tab.layout.dispose();
        tab.opened = false;
        tab.term.dispose();
        tab.pane?.remove();
        tabsRef.current.delete(id);
      }
    }
    const ids = new Set(pane.tabs);
    setMetas((prev) => prev.filter((m) => !ids.has(m.id)));
    setPaneTabs((prev) => {
      const next = new Map(prev);
      next.delete(paneId);
      return next;
    });
    setSplitLayout((l) => removePane(l, paneId));
  }, []);

  /* Re-parent pane DOM nodes: shown tabs live in their leaf host; the rest
   * stay mounted (and connected) in the hidden parking container. */
  useEffect(() => {
    const parking = parkingRef.current;
    if (!parking) return;
    const shown = new Map<number, string>();
    for (const [leafId, pane] of paneTabs) {
      if (pane.active != null) shown.set(pane.active, leafId);
    }
    for (const tab of tabsRef.current.values()) {
      const pane = tab.pane;
      if (!pane) continue;
      const leafId = shown.get(tab.id);
      const host =
        leafId != null ? leafHostsRef.current.get(leafId) : undefined;
      const target: HTMLElement = host ?? parking;
      if (pane.parentElement !== target) target.appendChild(pane);
      pane.classList.toggle("invisible", !host);
      pane.classList.toggle("pointer-events-none", !host);
      if (host) doResize(tab);
    }
  }, [paneTabs, metas, splitLayout]);

  /* Mount terminals into their panes once rendered, then connect. */
  useEffect(() => {
    for (const tab of tabsRef.current.values()) {
      if (tab.opened || !tab.pane) continue;
      tab.term.onEngineChange((engine) => {
        if (tab.id === activeTabIdRef.current) {
          setActiveEngine(engine);
        }
        prepareTerminalInput(tab, () => doResize(tab));
        refreshTerminalLayout(tab);
      });
      tab.term.open(tab.pane);

      // Distinguish vertical scroll swipes from taps on touchscreens so
      // scrolling terminal history never accidentally pops up the soft keyboard.
      let touchStartY = 0;
      let touchMoved = false;
      tab.pane.addEventListener(
        "touchstart",
        (ev) => {
          if (ev.touches.length === 1) {
            touchStartY = ev.touches[0].clientY;
            touchMoved = false;
          }
        },
        { passive: true },
      );
      tab.pane.addEventListener(
        "touchmove",
        (ev) => {
          if (ev.touches.length === 1 && Math.abs(ev.touches[0].clientY - touchStartY) > 10) {
            touchMoved = true;
          }
        },
        { passive: true },
      );
      tab.pane.addEventListener("click", (ev) => {
        if (touchMoved) {
          touchMoved = false;
          return;
        }
        const target = ev.target as HTMLElement | null;
        if (target?.closest("a, button, input, form")) return;
        if (tab.opened && !tab.authOpen) tab.term.focus();
      });

      tab.opened = true;
      prepareTerminalInput(tab, () => doResize(tab));
      refreshTerminalLayout(tab);
      connectTab(tab);
      if (tab.id === activeTabIdRef.current) {
        setActiveEngine(tab.term.activeEngine);
        setTimeout(() => tab.term.focus(), 0);
      }
    }
  }, [metas, connectTab]);

  const handleSelectRenderer = useCallback((nextMode: TerminalRendererMode) => {
    setTerminalRendererPreference(nextMode);
    setRendererMode(nextMode);
    for (const tab of tabsRef.current.values()) {
      tab.term.switchRenderer(nextMode);
      refreshTerminalLayout(tab, true);
    }
    const active = activeTabIdRef.current != null
      ? tabsRef.current.get(activeTabIdRef.current)
      : undefined;
    setActiveEngine(active?.term.activeEngine ?? resolveInitialEngine(nextMode));
    if (active) setTimeout(() => active.term.focus(), 30);
  }, []);

  useEffect(() => {
    const onRendererEvent = (ev: Event) => {
      const nextMode = (ev as CustomEvent<TerminalRendererMode>).detail;
      if (!nextMode) return;
      setRendererMode(nextMode);
    };
    window.addEventListener(TERMINAL_RENDERER_EVENT, onRendererEvent);
    return () => window.removeEventListener(TERMINAL_RENDERER_EVENT, onRendererEvent);
  }, []);

  /* A pane is never empty: on load, every restored pane opens a tab
   * immediately — ?device= if given, otherwise the first device once the
   * list has loaded (terminal sessions can't survive a reload, so each
   * pane reconnects fresh). */
  const preselectDone = useRef(false);
  useEffect(() => {
    if (preselectDone.current) return;
    const target = searchParams.get("device") ?? devices[0]?.id;
    if (!target) {
      if (!devices.length) return; // wait for the device list
      preselectDone.current = true;
      return;
    }
    preselectDone.current = true;
    for (const p of listPanes(splitLayoutRef.current.root)) {
      createTab(target, p.paneId);
    }
  }, [devices, searchParams, createTab]);

  /* Viewport/font changes can affect every visible split, not just focus. */
  useEffect(() => {
    let disposed = false;
    const scheduleActiveResize = (delay = 80) => {
      if (disposed) return;
      window.clearTimeout(resizeTimer.current);
      resizeTimer.current = window.setTimeout(() => {
        for (const tab of tabsRef.current.values()) doResize(tab);
      }, delay);
    };
    const onWindowResize = () => scheduleActiveResize(100);
    window.addEventListener("resize", onWindowResize);
    const vp = window.visualViewport;
    const onVp = () => scheduleActiveResize(80);
    if (vp) {
      vp.addEventListener("resize", onVp);
      vp.addEventListener("scroll", onVp);
    }
    if (document.fonts?.ready) {
      document.fonts.ready.then(() => {
        if (disposed) return;
        for (const tab of tabsRef.current.values()) refreshTerminalLayout(tab, true);
      }).catch(() => {});
    }
    return () => {
      disposed = true;
      window.removeEventListener("resize", onWindowResize);
      if (vp) {
        vp.removeEventListener("resize", onVp);
        vp.removeEventListener("scroll", onVp);
      }
      window.clearTimeout(resizeTimer.current);
    };
  }, []);

  /* Re-read xterm colors when the app theme flips (.dark on <html>). */
  useEffect(() => {
    const observer = new MutationObserver(() => {
      const theme = readXtermTheme();
      for (const tab of tabsRef.current.values()) {
        tab.term.options.theme = theme;
        tab.term.options.fontFamily = readTerminalFontFamily();
        refreshTerminalLayout(tab, true);
      }
    });
    observer.observe(document.documentElement, {
      attributes: true,
      attributeFilter: ["class", "data-theme-preset"],
    });
    return () => observer.disconnect();
  }, []);

  /* Dispose everything on unmount. */
  useEffect(
    () => () => {
      for (const tab of tabsRef.current.values()) {
        if (tab.ws) {
          tab.ws.onopen = null;
          tab.ws.onmessage = null;
          tab.ws.onclose = null;
          tab.ws.onerror = null;
          tab.ws.close();
          tab.ws = null;
        }
        closeTerminalRTC(tab);
        tab.layout.dispose();
        tab.opened = false;
        tab.term.dispose();
      }
      tabsRef.current.clear();
    },
    [],
  );

  const activeTab = () => {
    const id = activeTabIdRef.current;
    return id != null ? tabsRef.current.get(id) : undefined;
  };

  const submitAuth = (tabId: number, password: string) => {
    const tab = tabsRef.current.get(tabId);
    if (!tab || !password) return false;
    if (tab.ws && tab.ws.readyState === WebSocket.OPEN) {
      patchMeta(tab.id, { authError: "" });
      tab.ws.send(JSON.stringify({ op: "auth", password }));
      tab.pendingPassword = password;
      return true;
    }
    patchMeta(tab.id, { authError: t("common.disconnected") });
    return false;
  };

  return (
    <SplitPageShell
      storageKey="rdev.split.terminal.rail"
      selectedDevice={metas.find((tab) => tab.id === activeTabId)?.deviceId}
      onDevicePick={(id) => createTab(id)}
    >
    <div className="page-workspace">
      {/* Split panes: each pane owns a tab strip; only the pane's active
       * tab is shown, the rest stay mounted (and connected) in the hidden
       * parking container so sessions survive. */}
      <div className="relative flex min-h-0 flex-1 flex-col overflow-hidden">
        <SplitContainer
          root={splitLayout.root}
          compact={compact && countPanes(splitLayout.root) > 1 ? {
            activePaneId: focusedPane,
            onSelect: paneId => setSplitLayout(layout => setFocus(layout, paneId)),
            label: t("terminal.splitPanes"),
            labelForPane: pane => {
              const index = listPanes(splitLayout.root).findIndex(item => item.paneId === pane.paneId);
              const active = paneTabs.get(pane.paneId)?.active;
              const device = metas.find(meta => meta.id === active)?.deviceId;
              return `${t("terminal.pane", { number: index + 1 })}${device ? ` · ${device}` : ""}`;
            },
          } : undefined}
          onResize={(path, childIndex, f) =>
            setSplitLayout((l) =>
              resizeSplit(l, path, childIndex, clampSplitPairFraction(f)),
            )
          }
          renderPane={(node: PaneNode) => {
            const paneId = node.paneId;
            const pane = paneTabs.get(paneId);
            const paneMetas = (pane?.tabs ?? [])
              .map((id) => metas.find((m) => m.id === id))
              .filter((m): m is TabMeta => m !== undefined);
            const activeMeta = paneMetas.find((m) => m.id === pane?.active);
            const paneCount = countPanes(splitLayout.root);
            return (
              <DeviceDropTarget
                key={paneId}
                className="flex h-full min-h-0 flex-col bg-sidebar"
                onDropDevice={(deviceId) => dropDeviceOnLeaf(paneId, deviceId)}
                onPointerDown={() => {
                  if (focusedLeafRef.current !== paneId) focusLeaf(paneId);
                }}
              >
                {/* Pane tab strip */}
                <div
                  className={cn(
                    "flex h-12 shrink-0 items-center gap-1.5 border-b bg-[var(--surface)]/85 px-2.5 text-xs select-none backdrop-blur-sm",
                    paneId === focusedPane
                      ? "border-b-primary/60"
                      : "border-b-border/70",
                  )}
                >
                  <MobileSidebarTrigger />
                  <div className="scrollbar-none flex min-w-0 flex-1 items-center gap-1 overflow-x-auto">
                    {paneMetas.map((m) => (
                      <div
                        key={m.id}
                        className={cn(
                          "flex h-8 min-w-0 max-w-56 shrink-0 items-center gap-1 rounded-[10px] pr-1 transition-all max-md:pointer-coarse:h-9",
                          m.id === pane?.active
                            ? "bg-[var(--raised)] text-foreground shadow-[var(--shadow-small)]"
                            : "text-muted-foreground hover:bg-sidebar-hover hover:text-foreground",
                        )}
                      >
                        <button
                          type="button"
                          aria-pressed={m.id === pane?.active}
                          title={m.deviceId}
                          onClick={() => activateTab(paneId, m.id)}
                          className="flex h-full min-w-0 cursor-pointer items-center gap-1.5 rounded-sm px-1.5 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-inset focus-visible:ring-ring"
                        >
                        <span
                          className={cn(
                            "size-1.5 shrink-0 rounded-full",
                            m.status === "connected"
                              ? "bg-success"
                              : m.status === "authing"
                                ? "bg-attention"
                                : "bg-destructive",
                          )}
                        />
                        <span className="max-w-[160px] truncate">{m.deviceId}</span>
                        </button>
                        <button
                          type="button"
                          aria-label={`${t("common.close")}: ${m.deviceId}`}
                          onClick={(e) => {
                            e.stopPropagation();
                            closeTab(m.id);
                          }}
                          className="cursor-pointer rounded-sm p-1 leading-none text-muted-foreground hover:bg-destructive/10 hover:text-destructive-text focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-ring max-md:pointer-coarse:flex max-md:pointer-coarse:size-9 max-md:pointer-coarse:shrink-0 max-md:pointer-coarse:items-center max-md:pointer-coarse:justify-center"
                        >
                          <Icon name="X" className="size-3" />
                        </button>
                      </div>
                    ))}
                    {/* New tab in THIS pane, on its active tab's device. */}
                    <button
                      type="button"
                      aria-label={t("terminal.newTab")}
                      disabled={!devices.length}
                      onClick={() => {
                        const deviceId =
                          activeMeta?.deviceId ?? devices[0]?.id;
                        if (!deviceId) return;
                        createTab(deviceId, paneId);
                        setSplitLayout((l) => setFocus(l, paneId));
                      }}
                      className={cn(COARSE_POINTER_HEADER_ICON_BUTTON_CLASS, "flex shrink-0 cursor-pointer items-center justify-center text-muted-foreground transition-colors hover:bg-state-hover hover:text-foreground disabled:opacity-40")}
                    >
                      <Icon name="Plus" className="size-3.5" />
                    </button>
                  </div>
                  {/* Renderer switcher + Pane split / close (agent-page style). */}
                  <div className="flex shrink-0 items-center gap-0.5">
                    {paneId === focusedPane && (
                      <>
                        <button
                          type="button"
                          aria-pressed={showKeyboardBar}
                          aria-label={t("terminal.keyboardBar")}
                          title={t("terminal.keyboardBar")}
                          onClick={toggleKeyboardBar}
                          className={cn(
                            COARSE_POINTER_HEADER_ICON_BUTTON_CLASS,
                            "mr-0.5 flex cursor-pointer items-center justify-center rounded-md border transition-colors",
                            showKeyboardBar
                              ? "border-primary/50 bg-primary/10 text-primary"
                              : "border-transparent text-muted-foreground hover:bg-state-hover hover:text-foreground",
                          )}
                        >
                          <Icon name="Keyboard" className="size-3.5" />
                        </button>
                        <DropdownMenu>
                        <DropdownMenuTrigger asChild>
                          <button
                            type="button"
                            aria-label={t("terminal.renderer")}
                            title={t("terminal.renderer")}
                            className="mr-0.5 flex h-7 shrink-0 cursor-pointer items-center gap-1 rounded-full border border-border/70 bg-[var(--raised)] px-2.5 text-[11px] font-medium text-muted-foreground shadow-[var(--shadow-small)] transition-colors hover:bg-accent hover:text-foreground pointer-coarse:h-8"
                          >
                            <Icon name="SlidersHorizontal" className="size-3 shrink-0" />
                            <span>{t(engineBadgeKey(activeEngine))}</span>
                          </button>
                        </DropdownMenuTrigger>
                        <DropdownMenuContent align="end" className="w-56">
                          <DropdownMenuLabel className="text-xs">
                            {t("terminal.renderer")}
                          </DropdownMenuLabel>
                          <DropdownMenuSeparator />
                          {RENDERER_OPTIONS.map((opt) => (
                            <DropdownMenuItem
                              key={opt.mode}
                              onSelect={() => handleSelectRenderer(opt.mode)}
                              className="flex items-center justify-between gap-2 text-xs"
                            >
                              <span>{t(opt.key)}</span>
                              {rendererMode === opt.mode && (
                                <Icon name="Check" className="size-3.5 text-primary" />
                              )}
                            </DropdownMenuItem>
                          ))}
                        </DropdownMenuContent>
                      </DropdownMenu>
                      </>
                    )}
                    <button
                      type="button"
                      aria-label={t("split.right")}
                      title={t("split.right")}
                      disabled={paneCount >= MAX_TERMINAL_PANES}
                      onClick={() => splitCurrentPane(paneId, "right")}
                      className={cn(COARSE_POINTER_HEADER_ICON_BUTTON_CLASS, "flex cursor-pointer items-center justify-center text-muted-foreground transition-colors hover:bg-state-hover hover:text-foreground disabled:opacity-40")}
                    >
                      <Icon name="PanelRight" className="size-3.5" />
                    </button>
                    <button
                      type="button"
                      aria-label={t("split.down")}
                      title={t("split.down")}
                      disabled={paneCount >= MAX_TERMINAL_PANES}
                      onClick={() => splitCurrentPane(paneId, "bottom")}
                      className={cn(COARSE_POINTER_HEADER_ICON_BUTTON_CLASS, "flex cursor-pointer items-center justify-center text-muted-foreground transition-colors hover:bg-state-hover hover:text-foreground disabled:opacity-40")}
                    >
                      <Icon name="PanelBottom" className="size-3.5" />
                    </button>
                    {paneCount > 1 && (
                      <button
                        type="button"
                        aria-label={t("split.close")}
                        title={t("split.close")}
                        onClick={() => closePane(paneId)}
                        className={cn(COARSE_POINTER_HEADER_ICON_BUTTON_CLASS, "flex cursor-pointer items-center justify-center text-muted-foreground transition-colors hover:bg-state-hover hover:text-foreground")}
                      >
                        <Icon name="X" className="size-3.5" />
                      </button>
                    )}
                  </div>
                </div>
                <div className="relative min-h-0 flex-1">
                  <LeafHost
                    leafId={paneId}
                    hostsRef={leafHostsRef}
                    onResize={handleLeafResize}
                  />
                  {!activeMeta && (
                    <div className="absolute inset-0 flex items-center justify-center px-4 text-center text-sm text-muted-foreground">
                      {t("terminal.emptyHint")}
                    </div>
                  )}
                </div>
              </DeviceDropTarget>
            );
          }}
        />
        <div ref={parkingRef} className="hidden" aria-hidden="true" />
        {metas.map((m) => {
          const tab = tabsRef.current.get(m.id);
          return m.authOpen && tab?.pane
            ? createPortal(
                <TabAuthOverlay
                  key={m.authRound}
                  deviceId={m.deviceId}
                  error={m.authError}
                  onSubmit={(pw) => submitAuth(m.id, pw)}
                  t={t}
                />,
                tab.pane,
              )
            : null;
        })}
      </div>

      {/* Touch / toggleable accessory keys & IME input bar */}
      <TerminalMobileBar
        visible={showKeyboardBar}
        modifiers={mobileModifiers}
        onToggleModifier={(mod) =>
          setMobileModifiers((prev) => ({ ...prev, [mod]: !prev[mod] }))
        }
        onSendData={(data) => {
          const tab = activeTab();
          if (!tab) return;
          const mods = mobileModifiersRef.current;
          if (mods.ctrl || mods.alt) {
            const { out, consumed } = applyMobileTerminalModifiers(data, mods);
            if (consumed) {
              mobileModifiersRef.current = { ctrl: false, alt: false };
              setMobileModifiers({ ctrl: false, alt: false });
            }
            sendTerminalData(tab, out);
          } else {
            sendTerminalData(tab, data);
          }
          tab.term.scrollToBottom();
          setTimeout(() => doResize(tab), 50);
        }}
        onFocusTerminal={() => {
          const tab = activeTab();
          if (tab) {
            tab.term.focus();
            setTimeout(() => doResize(tab), 50);
          }
        }}
        t={t}
      />
    </div>
    </SplitPageShell>
  );
}

/* Leaf drop-target for a tab's pane DOM node; reports resizes so the shown
 * terminal refits after divider drags. */
function LeafHost({
  leafId,
  hostsRef,
  onResize,
}: {
  leafId: string;
  hostsRef: { current: Map<string, HTMLDivElement> };
  onResize: (leafId: string) => void;
}) {
  const ref = useRef<HTMLDivElement>(null);
  useEffect(() => {
    const el = ref.current;
    if (!el) return;
    hostsRef.current.set(leafId, el);
    const observer = new ResizeObserver(() => onResize(leafId));
    observer.observe(el);
    return () => {
      observer.disconnect();
      hostsRef.current.delete(leafId);
    };
  }, [leafId, hostsRef, onResize]);
  return <div ref={ref} className="absolute inset-0" />;
}

/* ── Per-tab device password overlay (in-pane, mirrors the legacy auth box
 * and the Agent page's PasswordDialog behavior). Also mounted by the agent
 * right-panel terminal tabs. ── */

export function TabAuthOverlay({
  deviceId,
  error,
  onSubmit,
  t,
}: {
  deviceId: string;
  error: string;
  onSubmit: (pw: string) => boolean | void;
  t: (k: string, v?: Record<string, string | number>) => string;
}) {
  const { devicePasswordInputsHidden } = useServerCapabilities();
  const { value, setValue, busy, submit } = useDevicePassword({
    device: deviceId, error, onSubmit, clearOnError: true,
  });
  const inputRef = useRef<HTMLInputElement>(null);
  useEffect(() => { inputRef.current?.focus(); }, [deviceId, error]);

  return (
    <div className="absolute inset-0 z-10 flex overflow-y-auto bg-background/80 p-3 backdrop-blur-sm">
      <div className="page-empty-card">
        <h3 className="mb-1.5 flex items-center justify-center gap-1.5 text-base text-timeline-accent">
          <Icon name="Lock" className="size-4" />
          {t("terminal.authTitle")}
        </h3>
        <p className="mb-4 break-words text-[0.85rem] text-muted-foreground">
          {t("terminal.authDesc", { id: deviceId })}
        </p>
        <form
          onSubmit={(e) => {
            e.preventDefault();
            submit();
          }}
        >
          {!devicePasswordInputsHidden && <Input
            ref={inputRef}
            type="password"
            aria-label={t("common.password")}
            autoFocus
            value={value}
            placeholder={t("terminal.passwordPlaceholder")}
            autoComplete="current-password"
            onChange={(e) => setValue(e.target.value)}
            className="mb-3"
          />}
          <Button type="submit" className="w-full" disabled={busy || (!devicePasswordInputsHidden && !value)}>
            {busy ? t("common.connecting") : t("common.connect")}
          </Button>
          <div role="alert" className="mt-2 min-h-[1.2em] text-xs text-destructive-text">
            {error}
          </div>
        </form>
      </div>
    </div>
  );
}
