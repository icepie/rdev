export function compareVersionStrings(a?: string, b?: string): number {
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

export function isUpdateAvailable(deviceVersion?: string, latestTag?: string): boolean {
  const cur = parseVersionTriplet(deviceVersion);
  const lat = parseVersionTriplet(latestTag);
  if (!cur || !lat) return false;
  for (let i = 0; i < 3; i++) {
    if (lat[i] !== cur[i]) return lat[i] > cur[i];
  }
  return false;
}
