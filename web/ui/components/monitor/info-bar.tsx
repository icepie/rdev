import { Fragment } from "react";
import { Link } from "react-router-dom";
import type { HostMetrics, HostProfile } from "../../lib/api";
import { cn } from "../../lib/utils";
import { Badge } from "../badge";
import { Button } from "../button";
import { Card } from "../card";
import { Icon } from "../icon";
import { OsIcon } from "../os-icon";
import { Separator } from "../separator";
import { Tooltip, TooltipContent, TooltipTrigger } from "../tooltip";
import { formatBytes, formatUptime } from "./format";

export type MonitorTimeRange = "2m" | "15m" | "1h";
export type MonitorDisplayMode = "default" | "tabs";

/** Beszel-style InfoBar: online pulse dot, device name, OS/Kernel/Uptime/CPU/RAM
 * spec strip, time-range selector, grid/displayMode toggles, live/pause, refresh & copy. */
export function MonitorInfoBar({
  deviceId,
  displayName,
  online,
  os,
  version,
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
  deviceId: string;
  displayName: string;
  online: boolean;
  os?: string;
  version?: string;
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
  const osValue = profile?.osName || os || "-";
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

  const specs: { key: string; icon?: string; isOs?: boolean; value: string; tooltip?: string }[] = [
    ...(profile?.hostname && profile.hostname !== displayName && profile.hostname !== deviceId
      ? [{ key: "host", icon: "Monitor", value: profile.hostname, tooltip: profile.hostModel }]
      : []),
    ...(latest?.uptimeSec
      ? [{ key: "uptime", icon: "Clock", value: formatUptime(latest.uptimeSec), tooltip: t("monitor.uptime") }]
      : []),
    { key: "os", isOs: true, value: osValue, tooltip: osTooltip },
    ...(cpuLabel ? [{ key: "cpu", icon: "SlidersHorizontal", value: cpuLabel, tooltip: cpuTooltip }] : []),
    ...(totalMem ? [{ key: "mem", icon: "Layers", value: formatBytes(totalMem), tooltip: t("monitor.memory") }] : []),
    ...(profile?.localIps && profile.localIps.length > 0
      ? [{ key: "ip", icon: "Globe", value: profile.localIps[0], tooltip: profile.localIps.join(", ") }]
      : []),
  ];

  const ranges: { value: MonitorTimeRange; label: string }[] = [
    { value: "2m", label: t("monitor.range2m") },
    { value: "15m", label: t("monitor.range15m") },
    { value: "1h", label: t("monitor.range1h") },
  ];

  return (
    <Card className="min-w-0">
      <div className="flex flex-col gap-2.5 px-4 py-3.5">
        <div className="flex flex-wrap items-center justify-between gap-2.5">
          <div className="flex min-w-0 flex-wrap items-center gap-2">
            <Tooltip>
              <TooltipTrigger asChild>
                <Button variant="ghost" size="icon" className="size-8 shrink-0" asChild>
                  <Link to="/" aria-label={t("monitor.backHome")}>
                    <Icon name="ArrowLeft" className="size-4" />
                  </Link>
                </Button>
              </TooltipTrigger>
              <TooltipContent>{t("monitor.backHome")}</TooltipContent>
            </Tooltip>
            <h1 className="truncate text-lg font-semibold tracking-tight text-foreground sm:text-xl">
              {displayName}
            </h1>
            {displayName !== deviceId && (
              <span className="truncate font-mono text-xs text-muted-foreground">
                {deviceId}
              </span>
            )}
            {profile?.clientFlavor && (
              <Badge variant="outline" className="whitespace-nowrap text-[11px] font-normal">
                {profile.clientFlavor}
              </Badge>
            )}
            {version && (
              <Badge variant="outline" className="whitespace-nowrap font-mono text-[11px] font-normal text-muted-foreground">
                {version}
              </Badge>
            )}
          </div>

          <div className="flex shrink-0 flex-wrap items-center gap-1.5">
            <div
              className="inline-flex h-8 items-center rounded-md border border-border-seam bg-muted/40 p-0.5"
              role="group"
              aria-label={t("monitor.timeRange")}
            >
              {ranges.map((r) => (
                <button
                  key={r.value}
                  type="button"
                  aria-pressed={timeRange === r.value}
                  onClick={() => onTimeRangeChange(r.value)}
                  className={cn(
                    "inline-flex h-full cursor-pointer items-center rounded-sm px-2.5 text-xs font-medium whitespace-nowrap transition-colors",
                    timeRange === r.value
                      ? "bg-background text-foreground shadow-xs"
                      : "text-muted-foreground hover:text-foreground",
                  )}
                >
                  {r.label}
                </button>
              ))}
            </div>

            <Tooltip>
              <TooltipTrigger asChild>
                <Button
                  variant="outline"
                  size="sm"
                  className="h-8 gap-1.5 px-2.5 text-xs"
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

            <div
              className="inline-flex h-8 items-center rounded-md border border-border-seam bg-muted/40 p-0.5"
              role="group"
              aria-label={t("monitor.displayAll")}
            >
              <button
                type="button"
                aria-pressed={displayMode === "default"}
                onClick={() => onDisplayModeChange("default")}
                className={cn(
                  "inline-flex h-full cursor-pointer items-center rounded-sm px-2 text-xs font-medium whitespace-nowrap transition-colors",
                  displayMode === "default"
                    ? "bg-background text-foreground shadow-xs"
                    : "text-muted-foreground hover:text-foreground",
                )}
              >
                {t("monitor.displayAll")}
              </button>
              <button
                type="button"
                aria-pressed={displayMode === "tabs"}
                onClick={() => onDisplayModeChange("tabs")}
                className={cn(
                  "inline-flex h-full cursor-pointer items-center rounded-sm px-2 text-xs font-medium whitespace-nowrap transition-colors",
                  displayMode === "tabs"
                    ? "bg-background text-foreground shadow-xs"
                    : "text-muted-foreground hover:text-foreground",
                )}
              >
                {t("monitor.displayTabs")}
              </button>
            </div>

            <Tooltip>
              <TooltipTrigger asChild>
                <Button
                  variant="outline"
                  size="icon"
                  className="hidden size-8 xl:inline-flex"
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
                  className="size-8"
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
                    "h-8 gap-1.5 px-2.5 text-xs",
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
          </div>
        </div>

        <div className="flex flex-wrap items-center gap-x-2.5 gap-y-1.5 border-t border-border-seam/70 pt-2.5 text-xs text-muted-foreground">
          <span className="inline-flex items-center gap-1.5 font-medium whitespace-nowrap text-foreground">
            <span className="relative flex size-2.5">
              {online && !paused && (
                <span className="absolute inline-flex size-full animate-ping rounded-full bg-success opacity-60 motion-reduce:animate-none" />
              )}
              <span
                className={cn(
                  "relative inline-flex size-2.5 rounded-full",
                  online ? "bg-success" : "bg-destructive",
                )}
              />
            </span>
            {online ? t("common.online") : t("common.offline")}
          </span>

          {specs.map((spec) => {
            const inner = (
              <span className="inline-flex max-w-64 items-center gap-1.5 truncate">
                {spec.isOs ? (
                  <OsIcon os={profile?.os || os} className="size-3.5 shrink-0" />
                ) : (
                  spec.icon && <Icon name={spec.icon} className="size-3.5 shrink-0 opacity-75" />
                )}
                <span className="truncate">{spec.value}</span>
              </span>
            );
            return (
              <Fragment key={spec.key}>
                <Separator orientation="vertical" className="h-3.5" />
                {spec.tooltip ? (
                  <Tooltip>
                    <TooltipTrigger asChild>
                      <span tabIndex={0} className="inline-flex cursor-default hover:text-foreground">
                        {inner}
                      </span>
                    </TooltipTrigger>
                    <TooltipContent>{spec.tooltip}</TooltipContent>
                  </Tooltip>
                ) : (
                  inner
                )}
              </Fragment>
            );
          })}
        </div>
      </div>
    </Card>
  );
}
