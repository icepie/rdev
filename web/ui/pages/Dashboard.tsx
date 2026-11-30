import { legacyWindowsBootstrap } from "../lib/windows-bootstrap";
import {
  useCallback,
  useContext,
  useEffect,
  useMemo,
  useState,
  type ReactNode,
} from "react";
import { Link } from "react-router-dom";
import { MobileNavContext } from "../shell/AppShell";
import { useI18n } from "../lib/i18n";
import { useDevices } from "../lib/devices";
import { apiFetch, apiJSON, type DeviceInfo } from "../lib/api";
import { cn } from "../lib/utils";
import { Button } from "../components/button";
import { Input } from "../components/input";
import { Card, CardContent, CardHeader, CardTitle } from "../components/card";
import { Badge } from "../components/badge";
import {
  Table,
  TableBody,
  TableCell,
  TableHead,
  TableHeader,
  TableRow,
} from "../components/table";
import { Tabs, TabsContent, TabsList, TabsTrigger } from "../components/tabs";
import {
  DropdownMenu,
  DropdownMenuContent,
  DropdownMenuItem,
  DropdownMenuTrigger,
} from "../components/dropdown-menu";
import {
  Tooltip,
  TooltipContent,
  TooltipTrigger,
} from "../components/tooltip";
import { Icon } from "../components/icon";
import { OsIcon } from "../components/os-icon";
import { CodeBlock } from "../components/code-block";
import { Switch } from "../components/switch";
import { MetricMeter } from "../components/monitor/metric-meter";
import { formatRate, formatUptime } from "../components/monitor/format";
import { useCopy } from "../lib/clipboard";
import { COARSE_POINTER_HEADER_ICON_BUTTON_CLASS } from "../components/coarse-pointer-sizing";

/* ── Server endpoint helpers (ported from web/index.html) ── */

const H = location.host;
const SSH_HOST = location.hostname;
const isHTTPS = location.protocol === "https:";
const WS = isHTTPS ? "wss://" : "ws://";
const HTTP = isHTTPS ? "https://" : "http://";

interface ServerConfig {
  sshPort?: string;
  tcpPort?: string;
  kcpPort?: string;
  vncAddr?: string;
  proxyAddr?: string;
}

interface DesktopCaps {
  platform?: string;
  displayServer?: string;
  supported?: boolean;
  backends?: string[];
  reason?: string;
}

type ClientFlavor = "go" | "rs";
type DeviceViewMode = "table" | "grid";
type DeviceSortKey = "default" | "name" | "cpu" | "memory" | "disk" | "net" | "connected";

const DASHBOARD_VIEW_KEY = "rdev.dashboard.viewMode";

function shellQuote(value: string): string {
  return `'${value.replaceAll("'", "'\\''")}'`;
}

function vncDisplayAddr(addr: string): string {
  if (!addr) return "";
  const host = location.hostname || H.split(":")[0];
  if (addr.startsWith("0.0.0.0:") || addr.startsWith(":"))
    return host + ":" + addr.split(":").pop();
  if (addr.startsWith("[::]:")) return host + ":" + addr.slice(5);
  return addr;
}

function randomPassword(): string {
  const alphabet =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  const bytes = crypto.getRandomValues(new Uint8Array(16));
  return Array.from(bytes, (byte) => alphabet[byte & 63]).join("");
}

function ago(iso: string, t: (k: string, v?: Record<string, string | number>) => string): string {
  const s = Math.floor((Date.now() - new Date(iso).getTime()) / 1000);
  if (s < 60) return t("common.justNow");
  if (s < 3600) return t("common.minutesAgo", { n: Math.floor(s / 60) });
  if (s < 86400) return t("common.hoursAgo", { n: Math.floor(s / 3600) });
  return t("common.daysAgo", { n: Math.floor(s / 86400) });
}

/* ── Copy buttons with transient check feedback ── */

function CopyButton({
  id,
  text,
  label,
  copiedLabel,
  copiedId,
  onCopy,
}: {
  id: string;
  text: string;
  label: string;
  copiedLabel: string;
  copiedId: string | null;
  onCopy: (id: string, text: string) => void;
}) {
  const ok = copiedId === id;
  return (
    <Button
      variant="outline"
      size="sm"
      className={cn("shrink-0", ok && "border-success text-success-foreground")}
      aria-label={ok ? copiedLabel : label}
      onClick={() => onCopy(id, text)}
    >
      <span className="inline-grid items-center justify-items-center">
        <span className={cn("col-start-1 row-start-1", ok && "invisible")}>{label}</span>
        {ok && <Icon name="Check" className="col-start-1 row-start-1" />}
      </span>
    </Button>
  );
}

function CmdGroup({
  label,
  icon,
  cmd,
  cmdId,
  copiedId,
  onCopy,
  onCopyRandom,
  t,
}: {
  label: string;
  icon?: string;
  cmd: string;
  cmdId: string;
  copiedId: string | null;
  onCopy: (id: string, text: string) => void;
  onCopyRandom?: (id: string, text: string) => void;
  t: (k: string) => string;
}) {
  return (
    <div className="mb-4 last:mb-0">
      <div className="mb-1.5 flex items-center gap-1.5 text-xs text-muted-foreground">
        {icon && <Icon name={icon} className="size-3.5" />}
        <span>{label}</span>
      </div>
      <div className="flex flex-col gap-2 sm:flex-row sm:items-center">
        <CodeBlock className="min-w-0 flex-1">{cmd}</CodeBlock>
        <div className="flex shrink-0 flex-wrap gap-2">
          <CopyButton
            id={cmdId}
            text={cmd}
            label={t("common.copy")}
            copiedLabel={t("common.copied")}
            copiedId={copiedId}
            onCopy={onCopy}
          />
          {onCopyRandom && (
            <CopyButton
              id={cmdId + ":rp"}
              text={cmd}
              label={t("index.copyRandomPassword")}
              copiedLabel={t("common.copied")}
              copiedId={copiedId}
              onCopy={onCopyRandom}
            />
          )}
        </div>
      </div>
    </div>
  );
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
  let text: string;
  let ready = false;
  if (d.gpuDesktop) {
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
        "border-transparent",
        ready
          ? "bg-success/15 text-success-foreground"
          : "bg-attention/15 text-warning-text",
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

/* ── Page ── */

export function DashboardPage() {
  const { t } = useI18n();
  const { open: openMobileNav } = useContext(MobileNavContext);
  const { devices, loading: devicesLoading, error: devicesError, refresh: refreshDevices } = useDevices();
  const [deviceQuery, setDeviceQuery] = useState("");
  const [viewMode, setViewMode] = useState<DeviceViewMode>(() => {
    try {
      return localStorage.getItem(DASHBOARD_VIEW_KEY) === "grid" ? "grid" : "table";
    } catch {
      return "table";
    }
  });
  const [sortKey, setSortKey] = useState<DeviceSortKey>("default");
  const [sortDesc, setSortDesc] = useState(false);

  const handleViewMode = (mode: DeviceViewMode) => {
    setViewMode(mode);
    try {
      localStorage.setItem(DASHBOARD_VIEW_KEY, mode);
    } catch {
      /* ignore storage errors */
    }
  };

  const toggleSort = (key: DeviceSortKey) => {
    if (sortKey === key) {
      setSortDesc((prev) => !prev);
    } else {
      setSortKey(key);
      setSortDesc(key === "cpu" || key === "memory" || key === "disk" || key === "net");
    }
  };

  /* Beszel-style foreground live meter refresh (every 5s while tab visible). */
  useEffect(() => {
    if (devices.length === 0) return;
    const timer = window.setInterval(() => {
      if (typeof document !== "undefined" && document.visibilityState === "hidden") return;
      refreshDevices();
    }, 5000);
    return () => window.clearInterval(timer);
  }, [devices.length, refreshDevices]);

  const [cfg, setCfg] = useState<Required<ServerConfig>>({
    sshPort: "2222",
    tcpPort: "8081",
    kcpPort: "8082",
    vncAddr: "",
    proxyAddr: "",
  });
  const [flavor, setFlavor] = useState<ClientFlavor>("go");
  const [serverOnly, setServerOnly] = useState(false);
  const [installTab, setInstallTab] = useState("linux");
  const [androidTrying, setAndroidTrying] = useState(false);
  const [configError, setConfigError] = useState("");
  const [copiedId, copy] = useCopy();

  useEffect(() => {
    if (!androidTrying) return;
    const timer = window.setTimeout(() => setAndroidTrying(false), 8000);
    return () => window.clearTimeout(timer);
  }, [androidTrying]);

  /* Server config (ports / VNC address) */
  useEffect(() => {
    apiJSON<ServerConfig>("/api/config")
      .then((c) => {
        setCfg((prev) => ({
          sshPort: c.sshPort ?? prev.sshPort,
          tcpPort: c.tcpPort ?? prev.tcpPort,
          kcpPort: c.kcpPort ?? prev.kcpPort,
          vncAddr: c.vncAddr === undefined ? prev.vncAddr : vncDisplayAddr(c.vncAddr),
          proxyAddr: c.proxyAddr === undefined ? prev.proxyAddr : vncDisplayAddr(c.proxyAddr),
        }));
      })
      .catch((error: unknown) => setConfigError(String(error)));
  }, []);

  const SP = cfg.sshPort;
  const VP = cfg.vncAddr;
  const PP = cfg.proxyAddr;

  const serverList = useCallback((): string => {
    const host = location.hostname || H.split(":")[0];
    const wsEndpoint = WS + H;
    const tcpEndpoint = cfg.tcpPort ? `tcp://${host}:${cfg.tcpPort}` : "";
    const kcpEndpoint = cfg.kcpPort ? `kcp://${host}:${cfg.kcpPort}` : "";
    return [tcpEndpoint, kcpEndpoint, wsEndpoint].filter(Boolean).join(",");
  }, [cfg.tcpPort, cfg.kcpPort]);

  const pwPlaceholder = t("index.passwordPlaceholder");
  const clientArg =
    (flavor === "go" ? "" : " --client " + flavor) +
    (serverOnly ? " --server-only" : "");
  const clientPSArg =
    (flavor === "go" ? "" : " -Client " + flavor) +
    (serverOnly ? " -ServerOnly" : "");

  /* Install commands */
  const cmds = useMemo(() => {
    return {
      curl: `curl -sL '${HTTP}${H}/run.sh' | sh -s -- -p '${pwPlaceholder}'${clientArg}`,
      wget: `wget -qO- '${HTTP}${H}/run.sh' | sh -s -- -p '${pwPlaceholder}'${clientArg}`,
      openSh: `curl -sL '${HTTP}${H}/run.sh' | sh${clientArg ? ' -s --' + clientArg : ''}`,
      ps: `powershell -Command "iwr -useb '${HTTP}${H}/run.ps1' | iex; RDev -Password '${pwPlaceholder}'${clientPSArg}"`,
      psOpen: `powershell -Command "iwr -useb '${HTTP}${H}/run.ps1' | iex; RDev${clientPSArg}"`,
      w7Path: `%SystemRoot%\\system32\\WindowsPowerShell\\v1.0\\powershell.exe`,
      w7Pw: `${legacyWindowsBootstrap(`${HTTP}${H}/run.ps1`)}; RDev -Password '${pwPlaceholder}'${clientPSArg}`,
      w7Open: `${legacyWindowsBootstrap(`${HTTP}${H}/run.ps1`)}; RDev${clientPSArg}`,
    };
  }, [pwPlaceholder, clientArg, clientPSArg]);

  const copyRandom = useCallback(
    (id: string, cmd: string) => {
      copy(id, cmd.replaceAll(pwPlaceholder, randomPassword()));
    },
    [copy, pwPlaceholder],
  );

  /* Stats */
  const totalSessions = devices.reduce(
    (s, d) => s + Number(d.sessions ?? 0),
    0,
  );
  const totalForwards = devices.reduce(
    (s, d) => s + Number(d.forwards ?? 0),
    0,
  );

  /* Device connection strings: admin login means we can resolve the real
   * device password (?passwords=1) and substitute it for the <password>
   * placeholders; a failed lookup keeps the placeholder. */
  type ConnStrings = {
    ssh: string;
    client: string;
    desktop: string;
    full: string;
  };
  const deviceConnStrings = useCallback(
    async (d: DeviceInfo, includePassword: boolean): Promise<ConnStrings> => {
      let pw = "<password>";
      if (d.hasPassword && includePassword) {
        try {
          const r = await apiFetch("/api/clients?passwords=1");
          if (r.ok) {
            const list = (await r.json()) as DeviceInfo[];
            const mine = list.find((c) => c.id === d.id);
            if (mine?.password) pw = mine.password;
          }
        } catch {
          /* keep placeholder */
        }
      }
      const sshHost = location.hostname || H.split(":")[0];
      const desktopURL = `${HTTP}${H}/remote-desktop?device=${encodeURIComponent(d.id)}`;
      const servers = serverList();
      const ssh = `ssh -p ${SP} ${shellQuote(`${d.id}@${sshHost}`)}`;
      const client =
        `rdev-client -s ${shellQuote(servers)} -i ${shellQuote(d.id)}` +
        (d.hasPassword ? ` -p ${shellQuote(pw)}` : "");
      const lines = [
        `RDev device: ${d.id}`,
        `Auth: ${d.hasPassword ? t("common.password") : t("common.open")}`,
        "",
        `Client endpoints: ${servers}`,
        `Client command: ${client}`,
        "",
        `SSH: ${ssh}`,
        `SFTP: sftp -P ${SP} ${shellQuote(`${d.id}@${sshHost}`)}`,
        `SCP: scp -P ${SP} file ${shellQuote(`${d.id}@${sshHost}:~/`)}`,
        `Desktop: ${desktopURL}`,
      ];
      if (VP) lines.push(`VNC: vncviewer ${VP} (username=${d.id})`);
      if (PP)
        lines.push(
          `Proxy: curl -x ${shellQuote(`http://${encodeURIComponent(d.id)}:${encodeURIComponent(d.hasPassword ? pw : "")}@${PP}`)} https://example.com`,
          `Proxy (SOCKS5): curl -x ${shellQuote(`socks5://${encodeURIComponent(d.id)}:${encodeURIComponent(d.hasPassword ? pw : "")}@${PP}`)} https://example.com`,
        );
      lines.push(
        "",
        `Local forward: ssh -L 8080:localhost:80 -p ${SP} ${shellQuote(`${d.id}@${sshHost}`)}`,
        `Remote forward: ssh -R 3000:localhost:3000 -p ${SP} ${shellQuote(`${d.id}@${sshHost}`)}`,
        `Git clone: git clone ${shellQuote(`ssh://${encodeURIComponent(d.id)}@${sshHost}:${SP}/home/user/repo.git`)}`,
      );
      return { ssh, client, desktop: desktopURL, full: lines.join("\n") };
    },
    [serverList, SP, VP, PP, t],
  );

  const copyDeviceConnection = useCallback(
    async (d: DeviceInfo, kind: keyof ConnStrings) => {
      const s = await deviceConnStrings(d, kind === "client" || kind === "full");
      copy(`conn:${kind}:${d.id}`, s[kind]);
    },
    [copy, deviceConnStrings],
  );

  const stats: { label: string; value: string; cls: string; to?: string }[] = [
    {
      label: t("index.onlineDevices"),
      value: String(devices.length),
      cls: "text-success-foreground",
    },
    {
      label: t("index.activeSessions"),
      value: String(totalSessions),
      cls: "text-timeline-accent",
      to: "/sessions",
    },
    {
      label: t("index.portForwards"),
      value: String(totalForwards),
      cls: "text-warning-text",
    },
    { label: t("index.sshPort"), value: SP, cls: "" },
  ];

  const normalizedDeviceQuery = deviceQuery.trim().toLowerCase();
  const visibleDevices = useMemo(() => {
    const filtered = normalizedDeviceQuery
      ? devices.filter((d) =>
          [d.id, d.displayName, d.os, d.version, d.metrics?.osName].some((v) =>
            v?.toLowerCase().includes(normalizedDeviceQuery),
          ),
        )
      : devices;
    if (sortKey === "default") return filtered;
    const dir = sortDesc ? -1 : 1;
    return filtered.slice().sort((a, b) => {
      switch (sortKey) {
        case "name":
          return (a.displayName || a.id).localeCompare(b.displayName || b.id) * dir;
        case "cpu":
          return ((a.metrics?.cpu ?? -1) - (b.metrics?.cpu ?? -1)) * dir;
        case "memory":
          return ((a.metrics?.memPct ?? -1) - (b.metrics?.memPct ?? -1)) * dir;
        case "disk":
          return ((a.metrics?.diskPct ?? -1) - (b.metrics?.diskPct ?? -1)) * dir;
        case "net": {
          const an = (a.metrics?.netRxBps ?? 0) + (a.metrics?.netTxBps ?? 0);
          const bn = (b.metrics?.netRxBps ?? 0) + (b.metrics?.netTxBps ?? 0);
          return (an - bn) * dir;
        }
        case "connected":
          return (new Date(a.connectedAt).getTime() - new Date(b.connectedAt).getTime()) * dir;
        default:
          return 0;
      }
    });
  }, [devices, normalizedDeviceQuery, sortKey, sortDesc]);

  const flavorTags: { value: ClientFlavor; key: string }[] = [
    { value: "go", key: "index.clientCompat" },
    { value: "rs", key: "index.clientPerf" },
  ];

  const cmdProps = { copiedId, onCopy: copy, onCopyRandom: copyRandom, t };
  const hintCopy = (items: { label: string; cmd: string }[]) => ({
    items,
    copiedId,
    onCopy: copy,
    t,
  });

  return (
    <div className="page-content">
      {/* Heading */}
      <div>
        <div className="flex items-center gap-2">
          <button
            type="button"
            aria-label={t("nav.label")}
            onClick={() => openMobileNav()}
            className={cn(COARSE_POINTER_HEADER_ICON_BUTTON_CLASS, "flex shrink-0 cursor-pointer items-center justify-center text-muted-foreground transition-colors hover:bg-state-hover hover:text-foreground md:hidden")}
          >
            <Icon name="PanelLeft" className="size-5" />
          </button>
          <h1 className="page-title">
            <span>
              <span className="text-timeline-accent">RDev</span>{" "}
              {t("index.heading")}
            </span>
          </h1>
        </div>
        <p className="mt-1 text-sm text-muted-foreground">
          {t("index.subtitle")}
        </p>
      </div>


      {/* Stats */}
      <div className="grid grid-cols-2 gap-3 sm:grid-cols-4">
        {stats.map((s) => {
          const content = (
            <CardContent className="p-3 sm:p-4">
              <div className="text-xs tracking-wide text-muted-foreground uppercase">
                {s.label}
              </div>
              <div className={cn("mt-1 text-2xl font-bold tabular-nums", s.cls)}>
                {s.value}
              </div>
            </CardContent>
          );
          if (s.to) {
            return (
              <Card key={s.label} className="transition-colors hover:bg-state-hover/50">
                <Link
                  to={s.to}
                  className="block rounded-lg focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-ring"
                >
                  {content}
                </Link>
              </Card>
            );
          }
          return <Card key={s.label}>{content}</Card>;
        })}
      </div>

      {devicesError && (
        <div role="alert" className="flex flex-wrap items-center gap-2 rounded-md border border-destructive/40 bg-destructive/5 p-3 text-sm text-destructive-text">
          <span className="min-w-0 flex-1 break-words">{t("common.error")}: {devicesError}</span>
          <Button variant="outline" size="sm" onClick={refreshDevices}>
            <Icon name="Refresh" />{t("files.refresh")}
          </Button>
        </div>
      )}
      {configError && (
        <p role="alert" className="break-words text-sm text-destructive-text">{t("index.installTitle")} · {t("common.error")}: {configError}</p>
      )}

      {/* Devices */}
      <Card className="min-w-0 overflow-hidden">
        <CardHeader className="flex-row flex-wrap items-center justify-between gap-2 space-y-0 border-b border-border-seam px-4 py-3">
          <CardTitle className="flex items-center gap-2 text-sm font-semibold">
            <Icon name="Radio" className="size-4 text-muted-foreground" />
            <span>{t("index.onlineDevices")}</span>
            <span className="rounded-full bg-surface-recessed px-2 py-0.5 text-2xs font-medium tabular-nums text-muted-foreground">
              {normalizedDeviceQuery ? `${visibleDevices.length}/${devices.length}` : devices.length}
            </span>
          </CardTitle>
          <div className={cn("flex items-center gap-2", (devices.length > 0 || deviceQuery.length > 0) && "w-full sm:w-auto")}>
            {(devices.length > 0 || deviceQuery.length > 0) && (
              <div className="relative min-w-0 flex-1 sm:w-56 sm:flex-none">
                <Icon name="Search" className="pointer-events-none absolute left-2.5 top-1/2 size-3.5 -translate-y-1/2 text-muted-foreground" />
                <Input
                  value={deviceQuery}
                  onChange={(e) => setDeviceQuery(e.target.value)}
                  aria-label={t("rail.search")}
                  placeholder={t("rail.search")}
                  className="h-8 pl-8 text-xs max-md:pointer-coarse:h-10"
                />
              </div>
            )}
            <div
              className="inline-flex shrink-0 rounded-md border border-border-seam bg-muted/40 p-0.5"
              role="group"
              aria-label={t("index.viewTable")}
            >
              <button
                type="button"
                aria-label={t("index.viewTable")}
                aria-pressed={viewMode === "table"}
                onClick={() => handleViewMode("table")}
                className={cn(
                  "flex size-7 cursor-pointer items-center justify-center rounded-sm transition-colors",
                  viewMode === "table"
                    ? "bg-background text-foreground shadow-xs"
                    : "text-muted-foreground hover:text-foreground",
                )}
              >
                <Icon name="ListView" className="size-3.5" />
              </button>
              <button
                type="button"
                aria-label={t("index.viewGrid")}
                aria-pressed={viewMode === "grid"}
                onClick={() => handleViewMode("grid")}
                className={cn(
                  "flex size-7 cursor-pointer items-center justify-center rounded-sm transition-colors",
                  viewMode === "grid"
                    ? "bg-background text-foreground shadow-xs"
                    : "text-muted-foreground hover:text-foreground",
                )}
              >
                <Icon name="GridView" className="size-3.5" />
              </button>
            </div>
            <Button
              variant="outline"
              size="sm"
              disabled={devicesLoading}
              aria-label={t("files.refresh")}
              onClick={refreshDevices}
            >
              <Icon name="Refresh" className={cn(devicesLoading && "animate-spin motion-reduce:animate-none")} />
              <span className="hidden sm:inline">{t("files.refresh")}</span>
            </Button>
          </div>
        </CardHeader>
        {viewMode === "grid" ? (
          visibleDevices.length === 0 ? (
            <div className="flex h-32 items-center justify-center text-center">
              <div className="flex flex-col items-center gap-2 text-muted-foreground" role="status">
                {devicesLoading && devices.length === 0 ? (
                  <>
                    <Icon name="Spinner" className="size-6 animate-spin motion-reduce:animate-none" />
                    <span className="text-sm">{t("common.loading")}</span>
                  </>
                ) : (
                  <>
                    <Icon name={normalizedDeviceQuery ? "Search" : "Radio"} className="size-8 opacity-30" />
                    <span className="text-sm">
                      {devicesError
                        ? t("common.error")
                        : normalizedDeviceQuery
                          ? t("rail.noMatches")
                          : t("index.waitingDevices")}
                    </span>
                  </>
                )}
              </div>
            </div>
          ) : (
            <div className="grid grid-cols-1 gap-3 p-4 md:grid-cols-2 xl:grid-cols-3">
              {visibleDevices.map((d) => {
                const netRate =
                  d.metrics && (d.metrics.netRxBps !== undefined || d.metrics.netTxBps !== undefined)
                    ? `↓ ${formatRate(d.metrics.netRxBps)} · ↑ ${formatRate(d.metrics.netTxBps)}`
                    : "-";
                return (
                  <div
                    key={d.id}
                    className="flex flex-col justify-between gap-3 rounded-lg border border-border-seam bg-card p-3.5 transition-colors hover:border-border"
                  >
                    <div className="flex items-start justify-between gap-2">
                      <Link
                        to={`/monitor?device=${encodeURIComponent(d.id)}`}
                        className="flex min-w-0 items-center gap-2 font-semibold hover:underline"
                      >
                        <span className="relative flex size-2.5 shrink-0">
                          <span className="absolute inline-flex size-full animate-ping rounded-full bg-success opacity-50 motion-reduce:animate-none" />
                          <span className="relative inline-flex size-2.5 rounded-full bg-success" />
                        </span>
                        <OsIcon os={d.os} className="size-4 shrink-0 text-muted-foreground" />
                        <span className="min-w-0">
                          <span className="block truncate text-sm text-foreground">{d.displayName || d.id}</span>
                          <span className="block truncate text-2xs font-normal text-muted-foreground">
                            {[
                              d.displayName && d.displayName !== d.id ? d.id : "",
                              d.metrics?.osName || d.version || "",
                            ]
                              .filter(Boolean)
                              .join(" · ") || ago(d.connectedAt, t)}
                          </span>
                        </span>
                      </Link>
                      <div className="flex shrink-0 items-center gap-1">
                        {d.metrics?.uptimeSec ? (
                          <span className="font-mono text-[11px] text-muted-foreground">
                            {formatUptime(d.metrics.uptimeSec)}
                          </span>
                        ) : null}
                        <DesktopBadge d={d} t={t} />
                      </div>
                    </div>

                    <div className="space-y-1.5">
                      <div className="flex items-center gap-2 text-xs">
                        <span className="w-12 shrink-0 text-muted-foreground">{t("index.cpu")}</span>
                        <MetricMeter value={d.metrics?.cpu} compact className="min-w-0 flex-1" />
                      </div>
                      <div className="flex items-center gap-2 text-xs">
                        <span className="w-12 shrink-0 text-muted-foreground">{t("index.memory")}</span>
                        <MetricMeter value={d.metrics?.memPct} compact className="min-w-0 flex-1" />
                      </div>
                      <div className="flex items-center gap-2 text-xs">
                        <span className="w-12 shrink-0 text-muted-foreground">{t("index.disk")}</span>
                        <MetricMeter value={d.metrics?.diskPct} warn={75} crit={90} compact className="min-w-0 flex-1" />
                      </div>
                    </div>

                    <div className="flex flex-wrap items-center justify-between gap-2 border-t border-border-seam/70 pt-2 text-[11px] text-muted-foreground tabular-nums">
                      <span className="truncate font-mono">{netRate}</span>
                      <div className="flex items-center gap-2">
                        {d.metrics?.tempMax !== undefined && (
                          <span>{d.metrics.tempMax.toFixed(0)}°C</span>
                        )}
                        {d.metrics?.batteryPct !== undefined && (
                          <span>{d.metrics.batteryPct.toFixed(0)}%</span>
                        )}
                      </div>
                    </div>

                    <div className="flex flex-wrap items-center gap-1.5">
                      <Button variant="outline" size="sm" className="h-7 px-2 text-xs" asChild>
                        <Link to={`/monitor?device=${encodeURIComponent(d.id)}`}>
                          <Icon name="BarChart" className="size-3.5" />
                          {t("index.navMonitor")}
                        </Link>
                      </Button>
                      <Button variant="outline" size="sm" className="h-7 px-2 text-xs" asChild>
                        <Link to={`/terminal?device=${encodeURIComponent(d.id)}`}>
                          <Icon name="Terminal" className="size-3.5" />
                          {t("index.navTerminal")}
                        </Link>
                      </Button>
                      <Button variant="outline" size="sm" className="h-7 px-2 text-xs" asChild>
                        <Link to={`/remote-desktop?device=${encodeURIComponent(d.id)}`}>
                          <Icon name="Monitor" className="size-3.5" />
                          {t("index.navDesktop")}
                        </Link>
                      </Button>
                      <Button variant="outline" size="sm" className="h-7 px-2 text-xs" asChild>
                        <Link to={`/files?device=${encodeURIComponent(d.id)}`}>
                          <Icon name="Folder" className="size-3.5" />
                          {t("index.navFiles")}
                        </Link>
                      </Button>
                      <Button variant="outline" size="sm" className="h-7 px-2 text-xs" asChild>
                        <Link to={`/agent?device=${encodeURIComponent(d.id)}`}>
                          <Icon name="Bot" className="size-3.5" />
                          {t("index.agent")}
                        </Link>
                      </Button>
                    </div>
                  </div>
                );
              })}
            </div>
          )
        ) : (
        <Table aria-label={t("index.onlineDevices")} className="block md:table">
          <TableHeader className="hidden md:table-header-group">
            <TableRow>
              <TableHead>{t("index.status")}</TableHead>
              <TableHead>
                <button type="button" className="inline-flex cursor-pointer items-center gap-1 hover:text-foreground" onClick={() => toggleSort("name")}>
                  {t("index.deviceId")}
                  {sortKey === "name" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                </button>
              </TableHead>
              <TableHead className="hidden lg:table-cell">
                <button type="button" className="inline-flex cursor-pointer items-center gap-1 hover:text-foreground" onClick={() => toggleSort("cpu")}>
                  {t("index.cpu")}
                  {sortKey === "cpu" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                </button>
              </TableHead>
              <TableHead className="hidden lg:table-cell">
                <button type="button" className="inline-flex cursor-pointer items-center gap-1 hover:text-foreground" onClick={() => toggleSort("memory")}>
                  {t("index.memory")}
                  {sortKey === "memory" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                </button>
              </TableHead>
              <TableHead className="hidden xl:table-cell">
                <button type="button" className="inline-flex cursor-pointer items-center gap-1 hover:text-foreground" onClick={() => toggleSort("disk")}>
                  {t("index.disk")}
                  {sortKey === "disk" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                </button>
              </TableHead>
              <TableHead className="hidden 2xl:table-cell">
                <button type="button" className="inline-flex cursor-pointer items-center gap-1 hover:text-foreground" onClick={() => toggleSort("net")}>
                  {t("index.network")}
                  {sortKey === "net" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                </button>
              </TableHead>
              <TableHead className="hidden md:table-cell">{t("index.version")}</TableHead>
              <TableHead className="hidden md:table-cell">
                <button type="button" className="inline-flex cursor-pointer items-center gap-1 hover:text-foreground" onClick={() => toggleSort("connected")}>
                  {t("index.connectedAt")}
                  {sortKey === "connected" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                </button>
              </TableHead>
              <TableHead className="hidden xl:table-cell">{t("index.sessions")}</TableHead>
              <TableHead className="hidden xl:table-cell">{t("index.forwards")}</TableHead>
              <TableHead>{t("index.auth")}</TableHead>
              <TableHead>{t("index.desktop")}</TableHead>
              <TableHead className="text-right">
                {t("files.actions")}
              </TableHead>
            </TableRow>
          </TableHeader>
          <TableBody className="block md:table-row-group">
            {visibleDevices.length === 0 && (
              <TableRow className="block md:table-row">
                <TableCell colSpan={13} className="flex h-32 items-center justify-center text-center md:table-cell">
                  <div className="flex flex-col items-center gap-2 text-muted-foreground" role="status">
                    {devicesLoading && devices.length === 0 ? (
                      <>
                        <Icon name="Spinner" className="size-6 animate-spin motion-reduce:animate-none" />
                        <span className="text-sm">{t("common.loading")}</span>
                      </>
                    ) : (
                      <>
                        <Icon name={normalizedDeviceQuery ? "Search" : "Radio"} className="size-8 opacity-30" />
                        <span className="text-sm">
                          {devicesError
                            ? t("common.error")
                            : normalizedDeviceQuery
                              ? t("rail.noMatches")
                              : t("index.waitingDevices")}
                        </span>
                      </>
                    )}
                  </div>
                </TableCell>
              </TableRow>
            )}
            {visibleDevices.map((d) => {
              return (
                <TableRow key={d.id} className="grid grid-cols-2 p-2 md:table-row md:p-0">
                  <TableCell className="col-start-2 row-start-1 block text-right md:table-cell md:text-left" aria-label={t("index.status")}>
                    <span className="inline-flex items-center gap-1.5 whitespace-nowrap">
                      <span className="size-2 rounded-full bg-success shadow-[0_0_6px_var(--success)]" />
                      {t("common.online")}
                    </span>
                  </TableCell>
                  <TableCell className="col-start-1 row-start-1 block min-w-0 font-semibold md:table-cell" aria-label={t("index.deviceId")}>
                    <Link
                      to={`/monitor?device=${encodeURIComponent(d.id)}`}
                      className="inline-flex max-w-full items-center gap-1.5 hover:underline md:max-w-48"
                      title={d.displayName && d.displayName !== d.id ? `${d.displayName} (${d.id})` : d.id}
                    >
                      <OsIcon os={d.os} className="size-4 shrink-0 text-muted-foreground" />
                      <span className="min-w-0">
                        <span className="block truncate">{d.displayName || d.id}</span>
                        {d.displayName && d.displayName !== d.id && <span className="block truncate text-xs font-normal text-muted-foreground">{d.id}</span>}
                      </span>
                    </Link>
                  </TableCell>
                  <TableCell className="hidden lg:table-cell">
                    <MetricMeter value={d.metrics?.cpu} compact />
                  </TableCell>
                  <TableCell className="hidden lg:table-cell">
                    <MetricMeter value={d.metrics?.memPct} compact />
                  </TableCell>
                  <TableCell className="hidden xl:table-cell">
                    <MetricMeter value={d.metrics?.diskPct} warn={75} crit={90} compact />
                  </TableCell>
                  <TableCell className="hidden font-mono text-xs tabular-nums text-muted-foreground 2xl:table-cell">
                    {d.metrics && (d.metrics.netRxBps !== undefined || d.metrics.netTxBps !== undefined)
                      ? `↓${formatRate(d.metrics.netRxBps)} ↑${formatRate(d.metrics.netTxBps)}`
                      : "-"}
                  </TableCell>
                  <TableCell className="hidden text-muted-foreground md:table-cell">
                    {d.version || "-"}
                  </TableCell>
                  <TableCell className="hidden text-muted-foreground md:table-cell">
                    {ago(d.connectedAt, t)}
                  </TableCell>
                  <TableCell className="hidden tabular-nums xl:table-cell">{Number(d.sessions ?? 0)}</TableCell>
                  <TableCell className="hidden tabular-nums xl:table-cell">{Number(d.forwards ?? 0)}</TableCell>
                  <TableCell className="block md:table-cell" aria-label={t("index.auth")}>
                    <Badge
                      variant="outline"
                      className={cn(
                        "border-transparent",
                        d.hasPassword
                          ? "bg-success/15 text-success-foreground"
                          : "bg-attention/15 text-warning-text",
                      )}
                    >
                      {d.hasPassword
                        ? t("common.password")
                        : t("common.open")}
                    </Badge>
                  </TableCell>
                  <TableCell className="block text-right md:table-cell md:text-left" aria-label={t("index.desktop")}>
                    <DesktopBadge d={d} t={t} />
                  </TableCell>
                  <TableCell className="col-span-2 block md:table-cell">
                    <div className="flex flex-wrap items-center gap-1.5 md:min-w-60 md:justify-end">
                      <Button variant="outline" size="sm" asChild>
                        <Link to={`/monitor?device=${encodeURIComponent(d.id)}`}>
                          <Icon name="BarChart" />
                          {t("index.navMonitor")}
                        </Link>
                      </Button>
                      <Button variant="outline" size="sm" asChild>
                        <Link
                          to={`/terminal?device=${encodeURIComponent(d.id)}`}
                        >
                          <Icon name="Terminal" />
                          {t("index.navTerminal")}
                        </Link>
                      </Button>
                      <Button variant="outline" size="sm" asChild>
                        <Link
                          to={`/remote-desktop?device=${encodeURIComponent(d.id)}`}
                        >
                          <Icon name="Monitor" />
                          {t("index.navDesktop")}
                        </Link>
                      </Button>
                      <Button variant="outline" size="sm" asChild>
                        <Link to={`/files?device=${encodeURIComponent(d.id)}`}>
                          <Icon name="Folder" />
                          {t("index.navFiles")}
                        </Link>
                      </Button>
                      <Button variant="outline" size="sm" asChild>
                        <Link to={`/agent?device=${encodeURIComponent(d.id)}`}>
                          <Icon name="Bot" />
                          {t("index.agent")}
                        </Link>
                      </Button>
                      <DropdownMenu>
                        <DropdownMenuTrigger asChild>
                          <Button
                            variant="outline"
                            size="sm"
                            className={cn(
                              copiedId?.startsWith("conn:") &&
                                copiedId.slice(copiedId.indexOf(":", 5) + 1) === d.id &&
                                "border-success text-success-foreground",
                            )}
                          >
                            {copiedId?.startsWith("conn:") &&
                            copiedId.slice(copiedId.indexOf(":", 5) + 1) === d.id ? (
                              <>
                                <Icon name="Check" />
                                {t("common.copied")}
                              </>
                            ) : (
                              <>
                                {t("index.copyConnection")}
                                <Icon name="ChevronDown" />
                              </>
                            )}
                          </Button>
                        </DropdownMenuTrigger>
                        <DropdownMenuContent align="end">
                          <DropdownMenuItem
                            onSelect={() => copyDeviceConnection(d, "ssh")}
                          >
                            <Icon name="Terminal" />
                            {t("index.copyConnSsh")}
                          </DropdownMenuItem>
                          <DropdownMenuItem
                            onSelect={() => copyDeviceConnection(d, "client")}
                          >
                            <Icon name="Rocket" />
                            {t("index.copyConnClient")}
                          </DropdownMenuItem>
                          <DropdownMenuItem
                            onSelect={() => copyDeviceConnection(d, "desktop")}
                          >
                            <Icon name="Monitor" />
                            {t("index.copyConnDesktop")}
                          </DropdownMenuItem>
                          <DropdownMenuItem
                            onSelect={() => copyDeviceConnection(d, "full")}
                          >
                            <Icon name="AlignLeft" />
                            {t("index.copyConnFull")}
                          </DropdownMenuItem>
                        </DropdownMenuContent>
                      </DropdownMenu>
                    </div>
                  </TableCell>
                </TableRow>
              );
            })}
          </TableBody>
        </Table>
        )}
      </Card>

      {/* One-click install */}
      <Card className="min-w-0">
        <CardHeader className="flex-row flex-wrap items-center justify-between gap-3 space-y-0">
          <CardTitle className="flex items-center gap-2 text-base">
            <Icon name="Rocket" className="size-4 text-timeline-accent" />
            {t("index.installTitle")}
          </CardTitle>
          {installTab !== "android" && (
            <div className="flex flex-wrap items-center gap-3" role="group" aria-label={t("index.installTitle")}>
              <label
                className="flex cursor-pointer items-center gap-2 text-xs text-muted-foreground max-md:pointer-coarse:min-h-10"
                title={t("index.serverOnlyHint")}
              >
                <Switch
                  checked={serverOnly}
                  onCheckedChange={setServerOnly}
                  aria-label={t("index.serverOnly")}
                />
                <span>{t("index.serverOnly")}</span>
              </label>
              <div className="flex flex-wrap gap-1.5">
                {flavorTags.map((f) => (
                  <button
                    key={f.value}
                    type="button"
                    onClick={() => setFlavor(f.value)}
                    aria-pressed={flavor === f.value}
                    className={cn(
                      "cursor-pointer rounded-full border px-3 py-1 text-xs transition-colors focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-ring max-md:pointer-coarse:min-h-10 max-md:pointer-coarse:px-3.5",
                      flavor === f.value
                        ? "border-timeline-accent/50 bg-timeline-accent/10 text-timeline-accent"
                        : "border-border text-muted-foreground hover:text-foreground",
                    )}
                  >
                    {t(f.key)}
                  </button>
                ))}
              </div>
            </div>
          )}
        </CardHeader>
        <CardContent>
          {installTab !== "android" && serverOnly && (
            <p className="mb-3 text-xs text-muted-foreground">
              {t("index.serverOnlyHint")}
            </p>
          )}
          <Tabs value={installTab} onValueChange={setInstallTab}>
            <TabsList className="max-w-full justify-start overflow-x-auto [&>button]:shrink-0">
              <TabsTrigger value="linux" className="gap-1.5">
                <OsIcon os="linux" />
                <OsIcon os="macos" />
                {t("index.tabLinux")}
              </TabsTrigger>
              <TabsTrigger value="win" className="gap-1.5">
                <OsIcon os="windows" />
                {t("index.tabWindows")}
              </TabsTrigger>
              <TabsTrigger value="win7" className="gap-1.5">
                <OsIcon os="windows" />
                {t("index.tabWinLegacy")}
              </TabsTrigger>
              <TabsTrigger value="android" className="gap-1.5">
                <OsIcon os="android" />
                {t("index.tabAndroid")}
              </TabsTrigger>
            </TabsList>

            <TabsContent value="linux" className="pt-2">
              <CmdGroup
                label={t("index.curlLabel", { password: pwPlaceholder })}
                icon="Package"
                cmd={cmds.curl}
                cmdId="curl"
                {...cmdProps}
              />
              <CmdGroup
                label={t("index.wgetLabel")}
                cmd={cmds.wget}
                cmdId="wget"
                {...cmdProps}
              />
              <CmdGroup
                label={t("index.openMode")}
                icon="LockOpen"
                cmd={cmds.openSh}
                cmdId="openSh"
                copiedId={copiedId}
                onCopy={copy}
                t={t}
              />
            </TabsContent>

            <TabsContent value="win" className="pt-2">
              <CmdGroup
                label={t("index.psLabel", { password: pwPlaceholder })}
                icon="Package"
                cmd={cmds.ps}
                cmdId="ps"
                {...cmdProps}
              />
              <CmdGroup
                label={t("index.openMode")}
                icon="LockOpen"
                cmd={cmds.psOpen}
                cmdId="psOpen"
                copiedId={copiedId}
                onCopy={copy}
                t={t}
              />
            </TabsContent>

            <TabsContent value="win7" className="pt-2">
              <p className="mb-3 text-xs text-muted-foreground">{t("index.win7TLSHint")}</p>
              <CmdGroup
                label={t("index.win7Step1")}
                cmd={cmds.w7Path}
                cmdId="w7Path"
                copiedId={copiedId}
                onCopy={copy}
                t={t}
              />
              <CmdGroup
                label={t("index.win7Step2", { password: pwPlaceholder })}
                cmd={cmds.w7Pw}
                cmdId="w7Pw"
                {...cmdProps}
              />
              <CmdGroup
                label={t("index.openMode")}
                icon="LockOpen"
                cmd={cmds.w7Open}
                cmdId="w7Open"
                copiedId={copiedId}
                onCopy={copy}
                t={t}
              />
            </TabsContent>

            <TabsContent value="android" className="pt-2">
              <div className="mb-1.5 flex items-center gap-1.5 text-xs text-muted-foreground">
                <Icon name="Download" className="size-3.5" />
                <span>{t("index.androidDownloadLabel")}</span>
              </div>
              <div>
                <Button
                  variant="outline"
                  size="sm"
                  className="border-timeline-accent/40 bg-timeline-accent/10 text-timeline-accent hover:bg-timeline-accent/20"
                  onClick={() => {
                    setAndroidTrying(true);
                    location.href =
                      "/download-release-proxy?asset=" +
                      encodeURIComponent("rdev-android-apk-debug.apk") +
                      "&tag=latest";
                  }}
                >
                  {t("index.androidDownloadApk")}
                </Button>
              </div>
              <div className="mt-2 text-xs text-muted-foreground">
                {androidTrying
                  ? t("index.androidDownloadTrying")
                  : t("index.androidDownloadNote")}
              </div>
            </TabsContent>
          </Tabs>
        </CardContent>
      </Card>

      {/* Connection hints */}
      <Card className="min-w-0">
        <CardContent className="grid min-w-0 gap-5 p-4 lg:grid-cols-2 lg:p-5">
          <HintSection
            icon="Terminal"
            title={t("index.sshTitle")}
            copy={hintCopy([
              { label: "ssh", cmd: `ssh -p ${SP} '<deviceID>@${SSH_HOST}'` },
              { label: "scp", cmd: `scp -P ${SP} file '<deviceID>@${SSH_HOST}:/tmp/'` },
              { label: "sftp", cmd: `sftp -P ${SP} '<deviceID>@${SSH_HOST}'` },
              {
                label: "rsync",
                cmd: `rsync -az --delete -e "ssh -p ${SP}" ./local-dir/ '<deviceID>@${SSH_HOST}:/tmp/remote-dir/'`,
              },
            ])}
          >
            <HintCode cmd={`ssh -p ${SP} '<deviceID>@${SSH_HOST}'`} />
            <HintCode cmd={`scp -P ${SP} file '<deviceID>@${SSH_HOST}:/tmp/'`} />
            <HintCode cmd={`sftp -P ${SP} '<deviceID>@${SSH_HOST}'`} />
            <HintCode
              cmd={`rsync -az --delete -e "ssh -p ${SP}" ./local-dir/ '<deviceID>@${SSH_HOST}:/tmp/remote-dir/'`}
            />
          </HintSection>

          <HintSection
            icon="Monitor"
            title={t("index.remoteDesktopTitle")}
            copy={hintCopy(
              [
                {
                  label: "URL",
                  cmd: `open '${HTTP}${H}/remote-desktop?device=<deviceID>'`,
                },
                VP ? { label: "VNC", cmd: `vncviewer ${VP}` } : null,
              ].filter((x): x is { label: string; cmd: string } => x !== null),
            )}
          >
            <HintCode
              cmd={`open '${HTTP}${H}/remote-desktop?device=<deviceID>'`}
            />
            {VP && (
              <>
                <HintCode cmd={`vncviewer ${VP}`} />
                <HintComment text={t("index.vncAuthComment")} />
              </>
            )}
          </HintSection>

          {PP && (
            <HintSection
              icon="Globe"
              title={t("index.proxyTitle")}
              copy={hintCopy([
                {
                  label: "HTTP",
                  cmd: `curl -x 'http://<deviceID>:<password>@${PP}' https://example.com`,
                },
                {
                  label: "SOCKS5",
                  cmd: `curl -x 'socks5://<deviceID>:<password>@${PP}' https://example.com`,
                },
              ])}
            >
              <HintCode
                cmd={`curl -x 'http://<deviceID>:<password>@${PP}' https://example.com`}
              />
              <HintCode
                cmd={`curl -x 'socks5://<deviceID>:<password>@${PP}' https://example.com`}
              />
              <HintComment text={t("index.proxyAuthComment")} />
            </HintSection>
          )}

          <HintSection
            icon="Workflow"
            title={t("index.forwardTitle")}
            copy={hintCopy([
              {
                label: "-L",
                cmd: `ssh -L 8080:localhost:80 -p ${SP} '<deviceID>@${SSH_HOST}'`,
              },
              {
                label: "-R",
                cmd: `ssh -R 3000:localhost:3000 -p ${SP} '<deviceID>@${SSH_HOST}'`,
              },
            ])}
          >
            <HintComment text={t("index.localForwardComment")} />
            <HintCode cmd={`ssh -L 8080:localhost:80 -p ${SP} '<deviceID>@${SSH_HOST}'`} />
            <HintComment text={t("index.remoteForwardComment")} />
            <HintCode
              cmd={`ssh -R 3000:localhost:3000 -p ${SP} '<deviceID>@${SSH_HOST}'`}
            />
          </HintSection>

          <HintSection
            icon="Github"
            title={t("index.gitTitle")}
            copy={hintCopy([
              {
                label: "clone",
                cmd: `git clone 'ssh://<deviceID>@${SSH_HOST}:${SP}/home/user/repo.git'`,
              },
              {
                label: "push",
                cmd: `git remote add device 'ssh://<deviceID>@${SSH_HOST}:${SP}/home/user/repo.git'`,
              },
            ])}
          >
            <HintComment text={t("index.gitCloneComment")} />
            <HintCode
              cmd={`git clone 'ssh://<deviceID>@${SSH_HOST}:${SP}/home/user/repo.git'`}
            />
            <HintComment text={t("index.gitPushComment")} />
            <HintCode
              cmd={`git remote add device 'ssh://<deviceID>@${SSH_HOST}:${SP}/home/user/repo.git'`}
            />
          </HintSection>

          <HintSection
            icon="Key"
            title={t("index.keyAuthTitle")}
            copy={hintCopy([
              {
                label: "pubkey",
                cmd: "cat ~/.ssh/id_ed25519.pub >> ~/.rdev/authorized_keys",
              },
              { label: "ssh", cmd: `ssh -p ${SP} '<deviceID>@${SSH_HOST}'` },
            ])}
          >
            <HintComment text={t("index.keyAuthComment")} />
            <HintCode cmd="cat ~/.ssh/id_ed25519.pub >> ~/.rdev/authorized_keys" />
            <HintCode
              cmd={`ssh -p ${SP} '<deviceID>@${SSH_HOST}'`}
              suffix={t("index.noPasswordComment")}
            />
          </HintSection>
        </CardContent>
      </Card>

    </div>
  );
}

/* ── Hint building blocks ── */

/* ── Per-section copy menu: icon button + dropdown of individual commands ── */

function HintCopyMenu({
  section,
  items,
  copiedId,
  onCopy,
  t,
}: {
  section: string;
  items: { label: string; cmd: string }[];
  copiedId: string | null;
  onCopy: (id: string, text: string) => void;
  t: (k: string) => string;
}) {
  const itemId = (i: number) => `hint:${section}:${i}`;
  const anyCopied = items.some((_, i) => copiedId === itemId(i));
  return (
    <DropdownMenu>
      <Tooltip>
        <TooltipTrigger asChild>
          <DropdownMenuTrigger asChild>
            <Button
              variant="ghost"
              size="icon"
              aria-label={`${t("common.copy")}: ${section}`}
              className={cn(
                COARSE_POINTER_HEADER_ICON_BUTTON_CLASS,
                "shrink-0 text-muted-foreground hover:text-foreground",
                anyCopied && "text-success-foreground hover:text-success-foreground",
              )}
            >
              <Icon name={anyCopied ? "Check" : "Copy"} className="size-3.5" />
            </Button>
          </DropdownMenuTrigger>
        </TooltipTrigger>
        <TooltipContent side="top">{t("common.copy")}</TooltipContent>
      </Tooltip>
      <DropdownMenuContent align="end" className="max-w-[min(28rem,90vw)]">
        {items.map((it, i) => (
          <DropdownMenuItem
            key={i}
            onSelect={() => onCopy(itemId(i), it.cmd)}
            className="gap-2"
          >
            <span className="shrink-0 font-medium">{it.label}</span>
            <span className="min-w-0 flex-1 truncate font-mono text-xs text-muted-foreground">
              {it.cmd}
            </span>
            {copiedId === itemId(i) && (
              <Icon name="Check" className="size-4 text-success-foreground" />
            )}
          </DropdownMenuItem>
        ))}
      </DropdownMenuContent>
    </DropdownMenu>
  );
}

function HintSection({
  icon,
  title,
  children,
  copy,
}: {
  icon: string;
  title: string;
  children: ReactNode;
  copy?: {
    items: { label: string; cmd: string }[];
    copiedId: string | null;
    onCopy: (id: string, text: string) => void;
    t: (k: string) => string;
  };
}) {
  return (
    <section className="min-w-0">
      <h3 className="mb-2 flex items-center gap-1.5 text-sm font-semibold text-timeline-accent">
        <Icon name={icon} className="size-4" />
        {title}
        {copy && copy.items.length > 0 && (
          <span className="ml-auto">
            <HintCopyMenu
              section={title}
              items={copy.items}
              copiedId={copy.copiedId}
              onCopy={copy.onCopy}
              t={copy.t}
            />
          </span>
        )}
      </h3>
      <div className="flex flex-col gap-1">{children}</div>
    </section>
  );
}

function HintCode({ cmd, suffix }: { cmd: string; suffix?: string }) {
  const space = cmd.indexOf(" ");
  const head = space === -1 ? cmd : cmd.slice(0, space);
  const rest = space === -1 ? "" : cmd.slice(space);
  return (
    <CodeBlock className="py-1.5 text-muted-foreground">
      <span className="font-semibold text-foreground">{head}</span>
      {rest}
      {suffix && <span className="text-success-foreground">{"  " + suffix}</span>}
    </CodeBlock>
  );
}

function HintComment({ text }: { text: string }) {
  return (
    <CodeBlock className="py-1.5 text-warning-text">{text}</CodeBlock>
  );
}
