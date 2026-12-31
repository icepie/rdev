use std::collections::{BTreeMap, HashMap};

use super::{clamp_pct, two_decimals, HostGPUMetric};

// ============================================================================
// Platform-independent parsers (unit-tested on all platforms)
// ============================================================================

#[derive(Debug, Clone)]
#[cfg_attr(not(windows), allow(dead_code))]
pub(crate) struct PdhCounterSample {
    pub instance: String,
    pub value: f64,
}

#[cfg_attr(not(windows), allow(dead_code))]
pub(crate) fn parse_pdh_luid(instance: &str) -> Option<String> {
    let lower = instance.to_ascii_lowercase();
    let idx = lower.find("luid_0x")?;
    let parts: Vec<&str> = lower[idx..].split('_').collect();
    if parts.len() < 3
        || parts[0] != "luid"
        || !parts[1].starts_with("0x")
        || !parts[2].starts_with("0x")
    {
        return None;
    }
    let hi = u32::from_str_radix(parts[1].trim_start_matches("0x"), 16).ok()?;
    let lo = u32::from_str_radix(parts[2].trim_start_matches("0x"), 16).ok()?;
    Some(format!("luid_0x{hi:08x}_0x{lo:08x}"))
}

#[cfg_attr(not(windows), allow(dead_code))]
pub(crate) fn parse_pdh_pid(instance: &str) -> Option<i32> {
    let lower = instance.to_ascii_lowercase();
    let rest = lower.strip_prefix("pid_")?;
    let sep = rest.find('_')?;
    let pid = rest[..sep].parse::<i32>().ok()?;
    if pid > 0 {
        Some(pid)
    } else {
        None
    }
}

#[cfg_attr(not(windows), allow(dead_code))]
fn parse_pdh_engine_key(instance: &str) -> Option<(String, String)> {
    let luid = parse_pdh_luid(instance)?;
    let lower = instance.to_ascii_lowercase();
    let idx = lower.find("luid_0x")?;
    Some((luid, lower[idx..].to_string()))
}

#[cfg_attr(not(windows), allow(dead_code))]
pub(crate) fn aggregate_pdh_gpu_engine(samples: &[PdhCounterSample]) -> HashMap<String, f64> {
    let mut engine_sums: HashMap<String, f64> = HashMap::new();
    let mut engine_luid: HashMap<String, String> = HashMap::new();
    for s in samples {
        if !s.value.is_finite() || s.value < 0.0 {
            continue;
        }
        if let Some((luid, key)) = parse_pdh_engine_key(&s.instance) {
            *engine_sums.entry(key.clone()).or_insert(0.0) += s.value;
            engine_luid.insert(key, luid);
        }
    }
    let mut by_luid: HashMap<String, f64> = HashMap::new();
    for (key, sum) in engine_sums {
        if let Some(luid) = engine_luid.get(&key) {
            let clamped = two_decimals(sum.min(100.0));
            by_luid
                .entry(luid.clone())
                .and_modify(|v| {
                    if clamped > *v {
                        *v = clamped;
                    }
                })
                .or_insert(clamped);
        }
    }
    by_luid
}

#[cfg_attr(not(windows), allow(dead_code))]
pub(crate) fn aggregate_pdh_process_gpu(samples: &[PdhCounterSample]) -> HashMap<i32, f64> {
    let mut pid_eng: HashMap<i32, HashMap<String, f64>> = HashMap::new();
    for s in samples {
        if !s.value.is_finite() || s.value <= 0.0 {
            continue;
        }
        let Some(pid) = parse_pdh_pid(&s.instance) else {
            continue;
        };
        let key = parse_pdh_engine_key(&s.instance)
            .map(|(_, k)| k)
            .unwrap_or_else(|| s.instance.clone());
        *pid_eng.entry(pid).or_default().entry(key).or_insert(0.0) += s.value;
    }
    let mut out = HashMap::new();
    for (pid, engs) in pid_eng {
        let best = engs.values().copied().fold(0.0f64, f64::max);
        if best >= 0.05 {
            out.insert(pid, two_decimals(clamp_pct(best)));
        }
    }
    out
}

#[cfg_attr(not(windows), allow(dead_code))]
pub(crate) fn aggregate_pdh_adapter_memory(samples: &[PdhCounterSample]) -> HashMap<String, f64> {
    let mut by_luid: HashMap<String, f64> = HashMap::new();
    for s in samples {
        if !s.value.is_finite() || s.value < 0.0 {
            continue;
        }
        if let Some(luid) = parse_pdh_luid(&s.instance) {
            let mb = two_decimals(s.value / (1024.0 * 1024.0));
            by_luid
                .entry(luid)
                .and_modify(|v| {
                    if mb > *v {
                        *v = mb;
                    }
                })
                .or_insert(mb);
        }
    }
    by_luid
}

#[cfg_attr(not(windows), allow(dead_code))]
pub(crate) fn combine_win_gpu_memory(
    dedicated_total_mb: f64,
    shared_total_mb: f64,
    dedicated_used_mb: f64,
    shared_used_mb: f64,
) -> (f64, f64) {
    if dedicated_total_mb >= 256.0 {
        let used = if dedicated_used_mb > 0.0 {
            two_decimals(dedicated_used_mb)
        } else if shared_used_mb > 0.0 {
            two_decimals(shared_used_mb)
        } else {
            0.0
        };
        return (two_decimals(dedicated_total_mb), used);
    }
    let total = if dedicated_total_mb > 0.0 || shared_total_mb > 0.0 {
        two_decimals(dedicated_total_mb + shared_total_mb)
    } else {
        0.0
    };
    let used = if dedicated_used_mb > 0.0 || shared_used_mb > 0.0 {
        two_decimals(dedicated_used_mb + shared_used_mb)
    } else {
        0.0
    };
    (total, used)
}

#[cfg_attr(not(windows), allow(dead_code))]
pub(crate) fn parse_pdh_thermal_zones(
    samples: &[PdhCounterSample],
) -> (BTreeMap<String, f64>, f64) {
    let mut zones = BTreeMap::new();
    let mut gpu_temp = 0.0f64;
    for s in samples {
        if !s.value.is_finite() || s.value <= 0.0 {
            continue;
        }
        let c = if s.value > 1500.0 {
            s.value / 10.0 - 273.15
        } else if s.value > 200.0 {
            s.value - 273.15
        } else {
            continue;
        };
        if c <= 0.0 || c >= 200.0 {
            continue;
        }
        let c = two_decimals(c);
        let name = s.instance.trim();
        if name.is_empty() {
            continue;
        }
        zones
            .entry(name.to_string())
            .and_modify(|prev| {
                if c > *prev {
                    *prev = c;
                }
            })
            .or_insert(c);
        let upper = name.to_ascii_uppercase();
        if (upper.contains("GPU") || upper.contains("GFX")) && c > gpu_temp {
            gpu_temp = c;
        }
    }
    (zones, gpu_temp)
}

#[derive(Debug, Clone, Default)]
#[cfg_attr(not(target_os = "linux"), allow(dead_code))]
pub(crate) struct DrmFdinfoEngine {
    pub ns: u64,
    pub cycles: u64,
    pub total: u64,
    pub capacity: u64,
}

#[derive(Debug, Clone, Default)]
#[cfg_attr(not(target_os = "linux"), allow(dead_code))]
pub(crate) struct DrmFdinfoRecord {
    pub pdev: String,
    pub client_id: String,
    pub engines: HashMap<String, DrmFdinfoEngine>,
}

#[cfg_attr(not(target_os = "linux"), allow(dead_code))]
pub(crate) fn parse_drm_fdinfo(content: &str) -> Option<DrmFdinfoRecord> {
    let mut rec = DrmFdinfoRecord::default();
    for line in content.lines() {
        let Some((k, v)) = line.split_once(':') else {
            continue;
        };
        let k = k.trim();
        let v = v.trim();
        if k == "drm-pdev" {
            rec.pdev = v.to_string();
        } else if k == "drm-client-id" {
            rec.client_id = v.to_string();
        } else if let Some(eng) = k.strip_prefix("drm-engine-capacity-") {
            if let Some(n) = parse_leading_u64(v).filter(|&n| n > 0) {
                rec.engines.entry(eng.to_string()).or_default().capacity = n;
            }
        } else if let Some(eng) = k.strip_prefix("drm-engine-") {
            if let Some(n) = parse_leading_u64(v) {
                rec.engines.entry(eng.to_string()).or_default().ns = n;
            }
        } else if let Some(eng) = k.strip_prefix("drm-cycles-") {
            if let Some(n) = parse_leading_u64(v) {
                rec.engines.entry(eng.to_string()).or_default().cycles = n;
            }
        } else if let Some(eng) = k.strip_prefix("drm-total-cycles-") {
            if let Some(n) = parse_leading_u64(v) {
                rec.engines.entry(eng.to_string()).or_default().total = n;
            }
        }
    }
    if rec.pdev.is_empty() || rec.engines.is_empty() {
        None
    } else {
        Some(rec)
    }
}

#[cfg_attr(not(target_os = "linux"), allow(dead_code))]
fn parse_leading_u64(s: &str) -> Option<u64> {
    s.split_whitespace().next()?.parse().ok()
}

#[cfg_attr(not(target_os = "macos"), allow(dead_code))]
pub(crate) fn parse_iouserclient_creator_pid(s: &str) -> Option<i32> {
    let lower = s.to_ascii_lowercase();
    let idx = lower.find("pid ")?;
    let rest = s[idx + 4..].trim_start();
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    let pid = digits.parse::<i32>().ok()?;
    if pid > 0 {
        Some(pid)
    } else {
        None
    }
}

#[cfg_attr(not(any(target_os = "linux", windows)), allow(dead_code))]
pub(crate) fn parse_nvidia_smi_csv(output: &str) -> Vec<HostGPUMetric> {
    let mut out = Vec::new();
    for line in output.lines() {
        let line = line.trim();
        if line.is_empty() {
            continue;
        }
        let parts: Vec<&str> = line.split(',').collect();
        if parts.len() < 5 {
            continue;
        }
        let idx = parts[0].trim();
        let name = parts[1].trim();
        let name = if name.is_empty() {
            format!("NVIDIA GPU {idx}")
        } else {
            name.to_string()
        };
        let mut m = HostGPUMetric {
            id: format!("nvidia-{idx}"),
            name,
            ..Default::default()
        };
        if let Ok(v) = parts[2].trim().parse::<f64>() {
            m.usage_pct = two_decimals(clamp_pct(v));
        }
        if let Ok(v) = parts[3].trim().parse::<f64>() {
            if v >= 0.0 {
                m.mem_used_mb = two_decimals(v);
            }
        }
        if let Ok(v) = parts[4].trim().parse::<f64>() {
            if v > 0.0 {
                m.mem_total_mb = two_decimals(v);
            }
        }
        if parts.len() >= 6 {
            if let Ok(v) = parts[5].trim().parse::<f64>() {
                if v > 0.0 && v < 200.0 {
                    m.temp_c = two_decimals(v);
                }
            }
        }
        if parts.len() >= 7 {
            if let Ok(v) = parts[6].trim().parse::<f64>() {
                if v > 0.0 {
                    m.power_w = two_decimals(v);
                }
            }
        }
        out.push(m);
    }
    out
}

#[cfg_attr(not(target_os = "macos"), allow(dead_code))]
pub(crate) fn parse_ioaccelerator_gpus(output: &str) -> Vec<HostGPUMetric> {
    let mut out = Vec::new();
    let mut in_block = false;
    let mut cur_name = String::new();
    let mut cur_class = String::new();
    let mut cur_perf = String::new();
    let mut cur_vram_total_mb = 0.0f64;
    let mut cur_cores = 0i32;

    let flush = |in_block: bool,
                 cur_name: &str,
                 cur_class: &str,
                 cur_perf: &str,
                 cur_vram_total_mb: f64,
                 cur_cores: i32,
                 out: &mut Vec<HostGPUMetric>| {
        if !in_block || cur_perf.is_empty() {
            return;
        }
        let renderer = extract_ioreg_number(cur_perf, "\"Renderer Utilization %\"");
        let tiler = extract_ioreg_number(cur_perf, "\"Tiler Utilization %\"");
        let usage = extract_ioreg_number(cur_perf, "\"Device Utilization %\"")
            .or_else(|| match (renderer, tiler) {
                (Some(r), Some(t)) => Some(r.max(t)),
                (Some(r), None) => Some(r),
                (None, Some(t)) => Some(t),
                (None, None) => None,
            })
            .or_else(|| extract_ioreg_number(cur_perf, "\"GPU Activity(%)\""));

        let mem_used_bytes = extract_ioreg_number(cur_perf, "\"In use system memory\"")
            .filter(|v| *v > 0.0)
            .or_else(|| extract_ioreg_number(cur_perf, "\"vramUsedBytes\"").filter(|v| *v > 0.0))
            .or_else(|| {
                extract_ioreg_number(cur_perf, "\"Alloc system memory\"").filter(|v| *v > 0.0)
            })
            .unwrap_or(0.0);

        if usage.is_none() && mem_used_bytes == 0.0 {
            return;
        }
        let idx = out.len();
        let name = if !cur_name.trim().is_empty() {
            cur_name.trim().to_string()
        } else if !cur_class.trim().is_empty() {
            cur_class.trim().to_string()
        } else {
            format!("Apple GPU {idx}")
        };
        let total_mb = if cur_vram_total_mb > 0.0 {
            cur_vram_total_mb
        } else {
            extract_ioreg_number(cur_perf, "\"Alloc system memory\"")
                .filter(|&v| v > 0.0 && mem_used_bytes > 0.0 && v >= mem_used_bytes)
                .map(|v| two_decimals(v / (1024.0 * 1024.0)))
                .unwrap_or(0.0)
        };
        let temp_c = extract_ioreg_number(cur_perf, "\"Temperature(C)\"")
            .filter(|v| *v > 0.0 && *v < 200.0)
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
            cores: cur_cores,
            mem_used_mb: if mem_used_bytes > 0.0 {
                two_decimals(mem_used_bytes / (1024.0 * 1024.0))
            } else {
                0.0
            },
            mem_total_mb: total_mb,
            temp_c,
            ..Default::default()
        });
    };

    for raw_line in output.lines() {
        let line = raw_line.trim();
        if line.starts_with("+-o ") {
            flush(
                in_block,
                &cur_name,
                &cur_class,
                &cur_perf,
                cur_vram_total_mb,
                cur_cores,
                &mut out,
            );
            in_block = true;
            cur_name.clear();
            cur_class.clear();
            cur_perf.clear();
            cur_vram_total_mb = 0.0;
            cur_cores = 0;
            if let Some(start) = line.find("<class ") {
                let rest = &line[start + "<class ".len()..];
                if let Some(end) = rest.find([',', '>']) {
                    cur_class = rest[..end].trim().to_string();
                }
            }
            continue;
        }
        if !in_block {
            continue;
        }
        if let Some(rest) = line.strip_prefix("\"model\" = ") {
            cur_name = rest.trim().trim_matches('"').trim().to_string();
        } else if let Some(rest) = line.strip_prefix("\"PerformanceStatistics\" = ") {
            cur_perf = rest.to_string();
        } else if let Some(rest) = line.strip_prefix("\"VRAM,totalMB\" = ") {
            if let Ok(v) = rest.trim().parse::<f64>() {
                if v > 0.0 {
                    cur_vram_total_mb = two_decimals(v);
                }
            }
        } else if let Some(rest) = line.strip_prefix("\"gpu-core-count\" = ") {
            if let Ok(v) = rest.trim().parse::<i32>() {
                if v > 0 {
                    cur_cores = v;
                }
            }
        }
    }
    flush(
        in_block,
        &cur_name,
        &cur_class,
        &cur_perf,
        cur_vram_total_mb,
        cur_cores,
        &mut out,
    );
    out
}

#[cfg_attr(not(target_os = "macos"), allow(dead_code))]
fn extract_ioreg_number(dict: &str, key: &str) -> Option<f64> {
    let idx = dict.find(key)?;
    let rest = &dict[idx + key.len()..];
    let eq = rest.find('=')?;
    let rest = rest[eq + 1..].trim_start();
    let mut end = 0usize;
    for (i, ch) in rest.char_indices() {
        if ch.is_ascii_digit() || ch == '.' || (ch == '-' && i == 0) {
            end = i + ch.len_utf8();
        } else {
            break;
        }
    }
    if end == 0 {
        return None;
    }
    let v = rest[..end].parse::<f64>().ok()?;
    if v.is_finite() {
        Some(v)
    } else {
        None
    }
}
