import type { ReactNode } from "react";
import { Link } from "react-router-dom";
import type { DeviceRegion, HostMetrics, HostProfile } from "../../lib/api";
import { formatRegionLabel } from "../../lib/regions";
import { cn } from "../../lib/utils";
import { Badge } from "../badge";
import { Button } from "../button";
import { Card } from "../card";
import { CountryFlag, formatRegionTooltip } from "../country-flag";
import {
  DropdownMenu,
  DropdownMenuContent,
  DropdownMenuItem,
  DropdownMenuSeparator,
  DropdownMenuTrigger,
} from "../dropdown-menu";
import { Icon } from "../icon";
import { OsIcon } from "../os-icon";
import { SegmentedControl } from "../segmented-control";
import { Tooltip, TooltipContent, TooltipTrigger } from "../tooltip";
import { formatBytes, formatUptime } from "./format";
import { StatusDot } from "./status-dot";

export type MonitorTimeRange = "2m" | "15m" | "1h";
export type MonitorDisplayMode = "default" | "tabs";
export type MonitorLiveState = "live" | "reconnecting" | "paused" | "offline";

/** Beszel-style InfoBar aligned with BB header ergonomics: anchored status dot,
 * optional mobile sidebar trigger, unified segmented switches, quick workspace
 * jump links, and wrap-friendly spec strip. */
export function MonitorInfoBar({
  leadingSlot,
  deviceId,
  displayName,
  online,
  liveState = online ? "live" : "offline",
  os,
  version,
  region,
  lang = "en",
  onEditRegion,
  onRenameDevice,
  onOfflineDevice,
  profile,
  latest,
  timeRange,
  onTimeRangeChange,
  displayMode,
  onDisplayModeChange,
  grid,
  onGridChange,
  paused,
  onTogglePaused,
  refreshing,
  onRefreshProfile,
  copied,
  onCopySummary,
  t,
}: {
  leadingSlot?: ReactNode;
  deviceId: string;
  displayName: string;
  online: boolean;
  liveState?: MonitorLiveState;
  os?: string;
  version?: string;
  region?: DeviceRegion | null;
  lang?: string;
  onEditRegion?: () => void;
  onRenameDevice?: () => void;
  onOfflineDevice?: () => void;
  profile?: HostProfile | null;
  latest?: HostMetrics | null;
  timeRange: MonitorTimeRange;
  onTimeRangeChange: (next: MonitorTimeRange) => void;
  displayMode: MonitorDisplayMode;
  onDisplayModeChange: (next: MonitorDisplayMode) => void;
  grid: boolean;
  onGridChange: (next: boolean) => void;
  paused: boolean;
  onTogglePaused: () => void;
  refreshing: boolean;
  onRefreshProfile: () => void;
  copied: boolean;
  onCopySummary: () => void;
  t: (k: string, v?: Record<string, string | number>) => string;
}) {
  const osValue = profile?.osName || os || "—";
  const osTooltip = profile?.kernel
    ? `${profile.kernel}${profile.arch ? ` · ${profile.arch}` : ""}`
    : profile?.arch;
  const cpuLabel = profile?.cpuModel
    ? profile.cpuSockets && profile.cpuSockets > 1
      ? `${profile.cpuSockets}x ${profile.cpuModel}`
      : profile.cpuModel
    : undefined;
  const cpuTooltip =
    profile?.cpuCores || profile?.cpuThreads
      ? `${profile.cpuCores ?? "-"}C / ${profile.cpuThreads ?? "-"}T${profile.arch ? ` · ${profile.arch}` : ""}`
      : undefined;
  const totalMem = latest?.memTotal || profile?.memoryTotal;
  const gpus = profile?.gpus?.length ? profile.gpus : latest?.gpus;
  const gpuLabel = gpus && gpus.length > 0
    ? gpus.length > 1
      ? `${gpus[0].name} (+${gpus.length - 1})`
      : gpus[0].name
    : undefined;
  const gpuTooltip = gpus && gpus.length > 0
    ? gpus
        .map((g) => {
          const extras = [
            g.cores ? `${g.cores}-core` : "",
            g.memTotalMB ? `${Math.round(g.memTotalMB)} MB` : "",
          ].filter(Boolean);
          return extras.length > 0 ? `${g.name} (${extras.join(", ")})` : g.name;
        })
        .join(", ")
    : undefined;
  const batteryDetailTooltip = latest?.battery
    ? [
        latest.battery.state || "",
        latest.battery.healthPct ? `${t("monitor.batteryHealth")} ${latest.battery.healthPct.toFixed(0)}%` : "",
        latest.battery.cycles ? `${latest.battery.cycles} ${t("monitor.batteryCycles")}` : "",
        latest.battery.powerW ? `${latest.battery.powerW.toFixed(1)}W` : "",
        latest.battery.timeToEmptySec ? `${formatUptime(latest.battery.timeToEmptySec)}` : "",
      ]
        .filter(Boolean)
        .join(" · ")
    : latest?.batteryState || undefined;
  const localIps = profile?.localIps ?? [];
  const ipValue =
    localIps.length > 1
      ? `${localIps[0]} (+${localIps.length - 1})`
      : localIps[0];

  const regionText = formatRegionLabel(region, lang);
  const regionTooltip = formatRegionTooltip(region, lang, t);

  const specs: { key: string; icon?: string; isOs?: boolean; isRegion?: boolean; onClick?: () => void; value: string; tooltip?: string }[] = [
    ...(regionText
      ? [{ key: "region", isRegion: true, value: regionText, tooltip: regionTooltip || t("region.set"), onClick: onEditRegion }]
      : onEditRegion
        ? [{ key: "region", icon: "Globe", value: t("region.set"), tooltip: t("region.set"), onClick: onEditRegion }]
        : []),
    ...(profile?.hostname && profile.hostname !== displayName && profile.hostname !== deviceId
      ? [{ key: "host", icon: "Monitor", value: profile.hostname, tooltip: profile.hostModel }]
      : []),
    ...(latest?.uptimeSec
      ? [{ key: "uptime", icon: "Clock", value: formatUptime(latest.uptimeSec), tooltip: t("monitor.uptime") }]
      : []),
    { key: "os", isOs: true, value: osValue, tooltip: osTooltip },
    ...(cpuLabel ? [{ key: "cpu", icon: "SlidersHorizontal", value: cpuLabel, tooltip: cpuTooltip }] : []),
    ...(gpuLabel ? [{ key: "gpu", icon: "Zap", value: gpuLabel, tooltip: gpuTooltip }] : []),
    ...(totalMem ? [{ key: "mem", icon: "Layers", value: formatBytes(totalMem), tooltip: t("monitor.memory") }] : []),
    ...(latest?.powerW ? [{ key: "power", icon: "Zap", value: `${latest.powerW.toFixed(1)}W`, tooltip: t("monitor.power") }] : []),
    ...(latest?.batteryPct !== undefined
      ? [{ key: "battery", icon: "Zap", value: `${Math.round(latest.batteryPct)}%`, tooltip: batteryDetailTooltip || t("monitor.battery") }]
      : []),
    ...(ipValue ? [{ key: "ip", icon: "Globe", value: ipValue, tooltip: localIps.join(", ") }] : []),
  ];

  const ranges: { value: MonitorTimeRange; label: string }[] = [
    { value: "2m", label: t("monitor.range2m") },
    { value: "15m", label: t("monitor.range15m") },
    { value: "1h", label: t("monitor.range1h") },
  ];

  const displayOptions: { value: MonitorDisplayMode; label: string }[] = [
    { value: "default", label: t("monitor.displayAll") },
    { value: "tabs", label: t("monitor.displayTabs") },
  ];

  const encodedId = encodeURIComponent(deviceId);
  const dotTone = !online
    ? "destructive"
    : liveState === "reconnecting"
      ? "warning"
      : "success";
  const statusLabel = !online
    ? t("common.offline")
    : liveState === "reconnecting"
      ? t("monitor.reconnecting")
      : t("common.online");

  return (
    <Card className="min-w-0">
      <div className="flex flex-col gap-2.5 px-4 py-3">
        <div className="flex flex-wrap items-center justify-between gap-2.5">
          <div className="flex min-w-0 flex-wrap items-center gap-2">
            {leadingSlot}
            <Tooltip>
              <TooltipTrigger asChild>
                <Button
                  variant="ghost"
                  size="icon"
                  className="size-8 shrink-0 max-md:pointer-coarse:size-9"
                  asChild
                >
                  <Link to="/" aria-label={t("monitor.backHome")}>
                    <Icon name="ArrowLeft" className="size-4" />
                  </Link>
                </Button>
              </TooltipTrigger>
              <TooltipContent>{t("monitor.backHome")}</TooltipContent>
            </Tooltip>
            <StatusDot
              online={online}
              tone={dotTone}
              pulse={online && liveState === "live"}
              className="size-2.5"
            />
            <h1 className="truncate text-lg font-semibold tracking-tight text-foreground">
              {displayName}
            </h1>
            {displayName !== deviceId && (
              <span className="truncate font-mono text-xs text-muted-foreground">
                {deviceId}
              </span>
            )}
            {profile?.clientFlavor && (
              <Badge variant="outline" className="whitespace-nowrap text-2xs font-normal">
                {profile.clientFlavor}
              </Badge>
            )}
            {version && (
              <Badge variant="outline" className="whitespace-nowrap font-mono text-2xs font-normal text-muted-foreground">
                {version}
              </Badge>
            )}
            {liveState === "reconnecting" && (
              <Badge variant="outline" className="border-transparent bg-[var(--waiting-tint)] text-2xs font-medium text-[var(--waiting)]">
                {t("monitor.reconnecting")}
              </Badge>
            )}
          </div>

          <div className="flex min-w-0 max-w-full flex-wrap items-center gap-1.5">
            <SegmentedControl
              value={timeRange}
              options={ranges}
              onChange={onTimeRangeChange}
              ariaLabel={t("monitor.timeRange")}
              itemClassName="px-2.5"
            />

            <Tooltip>
              <TooltipTrigger asChild>
                <Button
                  variant="outline"
                  size="sm"
                  className="h-8 gap-1.5 px-2.5 text-xs max-md:pointer-coarse:h-10"
                  onClick={onTogglePaused}
                >
                  <Icon name={paused ? "Play" : "Pause"} className="size-3.5" />
                  <span className="hidden sm:inline">
                    {paused ? t("monitor.resume") : t("monitor.live")}
                  </span>
                </Button>
              </TooltipTrigger>
              <TooltipContent>{paused ? t("monitor.resume") : t("monitor.pause")}</TooltipContent>
            </Tooltip>

            <SegmentedControl
              value={displayMode}
              options={displayOptions}
              onChange={onDisplayModeChange}
              ariaLabel={t("monitor.displayMode")}
            />

            <Tooltip>
              <TooltipTrigger asChild>
                <Button
                  variant="outline"
                  size="icon"
                  className="hidden size-8 @min-[860px]:inline-flex"
                  aria-label={t("monitor.toggleLayout")}
                  aria-pressed={grid}
                  onClick={() => onGridChange(!grid)}
                >
                  <Icon name={grid ? "Columns2" : "Rows2"} className="size-3.5" />
                </Button>
              </TooltipTrigger>
              <TooltipContent>{t("monitor.toggleLayout")}</TooltipContent>
            </Tooltip>

            <Tooltip>
              <TooltipTrigger asChild>
                <Button
                  variant="outline"
                  size="icon"
                  className="size-8 max-md:pointer-coarse:size-10"
                  aria-label={t("monitor.refreshProfile")}
                  disabled={!online || refreshing}
                  onClick={onRefreshProfile}
                >
                  <Icon
                    name="Refresh"
                    className={cn("size-3.5", refreshing && "animate-spin motion-reduce:animate-none")}
                  />
                </Button>
              </TooltipTrigger>
              <TooltipContent>{t("monitor.refreshProfile")}</TooltipContent>
            </Tooltip>

            <Tooltip>
              <TooltipTrigger asChild>
                <Button
                  variant="outline"
                  size="sm"
                  className={cn(
                    "h-8 gap-1.5 px-2.5 text-xs max-md:pointer-coarse:h-10",
                    copied && "border-success text-success-foreground",
                  )}
                  onClick={onCopySummary}
                >
                  <Icon name={copied ? "Check" : "Copy"} className="size-3.5" />
                  <span className="hidden sm:inline">
                    {copied ? t("common.copied") : t("monitor.copyInfo")}
                  </span>
                </Button>
              </TooltipTrigger>
              <TooltipContent>{t("monitor.copyInfo")}</TooltipContent>
            </Tooltip>

            <DropdownMenu>
              <Tooltip>
                <TooltipTrigger asChild>
                  <DropdownMenuTrigger asChild>
                    <Button
                      variant="outline"
                      size="icon"
                      className="size-8 max-md:pointer-coarse:size-10"
                      aria-label={t("monitor.quickOpen")}
                    >
                      <Icon name="ExternalLink" className="size-3.5" />
                    </Button>
                  </DropdownMenuTrigger>
                </TooltipTrigger>
                <TooltipContent>{t("monitor.quickOpen")}</TooltipContent>
              </Tooltip>
              <DropdownMenuContent align="end">
                <DropdownMenuItem asChild>
                  <Link to={`/terminal?device=${encodedId}`}>
                    <Icon name="Terminal" />
                    {t("index.navTerminal")}
                  </Link>
                </DropdownMenuItem>
                <DropdownMenuItem asChild>
                  <Link to={`/remote-desktop?device=${encodedId}`}>
                    <Icon name="Monitor" />
                    {t("index.navDesktop")}
                  </Link>
                </DropdownMenuItem>
                <DropdownMenuItem asChild>
                  <Link to={`/files?device=${encodedId}`}>
                    <Icon name="Folder" />
                    {t("index.navFiles")}
                  </Link>
                </DropdownMenuItem>
                <DropdownMenuItem asChild>
                  <Link to={`/agent?device=${encodedId}`}>
                    <Icon name="Bot" />
                    {t("index.agent")}
                  </Link>
                </DropdownMenuItem>
                {(onRenameDevice || onOfflineDevice) && (
                  <>
                    <DropdownMenuSeparator />
                    {onRenameDevice && (
                      <DropdownMenuItem onSelect={onRenameDevice}>
                        <Icon name="Edit" />
                        {t("device.rename")}
                      </DropdownMenuItem>
                    )}
                    {onOfflineDevice && (
                      <DropdownMenuItem
                        className="text-destructive-text focus:bg-destructive/10 focus:text-destructive-text"
                        onSelect={onOfflineDevice}
                      >
                        <Icon name="Unavailable" />
                        {t("device.offline")}
                      </DropdownMenuItem>
                    )}
                  </>
                )}
              </DropdownMenuContent>
            </DropdownMenu>
          </div>
        </div>

        <div className="flex flex-wrap items-center gap-x-4 gap-y-1.5 border-t border-border-seam/70 pt-2.5 text-xs text-muted-foreground">
          <span className="inline-flex items-center gap-1.5 font-medium whitespace-nowrap text-foreground">
            <StatusDot online={online} tone={dotTone} />
            {statusLabel}
          </span>

          {specs.map((spec) => {
            const inner = (
              <span className="inline-flex max-w-full items-center gap-1.5 truncate sm:max-w-64">
                {spec.isOs ? (
                  <OsIcon os={profile?.os || os} osName={profile?.osName} osId={profile?.osId} className="size-3.5 shrink-0" />
                ) : spec.isRegion ? (
                  <CountryFlag code={region?.countryCode} showFallback />
                ) : (
                  spec.icon && <Icon name={spec.icon} className="size-3.5 shrink-0 opacity-75" />
                )}
                <span className="truncate">{spec.value}</span>
              </span>
            );
            const triggerEl = spec.onClick ? (
              <button
                type="button"
                onClick={spec.onClick}
                className="inline-flex max-w-full cursor-pointer items-center rounded px-1 -mx-1 transition-colors hover:bg-state-hover hover:text-foreground"
              >
                {inner}
              </button>
            ) : (
              <span tabIndex={spec.tooltip ? 0 : undefined} className="inline-flex max-w-full cursor-default hover:text-foreground">
                {inner}
              </span>
            );
            return spec.tooltip ? (
              <Tooltip key={spec.key}>
                <TooltipTrigger asChild>{triggerEl}</TooltipTrigger>
                <TooltipContent>{spec.tooltip}</TooltipContent>
              </Tooltip>
            ) : (
              <span key={spec.key} className="inline-flex max-w-full">
                {triggerEl}
              </span>
            );
          })}
        </div>
      </div>
    </Card>
  );
}
