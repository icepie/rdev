import type { MutableRefObject, RefObject } from "react";
import {
  desktopDecoderStatus,
  desktopEncoderRecoveryFormat,
  desktopEncoderStatus,
} from "../../lib/desktop-media";
import {
  connectDesktopRTC,
  type DesktopRTCConnection,
} from "../../lib/desktop-webrtc";
import type { DesktopCanvasInput } from "../../lib/desktop-input";
import type { DesktopH264Decoder } from "../../lib/desktop-h264";
import type {
  ClipCaps,
  ClipItem,
  ConnMode,
  DesktopDevice,
  StatusCls,
} from "../../lib/desktop-model";
import {
  forgetDevicePassword,
  getDevicePassword,
  rememberDevicePassword,
  wsURL,
} from "../../lib/api";
import type { Settings } from "./settings";

export interface LegacyDesktopConnectContext {
  wsRef: MutableRefObject<WebSocket | null>;
  rtcRef: MutableRefObject<DesktopRTCConnection | null>;
  rtcSessionRef: MutableRefObject<string>;
  connSeqRef: MutableRefObject<number>;
  remoteInputRef: MutableRefObject<boolean>;
  lastCloseMsgRef: MutableRefObject<string>;
  forcedFormatRef: MutableRefObject<string | null>;
  desktopReconnectDelayRef: MutableRefObject<number>;
  controlPreferenceSet: MutableRefObject<boolean>;
  currentSourceRef: MutableRefObject<string>;
  settingsRef: MutableRefObject<Settings>;
  passwordRef: MutableRefObject<string>;
  canvasRef: RefObject<HTMLCanvasElement | null>;
  h264Ref: MutableRefObject<DesktopH264Decoder | null>;
  h264: () => DesktopH264Decoder;
  desktopInput: DesktopCanvasInput;
  desktopOptions: () => Record<string, unknown>;
  desktopQuery: () => string;
  setConnMode: (mode: ConnMode) => void;
  setPassword: (pw: string) => void;
  setStatus: (text: string, cls?: StatusCls) => void;
  setSessionReady: (ready: boolean) => void;
  setCanvasShown: (shown: boolean) => void;
  setControlDisabled: (disabled: boolean) => void;
  setControlActive: (active: boolean) => void;
  setCursorHidden: (hidden: boolean) => void;
  setSessionInfo: (info: string) => void;
  setClipboardCapabilities: (caps: ClipCaps | null) => void;
  handleRemoteClipboard: (payload: { items?: ClipItem[]; text?: string }) => void;
  failRemoteClipboard: (message: string) => void;
  stopClipboardSync: () => void;
  updateSettings: (patch: Partial<Settings>) => void;
  saveDesktopSettings: () => void;
  resetFrameStats: () => void;
  updateFrameInfo: () => void;
  drawFrame: (data: ArrayBuffer) => void;
  fallbackToMjpeg: () => void;
  desktopReleaseKeyboard: () => void;
  scheduleDesktopReconnect: (dev: string, connID: number) => void;
  t: () => (k: string) => string;
}

export function connectLegacyDesktopSession(
  ctx: LegacyDesktopConnectContext,
  dev: string,
  sel: DesktopDevice | undefined,
): void {
  ctx.setConnMode("desktop");
  ctx.remoteInputRef.current = false;
  ctx.h264Ref.current?.close();
  ctx.resetFrameStats();
  const ws = new WebSocket(wsURL("/desktop?" + ctx.desktopQuery()));
  ctx.wsRef.current = ws;
  const connID = ++ctx.connSeqRef.current;
  ctx.lastCloseMsgRef.current = "";
  ws.binaryType = "arraybuffer";
  ctx.setStatus(ctx.t()("common.connecting"));
  let retryAfterClose = true;

  ws.onmessage = async (evt) => {
    if (connID !== ctx.connSeqRef.current || ctx.wsRef.current !== ws) return;
    if (evt.data instanceof ArrayBuffer) {
      if (ctx.rtcRef.current?.dataChannel.readyState === "open") return;
      ctx.drawFrame(evt.data);
      return;
    }
    const msg = JSON.parse(evt.data);
    const tt = ctx.t();
    if (msg.op === "auth") {
      ctx.setStatus(msg.message || tt("desktop.authRequired"), "warn");
      const saved = getDevicePassword(dev);
      if (saved && !ctx.passwordRef.current) {
        ctx.passwordRef.current = saved;
        ctx.setPassword(saved);
      }
      if (ctx.passwordRef.current) {
        ws.send(
          JSON.stringify({
            op: "auth",
            password: ctx.passwordRef.current,
            ...ctx.desktopOptions(),
          }),
        );
      }
    } else if (msg.op === "auth_ok") {
      if (ctx.passwordRef.current) rememberDevicePassword(dev, ctx.passwordRef.current);
      ctx.setStatus(tt("desktop.starting"));
      if (typeof msg.session === "string" && msg.session) {
        ctx.rtcRef.current?.close();
        ctx.rtcSessionRef.current = msg.session;
        const session = msg.session;
        const rtc: DesktopRTCConnection | null = await connectDesktopRTC({
          device: dev,
          session,
          password: ctx.passwordRef.current,
          supported: sel?.desktop?.rtc === true,
          isCurrent: () =>
            connID === ctx.connSeqRef.current &&
            ctx.wsRef.current === ws &&
            ctx.rtcSessionRef.current === session,
          onMessage: (event) => {
            if (!rtc || ctx.rtcRef.current !== rtc || ctx.rtcSessionRef.current !== session) {
              return;
            }
            if (event.data instanceof ArrayBuffer) ctx.drawFrame(event.data);
          },
          onState: (state) => {
            if (rtc && (state === "failed" || state === "closed") && ctx.rtcRef.current === rtc) {
              ctx.rtcRef.current = null;
              ctx.rtcSessionRef.current = "";
              rtc.close();
            }
          },
        });
        if (
          connID === ctx.connSeqRef.current &&
          ctx.wsRef.current === ws &&
          ctx.rtcSessionRef.current === session
        ) {
          ctx.rtcRef.current = rtc;
        } else {
          rtc?.close();
        }
      }
    } else if (msg.op === "auth_fail") {
      retryAfterClose = false;
      forgetDevicePassword(dev);
      ctx.setStatus(msg.message || tt("common.passwordWrong"), "err");
    } else if (msg.op === "starting") {
      ctx.setSessionReady(false);
      ctx.setStatus(tt("desktop.starting"));
    } else if (msg.op === "ready") {
      ctx.setSessionReady(true);
      ctx.desktopReleaseKeyboard();
      ctx.desktopReconnectDelayRef.current = 1000;
      const canvas = ctx.canvasRef.current;
      if (canvas) {
        canvas.width = msg.width || 1;
        canvas.height = msg.height || 1;
      }
      ctx.setCanvasShown(true);
      ctx.currentSourceRef.current = msg.source || "";
      const rawDecMode = ctx.settingsRef.current.decoderMode;
      const h264DecoderMode =
        rawDecMode === "webcodecs-hw" || rawDecMode === "webcodecs-sw" ? rawDecMode : "auto";
      if (msg.format === "h264" && !ctx.h264().setup({ ...msg, decoderMode: h264DecoderMode })) {
        ctx.fallbackToMjpeg();
      }
      if (msg.inputBackend && msg.inputBackend !== ctx.settingsRef.current.inputBackend) {
        ctx.updateSettings({ inputBackend: msg.inputBackend });
      }
      ctx.remoteInputRef.current = !!(msg.desktop && msg.desktop.input);
      ctx.setControlDisabled(!ctx.remoteInputRef.current);
      let control = ctx.settingsRef.current.control;
      if (ctx.remoteInputRef.current && !ctx.controlPreferenceSet.current) control = true;
      if (!ctx.remoteInputRef.current) control = false;
      if (control !== ctx.settingsRef.current.control) ctx.updateSettings({ control });
      ctx.setControlActive(control && ctx.remoteInputRef.current);
      ctx.setCursorHidden(ctx.settingsRef.current.showCursor);
      if (ctx.remoteInputRef.current && !ctx.controlPreferenceSet.current) {
        ctx.saveDesktopSettings();
      }
      ctx.updateFrameInfo();
      const source = ctx.currentSourceRef.current ? ` · ${ctx.currentSourceRef.current}` : "";
      const encoder = desktopEncoderStatus(msg, tt);
      const decoder = desktopDecoderStatus(msg.format, rawDecMode, tt);
      const w = canvas?.width || 0;
      const h = canvas?.height || 0;
      ctx.setSessionInfo(
        `${w}×${h}${source}${encoder ? ` · ${encoder}` : ""}${decoder ? ` · ${tt("desktop.decoder")}: ${decoder}` : ""}`,
      );
      ctx.setStatus(tt("index.desktopReady"), "ok");
      ctx.setClipboardCapabilities(
        msg.desktop && msg.desktop.clipboard
          ? {
              supported: true,
              read: true,
              write: true,
              formats: ["text/plain", "text/html", "image/png", "text/uri-list"],
              maxBytes: 16777216,
            }
          : null,
      );
    } else if (msg.op === "error") {
      retryAfterClose = msg.retryable === true;
      ctx.lastCloseMsgRef.current = msg.message || tt("common.error");
      ctx.setStatus(ctx.lastCloseMsgRef.current, "err");
    } else if (msg.op === "closed") {
      ctx.setSessionReady(false);
      ctx.desktopInput.clear();
      ctx.remoteInputRef.current = false;
      const recoveryFormat = desktopEncoderRecoveryFormat(msg.format, msg.encoderBackend);
      if (recoveryFormat) {
        ctx.forcedFormatRef.current = recoveryFormat;
        retryAfterClose = true;
        ctx.desktopReconnectDelayRef.current = 1000;
      }
      ctx.lastCloseMsgRef.current = msg.message || tt("desktop.closed");
      ctx.setStatus(ctx.lastCloseMsgRef.current, msg.message ? "err" : "warn");
    } else if (msg.op === "clipboard_content") {
      ctx.handleRemoteClipboard({ items: msg.clipboardItems || [], text: msg.text || "" });
    } else if (msg.op === "clipboard_error") {
      ctx.failRemoteClipboard(msg.message || tt("desktop.clipboardRemoteError"));
    } else if (msg.op === "input_error") {
      ctx.setStatus(msg.message || tt("common.error"), "err");
    }
  };

  ws.onclose = () => {
    if (connID !== ctx.connSeqRef.current || ctx.wsRef.current !== ws) return;
    ctx.setSessionReady(false);
    ctx.desktopInput.clear();
    ctx.rtcRef.current?.close();
    ctx.rtcRef.current = null;
    ctx.rtcSessionRef.current = "";
    ctx.wsRef.current = null;
    ctx.stopClipboardSync();
    ctx.setClipboardCapabilities(null);
    ctx.h264Ref.current?.close();
    ctx.setStatus(
      ctx.lastCloseMsgRef.current || ctx.t()("desktop.closed"),
      ctx.lastCloseMsgRef.current ? "err" : "warn",
    );
    if (retryAfterClose) ctx.scheduleDesktopReconnect(dev, connID);
  };
}
