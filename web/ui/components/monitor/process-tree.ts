import type { HostProcess } from "../../lib/api";

export type ProcessSortKey = "cpu" | "gpu" | "memory" | "disk" | "threads" | "pid";

export interface ProcessTreeNode {
  proc: HostProcess;
  children: ProcessTreeNode[];
  /** Number of all descendant processes (children + grandchildren + ...). */
  descendantCount: number;
  /** Aggregated metrics across this node and all its descendants. */
  aggCpuPct: number;
  aggGpuPct: number;
  aggMemBytes: number;
  aggMemPct: number;
  aggDiskReadBps: number;
  aggDiskWriteBps: number;
  aggThreads: number;
  /** True when query matched this node or one of its descendants. */
  matchesQuery: boolean;
}

export interface FlattenedProcessRow {
  node: ProcessTreeNode;
  depth: number;
  expanded: boolean;
  hasChildren: boolean;
}

export function resolveProcessIconSrc(
  proc: Pick<HostProcess, "icon" | "iconKey">,
  icons?: Record<string, string> | null,
): string | undefined {
  if (proc.iconKey && icons && icons[proc.iconKey]) {
    return icons[proc.iconKey];
  }
  return proc.icon || undefined;
}

export function formatCpuTime(seconds?: number | null): string {
  if (!seconds || !Number.isFinite(seconds) || seconds <= 0) return "0s";
  const total = Math.floor(seconds);
  const hours = Math.floor(total / 3600);
  const mins = Math.floor((total % 3600) / 60);
  const secs = total % 60;
  if (hours > 0) return `${hours}h ${mins}m ${secs}s`;
  if (mins > 0) return `${mins}m ${secs}s`;
  return seconds < 10 ? `${seconds.toFixed(1)}s` : `${secs}s`;
}

function metricValue(node: ProcessTreeNode, sortBy: ProcessSortKey, aggregated: boolean): number {
  const p = node.proc;
  switch (sortBy) {
    case "memory":
      return aggregated ? node.aggMemBytes : p.memBytes;
    case "gpu":
      return aggregated ? node.aggGpuPct : (p.gpuPct ?? 0);
    case "disk":
      return aggregated
        ? node.aggDiskReadBps + node.aggDiskWriteBps
        : (p.diskReadBps ?? 0) + (p.diskWriteBps ?? 0);
    case "threads":
      return aggregated ? node.aggThreads : (p.threads ?? 0);
    case "pid":
      return p.pid;
    case "cpu":
    default:
      return aggregated ? node.aggCpuPct : p.cpuPct;
  }
}

function compareNodes(
  a: ProcessTreeNode,
  b: ProcessTreeNode,
  sortBy: ProcessSortKey,
  sortDesc: boolean,
  aggregated: boolean,
): number {
  const dir = sortDesc ? -1 : 1;
  const va = metricValue(a, sortBy, aggregated);
  const vb = metricValue(b, sortBy, aggregated);
  if (va !== vb) return (va - vb) * dir;
  const ma = aggregated ? a.aggMemBytes : a.proc.memBytes;
  const mb = aggregated ? b.aggMemBytes : b.proc.memBytes;
  if (ma !== mb) return (ma - mb) * -1;
  return a.proc.pid - b.proc.pid;
}

function procMatchesQuery(p: HostProcess, q: string): boolean {
  if (!q) return true;
  return [p.name, p.appName, p.command, p.exe, p.user, p.state, String(p.pid), p.ppid ? String(p.ppid) : ""]
    .some((v) => v?.toLowerCase().includes(q));
}

/**
 * Builds a Pulse-style parent-child process tree from flat HostProcess rows,
 * computing subtree aggregations and preserving ancestor chains for search matches.
 */
export function buildProcessTree(
  processes: HostProcess[],
  sortBy: ProcessSortKey,
  sortDesc: boolean,
  rawQuery: string,
): ProcessTreeNode[] {
  if (!processes || processes.length === 0) return [];
  const q = rawQuery.trim().toLowerCase();

  const nodeByPid = new Map<number, ProcessTreeNode>();
  for (const proc of processes) {
    if (nodeByPid.has(proc.pid)) continue;
    nodeByPid.set(proc.pid, {
      proc,
      children: [],
      descendantCount: 0,
      aggCpuPct: proc.cpuPct || 0,
      aggGpuPct: proc.gpuPct || 0,
      aggMemBytes: proc.memBytes || 0,
      aggMemPct: proc.memPct || 0,
      aggDiskReadBps: proc.diskReadBps || 0,
      aggDiskWriteBps: proc.diskWriteBps || 0,
      aggThreads: proc.threads || 0,
      matchesQuery: procMatchesQuery(proc, q),
    });
  }

  // Guard against any pathological cycle in ppid links.
  const wouldCycle = (childPid: number, parentPid: number): boolean => {
    let cur: number | undefined = parentPid;
    let steps = 0;
    while (cur !== undefined && steps < 64) {
      if (cur === childPid) return true;
      const n = nodeByPid.get(cur);
      if (!n || !n.proc.ppid || n.proc.ppid === cur) break;
      cur = n.proc.ppid;
      steps++;
    }
    return false;
  };

  const roots: ProcessTreeNode[] = [];
  for (const node of nodeByPid.values()) {
    const ppid = node.proc.ppid;
    const parent = ppid && ppid !== node.proc.pid ? nodeByPid.get(ppid) : undefined;
    if (parent && !wouldCycle(node.proc.pid, ppid!)) {
      parent.children.push(node);
    } else {
      roots.push(node);
    }
  }

  const finalize = (node: ProcessTreeNode): ProcessTreeNode | null => {
    const keptChildren: ProcessTreeNode[] = [];
    let descCount = 0;
    let cpu = node.proc.cpuPct || 0;
    let gpu = node.proc.gpuPct || 0;
    let memBytes = node.proc.memBytes || 0;
    let memPct = node.proc.memPct || 0;
    let diskR = node.proc.diskReadBps || 0;
    let diskW = node.proc.diskWriteBps || 0;
    let threads = node.proc.threads || 0;
    let anyChildMatch = false;

    for (const child of node.children) {
      const done = finalize(child);
      if (!done) continue;
      keptChildren.push(done);
      descCount += 1 + done.descendantCount;
      cpu += done.aggCpuPct;
      gpu += done.aggGpuPct;
      memBytes += done.aggMemBytes;
      memPct += done.aggMemPct;
      diskR += done.aggDiskReadBps;
      diskW += done.aggDiskWriteBps;
      threads += done.aggThreads;
      if (done.matchesQuery) anyChildMatch = true;
    }

    if (q && !node.matchesQuery && !anyChildMatch) {
      return null;
    }

    keptChildren.sort((a, b) => compareNodes(a, b, sortBy, sortDesc, true));
    node.children = keptChildren;
    node.descendantCount = descCount;
    node.aggCpuPct = Math.round(cpu * 100) / 100;
    node.aggGpuPct = Math.round(gpu * 100) / 100;
    node.aggMemBytes = memBytes;
    node.aggMemPct = Math.round(memPct * 100) / 100;
    node.aggDiskReadBps = diskR;
    node.aggDiskWriteBps = diskW;
    node.aggThreads = threads;
    node.matchesQuery = node.matchesQuery || anyChildMatch;
    return node;
  };

  const out: ProcessTreeNode[] = [];
  for (const r of roots) {
    const done = finalize(r);
    if (done) out.push(done);
  }
  out.sort((a, b) => compareNodes(a, b, sortBy, sortDesc, true));
  return out;
}

export function flattenProcessTree(
  roots: ProcessTreeNode[],
  expandedPids: ReadonlySet<number>,
  autoExpandAll: boolean,
): FlattenedProcessRow[] {
  const rows: FlattenedProcessRow[] = [];
  const walk = (nodes: ProcessTreeNode[], depth: number) => {
    for (const node of nodes) {
      const hasChildren = node.children.length > 0;
      const expanded = hasChildren && (autoExpandAll || expandedPids.has(node.proc.pid));
      rows.push({ node, depth, expanded, hasChildren });
      if (expanded) {
        walk(node.children, depth + 1);
      }
    }
  };
  walk(roots, 0);
  return rows;
}
