/* TailRemote-style Dynamic-Island morphing frosted-glass HUD for fullscreen remote desktop.
 * Uses in-tree absolute dropdowns (no document.body Portal) so menus stay visible inside
 * the browser's native Element.requestFullscreen() top-layer. */
import { useEffect, useRef, useState } from "react";
import { Icon } from "./icon";
import { cn } from "../lib/utils";
import {
  DESKTOP_SCALE_OPTIONS,
  DesktopSvgIcon,
  formatDesktopScale,
  type DesktopScaleMode,
} from "./desktop-scale-control";

export interface DesktopFullscreenBarProps {
  visible: boolean;
  deviceName: string;
  frameLine: string;
  controlling: boolean;
  onToggleControl: () => void;
  scaleMode: DesktopScaleMode;
  onScaleModeChange: (next: DesktopScaleMode) => void;
  showAudio?: boolean;
  audioEnabled?: boolean;
  audioDisabled?: boolean;
  onToggleAudio?: () => void;
  showKeyframe?: boolean;
  onRequestKeyframe?: () => void;
  showTouchMode?: boolean;
  touchMode?: "mouse" | "direct";
  onToggleTouchMode?: () => void;
  touchModeLabel?: string;
  touchModeAria?: string;
  onScreenshot: () => void;
  connected: boolean;
  onExitFullscreen: () => void;
  onDisconnect: () => void;
}

export function DesktopFullscreenBar({
  visible,
  deviceName,
  frameLine,
  controlling,
  onToggleControl,
  scaleMode,
  onScaleModeChange,
  showAudio,
  audioEnabled,
  audioDisabled,
  onToggleAudio,
  showKeyframe,
  onRequestKeyframe,
  showTouchMode,
  touchMode,
  onToggleTouchMode,
  touchModeLabel,
  touchModeAria,
  onScreenshot,
  connected,
  onExitFullscreen,
  onDisconnect,
}: DesktopFullscreenBarProps) {
  const [expanded, setExpanded] = useState(true);
  const [pinned, setPinned] = useState(false);
  const [scaleMenuOpen, setScaleMenuOpen] = useState(false);
  const hideTimerRef = useRef<number | null>(null);
  const barRef = useRef<HTMLDivElement | null>(null);

  const clearHideTimer = () => {
    if (hideTimerRef.current !== null) {
      window.clearTimeout(hideTimerRef.current);
      hideTimerRef.current = null;
    }
  };

  const scheduleHide = (delay = 2200) => {
    clearHideTimer();
    if (pinned || scaleMenuOpen) return;
    hideTimerRef.current = window.setTimeout(() => {
      setExpanded(false);
    }, delay);
  };

  useEffect(() => {
    if (!visible) {
      clearHideTimer();
      setScaleMenuOpen(false);
      return;
    }
    setExpanded(true);
    scheduleHide(3000);
    return clearHideTimer;
  }, [visible, pinned]);

  useEffect(() => {
    if (!scaleMenuOpen) return;
    const onPointerDown = (e: PointerEvent) => {
      if (barRef.current && !barRef.current.contains(e.target as Node)) {
        setScaleMenuOpen(false);
      }
    };
    document.addEventListener("pointerdown", onPointerDown, true);
    return () => document.removeEventListener("pointerdown", onPointerDown, true);
  }, [scaleMenuOpen]);

  if (!visible) return null;

  const hudBtn =
    "inline-flex h-[30px] cursor-pointer items-center gap-1.5 rounded-full px-2.5 text-[13px] text-zinc-100/90 transition-colors hover:bg-white/14 hover:text-white disabled:cursor-not-allowed disabled:opacity-40";

  return (
    <div
      data-fullscreen-hud=""
      className="pointer-events-none absolute inset-x-0 top-0 z-50 flex flex-col items-center select-none"
    >
      <div
        onMouseEnter={() => {
          clearHideTimer();
          setExpanded(true);
        }}
        onClick={() => {
          clearHideTimer();
          setExpanded((v) => !v);
        }}
        title="移至顶部或点击展开控制栏"
        className="pointer-events-auto flex h-5 w-60 cursor-pointer items-start justify-center pt-1.5"
      >
        <span
          className={cn(
            "h-1.5 rounded-full bg-white/45 shadow-[0_2px_8px_rgba(0,0,0,0.5)] transition-all duration-200",
            expanded ? "w-10 opacity-0" : "w-16 opacity-85 hover:w-24 hover:bg-white/80",
          )}
        />
      </div>

      <nav
        ref={barRef}
        aria-label="全屏远程桌面控制栏"
        onMouseEnter={clearHideTimer}
        onMouseLeave={() => scheduleHide(1800)}
        style={{
          backdropFilter: "blur(20px) saturate(160%)",
          WebkitBackdropFilter: "blur(20px) saturate(160%)",
          boxShadow: "0 12px 32px rgba(0, 0, 0, 0.48), inset 0 1px 0 rgba(255, 255, 255, 0.14)",
        }}
        className={cn(
          "pointer-events-auto relative mx-3 -mt-2 flex max-w-[calc(100vw-24px)] origin-top flex-wrap items-center justify-center gap-1 rounded-full border border-white/15 bg-zinc-900/84 px-2 py-1 text-zinc-100 transition-all",
          expanded
            ? "scale-100 translate-y-0 opacity-100 duration-300 ease-[cubic-bezier(0.22,1,0.36,1)]"
            : "pointer-events-none -translate-y-2 scale-x-[0.16] scale-y-[0.18] opacity-0 duration-200 ease-[cubic-bezier(0.32,0,0.2,1)]",
        )}
      >
        <button
          type="button"
          aria-label={pinned ? "取消固定控制栏" : "固定控制栏"}
          aria-pressed={pinned}
          title={pinned ? "取消固定（鼠标移开自动隐藏）" : "固定控制栏"}
          onClick={() => setPinned((p) => !p)}
          className={cn(hudBtn, "w-[30px] justify-center px-0", pinned && "bg-white/20 text-white")}
        >
          <Icon name="Pin" className="size-3.5" />
        </button>

        <span className="max-w-40 truncate px-1 text-xs font-medium text-white" title={deviceName}>
          {deviceName}
        </span>

        {frameLine && (
          <span className="hidden rounded-full bg-white/10 px-2 py-0.5 font-mono text-[11px] text-zinc-300 tabular-nums lg:inline-flex">
            {frameLine}
          </span>
        )}

        <span aria-hidden="true" className="mx-0.5 h-4 w-px bg-white/14" />

        <button
          type="button"
          onClick={onToggleControl}
          className={cn(
            hudBtn,
            controlling && "bg-emerald-500/20 text-emerald-300 hover:bg-emerald-500/30",
          )}
        >
          <span
            aria-hidden="true"
            className={cn("size-1.5 rounded-full", controlling ? "bg-emerald-400" : "bg-zinc-500")}
          />
          <span>{controlling ? "控制中" : "仅查看"}</span>
        </button>

        {showAudio && onToggleAudio && (
          <button
            type="button"
            disabled={audioDisabled}
            onClick={onToggleAudio}
            title={audioEnabled ? "关闭远程声音" : "开启远程声音"}
            className={cn(hudBtn, audioEnabled && "bg-emerald-500/20 text-emerald-300")}
          >
            <DesktopSvgIcon name={audioEnabled ? "volumeOn" : "volumeOff"} size={14} />
            <span>{audioEnabled ? "声音开" : "声音"}</span>
          </button>
        )}

        {showTouchMode && onToggleTouchMode && (
          <button
            type="button"
            aria-label={touchModeAria}
            aria-pressed={touchMode === "mouse"}
            onClick={onToggleTouchMode}
            className={cn(hudBtn, touchMode === "mouse" && "bg-blue-500/25 text-blue-200")}
          >
            <svg
              className="size-3.5"
              viewBox="0 0 16 16"
              fill="none"
              stroke="currentColor"
              strokeWidth="1.5"
              strokeLinecap="round"
              strokeLinejoin="round"
              aria-hidden="true"
            >
              <rect x="4" y="2" width="8" height="12" rx="4" />
              <path d="M8 2v4.25" />
            </svg>
            <span>{touchModeLabel}</span>
          </button>
        )}

        <div className="relative">
          <button
            type="button"
            aria-label="缩放模式"
            aria-expanded={scaleMenuOpen}
            onClick={() => setScaleMenuOpen((v) => !v)}
            className={cn(hudBtn, scaleMenuOpen && "bg-white/16 text-white")}
          >
            <DesktopSvgIcon name="scale" size={14} />
            <span>{formatDesktopScale(scaleMode)}</span>
          </button>
          {scaleMenuOpen && (
            <div
              role="menu"
              style={{ backdropFilter: "blur(20px) saturate(160%)" }}
              className="absolute top-[calc(100%+10px)] left-1/2 z-50 w-56 -translate-x-1/2 rounded-xl border border-white/15 bg-zinc-900/94 p-1 text-xs text-zinc-100 shadow-2xl"
            >
              {DESKTOP_SCALE_OPTIONS.map((opt) => (
                <button
                  key={opt.mode}
                  type="button"
                  role="menuitem"
                  onClick={() => {
                    onScaleModeChange(opt.mode);
                    setScaleMenuOpen(false);
                  }}
                  className="flex w-full cursor-pointer items-center justify-between gap-2 rounded-lg px-2.5 py-1.5 text-left hover:bg-white/14"
                >
                  <span className="min-w-0 flex-1">
                    <span className="block font-medium text-white">{opt.label}</span>
                    <span className="block text-[11px] text-zinc-400">{opt.hint}</span>
                  </span>
                  {scaleMode === opt.mode && <Icon name="Check" className="size-3.5 shrink-0" />}
                </button>
              ))}
            </div>
          )}
        </div>

        <button
          type="button"
          title="保存截图"
          aria-label="截图"
          onClick={onScreenshot}
          className={cn(hudBtn, "w-[30px] justify-center px-0")}
        >
          <DesktopSvgIcon name="camera" size={14} />
        </button>

        {showKeyframe && onRequestKeyframe && (
          <button
            type="button"
            disabled={!connected}
            title="刷新关键帧"
            aria-label="刷新关键帧"
            onClick={onRequestKeyframe}
            className={cn(hudBtn, "w-[30px] justify-center px-0")}
          >
            <Icon name="RefreshCw" className="size-3.5" />
          </button>
        )}

        <span aria-hidden="true" className="mx-0.5 h-4 w-px bg-white/14" />

        <button type="button" onClick={onExitFullscreen} className={hudBtn}>
          <DesktopSvgIcon name="minimize" size={14} />
          <span>退出全屏</span>
        </button>

        <button
          type="button"
          onClick={onDisconnect}
          className="inline-flex h-[30px] cursor-pointer items-center gap-1 rounded-full px-2.5 text-[13px] text-rose-300 transition-colors hover:bg-rose-500/20 hover:text-rose-200"
        >
          <DesktopSvgIcon name="power" size={13} />
          <span>断开</span>
        </button>
      </nav>
    </div>
  );
}
