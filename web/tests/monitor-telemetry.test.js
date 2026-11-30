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
import { CpuBreakdownDetail } from "../ui/components/monitor/detail-panels";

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

  it("renders MetricMeter with threshold styling and '-' fallback for legacy clients", async () => {
    await act(async () => root.render(createElement(MetricMeter, { value: undefined })));
    expect(host.textContent).toBe("-");

    await act(async () => root.render(createElement(MetricMeter, { value: 92.4, compact: true })));
    const bar = host.querySelector('[role="progressbar"]');
    expect(bar).toBeTruthy();
    expect(bar.getAttribute("aria-valuenow")).toBe("92");
    expect(host.textContent).toContain("92.4%");
    expect(host.innerHTML).toContain("bg-destructive");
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
});
