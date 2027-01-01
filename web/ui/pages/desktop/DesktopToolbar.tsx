import { isImeComposing } from "../../lib/keyboard";
import type { ConnMode, DesktopDevice, StatusCls } from "../../lib/desktop-model";
import type { AirhandAudioStatus, AirhandStats } from "../../components/airhand-canvas";
import { MobileSidebarTrigger } from "../../components/split-layout";
import { cn } from "../../lib/utils";
import { Button } from "../../components/button";
import { Input } from "../../components/input";
import { Icon } from "../../components/icon";
import { OsIcon } from "../../components/os-icon";
import { deviceOsProps } from "../../components/os-icon-paths";
import {
  Select,
  SelectContent,
  SelectItem,
  SelectTrigger,
  SelectValue,
} from "../../components/select";
import type { DesktopProtocol } from "./settings";
import type { DesktopTouchMode } from "../../lib/desktop-touch";

interface DesktopToolbarProps {
  device: string;
  deviceInfo: DesktopDevice | undefined;
  password: string;
  devicePasswordInputsHidden: boolean;
  connMode: ConnMode;
  settingsOpen: boolean;
  isAirhandDevice: boolean;
  isGpuDevice: boolean;
  desktopProtocol: DesktopProtocol;
  airhandAudio: AirhandAudioStatus;
  airhandStats: AirhandStats | null;
  status: { text: string; cls: StatusCls };
  gpuEnableVideo: boolean;
  gpuEncoderStatus: string;
  touchViewer?: boolean;
  touchMode?: DesktopTouchMode;
  onToggleTouchMode?: () => void;
  onPasswordChange: (value: string) => void;
  onConnect: () => void;
  onDisconnect: () => void;
  onToggleSettings: () => void;
  onProtocolChange: (protocol: DesktopProtocol) => void;
  onToggleAirhandAudio: () => void;
  t: (k: string) => string;
}

export function DesktopToolbar({
  device,
  deviceInfo,
  password,
  devicePasswordInputsHidden,
  connMode,
  settingsOpen,
  isAirhandDevice,
  isGpuDevice,
  desktopProtocol,
  airhandAudio,
  airhandStats,
  status,
  gpuEnableVideo,
  gpuEncoderStatus,
  touchViewer,
  touchMode,
  onToggleTouchMode,
  onPasswordChange,
  onConnect,
  onDisconnect,
  onToggleSettings,
  onProtocolChange,
  onToggleAirhandAudio,
  t,
}: DesktopToolbarProps) {
  return (
    <div className="page-toolbar">
      <MobileSidebarTrigger />
      {/* Device comes from the left rail; the bar only shows it. */}
      <div className="flex h-8 items-center gap-1.5 rounded-full border border-border/70 bg-[var(--raised)] px-3 text-xs font-medium text-foreground shadow-[var(--shadow-small)] select-none">
        <OsIcon {...deviceOsProps(deviceInfo)} className="shrink-0" />
        <span className="max-w-48 truncate">
          {device || t("terminal.devicePlaceholder")}
        </span>
      </div>
      {!devicePasswordInputsHidden && (
        <Input
          type="password"
          aria-label={t("common.password")}
          autoComplete="current-password"
          value={password}
          onChange={(e) => onPasswordChange(e.target.value)}
          onKeyDown={(e) => {
            if (e.key === "Enter" && !isImeComposing(e.nativeEvent)) onConnect();
          }}
          placeholder={t("terminal.passwordPlaceholder")}
          className="h-8 min-w-24 w-36 flex-1 sm:flex-none text-xs"
        />
      )}
      <Button size="sm" className="max-md:pointer-coarse:h-9" disabled={!device} onClick={onConnect}>
        {t("common.connect")}
      </Button>
      <Button size="sm" variant="outline" className="max-md:pointer-coarse:h-9" disabled={!connMode} onClick={onDisconnect}>
        {t("desktop.disconnect")}
      </Button>
      {connMode !== "nx" && (
        <Button
          size="sm"
          variant="ghost"
          className="max-md:pointer-coarse:h-9"
          aria-expanded={settingsOpen}
          onClick={onToggleSettings}
        >
          <Icon name="Settings" />
          {t("desktop.settings")}
        </Button>
      )}
      {touchViewer && connMode && connMode !== "nx" && onToggleTouchMode && (
        <Button
          size="sm"
          variant={touchMode === "mouse" ? "default" : "outline"}
          className="gap-1.5 max-md:pointer-coarse:h-9"
          aria-pressed={touchMode === "mouse"}
          aria-label={t("desktop.touchModeToggleAria")}
          onClick={onToggleTouchMode}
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
          <span>{touchMode === "mouse" ? t("desktop.touchModeMouse") : t("desktop.touchModeDirect")}</span>
        </Button>
      )}
      {connMode !== "nx" && isAirhandDevice && (
        <Select
          value={desktopProtocol}
          onValueChange={(v) => {
            const next: DesktopProtocol =
              v === "airhand" || v === "gpu" ? v : "auto";
            onProtocolChange(next);
          }}
        >
          <SelectTrigger aria-label="Desktop Protocol" className="h-8 w-auto text-xs">
            <SelectValue />
          </SelectTrigger>
          <SelectContent>
            <SelectItem value="auto">Auto (Airhand)</SelectItem>
            <SelectItem value="airhand">Airhand (QUIC)</SelectItem>
            {isGpuDevice && <SelectItem value="gpu">GPU Desktop (Weylus)</SelectItem>}
          </SelectContent>
        </Select>
      )}
      {connMode === "airhand" && airhandAudio.available && (
        <Button
          size="sm"
          variant={airhandAudio.enabled ? "default" : "outline"}
          onClick={onToggleAirhandAudio}
        >
          {airhandAudio.enabled ? "Audio On" : "Audio Off"}
        </Button>
      )}
      <span
        role="status"
        className={cn(
          "break-words text-xs",
          status.cls === "ok" && "text-success-foreground",
          status.cls === "warn" && "text-warning-text",
          status.cls === "err" && "text-destructive-text",
          !status.cls && "text-muted-foreground",
        )}
      >
        {status.text || t("desktop.idle")}
        {connMode === "gpu" && status.cls === "ok" && gpuEnableVideo && gpuEncoderStatus
          ? ` · ${gpuEncoderStatus}`
          : ""}
        {connMode === "airhand" && airhandStats
          ? ` · Airhand ${airhandStats.transport ? airhandStats.transport.toUpperCase() : ""} · ${airhandStats.width}×${airhandStats.height} · ${airhandStats.fps} fps · ${(airhandStats.bitrateKbps / 1000).toFixed(1)} Mbps · ${airhandStats.rttMs} ms`
          : ""}
      </span>
    </div>
  );
}
