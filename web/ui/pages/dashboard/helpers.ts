import { apiFetch, type DeviceInfo } from "../../lib/api";
import { matchesRegionQuery, normalizeRegionCode } from "../../lib/regions";
import { compareVersionStrings } from "./versions";

/* ── Server endpoint helpers (ported from web/index.html) ── */

export const H = location.host;
export const SSH_HOST = location.hostname;
export const isHTTPS = location.protocol === "https:";
export const WS = isHTTPS ? "wss://" : "ws://";
export const HTTP = isHTTPS ? "https://" : "http://";

export interface ServerConfig {
  sshPort?: string;
  tcpPort?: string;
  kcpPort?: string;
  proxyAddr?: string;
}

export type ClientFlavor = "go" | "rs" | "nx";
export type DeviceViewMode = "table" | "grid";
export type DeviceSortKey =
  | "default"
  | "name"
  | "region"
  | "cpu"
  | "memory"
  | "disk"
  | "net"
  | "version";

export type ConnStrings = {
  ssh: string;
  client: string;
  desktop: string;
  full: string;
};

export interface UpdateNotice {
  deviceId: string;
  deviceName: string;
  kind: "success" | "info" | "warning" | "error";
  text: string;
  legacyCmd?: string;
  downloadUrl?: string;
}

export const DASHBOARD_VIEW_KEY = "rdev.dashboard.viewMode";

export function shellQuote(value: string): string {
  return `'${value.replaceAll("'", "'\\''")}'`;
}

export function clientFlavorFromVersion(version?: string): ClientFlavor {
  return version?.trim().toLowerCase().startsWith("rs/") ? "rs" : "go";
}

export function randomPassword(): string {
  const alphabet =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
  const max = Math.floor(256 / alphabet.length) * alphabet.length;
  let out = "";
  while (out.length < 16) {
    const bytes = crypto.getRandomValues(new Uint8Array(24));
    for (const byte of bytes) {
      if (byte < max) {
        out += alphabet[byte % alphabet.length];
        if (out.length === 16) break;
      }
    }
  }
  return out;
}

export function buildServerList(
  cfg: Pick<ServerConfig, "tcpPort" | "kcpPort">,
): string {
  const host = location.hostname || H.split(":")[0];
  const wsEndpoint = WS + H;
  const tcpEndpoint = cfg.tcpPort ? `tcp://${host}:${cfg.tcpPort}` : "";
  const kcpEndpoint = cfg.kcpPort ? `kcp://${host}:${cfg.kcpPort}` : "";
  return [tcpEndpoint, kcpEndpoint, wsEndpoint].filter(Boolean).join(",");
}

export function buildLegacyUpgradeCmd(d: DeviceInfo): string {
  const devFlavor = clientFlavorFromVersion(d.version);
  const os = (d.os || "").toLowerCase();
  if (os === "windows") {
    const flArg = devFlavor === "rs" ? " -Client rs" : "";
    const idArg = ` -Id '${d.id.replaceAll("'", "''")}'`;
    return `powershell -Command "iwr -useb '${HTTP}${H}/run.ps1' | iex; RDev${idArg}${flArg}"`;
  }
  const flArg = devFlavor === "rs" ? " --client rs" : "";
  return `curl -sL '${HTTP}${H}/run.sh' | sh -s -- -i ${shellQuote(d.id)}${flArg}`;
}

/* Device connection strings: admin login means we can resolve the real
 * device password (?passwords=1) and substitute it for the <password>
 * placeholders; a failed lookup keeps the placeholder. */
export async function buildDeviceConnStrings(
  d: DeviceInfo,
  includePassword: boolean,
  cfg: Required<ServerConfig>,
  t: (k: string) => string,
): Promise<ConnStrings> {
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
  const servers = buildServerList(cfg);
  const SP = cfg.sshPort;
  const PP = cfg.proxyAddr;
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
  if (PP) {
    lines.push(
      `Proxy: curl -x ${shellQuote(`http://${encodeURIComponent(d.id)}:${encodeURIComponent(d.hasPassword ? pw : "")}@${PP}`)} https://example.com`,
      `Proxy (SOCKS5): curl -x ${shellQuote(`socks5://${encodeURIComponent(d.id)}:${encodeURIComponent(d.hasPassword ? pw : "")}@${PP}`)} https://example.com`,
    );
  }
  lines.push(
    "",
    `Local forward: ssh -L 8080:localhost:80 -p ${SP} ${shellQuote(`${d.id}@${sshHost}`)}`,
    `Remote forward: ssh -R 3000:localhost:3000 -p ${SP} ${shellQuote(`${d.id}@${sshHost}`)}`,
    `Git clone: git clone ${shellQuote(`ssh://${encodeURIComponent(d.id)}@${sshHost}:${SP}/home/user/repo.git`)}`,
  );
  return { ssh, client, desktop: desktopURL, full: lines.join("\n") };
}

export function filterAndSortDevices(
  devices: DeviceInfo[],
  regionFilter: string,
  normalizedDeviceQuery: string,
  sortKey: DeviceSortKey,
  sortDesc: boolean,
): DeviceInfo[] {
  let filtered = devices;
  if (regionFilter) {
    filtered = filtered.filter(
      (d) => normalizeRegionCode(d.region?.countryCode) === regionFilter,
    );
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
        return (
          (new Date(a.connectedAt).getTime() - new Date(b.connectedAt).getTime()) * dir
        );
      }
      default:
        return 0;
    }
  });
}
