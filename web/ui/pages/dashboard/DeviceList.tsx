import { memo, useCallback, useLayoutEffect, useRef, useState } from "react";
import { useVirtualizer } from "@tanstack/react-virtual";
import { Link } from "react-router-dom";
import { useI18n } from "../../lib/i18n";
import { type DeviceInfo } from "../../lib/api";
import { cn } from "../../lib/utils";
import { Button } from "../../components/button";
import { Badge } from "../../components/badge";
import { TableBody, TableCell, TableRow } from "../../components/table";
import {
  DropdownMenu, DropdownMenuContent, DropdownMenuItem,
  DropdownMenuLabel, DropdownMenuSeparator, DropdownMenuTrigger,
} from "../../components/dropdown-menu";
import { Tooltip, TooltipContent, TooltipTrigger } from "../../components/tooltip";
import { Icon } from "../../components/icon";
import { CountryFlag, formatRegionTooltip } from "../../components/country-flag";
import { OsIcon } from "../../components/os-icon";
import { deviceOsProps } from "../../components/os-icon-paths";
import type { RegionDialogTarget } from "../../components/region-dialog";
import type { DeviceRenameTarget } from "../../components/device-rename-dialog";
import type { DeviceOfflineTarget } from "../../components/device-offline-dialog";
import { MetricMeter } from "../../components/monitor/metric-meter";
import { StatusDot } from "../../components/monitor/status-dot";
import { formatRate, formatUptime } from "../../components/monitor/format";
import { isUpdateAvailable } from "./versions";

interface Actions {
  latestReleaseTag: string;
  setRegionTarget: (target: RegionDialogTarget) => void;
  setRenameTarget: (target: DeviceRenameTarget) => void;
  setOfflineTarget: (target: DeviceOfflineTarget) => void;
  setSwitchFlavorTarget: (device: DeviceInfo) => void;
  copyDeviceConnection: (device: DeviceInfo, kind: "ssh" | "client" | "desktop" | "full") => void;
  handleUpdateDevice: (device: DeviceInfo) => void;
}

interface DeviceProps extends Actions {
  d: DeviceInfo;
  isCopied: boolean;
  isUpdating: boolean;
}

interface DesktopCaps {
  platform?: string;
  displayServer?: string;
  supported?: boolean;
  backends?: string[];
  reason?: string;
}

function ago(iso: string, t: (k: string, v?: Record<string, string | number>) => string): string {
  const s = Math.floor((Date.now() - new Date(iso).getTime()) / 1000);
  if (s < 60) return t("common.justNow");
  if (s < 3600) return t("common.minutesAgo", { n: Math.floor(s / 60) });
  if (s < 86400) return t("common.hoursAgo", { n: Math.floor(s / 3600) });
  return t("common.daysAgo", { n: Math.floor(s / 86400) });
}

/* ── Desktop capability badge ── */

function DesktopBadge({
  d,
  t,
}: {
  d: DeviceInfo;
  t: (k: string) => string;
}) {
  const desktop = d.desktop as DesktopCaps | undefined | null;
  const nativeDesktop = d.nativeDesktop;
  let text: string;
  let ready = false;
  if (d.gpuDesktop || nativeDesktop?.supported) {
    text = t("index.desktopReady");
    ready = true;
  } else if (!desktop) {
    text = t("index.desktopUnavailable");
  } else if (desktop.supported) {
    text = t("index.desktopReady");
    ready = true;
  } else if (desktop.backends && desktop.backends.length) {
    text = t("index.desktopLimited");
  } else {
    text = t("index.desktopUnavailable");
  }
  const title = desktop
    ? [
        desktop.platform,
        desktop.displayServer,
        desktop.backends && desktop.backends.join(","),
        desktop.reason,
      ]
        .filter(Boolean)
        .join(" · ")
    : "";
  const badge = (
    <Badge
      variant="outline"
      className={cn(
        "border-transparent whitespace-nowrap",
        ready
          ? "bg-[var(--done-tint)] text-[var(--done)]"
          : "bg-[var(--waiting-tint)] text-[var(--waiting)]",
      )}
    >
      {text}
    </Badge>
  );
  if (!title) return badge;
  return (
    <Tooltip>
      <TooltipTrigger asChild>
        <span className="inline-flex" tabIndex={0}>{badge}</span>
      </TooltipTrigger>
      <TooltipContent>{title}</TooltipContent>
    </Tooltip>
  );
}

function DeviceIcons({ d }: { d: DeviceInfo }) {
  const { lang, t } = useI18n();
  return (
    <>
      {d.region?.countryCode && (
        <Tooltip>
          <TooltipTrigger asChild>
            <span className="inline-flex shrink-0">
              <CountryFlag code={d.region.countryCode} />
            </span>
          </TooltipTrigger>
          <TooltipContent>{formatRegionTooltip(d.region, lang, t)}</TooltipContent>
        </Tooltip>
      )}
      <OsIcon {...deviceOsProps(d)} className="size-4 shrink-0 text-muted-foreground" />
    </>
  );
}

function DeviceActions({
  d, isUpdating, isCopied, latestReleaseTag, setRegionTarget, setRenameTarget, setOfflineTarget, setSwitchFlavorTarget, handleUpdateDevice, copyDeviceConnection, grid,
}: DeviceProps & { grid?: boolean }) {
  const { t } = useI18n();
  const encodedId = encodeURIComponent(d.id);
  const hasUpdate = isUpdateAvailable(d.version, latestReleaseTag);
  const links = (
    <>
      <Tooltip>
        <TooltipTrigger asChild>
          <Button variant="ghost" size="icon" className="size-7 text-muted-foreground hover:text-foreground max-md:pointer-coarse:size-9" asChild>
            <Link to={`/terminal?device=${encodedId}`} aria-label={t("index.navTerminal")}>
              <Icon name="Terminal" className="size-3.5" />
            </Link>
          </Button>
        </TooltipTrigger>
        <TooltipContent>{t("index.navTerminal")}</TooltipContent>
      </Tooltip>
      <Tooltip>
        <TooltipTrigger asChild>
          <Button variant="ghost" size="icon" className="size-7 text-muted-foreground hover:text-foreground max-md:pointer-coarse:size-9" asChild>
            <Link to={`/remote-desktop?device=${encodedId}`} aria-label={t("index.navDesktop")}>
              <Icon name="Monitor" className="size-3.5" />
            </Link>
          </Button>
        </TooltipTrigger>
        <TooltipContent>{t("index.navDesktop")}</TooltipContent>
      </Tooltip>
      <Tooltip>
        <TooltipTrigger asChild>
          <Button variant="ghost" size="icon" className="size-7 text-muted-foreground hover:text-foreground max-md:pointer-coarse:size-9" asChild>
            <Link to={`/files?device=${encodedId}`} aria-label={t("index.navFiles")}>
              <Icon name="Folder" className="size-3.5" />
            </Link>
          </Button>
        </TooltipTrigger>
        <TooltipContent>{t("index.navFiles")}</TooltipContent>
      </Tooltip>
      <Tooltip>
        <TooltipTrigger asChild>
          <Button variant="ghost" size="icon" className="size-7 text-muted-foreground hover:text-foreground max-md:pointer-coarse:size-9" asChild>
            <Link to={`/agent?device=${encodedId}`} aria-label={t("index.agent")}>
              <Icon name="Bot" className="size-3.5" />
            </Link>
          </Button>
        </TooltipTrigger>
        <TooltipContent>{t("index.agent")}</TooltipContent>
      </Tooltip>
    </>
  );
  const menu = (
    <>
      {hasUpdate && (
        <Tooltip>
          <TooltipTrigger asChild>
            <Button
              variant="ghost"
              size="icon"
              className="size-7 text-warning-text hover:bg-attention/15 hover:text-warning-text max-md:pointer-coarse:size-9"
              disabled={isUpdating}
              aria-label={t("index.updateAvailable", { version: latestReleaseTag })}
              onClick={() => handleUpdateDevice(d)}
            >
              <Icon
                name={isUpdating ? "Spinner" : "ArrowUp"}
                className={cn("size-3.5", isUpdating && "animate-spin motion-reduce:animate-none")}
              />
            </Button>
          </TooltipTrigger>
          <TooltipContent>
            {isUpdating
              ? t("index.updating")
              : t("index.updateAvailable", { version: latestReleaseTag })}
          </TooltipContent>
        </Tooltip>
      )}
      <DropdownMenu>
        <Tooltip>
          <TooltipTrigger asChild>
            <DropdownMenuTrigger asChild>
              <Button
                variant="ghost"
                size="icon"
                aria-label={t("index.moreActions")}
                className={cn(
                  "size-7 text-muted-foreground hover:text-foreground max-md:pointer-coarse:size-9",
                  isCopied && "text-success-foreground hover:text-success-foreground",
                )}
              >
                <Icon name={isCopied ? "Check" : "MoreHorizontal"} className="size-3.5" />
              </Button>
            </DropdownMenuTrigger>
          </TooltipTrigger>
          <TooltipContent>{isCopied ? t("common.copied") : t("index.moreActions")}</TooltipContent>
        </Tooltip>
        <DropdownMenuContent align="end">
          <DropdownMenuItem asChild>
            <Link to={`/monitor?device=${encodedId}`}>
              <Icon name="BarChart" />
              {t("index.navMonitor")}
            </Link>
          </DropdownMenuItem>
          <DropdownMenuItem
            onSelect={() =>
              setRegionTarget({
                id: d.id,
                displayName: d.displayName,
                region: d.region ?? null,
              })
            }
          >
            <Icon name="Globe" />
            {t("region.set")}
          </DropdownMenuItem>
          {d.deviceIdentity && (
            <DropdownMenuItem
              onSelect={() =>
                setRenameTarget({
                  id: d.id,
                  displayName: d.displayName,
                  deviceIdentity: d.deviceIdentity!,
                  online: true,
                })
              }
            >
              <Icon name="Edit" />
              {t("device.rename")}
            </DropdownMenuItem>
          )}
          <DropdownMenuItem disabled={isUpdating} onSelect={() => handleUpdateDevice(d)}>
            <Icon name={isUpdating ? "Spinner" : "ArrowUp"} />
            {hasUpdate
              ? t("index.updateAvailable", { version: latestReleaseTag })
              : t("index.updateClient")}
          </DropdownMenuItem>
          {d.os !== "android" && (d.availableFlavors?.length ?? 2) > 1 && (
            <DropdownMenuItem disabled={isUpdating} onSelect={() => setSwitchFlavorTarget(d)}>
              <Icon name="ArrowReloadHorizontal" />
              {t("device.switchFlavor")}
            </DropdownMenuItem>
          )}
          <DropdownMenuSeparator />
          <DropdownMenuLabel className="text-2xs font-normal text-muted-foreground">
            {t("index.copyConnection")}
          </DropdownMenuLabel>
          <DropdownMenuItem onSelect={() => copyDeviceConnection(d, "ssh")}>
            <Icon name="Terminal" />
            {t("index.copyConnSsh")}
          </DropdownMenuItem>
          <DropdownMenuItem onSelect={() => copyDeviceConnection(d, "client")}>
            <Icon name="Rocket" />
            {t("index.copyConnClient")}
          </DropdownMenuItem>
          <DropdownMenuItem onSelect={() => copyDeviceConnection(d, "desktop")}>
            <Icon name="Monitor" />
            {t("index.copyConnDesktop")}
          </DropdownMenuItem>
          <DropdownMenuItem onSelect={() => copyDeviceConnection(d, "full")}>
            <Icon name="AlignLeft" />
            {t("index.copyConnFull")}
          </DropdownMenuItem>
          {d.deviceIdentity && (
            <>
              <DropdownMenuSeparator />
              <DropdownMenuItem
                className="text-destructive-text focus:bg-destructive/10 focus:text-destructive-text"
                onSelect={() =>
                  setOfflineTarget({
                    id: d.id,
                    displayName: d.displayName,
                    deviceIdentity: d.deviceIdentity!,
                    online: true,
                  })
                }
              >
                <Icon name="Unavailable" />
                {t("device.offline")}
              </DropdownMenuItem>
            </>
          )}
        </DropdownMenuContent>
      </DropdownMenu>
    </>
  );
  return grid ? (
    <>
      <div className="flex items-center gap-0.5">{links}</div>
      <div className="flex items-center gap-0.5">{menu}</div>
    </>
  ) : (
    <>
      <div className="flex items-center gap-0.5">{links}</div>
      <div className="flex items-center gap-0.5">{menu}</div>
    </>
  );
}

const DeviceCard = memo(function DeviceCard(props: DeviceProps) {
  const { d, latestReleaseTag, isUpdating, handleUpdateDevice } = props;
  const { t } = useI18n();
  const encodedId = encodeURIComponent(d.id);
  const netRate = d.metrics && (d.metrics.netRxBps !== undefined || d.metrics.netTxBps !== undefined)
    ? `↓ ${formatRate(d.metrics.netRxBps)} · ↑ ${formatRate(d.metrics.netTxBps)}`
    : "—";
  const hasUpdate = isUpdateAvailable(d.version, latestReleaseTag);
  return (
    <div
      className="flex flex-col justify-between gap-3 rounded-[16px] border border-border/70 bg-[var(--raised)] p-4 shadow-[var(--shadow-small)] transition-all hover:border-border"
    >
      <div className="flex items-start justify-between gap-2">
        <Link
          to={`/monitor?device=${encodedId}`}
          className="flex min-w-0 items-center gap-2 font-semibold hover:underline"
        >
          <StatusDot online pulse className="size-2.5" />
          <DeviceIcons d={d} />
          <span className="min-w-0">
            <span className="block truncate text-sm text-foreground">{d.displayName || d.id}</span>
            <span className="block truncate text-2xs font-normal text-muted-foreground">
              {[
                d.displayName && d.displayName !== d.id ? d.id : "",
                d.region?.label || "",
                d.version || d.metrics?.osName || "",
              ]
                .filter(Boolean)
                .join(" · ") || ago(d.connectedAt, t)}
            </span>
          </span>
        </Link>
        <div className="flex shrink-0 items-center gap-1.5">
          {d.metrics?.uptimeSec ? (
            <span className="font-mono text-2xs whitespace-nowrap text-muted-foreground">
              {formatUptime(d.metrics.uptimeSec)}
            </span>
          ) : null}
          <DesktopBadge d={d} t={t} />
        </div>
      </div>

      <div className="space-y-1.5">
        <div className="flex items-center gap-2 text-xs">
          <span className="w-12 shrink-0 text-muted-foreground">{t("index.cpu")}</span>
          <MetricMeter value={d.metrics?.cpu} ariaLabel={t("index.cpu")} compact className="min-w-0 flex-1" />
        </div>
        <div className="flex items-center gap-2 text-xs">
          <span className="w-12 shrink-0 text-muted-foreground">{t("index.memory")}</span>
          <MetricMeter value={d.metrics?.memPct} ariaLabel={t("index.memory")} compact className="min-w-0 flex-1" />
        </div>
        <div className="flex items-center gap-2 text-xs">
          <span className="w-12 shrink-0 text-muted-foreground">{t("index.disk")}</span>
          <MetricMeter value={d.metrics?.diskPct} warn={75} crit={90} ariaLabel={t("index.disk")} compact className="min-w-0 flex-1" />
        </div>
        {d.metrics?.gpuPct !== undefined && (
          <div className="flex items-center gap-2 text-xs">
            <span className="w-12 shrink-0 text-muted-foreground">GPU</span>
            <MetricMeter value={d.metrics.gpuPct} ariaLabel="GPU" compact className="min-w-0 flex-1" />
          </div>
        )}
      </div>

      <div className="flex items-center justify-between gap-2 border-t border-border-seam/70 pt-2 text-2xs text-muted-foreground tabular-nums">
        <span className="truncate font-mono">{netRate}</span>
        <div className="flex shrink-0 items-center gap-2">
          {hasUpdate && (
            <button
              type="button"
              onClick={() => handleUpdateDevice(d)}
              disabled={isUpdating}
              className="inline-flex cursor-pointer items-center gap-0.5 rounded-full bg-[var(--waiting-tint)] px-2 py-0.5 font-mono text-2xs font-medium whitespace-nowrap text-[var(--waiting)] hover:opacity-85"
            >
              <Icon name="ArrowUp" className="size-2.5" />
              {latestReleaseTag}
            </button>
          )}
          {d.metrics?.tempMax !== undefined && (
            <span className="whitespace-nowrap">{d.metrics.tempMax.toFixed(0)}°C</span>
          )}
          {d.metrics?.batteryPct !== undefined && (
            <span className="whitespace-nowrap">{d.metrics.batteryPct.toFixed(0)}%</span>
          )}
        </div>
      </div>

      <div className="flex items-center justify-between gap-1 border-t border-border-seam/70 pt-2">
        <DeviceActions {...props} grid />
      </div>
    </div>
  );
});

const DeviceRow = memo(function DeviceRow(props: DeviceProps & {
  index: number;
  measure?: (element: HTMLTableRowElement | null) => void;
}) {
  const { d, latestReleaseTag, isUpdating, handleUpdateDevice, index, measure } = props;
  const { t } = useI18n();
  const encodedId = encodeURIComponent(d.id);
  const hasUpdate = isUpdateAvailable(d.version, latestReleaseTag);
  const sessionCount = Number(d.sessions ?? 0);
  const forwardCount = Number(d.forwards ?? 0);
  const hasMetrics = Boolean(d.metrics);
  return (
    <TableRow data-index={index} ref={measure} className="grid grid-cols-2 gap-y-2 p-3 md:table-row md:p-0">
      <TableCell className="col-span-2 block min-w-0 font-semibold md:table-cell md:py-2.5 md:first:pl-4" aria-label={t("index.deviceId")}>
        <Link
          to={`/monitor?device=${encodedId}`}
          className="inline-flex max-w-full items-center gap-2 hover:underline md:max-w-52 2xl:max-w-72"
          title={d.displayName && d.displayName !== d.id ? `${d.displayName} (${d.id})` : d.id}
        >
          <StatusDot online />
          <DeviceIcons d={d} />
          <span className="min-w-0">
            <span className="block truncate text-foreground">{d.displayName || d.id}</span>
            {(d.displayName && d.displayName !== d.id) || d.region?.label ? (
              <span className="block truncate font-mono text-2xs font-normal text-muted-foreground">
                {[
                  d.displayName && d.displayName !== d.id ? d.id : "",
                  d.region?.label || "",
                ]
                  .filter(Boolean)
                  .join(" · ")}
              </span>
            ) : null}
          </span>
        </Link>
      </TableCell>
      {hasMetrics && (
        <TableCell className="col-span-2 block p-0 md:hidden" data-mobile-metrics="">
          <div className="grid grid-cols-3 gap-2 rounded-md bg-surface-raised px-2.5 py-2">
            <div className="min-w-0">
              <div className="mb-0.5 text-2xs text-muted-foreground">{t("index.cpu")}</div>
              <MetricMeter value={d.metrics?.cpu} ariaLabel={t("index.cpu")} compact className="w-full" />
            </div>
            <div className="min-w-0">
              <div className="mb-0.5 text-2xs text-muted-foreground">{t("index.memory")}</div>
              <MetricMeter value={d.metrics?.memPct} ariaLabel={t("index.memory")} compact className="w-full" />
            </div>
            <div className="min-w-0">
              <div className="mb-0.5 text-2xs text-muted-foreground">{t("index.disk")}</div>
              <MetricMeter value={d.metrics?.diskPct} warn={75} crit={90} ariaLabel={t("index.disk")} compact className="w-full" />
            </div>
          </div>
        </TableCell>
      )}
      <TableCell className="hidden whitespace-nowrap md:table-cell md:pr-2">
        <MetricMeter value={d.metrics?.cpu} ariaLabel={t("index.cpu")} compact className="w-full min-w-20" />
      </TableCell>
      <TableCell className="hidden whitespace-nowrap md:table-cell md:pr-2">
        <MetricMeter value={d.metrics?.memPct} ariaLabel={t("index.memory")} compact className="w-full min-w-20" />
      </TableCell>
      <TableCell className="hidden whitespace-nowrap lg:table-cell lg:pr-2">
        <MetricMeter value={d.metrics?.diskPct} warn={75} crit={90} ariaLabel={t("index.disk")} compact className="w-full min-w-20" />
      </TableCell>
      <TableCell className="hidden font-mono text-xs whitespace-nowrap tabular-nums text-muted-foreground xl:table-cell">
        {d.metrics && (d.metrics.netRxBps !== undefined || d.metrics.netTxBps !== undefined)
          ? `↓${formatRate(d.metrics.netRxBps)} ↑${formatRate(d.metrics.netTxBps)}`
          : "—"}
      </TableCell>
      <TableCell className="hidden whitespace-nowrap xl:table-cell">
        <div className="flex items-center gap-1.5">
          <span className="font-mono text-xs text-foreground">{d.version || "—"}</span>
          {hasUpdate && (
            <Tooltip>
              <TooltipTrigger asChild>
                <button
                  type="button"
                  disabled={isUpdating}
                  onClick={() => handleUpdateDevice(d)}
                  className="inline-flex cursor-pointer items-center gap-0.5 rounded-full bg-[var(--waiting-tint)] px-2 py-0.5 font-mono text-2xs font-medium whitespace-nowrap text-[var(--waiting)] hover:opacity-85"
                >
                  <Icon name="ArrowUp" className="size-2.5" />
                  {latestReleaseTag}
                </button>
              </TooltipTrigger>
              <TooltipContent>{t("index.updateAvailable", { version: latestReleaseTag })}</TooltipContent>
            </Tooltip>
          )}
        </div>
        <div className="text-2xs text-muted-foreground">
          {d.metrics?.uptimeSec ? formatUptime(d.metrics.uptimeSec) : ago(d.connectedAt, t)}
          {d.metrics?.gpuPct !== undefined && (
            <span className="ml-1.5 font-mono">GPU {d.metrics.gpuPct.toFixed(0)}%</span>
          )}
        </div>
      </TableCell>
      <TableCell className="col-span-2 block whitespace-nowrap md:hidden lg:table-cell">
        <div className="inline-flex flex-nowrap items-center gap-1.5 whitespace-nowrap">
          <Badge
            variant="outline"
            className={cn(
              "border-transparent whitespace-nowrap",
              d.hasPassword
                ? "bg-[var(--done-tint)] text-[var(--done)]"
                : "bg-[var(--waiting-tint)] text-[var(--waiting)]",
            )}
          >
            {d.hasPassword ? t("common.password") : t("common.open")}
          </Badge>
          <DesktopBadge d={d} t={t} />
          {(sessionCount > 0 || forwardCount > 0) && (
            <Badge variant="outline" className="font-mono text-2xs font-normal whitespace-nowrap tabular-nums text-muted-foreground">
              {sessionCount}/{forwardCount}
            </Badge>
          )}
        </div>
      </TableCell>
      <TableCell className="col-span-2 block whitespace-nowrap md:table-cell md:last:pr-4">
        <div className="flex w-full items-center justify-between gap-1 md:inline-flex md:w-auto md:justify-end md:gap-0.5">
          <DeviceActions {...props} />
        </div>
      </TableCell>
    </TableRow>
  );
});

interface DeviceListProps extends Actions {
  grid: boolean;
  devices: DeviceInfo[];
  copiedId: string | null;
  updatingDevices: Record<string, boolean>;
}

function TableSpacer({ height }: { height: number }) {
  return height > 0 ? (
    <tr aria-hidden="true" className="block md:table-row" style={{ height }}>
      <td colSpan={8} className="p-0" />
    </tr>
  ) : null;
}

// Leave 320px per card plus the 12px row gap, even with the sidebar open.
export function gridColumns(width: number) {
  return Math.max(1, Math.min(5, Math.floor((width + 12) / 332)));
}

// Scroll the existing shell. Group grid cards by visual row so variable heights
// (GPU data, touch targets, wrapping labels) are measured once per row.
export function DeviceList({ devices, copiedId, updatingDevices, grid, ...actions }: DeviceListProps) {
  const tableRef = useRef<HTMLTableSectionElement>(null);
  const gridRef = useRef<HTMLDivElement>(null);
  const [columns, setColumns] = useState(1);
  const [margin, setMargin] = useState(0);
  const stride = grid ? columns : 1;
  const count = Math.ceil(devices.length / stride);
  const virtual = devices.length > 60;
  const getItemKey = useCallback((index: number) => devices[index * stride]?.id ?? index, [devices, stride]);
  const rows = useVirtualizer<HTMLElement, HTMLElement>({
    enabled: virtual,
    count,
    getScrollElement: () => (grid ? gridRef.current : tableRef.current)?.closest("main") ?? null,
    estimateSize: () => grid ? 245 : window.innerWidth < 768 ? 226 : 54,
    scrollMargin: margin,
    overscan: grid ? 3 : 6,
    gap: grid ? 12 : 0,
    getItemKey,
  });

  useLayoutEffect(() => {
    const list = grid ? gridRef.current : tableRef.current;
    const scroller = list?.closest("main");
    const resize = () => {
      if (grid && list) setColumns(gridColumns(list.clientWidth));
      if (virtual && list && scroller) {
        setMargin(list.getBoundingClientRect().top - scroller.getBoundingClientRect().top + scroller.scrollTop);
        rows.measure();
      }
    };
    resize();
    if (grid && list && typeof ResizeObserver !== "undefined") {
      let width = list.clientWidth;
      const observer = new ResizeObserver(() => {
        if (width === list.clientWidth) return;
        width = list.clientWidth;
        resize();
      });
      observer.observe(list);
      return () => observer.disconnect();
    }
    window.addEventListener("resize", resize);
    return () => window.removeEventListener("resize", resize);
  }, [grid, virtual, rows]);

  const visible = rows.getVirtualItems();
  const first = visible[0];
  const last = visible.at(-1);
  const top = first ? Math.max(0, first.start - margin) : 0;
  const bottom = last ? Math.max(0, rows.getTotalSize() - (last.end - margin)) : 0;
  const indexes = virtual && visible.length
    ? visible.map(row => row.index)
    : Array.from({ length: virtual ? Math.min(count, 12) : count }, (_, i) => i);
  const copiedDevice = copiedId?.startsWith("conn:") ? copiedId.slice(copiedId.indexOf(":", 5) + 1) : "";
  const props = (d: DeviceInfo) => ({
    ...actions, d, isUpdating: Boolean(updatingDevices[d.id]), isCopied: copiedDevice === d.id,
  });

  if (grid) {
    return (
      <div className="p-4">
        <div ref={gridRef} className="space-y-3" style={{ paddingTop: top, paddingBottom: bottom }}>
          {indexes.map(index => (
            <div
              key={devices[index * stride].id}
              ref={virtual ? rows.measureElement : undefined}
              data-index={index}
              className="grid gap-3"
              style={{ gridTemplateColumns: `repeat(${stride}, minmax(0, 1fr))` }}
            >
              {devices.slice(index * stride, (index + 1) * stride).map(d => (
                <DeviceCard key={d.id} {...props(d)} />
              ))}
            </div>
          ))}
        </div>
      </div>
    );
  }
  return (
    <TableBody ref={tableRef} className="block md:table-row-group">
      <TableSpacer height={top} />
      {indexes.map(index => (
        <DeviceRow
          key={devices[index].id}
          index={index}
          measure={virtual ? rows.measureElement : undefined}
          {...props(devices[index])}
        />
      ))}
      <TableSpacer height={bottom} />
    </TableBody>
  );
}
