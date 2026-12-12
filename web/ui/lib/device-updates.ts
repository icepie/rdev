import type { DeviceInfo, MetricsSummary } from "./api";

export interface DashboardUpdate {
  id: string;
  sessions?: number;
  forwards?: number;
  metrics: MetricsSummary | null;
}

// The snapshot contains JSON values (including nested desktop capabilities).
// Compare only the device being reconciled, without allocating serialized lists.
function sameJSON(a: unknown, b: unknown): boolean {
  if (a === b) return true;
  if (!a || !b || typeof a !== "object" || typeof b !== "object") return false;
  if (Array.isArray(a) !== Array.isArray(b)) return false;
  const keys = Object.keys(a);
  if (keys.length !== Object.keys(b).length) return false;
  return keys.every(key => Object.hasOwn(b, key) &&
    sameJSON((a as Record<string, unknown>)[key], (b as Record<string, unknown>)[key]));
}

export function reconcileDevices(previous: DeviceInfo[], snapshot: DeviceInfo[]): DeviceInfo[] {
  if (!previous.length) return snapshot;
  const byId = new Map(previous.map(d => [d.id, d]));
  const result = snapshot.map(d => {
    const old = byId.get(d.id);
    return old && sameJSON(old, d) ? old : d;
  });
  return result.length === previous.length && result.every((d, i) => d === previous[i]) ? previous : result;
}

// Membership is authoritative only in a full snapshot. Ignore late events
// for departed devices and keep references for rows the batch didn't change.
export function mergeDashboardUpdates(previous: DeviceInfo[], updates: Map<string, DashboardUpdate>): DeviceInfo[] {
  if (!updates.size) return previous;
  let result: DeviceInfo[] | undefined;
  previous.forEach((device, index) => {
    const patch = updates.get(device.id);
    if (!patch) return;
    const { metrics, sessions = 0, forwards = 0 } = patch;
    if (sessions === device.sessions && forwards === device.forwards && metrics?.ts === device.metrics?.ts &&
        sameJSON(metrics, device.metrics ?? null)) return;
    result ??= previous.slice();
    result[index] = { ...device, sessions, forwards, metrics };
    if (metrics?.osName) result[index].osName = metrics.osName;
    if (metrics?.osId) result[index].osId = metrics.osId;
  });
  return result ?? previous;
}
