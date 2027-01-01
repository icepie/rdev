/** Admin-token and HTTP/WS plumbing. Token travels as `?token=` query param,
 * matching the server's auth contract; it is persisted in localStorage once
 * seen in the URL so bare reloads keep working. */

const TOKEN_KEY = "rdevAdminToken";

let adminToken = (() => {
  if (typeof window === "undefined") return "";
  const fromURL = new URLSearchParams(window.location.search).get("token");
  if (fromURL) {
    localStorage.setItem(TOKEN_KEY, fromURL);
    return fromURL;
  }
  return localStorage.getItem(TOKEN_KEY) || "";
})();

/** Called by the app when a request fails with 401. Should prompt and return
 * a new token, or null when the user cancels. */
let onUnauthorized: (() => Promise<string | null>) | null = null;
export function setUnauthorizedHandler(fn: () => Promise<string | null>) {
  onUnauthorized = fn;
}

let tokenGen = 0;
function setAdminToken(token: string) {
  adminToken = token;
  tokenGen++;
  localStorage.setItem(TOKEN_KEY, token);
  window.dispatchEvent(new Event("rdev-admin-token"));
}

export function authURL(path: string): string {
  if (!adminToken) return path;
  return (
    path + (path.includes("?") ? "&" : "?") + "token=" + encodeURIComponent(adminToken)
  );
}

export class UnauthorizedError extends Error {
  constructor() {
    super("unauthorized");
    this.name = "UnauthorizedError";
  }
}

/** fetch with token attached; on 401 asks the handler once for a new token
 * and retries. Throws UnauthorizedError when no token is provided. */
export async function apiFetch(
  path: string,
  init?: RequestInit,
): Promise<Response> {
  const sentGen = tokenGen;
  let r = await fetch(authURL(path), init);
  if (r.status === 401 && onUnauthorized) {
    if (tokenGen !== sentGen && adminToken) {
      // Token was refreshed while this request was in flight; the 401 is
      // stale — retry with the new token instead of prompting again.
      r = await fetch(authURL(path), init);
    } else {
      const token = await onUnauthorized();
      if (token) {
        setAdminToken(token);
        r = await fetch(authURL(path), init);
      }
    }
  }
  if (r.status === 401) throw new UnauthorizedError();
  return r;
}

export async function apiJSON<T>(path: string, init?: RequestInit): Promise<T> {
  const r = await apiFetch(path, init);
  if (!r.ok) throw new Error(`${r.status} ${r.statusText}`);
  return (await r.json()) as T;
}

export function wsURL(path: string): string {
  const proto = location.protocol === "https:" ? "wss:" : "ws:";
  return `${proto}//${location.host}${authURL(path)}`;
}

/** True when the server requires an admin token and we hold a valid one, in
 * which case the server skips per-device password checks (see
 * Server.deviceAuthBypassed). Cached; retries after a failed fetch (e.g. the
 * config request raced the first 401 token prompt). */
let bypassCache: Promise<boolean> | null = null;
export function deviceAuthBypassed(): Promise<boolean> {
  if (!bypassCache) {
    bypassCache = apiJSON<{ authRequired?: string }>("/api/config")
      .then((c) => c.authRequired === "true" && adminToken !== "")
      .catch(() => {
        bypassCache = null;
        return false;
      });
  }
  return bypassCache;
}

/* ── Per-device remembered passwords (unchanged storage contract) ── */

function passwordKey(deviceId: string): string {
  return "rdev.devicePassword." + deviceId;
}

export function getDevicePassword(deviceId: string): string {
  if (!deviceId) return "";
  return localStorage.getItem(passwordKey(deviceId)) || "";
}

export function rememberDevicePassword(deviceId: string, password: string) {
  if (!deviceId || !password) return;
  localStorage.setItem(passwordKey(deviceId), password);
}

export function forgetDevicePassword(deviceId: string) {
  if (!deviceId) return;
  localStorage.removeItem(passwordKey(deviceId));
}

/* ── Device list (shared shape with /api/clients) ── */

export interface MetricsSummary {
  ts: number;
  uptimeSec?: number;
  cpu: number;
  memPct: number;
  diskPct: number;
  netRxBps?: number;
  netTxBps?: number;
  load1?: number;
  tempMax?: number;
  batteryPct?: number;
  batteryState?: string;
  gpuPct?: number;
  powerW?: number;
  osName?: string;
  osId?: string;
  arch?: string;
  clientFlavor?: string;
}

export interface HostGPUInfo {
  id?: string;
  name: string;
  memTotalMB?: number;
  cores?: number;
}

export interface HostProfile {
  collectedAt?: string;
  hostname?: string;
  clientFlavor?: string;
  os?: string;
  osName?: string;
  osId?: string;
  kernel?: string;
  arch?: string;
  hostModel?: string;
  cpuModel?: string;
  cpuCores?: number;
  cpuThreads?: number;
  cpuSockets?: number;
  memoryTotal?: number;
  swapTotal?: number;
  bootTime?: number;
  timezone?: string;
  localIps?: string[];
  gpus?: HostGPUInfo[];
}

export interface HostDiskMetric {
  mountpoint: string;
  device?: string;
  fsType?: string;
  total: number;
  used: number;
  pct: number;
  readBps?: number;
  writeBps?: number;
}

export interface HostNetMetric {
  name: string;
  addrs?: string[];
  rxBps?: number;
  txBps?: number;
  totalRx?: number;
  totalTx?: number;
}

export interface HostGPUMetric {
  id: string;
  name: string;
  usagePct: number;
  rendererPct?: number;
  tilerPct?: number;
  encPct?: number;
  decPct?: number;
  cores?: number;
  memUsedMB?: number;
  memTotalMB?: number;
  tempC?: number;
  powerW?: number;
}

export interface HostBattery {
  percent: number;
  state?: string;
  onAC?: boolean;
  charging?: boolean;
  full?: boolean;
  cycles?: number;
  healthPct?: number;
  condition?: string;
  tempC?: number;
  voltageV?: number;
  amperageA?: number;
  powerW?: number;
  timeToEmptySec?: number;
  timeToFullSec?: number;
  adapterWatts?: number;
  adapterName?: string;
}

export interface HostMetrics {
  ts: number;
  uptimeSec?: number;
  cpu: number;
  cpuBreakdown?: number[];
  cpuPerCore?: number[];
  loadAvg?: [number, number, number];
  hasLoadAvg?: boolean;
  memTotal: number;
  memUsed: number;
  memBuffCache?: number;
  memWired?: number;
  memCompressed?: number;
  memPressure?: number;
  memPressureLevel?: number;
  memPct: number;
  swapTotal?: number;
  swapUsed?: number;
  diskTotal?: number;
  diskUsed?: number;
  diskPct?: number;
  diskReadBps?: number;
  diskWriteBps?: number;
  diskReadOps?: number;
  diskWriteOps?: number;
  disks?: HostDiskMetric[];
  netRxBps?: number;
  netTxBps?: number;
  netRxTotal?: number;
  netTxTotal?: number;
  netIfaces?: HostNetMetric[];
  temperatures?: Record<string, number>;
  batteryPct?: number;
  batteryState?: string;
  battery?: HostBattery;
  powerW?: number;
  gpus?: HostGPUMetric[];
  clientRss?: number;
}

export interface HostProcess {
  pid: number;
  ppid?: number;
  name: string;
  appName?: string;
  isHelper?: boolean;
  state?: string;
  user?: string;
  cpuPct: number;
  cpuTimeSec?: number;
  gpuPct?: number;
  memBytes: number;
  memPct: number;
  diskReadBps?: number;
  diskWriteBps?: number;
  threads?: number;
  nice?: number;
  startTime?: number;
  exe?: string;
  icon?: string;
  iconKey?: string;
  command?: string;
  restricted?: boolean;
}

export interface HostProcessConnection {
  proto: string;
  localAddr: string;
  remoteAddr?: string;
  state?: string;
}

export interface HostProcessDetail {
  process: HostProcess;
  commandFull?: string;
  cwd?: string;
  parent?: HostProcess;
  children?: HostProcess[];
  memVms?: number;
  diskReadTotal?: number;
  diskWriteTotal?: number;
  openFds?: number;
  ports?: number[];
  connections?: HostProcessConnection[];
  awakeReasons?: string[];
  powerW?: number;
  wakeupsPerSec?: number;
}

export interface DeviceRegion {
  countryCode: string;
  city?: string;
  cityZh?: string;
  label?: string;
  source?: "manual" | "geoip" | "lan" | string;
  ip?: string;
}

export interface DeviceTelemetrySnapshot {
  device: string;
  displayName?: string;
  online: boolean;
  os?: string;
  version?: string;
  connectedAt?: string;
  region?: DeviceRegion | null;
  profile?: HostProfile | null;
  latest?: HostMetrics | null;
  history?: HostMetrics[];
  liveHistory?: HostMetrics[];
  error?: string;
}

export interface HostInspectResult {
  action: string;
  profile?: HostProfile;
  processes?: HostProcess[];
  icons?: Record<string, string>;
  totalCount?: number;
  restricted?: number;
  processDetail?: HostProcessDetail;
  error?: string;
}

export interface DeviceInfo {
  fileOperations?: string[];
  id: string;
  displayName?: string;
  deviceIdentity?: string;
  hostname?: string;
  os?: string;
  osName?: string;
  osId?: string;
  arch?: string;
  version?: string;
  hasPassword: boolean;
  /* Real access password, only present when fetched with ?passwords=1. */
  password?: string;
  connectedAt: string;
  remoteAddr?: string;
  canSelfUpdate?: boolean;
  canSwitchFlavor?: boolean;
  clientFlavor?: string;
  availableFlavors?: string[];
  region?: DeviceRegion | null;
  metrics?: MetricsSummary | null;
  nativeDesktop?: {
    supported?: boolean;
    backend?: string;
    version?: string;
    displayServer?: string;
  };
  [k: string]: unknown;
}

export interface ClientUpdateResult {
  status: "updating" | "up_to_date" | "unsupported" | "legacy_unsupported" | "error";
  currentVersion?: string;
  targetVersion?: string;
  targetFlavor?: string;
  message?: string;
  downloadUrl?: string;
}

export interface LatestReleaseInfo {
  tag: string;
  fresh?: boolean;
}

export function fetchLatestRelease(signal?: AbortSignal): Promise<LatestReleaseInfo> {
  return apiJSON<LatestReleaseInfo>("/api/release/latest", { signal });
}

export function triggerClientUpdate(
  deviceId: string,
  target?: string,
  signal?: AbortSignal,
  flavor?: string,
): Promise<ClientUpdateResult> {
  const payload: Record<string, string> = { device: deviceId };
  if (target) payload.target = target;
  if (flavor) payload.flavor = flavor;
  return apiJSON<ClientUpdateResult>("/api/clients/update", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(payload),
    signal,
  });
}

export function fetchDevices(signal?: AbortSignal, options?: { live?: boolean }): Promise<DeviceInfo[]> {
  return apiJSON<DeviceInfo[]>(options?.live ? "/api/clients?live=1" : "/api/clients", { signal });
}

export function fetchDeviceTelemetry(
  deviceId: string,
  signal?: AbortSignal,
): Promise<DeviceTelemetrySnapshot> {
  return apiJSON<DeviceTelemetrySnapshot>(
    `/api/telemetry?device=${encodeURIComponent(deviceId)}`,
    { signal },
  );
}

export function inspectDevice(
  deviceId: string,
  action: "profile" | "processes" | "process_detail",
  signalOrOpts?: AbortSignal | { pid?: number; signal?: AbortSignal },
): Promise<HostInspectResult> {
  const isSignal = signalOrOpts instanceof AbortSignal;
  const signal = isSignal ? signalOrOpts : signalOrOpts?.signal;
  const pid = isSignal ? undefined : signalOrOpts?.pid;
  const payload = pid !== undefined ? { action, pid } : { action };
  return apiJSON<HostInspectResult>(
    `/api/telemetry/inspect?device=${encodeURIComponent(deviceId)}`,
    {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(payload),
      signal,
    },
  );
}

/* ── Device identity management (/api/identity*) ── */

export interface IdentityRecord {
  identity: string;
  clientId: string;
  displayName?: string;
  revoked: boolean;
  createdAt: string;
  revokedAt?: string;
}

export interface IdentityAuditRecord {
  at: string;
  action: string;
  identity: string;
  clientId: string;
  previousClientId?: string;
}

export interface IdentityHealthSnapshot {
  durable: boolean;
  persistenceFault: boolean;
  initialized: boolean;
}

export interface IdentityAdminSnapshot {
  devices: IdentityRecord[];
  audit: IdentityAuditRecord[];
  health: IdentityHealthSnapshot;
  openMode: boolean;
}

export class IdentityAPIError extends Error {
  status: number;

  constructor(status: number, message: string) {
    super(message);
    this.name = "IdentityAPIError";
    this.status = status;
  }
}

async function postIdentityAction(
  path: string,
  payload: Record<string, unknown>,
  signal?: AbortSignal,
): Promise<void> {
  const res = await apiFetch(path, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(payload),
    signal,
  });
  if (!res.ok) {
    const text = (await res.text().catch(() => "")).trim();
    throw new IdentityAPIError(res.status, text || `${res.status} ${res.statusText}`);
  }
}

export function fetchIdentitySnapshot(
  signalOrOpts?: AbortSignal | { signal?: AbortSignal; auditLimit?: number },
): Promise<IdentityAdminSnapshot> {
  const isSignal = signalOrOpts instanceof AbortSignal;
  const signal = isSignal ? signalOrOpts : signalOrOpts?.signal;
  const auditLimit = isSignal ? undefined : signalOrOpts?.auditLimit;
  const path =
    auditLimit !== undefined
      ? `/api/identity?auditLimit=${encodeURIComponent(String(auditLimit))}`
      : "/api/identity";
  return apiJSON<IdentityAdminSnapshot>(path, { signal });
}

export function renameDeviceIdentity(
  payload: {
    deviceIdentity: string;
    newClientId?: string;
    newDisplayName?: string;
  },
  signal?: AbortSignal,
): Promise<void> {
  const body: Record<string, unknown> = { deviceIdentity: payload.deviceIdentity };
  if (payload.newClientId !== undefined) body.newClientId = payload.newClientId;
  if (payload.newDisplayName !== undefined) body.newDisplayName = payload.newDisplayName;
  return postIdentityAction("/api/identity/rename", body, signal);
}

export function offlineDeviceIdentity(
  deviceIdentity: string,
  signal?: AbortSignal,
): Promise<void> {
  return postIdentityAction("/api/identity/offline", { deviceIdentity }, signal);
}

export function revokeDeviceIdentity(
  deviceIdentity: string,
  signal?: AbortSignal,
): Promise<void> {
  return postIdentityAction("/api/identity/revoke", { deviceIdentity }, signal);
}
