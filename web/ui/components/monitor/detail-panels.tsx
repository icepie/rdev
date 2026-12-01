import { useMemo, useState } from "react";
import type { HostDiskMetric, HostMetrics, HostNetMetric, HostProcess, HostProfile } from "../../lib/api";
import { cn } from "../../lib/utils";
import { Button } from "../button";
import { Icon } from "../icon";
import { Input } from "../input";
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
  { key: "steal", labelKey: "monitor.cpuSteal", color: "var(--pr-merged)" },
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
    <div className="space-y-3 border-t border-border-seam pt-3">
      {breakdown && breakdown.length >= 5 && (
        <div className="space-y-1.5">
          <div className="flex h-2 w-full overflow-hidden rounded-full bg-surface-recessed">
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
          <div className="flex flex-wrap gap-x-3 gap-y-1 text-2xs text-muted-foreground tabular-nums">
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
        <div className="grid grid-cols-2 gap-x-3 gap-y-1.5 sm:grid-cols-4 @min-[1100px]:grid-cols-6 @min-[1640px]:grid-cols-8">
          {cores.map((pct, idx) => (
            <div key={idx} className="flex items-center gap-1.5 text-2xs">
              <span className="w-7 shrink-0 font-mono text-muted-foreground">C{idx}</span>
              <MetricMeter value={pct} ariaLabel={`CPU C${idx}`} compact className="min-w-0 flex-1" />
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
  const hasIO = disks.some((d) => (d.readBps ?? 0) > 0 || (d.writeBps ?? 0) > 0 || d.readBps !== undefined || d.writeBps !== undefined);
  return (
    <div className="overflow-x-auto">
      <Table>
        <TableHeader>
          <TableRow>
            <TableHead className="whitespace-nowrap first:pl-0">{t("monitor.mountpoint")}</TableHead>
            <TableHead className="hidden whitespace-nowrap sm:table-cell">{t("monitor.device")}</TableHead>
            <TableHead className="hidden whitespace-nowrap md:table-cell">{t("monitor.fsType")}</TableHead>
            <TableHead className="whitespace-nowrap">{t("monitor.usage")}</TableHead>
            {hasIO && (
              <TableHead className="hidden whitespace-nowrap text-right lg:table-cell">{t("monitor.diskIOShort")}</TableHead>
            )}
            <TableHead className="whitespace-nowrap text-right last:pr-0">{t("monitor.capacity")}</TableHead>
          </TableRow>
        </TableHeader>
        <TableBody>
          {disks.map((d) => (
            <TableRow key={`${d.mountpoint}:${d.device ?? ""}`}>
              <TableCell className="font-mono text-xs font-medium first:pl-0">{d.mountpoint}</TableCell>
              <TableCell className="hidden font-mono text-xs text-muted-foreground sm:table-cell">
                {d.device || "—"}
              </TableCell>
              <TableCell className="hidden text-xs text-muted-foreground md:table-cell">
                {d.fsType || "—"}
              </TableCell>
              <TableCell>
                <MetricMeter
                  value={d.pct}
                  warn={75}
                  crit={90}
                  ariaLabel={d.mountpoint}
                  compact
                  className="w-full min-w-24 max-w-44"
                />
              </TableCell>
              {hasIO && (
                <TableCell className="hidden text-right font-mono text-xs whitespace-nowrap tabular-nums text-muted-foreground lg:table-cell">
                  {d.readBps !== undefined || d.writeBps !== undefined
                    ? `R ${formatRate(d.readBps)} · W ${formatRate(d.writeBps)}`
                    : "—"}
                </TableCell>
              )}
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
              <TableCell className="font-mono text-xs font-medium whitespace-nowrap first:pl-0">{nic.name}</TableCell>
              <TableCell className="max-w-md break-all font-mono text-xs text-muted-foreground">
                {nic.addrs && nic.addrs.length > 0 ? nic.addrs.join(", ") : "—"}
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

type ProcessSortKey = "cpu" | "gpu" | "memory";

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
  const [query, setQuery] = useState("");
  const [sortBy, setSortBy] = useState<ProcessSortKey>("cpu");
  const [sortDesc, setSortDesc] = useState(true);

  const toggleSort = (key: ProcessSortKey) => {
    if (sortBy === key) {
      setSortDesc((prev) => !prev);
    } else {
      setSortBy(key);
      setSortDesc(true);
    }
  };

  const hasProcessGpu = useMemo(
    () => Boolean(processes?.some((p) => (p.gpuPct ?? 0) > 0)),
    [processes],
  );
  const hasProcessThreads = useMemo(
    () => Boolean(processes?.some((p) => (p.threads ?? 0) > 0)),
    [processes],
  );

  const visibleProcesses = useMemo(() => {
    if (!processes) return null;
    const q = query.trim().toLowerCase();
    const filtered = q
      ? processes.filter((p) =>
          [p.name, p.command, p.user, String(p.pid)].some((v) => v?.toLowerCase().includes(q)),
        )
      : processes;
    const dir = sortDesc ? -1 : 1;
    return filtered.slice().sort((a, b) => {
      if (sortBy === "memory") return (a.memBytes - b.memBytes) * dir;
      if (sortBy === "gpu") return ((a.gpuPct ?? 0) - (b.gpuPct ?? 0)) * dir;
      return (a.cpuPct - b.cpuPct) * dir;
    });
  }, [processes, query, sortBy, sortDesc]);

  return (
    <div className="space-y-3">
      <div className="flex flex-wrap items-center justify-between gap-2">
        <p className="text-xs text-muted-foreground">{t("monitor.processesHint")}</p>
        <div className="flex w-full items-center gap-2 sm:w-auto">
          {processes && processes.length > 0 && (
            <div className="relative min-w-0 flex-1 sm:w-56 sm:flex-none">
              <Icon name="Search" className="pointer-events-none absolute left-2.5 top-1/2 size-3.5 -translate-y-1/2 text-muted-foreground" />
              <Input
                value={query}
                onChange={(e) => setQuery(e.target.value)}
                aria-label={t("monitor.searchProcesses")}
                placeholder={t("monitor.searchProcesses")}
                className="h-8 pl-8 text-xs max-md:pointer-coarse:h-10"
              />
            </div>
          )}
          <Button
            variant="outline"
            size="sm"
            className="h-8 gap-1.5 text-xs max-md:pointer-coarse:h-10"
            disabled={!online || loading}
            onClick={onLoad}
          >
            <Icon name="Refresh" className={cn("size-3.5", loading && "animate-spin motion-reduce:animate-none")} />
            {t("files.refresh")}
          </Button>
        </div>
      </div>
      {error && (
        <p role="alert" className="text-xs text-destructive-text">
          {error}
        </p>
      )}
      {!visibleProcesses ? (
        <div className="py-8 text-center text-xs text-muted-foreground">
          {loading ? t("common.loading") : t("monitor.noProcessesLoaded")}
        </div>
      ) : visibleProcesses.length === 0 ? (
        <div className="py-8 text-center text-xs text-muted-foreground">
          {query.trim() ? t("rail.noMatches") : t("monitor.noProcesses")}
        </div>
      ) : (
        <div className="overflow-x-auto">
          <Table>
            <TableHeader>
              <TableRow>
                <TableHead className="w-20 whitespace-nowrap first:pl-0">PID</TableHead>
                <TableHead className="whitespace-nowrap">{t("monitor.processName")}</TableHead>
                <TableHead className="hidden whitespace-nowrap sm:table-cell">{t("monitor.user")}</TableHead>
                {hasProcessThreads && (
                  <TableHead className="hidden whitespace-nowrap text-right md:table-cell">
                    {t("monitor.threads")}
                  </TableHead>
                )}
                <TableHead
                  className="whitespace-nowrap text-right"
                  aria-sort={sortBy === "cpu" ? (sortDesc ? "descending" : "ascending") : "none"}
                >
                  <button
                    type="button"
                    onClick={() => toggleSort("cpu")}
                    className="inline-flex cursor-pointer items-center gap-1 hover:text-foreground"
                  >
                    <span>CPU</span>
                    {sortBy === "cpu" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                  </button>
                </TableHead>
                {hasProcessGpu && (
                  <TableHead
                    className="whitespace-nowrap text-right"
                    aria-sort={sortBy === "gpu" ? (sortDesc ? "descending" : "ascending") : "none"}
                  >
                    <button
                      type="button"
                      onClick={() => toggleSort("gpu")}
                      className="inline-flex cursor-pointer items-center gap-1 hover:text-foreground"
                    >
                      <span>GPU</span>
                      {sortBy === "gpu" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                    </button>
                  </TableHead>
                )}
                <TableHead
                  className="whitespace-nowrap text-right last:pr-0"
                  aria-sort={sortBy === "memory" ? (sortDesc ? "descending" : "ascending") : "none"}
                >
                  <button
                    type="button"
                    onClick={() => toggleSort("memory")}
                    className="inline-flex cursor-pointer items-center gap-1 hover:text-foreground"
                  >
                    <span>{t("monitor.memory")}</span>
                    {sortBy === "memory" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                  </button>
                </TableHead>
              </TableRow>
            </TableHeader>
            <TableBody>
              {visibleProcesses.map((proc) => (
                <TableRow key={proc.pid}>
                  <TableCell className="font-mono text-xs tabular-nums text-muted-foreground first:pl-0">
                    {proc.pid}
                  </TableCell>
                  <TableCell className="max-w-xl">
                    <div className="flex items-start gap-2">
                      {proc.icon ? (
                        <img
                          src={proc.icon}
                          alt=""
                          className="mt-0.5 size-4 shrink-0 rounded-xs object-contain"
                          loading="lazy"
                        />
                      ) : (
                        <Icon
                          name="Terminal"
                          className="mt-0.5 size-4 shrink-0 text-muted-foreground/60"
                        />
                      )}
                      <div className="min-w-0 flex-1">
                        <div className="truncate text-xs font-medium text-foreground">{proc.name}</div>
                        {proc.command && (
                          <div className="truncate font-mono text-2xs text-muted-foreground" title={proc.command}>
                            {proc.command}
                          </div>
                        )}
                      </div>
                    </div>
                  </TableCell>
                  <TableCell className="hidden text-xs whitespace-nowrap text-muted-foreground sm:table-cell">
                    {proc.user || "—"}
                  </TableCell>
                  {hasProcessThreads && (
                    <TableCell className="hidden text-right font-mono text-xs whitespace-nowrap tabular-nums text-muted-foreground md:table-cell">
                      {proc.threads || "—"}
                    </TableCell>
                  )}
                  <TableCell className="text-right font-mono text-xs whitespace-nowrap tabular-nums">
                    {formatPercent(proc.cpuPct)}
                  </TableCell>
                  {hasProcessGpu && (
                    <TableCell className="text-right font-mono text-xs whitespace-nowrap tabular-nums text-muted-foreground">
                      {proc.gpuPct ? formatPercent(proc.gpuPct) : "—"}
                    </TableCell>
                  )}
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
  const rows: { label: string; value: string; wide?: boolean }[] = [
    { label: t("monitor.hostname"), value: profile?.hostname || "—" },
    { label: "OS", value: profile?.osName || profile?.os || "—" },
    { label: t("monitor.kernel"), value: profile?.kernel || "—" },
    { label: t("monitor.arch"), value: profile?.arch || "—" },
    ...(profile?.hostModel ? [{ label: t("monitor.hostModel"), value: profile.hostModel }] : []),
    {
      label: "CPU",
      value: profile?.cpuModel
        ? `${profile.cpuModel}${profile.cpuCores || profile.cpuThreads ? ` (${profile.cpuCores ?? "-"}C / ${profile.cpuThreads ?? "-"}T)` : ""}`
        : "—",
    },
    ...(profile?.gpus && profile.gpus.length > 0
      ? [
          {
            label: "GPU",
            value: profile.gpus
              .map((g) => {
                const extras = [
                  g.cores ? `${g.cores}C` : "",
                  g.memTotalMB ? `${Math.round(g.memTotalMB)} MB` : "",
                ].filter(Boolean);
                return extras.length > 0 ? `${g.name} (${extras.join(", ")})` : g.name;
              })
              .join(", "),
          },
        ]
      : []),
    { label: t("monitor.memory"), value: formatBytes(latest?.memTotal || profile?.memoryTotal) },
    ...(latest?.powerW ? [{ label: t("monitor.power"), value: `${latest.powerW.toFixed(1)} W` }] : []),
    ...(latest?.battery
      ? [
          {
            label: t("monitor.battery"),
            value: [
              `${Math.round(latest.battery.percent)}%`,
              latest.battery.state || "",
              latest.battery.healthPct ? `${t("monitor.batteryHealth")} ${latest.battery.healthPct.toFixed(0)}%` : "",
              latest.battery.cycles ? `${latest.battery.cycles} ${t("monitor.batteryCycles")}` : "",
              latest.battery.condition && latest.battery.condition !== "Normal" ? latest.battery.condition : "",
              latest.battery.adapterWatts ? `${latest.battery.adapterWatts}W ${latest.battery.adapterName || ""}`.trim() : "",
            ]
              .filter(Boolean)
              .join(" · "),
          },
        ]
      : []),
    ...(latest?.swapTotal || profile?.swapTotal
      ? [{ label: "Swap", value: formatBytes(latest?.swapTotal || profile?.swapTotal) }]
      : []),
    { label: t("monitor.uptime"), value: formatUptime(latest?.uptimeSec) },
    ...(profile?.bootTime
      ? [{ label: t("monitor.bootTime"), value: new Date(profile.bootTime * 1000).toLocaleString() }]
      : []),
    ...(profile?.timezone ? [{ label: t("monitor.timezone"), value: profile.timezone }] : []),
    {
      label: t("monitor.client"),
      value: [profile?.clientFlavor ? `rdev-${profile.clientFlavor}` : "", version || ""].filter(Boolean).join(" ") || "—",
    },
    ...(latest?.clientRss ? [{ label: t("monitor.clientMemory"), value: formatBytes(latest.clientRss) }] : []),
    ...(connectedAt ? [{ label: t("index.connectedAt"), value: new Date(connectedAt).toLocaleString() }] : []),
    ...(profile?.localIps && profile.localIps.length > 0
      ? [{ label: t("monitor.localIps"), value: profile.localIps.join(", "), wide: profile.localIps.length > 2 }]
      : []),
  ];

  return (
    <section>
      <h3 className="mb-3 text-sm font-semibold text-foreground">{t("monitor.hardwareDetails")}</h3>
      <dl className="grid grid-cols-1 gap-x-6 gap-y-3 sm:grid-cols-2 lg:grid-cols-3 2xl:grid-cols-4">
        {rows.map((r) => (
          <div
            key={r.label}
            className={cn(
              "flex flex-col gap-0.5 border-b border-border-seam/60 pb-2",
              r.wide && "sm:col-span-2",
            )}
          >
            <dt className="text-2xs font-medium text-muted-foreground">{r.label}</dt>
            <dd className="break-all font-mono text-xs text-foreground">{r.value}</dd>
          </div>
        ))}
      </dl>
    </section>
  );
}
