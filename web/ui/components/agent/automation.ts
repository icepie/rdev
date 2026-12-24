/** Optional virtual agent pointer reported with a desktop automation action. */
export interface AutomationCursor {
  x: number;
  y: number;
  norm?: boolean;
  action?: string;
  seq?: number;
}

/** Server-supplied, conversation-scoped view; capabilities stay in memory. */
export interface AutomationView {
  kind: "browser" | "desktop";
  device: string;
  target?: string;
  source?: string;
  base?: string;
  action: string;
  paused: boolean;
  airhand?: boolean;
  cursor?: AutomationCursor;
}

function parseAutomationCursor(value: unknown): AutomationCursor | undefined {
  if (!value || typeof value !== "object") return undefined;
  const c = value as Record<string, unknown>;
  if (typeof c.x !== "number" || !Number.isFinite(c.x) || typeof c.y !== "number" || !Number.isFinite(c.y)) {
    return undefined;
  }
  return {
    x: c.x,
    y: c.y,
    norm: c.norm === true,
    action: typeof c.action === "string" ? c.action : undefined,
    seq: typeof c.seq === "number" && Number.isFinite(c.seq) ? c.seq : undefined,
  };
}

export function parseAutomation(value: unknown): AutomationView | null {
  if (!value || typeof value !== "object") return null;
  const v = value as Record<string, unknown>;
  if ((v.kind !== "browser" && v.kind !== "desktop") || typeof v.device !== "string" || !v.device) return null;
  if (v.kind === "browser" && (typeof v.base !== "string" || !/^\/api\/browser\/view\/[a-f0-9]{64}$/.test(v.base) || typeof v.target !== "string" || !/^[a-zA-Z0-9_-]+$/.test(v.target))) return null;
  const cursor = parseAutomationCursor(v.cursor);
  return {
    kind: v.kind,
    device: v.device,
    action: typeof v.action === "string" ? v.action : "",
    paused: v.paused === true,
    source: typeof v.source === "string" ? v.source : undefined,
    ...(v.kind === "desktop" && v.airhand === true ? { airhand: true } : {}),
    ...(cursor ? { cursor } : {}),
    ...(v.kind === "browser" ? { base: v.base as string, target: v.target as string } : {}),
  };
}

/** Only the first live automation event in a conversation may reveal its panel.
 * Replayed state counts as already opened; subsequent updates respect dismissal.
 */
export function createAutomationRevealTracker() {
  const seen = new Set<string>();
  return (scope: string, view: AutomationView | null, live: boolean): boolean => {
    if (!view) return false;
    const first = !seen.has(scope);
    seen.add(scope);
    return live && first;
  };
}
