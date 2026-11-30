import {
  useCallback,
  useContext,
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
import { MobileNavContext } from "../shell/AppShell";
import { Button } from "../components/button";
import { Card, CardContent } from "../components/card";
import { COARSE_POINTER_HEADER_ICON_BUTTON_CLASS } from "../components/coarse-pointer-sizing";
import { DeviceRail } from "../components/device-rail";
import { Icon } from "../components/icon";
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
} from "../components/monitor/format";
import {
  MonitorInfoBar,
  type MonitorDisplayMode,
  type MonitorTimeRange,
} from "../components/monitor/info-bar";
import { MetricMeter } from "../components/monitor/metric-meter";

const GRID_PREF_KEY = "rdev.monitor.grid";
const DISPLAY_MODE_PREF_KEY = "rdev.monitor.displayMode";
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
  const { t } = useI18n();
  const { devices } = useDevices();
  const { open: openMobileNav, close: closeMobileNav } = useContext(MobileNavContext);
  const [params, setParams] = useSearchParams();
  const [copiedId, copy] = useCopy();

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
      closeMobileNav();
    },
    [setParams, closeMobileNav],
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
    setProcessesError("");
    setError("");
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
    if (!selectedDevice || !isOnline || paused) return;
    if (typeof EventSource === "undefined") return;

    const es = new EventSource(
      authURL(`/api/telemetry/stream?device=${encodeURIComponent(selectedDevice)}`),
    );

    const onProfile = (ev: Event) => {
      try {
        const next = JSON.parse((ev as MessageEvent).data) as HostProfile;
        setProfile(next);
      } catch {
        /* ignore malformed frame */
      }
    };
    const onMetrics = (ev: Event) => {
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
      setSnapshot((prev) => (prev ? { ...prev, online: false } : prev));
      es.close();
    };

    es.addEventListener("profile", onProfile);
    es.addEventListener("metrics", onMetrics);
    es.addEventListener("offline", onOffline);
    return () => {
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
    const keys = new Set<string>();
    for (const s of chartSamples) {
      if (s.temperatures) {
        for (const k of Object.keys(s.temperatures)) keys.add(k);
      }
    }
    return [...keys].slice(0, 4);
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

  const currentDeviceRecord = devices.find((d) => d.id === selectedDevice);
  const displayName =
    snapshot?.displayName || currentDeviceRecord?.displayName || selectedDevice || t("nav.monitor");
  const effectiveOS = profile?.os || snapshot?.os || currentDeviceRecord?.os;
  const effectiveVersion = snapshot?.version || currentDeviceRecord?.version;

  const copySummary = useCallback(() => {
    const text = formatSystemSummaryText(displayName, profile, latest);
    copy(`summary:${selectedDevice}`, text);
  }, [copy, displayName, profile, latest, selectedDevice]);

  const TEMP_PALETTE = ["var(--timeline-accent)", "var(--attention)", "var(--destructive)", "var(--success)"];
  const gridCls = cn("grid gap-4", grid ? "xl:grid-cols-2" : "grid-cols-1");
  const hasSensorsOrGpu = tempData.length > 0 || batteryData.length > 0 || gpuUsageData.length > 0;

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
        (latest?.cpuBreakdown?.length || latest?.cpuPerCore?.length) ? (
          <Button
            variant="ghost"
            size="sm"
            className="h-7 px-2 text-xs text-muted-foreground"
            onClick={() => setShowCpuDetail((v) => !v)}
          >
            {showCpuDetail ? t("monitor.hideDetails") : t("monitor.cpuDetails")}
          </Button>
        ) : undefined
      }
      data={cpuData}
      series={[{ key: "cpu", label: "CPU", color: "var(--timeline-accent)" }]}
      domain={[0, 100]}
      valueFormatter={(v) => `${v.toFixed(1)}%`}
      yTickFormatter={(v) => `${Math.round(v)}%`}
      emptyLabel={t("monitor.waitingData")}
      footer={showCpuDetail ? <CpuBreakdownDetail latest={latest} t={t} /> : undefined}
    />
  );

  const memoryChartCard = (
    <MetricChartCard
      title={t("monitor.memoryUsage")}
      value={formatPercent(latest?.memPct)}
      subtitle={
        latest?.memTotal
          ? `${formatBytes(latest.memUsed)} / ${formatBytes(latest.memTotal)}${latest.memBuffCache ? ` · ${t("monitor.cache")} ${formatBytes(latest.memBuffCache)}` : ""}`
          : undefined
      }
      data={memData}
      series={[
        { key: "used", label: t("monitor.used"), color: "var(--success)", stackId: "mem" },
        { key: "cache", label: t("monitor.cache"), color: "var(--timeline-accent)", stackId: "mem" },
      ]}
      domain={[0, latest?.memTotal || "auto"]}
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
          : "-"
      }
      subtitle={
        latest?.diskTotal
          ? `${t("monitor.rootDisk")}: ${formatBytes(latest.diskUsed)} / ${formatBytes(latest.diskTotal)} (${formatPercent(latest.diskPct)})`
          : undefined
      }
      data={diskIOData}
      series={[
        { key: "read", label: t("monitor.diskRead"), color: "var(--timeline-accent)" },
        { key: "write", label: t("monitor.diskWrite"), color: "var(--attention)" },
      ]}
      valueFormatter={(v) => formatRate(v)}
      yTickFormatter={(v) => formatRate(v)}
      emptyLabel={t("monitor.waitingData")}
      footer={
        latest?.diskTotal ? (
          <div className="flex items-center justify-between gap-3 text-xs">
            <span className="text-muted-foreground">{t("monitor.rootDisk")}</span>
            <MetricMeter value={latest.diskPct} warn={75} crit={90} compact className="w-40" />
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
          : "-"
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
      valueFormatter={(v) => formatRate(v)}
      yTickFormatter={(v) => formatRate(v)}
      emptyLabel={t("monitor.waitingData")}
    />
  );

  const loadChartCard = loadData.length > 0 ? (
    <MetricChartCard
      title={t("monitor.loadAverage")}
      value={latest?.loadAvg ? latest.loadAvg.map((v) => v.toFixed(2)).join(" / ") : "-"}
      data={loadData}
      series={[
        { key: "l1", label: "1m", color: "var(--timeline-accent)" },
        { key: "l5", label: "5m", color: "var(--success)" },
        { key: "l15", label: "15m", color: "var(--attention)" },
      ]}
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
          : "-"
      }
      data={tempData}
      series={tempKeys.map((k, idx) => ({
        key: k,
        label: k,
        color: TEMP_PALETTE[idx % TEMP_PALETTE.length],
      }))}
      valueFormatter={(v) => `${v.toFixed(1)} °C`}
      yTickFormatter={(v) => `${Math.round(v)}°`}
      emptyLabel={t("monitor.waitingData")}
    />
  ) : null;

  const batteryChartCard = batteryData.length > 0 ? (
    <MetricChartCard
      title={t("monitor.battery")}
      value={formatPercent(latest?.batteryPct, 0)}
      subtitle={latest?.batteryState || undefined}
      data={batteryData}
      series={[{ key: "pct", label: t("monitor.battery"), color: "var(--success)" }]}
      domain={[0, 100]}
      valueFormatter={(v) => `${v.toFixed(0)}%`}
      yTickFormatter={(v) => `${Math.round(v)}%`}
      emptyLabel={t("monitor.waitingData")}
    />
  ) : null;

  const gpuChartCard = gpuUsageData.length > 0 ? (
    <MetricChartCard
      title="GPU"
      value={gpuList.map((g) => `${g.name}: ${formatPercent(g.usagePct, 0)}`).join(" · ")}
      subtitle={gpuList
        .map((g) =>
          [
            g.memTotalMB ? `${Math.round(g.memUsedMB ?? 0)}/${Math.round(g.memTotalMB)} MB` : "",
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
      valueFormatter={(v) => `${v.toFixed(1)}%`}
      yTickFormatter={(v) => `${Math.round(v)}%`}
      emptyLabel={t("monitor.waitingData")}
    />
  ) : null;

  return (
    <div className="flex h-full min-h-0 flex-row overflow-hidden">
      <aside className="hidden w-60 shrink-0 border-r border-border-seam md:block">
        <DeviceRail selectedDevice={selectedDevice} onPick={pickDevice} />
      </aside>

      <div className="flex min-h-0 min-w-0 flex-1 flex-col overflow-hidden">
        {/* Compact mobile header with drawer trigger */}
        <div className="flex h-12 shrink-0 items-center gap-2 border-b border-border-seam px-3 md:hidden">
          <Button
            variant="ghost"
            size="icon"
            aria-label={t("rail.devices")}
            className={COARSE_POINTER_HEADER_ICON_BUTTON_CLASS}
            onClick={() =>
              openMobileNav(<DeviceRail selectedDevice={selectedDevice} onPick={pickDevice} />)
            }
          >
            <Icon name="Menu" className="size-4.5" />
          </Button>
          <span className="min-w-0 flex-1 truncate text-sm font-medium text-foreground">
            {displayName}
          </span>
        </div>

        <div className="min-h-0 flex-1 overflow-y-auto p-3 sm:p-4">
          {!selectedDevice ? (
            <div className="flex h-full min-h-64 flex-col items-center justify-center gap-2 text-center text-muted-foreground">
              <Icon name="BarChart" className="size-8 opacity-30" />
              <p className="text-sm">{t("monitor.selectDevice")}</p>
            </div>
          ) : (
            <div className="mx-auto flex w-full max-w-7xl flex-col gap-4">
              <MonitorInfoBar
                deviceId={selectedDevice}
                displayName={displayName}
                online={isOnline}
                os={effectiveOS}
                version={effectiveVersion}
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
                  <CardContent className="flex items-center gap-2 p-3 text-xs text-destructive-text">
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
                  <TabsList className="flex flex-wrap">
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
                        {tempChartCard}
                        {batteryChartCard}
                        {gpuChartCard}
                      </div>
                    </TabsContent>
                  )}

                  <TabsContent value="processes">
                    <Card>
                      <CardContent className="p-4">
                        <ProcessesTablePanel
                          processes={processes}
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
                  {/* Beszel-style responsive 2-column chart grid */}
                  <div className={gridCls}>
                    {cpuChartCard}
                    {memoryChartCard}
                    {diskChartCard}
                    {netChartCard}
                    {loadChartCard}
                    {tempChartCard}
                    {batteryChartCard}
                    {gpuChartCard}
                  </div>

                  {/* Detail Tables (Disks / Network / Processes / Hardware) */}
                  <Card className="min-w-0">
                    <CardContent className="p-4">
                      <Tabs value={activeTab} onValueChange={setActiveTab}>
                        <TabsList className="mb-3">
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
                            processes={processes}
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
      </div>
    </div>
  );
}
