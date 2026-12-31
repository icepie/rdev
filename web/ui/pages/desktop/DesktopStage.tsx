import type { RefObject } from "react";
import type { ConnMode, StatusCls } from "../../lib/desktop-model";
import { DesktopFullscreenBar } from "../../components/desktop-fullscreen-bar";
import type { DesktopScaleMode } from "../../components/desktop-scale-control";
import {
  AirhandCanvas,
  type AirhandAudioStatus,
  type AirhandDisplayInfo,
  type AirhandSessionApi,
  type AirhandStats,
} from "../../components/airhand-canvas";
import { cn } from "../../lib/utils";

interface DesktopStageProps {
  stageRef: RefObject<HTMLDivElement | null>;
  canvasRef: RefObject<HTMLCanvasElement | null>;
  viewerRef: RefObject<HTMLDivElement | null>;
  videoRef: RefObject<HTMLVideoElement | null>;
  gpuCanvasRef: RefObject<HTMLCanvasElement | null>;
  overlayRef: RefObject<HTMLDivElement | null>;
  device: string;
  connMode: ConnMode;
  nxUrl: string;
  isFullscreen: boolean;
  scaleMode: DesktopScaleMode;
  controlActive: boolean;
  showCursor: boolean;
  canvasShown: boolean;
  canvasCursor: string | undefined;
  gpuDisplay: "none" | "video" | "canvas";
  gpuObjectFit: "none" | "fill" | "contain";
  gpuEmpty: { title: string; hint: string } | null;
  status: { text: string; cls: StatusCls };
  /* Airhand */
  airhandWsUrl: string | null;
  airhandSessionKey: number;
  airhandFps: number;
  airhandBitrateKbps: number;
  airhandAdaptive: boolean;
  airhandDisplay: string;
  airhandStats: AirhandStats | null;
  airhandAudio: AirhandAudioStatus;
  onAirhandConnected: () => void;
  onAirhandDisconnected: (reason?: string) => void;
  onAirhandFallbackRequired: (reason: string) => void;
  onAirhandDisplays: (displays: AirhandDisplayInfo[]) => void;
  onAirhandStats: (stats: AirhandStats | null) => void;
  onAirhandAudioStatus: (status: AirhandAudioStatus) => void;
  onAirhandReadyApi: (api: AirhandSessionApi | null) => void;
  onAirhandToggleAudio: () => void;
  onAirhandKeyframe: () => void;
  /* Bar actions */
  onToggleControlInFullscreen: () => void;
  onScaleModeChange: (next: DesktopScaleMode) => void;
  onScreenshot: () => void;
  onExitFullscreen: () => void;
  onDisconnectFromFullscreen: () => void;
  t: (k: string) => string;
}

export function DesktopStage({
  stageRef,
  canvasRef,
  viewerRef,
  videoRef,
  gpuCanvasRef,
  overlayRef,
  device,
  connMode,
  nxUrl,
  isFullscreen,
  scaleMode,
  controlActive,
  showCursor,
  canvasShown,
  canvasCursor,
  gpuDisplay,
  gpuObjectFit,
  gpuEmpty,
  status,
  airhandWsUrl,
  airhandSessionKey,
  airhandFps,
  airhandBitrateKbps,
  airhandAdaptive,
  airhandDisplay,
  airhandStats,
  airhandAudio,
  onAirhandConnected,
  onAirhandDisconnected,
  onAirhandFallbackRequired,
  onAirhandDisplays,
  onAirhandStats,
  onAirhandAudioStatus,
  onAirhandReadyApi,
  onAirhandToggleAudio,
  onAirhandKeyframe,
  onToggleControlInFullscreen,
  onScaleModeChange,
  onScreenshot,
  onExitFullscreen,
  onDisconnectFromFullscreen,
  t,
}: DesktopStageProps) {
  return (
    <div
      ref={stageRef}
      className={cn(
        "relative flex min-h-0 min-w-0 flex-1 overscroll-contain",
        isFullscreen ? "bg-black p-0" : "bg-surface-recessed p-2 sm:p-3",
        connMode === "nx" || connMode === "gpu" || connMode === "airhand"
          ? "flex-col items-stretch justify-start gap-2 overflow-hidden"
          : cn(
              "overflow-auto",
              scaleMode === "actual"
                ? "items-start justify-start"
                : "items-center justify-center",
            ),
      )}
    >
      <DesktopFullscreenBar
        visible={isFullscreen}
        deviceName={device || "Remote Desktop"}
        frameLine={
          connMode === "airhand" && airhandStats
            ? `${airhandStats.width}×${airhandStats.height} · ${airhandStats.fps} fps · ${Math.round(airhandStats.rttMs)} ms`
            : ""
        }
        controlling={controlActive}
        onToggleControl={onToggleControlInFullscreen}
        scaleMode={scaleMode}
        onScaleModeChange={onScaleModeChange}
        showAudio={connMode === "airhand"}
        audioEnabled={airhandAudio.enabled}
        audioDisabled={!airhandAudio.available}
        onToggleAudio={onAirhandToggleAudio}
        showKeyframe={connMode === "airhand"}
        onRequestKeyframe={onAirhandKeyframe}
        onScreenshot={onScreenshot}
        connected={Boolean(airhandWsUrl || connMode === "gpu" || canvasShown)}
        onExitFullscreen={onExitFullscreen}
        onDisconnect={onDisconnectFromFullscreen}
      />
      {connMode === "nx" && nxUrl && (
        <iframe
          key={nxUrl}
          title={`NX · ${device}`}
          src={nxUrl}
          allow="fullscreen; autoplay; clipboard-read; clipboard-write"
          allowFullScreen
          referrerPolicy="no-referrer"
          className="h-full w-full min-h-0 flex-1 rounded-lg border-0"
        />
      )}
      {connMode !== "nx" && connMode !== "gpu" && connMode !== "airhand" && (
        <canvas
          ref={canvasRef}
          tabIndex={0}
          aria-label={t("title.desktop")}
          className={cn(
            "bg-black outline-none focus-visible:ring-2 focus-visible:ring-ring",
            isFullscreen ? "" : "rounded-lg border border-border-seam",
            scaleMode === "fit"
              ? "h-full w-full object-contain"
              : scaleMode === "fill"
                ? "h-full w-full object-fill"
                : "max-w-none",
          )}
          style={{
            display: canvasShown ? "block" : "none",
            cursor: canvasCursor,
            touchAction: controlActive ? "none" : undefined,
          }}
        />
      )}
      {connMode === "airhand" && airhandWsUrl && (
        <div
          className={cn(
            "relative flex min-h-0 w-full flex-1 items-center justify-center bg-black",
            scaleMode === "actual" ? "overflow-auto" : "overflow-hidden",
            isFullscreen ? "" : "rounded-lg border border-border-seam",
          )}
        >
          <AirhandCanvas
            key={airhandSessionKey}
            wsUrl={airhandWsUrl}
            controlEnabled={controlActive}
            fit={scaleMode}
            quality={{
              fps: airhandFps,
              bitrateKbps: airhandBitrateKbps,
              adaptive: airhandAdaptive,
              drawCursor: showCursor,
            }}
            selectedDisplay={airhandDisplay}
            onConnected={onAirhandConnected}
            onDisconnected={onAirhandDisconnected}
            onFallbackRequired={onAirhandFallbackRequired}
            onDisplays={onAirhandDisplays}
            onStats={onAirhandStats}
            onAudioStatus={onAirhandAudioStatus}
            onClipboard={(text) => {
              void navigator.clipboard?.writeText(text).catch(() => {});
            }}
            onReadyApi={onAirhandReadyApi}
          />
        </div>
      )}
      {connMode === "gpu" && (
        <div
          ref={viewerRef}
          className="relative min-h-0 w-full flex-1 overflow-hidden rounded-lg border border-border-seam bg-black"
        >
          <video
            ref={videoRef}
            autoPlay
            muted
            playsInline
            className="block h-full w-full bg-black"
            style={{
              objectFit: gpuObjectFit,
              display: gpuDisplay === "video" ? "block" : "none",
            }}
          />
          <canvas
            ref={gpuCanvasRef}
            className="block h-full w-full bg-black"
            style={{
              objectFit: gpuObjectFit,
              display: gpuDisplay === "canvas" ? "block" : "none",
            }}
          />
          <div
            ref={overlayRef}
            tabIndex={0}
            aria-label={t("title.desktop")}
            className="absolute inset-0 touch-none outline-none focus-visible:ring-2 focus-visible:ring-inset focus-visible:ring-ring"
            style={{ cursor: controlActive ? "crosshair" : undefined }}
          />
          {gpuEmpty && (
            <div
              className="pointer-events-none absolute inset-0 flex flex-col items-center justify-center p-6 text-center leading-loose text-white/75"
              style={{
                background:
                  "radial-gradient(circle at center, color-mix(in oklab, var(--timeline-accent) 18%, transparent), transparent 48%)",
              }}
            >
              <strong className="mb-1 text-base text-white">{gpuEmpty.title}</strong>
              <span>{gpuEmpty.hint}</span>
            </div>
          )}
        </div>
      )}
      {connMode !== "nx" && connMode !== "gpu" && !canvasShown && (
        <div className="text-center leading-loose text-muted-foreground">
          {!connMode && status.text && status.text !== t("desktop.idle")
            ? status.text
            : t("desktop.empty")}
        </div>
      )}
    </div>
  );
}
