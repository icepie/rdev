import type { HostDiskMetric, HostMetrics, HostNetMetric, HostProcess, HostProfile } from "../../lib/api";
import { cn } from "../../lib/utils";
import { Button } from "../button";
import { Card, CardContent, CardHeader, CardTitle } from "../card";
import { Icon } from "../icon";
import {
  Table,
  TableBody,
  TableCell,
  TableHead,
  TableHeader,
  TableRow,
} from "../table";
import { formatBytes, formatPercent, formatRate, formatUptime } from "./format";
import { MetricMeter } from "./metric-meter";

const BREAKDOWN_LABELS = [
  { key: "user", labelKey: "monitor.cpuUser", color: "var(--timeline-accent)" },
  { key: "system", labelKey: "monitor.cpuSystem", color: "var(--destructive)" },
  { key: "iowait", labelKey: "monitor.cpuIowait", color: "var(--attention)" },
  { key: "steal", labelKey: "monitor.cpuSteal", color: "#a855f7" },
  { key: "nice", labelKey: "monitor.cpuNice", color: "var(--success)" },
] as const;

export function CpuBreakdownDetail({
  latest,
  t,
}: {
  latest?: HostMetrics | null;
  t: (k: string) => string;
}) {
  const breakdown = latest?.cpuBreakdown;
  const cores = latest?.cpuPerCore;
  if ((!breakdown || breakdown.length === 0) && (!cores || cores.length === 0)) {
    return null;
  }
  const values = breakdown
    ? [breakdown[0] ?? 0, breakdown[1] ?? 0, breakdown[2] ?? 0, breakdown[3] ?? 0, breakdown[7] ?? 0]
    : [];

  return (
    <div className="space-y-3">
      {breakdown && breakdown.length >= 5 && (
        <div className="space-y-1.5">
          <div className="flex h-2 w-full overflow-hidden rounded-full bg-muted">
            {BREAKDOWN_LABELS.map((slice, i) => {
              const pct = Math.max(0, Math.min(100, values[i] ?? 0));
              if (pct < 0.2) return null;
              return (
                <div
                  key={slice.key}
                  style={{ width: `${pct}%`, backgroundColor: slice.color }}
                  title={`${t(slice.labelKey)}: ${pct.toFixed(1)}%`}
                />
              );
            })}
          </div>
          <div className="flex flex-wrap gap-x-3 gap-y-1 text-[11px] text-muted-foreground tabular-nums">
            {BREAKDOWN_LABELS.map((slice, i) => (
              <span key={slice.key} className="inline-flex items-center gap-1">
                <span className="size-2 rounded-full" style={{ backgroundColor: slice.color }} />
                <span>{t(slice.labelKey)}</span>
                <span className="font-medium text-foreground">{(values[i] ?? 0).toFixed(1)}%</span>
              </span>
            ))}
          </div>
        </div>
      )}

      {cores && cores.length > 0 && (
        <div className="grid grid-cols-2 gap-x-3 gap-y-1.5 sm:grid-cols-4">
          {cores.map((pct, idx) => (
            <div key={idx} className="flex items-center gap-1.5 text-[11px]">
              <span className="w-8 shrink-0 font-mono text-muted-foreground">C{idx}</span>
              <MetricMeter value={pct} compact className="min-w-0 flex-1" />
            </div>
          ))}
        </div>
      )}
    </div>
  );
}

export function DisksTablePanel({
  disks,
  t,
}: {
  disks?: HostDiskMetric[];
  t: (k: string) => string;
}) {
  if (!disks || disks.length === 0) {
    return (
      <div className="py-8 text-center text-xs text-muted-foreground">
        {t("monitor.noDiskData")}
      </div>
    );
  }
  return (
    <div className="overflow-x-auto">
      <Table>
        <TableHeader>
          <TableRow>
            <TableHead className="whitespace-nowrap first:pl-0">{t("monitor.mountpoint")}</TableHead>
            <TableHead className="hidden whitespace-nowrap sm:table-cell">{t("monitor.device")}</TableHead>
            <TableHead className="hidden whitespace-nowrap md:table-cell">{t("monitor.fsType")}</TableHead>
            <TableHead className="whitespace-nowrap">{t("monitor.usage")}</TableHead>
            <TableHead className="whitespace-nowrap text-right last:pr-0">{t("monitor.capacity")}</TableHead>
          </TableRow>
        </TableHeader>
        <TableBody>
          {disks.map((d) => (
            <TableRow key={`${d.mountpoint}:${d.device ?? ""}`}>
              <TableCell className="font-mono text-xs font-medium first:pl-0">{d.mountpoint}</TableCell>
              <TableCell className="hidden font-mono text-xs text-muted-foreground sm:table-cell">
                {d.device || "-"}
              </TableCell>
              <TableCell className="hidden text-xs text-muted-foreground md:table-cell">
                {d.fsType || "-"}
              </TableCell>
              <TableCell>
                <MetricMeter value={d.pct} warn={75} crit={90} compact />
              </TableCell>
              <TableCell className="text-right font-mono text-xs whitespace-nowrap tabular-nums text-muted-foreground last:pr-0">
                {formatBytes(d.used)} / {formatBytes(d.total)}
              </TableCell>
            </TableRow>
          ))}
        </TableBody>
      </Table>
    </div>
  );
}

export function NetworkTablePanel({
  ifaces,
  t,
}: {
  ifaces?: HostNetMetric[];
  t: (k: string) => string;
}) {
  if (!ifaces || ifaces.length === 0) {
    return (
      <div className="py-8 text-center text-xs text-muted-foreground">
        {t("monitor.noNetData")}
      </div>
    );
  }
  return (
    <div className="overflow-x-auto">
      <Table>
        <TableHeader>
          <TableRow>
            <TableHead className="whitespace-nowrap first:pl-0">{t("monitor.interface")}</TableHead>
            <TableHead className="whitespace-nowrap">{t("monitor.addresses")}</TableHead>
            <TableHead className="whitespace-nowrap text-right">{t("monitor.netRx")}</TableHead>
            <TableHead className="whitespace-nowrap text-right">{t("monitor.netTx")}</TableHead>
            <TableHead className="hidden whitespace-nowrap text-right last:pr-0 md:table-cell">{t("monitor.totalTraffic")}</TableHead>
          </TableRow>
        </TableHeader>
        <TableBody>
          {ifaces.map((nic) => (
            <TableRow key={nic.name}>
              <TableCell className="font-mono text-xs font-medium first:pl-0">{nic.name}</TableCell>
              <TableCell className="font-mono text-xs text-muted-foreground">
                {nic.addrs && nic.addrs.length > 0 ? nic.addrs.join(", ") : "-"}
              </TableCell>
              <TableCell className="text-right font-mono text-xs whitespace-nowrap tabular-nums">
                {formatRate(nic.rxBps)}
              </TableCell>
              <TableCell className="text-right font-mono text-xs whitespace-nowrap tabular-nums">
                {formatRate(nic.txBps)}
              </TableCell>
              <TableCell className="hidden text-right font-mono text-xs whitespace-nowrap tabular-nums text-muted-foreground last:pr-0 md:table-cell">
                ↓ {formatBytes(nic.totalRx)} / ↑ {formatBytes(nic.totalTx)}
              </TableCell>
            </TableRow>
          ))}
        </TableBody>
      </Table>
    </div>
  );
}

export function ProcessesTablePanel({
  processes,
  loading,
  error,
  online,
  onLoad,
  t,
}: {
  processes: HostProcess[] | null;
  loading: boolean;
  error: string;
  online: boolean;
  onLoad: () => void;
  t: (k: string) => string;
}) {
  return (
    <div className="space-y-3">
      <div className="flex flex-wrap items-center justify-between gap-2">
        <p className="text-xs text-muted-foreground">{t("monitor.processesHint")}</p>
        <Button
          variant="outline"
          size="sm"
          className="h-7 gap-1.5 text-xs"
          disabled={!online || loading}
          onClick={onLoad}
        >
          <Icon name="Refresh" className={cn("size-3.5", loading && "animate-spin motion-reduce:animate-none")} />
          {t("files.refresh")}
        </Button>
      </div>
      {error && (
        <p role="alert" className="text-xs text-destructive-text">
          {error}
        </p>
      )}
      {!processes ? (
        <div className="py-8 text-center text-xs text-muted-foreground">
          {loading ? t("common.loading") : t("monitor.noProcessesLoaded")}
        </div>
      ) : processes.length === 0 ? (
        <div className="py-8 text-center text-xs text-muted-foreground">
          {t("monitor.noProcesses")}
        </div>
      ) : (
        <div className="overflow-x-auto">
          <Table>
            <TableHeader>
              <TableRow>
                <TableHead className="w-20 whitespace-nowrap first:pl-0">PID</TableHead>
                <TableHead className="whitespace-nowrap">{t("monitor.processName")}</TableHead>
                <TableHead className="hidden whitespace-nowrap sm:table-cell">{t("monitor.user")}</TableHead>
                <TableHead className="whitespace-nowrap text-right">CPU</TableHead>
                <TableHead className="whitespace-nowrap text-right last:pr-0">{t("monitor.memory")}</TableHead>
              </TableRow>
            </TableHeader>
            <TableBody>
              {processes.map((proc) => (
                <TableRow key={proc.pid}>
                  <TableCell className="font-mono text-xs tabular-nums text-muted-foreground first:pl-0">
                    {proc.pid}
                  </TableCell>
                  <TableCell className="max-w-72">
                    <div className="truncate text-xs font-medium text-foreground">{proc.name}</div>
                    {proc.command && (
                      <div className="truncate font-mono text-[11px] text-muted-foreground" title={proc.command}>
                        {proc.command}
                      </div>
                    )}
                  </TableCell>
                  <TableCell className="hidden text-xs whitespace-nowrap text-muted-foreground sm:table-cell">
                    {proc.user || "-"}
                  </TableCell>
                  <TableCell className="text-right font-mono text-xs whitespace-nowrap tabular-nums">
                    {formatPercent(proc.cpuPct)}
                  </TableCell>
                  <TableCell className="text-right font-mono text-xs whitespace-nowrap tabular-nums text-muted-foreground last:pr-0">
                    {formatBytes(proc.memBytes)} ({formatPercent(proc.memPct)})
                  </TableCell>
                </TableRow>
              ))}
            </TableBody>
          </Table>
        </div>
      )}
    </div>
  );
}

export function HardwareProfilePanel({
  profile,
  latest,
  version,
  connectedAt,
  t,
}: {
  profile?: HostProfile | null;
  latest?: HostMetrics | null;
  version?: string;
  connectedAt?: string;
  t: (k: string) => string;
}) {
  const rows: { label: string; value: string }[] = [
    { label: t("monitor.hostname"), value: profile?.hostname || "-" },
    { label: "OS", value: profile?.osName || profile?.os || "-" },
    { label: t("monitor.kernel"), value: profile?.kernel || "-" },
    { label: t("monitor.arch"), value: profile?.arch || "-" },
    ...(profile?.hostModel ? [{ label: t("monitor.hostModel"), value: profile.hostModel }] : []),
    {
      label: "CPU",
      value: profile?.cpuModel
        ? `${profile.cpuModel}${profile.cpuCores || profile.cpuThreads ? ` (${profile.cpuCores ?? "-"}C / ${profile.cpuThreads ?? "-"}T)` : ""}`
        : "-",
    },
    ...(profile?.gpus && profile.gpus.length > 0
      ? [{ label: "GPU", value: profile.gpus.map((g) => (g.memTotalMB ? `${g.name} (${Math.round(g.memTotalMB)} MB)` : g.name)).join(", ") }]
      : []),
    { label: t("monitor.memory"), value: formatBytes(latest?.memTotal || profile?.memoryTotal) },
    ...(latest?.swapTotal || profile?.swapTotal
      ? [{ label: "Swap", value: formatBytes(latest?.swapTotal || profile?.swapTotal) }]
      : []),
    { label: t("monitor.uptime"), value: formatUptime(latest?.uptimeSec) },
    ...(profile?.bootTime
      ? [{ label: t("monitor.bootTime"), value: new Date(profile.bootTime * 1000).toLocaleString() }]
      : []),
    ...(profile?.timezone ? [{ label: t("monitor.timezone"), value: profile.timezone }] : []),
    ...(profile?.localIps && profile.localIps.length > 0
      ? [{ label: t("monitor.localIps"), value: profile.localIps.join(", ") }]
      : []),
    {
      label: t("monitor.client"),
      value: [profile?.clientFlavor ? `rdev-${profile.clientFlavor}` : "", version || ""].filter(Boolean).join(" ") || "-",
    },
    ...(latest?.clientRss ? [{ label: t("monitor.clientMemory"), value: formatBytes(latest.clientRss) }] : []),
    ...(connectedAt ? [{ label: t("index.connectedAt"), value: new Date(connectedAt).toLocaleString() }] : []),
  ];

  return (
    <Card className="border-0 shadow-none">
      <CardHeader className="px-0 pt-0 pb-3">
        <CardTitle className="text-sm font-medium">{t("monitor.hardwareDetails")}</CardTitle>
      </CardHeader>
      <CardContent className="px-0 pb-0">
        <dl className="grid grid-cols-1 gap-x-6 gap-y-2.5 sm:grid-cols-2">
          {rows.map((r) => (
            <div key={r.label} className="flex flex-col gap-0.5 border-b border-border-seam/60 pb-2">
              <dt className="text-[11px] font-medium text-muted-foreground">{r.label}</dt>
              <dd className="break-all font-mono text-xs text-foreground">{r.value}</dd>
            </div>
          ))}
        </dl>
      </CardContent>
    </Card>
  );
}
