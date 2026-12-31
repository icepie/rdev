import {
  useCallback,
  useEffect,
  useMemo,
  useRef,
  useState,
} from "react";
import { useSearchParams } from "react-router-dom";
import {
  authURL,
  fetchDeviceTelemetry,
  inspectDevice,
  type DeviceTelemetrySnapshot,
  type HostMetrics,
  type HostProcess,
  type HostProfile,
} from "../lib/api";
import { useCopy } from "../lib/clipboard";
import { useDevices } from "../lib/devices";
import { useI18n } from "../lib/i18n";
import { cn } from "../lib/utils";
import { Button } from "../components/button";
import { Card, CardContent } from "../components/card";
import { DisclosureBody } from "../components/disclosure-body";
import { Icon } from "../components/icon";
import { RegionDialog, type RegionDialogTarget } from "../components/region-dialog";
import {
  DeviceRenameDialog,
  type DeviceRenameTarget,
} from "../components/device-rename-dialog";
import {
  DeviceOfflineDialog,
  type DeviceOfflineTarget,
} from "../components/device-offline-dialog";
import { MobileSidebarTrigger, SplitPageShell } from "../components/split-layout";
import { Tabs, TabsContent, TabsList, TabsTrigger } from "../components/tabs";
import { MetricChartCard, type ChartPoint } from "../components/monitor/chart-card";
import {
  CpuBreakdownDetail,
  DisksTablePanel,
  HardwareProfilePanel,
  NetworkTablePanel,
  ProcessesTablePanel,
} from "../components/monitor/detail-panels";
import {
  formatBytes,
  formatPercent,
  formatRate,
  formatSystemSummaryText,
  formatUptime,
} from "../components/monitor/format";
import {
  MonitorInfoBar,
  type MonitorDisplayMode,
  type MonitorLiveState,
  type MonitorTimeRange,
} from "../components/monitor/info-bar";
import { MetricMeter } from "../components/monitor/metric-meter";

const GRID_PREF_KEY = "rdev.monitor.grid";
const DISPLAY_MODE_PREF_KEY = "rdev.monitor.displayMode";
const MONITOR_SYNC_ID = "rdev-monitor";
const RANGE_WINDOW_MS: Record<MonitorTimeRange, number> = {
  "2m": 2 * 60 * 1000,
  "15m": 15 * 60 * 1000,
  "1h": 60 * 60 * 1000,
};

function appendBounded(list: HostMetrics[], sample: HostMetrics, maxLen: number): HostMetrics[] {
  if (list.length > 0 && list[list.length - 1].ts === sample.ts) {
    const next = list.slice();
    next[next.length - 1] = sample;
    return next;
  }
  const next = list.length >= maxLen ? list.slice(list.length - maxLen + 1) : list.slice();
  next.push(sample);
  return next;
}

export function MonitorPage() {
  const i18n = useI18n();
  const t = i18n.t;
  const lang = i18n.lang || "en";
  const { devices, refresh: refreshDevices } = useDevices();
  const [params, setParams] = useSearchParams();
  const [copiedId, copy] = useCopy();
  const [regionTarget, setRegionTarget] = useState<RegionDialogTarget | null>(null);
  const [renameTarget, setRenameTarget] = useState<DeviceRenameTarget | null>(null);
  const [offlineTarget, setOfflineTarget] = useState<DeviceOfflineTarget | null>(null);

  const selectedDevice = params.get("device") || "";
  const [timeRange, setTimeRange] = useState<MonitorTimeRange>("2m");
  const [grid, setGrid] = useState<boolean>(() => {
    try {
      return localStorage.getItem(GRID_PREF_KEY) !== "0";
    } catch {
      return true;
    }
  });
  const [displayMode, setDisplayMode] = useState<MonitorDisplayMode>(() => {
    try {
      return localStorage.getItem(DISPLAY_MODE_PREF_KEY) === "tabs" ? "tabs" : "default";
    } catch {
      return "default";
    }
  });
  const [sectionTab, setSectionTab] = useState("core");
  const [paused, setPaused] = useState(false);
  const [sseReconnecting, setSseReconnecting] = useState(false);
  const [showCpuDetail, setShowCpuDetail] = useState(false);
  const [activeTab, setActiveTab] = useState("disks");

  const [snapshot, setSnapshot] = useState<DeviceTelemetrySnapshot | null>(null);
  const [profile, setProfile] = useState<HostProfile | null>(null);
  const [latest, setLatest] = useState<HostMetrics | null>(null);
  const [history, setHistory] = useState<HostMetrics[]>([]);
  const [liveHistory, setLiveHistory] = useState<HostMetrics[]>([]);
  const [loading, setLoading] = useState(false);
  const [error, setError] = useState("");

  const [refreshingProfile, setRefreshingProfile] = useState(false);
  const [processes, setProcesses] = useState<HostProcess[] | null>(null);
  const [processIcons, setProcessIcons] = useState<Record<string, string> | null>(null);
  const [processTotalCount, setProcessTotalCount] = useState(0);
  const [processRestricted, setProcessRestricted] = useState(0);
  const [processesLoading, setProcessesLoading] = useState(false);
  const [processesError, setProcessesError] = useState("");
  const pausedRef = useRef(paused);
  pausedRef.current = paused;

  // Auto-select first online device when visiting /monitor without ?device=
  useEffect(() => {
    if (!selectedDevice && devices.length > 0) {
      setParams({ device: devices[0].id }, { replace: true });
    }
  }, [selectedDevice, devices, setParams]);

  const pickDevice = useCallback(
    (deviceId: string) => {
      setParams({ device: deviceId });
    },
    [setParams],
  );

  const handleGridChange = (next: boolean) => {
    setGrid(next);
    try {
      localStorage.setItem(GRID_PREF_KEY, next ? "1" : "0");
    } catch {
      /* ignore storage errors */
    }
  };

  const handleDisplayModeChange = (next: MonitorDisplayMode) => {
    setDisplayMode(next);
    try {
      localStorage.setItem(DISPLAY_MODE_PREF_KEY, next);
    } catch {
      /* ignore storage errors */
    }
  };

  // Load initial snapshot whenever selectedDevice changes.
  useEffect(() => {
    setSnapshot(null);
    setProfile(null);
    setLatest(null);
    setHistory([]);
    setLiveHistory([]);
    setProcesses(null);
    setProcessIcons(null);
    setProcessTotalCount(0);
    setProcessRestricted(0);
    setProcessesError("");
    setError("");
    setSseReconnecting(false);
    if (!selectedDevice) return;

    const ac = new AbortController();
    setLoading(true);
    fetchDeviceTelemetry(selectedDevice, ac.signal)
      .then((data) => {
        if (ac.signal.aborted) return;
        setSnapshot(data);
        setProfile(data.profile ?? null);
        setLatest(data.latest ?? null);
        setHistory(Array.isArray(data.history) ? data.history : []);
        setLiveHistory(Array.isArray(data.liveHistory) ? data.liveHistory : []);
        setLoading(false);
      })
      .catch((err) => {
        if (ac.signal.aborted) return;
        setError(err instanceof Error ? err.message : t("common.error"));
        setLoading(false);
      });
    return () => ac.abort();
  }, [selectedDevice, t]);

  // Subscribe to SSE live telemetry stream while online & not paused.
  const isOnline = useMemo(() => {
    if (!selectedDevice) return false;
    if (devices.some((d) => d.id === selectedDevice)) return true;
    return snapshot?.online ?? false;
  }, [selectedDevice, devices, snapshot?.online]);

  useEffect(() => {
    if (!selectedDevice || !isOnline || paused) {
      setSseReconnecting(false);
      return;
    }
    if (typeof EventSource === "undefined") return;

    const es = new EventSource(
      authURL(`/api/telemetry/stream?device=${encodeURIComponent(selectedDevice)}`),
    );

    const onOpen = () => setSseReconnecting(false);
    const onError = () => setSseReconnecting(true);
    const onProfile = (ev: Event) => {
      setSseReconnecting(false);
      try {
        const next = JSON.parse((ev as MessageEvent).data) as HostProfile;
        setProfile(next);
      } catch {
        /* ignore malformed frame */
      }
    };
    const onMetrics = (ev: Event) => {
      setSseReconnecting(false);
      if (pausedRef.current) return;
      try {
        const sample = JSON.parse((ev as MessageEvent).data) as HostMetrics;
        setLatest(sample);
        setLiveHistory((prev) => appendBounded(prev, sample, 120));
        setHistory((prev) => {
          const last = prev[prev.length - 1];
          if (!last || sample.ts - last.ts >= 10_000) {
            return appendBounded(prev, sample, 240);
          }
          return prev;
        });
      } catch {
        /* ignore malformed frame */
      }
    };
    const onOffline = () => {
      setSseReconnecting(false);
      setSnapshot((prev) => (prev ? { ...prev, online: false } : prev));
      es.close();
    };

    es.addEventListener("open", onOpen);
    es.addEventListener("error", onError);
    es.addEventListener("profile", onProfile);
    es.addEventListener("metrics", onMetrics);
    es.addEventListener("offline", onOffline);
    return () => {
      es.removeEventListener("open", onOpen);
      es.removeEventListener("error", onError);
      es.removeEventListener("profile", onProfile);
      es.removeEventListener("metrics", onMetrics);
      es.removeEventListener("offline", onOffline);
      es.close();
    };
  }, [selectedDevice, isOnline, paused]);

  const handleRefreshProfile = useCallback(async () => {
    if (!selectedDevice || !isOnline || refreshingProfile) return;
    setRefreshingProfile(true);
    try {
      const res = await inspectDevice(selectedDevice, "profile");
      if (res.profile) setProfile(res.profile);
    } catch {
      /* ignore transient errors */
    } finally {
      setRefreshingProfile(false);
    }
  }, [selectedDevice, isOnline, refreshingProfile]);

  const loadProcesses = useCallback(async () => {
    if (!selectedDevice || !isOnline) return;
    setProcessesLoading(true);
    setProcessesError("");
    try {
      const res = await inspectDevice(selectedDevice, "processes");
      if (res.error) {
        setProcessesError(res.error);
      } else {
        setProcesses(res.processes ?? []);
        setProcessIcons(res.icons ?? null);
        setProcessTotalCount(res.totalCount ?? 0);
        setProcessRestricted(res.restricted ?? 0);
      }
    } catch (err) {
      setProcessesError(err instanceof Error ? err.message : t("common.error"));
    } finally {
      setProcessesLoading(false);
    }
  }, [selectedDevice, isOnline, t]);

  useEffect(() => {
    const wantProcesses =
      (displayMode === "default" && activeTab === "processes") ||
      (displayMode === "tabs" && sectionTab === "processes");
    if (wantProcesses && processes === null && !processesLoading && isOnline && selectedDevice) {
      void loadProcesses();
    }
  }, [displayMode, activeTab, sectionTab, processes, processesLoading, isOnline, selectedDevice, loadProcesses]);

  // Select series source by timeRange: "2m" uses high-res 2s liveHistory,
  // "15m" / "1h" filter the 1h ring buffer.
  const chartSamples = useMemo(() => {
    const source = timeRange === "2m" && liveHistory.length > 0 ? liveHistory : history;
    if (source.length === 0) return [];
    const cutoff = source[source.length - 1].ts - RANGE_WINDOW_MS[timeRange];
    return source.filter((s) => s.ts >= cutoff);
  }, [timeRange, liveHistory, history]);

  const cpuData = useMemo<ChartPoint[]>(
    () => chartSamples.map((s) => ({ ts: s.ts, cpu: s.cpu })),
    [chartSamples],
  );
  const memData = useMemo<ChartPoint[]>(
    () =>
      chartSamples.map((s) => ({
        ts: s.ts,
        used: s.memUsed,
        cache: s.memBuffCache ?? 0,
      })),
    [chartSamples],
  );
  const diskIOData = useMemo<ChartPoint[]>(
    () =>
      chartSamples.map((s) => ({
        ts: s.ts,
        read: s.diskReadBps ?? 0,
        write: s.diskWriteBps ?? 0,
      })),
    [chartSamples],
  );
  const netData = useMemo<ChartPoint[]>(
    () =>
      chartSamples.map((s) => ({
        ts: s.ts,
        rx: s.netRxBps ?? 0,
        tx: s.netTxBps ?? 0,
      })),
    [chartSamples],
  );
  const loadData = useMemo<ChartPoint[]>(
    () =>
      chartSamples
        .filter((s) => s.hasLoadAvg && s.loadAvg)
        .map((s) => ({
          ts: s.ts,
          l1: s.loadAvg![0],
          l5: s.loadAvg![1],
          l15: s.loadAvg![2],
        })),
    [chartSamples],
  );

  const tempKeys = useMemo(() => {
    const peaks = new Map<string, number>();
    for (const s of chartSamples) {
      if (s.temperatures) {
        for (const [k, v] of Object.entries(s.temperatures)) {
          if (typeof v !== "number" || !Number.isFinite(v)) continue;
          const prev = peaks.get(k);
          if (prev === undefined || v > prev) peaks.set(k, v);
        }
      }
    }
    return [...peaks.entries()]
      .sort((a, b) => b[1] - a[1])
      .slice(0, 4)
      .map(([k]) => k);
  }, [chartSamples]);

  const tempData = useMemo<ChartPoint[]>(() => {
    if (tempKeys.length === 0) return [];
    return chartSamples
      .filter((s) => s.temperatures && Object.keys(s.temperatures).length > 0)
      .map((s) => {
        const pt: ChartPoint = { ts: s.ts };
        for (const k of tempKeys) {
          if (s.temperatures?.[k] !== undefined) pt[k] = s.temperatures[k];
        }
        return pt;
      });
  }, [chartSamples, tempKeys]);

  const batteryData = useMemo<ChartPoint[]>(
    () =>
      chartSamples
        .filter((s) => s.batteryPct !== undefined && s.batteryPct !== null)
        .map((s) => ({ ts: s.ts, pct: s.batteryPct! })),
    [chartSamples],
  );

  const gpuList = latest?.gpus ?? [];
  const gpuUsageData = useMemo<ChartPoint[]>(() => {
    if (gpuList.length === 0) return [];
    return chartSamples
      .filter((s) => s.gpus && s.gpus.length > 0)
      .map((s) => {
        const pt: ChartPoint = { ts: s.ts };
        for (const g of s.gpus!) pt[g.id] = g.usagePct;
        return pt;
      });
  }, [chartSamples, gpuList.length]);

  const gpuVramList = useMemo(
    () => gpuList.filter((g) => (g.memTotalMB ?? 0) > 0),
    [gpuList],
  );
  const gpuVramData = useMemo<ChartPoint[]>(() => {
    if (gpuVramList.length === 0) return [];
    return chartSamples
      .filter((s) => s.gpus && s.gpus.some((g) => (g.memTotalMB ?? 0) > 0))
      .map((s) => {
        const pt: ChartPoint = { ts: s.ts };
        for (const g of s.gpus!) {
          if (g.memTotalMB && g.memTotalMB > 0) {
            pt[g.id] = Math.min(100, Math.max(0, ((g.memUsedMB ?? 0) / g.memTotalMB) * 100));
          }
        }
        return pt;
      });
  }, [chartSamples, gpuVramList.length]);

  const currentDeviceRecord = devices.find((d) => d.id === selectedDevice);
  const displayName =
    snapshot?.displayName || currentDeviceRecord?.displayName || selectedDevice || t("nav.monitor");
  const effectiveOS = profile?.os || snapshot?.os || currentDeviceRecord?.os;
  const effectiveVersion = snapshot?.version || currentDeviceRecord?.version;

  const copySummary = useCallback(() => {
    const text = formatSystemSummaryText(displayName, profile, latest);
    copy(`summary:${selectedDevice}`, text);
  }, [copy, displayName, profile, latest, selectedDevice]);

  const TEMP_PALETTE = [
    "var(--timeline-accent)",
    "var(--attention)",
    "var(--destructive)",
    "var(--pr-merged)",
    "var(--success)",
  ];
  const gridCls = cn(
    "grid gap-4",
    grid ? "grid-cols-1 @min-[860px]:grid-cols-2 @min-[1640px]:grid-cols-3" : "grid-cols-1",
  );
  const hasSensorsOrGpu = tempData.length > 0 || batteryData.length > 0 || gpuUsageData.length > 0;
  const liveState: MonitorLiveState = !isOnline
    ? "offline"
    : paused
      ? "paused"
      : sseReconnecting
        ? "reconnecting"
        : "live";
  const chartLoading = loading && !latest;
  const hasCpuDetail = Boolean(latest?.cpuBreakdown?.length || latest?.cpuPerCore?.length);

  const cpuChartCard = (
    <MetricChartCard
      title={t("monitor.cpuUsage")}
      value={formatPercent(latest?.cpu)}
      subtitle={
        latest?.hasLoadAvg && latest.loadAvg
          ? `${t("monitor.load")}: ${latest.loadAvg.map((v) => v.toFixed(2)).join(" / ")}`
          : profile?.cpuThreads
            ? `${profile.cpuCores ?? "-"}C / ${profile.cpuThreads}T`
            : undefined
      }
      action={
        hasCpuDetail ? (
          <Button
            variant="ghost"
            size="sm"
            className="h-7 px-2 text-xs text-muted-foreground max-md:pointer-coarse:h-9"
            aria-expanded={showCpuDetail}
            onClick={() => setShowCpuDetail((v) => !v)}
          >
            {showCpuDetail ? t("monitor.hideDetails") : t("monitor.cpuDetails")}
          </Button>
        ) : undefined
      }
      data={cpuData}
      series={[{ key: "cpu", label: "CPU", color: "var(--timeline-accent)" }]}
      domain={[0, 100]}
      syncId={MONITOR_SYNC_ID}
      loading={chartLoading}
      valueFormatter={(v) => `${v.toFixed(1)}%`}
      yTickFormatter={(v) => `${Math.round(v)}%`}
      emptyLabel={t("monitor.waitingData")}
      bareFooter={
        hasCpuDetail ? (
          <DisclosureBody open={showCpuDetail} className="mt-2">
            <CpuBreakdownDetail latest={latest} t={t} />
          </DisclosureBody>
        ) : undefined
      }
    />
  );

  const memoryChartCard = (
    <MetricChartCard
      title={t("monitor.memoryUsage")}
      value={formatPercent(latest?.memPct)}
      subtitle={
        latest?.memTotal
          ? [
              `${formatBytes(latest.memUsed)} / ${formatBytes(latest.memTotal)}`,
              latest.memBuffCache ? `${t("monitor.cache")} ${formatBytes(latest.memBuffCache)}` : "",
              latest.memWired ? `${t("monitor.memWired")} ${formatBytes(latest.memWired)}` : "",
              latest.memCompressed ? `${t("monitor.memCompressed")} ${formatBytes(latest.memCompressed)}` : "",
              latest.memPressure !== undefined && latest.memPressure > 0
                ? `${t("monitor.memPressure")} ${latest.memPressure.toFixed(1)}%`
                : "",
            ]
              .filter(Boolean)
              .join(" · ")
          : undefined
      }
      data={memData}
      series={[
        { key: "used", label: t("monitor.used"), color: "var(--success)", stackId: "mem" },
        { key: "cache", label: t("monitor.cache"), color: "var(--timeline-accent)", stackId: "mem" },
      ]}
      domain={[0, latest?.memTotal || "auto"]}
      syncId={MONITOR_SYNC_ID}
      loading={chartLoading}
      valueFormatter={(v) => formatBytes(v)}
      yTickFormatter={(v) => formatBytes(v, 0)}
      emptyLabel={t("monitor.waitingData")}
      footer={
        latest?.swapTotal ? (
          <div className="flex items-center justify-between gap-3 text-xs">
            <span className="text-muted-foreground">
              Swap: {formatBytes(latest.swapUsed)} / {formatBytes(latest.swapTotal)}
            </span>
            <MetricMeter
              value={latest.swapTotal > 0 ? ((latest.swapUsed ?? 0) / latest.swapTotal) * 100 : 0}
              ariaLabel="Swap"
              compact
            />
          </div>
        ) : undefined
      }
    />
  );

  const diskChartCard = (
    <MetricChartCard
      title={t("monitor.diskIO")}
      value={
        latest
          ? `R ${formatRate(latest.diskReadBps)} · W ${formatRate(latest.diskWriteBps)}`
          : "—"
      }
      subtitle={
        [
          latest?.diskTotal
            ? `${t("monitor.rootDisk")}: ${formatBytes(latest.diskUsed)} / ${formatBytes(latest.diskTotal)} (${formatPercent(latest.diskPct)})`
            : "",
          latest && ((latest.diskReadOps ?? 0) > 0 || (latest.diskWriteOps ?? 0) > 0)
            ? `${t("monitor.iops")}: R ${Math.round(latest.diskReadOps ?? 0)} / W ${Math.round(latest.diskWriteOps ?? 0)}`
            : "",
        ]
          .filter(Boolean)
          .join(" · ") || undefined
      }
      data={diskIOData}
      series={[
        { key: "read", label: t("monitor.diskRead"), color: "var(--timeline-accent)" },
        { key: "write", label: t("monitor.diskWrite"), color: "var(--attention)" },
      ]}
      syncId={MONITOR_SYNC_ID}
      loading={chartLoading}
      valueFormatter={(v) => formatRate(v)}
      yTickFormatter={(v) => formatRate(v)}
      emptyLabel={t("monitor.waitingData")}
      footer={
        latest?.diskTotal ? (
          <div className="flex items-center justify-between gap-3 text-xs">
            <span className="text-muted-foreground">{t("monitor.rootDisk")}</span>
            <MetricMeter
              value={latest.diskPct}
              warn={75}
              crit={90}
              ariaLabel={t("monitor.rootDisk")}
              compact
              className="w-40"
            />
          </div>
        ) : undefined
      }
    />
  );

  const netChartCard = (
    <MetricChartCard
      title={t("monitor.bandwidth")}
      value={
        latest
          ? `↓ ${formatRate(latest.netRxBps)} · ↑ ${formatRate(latest.netTxBps)}`
          : "—"
      }
      subtitle={
        latest && (latest.netRxTotal || latest.netTxTotal)
          ? `${t("monitor.totalTraffic")}: ↓ ${formatBytes(latest.netRxTotal)} / ↑ ${formatBytes(latest.netTxTotal)}`
          : undefined
      }
      data={netData}
      series={[
        { key: "rx", label: t("monitor.netRx"), color: "var(--success)" },
        { key: "tx", label: t("monitor.netTx"), color: "var(--timeline-accent)" },
      ]}
      syncId={MONITOR_SYNC_ID}
      loading={chartLoading}
      valueFormatter={(v) => formatRate(v)}
      yTickFormatter={(v) => formatRate(v)}
      emptyLabel={t("monitor.waitingData")}
    />
  );

  const loadChartCard = loadData.length > 0 ? (
    <MetricChartCard
      title={t("monitor.loadAverage")}
      value={latest?.loadAvg ? latest.loadAvg.map((v) => v.toFixed(2)).join(" / ") : "—"}
      data={loadData}
      series={[
        { key: "l1", label: "1m", color: "var(--timeline-accent)" },
        { key: "l5", label: "5m", color: "var(--success)" },
        { key: "l15", label: "15m", color: "var(--attention)" },
      ]}
      syncId={MONITOR_SYNC_ID}
      valueFormatter={(v) => v.toFixed(2)}
      emptyLabel={t("monitor.waitingData")}
    />
  ) : null;

  const tempChartCard = tempData.length > 0 ? (
    <MetricChartCard
      title={t("monitor.temperature")}
      value={
        latest?.temperatures
          ? `${Math.max(...Object.values(latest.temperatures)).toFixed(1)} °C`
          : "—"
      }
      data={tempData}
      series={tempKeys.map((k, idx) => ({
        key: k,
        label: k,
        color: TEMP_PALETTE[idx % TEMP_PALETTE.length],
      }))}
      syncId={MONITOR_SYNC_ID}
      valueFormatter={(v) => `${v.toFixed(1)} °C`}
      yTickFormatter={(v) => `${Math.round(v)}°`}
      emptyLabel={t("monitor.waitingData")}
    />
  ) : null;

  const batteryChartCard = batteryData.length > 0 ? (
    <MetricChartCard
      title={t("monitor.battery")}
      value={formatPercent(latest?.batteryPct, 0)}
      subtitle={
        [
          latest?.battery?.state || latest?.batteryState || "",
          latest?.battery?.healthPct ? `${t("monitor.batteryHealth")} ${latest.battery.healthPct.toFixed(0)}%` : "",
          latest?.battery?.cycles ? `${latest.battery.cycles} ${t("monitor.batteryCycles")}` : "",
          latest?.battery?.powerW ? `${latest.battery.powerW.toFixed(1)}W` : "",
          latest?.battery?.timeToEmptySec ? formatUptime(latest.battery.timeToEmptySec) : "",
        ]
          .filter(Boolean)
          .join(" · ") || undefined
      }
      data={batteryData}
      series={[{ key: "pct", label: t("monitor.battery"), color: "var(--success)" }]}
      domain={[0, 100]}
      syncId={MONITOR_SYNC_ID}
      valueFormatter={(v) => `${v.toFixed(0)}%`}
      yTickFormatter={(v) => `${Math.round(v)}%`}
      emptyLabel={t("monitor.waitingData")}
    />
  ) : null;

  const gpuChartCard = gpuUsageData.length > 0 ? (
    <MetricChartCard
      title={t("monitor.gpuUsage")}
      value={
        gpuList.length === 1
          ? formatPercent(gpuList[0].usagePct, 0)
          : gpuList.map((g) => formatPercent(g.usagePct, 0)).join(" / ")
      }
      subtitle={gpuList
        .map((g) =>
          [
            g.cores ? `${g.name} (${g.cores}C)` : g.name,
            g.memTotalMB ? `${Math.round(g.memUsedMB ?? 0)}/${Math.round(g.memTotalMB)} MB` : "",
            g.rendererPct || g.tilerPct
              ? `R ${Math.round(g.rendererPct ?? 0)}% · T ${Math.round(g.tilerPct ?? 0)}%`
              : "",
            g.encPct || g.decPct
              ? `Enc ${Math.round(g.encPct ?? 0)}% · Dec ${Math.round(g.decPct ?? 0)}%`
              : "",
            g.tempC ? `${g.tempC.toFixed(0)}°C` : "",
            g.powerW ? `${g.powerW.toFixed(1)}W` : "",
          ]
            .filter(Boolean)
            .join(" · "),
        )
        .filter(Boolean)
        .join(" | ")}
      data={gpuUsageData}
      series={gpuList.map((g, idx) => ({
        key: g.id,
        label: g.name,
        color: TEMP_PALETTE[idx % TEMP_PALETTE.length],
      }))}
      domain={[0, 100]}
      syncId={MONITOR_SYNC_ID}
      valueFormatter={(v) => `${v.toFixed(1)}%`}
      yTickFormatter={(v) => `${Math.round(v)}%`}
      emptyLabel={t("monitor.waitingData")}
    />
  ) : null;

  const gpuVramChartCard = gpuVramData.length > 0 ? (
    <MetricChartCard
      title={t("monitor.gpuVram")}
      value={
        gpuVramList.length === 1
          ? formatPercent(((gpuVramList[0].memUsedMB ?? 0) / gpuVramList[0].memTotalMB!) * 100, 0)
          : gpuVramList
              .map((g) => formatPercent(((g.memUsedMB ?? 0) / g.memTotalMB!) * 100, 0))
              .join(" / ")
      }
      subtitle={gpuVramList
        .map((g) =>
          `${g.name} · ${formatBytes((g.memUsedMB ?? 0) * 1024 * 1024)} / ${formatBytes(g.memTotalMB! * 1024 * 1024)}`,
        )
        .join(" | ")}
      data={gpuVramData}
      series={gpuVramList.map((g, idx) => ({
        key: g.id,
        label: g.name,
        color: TEMP_PALETTE[(idx + 1) % TEMP_PALETTE.length],
      }))}
      domain={[0, 100]}
      syncId={MONITOR_SYNC_ID}
      valueFormatter={(v) => `${v.toFixed(1)}%`}
      yTickFormatter={(v) => `${Math.round(v)}%`}
      emptyLabel={t("monitor.waitingData")}
    />
  ) : null;

  return (
    <SplitPageShell
      storageKey="rdev.monitor.rail"
      selectedDevice={selectedDevice}
      onDevicePick={pickDevice}
    >
      <div className="@container page-workspace overflow-y-auto">
        {!selectedDevice ? (
          <div className="flex min-h-full flex-col">
            <div className="flex h-12 shrink-0 items-center gap-2 border-b border-border-seam px-3 md:hidden">
              <MobileSidebarTrigger />
              <span className="truncate text-sm font-medium text-foreground">
                {t("nav.monitor")}
              </span>
            </div>
            <div className="flex flex-1 p-4">
              <div className="page-empty-card flex flex-col items-center gap-2 text-muted-foreground">
                <Icon name="BarChart" className="size-8 opacity-30" />
                <p className="text-sm">{t("monitor.selectDevice")}</p>
              </div>
            </div>
          </div>
        ) : (
          <div className="page-content-wide">
            <MonitorInfoBar
              leadingSlot={<MobileSidebarTrigger />}
              deviceId={selectedDevice}
              displayName={displayName}
              online={isOnline}
              liveState={liveState}
              os={effectiveOS}
              version={effectiveVersion}
              region={currentDeviceRecord?.region ?? snapshot?.region ?? null}
              lang={lang}
              onEditRegion={() =>
                setRegionTarget({
                  id: selectedDevice,
                  displayName,
                  region: currentDeviceRecord?.region ?? snapshot?.region ?? null,
                })
              }
              onRenameDevice={
                currentDeviceRecord?.deviceIdentity
                  ? () =>
                      setRenameTarget({
                        id: selectedDevice,
                        displayName,
                        deviceIdentity: currentDeviceRecord.deviceIdentity!,
                        online: isOnline,
                      })
                  : undefined
              }
              onOfflineDevice={
                currentDeviceRecord?.deviceIdentity
                  ? () =>
                      setOfflineTarget({
                        id: selectedDevice,
                        displayName,
                        deviceIdentity: currentDeviceRecord.deviceIdentity!,
                        online: isOnline,
                      })
                  : undefined
              }
              profile={profile}
              latest={latest}
              timeRange={timeRange}
              onTimeRangeChange={setTimeRange}
              displayMode={displayMode}
              onDisplayModeChange={handleDisplayModeChange}
              grid={grid}
              onGridChange={handleGridChange}
              paused={paused}
              onTogglePaused={() => setPaused((p) => !p)}
              refreshing={refreshingProfile}
              onRefreshProfile={handleRefreshProfile}
              copied={copiedId === `summary:${selectedDevice}`}
              onCopySummary={copySummary}
              t={t}
            />

            {error && (
              <Card className="border-destructive/40 bg-destructive/5">
                <CardContent role="alert" className="flex items-center gap-2 p-3 text-xs text-destructive-text">
                  <Icon name="AlertCircle" className="size-4 shrink-0" />
                  <span>{error}</span>
                </CardContent>
              </Card>
            )}

            {!loading && !latest && !error && (
              <Card>
                <CardContent className="flex flex-col items-center justify-center gap-2 py-10 text-center text-xs text-muted-foreground">
                  <Icon name="Radio" className="size-6 opacity-40" />
                  <p>{isOnline ? t("monitor.waitingMetrics") : t("monitor.deviceOffline")}</p>
                </CardContent>
              </Card>
            )}

            {displayMode === "tabs" ? (
              <Tabs value={sectionTab} onValueChange={setSectionTab} className="space-y-4">
                <TabsList className="max-w-full justify-start overflow-x-auto scrollbar-none [&>button]:shrink-0">
                  <TabsTrigger value="core">{t("monitor.tabCore")}</TabsTrigger>
                  <TabsTrigger value="disks">{t("monitor.tabDisks")}</TabsTrigger>
                  <TabsTrigger value="network">{t("monitor.tabNetwork")}</TabsTrigger>
                  {hasSensorsOrGpu && (
                    <TabsTrigger value="sensors">{t("monitor.tabSensors")}</TabsTrigger>
                  )}
                  <TabsTrigger value="processes">{t("monitor.tabProcesses")}</TabsTrigger>
                  <TabsTrigger value="hardware">{t("monitor.tabHardware")}</TabsTrigger>
                </TabsList>

                <TabsContent value="core" className="space-y-4">
                  <div className={gridCls}>
                    {cpuChartCard}
                    {memoryChartCard}
                    {loadChartCard}
                  </div>
                </TabsContent>

                <TabsContent value="disks" className="space-y-4">
                  {diskChartCard}
                  <Card>
                    <CardContent className="p-4">
                      <DisksTablePanel disks={latest?.disks} t={t} />
                    </CardContent>
                  </Card>
                </TabsContent>

                <TabsContent value="network" className="space-y-4">
                  {netChartCard}
                  <Card>
                    <CardContent className="p-4">
                      <NetworkTablePanel ifaces={latest?.netIfaces} t={t} />
                    </CardContent>
                  </Card>
                </TabsContent>

                {hasSensorsOrGpu && (
                  <TabsContent value="sensors" className="space-y-4">
                    <div className={gridCls}>
                      {gpuChartCard}
                      {gpuVramChartCard}
                      {tempChartCard}
                      {batteryChartCard}
                    </div>
                  </TabsContent>
                )}

                <TabsContent value="processes">
                  <Card>
                    <CardContent className="p-4">
                      <ProcessesTablePanel
                        deviceId={selectedDevice}
                        processes={processes}
                        icons={processIcons}
                        totalCount={processTotalCount}
                        restricted={processRestricted}
                        loading={processesLoading}
                        error={processesError}
                        online={isOnline}
                        onLoad={loadProcesses}
                        t={t}
                      />
                    </CardContent>
                  </Card>
                </TabsContent>

                <TabsContent value="hardware">
                  <Card>
                    <CardContent className="p-4">
                      <HardwareProfilePanel
                        profile={profile}
                        latest={latest}
                        version={effectiveVersion}
                        connectedAt={snapshot?.connectedAt || currentDeviceRecord?.connectedAt}
                        t={t}
                      />
                    </CardContent>
                  </Card>
                </TabsContent>
              </Tabs>
            ) : (
              <>
                {/* Container-responsive 1/2/3-column Beszel-style chart grid */}
                <div className={gridCls}>
                  {cpuChartCard}
                  {memoryChartCard}
                  {diskChartCard}
                  {netChartCard}
                  {loadChartCard}
                  {gpuChartCard}
                  {gpuVramChartCard}
                  {tempChartCard}
                  {batteryChartCard}
                </div>

                {/* Detail Tables (Disks / Network / Processes / Hardware) */}
                <Card className="min-w-0">
                  <CardContent className="p-4">
                    <Tabs value={activeTab} onValueChange={setActiveTab}>
                      <TabsList className="mb-3 max-w-full justify-start overflow-x-auto scrollbar-none [&>button]:shrink-0">
                        <TabsTrigger value="disks">{t("monitor.tabDisks")}</TabsTrigger>
                        <TabsTrigger value="network">{t("monitor.tabNetwork")}</TabsTrigger>
                        <TabsTrigger value="processes">{t("monitor.tabProcesses")}</TabsTrigger>
                        <TabsTrigger value="hardware">{t("monitor.tabHardware")}</TabsTrigger>
                      </TabsList>
                      <TabsContent value="disks">
                        <DisksTablePanel disks={latest?.disks} t={t} />
                      </TabsContent>
                      <TabsContent value="network">
                        <NetworkTablePanel ifaces={latest?.netIfaces} t={t} />
                      </TabsContent>
                      <TabsContent value="processes">
                        <ProcessesTablePanel
                          deviceId={selectedDevice}
                          processes={processes}
                          icons={processIcons}
                          totalCount={processTotalCount}
                          restricted={processRestricted}
                          loading={processesLoading}
                          error={processesError}
                          online={isOnline}
                          onLoad={loadProcesses}
                          t={t}
                        />
                      </TabsContent>
                      <TabsContent value="hardware">
                        <HardwareProfilePanel
                          profile={profile}
                          latest={latest}
                          version={effectiveVersion}
                          connectedAt={snapshot?.connectedAt || currentDeviceRecord?.connectedAt}
                          t={t}
                        />
                      </TabsContent>
                    </Tabs>
                  </CardContent>
                </Card>
              </>
            )}
          </div>
        )}
      </div>
      <RegionDialog
        target={regionTarget}
        onClose={() => setRegionTarget(null)}
        onSaved={(devId, nextRegion) => {
          if (devId === selectedDevice) {
            setSnapshot((prev) => (prev ? { ...prev, region: nextRegion } : prev));
          }
          refreshDevices();
        }}
      />
      <DeviceRenameDialog
        target={renameTarget}
        onClose={() => setRenameTarget(null)}
        onRenamed={(result) => {
          if (result.oldClientId === selectedDevice && result.newClientId !== selectedDevice) {
            setParams({ device: result.newClientId }, { replace: true });
          } else if (result.oldClientId === selectedDevice) {
            setSnapshot((prev) =>
              prev ? { ...prev, displayName: result.newDisplayName || result.newClientId } : prev,
            );
          }
          refreshDevices();
          window.setTimeout(() => refreshDevices(), 1500);
        }}
      />
      <DeviceOfflineDialog
        target={offlineTarget}
        onClose={() => setOfflineTarget(null)}
        onCompleted={() => {
          refreshDevices();
        }}
      />
    </SplitPageShell>
  );
}
