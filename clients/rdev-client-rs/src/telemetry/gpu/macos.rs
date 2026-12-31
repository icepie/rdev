use super::parsers::{parse_ioaccelerator_gpus, parse_iouserclient_creator_pid};
use super::*;
use crate::telemetry::extra::macos::iokit;
use std::process::Command;
use std::time::Instant;

pub struct MacGpuCollector {
    cached: Vec<HostGPUMetric>,
    proc_prev: HashMap<i32, (u64, Instant)>,
}

impl MacGpuCollector {
    pub fn new() -> Self {
        let mut c = Self {
            cached: Vec::new(),
            proc_prev: HashMap::new(),
        };
        c.cached = c.sample();
        c
    }

    pub fn info(&mut self) -> Vec<HostGPUInfo> {
        if self.cached.is_empty() {
            self.cached = self.sample();
        }
        self.cached
            .iter()
            .map(|m| HostGPUInfo {
                id: m.id.clone(),
                name: m.name.clone(),
                mem_total_mb: m.mem_total_mb,
                cores: m.cores,
            })
            .collect()
    }

    pub fn collect(&mut self) -> Vec<HostGPUMetric> {
        let metrics = self.sample();
        if !metrics.is_empty() {
            self.cached = metrics.clone();
        }
        metrics
    }

    fn sample(&self) -> Vec<HostGPUMetric> {
        if let Some(api) = iokit() {
            let mut out = Vec::new();
            api.iterate_services("IOAccelerator", |_, props| {
                let perf = api.dict_subdict(props, "PerformanceStatistics");
                if perf.is_null() {
                    return;
                }
                let renderer = api.dict_f64(perf, "Renderer Utilization %");
                let tiler = api.dict_f64(perf, "Tiler Utilization %");
                let usage = api
                    .dict_f64(perf, "Device Utilization %")
                    .or_else(|| match (renderer, tiler) {
                        (Some(r), Some(t)) => Some(r.max(t)),
                        (Some(r), None) => Some(r),
                        (None, Some(t)) => Some(t),
                        (None, None) => None,
                    })
                    .or_else(|| api.dict_f64(perf, "GPU Activity(%)"));

                let mem_used_bytes = api
                    .dict_f64(perf, "In use system memory")
                    .filter(|&v| v > 0.0)
                    .or_else(|| api.dict_f64(perf, "vramUsedBytes").filter(|&v| v > 0.0))
                    .or_else(|| {
                        api.dict_f64(perf, "Alloc system memory")
                            .filter(|&v| v > 0.0)
                    })
                    .unwrap_or(0.0);
                if usage.is_none() && mem_used_bytes == 0.0 {
                    return;
                }

                let idx = out.len();
                let name = api
                    .dict_string(props, "model")
                    .or_else(|| api.dict_string(perf, "model"))
                    .map(|s| s.trim().to_string())
                    .filter(|s| !s.is_empty())
                    .unwrap_or_else(|| format!("Apple GPU {idx}"));
                let cores = api
                    .dict_i64(props, "gpu-core-count")
                    .or_else(|| api.dict_i64(perf, "gpu-core-count"))
                    .filter(|&c| c > 0)
                    .unwrap_or(0) as i32;
                let total_mb = api
                    .dict_f64(props, "VRAM,totalMB")
                    .filter(|&v| v > 0.0)
                    .map(two_decimals)
                    .or_else(|| {
                        api.dict_f64(perf, "Alloc system memory")
                            .filter(|&v| v > 0.0 && mem_used_bytes > 0.0 && v >= mem_used_bytes)
                            .map(|v| two_decimals(v / (1024.0 * 1024.0)))
                    })
                    .unwrap_or(0.0);
                let temp_c = api
                    .dict_f64(perf, "Temperature(C)")
                    .filter(|&v| v > 0.0 && v < 200.0)
                    .map(two_decimals)
                    .unwrap_or(0.0);

                out.push(HostGPUMetric {
                    id: format!("gpu-{idx}"),
                    name,
                    usage_pct: two_decimals(clamp_pct(usage.unwrap_or(0.0))),
                    renderer_pct: renderer
                        .filter(|&v| v > 0.0)
                        .map(|v| two_decimals(clamp_pct(v)))
                        .unwrap_or(0.0),
                    tiler_pct: tiler
                        .filter(|&v| v > 0.0)
                        .map(|v| two_decimals(clamp_pct(v)))
                        .unwrap_or(0.0),
                    cores,
                    mem_used_mb: if mem_used_bytes > 0.0 {
                        two_decimals(mem_used_bytes / (1024.0 * 1024.0))
                    } else {
                        0.0
                    },
                    mem_total_mb: total_mb,
                    temp_c,
                    ..Default::default()
                });
            });
            if !out.is_empty() {
                return out;
            }
        }

        // Fallback to ioreg if native IOKit symbols are unavailable.
        let Ok(output) = Command::new("/usr/sbin/ioreg")
            .args(["-r", "-d", "1", "-w", "0", "-c", "IOAccelerator"])
            .output()
        else {
            return Vec::new();
        };
        if !output.status.success() {
            return Vec::new();
        }
        parse_ioaccelerator_gpus(&String::from_utf8_lossy(&output.stdout))
    }

    pub fn collect_process_gpu(&mut self) -> HashMap<i32, f64> {
        let Some(api) = iokit() else {
            return HashMap::new();
        };
        let now = Instant::now();
        let mut totals: HashMap<i32, u64> = HashMap::new();
        api.iterate_services("IOAccelerator", |svc, _| {
            api.iterate_children(svc, |child_props| {
                let Some(creator) = api.dict_string(child_props, "IOUserClientCreator") else {
                    return;
                };
                let Some(pid) = parse_iouserclient_creator_pid(&creator) else {
                    return;
                };
                let accum = api
                    .dict_i64(child_props, "accumulatedGPUTime")
                    .filter(|&v| v > 0)
                    .or_else(|| {
                        let st = api.dict_subdict(child_props, "AppUsage");
                        if st.is_null() {
                            None
                        } else {
                            api.dict_i64(st, "accumulatedGPUTime").filter(|&v| v > 0)
                        }
                    });
                if let Some(v) = accum {
                    *totals.entry(pid).or_insert(0) += v as u64;
                }
            });
        });
        let mut out = HashMap::new();
        for (&pid, &accum) in &totals {
            if let Some(&(prev_accum, prev_at)) = self.proc_prev.get(&pid) {
                let dt_ns = now.duration_since(prev_at).as_nanos() as f64;
                if dt_ns > 50_000_000.0 && accum > prev_accum {
                    let pct = clamp_pct((accum - prev_accum) as f64 / dt_ns * 100.0);
                    if pct >= 0.05 {
                        out.insert(pid, two_decimals(pct));
                    }
                }
            }
            self.proc_prev.insert(pid, (accum, now));
        }
        self.proc_prev.retain(|pid, _| totals.contains_key(pid));
        out
    }
}
