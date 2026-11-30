import type { HostMetrics, HostProfile } from "../../lib/api";

export type MeterTone = "good" | "warn" | "crit";

export function getMeterTone(value: number, warn = 65, crit = 90): MeterTone {
  if (value >= crit) return "crit";
  if (value >= warn) return "warn";
  return "good";
}

export function formatBytes(bytes?: number | null, decimals = 1): string {
  if (bytes === undefined || bytes === null || !Number.isFinite(bytes) || bytes < 0) {
    return "-";
  }
  if (bytes === 0) return "0 B";
  const units = ["B", "KB", "MB", "GB", "TB", "PB"];
  const idx = Math.min(Math.floor(Math.log(bytes) / Math.log(1024)), units.length - 1);
  const val = bytes / 1024 ** idx;
  const fixed = idx === 0 ? 0 : val >= 100 ? 0 : decimals;
  return `${val.toFixed(fixed)} ${units[idx]}`;
}

export function formatRate(bytesPerSec?: number | null): string {
  if (bytesPerSec === undefined || bytesPerSec === null || !Number.isFinite(bytesPerSec) || bytesPerSec < 0) {
    return "-";
  }
  if (bytesPerSec === 0) return "0 B/s";
  return `${formatBytes(bytesPerSec, 1)}/s`;
}

export function formatPercent(value?: number | null, decimals = 1): string {
  if (value === undefined || value === null || !Number.isFinite(value)) return "-";
  return `${value.toFixed(decimals)}%`;
}

export function formatUptime(seconds?: number | null): string {
  if (!seconds || !Number.isFinite(seconds) || seconds <= 0) return "-";
  const days = Math.floor(seconds / 86400);
  const hours = Math.floor((seconds % 86400) / 3600);
  const mins = Math.floor((seconds % 3600) / 60);
  if (days > 0) return `${days}d ${hours}h`;
  if (hours > 0) return `${hours}h ${mins}m`;
  if (mins > 0) return `${mins}m`;
  return `${Math.floor(seconds)}s`;
}

export function formatClockTime(ts: number): string {
  const d = new Date(ts);
  if (Number.isNaN(d.getTime())) return "";
  return d.toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit", hour12: false });
}

export function formatSystemSummaryText(
  deviceLabel: string,
  profile?: HostProfile | null,
  latest?: HostMetrics | null,
): string {
  const lines: string[] = [];
  const hostLine = profile?.hostname && profile.hostname !== deviceLabel
    ? `${deviceLabel} (${profile.hostname})`
    : deviceLabel;
  lines.push(hostLine);
  lines.push("-".repeat(Math.min(Math.max(hostLine.length, 16), 48)));
  if (profile?.osName || profile?.os) lines.push(`OS:      ${profile.osName || profile.os}${profile.arch ? ` (${profile.arch})` : ""}`);
  if (profile?.kernel) lines.push(`Kernel:  ${profile.kernel}`);
  if (profile?.hostModel) lines.push(`Host:    ${profile.hostModel}`);
  if (latest?.uptimeSec) lines.push(`Uptime:  ${formatUptime(latest.uptimeSec)}`);
  if (profile?.cpuModel || profile?.cpuThreads) {
    const coreText = profile.cpuCores && profile.cpuThreads
      ? `${profile.cpuCores}C/${profile.cpuThreads}T`
      : profile.cpuThreads ? `${profile.cpuThreads}T` : "";
    lines.push(`CPU:     ${[profile.cpuModel, coreText].filter(Boolean).join(" · ")}`);
  }
  if (profile?.gpus && profile.gpus.length > 0) {
    lines.push(`GPU:     ${profile.gpus.map((g) => g.name).join(", ")}`);
  }
  if (latest?.memTotal || profile?.memoryTotal) {
    const total = latest?.memTotal || profile?.memoryTotal || 0;
    const used = latest?.memUsed;
    lines.push(`Memory:  ${used !== undefined ? `${formatBytes(used)} / ${formatBytes(total)} (${formatPercent(latest?.memPct)})` : formatBytes(total)}`);
  }
  if (latest?.diskTotal) {
    lines.push(`Disk:    ${formatBytes(latest.diskUsed)} / ${formatBytes(latest.diskTotal)} (${formatPercent(latest.diskPct)})`);
  }
  if (profile?.localIps && profile.localIps.length > 0) {
    lines.push(`LocalIP: ${profile.localIps.join(", ")}`);
  }
  if (profile?.clientFlavor) {
    lines.push(`Client:  rdev-${profile.clientFlavor}`);
  }
  return lines.join("\n");
}
