import { useCallback, useEffect, useRef, useState } from "react";
import {
  inspectDevice,
  type HostProcess,
  type HostProcessDetail,
} from "../../lib/api";
import { useCopy } from "../../lib/clipboard";
import { cn } from "../../lib/utils";
import { Badge } from "../badge";
import { Button } from "../button";
import {
  Dialog,
  DialogContent,
  DialogDescription,
  DialogHeader,
  DialogTitle,
} from "../dialog";
import { Icon } from "../icon";
import { formatBytes, formatPercent, formatRate, formatUptime } from "./format";
import { formatCpuTime, resolveProcessIconSrc } from "./process-tree";

function stateBadgeTone(state?: string): string {
  switch ((state || "").toLowerCase()) {
    case "running":
      return "border-emerald-500/30 bg-emerald-500/10 text-emerald-600 dark:text-emerald-400";
    case "disk":
      return "border-amber-500/30 bg-amber-500/10 text-amber-600 dark:text-amber-400";
    case "zombie":
    case "stopped":
      return "border-destructive/30 bg-destructive/10 text-destructive-text";
    default:
      return "border-border-seam bg-surface-recessed text-muted-foreground";
  }
}

export function ProcessDetailDialog({
  deviceId,
  online,
  initialProcess,
  listIcons,
  onClose,
  t,
}: {
  deviceId: string;
  online: boolean;
  initialProcess: HostProcess | null;
  listIcons?: Record<string, string> | null;
  onClose: () => void;
  t: (k: string) => string;
}) {
  const open = initialProcess !== null;
  const [navStack, setNavStack] = useState<HostProcess[]>([]);
  const [detail, setDetail] = useState<HostProcessDetail | null>(null);
  const [detailIcons, setDetailIcons] = useState<Record<string, string> | null>(null);
  const [loading, setLoading] = useState(false);
  const [error, setError] = useState("");
  const [autoRefresh, setAutoRefresh] = useState(true);
  const [copiedField, copy] = useCopy();
  const abortRef = useRef<AbortController | null>(null);

  useEffect(() => {
    if (initialProcess) {
      setNavStack([initialProcess]);
      setDetail(null);
      setDetailIcons(null);
      setError("");
      setAutoRefresh(true);
    } else {
      setNavStack([]);
      setDetail(null);
      setDetailIcons(null);
      setError("");
    }
  }, [initialProcess]);

  useEffect(() => {
    return () => {
      abortRef.current?.abort();
    };
  }, []);

  const currentSeed = navStack.length > 0 ? navStack[navStack.length - 1] : null;
  const activePid = currentSeed?.pid ?? 0;

  const fetchDetail = useCallback(
    async (pid: number, silent = false) => {
      if (!deviceId || !online || pid <= 0) return;
      abortRef.current?.abort();
      const ctrl = new AbortController();
      abortRef.current = ctrl;
      if (!silent) setLoading(true);
      try {
        const res = await inspectDevice(deviceId, "process_detail", {
          pid,
          signal: ctrl.signal,
        });
        if (ctrl.signal.aborted) return;
        if (res.error) {
          setError(res.error);
        } else if (res.processDetail) {
          setError("");
          setDetail(res.processDetail);
          if (res.icons) {
            setDetailIcons((prev) => ({ ...(prev ?? {}), ...res.icons }));
          }
        }
      } catch (err) {
        if (ctrl.signal.aborted) return;
        setError(err instanceof Error ? err.message : t("common.error"));
      } finally {
        if (!ctrl.signal.aborted) {
          setLoading(false);
        }
      }
    },
    [deviceId, online, t],
  );

  useEffect(() => {
    if (!open || activePid <= 0 || !online) return;
    setDetail(null);
    setError("");
    void fetchDetail(activePid, false);
  }, [open, activePid, online, fetchDetail]);

  useEffect(() => {
    if (!open || !autoRefresh || !online || activePid <= 0) return;
    const timer = window.setInterval(() => {
      void fetchDetail(activePid, true);
    }, 2000);
    return () => window.clearInterval(timer);
  }, [open, autoRefresh, online, activePid, fetchDetail]);

  const handleCopy = (field: string, value?: string) => {
    if (!value) return;
    copy(field, value);
  };

  const navigateToProcess = (proc: HostProcess) => {
    if (proc.pid === activePid) return;
    setNavStack((prev) => [...prev, proc]);
  };

  const navigateBack = () => {
    setNavStack((prev) => (prev.length > 1 ? prev.slice(0, -1) : prev));
  };

  const proc = detail?.process ?? currentSeed;
  const mergedIcons = { ...(listIcons ?? {}), ...(detailIcons ?? {}) };
  const iconSrc = proc ? resolveProcessIconSrc(proc, mergedIcons) : undefined;
  const nowSec = Math.floor(Date.now() / 1000);
  const procUptimeSec =
    proc?.startTime && proc.startTime > 0 && nowSec > proc.startTime
      ? nowSec - proc.startTime
      : 0;
  const fullCmd = detail?.commandFull || proc?.command || "";
  const children = detail?.children ?? [];
  const connections = detail?.connections ?? [];
  const ports = detail?.ports ?? [];
  const awakeReasons = detail?.awakeReasons ?? [];

  return (
    <Dialog open={open} onOpenChange={(next) => { if (!next) onClose(); }}>
      <DialogContent className="flex max-h-[85vh] w-full max-w-3xl flex-col gap-0 overflow-hidden p-0">
        <DialogHeader className="border-b border-border-seam px-5 py-4">
          <div className="flex items-start justify-between gap-3 pr-7">
            <div className="flex min-w-0 items-start gap-2.5">
              {navStack.length > 1 && (
                <Button
                  type="button"
                  variant="ghost"
                  size="sm"
                  onClick={navigateBack}
                  className="-ml-1.5 mt-0.5 h-7 w-7 shrink-0 p-0"
                  aria-label={t("common.back")}
                >
                  <Icon name="ArrowLeft" className="size-4" />
                </Button>
              )}
              {iconSrc ? (
                <img
                  src={iconSrc}
                  alt=""
                  className="mt-0.5 size-7 shrink-0 rounded-sm object-contain"
                />
              ) : (
                <div className="mt-0.5 flex size-7 shrink-0 items-center justify-center rounded-sm border border-border-seam bg-surface-recessed">
                  <Icon name="Terminal" className="size-4 text-muted-foreground" />
                </div>
              )}
              <div className="min-w-0">
                <DialogTitle className="flex flex-wrap items-center gap-2 text-sm font-semibold">
                  <span className="truncate">{proc?.appName || proc?.name || `PID ${activePid}`}</span>
                  <span className="font-mono text-xs font-normal text-muted-foreground tabular-nums">
                    PID {activePid}
                  </span>
                  {proc?.state && (
                    <Badge variant="outline" className={cn("h-5 px-1.5 text-2xs font-medium", stateBadgeTone(proc.state))}>
                      {proc.state}
                    </Badge>
                  )}
                  {proc?.isHelper && (
                    <Badge variant="outline" className="h-5 px-1.5 text-2xs font-normal text-muted-foreground">
                      Helper
                    </Badge>
                  )}
                  {proc?.restricted && (
                    <Badge variant="outline" className="h-5 px-1.5 text-2xs font-normal text-amber-600 dark:text-amber-400">
                      {t("monitor.restricted")}
                    </Badge>
                  )}
                </DialogTitle>
                <DialogDescription className="mt-0.5 truncate text-xs text-muted-foreground">
                  {proc?.appName && proc.appName !== proc.name
                    ? `${proc.name}${proc.user ? ` · ${proc.user}` : ""}`
                    : proc?.user || t("monitor.processDetail")}
                </DialogDescription>
              </div>
            </div>
            <div className="flex shrink-0 items-center gap-1.5">
              <Button
                type="button"
                variant="outline"
                size="sm"
                className="h-7 gap-1 px-2 text-xs"
                disabled={!online}
                onClick={() => setAutoRefresh((prev) => !prev)}
                aria-label={autoRefresh ? t("monitor.pauseLive") : t("monitor.resumeLive")}
              >
                <Icon name={autoRefresh ? "Pause" : "Play"} className="size-3" />
                <span className="hidden sm:inline">
                  {autoRefresh ? t("monitor.live") : t("monitor.paused")}
                </span>
              </Button>
              <Button
                type="button"
                variant="outline"
                size="sm"
                className="h-7 w-7 p-0"
                disabled={!online || loading}
                onClick={() => activePid > 0 && void fetchDetail(activePid, false)}
                aria-label={t("files.refresh")}
              >
                <Icon name="Refresh" className={cn("size-3.5", loading && "animate-spin motion-reduce:animate-none")} />
              </Button>
            </div>
          </div>
        </DialogHeader>

        <div className="flex-1 space-y-4 overflow-y-auto px-5 py-4">
          {error && (
            <div role="alert" className="rounded-md border border-destructive/30 bg-destructive/10 px-3 py-2 text-xs text-destructive-text">
              {error}
            </div>
          )}

          {/* Resource KPI cards */}
          {proc && (
            <div className="grid grid-cols-2 gap-2.5 sm:grid-cols-4">
              <div className="rounded-md border border-border-seam bg-surface-recessed/60 p-2.5">
                <div className="text-2xs text-muted-foreground">CPU</div>
                <div className="mt-0.5 font-mono text-sm font-semibold tabular-nums text-foreground">
                  {formatPercent(proc.cpuPct)}
                </div>
                {proc.cpuTimeSec !== undefined && proc.cpuTimeSec > 0 && (
                  <div className="mt-0.5 font-mono text-2xs text-muted-foreground tabular-nums">
                    {t("monitor.cpuTime")}: {formatCpuTime(proc.cpuTimeSec)}
                  </div>
                )}
              </div>

              <div className="rounded-md border border-border-seam bg-surface-recessed/60 p-2.5">
                <div className="text-2xs text-muted-foreground">{t("monitor.memory")}</div>
                <div className="mt-0.5 font-mono text-sm font-semibold tabular-nums text-foreground">
                  {formatBytes(proc.memBytes)}
                </div>
                <div className="mt-0.5 font-mono text-2xs text-muted-foreground tabular-nums">
                  {formatPercent(proc.memPct)}
                  {detail?.memVms ? ` · VMS ${formatBytes(detail.memVms)}` : ""}
                </div>
              </div>

              <div className="rounded-md border border-border-seam bg-surface-recessed/60 p-2.5">
                <div className="text-2xs text-muted-foreground">{t("monitor.diskIO")}</div>
                <div className="mt-0.5 font-mono text-xs font-semibold tabular-nums text-foreground">
                  R {formatRate(proc.diskReadBps ?? 0)}
                </div>
                <div className="mt-0.5 font-mono text-2xs text-muted-foreground tabular-nums">
                  W {formatRate(proc.diskWriteBps ?? 0)}
                  {(detail?.diskReadTotal || detail?.diskWriteTotal) ? (
                    <span> · Σ {formatBytes((detail.diskReadTotal ?? 0) + (detail.diskWriteTotal ?? 0))}</span>
                  ) : null}
                </div>
              </div>

              <div className="rounded-md border border-border-seam bg-surface-recessed/60 p-2.5">
                <div className="text-2xs text-muted-foreground">
                  {proc.gpuPct ? "GPU / " : ""}{t("monitor.threads")}
                </div>
                <div className="mt-0.5 font-mono text-sm font-semibold tabular-nums text-foreground">
                  {proc.gpuPct ? `${formatPercent(proc.gpuPct)} · ` : ""}
                  {proc.threads || "—"}
                </div>
                <div className="mt-0.5 font-mono text-2xs text-muted-foreground tabular-nums">
                  {detail?.openFds ? `${t("monitor.openFds")}: ${detail.openFds}` : `${t("monitor.childProcesses")}: ${children.length}`}
                </div>
              </div>
            </div>
          )}

          {/* Awake / Sleep prevention assertions */}
          {awakeReasons.length > 0 && (
            <div className="rounded-md border border-amber-500/30 bg-amber-500/10 px-3 py-2">
              <div className="flex items-center gap-1.5 text-xs font-medium text-amber-700 dark:text-amber-300">
                <Icon name="Zap" className="size-3.5" />
                <span>{t("monitor.preventingSleep")}</span>
              </div>
              <ul className="mt-1 space-y-0.5 font-mono text-2xs text-amber-800/90 dark:text-amber-200/90">
                {awakeReasons.map((reason) => (
                  <li key={reason}>{reason}</li>
                ))}
              </ul>
            </div>
          )}

          {/* Metadata grid */}
          {proc && (
            <section className="space-y-2">
              <h4 className="text-xs font-semibold text-foreground">{t("monitor.processMetadata")}</h4>
              <dl className="grid grid-cols-1 gap-x-5 gap-y-2.5 rounded-md border border-border-seam p-3 sm:grid-cols-2">
                <div>
                  <dt className="text-2xs text-muted-foreground">{t("monitor.parentProcess")}</dt>
                  <dd className="mt-0.5 text-xs">
                    {detail?.parent ? (
                      <button
                        type="button"
                        onClick={() => navigateToProcess(detail.parent!)}
                        className="inline-flex cursor-pointer items-center gap-1.5 font-mono text-xs text-primary hover:underline"
                      >
                        <span>{detail.parent.appName || detail.parent.name}</span>
                        <span className="text-muted-foreground">({detail.parent.pid})</span>
                      </button>
                    ) : proc.ppid ? (
                      <span className="font-mono text-xs text-foreground tabular-nums">PID {proc.ppid}</span>
                    ) : (
                      <span className="text-muted-foreground">—</span>
                    )}
                  </dd>
                </div>

                <div>
                  <dt className="text-2xs text-muted-foreground">{t("monitor.user")} / Nice</dt>
                  <dd className="mt-0.5 font-mono text-xs text-foreground">
                    {proc.user || "—"}
                    {proc.nice !== undefined && proc.nice !== 0 ? ` · nice ${proc.nice}` : ""}
                  </dd>
                </div>

                <div>
                  <dt className="text-2xs text-muted-foreground">{t("monitor.startedAt")}</dt>
                  <dd className="mt-0.5 font-mono text-xs text-foreground tabular-nums">
                    {proc.startTime ? (
                      <>
                        {new Date(proc.startTime * 1000).toLocaleString()}
                        {procUptimeSec > 0 ? ` (${formatUptime(procUptimeSec)})` : ""}
                      </>
                    ) : (
                      "—"
                    )}
                  </dd>
                </div>

                <div>
                  <dt className="text-2xs text-muted-foreground">{t("monitor.listeningPorts")}</dt>
                  <dd className="mt-0.5 flex flex-wrap items-center gap-1">
                    {ports.length > 0 ? (
                      ports.map((port) => (
                        <Badge key={port} variant="outline" className="h-5 px-1.5 font-mono text-2xs tabular-nums">
                          :{port}
                        </Badge>
                      ))
                    ) : (
                      <span className="text-xs text-muted-foreground">—</span>
                    )}
                  </dd>
                </div>

                {proc.exe && (
                  <div className="sm:col-span-2">
                    <div className="flex items-center justify-between gap-2">
                      <dt className="text-2xs text-muted-foreground">{t("monitor.executable")}</dt>
                      <button
                        type="button"
                        onClick={() => handleCopy("exe", proc.exe)}
                        className="inline-flex cursor-pointer items-center gap-1 text-2xs text-muted-foreground hover:text-foreground"
                      >
                        <Icon name={copiedField === "exe" ? "Check" : "Copy"} className="size-3" />
                        <span>{copiedField === "exe" ? t("common.copied") : t("common.copy")}</span>
                      </button>
                    </div>
                    <dd className="mt-0.5 break-all font-mono text-2xs text-foreground">{proc.exe}</dd>
                  </div>
                )}

                {detail?.cwd && (
                  <div className="sm:col-span-2">
                    <div className="flex items-center justify-between gap-2">
                      <dt className="text-2xs text-muted-foreground">{t("monitor.workingDir")}</dt>
                      <button
                        type="button"
                        onClick={() => handleCopy("cwd", detail.cwd)}
                        className="inline-flex cursor-pointer items-center gap-1 text-2xs text-muted-foreground hover:text-foreground"
                      >
                        <Icon name={copiedField === "cwd" ? "Check" : "Copy"} className="size-3" />
                        <span>{copiedField === "cwd" ? t("common.copied") : t("common.copy")}</span>
                      </button>
                    </div>
                    <dd className="mt-0.5 break-all font-mono text-2xs text-foreground">{detail.cwd}</dd>
                  </div>
                )}

                {fullCmd && (
                  <div className="sm:col-span-2">
                    <div className="flex items-center justify-between gap-2">
                      <dt className="text-2xs text-muted-foreground">{t("monitor.commandLine")}</dt>
                      <button
                        type="button"
                        onClick={() => handleCopy("cmd", fullCmd)}
                        className="inline-flex cursor-pointer items-center gap-1 text-2xs text-muted-foreground hover:text-foreground"
                      >
                        <Icon name={copiedField === "cmd" ? "Check" : "Copy"} className="size-3" />
                        <span>{copiedField === "cmd" ? t("common.copied") : t("common.copy")}</span>
                      </button>
                    </div>
                    <dd className="mt-1 max-h-28 overflow-y-auto break-all rounded-sm bg-surface-recessed p-2 font-mono text-2xs text-foreground">
                      {fullCmd}
                    </dd>
                  </div>
                )}
              </dl>
            </section>
          )}

          {/* Direct child processes */}
          <section className="space-y-2">
            <div className="flex items-center justify-between">
              <h4 className="text-xs font-semibold text-foreground">
                {t("monitor.childProcesses")} ({children.length})
              </h4>
            </div>
            {children.length === 0 ? (
              <p className="rounded-md border border-dashed border-border-seam px-3 py-3 text-xs text-muted-foreground">
                {loading && !detail ? t("common.loading") : t("monitor.noChildProcesses")}
              </p>
            ) : (
              <div className="max-h-52 overflow-y-auto rounded-md border border-border-seam">
                <table className="w-full text-left text-xs">
                  <thead className="sticky top-0 border-b border-border-seam bg-surface-recessed text-2xs text-muted-foreground">
                    <tr>
                      <th className="px-2.5 py-1.5 font-medium">PID</th>
                      <th className="px-2.5 py-1.5 font-medium">{t("monitor.processName")}</th>
                      <th className="hidden px-2.5 py-1.5 text-right font-medium sm:table-cell">{t("monitor.threads")}</th>
                      <th className="px-2.5 py-1.5 text-right font-medium">CPU</th>
                      <th className="px-2.5 py-1.5 text-right font-medium">{t("monitor.memory")}</th>
                    </tr>
                  </thead>
                  <tbody className="divide-y divide-border-seam/60">
                    {children.map((child) => {
                      const childIcon = resolveProcessIconSrc(child, mergedIcons);
                      return (
                        <tr
                          key={child.pid}
                          onClick={() => navigateToProcess(child)}
                          className="cursor-pointer transition-colors hover:bg-surface-recessed/80"
                        >
                          <td className="px-2.5 py-1.5 font-mono text-2xs tabular-nums text-muted-foreground">
                            {child.pid}
                          </td>
                          <td className="max-w-xs px-2.5 py-1.5">
                            <div className="flex items-center gap-1.5">
                              {childIcon ? (
                                <img src={childIcon} alt="" className="size-3.5 shrink-0 rounded-xs object-contain" />
                              ) : (
                                <Icon name="Terminal" className="size-3.5 shrink-0 text-muted-foreground/60" />
                              )}
                              <span className="truncate font-medium text-foreground">{child.name}</span>
                              {child.isHelper && (
                                <Badge variant="outline" className="h-4 px-1 text-[10px] font-normal text-muted-foreground">
                                  Helper
                                </Badge>
                              )}
                            </div>
                          </td>
                          <td className="hidden px-2.5 py-1.5 text-right font-mono text-2xs tabular-nums text-muted-foreground sm:table-cell">
                            {child.threads || "—"}
                          </td>
                          <td className="px-2.5 py-1.5 text-right font-mono text-2xs tabular-nums">
                            {formatPercent(child.cpuPct)}
                          </td>
                          <td className="px-2.5 py-1.5 text-right font-mono text-2xs tabular-nums text-muted-foreground">
                            {formatBytes(child.memBytes)}
                          </td>
                        </tr>
                      );
                    })}
                  </tbody>
                </table>
              </div>
            )}
          </section>

          {/* Network connections / listening sockets */}
          <section className="space-y-2">
            <h4 className="text-xs font-semibold text-foreground">
              {t("monitor.processConnections")} ({connections.length})
            </h4>
            {connections.length === 0 ? (
              <p className="rounded-md border border-dashed border-border-seam px-3 py-3 text-xs text-muted-foreground">
                {loading && !detail ? t("common.loading") : t("monitor.noProcessConnections")}
              </p>
            ) : (
              <div className="max-h-52 overflow-y-auto rounded-md border border-border-seam">
                <table className="w-full text-left text-xs">
                  <thead className="sticky top-0 border-b border-border-seam bg-surface-recessed text-2xs text-muted-foreground">
                    <tr>
                      <th className="px-2.5 py-1.5 font-medium">{t("monitor.proto")}</th>
                      <th className="px-2.5 py-1.5 font-medium">{t("monitor.localAddress")}</th>
                      <th className="px-2.5 py-1.5 font-medium">{t("monitor.remoteAddress")}</th>
                      <th className="px-2.5 py-1.5 text-right font-medium">{t("monitor.state")}</th>
                    </tr>
                  </thead>
                  <tbody className="divide-y divide-border-seam/60 font-mono text-2xs">
                    {connections.map((conn, idx) => (
                      <tr key={`${conn.proto}-${conn.localAddr}-${conn.remoteAddr || ""}-${idx}`}>
                        <td className="px-2.5 py-1.5 uppercase text-muted-foreground">{conn.proto}</td>
                        <td className="break-all px-2.5 py-1.5 text-foreground">{conn.localAddr}</td>
                        <td className="break-all px-2.5 py-1.5 text-muted-foreground">{conn.remoteAddr || "—"}</td>
                        <td className="px-2.5 py-1.5 text-right">
                          {conn.state ? (
                            <Badge variant="outline" className="h-4 px-1 text-[10px] font-normal">
                              {conn.state}
                            </Badge>
                          ) : (
                            "—"
                          )}
                        </td>
                      </tr>
                    ))}
                  </tbody>
                </table>
              </div>
            )}
          </section>
        </div>
      </DialogContent>
    </Dialog>
  );
}
