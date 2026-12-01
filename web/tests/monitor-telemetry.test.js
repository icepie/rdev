// @vitest-environment jsdom
import { act, createElement } from "react";
import { createRoot } from "react-dom/client";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import {
  formatBytes,
  formatRate,
  formatSystemSummaryText,
  formatUptime,
  getMeterTone,
} from "../ui/components/monitor/format";
import { MetricMeter } from "../ui/components/monitor/metric-meter";
import { chartGradientId, MetricChartCard } from "../ui/components/monitor/chart-card";
import {
  CpuBreakdownDetail,
  DisksTablePanel,
  ProcessesTablePanel,
} from "../ui/components/monitor/detail-panels";

let host, root;
beforeEach(() => {
  vi.stubGlobal("IS_REACT_ACT_ENVIRONMENT", true);
  host = document.createElement("div");
  document.body.append(host);
  root = createRoot(host);
});
afterEach(async () => {
  await act(async () => root.unmount());
  host.remove();
  vi.unstubAllGlobals();
});

describe("monitor telemetry formatters & components", () => {
  it("formats bytes, rates, uptime, and Beszel threshold tones accurately", () => {
    expect(formatBytes(0)).toBe("0 B");
    expect(formatBytes(1024 * 1024)).toBe("1.0 MB");
    expect(formatRate(2048)).toBe("2.0 KB/s");
    expect(formatUptime(90061)).toBe("1d 1h");
    expect(formatUptime(125)).toBe("2m");

    expect(getMeterTone(20)).toBe("good");
    expect(getMeterTone(70)).toBe("warn");
    expect(getMeterTone(95)).toBe("crit");
  });

  it("formats copyable host summary text cleanly", () => {
    const text = formatSystemSummaryText(
      "Prod Box",
      {
        hostname: "prod-01",
        osName: "Ubuntu 24.04.1 LTS",
        arch: "amd64",
        kernel: "6.8.0",
        cpuModel: "AMD EPYC 7763",
        cpuCores: 8,
        cpuThreads: 16,
        memoryTotal: 16 * 1024 ** 3,
        localIps: ["10.0.0.5"],
        clientFlavor: "go",
      },
      {
        ts: 1700000000000,
        uptimeSec: 7200,
        cpu: 35,
        memTotal: 16 * 1024 ** 3,
        memUsed: 8 * 1024 ** 3,
        memPct: 50,
      },
    );
    expect(text).toContain("Prod Box (prod-01)");
    expect(text).toContain("Ubuntu 24.04.1 LTS (amd64)");
    expect(text).toContain("AMD EPYC 7763 · 8C/16T");
    expect(text).toContain("10.0.0.5");
    expect(text).toContain("rdev-go");
  });

  it("renders MetricMeter with threshold styling, ariaLabel, and em-dash fallback for legacy clients", async () => {
    await act(async () => root.render(createElement(MetricMeter, { value: undefined })));
    expect(host.textContent).toBe("—");

    await act(async () =>
      root.render(createElement(MetricMeter, { value: 92.4, compact: true, ariaLabel: "CPU" })),
    );
    const bar = host.querySelector('[role="progressbar"]');
    expect(bar).toBeTruthy();
    expect(bar.getAttribute("aria-label")).toBe("CPU");
    expect(bar.getAttribute("aria-valuenow")).toBe("92");
    expect(host.textContent).toContain("92.4%");
    expect(host.innerHTML).toContain("bg-destructive");
  });

  it("renders always-visible multi-series legend and loading skeleton in MetricChartCard", async () => {
    await act(async () =>
      root.render(
        createElement(MetricChartCard, {
          title: "Bandwidth",
          value: "10 KB/s",
          data: [],
          loading: true,
          series: [
            { key: "rx", label: "Download", color: "var(--success)" },
            { key: "tx", label: "Upload", color: "var(--timeline-accent)" },
          ],
          valueFormatter: (v) => String(v),
          emptyLabel: "Waiting",
        }),
      ),
    );
    const legend = host.querySelector("[data-chart-legend]");
    expect(legend).toBeTruthy();
    expect(legend.textContent).toContain("Download");
    expect(legend.textContent).toContain("Upload");
    expect(host.querySelector('[role="status"]')).toBeTruthy();
  });

  it("uses whitespace-free indexed SVG gradient IDs for spaced macOS sensor names", async () => {
    const id0 = chartGradientId("r1", 0);
    const id1 = chartGradientId("r1", 1);
    expect(id0).toBe("grad-r1-0");
    expect(id1).toBe("grad-r1-1");
    expect(/\s/.test(id0)).toBe(false);

    await act(async () =>
      root.render(
        createElement(MetricChartCard, {
          title: "Temperature",
          value: "51.9 °C",
          data: [{ ts: 1000, "NAND CH0 temp": 38.4, "PMU TP0s": 51.9 }],
          series: [
            { key: "NAND CH0 temp", label: "NAND CH0 temp", color: "var(--timeline-accent)" },
            { key: "PMU TP0s", label: "PMU TP0s", color: "var(--attention)" },
          ],
          valueFormatter: (v) => `${v.toFixed(1)} °C`,
          emptyLabel: "Waiting",
        }),
      ),
    );
    const legend = host.querySelector("[data-chart-legend]");
    expect(legend?.textContent).toContain("NAND CH0 temp");
    expect(legend?.textContent).toContain("PMU TP0s");
    for (const grad of host.querySelectorAll("linearGradient")) {
      expect(/\s/.test(grad.getAttribute("id") || "")).toBe(false);
    }
  });

  it("renders DisksTablePanel read/write I/O column when metrics include bps", async () => {
    await act(async () =>
      root.render(
        createElement(DisksTablePanel, {
          disks: [
            {
              mountpoint: "/",
              device: "/dev/disk3s1",
              fsType: "apfs",
              total: 500 * 1024 ** 3,
              used: 430 * 1024 ** 3,
              pct: 86,
              readBps: 2048,
              writeBps: 4096,
            },
          ],
          t: (k) => k,
        }),
      ),
    );
    expect(host.textContent).toContain("monitor.diskIOShort");
    expect(host.textContent).toContain("R 2.0 KB/s · W 4.0 KB/s");
  });

  it("supports filtering and CPU/Memory sorting in ProcessesTablePanel", async () => {
    const procs = [
      { pid: 10, name: "nginx", user: "www", cpuPct: 12.5, memBytes: 50 * 1024 ** 2, memPct: 1.0, command: "nginx -g" },
      { pid: 20, name: "postgres", user: "pg", cpuPct: 5.0, memBytes: 400 * 1024 ** 2, memPct: 8.0, command: "postgres -D" },
    ];
    await act(async () =>
      root.render(
        createElement(ProcessesTablePanel, {
          processes: procs,
          loading: false,
          error: "",
          online: true,
          onLoad: vi.fn(),
          t: (k) => k,
        }),
      ),
    );
    const bodyText = () => [...host.querySelectorAll("tbody tr")].map((r) => r.textContent);
    expect(bodyText()[0]).toContain("nginx");

    // Sort by memory descending -> postgres moves first
    const memBtn = [...host.querySelectorAll("th button")].find((b) => b.textContent?.includes("monitor.memory"));
    expect(memBtn).toBeTruthy();
    await act(async () => memBtn.click());
    expect(bodyText()[0]).toContain("postgres");

    // Filter by query
    const input = host.querySelector('input[aria-label="monitor.searchProcesses"]');
    const propsKey = Object.keys(input).find((k) => k.startsWith("__reactProps$"));
    await act(async () => input[propsKey].onChange({ target: { value: "nginx" } }));
    expect(host.querySelectorAll("tbody tr")).toHaveLength(1);
    expect(bodyText()[0]).toContain("nginx");
  });

  it("renders CPU breakdown & per-core meters when present", async () => {
    await act(async () =>
      root.render(
        createElement(CpuBreakdownDetail, {
          latest: {
            ts: 1,
            cpu: 40,
            memTotal: 100,
            memUsed: 50,
            memPct: 50,
            cpuBreakdown: [30, 10, 2, 0, 58, 0, 0, 0],
            cpuPerCore: [25, 55, 10, 70],
          },
          t: (k) => k,
        }),
      ),
    );
    expect(host.textContent).toContain("C0");
    expect(host.textContent).toContain("C3");
    expect(host.textContent).toContain("30.0%");
  });

  it("renders process app icons, threads, and GPU% sorting when present", async () => {
    const procs = [
      {
        pid: 101,
        name: "blender",
        user: "icepie",
        cpuPct: 10.0,
        gpuPct: 68.5,
        memBytes: 900 * 1024 ** 2,
        memPct: 5.5,
        threads: 24,
        icon: "data:image/png;base64,iVBORw0KGgo=",
        command: "/usr/bin/blender",
      },
      {
        pid: 102,
        name: "node",
        user: "icepie",
        cpuPct: 30.0,
        gpuPct: 0,
        memBytes: 200 * 1024 ** 2,
        memPct: 1.2,
        threads: 8,
        command: "node server.js",
      },
    ];
    await act(async () =>
      root.render(
        createElement(ProcessesTablePanel, {
          processes: procs,
          loading: false,
          error: "",
          online: true,
          onLoad: vi.fn(),
          t: (k) => k,
        }),
      ),
    );
    const img = host.querySelector("tbody img");
    expect(img).toBeTruthy();
    expect(img.getAttribute("src")).toBe("data:image/png;base64,iVBORw0KGgo=");
    expect(host.textContent).toContain("monitor.threads");
    expect(host.textContent).toContain("68.5%");

    const gpuBtn = [...host.querySelectorAll("th button")].find((b) => b.textContent?.includes("GPU"));
    expect(gpuBtn).toBeTruthy();
    await act(async () => gpuBtn.click());
    const firstRow = host.querySelector("tbody tr");
    expect(firstRow.textContent).toContain("blender");
  });
});
