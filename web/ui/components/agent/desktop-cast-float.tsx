import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import { createPortal } from "react-dom";
import { AirhandCanvas, type AirhandStats } from "../airhand-canvas";
import { Icon } from "../icon";
import { getDevicePassword, wsURL } from "../../lib/api";
import { cn } from "../../lib/utils";
import type { AutomationCursor, AutomationView } from "./automation";

const DEFAULT_LONG_EDGE = 360;
const MIN_LONG_EDGE = 240;
const MAX_LONG_EDGE = 720;
const MARGIN = 16;
const DEFAULT_IDLE_TIMEOUT_MS = 45_000;

interface FloatBox {
  x: number;
  y: number;
  longEdge: number;
  moved: boolean;
}

function clamp(v: number, min: number, max: number): number {
  return Math.max(min, Math.min(max, v));
}

function computeSize(longEdge: number, aspect: number): { width: number; height: number } {
  const safeAspect = Number.isFinite(aspect) && aspect > 0.2 && aspect < 5 ? aspect : 16 / 9;
  const vw = typeof window !== "undefined" ? window.innerWidth : 1280;
  const vh = typeof window !== "undefined" ? window.innerHeight : 800;
  const maxW = Math.max(MIN_LONG_EDGE, Math.floor(vw * 0.6));
  const maxH = Math.max(160, Math.floor(vh * 0.6));
  const boundedLong = clamp(longEdge, MIN_LONG_EDGE, MAX_LONG_EDGE);

  let width: number;
  let height: number;
  if (safeAspect >= 1) {
    width = boundedLong;
    height = Math.round(boundedLong / safeAspect);
  } else {
    height = boundedLong;
    width = Math.round(boundedLong * safeAspect);
  }
  if (width > maxW) {
    width = maxW;
    height = Math.round(width / safeAspect);
  }
  if (height > maxH) {
    height = maxH;
    width = Math.round(height * safeAspect);
  }
  return { width: Math.max(180, width), height: Math.max(120, height) };
}

function clampPosition(x: number, y: number, width: number, height: number): { x: number; y: number } {
  const vw = typeof window !== "undefined" ? window.innerWidth : 1280;
  const vh = typeof window !== "undefined" ? window.innerHeight : 800;
  return {
    x: clamp(x, MARGIN, Math.max(MARGIN, vw - width - MARGIN)),
    y: clamp(y, MARGIN, Math.max(MARGIN, vh - height - MARGIN)),
  };
}

function resolveCursorPercent(
  cursor: AutomationCursor | undefined,
  stats: AirhandStats | null,
): { leftPct: number; topPct: number } | null {
  if (!cursor) return null;
  if (cursor.norm) {
    if (cursor.x < 0 || cursor.x > 1 || cursor.y < 0 || cursor.y > 1) return null;
    return { leftPct: cursor.x * 100, topPct: cursor.y * 100 };
  }
  if (stats && stats.width > 0 && stats.height > 0) {
    const nx = cursor.x / stats.width;
    const ny = cursor.y / stats.height;
    if (nx < 0 || nx > 1 || ny < 0 || ny > 1) return null;
    return { leftPct: nx * 100, topPct: ny * 100 };
  }
  return null;
}

export interface DesktopCastFloatProps {
  /** Active desktop automation view for the current conversation, if any. */
  automation: AutomationView | null;
  /** Monotonic counter incremented on every live `automation` message from server. */
  liveEventSeq: number;
  /** Conversation scope key; dismissing is scoped per thread+device. */
  scopeKey: string;
  /** Open the full desktop tab in the right panel. */
  onDockToPanel: (device: string) => void;
  /** Optional idle timeout before auto-hiding (ms). */
  idleTimeoutMs?: number;
}

/**
 * Floating live desktop preview ("app-cast" style) that automatically appears
 * when the Agent executes CUA or desktop automation on a connected device.
 * Streams via Airhand (WebCodecs) when available and overlays the Agent's
 * virtual pointer & click ripple without consuming model tokens.
 */
export function DesktopCastFloat({
  automation,
  liveEventSeq,
  scopeKey,
  onDockToPanel,
  idleTimeoutMs = DEFAULT_IDLE_TIMEOUT_MS,
}: DesktopCastFloatProps) {
  const [open, setOpen] = useState(false);
  const [pinned, setPinned] = useState(false);
  const [hovered, setHovered] = useState(false);
  const [connected, setConnected] = useState(false);
  const [fallbackReason, setFallbackReason] = useState<string | null>(null);
  const [stats, setStats] = useState<AirhandStats | null>(null);
  const [aspect, setAspect] = useState(16 / 9);
  const [rippleSeq, setRippleSeq] = useState<number>(0);

  const dismissedScopesRef = useRef<Set<string>>(new Set());
  const lastLiveSeqRef = useRef<number>(0);
  const [box, setBox] = useState<FloatBox>(() => {
    const { width, height } = computeSize(DEFAULT_LONG_EDGE, 16 / 9);
    const vw = typeof window !== "undefined" ? window.innerWidth : 1280;
    const vh = typeof window !== "undefined" ? window.innerHeight : 800;
    return {
      x: Math.max(MARGIN, vw - width - MARGIN - 12),
      y: Math.max(MARGIN, vh - height - MARGIN - 64),
      longEdge: DEFAULT_LONG_EDGE,
      moved: false,
    };
  });

  const device = automation?.kind === "desktop" ? automation.device : "";
  const isDesktopAutomation = Boolean(automation && automation.kind === "desktop" && device);

  // Open automatically on new live desktop automation events unless dismissed in this scope.
  useEffect(() => {
    if (!isDesktopAutomation || liveEventSeq <= 0 || liveEventSeq === lastLiveSeqRef.current) return;
    lastLiveSeqRef.current = liveEventSeq;
    const dismissKey = `${scopeKey}:${device}`;
    if (dismissedScopesRef.current.has(dismissKey)) return;
    setFallbackReason(null);
    setOpen(true);
  }, [isDesktopAutomation, liveEventSeq, scopeKey, device]);

  // Close when switching to a thread without desktop automation.
  useEffect(() => {
    if (!isDesktopAutomation) {
      setOpen(false);
    }
  }, [isDesktopAutomation, scopeKey]);

  // Idle auto-hide when neither hovered nor pinned.
  useEffect(() => {
    if (!open || pinned || hovered) return;
    const timer = window.setTimeout(() => {
      setOpen(false);
    }, idleTimeoutMs);
    return () => window.clearTimeout(timer);
  }, [open, pinned, hovered, liveEventSeq, idleTimeoutMs]);

  // Trigger click/drag/scroll ripple animation when cursor seq updates.
  const cursorSeq = automation?.cursor?.seq ?? 0;
  useEffect(() => {
    if (!cursorSeq) return;
    setRippleSeq(cursorSeq);
  }, [cursorSeq]);

  // Update aspect ratio from live video frames and keep inside viewport.
  const handleStats = useCallback((next: AirhandStats) => {
    setStats(next);
    if (next.width > 0 && next.height > 0) {
      const nextAspect = next.width / next.height;
      setAspect((prev) => (Math.abs(prev - nextAspect) > 0.02 ? nextAspect : prev));
    }
  }, []);

  const { width, height } = useMemo(() => computeSize(box.longEdge, aspect), [box.longEdge, aspect]);
  const pos = useMemo(() => clampPosition(box.x, box.y, width, height), [box.x, box.y, width, height]);

  // Keep inside viewport on window resize.
  useEffect(() => {
    if (!open) return;
    const onResize = () => {
      setBox((cur) => {
        const sz = computeSize(cur.longEdge, aspect);
        const clamped = clampPosition(cur.x, cur.y, sz.width, sz.height);
        return { ...cur, x: clamped.x, y: clamped.y };
      });
    };
    window.addEventListener("resize", onResize);
    return () => window.removeEventListener("resize", onResize);
  }, [open, aspect]);

  const wsEndpoint = useMemo(() => {
    if (!device) return "";
    const params = new URLSearchParams();
    const pw = getDevicePassword(device);
    if (pw) params.set("password", pw);
    const path = `/airhand-desktop/${encodeURIComponent(device)}/ws`;
    return wsURL(path + (params.toString() ? "?" + params.toString() : ""));
  }, [device]);

  // Drag to move float.
  const startDrag = useCallback(
    (e: React.PointerEvent<HTMLDivElement>) => {
      if (e.button !== 0) return;
      if ((e.target as HTMLElement).closest("button,[data-resize-handle]")) return;
      e.preventDefault();
      const startX = e.clientX;
      const startY = e.clientY;
      const origX = pos.x;
      const origY = pos.y;
      const onMove = (ev: PointerEvent) => {
        const next = clampPosition(origX + (ev.clientX - startX), origY + (ev.clientY - startY), width, height);
        setBox((cur) => ({ ...cur, x: next.x, y: next.y, moved: true }));
      };
      const onUp = () => {
        window.removeEventListener("pointermove", onMove);
        window.removeEventListener("pointerup", onUp);
        window.removeEventListener("pointercancel", onUp);
      };
      window.addEventListener("pointermove", onMove);
      window.addEventListener("pointerup", onUp);
      window.addEventListener("pointercancel", onUp);
    },
    [pos.x, pos.y, width, height],
  );

  // Corner resize (bottom-right or top-left).
  const startResize = useCallback(
    (corner: "nw" | "ne" | "sw" | "se") => (e: React.PointerEvent<HTMLDivElement>) => {
      if (e.button !== 0) return;
      e.preventDefault();
      e.stopPropagation();
      const startX = e.clientX;
      const startY = e.clientY;
      const origLong = box.longEdge;
      const origX = pos.x;
      const origY = pos.y;
      const origW = width;
      const origH = height;
      const onMove = (ev: PointerEvent) => {
        const dx = ev.clientX - startX;
        const dy = ev.clientY - startY;
        const signX = corner.includes("e") ? 1 : -1;
        const signY = corner.includes("s") ? 1 : -1;
        const delta = Math.abs(dx) >= Math.abs(dy) ? dx * signX : dy * signY;
        const nextLong = clamp(origLong + delta, MIN_LONG_EDGE, MAX_LONG_EDGE);
        const nextSz = computeSize(nextLong, aspect);
        const nextX = corner.includes("w") ? origX + (origW - nextSz.width) : origX;
        const nextY = corner.includes("n") ? origY + (origH - nextSz.height) : origY;
        const clamped = clampPosition(nextX, nextY, nextSz.width, nextSz.height);
        setBox({ x: clamped.x, y: clamped.y, longEdge: nextLong, moved: true });
      };
      const onUp = () => {
        window.removeEventListener("pointermove", onMove);
        window.removeEventListener("pointerup", onUp);
        window.removeEventListener("pointercancel", onUp);
      };
      window.addEventListener("pointermove", onMove);
      window.addEventListener("pointerup", onUp);
      window.addEventListener("pointercancel", onUp);
    },
    [box.longEdge, pos.x, pos.y, width, height, aspect],
  );

  const handleClose = useCallback(() => {
    if (device) {
      dismissedScopesRef.current.add(`${scopeKey}:${device}`);
    }
    setOpen(false);
  }, [scopeKey, device]);

  if (!open || !isDesktopAutomation || typeof document === "undefined") return null;

  const cursorPos = resolveCursorPercent(automation?.cursor, stats);
  const actionLabel = automation?.action || "desktop";
  const showAirhand = automation?.airhand !== false && !fallbackReason && Boolean(wsEndpoint);

  return createPortal(
    <div
      role="region"
      aria-label={`Live desktop preview: ${device}`}
      onPointerDown={startDrag}
      onMouseEnter={() => setHovered(true)}
      onMouseLeave={() => setHovered(false)}
      style={{
        left: pos.x,
        top: pos.y,
        width,
        height,
      }}
      className={cn(
        "group fixed z-[65] select-none overflow-hidden rounded-xl border border-border/80 bg-zinc-950 shadow-2xl ring-1 ring-black/20",
        "transition-shadow duration-150 hover:ring-primary/50",
      )}
    >
      {/* Live video stream */}
      {showAirhand ? (
        <div className="relative h-full w-full cursor-grab active:cursor-grabbing">
          <AirhandCanvas
            wsUrl={wsEndpoint}
            controlEnabled={false}
            fit="fit"
            quality={{
              fps: 24,
              bitrateKbps: 1500,
              maxShort: 540,
              adaptive: true,
              drawCursor: false,
            }}
            selectedDisplay={automation?.source}
            onConnected={() => setConnected(true)}
            onDisconnected={() => setConnected(false)}
            onFallbackRequired={(reason) => setFallbackReason(reason)}
            onStats={handleStats}
          />
          {!connected && (
            <div className="pointer-events-none absolute inset-0 flex flex-col items-center justify-center gap-1.5 bg-zinc-950/80 text-xs text-zinc-300">
              <span className="inline-block size-4 animate-spin rounded-full border-2 border-zinc-500 border-t-zinc-100" />
              <span>Connecting Airhand preview…</span>
            </div>
          )}
        </div>
      ) : (
        <div className="flex h-full w-full flex-col items-center justify-center gap-2 bg-zinc-950 px-4 text-center text-xs text-zinc-300">
          <Icon name="Monitor" className="size-6 text-zinc-400" />
          <div className="font-medium text-zinc-100">{device}</div>
          <div className="text-[11px] text-zinc-400">
            {fallbackReason || "Live Airhand preview unavailable on this device"}
          </div>
          <button
            type="button"
            onClick={() => {
              onDockToPanel(device);
              setOpen(false);
            }}
            className="mt-1 rounded-md bg-zinc-800 px-2.5 py-1 text-[11px] font-medium text-zinc-100 hover:bg-zinc-700"
          >
            Open Desktop Panel
          </button>
        </div>
      )}

      {/* Virtual Agent Cursor + Click Ripple Overlay */}
      {cursorPos && (
        <div
          className="pointer-events-none absolute z-20 transition-[left,top] duration-150 ease-out"
          style={{ left: `${cursorPos.leftPct}%`, top: `${cursorPos.topPct}%` }}
        >
          {rippleSeq > 0 && (automation?.cursor?.action === "click" || automation?.cursor?.action === "drag" || automation?.cursor?.action === "scroll") && (
            <span
              key={rippleSeq}
              className="absolute -left-3 -top-3 size-6 animate-ping rounded-full bg-amber-400/50"
              style={{ animationIterationCount: 1, animationDuration: "550ms" }}
            />
          )}
          <svg
            width="18"
            height="18"
            viewBox="0 0 18 18"
            className="drop-shadow-[0_1px_2px_rgba(0,0,0,0.85)]"
            aria-hidden="true"
          >
            <path
              d="M2 1.5L15.5 8.5L9.5 10.3L7.5 16L2 1.5Z"
              fill="#f59e0b"
              stroke="#ffffff"
              strokeWidth="1.4"
              strokeLinejoin="round"
            />
          </svg>
        </div>
      )}

      {/* Hover / Focus Frameless Titlebar */}
      <div
        className={cn(
          "absolute inset-x-0 top-0 z-30 flex items-center justify-between gap-2 bg-gradient-to-b from-black/80 via-black/45 to-transparent px-2.5 pb-3 pt-2 text-[11px] text-white transition-opacity duration-150",
          hovered || pinned || !connected ? "opacity-100" : "opacity-0 group-focus-within:opacity-100",
        )}
      >
        <div className="flex min-w-0 items-center gap-1.5">
          <span
            className={cn(
              "size-1.5 shrink-0 rounded-full",
              automation?.paused ? "bg-amber-400" : connected ? "bg-emerald-400" : "bg-zinc-400",
            )}
          />
          <span className="truncate font-medium">{device}</span>
          <span className="truncate rounded bg-white/15 px-1.5 py-0.5 text-[10px] text-zinc-200">
            {actionLabel}
          </span>
        </div>
        <div className="flex shrink-0 items-center gap-1">
          <button
            type="button"
            title={pinned ? "Unpin preview" : "Pin preview"}
            onClick={() => setPinned((p) => !p)}
            className={cn(
              "rounded p-1 hover:bg-white/20",
              pinned ? "bg-white/25 text-amber-300" : "text-zinc-200",
            )}
          >
            <Icon name="Pin" className="size-3.5" />
          </button>
          <button
            type="button"
            title="Open in right panel"
            onClick={() => {
              onDockToPanel(device);
              setOpen(false);
            }}
            className="rounded p-1 text-zinc-200 hover:bg-white/20"
          >
            <Icon name="PanelRight" className="size-3.5" />
          </button>
          <button
            type="button"
            title="Close preview"
            onClick={handleClose}
            className="rounded p-1 text-zinc-200 hover:bg-white/20"
          >
            <Icon name="X" className="size-3.5" />
          </button>
        </div>
      </div>

      {/* Bottom status pill (FPS / transport) on hover */}
      {stats && stats.width > 0 && (
        <div
          className={cn(
            "pointer-events-none absolute bottom-1.5 left-2 z-20 rounded bg-black/60 px-1.5 py-0.5 text-[10px] text-zinc-300 transition-opacity duration-150",
            hovered ? "opacity-100" : "opacity-0",
          )}
        >
          {stats.transport ? `${stats.transport.toUpperCase()} · ` : ""}
          {stats.width}×{stats.height} · {Math.round(stats.fps)} fps
        </div>
      )}

      {/* Four corner proportional resize handles */}
      {(["nw", "ne", "sw", "se"] as const).map((corner) => (
        <div
          key={corner}
          data-resize-handle={corner}
          onPointerDown={startResize(corner)}
          className={cn(
            "absolute z-30 size-3.5",
            corner === "nw" && "left-0 top-0 cursor-nwse-resize",
            corner === "ne" && "right-0 top-0 cursor-nesw-resize",
            corner === "sw" && "bottom-0 left-0 cursor-nesw-resize",
            corner === "se" && "bottom-0 right-0 cursor-nwse-resize",
          )}
        />
      ))}
    </div>,
    document.body,
  );
}
