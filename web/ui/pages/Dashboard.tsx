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
import {
  apiFetch,
  apiJSON,
  fetchLatestRelease,
  triggerClientUpdate,
  type ClientUpdateResult,
  type DeviceInfo,
} from "../lib/api";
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
  DropdownMenuLabel,
  DropdownMenuSeparator,
  DropdownMenuTrigger,
} from "../components/dropdown-menu";
import {
  Tooltip,
  TooltipContent,
  TooltipTrigger,
} from "../components/tooltip";
import { DisclosureBody } from "../components/disclosure-body";
import { Icon } from "../components/icon";
import { CountryFlag, formatRegionTooltip } from "../components/country-flag";
import { OsIcon } from "../components/os-icon";
import { deviceOsProps } from "../components/os-icon-paths";
import { RegionDialog, type RegionDialogTarget } from "../components/region-dialog";
import { CodeBlock } from "../components/code-block";
import { SegmentedControl } from "../components/segmented-control";
import { Switch } from "../components/switch";
import { MetricMeter } from "../components/monitor/metric-meter";
import { StatusDot } from "../components/monitor/status-dot";
import { formatRate, formatUptime } from "../components/monitor/format";
import { useCopy } from "../lib/clipboard";
import { getRegionName, matchesRegionQuery, normalizeRegionCode } from "../lib/regions";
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
type DeviceSortKey = "default" | "name" | "region" | "cpu" | "memory" | "disk" | "net" | "version";

const DASHBOARD_VIEW_KEY = "rdev.dashboard.viewMode";

function compareVersionStrings(a?: string, b?: string): number {
  const va = parseVersionTriplet(a);
  const vb = parseVersionTriplet(b);
  if (va && vb) {
    for (let i = 0; i < 3; i++) {
      if (va[i] !== vb[i]) return va[i] - vb[i];
    }
    return 0;
  }
  if (va) return 1;
  if (vb) return -1;
  return (a || "").localeCompare(b || "");
}

function shellQuote(value: string): string {
  return `'${value.replaceAll("'", "'\\''")}'`;
}

function parseVersionTriplet(raw?: string): [number, number, number] | null {
  if (!raw) return null;
  let v = raw.trim();
  const slash = v.lastIndexOf("/");
  if (slash >= 0) v = v.slice(slash + 1);
  if (v.startsWith("v") || v.startsWith("V")) v = v.slice(1);
  const suffix = v.search(/[-+]/);
  if (suffix >= 0) v = v.slice(0, suffix);
  const parts = v.split(".").map((n) => Number.parseInt(n, 10));
  if (parts.length < 2 || parts.some((n) => !Number.isFinite(n))) return null;
  return [parts[0] ?? 0, parts[1] ?? 0, parts[2] ?? 0];
}

function isUpdateAvailable(deviceVersion?: string, latestTag?: string): boolean {
  const cur = parseVersionTriplet(deviceVersion);
  const lat = parseVersionTriplet(latestTag);
  if (!cur || !lat) return false;
  for (let i = 0; i < 3; i++) {
    if (lat[i] !== cur[i]) return lat[i] > cur[i];
  }
  return false;
}

function clientFlavorFromVersion(version?: string): ClientFlavor {
  return version?.trim().toLowerCase().startsWith("rs/") ? "rs" : "go";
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
  className,
}: {
  label: string;
  icon?: string;
  cmd: string;
  cmdId: string;
  copiedId: string | null;
  onCopy: (id: string, text: string) => void;
  onCopyRandom?: (id: string, text: string) => void;
  t: (k: string) => string;
  className?: string;
}) {
  return (
    <div className={cn("min-w-0", className)}>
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
        "border-transparent whitespace-nowrap",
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
  const i18n = useI18n();
  const t = i18n.t;
  const lang = i18n.lang || "en";
  const { open: openMobileNav } = useContext(MobileNavContext);
  const { devices, loading: devicesLoading, error: devicesError, refresh: refreshDevices, poll: pollDevices } = useDevices();
  const [deviceQuery, setDeviceQuery] = useState("");
  const [regionFilter, setRegionFilter] = useState("");
  const [regionTarget, setRegionTarget] = useState<RegionDialogTarget | null>(null);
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

  /* Beszel-style foreground live meter refresh (every 2s while tab visible,
   * using silent polling so SSE stays connected without loading flashes). */
  useEffect(() => {
    if (devices.length === 0) return;
    if (typeof document === "undefined" || document.visibilityState !== "hidden") {
      pollDevices?.(true);
    }
    const timer = window.setInterval(() => {
      if (typeof document !== "undefined" && document.visibilityState === "hidden") return;
      pollDevices?.(true);
    }, 2000);
    return () => window.clearInterval(timer);
  }, [devices.length, pollDevices]);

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
  const [hintsOpenOverride, setHintsOpenOverride] = useState<boolean | null>(null);
  const [androidTrying, setAndroidTrying] = useState(false);
  const [configError, setConfigError] = useState("");
  const [latestReleaseTag, setLatestReleaseTag] = useState("");
  const [updatingDevices, setUpdatingDevices] = useState<Record<string, boolean>>({});
  const [updateNotice, setUpdateNotice] = useState<{
    deviceId: string;
    deviceName: string;
    kind: "success" | "info" | "warning" | "error";
    text: string;
    legacyCmd?: string;
    downloadUrl?: string;
  } | null>(null);
  const [copiedId, copy] = useCopy();

  useEffect(() => {
    const ac = new AbortController();
    fetchLatestRelease(ac.signal)
      .then((res) => {
        if (res?.tag) setLatestReleaseTag(res.tag);
      })
      .catch(() => {
        /* release lookup is optional */
      });
    return () => ac.abort();
  }, []);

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

  const buildLegacyUpgradeCmd = useCallback((d: DeviceInfo): string => {
    const devFlavor = clientFlavorFromVersion(d.version);
    const os = (d.os || "").toLowerCase();
    if (os === "windows") {
      const flArg = devFlavor === "rs" ? " -Client rs" : "";
      const idArg = ` -Id '${d.id.replaceAll("'", "''")}'`;
      return `powershell -Command "iwr -useb '${HTTP}${H}/run.ps1' | iex; RDev${idArg}${flArg}"`;
    }
    const flArg = devFlavor === "rs" ? " --client rs" : "";
    return `curl -sL '${HTTP}${H}/run.sh' | sh -s -- -i ${shellQuote(d.id)}${flArg}`;
  }, []);

  const handleUpdateDevice = useCallback(
    async (d: DeviceInfo) => {
      const deviceName = d.displayName || d.id;
      setUpdatingDevices((prev) => ({ ...prev, [d.id]: true }));
      try {
        const res: ClientUpdateResult = await triggerClientUpdate(
          d.id,
          latestReleaseTag || undefined,
        );
        const target = res.targetVersion || latestReleaseTag || "latest";
        if (res.status === "updating") {
          setUpdateNotice({
            deviceId: d.id,
            deviceName,
            kind: "success",
            text: t("index.updateTriggered", { device: deviceName, version: target }),
          });
          window.setTimeout(() => refreshDevices(), 4000);
          window.setTimeout(() => refreshDevices(), 10000);
        } else if (res.status === "up_to_date") {
          setUpdateNotice({
            deviceId: d.id,
            deviceName,
            kind: "info",
            text: t("index.updateUpToDate", { device: deviceName }),
          });
        } else if (res.status === "legacy_unsupported") {
          setUpdateNotice({
            deviceId: d.id,
            deviceName,
            kind: "warning",
            text: t("index.updateLegacy", {
              device: deviceName,
              version: d.version || res.currentVersion || "-",
            }),
            legacyCmd: buildLegacyUpgradeCmd(d),
          });
        } else if (res.status === "unsupported") {
          setUpdateNotice({
            deviceId: d.id,
            deviceName,
            kind: "info",
            text: res.downloadUrl
              ? t("index.updateAndroid", { device: deviceName })
              : t("index.updateUnsupported", { device: deviceName }),
            downloadUrl: res.downloadUrl,
          });
        } else {
          setUpdateNotice({
            deviceId: d.id,
            deviceName,
            kind: "error",
            text: `${deviceName}: ${res.message || t("common.error")}`,
          });
        }
      } catch (err) {
        setUpdateNotice({
          deviceId: d.id,
          deviceName,
          kind: "error",
          text: `${deviceName}: ${err instanceof Error ? err.message : t("common.error")}`,
        });
      } finally {
        setUpdatingDevices((prev) => {
          const next = { ...prev };
          delete next[d.id];
          return next;
        });
      }
    },
    [buildLegacyUpgradeCmd, latestReleaseTag, refreshDevices, t],
  );

  const outdatedDevices = useMemo(
    () => devices.filter((d) => isUpdateAvailable(d.version, latestReleaseTag)),
    [devices, latestReleaseTag],
  );

  const handleUpdateAll = useCallback(async () => {
    const targets = outdatedDevices.filter((d) => d.canSelfUpdate);
    const list = targets.length > 0 ? targets : outdatedDevices.slice(0, 1);
    for (const d of list) {
      await handleUpdateDevice(d);
    }
  }, [handleUpdateDevice, outdatedDevices]);

  const regionCounts = useMemo(() => {
    const counts = new Map<string, number>();
    for (const d of devices) {
      const code = normalizeRegionCode(d.region?.countryCode);
      if (code) counts.set(code, (counts.get(code) ?? 0) + 1);
    }
    return [...counts.entries()]
      .sort((a, b) => (b[1] !== a[1] ? b[1] - a[1] : a[0].localeCompare(b[0])))
      .map(([code, count]) => ({ code, count, name: getRegionName(code, lang) }));
  }, [devices, lang]);

  useEffect(() => {
    if (regionFilter && !regionCounts.some((item) => item.code === regionFilter)) {
      setRegionFilter("");
    }
  }, [regionCounts, regionFilter]);

  const normalizedDeviceQuery = deviceQuery.trim().toLowerCase();
  const isFiltered = Boolean(normalizedDeviceQuery || regionFilter);
  const visibleDevices = useMemo(() => {
    let filtered = devices;
    if (regionFilter) {
      filtered = filtered.filter((d) => normalizeRegionCode(d.region?.countryCode) === regionFilter);
    }
    if (normalizedDeviceQuery) {
      filtered = filtered.filter(
        (d) =>
          [d.id, d.displayName, d.os, d.osName, d.version, d.metrics?.osName].some((v) =>
            v?.toLowerCase().includes(normalizedDeviceQuery),
          ) || matchesRegionQuery(d.region, normalizedDeviceQuery),
      );
    }
    if (sortKey === "default") return filtered;
    const dir = sortDesc ? -1 : 1;
    return filtered.slice().sort((a, b) => {
      switch (sortKey) {
        case "name":
          return (a.displayName || a.id).localeCompare(b.displayName || b.id) * dir;
        case "region": {
          const ar = normalizeRegionCode(a.region?.countryCode) || "ZZZ";
          const br = normalizeRegionCode(b.region?.countryCode) || "ZZZ";
          if (ar !== br) return ar.localeCompare(br) * dir;
          return (a.displayName || a.id).localeCompare(b.displayName || b.id) * dir;
        }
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
        case "version": {
          const cmp = compareVersionStrings(a.version, b.version);
          if (cmp !== 0) return cmp * dir;
          return (new Date(a.connectedAt).getTime() - new Date(b.connectedAt).getTime()) * dir;
        }
        default:
          return 0;
      }
    });
  }, [devices, normalizedDeviceQuery, regionFilter, sortKey, sortDesc]);

  const totalSessions = useMemo(
    () => devices.reduce((sum, d) => sum + Number(d.sessions ?? 0), 0),
    [devices],
  );
  const totalForwards = useMemo(
    () => devices.reduce((sum, d) => sum + Number(d.forwards ?? 0), 0),
    [devices],
  );
  const hintsOpen = hintsOpenOverride ?? devices.length === 0;
  const viewModeOptions = useMemo(
    () => [
      {
        value: "table" as const,
        label: <Icon name="ListView" className="size-3.5" />,
        ariaLabel: t("index.viewTable"),
        title: t("index.viewTable"),
      },
      {
        value: "grid" as const,
        label: <Icon name="GridView" className="size-3.5" />,
        ariaLabel: t("index.viewGrid"),
        title: t("index.viewGrid"),
      },
    ],
    [t],
  );
  const ariaSortFor = (key: DeviceSortKey): "ascending" | "descending" | "none" =>
    sortKey === key ? (sortDesc ? "descending" : "ascending") : "none";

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
    <div className="page-content-wide mx-auto max-w-[1720px]">
      {/* Heading */}
      <div className="flex flex-wrap items-end justify-between gap-3">
        <div className="min-w-0">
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

        <div className="flex flex-wrap items-center gap-2 text-xs">
          <Link
            to="/sessions"
            className="inline-flex h-8 items-center gap-1.5 rounded-md border border-border-seam bg-card px-2.5 text-muted-foreground transition-colors hover:bg-state-hover hover:text-foreground focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-ring max-md:pointer-coarse:h-10"
          >
            <Icon name="Terminal" className="size-3.5" />
            <span>{t("index.activeSessions")}</span>
            <span className="font-mono font-semibold tabular-nums text-foreground">
              {totalForwards > 0 ? `${totalSessions}/${totalForwards}` : totalSessions}
            </span>
          </Link>
          {latestReleaseTag && (
            <span
              className={cn(
                "inline-flex h-8 items-center gap-1.5 rounded-md border px-2.5 font-mono text-2xs font-medium",
                outdatedDevices.length > 0
                  ? "border-attention/40 bg-attention/10 text-warning-text"
                  : "border-border-seam bg-card text-muted-foreground",
              )}
            >
              {t("index.latestRelease", { version: latestReleaseTag })}
            </span>
          )}
        </div>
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
              {isFiltered ? `${visibleDevices.length}/${devices.length}` : devices.length}
            </span>
          </CardTitle>
          <div className={cn("flex flex-wrap items-center gap-2", (devices.length > 0 || deviceQuery.length > 0) && "w-full sm:w-auto")}>
            {outdatedDevices.length > 0 && (
              <Button
                variant="outline"
                size="sm"
                className="h-8 gap-1.5 border-attention/50 px-2.5 text-xs text-warning-text hover:bg-attention/10 max-md:pointer-coarse:h-10"
                disabled={Object.keys(updatingDevices).length > 0}
                onClick={handleUpdateAll}
              >
                <Icon
                  name={Object.keys(updatingDevices).length > 0 ? "Spinner" : "ArrowUp"}
                  className={cn(
                    "size-3.5",
                    Object.keys(updatingDevices).length > 0 && "animate-spin motion-reduce:animate-none",
                  )}
                />
                <span>{t("index.updateAll", { n: outdatedDevices.length })}</span>
              </Button>
            )}
            {(devices.length > 0 || deviceQuery.length > 0) && (
              <div className="relative min-w-0 flex-1 sm:w-64 sm:flex-none">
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
            <SegmentedControl
              value={viewMode}
              options={viewModeOptions}
              onChange={handleViewMode}
              ariaLabel={t("index.viewMode")}
              itemClassName="w-7 px-0 max-md:pointer-coarse:w-9"
            />
            <Button
              variant="outline"
              size="sm"
              className="h-8 max-md:pointer-coarse:h-10"
              disabled={devicesLoading}
              aria-label={t("files.refresh")}
              onClick={refreshDevices}
            >
              <Icon name="Refresh" className={cn(devicesLoading && "animate-spin motion-reduce:animate-none")} />
              <span className="hidden sm:inline">{t("files.refresh")}</span>
            </Button>
          </div>
        </CardHeader>

        {regionCounts.length > 0 && (
          <div
            role="group"
            aria-label={t("region.filterLabel")}
            data-region-filter-bar=""
            className="scrollbar-none flex items-center gap-1.5 overflow-x-auto border-b border-border-seam/70 bg-surface-raised/35 px-4 py-2"
          >
            <button
              type="button"
              aria-pressed={regionFilter === ""}
              onClick={() => setRegionFilter("")}
              className={cn(
                "inline-flex h-7 shrink-0 cursor-pointer items-center gap-1.5 rounded-full border px-2.5 text-xs transition-colors",
                regionFilter === ""
                  ? "border-primary/40 bg-primary/10 font-medium text-foreground"
                  : "border-border-seam bg-card text-muted-foreground hover:bg-state-hover hover:text-foreground",
              )}
            >
              <span>{t("region.all")}</span>
              <span className="font-mono text-2xs tabular-nums opacity-75">{devices.length}</span>
            </button>
            {regionCounts.map((item) => {
              const active = regionFilter === item.code;
              return (
                <button
                  key={item.code}
                  type="button"
                  aria-pressed={active}
                  onClick={() => setRegionFilter(active ? "" : item.code)}
                  className={cn(
                    "inline-flex h-7 shrink-0 cursor-pointer items-center gap-1.5 rounded-full border px-2.5 text-xs transition-colors",
                    active
                      ? "border-primary/40 bg-primary/10 font-medium text-foreground"
                      : "border-border-seam bg-card text-muted-foreground hover:bg-state-hover hover:text-foreground",
                  )}
                >
                  <CountryFlag code={item.code} />
                  <span>{item.name}</span>
                  <span className="font-mono text-2xs tabular-nums opacity-75">{item.count}</span>
                </button>
              );
            })}
          </div>
        )}

        {updateNotice && (
          <div
            role="status"
            className={cn(
              "flex flex-wrap items-center justify-between gap-2 border-b border-border-seam px-4 py-2.5 text-xs",
              updateNotice.kind === "error"
                ? "bg-destructive/5 text-destructive-text"
                : updateNotice.kind === "warning"
                  ? "bg-attention/10 text-warning-text"
                  : updateNotice.kind === "success"
                    ? "bg-success/10 text-success-foreground"
                    : "bg-muted/40 text-foreground",
            )}
          >
            <span className="min-w-0 flex-1 break-words">{updateNotice.text}</span>
            <div className="flex shrink-0 flex-wrap items-center gap-1.5">
              {updateNotice.legacyCmd && (
                <>
                  <Button
                    variant="outline"
                    size="sm"
                    className="h-7 gap-1 px-2 text-xs"
                    onClick={() => copy(`upgrade:${updateNotice.deviceId}`, updateNotice.legacyCmd!)}
                  >
                    <Icon
                      name={copiedId === `upgrade:${updateNotice.deviceId}` ? "Check" : "Copy"}
                      className="size-3.5"
                    />
                    {copiedId === `upgrade:${updateNotice.deviceId}`
                      ? t("common.copied")
                      : t("index.copyUpgradeCmd")}
                  </Button>
                  <Button variant="outline" size="sm" className="h-7 gap-1 px-2 text-xs" asChild>
                    <Link to={`/terminal?device=${encodeURIComponent(updateNotice.deviceId)}`}>
                      <Icon name="Terminal" className="size-3.5" />
                      {t("index.openTerminal")}
                    </Link>
                  </Button>
                </>
              )}
              {updateNotice.downloadUrl && (
                <Button variant="outline" size="sm" className="h-7 gap-1 px-2 text-xs" asChild>
                  <a href={updateNotice.downloadUrl}>
                    <Icon name="Download" className="size-3.5" />
                    {t("index.androidDownloadApk")}
                  </a>
                </Button>
              )}
              <Button
                variant="ghost"
                size="icon"
                className="size-6"
                aria-label={t("common.close")}
                onClick={() => setUpdateNotice(null)}
              >
                <Icon name="X" className="size-3.5" />
              </Button>
            </div>
          </div>
        )}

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
                    <Icon name={isFiltered ? "Search" : "Radio"} className="size-8 opacity-30" />
                    <span className="text-sm">
                      {devicesError
                        ? t("common.error")
                        : isFiltered
                          ? t("rail.noMatches")
                          : t("index.waitingDevices")}
                    </span>
                  </>
                )}
              </div>
            </div>
          ) : (
            <div className="grid grid-cols-1 gap-3 p-4 md:grid-cols-2 xl:grid-cols-3 2xl:grid-cols-4 min-[2100px]:grid-cols-5">
              {visibleDevices.map((d) => {
                const encodedId = encodeURIComponent(d.id);
                const netRate =
                  d.metrics && (d.metrics.netRxBps !== undefined || d.metrics.netTxBps !== undefined)
                    ? `↓ ${formatRate(d.metrics.netRxBps)} · ↑ ${formatRate(d.metrics.netTxBps)}`
                    : "—";
                const hasUpdate = isUpdateAvailable(d.version, latestReleaseTag);
                const isUpdating = Boolean(updatingDevices[d.id]);
                const isCopied =
                  copiedId?.startsWith("conn:") &&
                  copiedId.slice(copiedId.indexOf(":", 5) + 1) === d.id;
                return (
                  <div
                    key={d.id}
                    className="flex flex-col justify-between gap-3 rounded-lg border border-border-seam bg-card p-3.5 transition-colors hover:border-border"
                  >
                    <div className="flex items-start justify-between gap-2">
                      <Link
                        to={`/monitor?device=${encodedId}`}
                        className="flex min-w-0 items-center gap-2 font-semibold hover:underline"
                      >
                        <StatusDot online pulse className="size-2.5" />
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
                            className="inline-flex cursor-pointer items-center gap-0.5 rounded bg-attention/15 px-1.5 py-0.5 font-mono text-2xs font-medium whitespace-nowrap text-warning-text hover:bg-attention/25"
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
                      <div className="flex items-center gap-0.5">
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
                      </div>
                      <div className="flex items-center gap-0.5">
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
                              {isUpdating ? t("index.updating") : t("index.updateAvailable", { version: latestReleaseTag })}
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
                            <DropdownMenuItem disabled={isUpdating} onSelect={() => handleUpdateDevice(d)}>
                              <Icon name={isUpdating ? "Spinner" : "ArrowUp"} />
                              {hasUpdate
                                ? t("index.updateAvailable", { version: latestReleaseTag })
                                : t("index.updateClient")}
                            </DropdownMenuItem>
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
                          </DropdownMenuContent>
                        </DropdownMenu>
                      </div>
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
              <TableHead className="min-w-[200px] whitespace-nowrap first:pl-4 md:w-[24%]" aria-sort={ariaSortFor("name")}>
                <button type="button" className="inline-flex h-full cursor-pointer items-center gap-1 whitespace-nowrap hover:text-foreground" onClick={() => toggleSort("name")}>
                  {t("index.deviceId")}
                  {sortKey === "name" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                </button>
              </TableHead>
              <TableHead className="hidden whitespace-nowrap md:table-cell md:w-[13%] md:min-w-[136px]" aria-sort={ariaSortFor("cpu")}>
                <button type="button" className="inline-flex h-full cursor-pointer items-center gap-1 whitespace-nowrap hover:text-foreground" onClick={() => toggleSort("cpu")}>
                  {t("index.cpu")}
                  {sortKey === "cpu" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                </button>
              </TableHead>
              <TableHead className="hidden whitespace-nowrap md:table-cell md:w-[13%] md:min-w-[136px]" aria-sort={ariaSortFor("memory")}>
                <button type="button" className="inline-flex h-full cursor-pointer items-center gap-1 whitespace-nowrap hover:text-foreground" onClick={() => toggleSort("memory")}>
                  {t("index.memory")}
                  {sortKey === "memory" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                </button>
              </TableHead>
              <TableHead className="hidden whitespace-nowrap lg:table-cell lg:w-[13%] lg:min-w-[136px]" aria-sort={ariaSortFor("disk")}>
                <button type="button" className="inline-flex h-full cursor-pointer items-center gap-1 whitespace-nowrap hover:text-foreground" onClick={() => toggleSort("disk")}>
                  {t("index.disk")}
                  {sortKey === "disk" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                </button>
              </TableHead>
              <TableHead className="hidden whitespace-nowrap xl:table-cell xl:w-[12%] xl:min-w-[152px]" aria-sort={ariaSortFor("net")}>
                <button type="button" className="inline-flex h-full cursor-pointer items-center gap-1 whitespace-nowrap hover:text-foreground" onClick={() => toggleSort("net")}>
                  {t("index.network")}
                  {sortKey === "net" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                </button>
              </TableHead>
              <TableHead className="hidden whitespace-nowrap xl:table-cell xl:w-[12%] xl:min-w-[164px]" aria-sort={ariaSortFor("version")}>
                <button type="button" className="inline-flex h-full cursor-pointer items-center gap-1 whitespace-nowrap hover:text-foreground" onClick={() => toggleSort("version")}>
                  {t("index.version")}
                  {sortKey === "version" && <Icon name={sortDesc ? "ArrowDown" : "ArrowUp"} className="size-3" />}
                </button>
              </TableHead>
              <TableHead className="hidden whitespace-nowrap lg:table-cell lg:w-[10%] lg:min-w-[136px]">
                {t("index.status")}
              </TableHead>
              <TableHead className="w-[1%] whitespace-nowrap text-right last:pr-4">
                {t("files.actions")}
              </TableHead>
            </TableRow>
          </TableHeader>
          <TableBody className="block md:table-row-group">
            {visibleDevices.length === 0 && (
              <TableRow className="block md:table-row">
                <TableCell colSpan={8} className="flex h-32 items-center justify-center text-center md:table-cell">
                  <div className="flex flex-col items-center gap-2 text-muted-foreground" role="status">
                    {devicesLoading && devices.length === 0 ? (
                      <>
                        <Icon name="Spinner" className="size-6 animate-spin motion-reduce:animate-none" />
                        <span className="text-sm">{t("common.loading")}</span>
                      </>
                    ) : (
                      <>
                        <Icon name={isFiltered ? "Search" : "Radio"} className="size-8 opacity-30" />
                        <span className="text-sm">
                          {devicesError
                            ? t("common.error")
                            : isFiltered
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
              const encodedId = encodeURIComponent(d.id);
              const hasUpdate = isUpdateAvailable(d.version, latestReleaseTag);
              const isUpdating = Boolean(updatingDevices[d.id]);
              const isCopied =
                copiedId?.startsWith("conn:") &&
                copiedId.slice(copiedId.indexOf(":", 5) + 1) === d.id;
              const sessionCount = Number(d.sessions ?? 0);
              const forwardCount = Number(d.forwards ?? 0);
              const hasMetrics = Boolean(d.metrics);
              return (
                <TableRow key={d.id} className="grid grid-cols-2 gap-y-2 p-3 md:table-row md:p-0">
                  <TableCell className="col-span-2 block min-w-0 font-semibold md:table-cell md:py-2.5 md:first:pl-4" aria-label={t("index.deviceId")}>
                    <Link
                      to={`/monitor?device=${encodedId}`}
                      className="inline-flex max-w-full items-center gap-2 hover:underline md:max-w-72"
                      title={d.displayName && d.displayName !== d.id ? `${d.displayName} (${d.id})` : d.id}
                    >
                      <StatusDot online />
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
                  <TableCell className="hidden whitespace-nowrap md:table-cell md:pr-4">
                    <MetricMeter value={d.metrics?.cpu} ariaLabel={t("index.cpu")} compact className="w-full min-w-24" />
                  </TableCell>
                  <TableCell className="hidden whitespace-nowrap md:table-cell md:pr-4">
                    <MetricMeter value={d.metrics?.memPct} ariaLabel={t("index.memory")} compact className="w-full min-w-24" />
                  </TableCell>
                  <TableCell className="hidden whitespace-nowrap lg:table-cell lg:pr-4">
                    <MetricMeter value={d.metrics?.diskPct} warn={75} crit={90} ariaLabel={t("index.disk")} compact className="w-full min-w-24" />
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
                              className="inline-flex cursor-pointer items-center gap-0.5 rounded bg-attention/15 px-1.5 py-0.5 font-mono text-2xs font-medium whitespace-nowrap text-warning-text hover:bg-attention/25"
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
                  <TableCell className="col-span-2 block whitespace-nowrap lg:table-cell">
                    <div className="inline-flex flex-wrap items-center gap-1.5 whitespace-nowrap">
                      <Badge
                        variant="outline"
                        className={cn(
                          "border-transparent whitespace-nowrap",
                          d.hasPassword
                            ? "bg-success/15 text-success-foreground"
                            : "bg-attention/15 text-warning-text",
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
                    <div className="inline-flex w-full items-center justify-start gap-0.5 md:w-auto md:justify-end">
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
                          <DropdownMenuItem disabled={isUpdating} onSelect={() => handleUpdateDevice(d)}>
                            <Icon name={isUpdating ? "Spinner" : "ArrowUp"} />
                            {hasUpdate
                              ? t("index.updateAvailable", { version: latestReleaseTag })
                              : t("index.updateClient")}
                          </DropdownMenuItem>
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
      <Card className="min-w-0 overflow-hidden">
        <CardHeader className="flex-row flex-wrap items-center justify-between gap-3 space-y-0 border-b border-border-seam px-4 py-3">
          <CardTitle className="flex items-center gap-2 text-sm font-semibold">
            <Icon name="Rocket" className="size-4 text-muted-foreground" />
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
        <CardContent className="pt-4">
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

            <TabsContent value="linux" className="pt-3">
              <div className="grid grid-cols-1 gap-4 xl:grid-cols-2">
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
              </div>
            </TabsContent>

            <TabsContent value="win" className="pt-3">
              <div className="grid grid-cols-1 gap-4 xl:grid-cols-2">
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
              </div>
            </TabsContent>

            <TabsContent value="win7" className="pt-3">
              <p className="mb-3 text-xs text-muted-foreground">{t("index.win7TLSHint")}</p>
              <div className="grid grid-cols-1 gap-4 xl:grid-cols-2">
                <CmdGroup
                  label={t("index.win7Step1")}
                  cmd={cmds.w7Path}
                  cmdId="w7Path"
                  copiedId={copiedId}
                  onCopy={copy}
                  t={t}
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
                <CmdGroup
                  label={t("index.win7Step2", { password: pwPlaceholder })}
                  cmd={cmds.w7Pw}
                  cmdId="w7Pw"
                  className="xl:col-span-2"
                  {...cmdProps}
                />
              </div>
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
      <Card className="min-w-0 overflow-hidden">
        <CardHeader className={cn("flex-row items-center justify-between gap-2 space-y-0 px-4 py-3", hintsOpen && "border-b border-border-seam")}>
          <CardTitle className="flex items-center gap-2 text-sm font-semibold">
            <Icon name="Terminal" className="size-4 text-muted-foreground" />
            <span>{t("index.hintsTitle")}</span>
          </CardTitle>
          <Button
            variant="ghost"
            size="sm"
            className="h-8 gap-1.5 px-2.5 text-xs text-muted-foreground hover:text-foreground max-md:pointer-coarse:h-10"
            aria-expanded={hintsOpen}
            onClick={() => setHintsOpenOverride(!hintsOpen)}
          >
            <span>{hintsOpen ? t("index.hintsCollapse") : t("index.hintsExpand")}</span>
            <Icon
              name={hintsOpen ? "ChevronUp" : "ChevronDown"}
              className="size-3.5"
            />
          </Button>
        </CardHeader>
        <DisclosureBody open={hintsOpen}>
          <CardContent className="grid min-w-0 grid-cols-1 gap-5 p-4 md:grid-cols-2 xl:grid-cols-3 lg:p-5">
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
        </DisclosureBody>
      </Card>

      <RegionDialog
        target={regionTarget}
        onClose={() => setRegionTarget(null)}
        onSaved={() => refreshDevices()}
      />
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
