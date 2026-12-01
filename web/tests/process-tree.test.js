import { describe, expect, it } from "vitest";
import {
  buildProcessTree,
  flattenProcessTree,
  formatCpuTime,
  resolveProcessIconSrc,
} from "../ui/components/monitor/process-tree";

describe("process-tree", () => {
  const sample = [
    {
      pid: 100,
      ppid: 1,
      name: "Google Chrome",
      appName: "Google Chrome",
      cpuPct: 5,
      gpuPct: 2,
      memBytes: 200_000_000,
      memPct: 2,
      diskReadBps: 1000,
      diskWriteBps: 500,
      threads: 10,
      iconKey: "exe:/chrome",
    },
    {
      pid: 101,
      ppid: 100,
      name: "Google Chrome Helper (Renderer)",
      appName: "Google Chrome",
      isHelper: true,
      cpuPct: 20,
      gpuPct: 0,
      memBytes: 500_000_000,
      memPct: 5,
      diskReadBps: 2000,
      diskWriteBps: 0,
      threads: 8,
      iconKey: "exe:/chrome",
    },
    {
      pid: 102,
      ppid: 101,
      name: "gpu-worker",
      isHelper: true,
      cpuPct: 10,
      gpuPct: 15,
      memBytes: 100_000_000,
      memPct: 1,
      threads: 4,
    },
    {
      pid: 200,
      ppid: 1,
      name: "sshd",
      cpuPct: 1,
      memBytes: 20_000_000,
      memPct: 0.2,
      threads: 1,
      icon: "data:image/png;base64,LEGACY",
    },
  ];

  it("builds parent-child hierarchy and aggregates subtree metrics", () => {
    const roots = buildProcessTree(sample, "cpu", true, "");
    expect(roots.map((r) => r.proc.pid)).toEqual([100, 200]);

    const chrome = roots[0];
    expect(chrome.descendantCount).toBe(2);
    expect(chrome.aggCpuPct).toBe(35);
    expect(chrome.aggGpuPct).toBe(17);
    expect(chrome.aggMemBytes).toBe(800_000_000);
    expect(chrome.aggDiskReadBps).toBe(3000);
    expect(chrome.aggThreads).toBe(22);

    const collapsed = flattenProcessTree(roots, new Set(), false);
    expect(collapsed.map((r) => [r.node.proc.pid, r.depth, r.expanded])).toEqual([
      [100, 0, false],
      [200, 0, false],
    ]);

    const expanded = flattenProcessTree(roots, new Set([100, 101]), false);
    expect(expanded.map((r) => [r.node.proc.pid, r.depth])).toEqual([
      [100, 0],
      [101, 1],
      [102, 2],
      [200, 0],
    ]);
  });

  it("keeps ancestor chain and auto-expands when searching child processes", () => {
    const roots = buildProcessTree(sample, "cpu", true, "gpu-worker");
    expect(roots.map((r) => r.proc.pid)).toEqual([100]);
    const rows = flattenProcessTree(roots, new Set(), true);
    expect(rows.map((r) => [r.node.proc.pid, r.depth])).toEqual([
      [100, 0],
      [101, 1],
      [102, 2],
    ]);
  });

  it("resolves deduplicated iconKey with legacy inline icon fallback", () => {
    const icons = { "exe:/chrome": "data:image/png;base64,CHROME" };
    expect(resolveProcessIconSrc(sample[0], icons)).toBe("data:image/png;base64,CHROME");
    expect(resolveProcessIconSrc(sample[3], icons)).toBe("data:image/png;base64,LEGACY");
    expect(resolveProcessIconSrc(sample[2], icons)).toBeUndefined();
  });

  it("formats cumulative CPU time cleanly", () => {
    expect(formatCpuTime(0)).toBe("0s");
    expect(formatCpuTime(4.25)).toBe("4.3s");
    expect(formatCpuTime(125)).toBe("2m 5s");
    expect(formatCpuTime(3665)).toBe("1h 1m 5s");
  });
});
