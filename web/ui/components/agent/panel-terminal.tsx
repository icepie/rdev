import { terminalMayTakeFocus } from "../../lib/terminal-focus";
import { createTerminalLayout } from "../../lib/terminal-layout";
/* PanelTerminal: one device shell session inside an agent right-panel tab
 * (bb usePanelTerminals, scoped port). Self-contained xterm + /terminal WS
 * client mirroring the Terminal page's protocol (auth / auth_ok / auth_fail
 * / exit / error control frames, binary I/O, resize). The tab strip keeps
 * every terminal tab mounted (hidden when inactive) so sessions survive tab
 * switches; a page reload or panel unmount ends the session and the next
 * mount reconnects with a fresh shell. */
import { useCallback, useEffect, useRef, useState } from "react";
import {
  Terminal as XTerm,
  FitAddon,
  WebLinksAddon,
  ImageAddon,
  TERMINAL_RENDERER_EVENT,
  type TerminalRendererMode,
} from "../../lib/xterm-terminal";
import {
  wsURL,
  rememberDevicePassword,
  forgetDevicePassword,
} from "../../lib/api";
import {
  createKittyImageWriter,
  hasTerminalImageSequence,
  type KittyImageWriter,
} from "../../lib/terminal-images";
import { readXtermTheme, readTerminalFontFamily } from "../../lib/xterm-theme";
import { TabAuthOverlay } from "../../pages/Terminal";
import { Button } from "../button";
import { Icon } from "../icon";
import type { Translator } from "./types";

const inputEncoder = new TextEncoder();

type SessionStatus = "connecting" | "authing" | "connected" | "disconnected";

export function PanelTerminal({
  device,
  visible,
  t,
}: {
  device: string;
  /* false while another panel tab is active: the xterm stays mounted but is
   * display:none — fitting is deferred until the tab becomes visible. */
  visible: boolean;
  t: Translator;
}) {
  const visibleRef = useRef(visible);
  visibleRef.current = visible;
  const hostRef = useRef<HTMLDivElement>(null);
  const termRef = useRef<XTerm | null>(null);
  const layoutRef = useRef<ReturnType<typeof createTerminalLayout> | null>(null);
  const imageRef = useRef<KittyImageWriter | null>(null);
  const wsRef = useRef<WebSocket | null>(null);
  const decoderRef = useRef<TextDecoder>(new TextDecoder());
  const pendingPwRef = useRef("");
  const needAuthRef = useRef(false);
  const [status, setStatusState] = useState<SessionStatus>("connecting");
  const [authOpen, setAuthOpen] = useState(false);
  const [authError, setAuthError] = useState("");
  const [authRound, setAuthRound] = useState(0);
  const statusRef = useRef(status);
  const setStatus = useCallback((next: SessionStatus) => {
    statusRef.current = next;
    setStatusState(next);
  }, []);

  const connect = useCallback(() => {
    const term = termRef.current;
    if (!term) return;
    const prev = wsRef.current;
    if (prev) {
      prev.onopen = null;
      prev.onmessage = null;
      prev.onclose = null;
      prev.onerror = null;
      prev.close();
      wsRef.current = null;
    }
    decoderRef.current = new TextDecoder();
    pendingPwRef.current = "";
    needAuthRef.current = false;
    decoderRef.current = new TextDecoder();
    imageRef.current?.reset?.();
    term.reset();
    setStatus("connecting");
    setAuthOpen(false);
    setAuthError("");

    const ws = new WebSocket(
      wsURL("/terminal?device=" + encodeURIComponent(device)),
    );
    ws.binaryType = "arraybuffer";
    wsRef.current = ws;

    const writeBytes = (buf: ArrayBuffer) => {
      if (statusRef.current === "disconnected") return;
      setAuthOpen(false);
      if (statusRef.current !== "connected") setStatus("connected");
      const bytes = new Uint8Array(buf);
      const text = decoderRef.current.decode(bytes, { stream: true });
      const writer = imageRef.current;
      if (
        writer &&
        (writer.hasPending?.() ||
          hasTerminalImageSequence(bytes) ||
          text.endsWith("\x1b") ||
          text.endsWith("\x1b_"))
      ) {
        writer.write(text);
      } else {
        term.write(text);
      }
    };

    ws.onopen = () => {
      if (wsRef.current !== ws || statusRef.current === "disconnected") return;
      if (statusRef.current !== "connected") setStatus("authing");
    };
    ws.onmessage = (evt) => {
      if (wsRef.current !== ws || statusRef.current === "disconnected") return;
      if (evt.data instanceof ArrayBuffer) {
        writeBytes(evt.data);
        return;
      }
      if (evt.data instanceof Blob) {
        void evt.data.arrayBuffer().then((buf) => {
          if (wsRef.current === ws) writeBytes(buf);
        });
        return;
      }
      let msg: Record<string, unknown>;
      try {
        msg = JSON.parse(String(evt.data));
      } catch {
        return;
      }
      if (msg.op === "auth") {
        needAuthRef.current = true;
        setStatus("authing");
        setAuthError("");
        setAuthRound((r) => r + 1);
        setAuthOpen(true);
      } else if (msg.op === "auth_ok" || msg.op === "ready") {
        if (pendingPwRef.current) {
          rememberDevicePassword(device, pendingPwRef.current);
          pendingPwRef.current = "";
        }
        needAuthRef.current = false;
        setAuthOpen(false);
        setAuthError("");
        setStatus("connected");
        if (visibleRef.current) {
          layoutRef.current?.flush();
          if (terminalMayTakeFocus(hostRef.current?.parentElement ?? null)) term.focus();
        }
        ws.send(JSON.stringify({ op: "resize", rows: term.rows, cols: term.cols }));
      } else if (msg.op === "auth_fail") {
        forgetDevicePassword(device);
        pendingPwRef.current = "";
        setAuthError(
          typeof msg.message === "string" && msg.message
            ? msg.message
            : t("common.passwordWrong"),
        );
      } else if (msg.op === "exit") {
        setAuthOpen(false);
        term.write(
          "\r\n\x1b[33m[" +
            t("terminal.exitCode", { code: String(msg.code ?? "") }) +
            "]\x1b[0m\r\n",
        );
        setStatus("disconnected");
        ws.close();
        if (wsRef.current === ws) wsRef.current = null;
      } else if (msg.op === "error") {
        setAuthOpen(false);
        term.write(
          "\r\n\x1b[31m[" +
            t("terminal.error", { message: String(msg.message ?? "") }) +
            "]\x1b[0m\r\n",
        );
        setStatus("disconnected");
      }
    };
    ws.onclose = () => {
      if (wsRef.current !== ws) return;
      setAuthOpen(false);
      if (wsRef.current === ws) wsRef.current = null;
      if (statusRef.current !== "disconnected") {
        setStatus("disconnected");
        term.write("\r\n\x1b[31m[" + t("terminal.closed") + "]\x1b[0m\r\n");
      }
    };
    ws.onerror = () => {
      if (wsRef.current !== ws) return;
      setAuthOpen(false);
      setStatus("disconnected");
    };
  }, [device, t, setStatus]);

  /* Mount xterm once; bind input/resize; connect; tear down on unmount. */
  useEffect(() => {
    const host = hostRef.current;
    if (!host) return;
    const term = new XTerm({
      cursorBlink: true,
      fontSize: 12,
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
        }),
      );
    } catch {
      /* image protocols optional */
    }
    term.open(host);
    termRef.current = term;
    const layout = createTerminalLayout({
      visible: () => visibleRef.current && host.isConnected && host.clientWidth > 0 && host.clientHeight > 0,
      fit: () => fitAddon.fit(),
      repaint: () => term.refresh(0, Math.max(0, term.rows - 1)),
      invalidate: () => term.clearTextureAtlas(),
    });
    layoutRef.current = layout;
    document.fonts?.ready.then(() => layout.request(true)).catch(() => {});
    imageRef.current = createKittyImageWriter(term);

    term.onData((data) => {
      const ws = wsRef.current;
      if (ws && ws.readyState === WebSocket.OPEN && statusRef.current === "connected" && !needAuthRef.current) {
        ws.send(inputEncoder.encode(data));
      }
    });
    term.onResize(({ cols, rows }) => {
      const ws = wsRef.current;
      if (ws && ws.readyState === WebSocket.OPEN && statusRef.current === "connected" && !needAuthRef.current) {
        ws.send(JSON.stringify({ op: "resize", rows, cols }));
      }
    });

    /* Re-read xterm colors when the app theme flips (.dark on <html>). */
    const themeObserver = new MutationObserver(() => {
      term.options.theme = readXtermTheme();
      term.options.fontFamily = readTerminalFontFamily();
      layout.request(true);
    });
    themeObserver.observe(document.documentElement, {
      attributes: true,
      attributeFilter: ["class", "data-theme-preset"],
    });

    const onRendererChange = (ev: Event) => {
      const nextMode = (ev as CustomEvent<TerminalRendererMode>).detail;
      if (!nextMode) return;
      term.switchRenderer?.(nextMode);
      layout.request(true);
    };
    window.addEventListener(TERMINAL_RENDERER_EVENT, onRendererChange);

    connect();
    return () => {
      window.removeEventListener(TERMINAL_RENDERER_EVENT, onRendererChange);
      themeObserver.disconnect();
      const ws = wsRef.current;
      if (ws) {
        ws.onopen = null;
        ws.onmessage = null;
        ws.onclose = null;
        ws.onerror = null;
        ws.close();
        wsRef.current = null;
      }
      layout.dispose();
      layoutRef.current = null;
      term.dispose();
      termRef.current = null;
      imageRef.current = null;
    };
  }, [connect]);

  /* Fit when the tab becomes visible and on container resizes. */
  useEffect(() => {
    const host = hostRef.current;
    if (!host || !visible) return;
    const fit = () => layoutRef.current?.request();
    fit();
    const observer = new ResizeObserver(fit);
    observer.observe(host);
    return () => observer.disconnect();
  }, [visible]);

  const submitAuth = (password: string) => {
    if (!password) return false;
    const ws = wsRef.current;
    if (ws && ws.readyState === WebSocket.OPEN) {
      setAuthError("");
      ws.send(JSON.stringify({ op: "auth", password }));
      pendingPwRef.current = password;
      return true;
    }
    setAuthError(t("common.disconnected"));
    return false;
  };

  return (
    <div className="relative flex h-full min-h-0 flex-col bg-sidebar">
      <div
        ref={hostRef}
        className="min-h-0 w-full flex-1 overflow-hidden p-2"
      />
      {status === "disconnected" && (
        <div className="absolute top-2 right-2 z-10 flex items-center gap-2 rounded-md border border-border bg-popover px-2 py-1 shadow-sm">
          <span className="text-xs text-muted-foreground">
            {t("agent.terminalClosed")}
          </span>
          <Button
            size="sm"
            variant="outline"
            className="h-6 px-2 text-xs"
            onClick={connect}
          >
            <Icon name="RotateCcw" className="size-3" />
            {t("agent.terminalReconnect")}
          </Button>
        </div>
      )}
      {authOpen && (
        <TabAuthOverlay
          key={authRound}
          deviceId={device}
          error={authError}
          onSubmit={submitAuth}
          t={t}
        />
      )}
      {status === "connecting" && (
        <div className="absolute inset-0 z-10 flex items-center justify-center bg-background/60">
          <Icon name="Spinner" className="size-4 animate-spin motion-reduce:animate-none text-muted-foreground" />
        </div>
      )}
    </div>
  );
}
