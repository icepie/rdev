use std::time::Instant;

use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct HostBattery {
    pub percent: f64,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub state: String,
    #[serde(skip_serializing_if = "std::ops::Not::not")]
    pub on_ac: bool,
    #[serde(skip_serializing_if = "std::ops::Not::not")]
    pub charging: bool,
    #[serde(skip_serializing_if = "std::ops::Not::not")]
    pub full: bool,
    #[serde(skip_serializing_if = "is_zero_i32")]
    pub cycles: i32,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub health_pct: f64,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub condition: String,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub temp_c: f64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub voltage_v: f64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub amperage_a: f64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub power_w: f64,
    #[serde(skip_serializing_if = "is_zero_i64")]
    pub time_to_empty_sec: i64,
    #[serde(skip_serializing_if = "is_zero_i64")]
    pub time_to_full_sec: i64,
    #[serde(skip_serializing_if = "is_zero_i32")]
    pub adapter_watts: i32,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub adapter_name: String,
}

#[derive(Debug, Clone, Default)]
pub struct MemoryExtra {
    pub mem_used_override: Option<u64>,
    pub mem_buff_cache: Option<u64>,
    pub mem_wired: u64,
    pub mem_compressed: u64,
    pub mem_pressure: f64,
    pub mem_pressure_level: i32,
    pub swap_total_override: Option<u64>,
    pub swap_used_override: Option<u64>,
}

#[derive(Debug, Clone, Copy, Default)]
pub struct DiskIoSample {
    pub read_bps: u64,
    pub write_bps: u64,
    pub read_ops: f64,
    pub write_ops: f64,
}

fn is_zero_f64(v: &f64) -> bool {
    *v == 0.0
}

fn is_zero_i32(v: &i32) -> bool {
    *v == 0
}

fn is_zero_i64(v: &i64) -> bool {
    *v == 0
}

pub(crate) fn two_decimals(v: f64) -> f64 {
    if !v.is_finite() {
        return 0.0;
    }
    (v * 100.0).round() / 100.0
}

pub(crate) fn clamp_pct(v: f64) -> f64 {
    if !v.is_finite() {
        return 0.0;
    }
    v.clamp(0.0, 100.0)
}

/// Collect rich battery telemetry + optional macOS system power (W) in one pass.
pub fn collect_battery_and_power() -> (Option<HostBattery>, f64) {
    #[cfg(target_os = "linux")]
    {
        (linux::collect_battery(), 0.0)
    }
    #[cfg(target_os = "macos")]
    {
        macos::collect_battery_and_power()
    }
    #[cfg(windows)]
    {
        (windows::collect_battery(), 0.0)
    }
    #[cfg(not(any(target_os = "linux", target_os = "macos", windows)))]
    {
        (None, 0.0)
    }
}

/// Collect platform-specific memory breakdown (Wired / Compressed / Pressure).
pub fn collect_memory_extra(mem_total: u64, mem_used: u64) -> MemoryExtra {
    #[cfg(target_os = "linux")]
    {
        linux::collect_memory_extra(mem_total, mem_used)
    }
    #[cfg(target_os = "macos")]
    {
        macos::collect_memory_extra(mem_total)
    }
    #[cfg(windows)]
    {
        windows::collect_memory_extra(mem_total, mem_used)
    }
    #[cfg(not(any(target_os = "linux", target_os = "macos", windows)))]
    {
        let _ = (mem_total, mem_used);
        MemoryExtra::default()
    }
}

/// Record hint from process enumeration (used on Windows for "Memory Compression" WS).
pub fn record_process_memory_hint(name: &str, rss: u64) {
    #[cfg(windows)]
    {
        windows::record_process_memory_hint(name, rss);
    }
    #[cfg(not(windows))]
    {
        let _ = (name, rss);
    }
}

/// Resolve process username (zero new crates; Linux `/proc/<pid>/status` + `/etc/passwd`).
pub fn lookup_process_user(pid: u32) -> String {
    #[cfg(target_os = "linux")]
    {
        linux::lookup_process_user(pid)
    }
    #[cfg(not(target_os = "linux"))]
    {
        let _ = pid;
        String::new()
    }
}

/// Cross-platform whole-disk I/O throughput + IOPS delta tracker (0 subprocesses).
#[derive(Default)]
pub struct DiskIoTracker {
    prev: Option<(u64, u64, u64, u64, Instant)>,
}

impl DiskIoTracker {
    pub fn sample(&mut self) -> DiskIoSample {
        let counters = read_disk_counters();
        let Some((r_bytes, w_bytes, r_ops, w_ops)) = counters else {
            return DiskIoSample::default();
        };
        let now = Instant::now();
        let out = if let Some((pr, pw, pro, pwo, at)) = self.prev {
            let dt = now.duration_since(at).as_secs_f64();
            if dt > 0.05 {
                DiskIoSample {
                    read_bps: (r_bytes.saturating_sub(pr) as f64 / dt) as u64,
                    write_bps: (w_bytes.saturating_sub(pw) as f64 / dt) as u64,
                    read_ops: two_decimals(r_ops.saturating_sub(pro) as f64 / dt),
                    write_ops: two_decimals(w_ops.saturating_sub(pwo) as f64 / dt),
                }
            } else {
                DiskIoSample::default()
            }
        } else {
            DiskIoSample::default()
        };
        self.prev = Some((r_bytes, w_bytes, r_ops, w_ops, now));
        out
    }
}

fn read_disk_counters() -> Option<(u64, u64, u64, u64)> {
    #[cfg(target_os = "linux")]
    {
        linux::read_disk_counters()
    }
    #[cfg(target_os = "macos")]
    {
        macos::read_disk_counters()
    }
    #[cfg(windows)]
    {
        windows::read_disk_counters()
    }
    #[cfg(not(any(target_os = "linux", target_os = "macos", windows)))]
    {
        None
    }
}

/// Linux RAPL package power tracker (Pulse §3.6).
#[derive(Default)]
pub struct SystemPowerTracker {
    #[cfg(target_os = "linux")]
    prev_rapl: Option<(u64, Instant)>,
}

impl SystemPowerTracker {
    pub fn sample(&mut self) -> f64 {
        #[cfg(target_os = "linux")]
        {
            linux::sample_rapl_power(&mut self.prev_rapl)
        }
        #[cfg(not(target_os = "linux"))]
        {
            0.0
        }
    }
}

#[cfg_attr(not(target_os = "linux"), allow(dead_code))]
pub(crate) fn parse_linux_memory_psi(content: &str) -> Option<f64> {
    for line in content.lines() {
        let trimmed = line.trim();
        let Some(rest) = trimmed.strip_prefix("some ") else {
            continue;
        };
        for tok in rest.split_whitespace() {
            if let Some(v) = tok.strip_prefix("avg10=") {
                if let Ok(n) = v.parse::<f64>() {
                    if n.is_finite() && n >= 0.0 {
                        return Some(clamp_pct(n));
                    }
                }
            }
        }
    }
    None
}

#[cfg(target_os = "linux")]
mod linux;

#[cfg(target_os = "macos")]
pub(crate) mod macos;

#[cfg(windows)]
mod windows;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_linux_memory_psi() {
        let sample = "some avg10=12.50 avg60=3.20 avg300=1.00 total=999\nfull avg10=0.00 avg60=0.00 avg300=0.00 total=0\n";
        assert_eq!(parse_linux_memory_psi(sample), Some(12.5));
    }

    #[test]
    fn disk_io_and_memory_extra_smoke() {
        let mut tracker = DiskIoTracker::default();
        let s = tracker.sample();
        assert_eq!(s.read_bps, 0); // baseline tick
        let extra = collect_memory_extra(16 * 1024 * 1024 * 1024, 4 * 1024 * 1024 * 1024);
        assert!(extra.mem_pressure >= 0.0 && extra.mem_pressure <= 100.0);
    }
}
