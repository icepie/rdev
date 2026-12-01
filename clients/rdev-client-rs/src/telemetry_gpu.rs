use std::collections::{BTreeMap, HashMap};

use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct HostGPUInfo {
    #[serde(skip_serializing_if = "String::is_empty")]
    pub id: String,
    pub name: String,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub mem_total_mb: f64,
    #[serde(skip_serializing_if = "is_zero_i32")]
    pub cores: i32,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct HostGPUMetric {
    pub id: String,
    pub name: String,
    pub usage_pct: f64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub renderer_pct: f64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub tiler_pct: f64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub enc_pct: f64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub dec_pct: f64,
    #[serde(skip_serializing_if = "is_zero_i32")]
    pub cores: i32,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub mem_used_mb: f64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub mem_total_mb: f64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub temp_c: f64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub power_w: f64,
}

fn is_zero_f64(v: &f64) -> bool {
    *v == 0.0
}

fn is_zero_i32(v: &i32) -> bool {
    *v == 0
}

fn two_decimals(v: f64) -> f64 {
    if !v.is_finite() {
        return 0.0;
    }
    (v * 100.0).round() / 100.0
}

fn clamp_pct(v: f64) -> f64 {
    if !v.is_finite() {
        return 0.0;
    }
    v.clamp(0.0, 100.0)
}

pub struct GpuCollector {
    #[cfg(target_os = "linux")]
    inner: linux::LinuxGpuCollector,
    #[cfg(target_os = "macos")]
    inner: macos::MacGpuCollector,
    #[cfg(windows)]
    inner: windows::WinGpuCollector,
}

impl Default for GpuCollector {
    fn default() -> Self {
        Self::new()
    }
}

impl GpuCollector {
    pub fn new() -> Self {
        Self {
            #[cfg(target_os = "linux")]
            inner: linux::LinuxGpuCollector::new(),
            #[cfg(target_os = "macos")]
            inner: macos::MacGpuCollector::new(),
            #[cfg(windows)]
            inner: windows::WinGpuCollector::new(),
        }
    }

    pub fn info(&mut self) -> Vec<HostGPUInfo> {
        #[cfg(any(target_os = "linux", target_os = "macos", windows))]
        {
            self.inner.info()
        }
        #[cfg(not(any(target_os = "linux", target_os = "macos", windows)))]
        {
            Vec::new()
        }
    }

    pub fn collect(&mut self) -> Vec<HostGPUMetric> {
        #[cfg(any(target_os = "linux", target_os = "macos", windows))]
        {
            self.inner.collect()
        }
        #[cfg(not(any(target_os = "linux", target_os = "macos", windows)))]
        {
            Vec::new()
        }
    }

    pub fn collect_process_gpu(&mut self) -> HashMap<i32, f64> {
        #[cfg(any(target_os = "linux", target_os = "macos", windows))]
        {
            self.inner.collect_process_gpu()
        }
        #[cfg(not(any(target_os = "linux", target_os = "macos", windows)))]
        {
            HashMap::new()
        }
    }

    pub fn extra_temperatures(&self) -> BTreeMap<String, f64> {
        #[cfg(windows)]
        {
            self.inner.thermal_zones()
        }
        #[cfg(not(windows))]
        {
            BTreeMap::new()
        }
    }
}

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
pub(crate) struct DrmFdinfoEngine {
    pub ns: u64,
    pub cycles: u64,
    pub total: u64,
    pub capacity: u64,
}

#[derive(Debug, Clone, Default)]
pub(crate) struct DrmFdinfoRecord {
    pub pdev: String,
    pub client_id: String,
    pub engines: HashMap<String, DrmFdinfoEngine>,
}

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

// ============================================================================
// Linux: NVML (dlopen) + nvidia-smi fallback + DRM sysfs + DRM fdinfo
// ============================================================================

#[cfg(target_os = "linux")]
mod linux {
    use super::*;
    use std::collections::{HashMap, HashSet};
    use std::ffi::{c_char, c_int, c_uint, c_void, CString};
    use std::path::{Path, PathBuf};
    use std::process::Command;
    use std::time::{Instant, SystemTime, UNIX_EPOCH};

    const NVML_TEMPERATURE_GPU: c_uint = 0;

    #[repr(C)]
    struct NvmlUtilization {
        gpu: c_uint,
        memory: c_uint,
    }

    #[repr(C)]
    struct NvmlMemory {
        total: u64,
        free: u64,
        used: u64,
    }

    #[repr(C)]
    #[derive(Clone, Copy, Default)]
    struct NvmlProcUtilSample {
        pid: u32,
        _pad: u32,
        timestamp: u64,
        sm_util: u32,
        mem_util: u32,
        enc_util: u32,
        dec_util: u32,
    }

    struct NvmlDevice {
        id: String,
        name: String,
        handle: *mut c_void,
        mem_total_mb: f64,
    }

    struct LinuxNvml {
        _lib: *mut c_void,
        util_fn: Option<unsafe extern "C" fn(*mut c_void, *mut NvmlUtilization) -> c_int>,
        enc_fn: Option<unsafe extern "C" fn(*mut c_void, *mut c_uint, *mut c_uint) -> c_int>,
        dec_fn: Option<unsafe extern "C" fn(*mut c_void, *mut c_uint, *mut c_uint) -> c_int>,
        proc_fn: Option<
            unsafe extern "C" fn(*mut c_void, *mut NvmlProcUtilSample, *mut c_uint, u64) -> c_int,
        >,
        mem_fn: Option<unsafe extern "C" fn(*mut c_void, *mut NvmlMemory) -> c_int>,
        temp_fn: Option<unsafe extern "C" fn(*mut c_void, c_uint, *mut c_uint) -> c_int>,
        power_fn: Option<unsafe extern "C" fn(*mut c_void, *mut c_uint) -> c_int>,
        devices: Vec<NvmlDevice>,
        last_proc_ts: u64,
    }

    unsafe impl Send for LinuxNvml {}

    impl LinuxNvml {
        #[allow(clippy::missing_transmute_annotations)]
        fn load() -> Option<Self> {
            unsafe {
                let mut lib: *mut c_void = std::ptr::null_mut();
                for name in ["libnvidia-ml.so.1", "libnvidia-ml.so"] {
                    let cname = CString::new(name).ok()?;
                    lib = libc::dlopen(cname.as_ptr(), libc::RTLD_NOW | libc::RTLD_LOCAL);
                    if !lib.is_null() {
                        break;
                    }
                }
                if lib.is_null() {
                    return None;
                }
                let sym = |names: &[&str]| -> *mut c_void {
                    for &n in names {
                        if let Ok(cn) = CString::new(n) {
                            let p = libc::dlsym(lib, cn.as_ptr());
                            if !p.is_null() {
                                return p;
                            }
                        }
                    }
                    std::ptr::null_mut()
                };
                let init_p = sym(&["nvmlInit_v2", "nvmlInit"]);
                let count_p = sym(&["nvmlDeviceGetCount_v2", "nvmlDeviceGetCount"]);
                let by_idx_p = sym(&[
                    "nvmlDeviceGetHandleByIndex_v2",
                    "nvmlDeviceGetHandleByIndex",
                ]);
                if init_p.is_null() || count_p.is_null() || by_idx_p.is_null() {
                    return None;
                }
                let init_fn: unsafe extern "C" fn() -> c_int = std::mem::transmute(init_p);
                let count_fn: unsafe extern "C" fn(*mut c_uint) -> c_int =
                    std::mem::transmute(count_p);
                let by_idx_fn: unsafe extern "C" fn(c_uint, *mut *mut c_void) -> c_int =
                    std::mem::transmute(by_idx_p);
                if init_fn() != 0 {
                    return None;
                }
                let mut count: c_uint = 0;
                if count_fn(&mut count) != 0 || count == 0 {
                    return None;
                }
                let name_p = sym(&["nvmlDeviceGetName"]);
                let name_fn: Option<
                    unsafe extern "C" fn(*mut c_void, *mut c_char, c_uint) -> c_int,
                > = if name_p.is_null() {
                    None
                } else {
                    Some(std::mem::transmute(name_p))
                };
                let util_p = sym(&["nvmlDeviceGetUtilizationRates"]);
                let util_fn = if util_p.is_null() {
                    None
                } else {
                    Some(std::mem::transmute(util_p))
                };
                let enc_p = sym(&["nvmlDeviceGetEncoderUtilization"]);
                let enc_fn = if enc_p.is_null() {
                    None
                } else {
                    Some(std::mem::transmute(enc_p))
                };
                let dec_p = sym(&["nvmlDeviceGetDecoderUtilization"]);
                let dec_fn = if dec_p.is_null() {
                    None
                } else {
                    Some(std::mem::transmute(dec_p))
                };
                let proc_p = sym(&["nvmlDeviceGetProcessUtilization"]);
                let proc_fn = if proc_p.is_null() {
                    None
                } else {
                    Some(std::mem::transmute(proc_p))
                };
                let mem_p = sym(&["nvmlDeviceGetMemoryInfo"]);
                let mem_fn: Option<unsafe extern "C" fn(*mut c_void, *mut NvmlMemory) -> c_int> =
                    if mem_p.is_null() {
                        None
                    } else {
                        Some(std::mem::transmute(mem_p))
                    };
                let temp_p = sym(&["nvmlDeviceGetTemperature"]);
                let temp_fn = if temp_p.is_null() {
                    None
                } else {
                    Some(std::mem::transmute(temp_p))
                };
                let power_p = sym(&["nvmlDeviceGetPowerUsage"]);
                let power_fn = if power_p.is_null() {
                    None
                } else {
                    Some(std::mem::transmute(power_p))
                };

                let mut devices = Vec::new();
                for i in 0..count.min(16) {
                    let mut h: *mut c_void = std::ptr::null_mut();
                    if by_idx_fn(i, &mut h) != 0 || h.is_null() {
                        continue;
                    }
                    let mut name = format!("NVIDIA GPU {i}");
                    if let Some(f) = name_fn {
                        let mut buf = [0 as c_char; 96];
                        if f(h, buf.as_mut_ptr(), buf.len() as c_uint) == 0 {
                            let bytes: Vec<u8> = buf
                                .iter()
                                .take_while(|&&b| b != 0)
                                .map(|&b| b as u8)
                                .collect();
                            let s = String::from_utf8_lossy(&bytes).trim().to_string();
                            if !s.is_empty() {
                                name = s;
                            }
                        }
                    }
                    let mut mem_total_mb = 0.0;
                    if let Some(f) = mem_fn {
                        let mut mem = NvmlMemory {
                            total: 0,
                            free: 0,
                            used: 0,
                        };
                        if f(h, &mut mem) == 0 && mem.total > 0 {
                            mem_total_mb = two_decimals(mem.total as f64 / (1024.0 * 1024.0));
                        }
                    }
                    devices.push(NvmlDevice {
                        id: format!("nvidia-{i}"),
                        name,
                        handle: h,
                        mem_total_mb,
                    });
                }
                if devices.is_empty() {
                    return None;
                }
                Some(Self {
                    _lib: lib,
                    util_fn,
                    enc_fn,
                    dec_fn,
                    proc_fn,
                    mem_fn,
                    temp_fn,
                    power_fn,
                    devices,
                    last_proc_ts: 0,
                })
            }
        }

        fn info(&self) -> Vec<HostGPUInfo> {
            self.devices
                .iter()
                .map(|d| HostGPUInfo {
                    id: d.id.clone(),
                    name: d.name.clone(),
                    mem_total_mb: d.mem_total_mb,
                    cores: 0,
                })
                .collect()
        }

        fn collect(&self) -> Vec<HostGPUMetric> {
            let mut out = Vec::with_capacity(self.devices.len());
            for d in &self.devices {
                let mut m = HostGPUMetric {
                    id: d.id.clone(),
                    name: d.name.clone(),
                    mem_total_mb: d.mem_total_mb,
                    ..Default::default()
                };
                unsafe {
                    if let Some(f) = self.util_fn {
                        let mut u = NvmlUtilization { gpu: 0, memory: 0 };
                        if f(d.handle, &mut u) == 0 {
                            m.usage_pct = clamp_pct(u.gpu as f64);
                        }
                    }
                    if let Some(f) = self.enc_fn {
                        let (mut enc, mut period) = (0u32, 0u32);
                        if f(d.handle, &mut enc, &mut period) == 0 && enc > 0 {
                            m.enc_pct = clamp_pct(enc as f64);
                        }
                    }
                    if let Some(f) = self.dec_fn {
                        let (mut dec, mut period) = (0u32, 0u32);
                        if f(d.handle, &mut dec, &mut period) == 0 && dec > 0 {
                            m.dec_pct = clamp_pct(dec as f64);
                        }
                    }
                    if let Some(f) = self.mem_fn {
                        let mut mem = NvmlMemory {
                            total: 0,
                            free: 0,
                            used: 0,
                        };
                        if f(d.handle, &mut mem) == 0 {
                            if mem.total > 0 {
                                m.mem_total_mb = two_decimals(mem.total as f64 / (1024.0 * 1024.0));
                            }
                            m.mem_used_mb = two_decimals(mem.used as f64 / (1024.0 * 1024.0));
                        }
                    }
                    if let Some(f) = self.temp_fn {
                        let mut t: c_uint = 0;
                        if f(d.handle, NVML_TEMPERATURE_GPU, &mut t) == 0 && t > 0 && t < 200 {
                            m.temp_c = t as f64;
                        }
                    }
                    if let Some(f) = self.power_fn {
                        let mut mw: c_uint = 0;
                        if f(d.handle, &mut mw) == 0 && mw > 0 {
                            m.power_w = two_decimals(mw as f64 / 1000.0);
                        }
                    }
                }
                out.push(m);
            }
            out
        }

        fn collect_process_gpu(&mut self) -> HashMap<i32, f64> {
            let Some(f) = self.proc_fn else {
                return HashMap::new();
            };
            let since = if self.last_proc_ts > 0 {
                self.last_proc_ts
            } else {
                SystemTime::now()
                    .duration_since(UNIX_EPOCH)
                    .map(|d| d.as_micros().saturating_sub(3_000_000) as u64)
                    .unwrap_or(0)
            };
            let mut max_ts = 0u64;
            let mut out = HashMap::new();
            let mut samples = [NvmlProcUtilSample::default(); 64];
            for d in &self.devices {
                let mut count = samples.len() as c_uint;
                let rc = unsafe { f(d.handle, samples.as_mut_ptr(), &mut count, since) };
                if rc != 0 || count == 0 {
                    continue;
                }
                for s in &samples[..(count as usize).min(samples.len())] {
                    if s.timestamp > max_ts {
                        max_ts = s.timestamp;
                    }
                    if s.pid == 0 {
                        continue;
                    }
                    let best = s.sm_util.max(s.enc_util).max(s.dec_util);
                    if best == 0 {
                        continue;
                    }
                    let pct = two_decimals(clamp_pct(best as f64));
                    out.entry(s.pid as i32)
                        .and_modify(|v| {
                            if pct > *v {
                                *v = pct;
                            }
                        })
                        .or_insert(pct);
                }
            }
            if max_ts > 0 {
                self.last_proc_ts = max_ts;
            }
            out
        }
    }

    #[derive(Hash, PartialEq, Eq)]
    struct FdinfoKey {
        pdev: String,
        client: String,
        engine: String,
    }

    struct FdinfoPrev {
        ns: u64,
        cycles: u64,
        total: u64,
        at: Instant,
    }

    #[derive(Default)]
    struct DrmFdinfoSampler {
        prev: HashMap<FdinfoKey, FdinfoPrev>,
    }

    impl DrmFdinfoSampler {
        fn sample(
            &mut self,
            want_pdevs: Option<&HashSet<String>>,
        ) -> (HashMap<String, f64>, HashMap<i32, f64>) {
            let Ok(entries) = std::fs::read_dir("/proc") else {
                return (HashMap::new(), HashMap::new());
            };
            let now = Instant::now();
            let mut seen_client: HashSet<String> = HashSet::new();
            let mut readings: Vec<(i32, DrmFdinfoRecord)> = Vec::new();

            for entry in entries.flatten() {
                let name = entry.file_name();
                let Some(pid_str) = name.to_str() else {
                    continue;
                };
                let Ok(pid) = pid_str.parse::<i32>() else {
                    continue;
                };
                if pid <= 0 {
                    continue;
                }
                let fd_dir = entry.path().join("fd");
                let Ok(fds) = std::fs::read_dir(&fd_dir) else {
                    continue;
                };
                for fd in fds.flatten() {
                    let Ok(target) = std::fs::read_link(fd.path()) else {
                        continue;
                    };
                    if !target.to_string_lossy().starts_with("/dev/dri/") {
                        continue;
                    }
                    let fdinfo_path = entry.path().join("fdinfo").join(fd.file_name());
                    let Ok(raw) = std::fs::read_to_string(fdinfo_path) else {
                        continue;
                    };
                    let Some(rec) = parse_drm_fdinfo(&raw) else {
                        continue;
                    };
                    if let Some(filter) = want_pdevs {
                        if !filter.contains(&rec.pdev) {
                            continue;
                        }
                    }
                    if !rec.client_id.is_empty() {
                        let dk = format!("{}|{}", rec.pdev, rec.client_id);
                        if !seen_client.insert(dk) {
                            continue;
                        }
                    }
                    readings.push((pid, rec));
                }
            }

            let mut next_keys: HashSet<FdinfoKey> = HashSet::new();
            let mut engine_sum: HashMap<String, f64> = HashMap::new();
            let mut engine_pdev: HashMap<String, String> = HashMap::new();
            let mut pid_eng: HashMap<i32, HashMap<String, f64>> = HashMap::new();

            for (pid, rec) in readings {
                let client_key = if rec.client_id.is_empty() {
                    pid.to_string()
                } else {
                    rec.client_id
                };
                for (eng_name, eng) in rec.engines {
                    let k = FdinfoKey {
                        pdev: rec.pdev.clone(),
                        client: client_key.clone(),
                        engine: eng_name.clone(),
                    };
                    if let Some(prev) = self.prev.get(&k) {
                        let dt_ns = now.duration_since(prev.at).as_nanos() as f64;
                        if dt_ns > 50_000_000.0 {
                            let busy = if eng.ns > prev.ns {
                                let cap = eng.capacity.max(1) as f64;
                                clamp_pct((eng.ns - prev.ns) as f64 / (dt_ns * cap) * 100.0)
                            } else if eng.cycles > prev.cycles && eng.total > prev.total {
                                clamp_pct(
                                    (eng.cycles - prev.cycles) as f64
                                        / (eng.total - prev.total) as f64
                                        * 100.0,
                                )
                            } else {
                                0.0
                            };
                            if busy > 0.0 {
                                let ek = format!("{}|{eng_name}", rec.pdev);
                                *engine_sum.entry(ek.clone()).or_insert(0.0) += busy;
                                engine_pdev.insert(ek.clone(), rec.pdev.clone());
                                *pid_eng.entry(pid).or_default().entry(ek).or_insert(0.0) += busy;
                            }
                        }
                    }
                    self.prev.insert(
                        FdinfoKey {
                            pdev: k.pdev.clone(),
                            client: k.client.clone(),
                            engine: k.engine.clone(),
                        },
                        FdinfoPrev {
                            ns: eng.ns,
                            cycles: eng.cycles,
                            total: eng.total,
                            at: now,
                        },
                    );
                    next_keys.insert(k);
                }
            }
            self.prev.retain(|k, _| next_keys.contains(k));

            let mut card_pct = HashMap::new();
            for (ek, sum) in engine_sum {
                if let Some(pdev) = engine_pdev.get(&ek) {
                    let v = two_decimals(clamp_pct(sum));
                    card_pct
                        .entry(pdev.clone())
                        .and_modify(|cur| {
                            if v > *cur {
                                *cur = v;
                            }
                        })
                        .or_insert(v);
                }
            }
            let mut pid_pct = HashMap::new();
            for (pid, engs) in pid_eng {
                let best = engs.values().copied().fold(0.0f64, f64::max);
                if best >= 0.05 {
                    pid_pct.insert(pid, two_decimals(clamp_pct(best)));
                }
            }
            (card_pct, pid_pct)
        }
    }

    struct DrmCard {
        id: String,
        name: String,
        pdev: String,
        device_path: PathBuf,
        has_busy: bool,
        intel_freq: Option<(PathBuf, PathBuf)>,
    }

    pub struct LinuxGpuCollector {
        nvml: Option<LinuxNvml>,
        has_nvidia_smi: bool,
        cards: Vec<DrmCard>,
        fdinfo: DrmFdinfoSampler,
        need_card_fdinfo: bool,
    }

    impl LinuxGpuCollector {
        pub fn new() -> Self {
            let nvml = LinuxNvml::load();
            let has_nvml = nvml.is_some();
            let has_nvidia_smi = !has_nvml && Path::new("/usr/bin/nvidia-smi").is_file();

            let mut cards = Vec::new();
            let mut need_card_fdinfo = false;
            if let Ok(entries) = std::fs::read_dir("/sys/class/drm") {
                let mut paths: Vec<PathBuf> = entries
                    .flatten()
                    .map(|e| e.path())
                    .filter(|p| {
                        p.file_name()
                            .and_then(|s| s.to_str())
                            .is_some_and(|n| n.starts_with("card") && !n.contains('-'))
                    })
                    .collect();
                paths.sort();
                for card_path in paths {
                    let Some(id) = card_path
                        .file_name()
                        .and_then(|s| s.to_str())
                        .map(|s| s.to_string())
                    else {
                        continue;
                    };
                    let dev_path = card_path.join("device");
                    let vendor = read_trimmed(&dev_path.join("vendor")).to_ascii_lowercase();
                    if vendor != "0x1002" && vendor != "0x8086" && vendor != "0x10de" {
                        continue;
                    }
                    if vendor == "0x10de" && (has_nvml || has_nvidia_smi) {
                        continue;
                    }
                    let has_busy = dev_path.join("gpu_busy_percent").is_file();
                    let has_vram = dev_path.join("mem_info_vram_total").is_file();
                    let intel_freq = find_intel_freq_paths(&card_path, &dev_path);
                    let has_hwmon = first_hwmon_dir(&dev_path).is_some();
                    if !has_busy && !has_vram && intel_freq.is_none() && !has_hwmon {
                        continue;
                    }
                    let device_id = read_trimmed(&dev_path.join("device")).to_ascii_lowercase();
                    let name = resolve_gpu_name(&dev_path, &vendor, &device_id, &id);
                    let pdev = read_pci_slot(&dev_path);
                    if !has_busy && !pdev.is_empty() {
                        need_card_fdinfo = true;
                    }
                    cards.push(DrmCard {
                        id,
                        name,
                        pdev,
                        device_path: dev_path,
                        has_busy,
                        intel_freq,
                    });
                }
            }
            Self {
                nvml,
                has_nvidia_smi,
                cards,
                fdinfo: DrmFdinfoSampler::default(),
                need_card_fdinfo,
            }
        }

        fn sample_nvidia_smi(&self) -> Vec<HostGPUMetric> {
            if !self.has_nvidia_smi {
                return Vec::new();
            }
            let Ok(out) = Command::new("/usr/bin/nvidia-smi")
                .args([
                    "--query-gpu=index,name,utilization.gpu,memory.used,memory.total,temperature.gpu,power.draw",
                    "--format=csv,noheader,nounits",
                ])
                .output()
            else {
                return Vec::new();
            };
            if !out.status.success() {
                return Vec::new();
            }
            parse_nvidia_smi_csv(&String::from_utf8_lossy(&out.stdout))
        }

        pub fn info(&mut self) -> Vec<HostGPUInfo> {
            let mut out = Vec::new();
            if let Some(nvml) = &self.nvml {
                out.extend(nvml.info());
            } else if self.has_nvidia_smi {
                for m in self.sample_nvidia_smi() {
                    out.push(HostGPUInfo {
                        id: m.id,
                        name: m.name,
                        mem_total_mb: m.mem_total_mb,
                        cores: 0,
                    });
                }
            }
            for card in &self.cards {
                let mem_total_mb = read_u64_file(&card.device_path.join("mem_info_vram_total"))
                    .filter(|&v| v > 0)
                    .map(|v| two_decimals(v as f64 / (1024.0 * 1024.0)))
                    .unwrap_or(0.0);
                out.push(HostGPUInfo {
                    id: card.id.clone(),
                    name: card.name.clone(),
                    mem_total_mb,
                    cores: 0,
                });
            }
            out
        }

        pub fn collect(&mut self) -> Vec<HostGPUMetric> {
            let mut out = Vec::new();
            if let Some(nvml) = &self.nvml {
                out.extend(nvml.collect());
            } else if self.has_nvidia_smi {
                out.extend(self.sample_nvidia_smi());
            }

            let fdinfo_cards = if self.need_card_fdinfo {
                let want: HashSet<String> = self
                    .cards
                    .iter()
                    .filter(|c| !c.has_busy && !c.pdev.is_empty())
                    .map(|c| c.pdev.clone())
                    .collect();
                if want.is_empty() {
                    HashMap::new()
                } else {
                    self.fdinfo.sample(Some(&want)).0
                }
            } else {
                HashMap::new()
            };

            for card in &self.cards {
                let mut m = HostGPUMetric {
                    id: card.id.clone(),
                    name: card.name.clone(),
                    ..Default::default()
                };
                if card.has_busy {
                    if let Some(b) = read_u64_file(&card.device_path.join("gpu_busy_percent")) {
                        m.usage_pct = clamp_pct(b as f64);
                    }
                } else if let Some(&pct) = fdinfo_cards.get(&card.pdev) {
                    m.usage_pct = pct;
                } else if let Some((act_p, max_p)) = &card.intel_freq {
                    if let (Some(act), Some(max_f)) = (read_u64_file(act_p), read_u64_file(max_p)) {
                        if max_f > 0 {
                            m.usage_pct =
                                two_decimals(clamp_pct((act as f64) * 100.0 / (max_f as f64)));
                        }
                    }
                }
                if let Some(v) = read_u64_file(&card.device_path.join("mem_info_vram_total")) {
                    if v > 0 {
                        m.mem_total_mb = two_decimals(v as f64 / (1024.0 * 1024.0));
                    }
                }
                if let Some(v) = read_u64_file(&card.device_path.join("mem_info_vram_used")) {
                    m.mem_used_mb = two_decimals(v as f64 / (1024.0 * 1024.0));
                }
                if let Some(hwmon) = first_hwmon_dir(&card.device_path) {
                    if let Some(t) = read_u64_file(&hwmon.join("temp1_input")) {
                        if t > 0 && t < 200_000 {
                            m.temp_c = two_decimals(t as f64 / 1000.0);
                        }
                    }
                    if let Some(p) = read_u64_file(&hwmon.join("power1_average"))
                        .or_else(|| read_u64_file(&hwmon.join("power1_input")))
                    {
                        if p > 0 {
                            m.power_w = two_decimals(p as f64 / 1_000_000.0);
                        }
                    }
                }
                out.push(m);
            }
            out
        }

        pub fn collect_process_gpu(&mut self) -> HashMap<i32, f64> {
            let mut out = HashMap::new();
            if let Some(nvml) = &mut self.nvml {
                for (pid, pct) in nvml.collect_process_gpu() {
                    out.entry(pid)
                        .and_modify(|v| {
                            if pct > *v {
                                *v = pct;
                            }
                        })
                        .or_insert(pct);
                }
            }
            if !self.cards.is_empty() {
                let (_, pid_pct) = self.fdinfo.sample(None);
                for (pid, pct) in pid_pct {
                    out.entry(pid)
                        .and_modify(|v| {
                            if pct > *v {
                                *v = pct;
                            }
                        })
                        .or_insert(pct);
                }
            }
            out
        }
    }

    fn read_trimmed(path: &Path) -> String {
        std::fs::read_to_string(path)
            .map(|s| s.trim().to_string())
            .unwrap_or_default()
    }

    fn read_u64_file(path: &Path) -> Option<u64> {
        read_trimmed(path).parse::<u64>().ok()
    }

    fn read_pci_slot(dev_path: &Path) -> String {
        for line in read_trimmed(&dev_path.join("uevent")).lines() {
            if let Some(rest) = line.strip_prefix("PCI_SLOT_NAME=") {
                return rest.trim().to_string();
            }
        }
        String::new()
    }

    fn first_hwmon_dir(dev_path: &Path) -> Option<PathBuf> {
        let mut dirs: Vec<PathBuf> = std::fs::read_dir(dev_path.join("hwmon"))
            .ok()?
            .flatten()
            .map(|e| e.path())
            .filter(|p| {
                p.file_name()
                    .and_then(|s| s.to_str())
                    .is_some_and(|n| n.starts_with("hwmon"))
            })
            .collect();
        dirs.sort();
        dirs.into_iter().next()
    }

    fn find_intel_freq_paths(card_path: &Path, dev_path: &Path) -> Option<(PathBuf, PathBuf)> {
        let candidates = [
            (
                card_path.join("gt/gt0/rps_act_freq_mhz"),
                card_path.join("gt/gt0/rps_max_freq_mhz"),
            ),
            (
                card_path.join("gt_act_freq_mhz"),
                card_path.join("gt_max_freq_mhz"),
            ),
            (
                dev_path.join("tile0/gt0/freq0/act_freq"),
                dev_path.join("tile0/gt0/freq0/max_freq"),
            ),
        ];
        candidates
            .into_iter()
            .find(|(a, b)| a.is_file() && b.is_file())
    }

    fn resolve_gpu_name(dev_path: &Path, vendor: &str, device_id: &str, id: &str) -> String {
        let prod = read_trimmed(&dev_path.join("product_name"));
        if !prod.is_empty() {
            return prod;
        }
        if let Some(model) = lookup_pci_ids_model(vendor, device_id) {
            return format_gpu_name(vendor, &model);
        }
        match vendor {
            "0x1002" => format!("AMD GPU ({id})"),
            "0x8086" => format!("Intel GPU ({id})"),
            "0x10de" => format!("NVIDIA GPU ({id})"),
            _ => format!("GPU ({id})"),
        }
    }

    fn format_gpu_name(vendor: &str, raw: &str) -> String {
        let mut name = raw.trim();
        if let Some(s) = name.find('[') {
            if let Some(e) = name[s + 1..].find(']') {
                name = name[s + 1..s + 1 + e].trim();
            }
        }
        let lower = name.to_ascii_lowercase();
        match vendor {
            "0x1002" if !lower.contains("amd") => format!("AMD {name}"),
            "0x8086" if !lower.contains("intel") => format!("Intel {name}"),
            "0x10de" if !lower.contains("nvidia") => format!("NVIDIA {name}"),
            _ => name.to_string(),
        }
    }

    fn lookup_pci_ids_model(vendor_hex: &str, device_hex: &str) -> Option<String> {
        let v = vendor_hex
            .trim()
            .trim_start_matches("0x")
            .to_ascii_lowercase();
        let d = device_hex
            .trim()
            .trim_start_matches("0x")
            .to_ascii_lowercase();
        if v.len() != 4 || d.len() != 4 {
            return None;
        }
        for path in [
            "/usr/share/hwdata/pci.ids",
            "/usr/share/misc/pci.ids",
            "/usr/share/pci.ids",
        ] {
            let Ok(text) = std::fs::read_to_string(path) else {
                continue;
            };
            let mut in_vendor = false;
            for line in text.lines() {
                if line.is_empty() || line.starts_with('#') {
                    continue;
                }
                if !line.starts_with('\t') {
                    if in_vendor {
                        break;
                    }
                    if line.len() >= 4
                        && line[..4].eq_ignore_ascii_case(&v)
                        && (line.len() == 4 || line.as_bytes()[4].is_ascii_whitespace())
                    {
                        in_vendor = true;
                    }
                    continue;
                }
                if !in_vendor || line.len() < 6 || line.as_bytes()[1] == b'\t' {
                    continue;
                }
                if line[1..5].eq_ignore_ascii_case(&d) && line.as_bytes()[5].is_ascii_whitespace() {
                    return Some(line[5..].trim().to_string());
                }
            }
        }
        None
    }
}

// ============================================================================
// macOS: Native IOKit IOAccelerator (+ bounded ioreg fallback) & per-PID GPU
// ============================================================================

#[cfg(target_os = "macos")]
mod macos {
    use super::*;
    use crate::telemetry_extra::macos::iokit;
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
}

// ============================================================================
// Windows: NVML + nvidia-smi fallback + DXGI + PDH (GPU Engine, Dedicated+Shared, Thermal)
// ============================================================================

#[cfg(windows)]
mod windows {
    use super::*;
    use libloading::Library;
    use std::ffi::{c_char, c_int, c_uint, c_void};
    use std::os::windows::process::CommandExt;
    use std::path::PathBuf;
    use std::process::Command;
    use std::time::{SystemTime, UNIX_EPOCH};

    const NVML_TEMPERATURE_GPU: c_uint = 0;
    const DXGI_VENDOR_NVIDIA: u32 = 0x10DE;
    const DXGI_ADAPTER_FLAG_SOFTWARE: u32 = 2;
    const PDH_FMT_DOUBLE: u32 = 0x0000_0200;
    const PDH_MORE_DATA: u32 = 0x8000_07D2;
    const CREATE_NO_WINDOW: u32 = 0x0800_0000;

    #[repr(C)]
    struct Guid {
        data1: u32,
        data2: u16,
        data3: u16,
        data4: [u8; 8],
    }

    const IID_IDXGIFACTORY1: Guid = Guid {
        data1: 0x770a_ae78,
        data2: 0xf26f,
        data3: 0x4dba,
        data4: [0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87],
    };

    #[repr(C)]
    struct DxgiAdapterDesc1 {
        description: [u16; 128],
        vendor_id: u32,
        device_id: u32,
        sub_sys_id: u32,
        revision: u32,
        dedicated_video_memory: usize,
        dedicated_system_memory: usize,
        shared_system_memory: usize,
        adapter_luid_low: u32,
        adapter_luid_high: i32,
        flags: u32,
    }

    #[repr(C)]
    struct NvmlUtilization {
        gpu: c_uint,
        memory: c_uint,
    }

    #[repr(C)]
    struct NvmlMemory {
        total: u64,
        free: u64,
        used: u64,
    }

    #[repr(C)]
    #[derive(Clone, Copy, Default)]
    struct NvmlProcUtilSample {
        pid: u32,
        _pad: u32,
        timestamp: u64,
        sm_util: u32,
        mem_util: u32,
        enc_util: u32,
        dec_util: u32,
    }

    #[repr(C)]
    struct PdhFmtCounterValueItemW {
        sz_name: *const u16,
        c_status: u32,
        _pad: u32,
        double_value: f64,
    }

    struct WinNvmlDev {
        id: String,
        name: String,
        handle: *mut c_void,
        mem_total_mb: f64,
    }

    struct WinNvml {
        _lib: Library,
        util_fn: Option<unsafe extern "C" fn(*mut c_void, *mut NvmlUtilization) -> c_int>,
        enc_fn: Option<unsafe extern "C" fn(*mut c_void, *mut c_uint, *mut c_uint) -> c_int>,
        dec_fn: Option<unsafe extern "C" fn(*mut c_void, *mut c_uint, *mut c_uint) -> c_int>,
        proc_fn: Option<
            unsafe extern "C" fn(*mut c_void, *mut NvmlProcUtilSample, *mut c_uint, u64) -> c_int,
        >,
        mem_fn: Option<unsafe extern "C" fn(*mut c_void, *mut NvmlMemory) -> c_int>,
        temp_fn: Option<unsafe extern "C" fn(*mut c_void, c_uint, *mut c_uint) -> c_int>,
        power_fn: Option<unsafe extern "C" fn(*mut c_void, *mut c_uint) -> c_int>,
        devices: Vec<WinNvmlDev>,
        last_proc_ts: u64,
    }

    unsafe impl Send for WinNvml {}

    impl WinNvml {
        fn load() -> Option<Self> {
            let mut candidates = vec![PathBuf::from("nvml.dll")];
            if let Ok(pf) = std::env::var("ProgramFiles") {
                candidates.push(PathBuf::from(pf).join("NVIDIA Corporation/NVSMI/nvml.dll"));
            }
            if let Ok(sr) = std::env::var("SystemRoot") {
                candidates.push(PathBuf::from(sr).join("System32/nvml.dll"));
            }
            let lib = candidates
                .into_iter()
                .find_map(|p| unsafe { Library::new(p).ok() })?;

            unsafe {
                let init_fn: unsafe extern "C" fn() -> c_int = *lib
                    .get(b"nvmlInit_v2\0")
                    .or_else(|_| lib.get(b"nvmlInit\0"))
                    .ok()?;
                let count_fn: unsafe extern "C" fn(*mut c_uint) -> c_int = *lib
                    .get(b"nvmlDeviceGetCount_v2\0")
                    .or_else(|_| lib.get(b"nvmlDeviceGetCount\0"))
                    .ok()?;
                let by_idx_fn: unsafe extern "C" fn(c_uint, *mut *mut c_void) -> c_int = *lib
                    .get(b"nvmlDeviceGetHandleByIndex_v2\0")
                    .or_else(|_| lib.get(b"nvmlDeviceGetHandleByIndex\0"))
                    .ok()?;
                if init_fn() != 0 {
                    return None;
                }
                let mut count: c_uint = 0;
                if count_fn(&mut count) != 0 || count == 0 {
                    return None;
                }
                let name_fn: Option<
                    unsafe extern "C" fn(*mut c_void, *mut c_char, c_uint) -> c_int,
                > = lib.get(b"nvmlDeviceGetName\0").ok().map(|s| *s);
                let util_fn = lib.get(b"nvmlDeviceGetUtilizationRates\0").ok().map(|s| *s);
                let enc_fn = lib
                    .get(b"nvmlDeviceGetEncoderUtilization\0")
                    .ok()
                    .map(|s| *s);
                let dec_fn = lib
                    .get(b"nvmlDeviceGetDecoderUtilization\0")
                    .ok()
                    .map(|s| *s);
                let proc_fn = lib
                    .get(b"nvmlDeviceGetProcessUtilization\0")
                    .ok()
                    .map(|s| *s);
                let mem_fn: Option<unsafe extern "C" fn(*mut c_void, *mut NvmlMemory) -> c_int> =
                    lib.get(b"nvmlDeviceGetMemoryInfo\0").ok().map(|s| *s);
                let temp_fn = lib.get(b"nvmlDeviceGetTemperature\0").ok().map(|s| *s);
                let power_fn = lib.get(b"nvmlDeviceGetPowerUsage\0").ok().map(|s| *s);

                let mut devices = Vec::new();
                for i in 0..count.min(16) {
                    let mut h: *mut c_void = std::ptr::null_mut();
                    if by_idx_fn(i, &mut h) != 0 || h.is_null() {
                        continue;
                    }
                    let mut name = format!("NVIDIA GPU {i}");
                    if let Some(f) = name_fn {
                        let mut buf = [0 as c_char; 96];
                        if f(h, buf.as_mut_ptr(), buf.len() as c_uint) == 0 {
                            let bytes: Vec<u8> = buf
                                .iter()
                                .take_while(|&&b| b != 0)
                                .map(|&b| b as u8)
                                .collect();
                            let s = String::from_utf8_lossy(&bytes).trim().to_string();
                            if !s.is_empty() {
                                name = s;
                            }
                        }
                    }
                    let mut mem_total_mb = 0.0;
                    if let Some(f) = mem_fn {
                        let mut mem = NvmlMemory {
                            total: 0,
                            free: 0,
                            used: 0,
                        };
                        if f(h, &mut mem) == 0 && mem.total > 0 {
                            mem_total_mb = two_decimals(mem.total as f64 / (1024.0 * 1024.0));
                        }
                    }
                    devices.push(WinNvmlDev {
                        id: format!("nvidia-{i}"),
                        name,
                        handle: h,
                        mem_total_mb,
                    });
                }
                if devices.is_empty() {
                    return None;
                }
                Some(Self {
                    _lib: lib,
                    util_fn,
                    enc_fn,
                    dec_fn,
                    proc_fn,
                    mem_fn,
                    temp_fn,
                    power_fn,
                    devices,
                    last_proc_ts: 0,
                })
            }
        }

        fn collect_process_gpu(&mut self) -> HashMap<i32, f64> {
            let Some(f) = self.proc_fn else {
                return HashMap::new();
            };
            let since = if self.last_proc_ts > 0 {
                self.last_proc_ts
            } else {
                SystemTime::now()
                    .duration_since(UNIX_EPOCH)
                    .map(|d| d.as_micros().saturating_sub(3_000_000) as u64)
                    .unwrap_or(0)
            };
            let mut max_ts = 0u64;
            let mut out = HashMap::new();
            let mut samples = [NvmlProcUtilSample::default(); 64];
            for d in &self.devices {
                let mut count = samples.len() as c_uint;
                let rc = unsafe { f(d.handle, samples.as_mut_ptr(), &mut count, since) };
                if rc != 0 || count == 0 {
                    continue;
                }
                for s in &samples[..(count as usize).min(samples.len())] {
                    if s.timestamp > max_ts {
                        max_ts = s.timestamp;
                    }
                    if s.pid == 0 {
                        continue;
                    }
                    let best = s.sm_util.max(s.enc_util).max(s.dec_util);
                    if best == 0 {
                        continue;
                    }
                    let pct = two_decimals(clamp_pct(best as f64));
                    out.entry(s.pid as i32)
                        .and_modify(|v| {
                            if pct > *v {
                                *v = pct;
                            }
                        })
                        .or_insert(pct);
                }
            }
            if max_ts > 0 {
                self.last_proc_ts = max_ts;
            }
            out
        }
    }

    struct DxgiAdapter {
        id: String,
        luid: String,
        name: String,
        vendor_id: u32,
        dedicated_total_mb: f64,
        shared_total_mb: f64,
        mem_total_mb: f64,
    }

    #[allow(clippy::missing_transmute_annotations)]
    fn enumerate_dxgi_adapters() -> Vec<DxgiAdapter> {
        let mut out = Vec::new();
        let Ok(lib) = (unsafe { Library::new("dxgi.dll") }) else {
            return out;
        };
        unsafe {
            let Ok(create_fn) = lib
                .get::<unsafe extern "system" fn(*const Guid, *mut *mut c_void) -> i32>(
                    b"CreateDXGIFactory1\0",
                )
            else {
                return out;
            };
            let mut factory: *mut c_void = std::ptr::null_mut();
            if create_fn(&IID_IDXGIFACTORY1, &mut factory) < 0 || factory.is_null() {
                return out;
            }
            let f_vtbl = *(factory as *const *const usize);
            let f_release: unsafe extern "system" fn(*mut c_void) -> u32 =
                std::mem::transmute(*f_vtbl.add(2));
            let f_enum: unsafe extern "system" fn(*mut c_void, u32, *mut *mut c_void) -> i32 =
                std::mem::transmute(*f_vtbl.add(12));

            let mut seen = std::collections::HashSet::new();
            for i in 0..16u32 {
                let mut adapter: *mut c_void = std::ptr::null_mut();
                if f_enum(factory, i, &mut adapter) < 0 || adapter.is_null() {
                    break;
                }
                let a_vtbl = *(adapter as *const *const usize);
                let a_release: unsafe extern "system" fn(*mut c_void) -> u32 =
                    std::mem::transmute(*a_vtbl.add(2));
                let a_desc: unsafe extern "system" fn(*mut c_void, *mut DxgiAdapterDesc1) -> i32 =
                    std::mem::transmute(*a_vtbl.add(10));
                let mut desc: DxgiAdapterDesc1 = std::mem::zeroed();
                let hr = a_desc(adapter, &mut desc);
                a_release(adapter);
                if hr < 0 || (desc.flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 {
                    continue;
                }
                let end = desc
                    .description
                    .iter()
                    .position(|&c| c == 0)
                    .unwrap_or(desc.description.len());
                let name = String::from_utf16_lossy(&desc.description[..end])
                    .trim()
                    .to_string();
                if name.is_empty() || name.to_ascii_lowercase().contains("microsoft basic render") {
                    continue;
                }
                let luid = format!(
                    "luid_0x{:08x}_0x{:08x}",
                    desc.adapter_luid_high as u32, desc.adapter_luid_low
                );
                if !seen.insert(luid.clone()) {
                    continue;
                }
                let ded_mb = two_decimals(desc.dedicated_video_memory as f64 / (1024.0 * 1024.0));
                let shared_mb = two_decimals(desc.shared_system_memory as f64 / (1024.0 * 1024.0));
                let (total_mb, _) = combine_win_gpu_memory(ded_mb, shared_mb, 0.0, 0.0);
                out.push(DxgiAdapter {
                    id: format!("gpu-{}", out.len()),
                    luid,
                    name,
                    vendor_id: desc.vendor_id,
                    dedicated_total_mb: ded_mb,
                    shared_total_mb: shared_mb,
                    mem_total_mb: total_mb,
                });
            }
            f_release(factory);
        }
        out
    }

    struct WinPdh {
        _lib: Library,
        query: *mut c_void,
        engine_counter: *mut c_void,
        dedicated_counter: *mut c_void,
        shared_counter: *mut c_void,
        thermal_counter: *mut c_void,
        collect_fn: unsafe extern "system" fn(*mut c_void) -> u32,
        get_array_fn:
            unsafe extern "system" fn(*mut c_void, u32, *mut u32, *mut u32, *mut c_void) -> u32,
        close_fn: Option<unsafe extern "system" fn(*mut c_void) -> u32>,
        primed: bool,
    }

    unsafe impl Send for WinPdh {}

    impl Drop for WinPdh {
        fn drop(&mut self) {
            if let Some(f) = self.close_fn {
                if !self.query.is_null() {
                    unsafe {
                        let _ = f(self.query);
                    }
                }
            }
        }
    }

    impl WinPdh {
        fn open() -> Option<Self> {
            let lib = unsafe { Library::new("pdh.dll").ok()? };
            unsafe {
                let open_fn: unsafe extern "system" fn(*const u16, usize, *mut *mut c_void) -> u32 =
                    *lib.get(b"PdhOpenQueryW\0").ok()?;
                let add_fn: unsafe extern "system" fn(
                    *mut c_void,
                    *const u16,
                    usize,
                    *mut *mut c_void,
                ) -> u32 = *lib.get(b"PdhAddEnglishCounterW\0").ok()?;
                let collect_fn: unsafe extern "system" fn(*mut c_void) -> u32 =
                    *lib.get(b"PdhCollectQueryData\0").ok()?;
                let get_array_fn: unsafe extern "system" fn(
                    *mut c_void,
                    u32,
                    *mut u32,
                    *mut u32,
                    *mut c_void,
                ) -> u32 = *lib.get(b"PdhGetFormattedCounterArrayW\0").ok()?;
                let close_fn: Option<unsafe extern "system" fn(*mut c_void) -> u32> =
                    lib.get(b"PdhCloseQuery\0").ok().map(|s| *s);

                let mut query: *mut c_void = std::ptr::null_mut();
                if open_fn(std::ptr::null(), 0, &mut query) != 0 || query.is_null() {
                    return None;
                }
                let mut add_counter = |path: &str| -> *mut c_void {
                    let wide: Vec<u16> = path.encode_utf16().chain(std::iter::once(0)).collect();
                    let mut h: *mut c_void = std::ptr::null_mut();
                    if add_fn(query, wide.as_ptr(), 0, &mut h) == 0 {
                        h
                    } else {
                        std::ptr::null_mut()
                    }
                };
                let engine_counter = add_counter(r"\GPU Engine(*)\Utilization Percentage");
                let dedicated_counter = add_counter(r"\GPU Adapter Memory(*)\Dedicated Usage");
                let shared_counter = add_counter(r"\GPU Adapter Memory(*)\Shared Usage");
                let thermal_counter =
                    add_counter(r"\Thermal Zone Information(*)\High Precision Temperature");

                if engine_counter.is_null()
                    && dedicated_counter.is_null()
                    && shared_counter.is_null()
                    && thermal_counter.is_null()
                {
                    if let Some(f) = close_fn {
                        let _ = f(query);
                    }
                    return None;
                }
                let primed = collect_fn(query) == 0;
                Some(Self {
                    _lib: lib,
                    query,
                    engine_counter,
                    dedicated_counter,
                    shared_counter,
                    thermal_counter,
                    collect_fn,
                    get_array_fn,
                    close_fn,
                    primed,
                })
            }
        }

        fn read_array(&self, counter: *mut c_void) -> Vec<PdhCounterSample> {
            if counter.is_null() {
                return Vec::new();
            }
            unsafe {
                let mut buf_size: u32 = 0;
                let mut item_count: u32 = 0;
                let st = (self.get_array_fn)(
                    counter,
                    PDH_FMT_DOUBLE,
                    &mut buf_size,
                    &mut item_count,
                    std::ptr::null_mut(),
                );
                if st != PDH_MORE_DATA || buf_size == 0 {
                    return Vec::new();
                }
                let mut buf = vec![0u8; buf_size as usize];
                let st = (self.get_array_fn)(
                    counter,
                    PDH_FMT_DOUBLE,
                    &mut buf_size,
                    &mut item_count,
                    buf.as_mut_ptr() as *mut c_void,
                );
                if st != 0 || item_count == 0 {
                    return Vec::new();
                }
                let item_size = std::mem::size_of::<PdhFmtCounterValueItemW>();
                let max_items = (buf.len() / item_size).min(item_count as usize);
                let items = std::slice::from_raw_parts(
                    buf.as_ptr() as *const PdhFmtCounterValueItemW,
                    max_items,
                );
                let mut out = Vec::with_capacity(max_items);
                for it in items {
                    if it.c_status != 0 || it.sz_name.is_null() {
                        continue;
                    }
                    let mut len = 0usize;
                    while len < 512 && *it.sz_name.add(len) != 0 {
                        len += 1;
                    }
                    let name =
                        String::from_utf16_lossy(std::slice::from_raw_parts(it.sz_name, len));
                    if !name.is_empty() {
                        out.push(PdhCounterSample {
                            instance: name,
                            value: it.double_value,
                        });
                    }
                }
                out
            }
        }
    }

    pub struct WinGpuCollector {
        nvml: Option<WinNvml>,
        has_nvidia_smi: bool,
        adapters: Vec<DxgiAdapter>,
        pdh: Option<WinPdh>,
        last_engine_samples: Vec<PdhCounterSample>,
        last_thermal_zones: BTreeMap<String, f64>,
    }

    impl WinGpuCollector {
        pub fn new() -> Self {
            let nvml = WinNvml::load();
            let has_nvml = nvml.is_some();
            let has_nvidia_smi = !has_nvml
                && std::env::var("SystemRoot")
                    .map(|sr| PathBuf::from(sr).join("System32/nvidia-smi.exe").is_file())
                    .unwrap_or(false);
            let mut adapters = enumerate_dxgi_adapters();
            if has_nvml || has_nvidia_smi {
                adapters.retain(|a| a.vendor_id != DXGI_VENDOR_NVIDIA);
            }
            let pdh = WinPdh::open();
            Self {
                nvml,
                has_nvidia_smi,
                adapters,
                pdh,
                last_engine_samples: Vec::new(),
                last_thermal_zones: BTreeMap::new(),
            }
        }

        fn sample_nvidia_smi(&self) -> Vec<HostGPUMetric> {
            if !self.has_nvidia_smi {
                return Vec::new();
            }
            let Ok(out) = Command::new("nvidia-smi")
                .args([
                    "--query-gpu=index,name,utilization.gpu,memory.used,memory.total,temperature.gpu,power.draw",
                    "--format=csv,noheader,nounits",
                ])
                .creation_flags(CREATE_NO_WINDOW)
                .output()
            else {
                return Vec::new();
            };
            if !out.status.success() {
                return Vec::new();
            }
            parse_nvidia_smi_csv(&String::from_utf8_lossy(&out.stdout))
        }

        pub fn info(&mut self) -> Vec<HostGPUInfo> {
            let mut out = Vec::new();
            if let Some(nvml) = &self.nvml {
                for d in &nvml.devices {
                    out.push(HostGPUInfo {
                        id: d.id.clone(),
                        name: d.name.clone(),
                        mem_total_mb: d.mem_total_mb,
                        cores: 0,
                    });
                }
            } else if self.has_nvidia_smi {
                for m in self.sample_nvidia_smi() {
                    out.push(HostGPUInfo {
                        id: m.id,
                        name: m.name,
                        mem_total_mb: m.mem_total_mb,
                        cores: 0,
                    });
                }
            }
            for a in &self.adapters {
                out.push(HostGPUInfo {
                    id: a.id.clone(),
                    name: a.name.clone(),
                    mem_total_mb: a.mem_total_mb,
                    cores: 0,
                });
            }
            out
        }

        pub fn collect(&mut self) -> Vec<HostGPUMetric> {
            let mut out = Vec::new();
            if let Some(nvml) = &self.nvml {
                for d in &nvml.devices {
                    let mut m = HostGPUMetric {
                        id: d.id.clone(),
                        name: d.name.clone(),
                        mem_total_mb: d.mem_total_mb,
                        ..Default::default()
                    };
                    unsafe {
                        if let Some(f) = nvml.util_fn {
                            let mut u = NvmlUtilization { gpu: 0, memory: 0 };
                            if f(d.handle, &mut u) == 0 {
                                m.usage_pct = clamp_pct(u.gpu as f64);
                            }
                        }
                        if let Some(f) = nvml.enc_fn {
                            let (mut enc, mut period) = (0u32, 0u32);
                            if f(d.handle, &mut enc, &mut period) == 0 && enc > 0 {
                                m.enc_pct = clamp_pct(enc as f64);
                            }
                        }
                        if let Some(f) = nvml.dec_fn {
                            let (mut dec, mut period) = (0u32, 0u32);
                            if f(d.handle, &mut dec, &mut period) == 0 && dec > 0 {
                                m.dec_pct = clamp_pct(dec as f64);
                            }
                        }
                        if let Some(f) = nvml.mem_fn {
                            let mut mem = NvmlMemory {
                                total: 0,
                                free: 0,
                                used: 0,
                            };
                            if f(d.handle, &mut mem) == 0 {
                                if mem.total > 0 {
                                    m.mem_total_mb =
                                        two_decimals(mem.total as f64 / (1024.0 * 1024.0));
                                }
                                m.mem_used_mb = two_decimals(mem.used as f64 / (1024.0 * 1024.0));
                            }
                        }
                        if let Some(f) = nvml.temp_fn {
                            let mut t: c_uint = 0;
                            if f(d.handle, NVML_TEMPERATURE_GPU, &mut t) == 0 && t > 0 && t < 200 {
                                m.temp_c = t as f64;
                            }
                        }
                        if let Some(f) = nvml.power_fn {
                            let mut mw: c_uint = 0;
                            if f(d.handle, &mut mw) == 0 && mw > 0 {
                                m.power_w = two_decimals(mw as f64 / 1000.0);
                            }
                        }
                    }
                    out.push(m);
                }
            } else if self.has_nvidia_smi {
                out.extend(self.sample_nvidia_smi());
            }

            if let Some(pdh) = &mut self.pdh {
                let rc = unsafe { (pdh.collect_fn)(pdh.query) };
                if rc == 0 {
                    let (zones, gpu_temp) =
                        parse_pdh_thermal_zones(&pdh.read_array(pdh.thermal_counter));
                    self.last_thermal_zones = zones;

                    if !pdh.primed {
                        pdh.primed = true;
                    } else {
                        let eng_samples = pdh.read_array(pdh.engine_counter);
                        let usage_map = aggregate_pdh_gpu_engine(&eng_samples);
                        let ded_map =
                            aggregate_pdh_adapter_memory(&pdh.read_array(pdh.dedicated_counter));
                        let shared_map =
                            aggregate_pdh_adapter_memory(&pdh.read_array(pdh.shared_counter));
                        self.last_engine_samples = eng_samples;

                        for a in &self.adapters {
                            let (total_mb, used_mb) = combine_win_gpu_memory(
                                a.dedicated_total_mb,
                                a.shared_total_mb,
                                ded_map.get(&a.luid).copied().unwrap_or(0.0),
                                shared_map.get(&a.luid).copied().unwrap_or(0.0),
                            );
                            out.push(HostGPUMetric {
                                id: a.id.clone(),
                                name: a.name.clone(),
                                usage_pct: usage_map
                                    .get(&a.luid)
                                    .copied()
                                    .map(clamp_pct)
                                    .unwrap_or(0.0),
                                mem_used_mb: used_mb,
                                mem_total_mb: total_mb,
                                temp_c: gpu_temp,
                                ..Default::default()
                            });
                        }
                    }
                }
            }
            out
        }

        pub fn collect_process_gpu(&mut self) -> HashMap<i32, f64> {
            let mut out = HashMap::new();
            if let Some(nvml) = &mut self.nvml {
                for (pid, pct) in nvml.collect_process_gpu() {
                    out.entry(pid)
                        .and_modify(|v| {
                            if pct > *v {
                                *v = pct;
                            }
                        })
                        .or_insert(pct);
                }
            }
            for (pid, pct) in aggregate_pdh_process_gpu(&self.last_engine_samples) {
                out.entry(pid)
                    .and_modify(|v| {
                        if pct > *v {
                            *v = pct;
                        }
                    })
                    .or_insert(pct);
            }
            out
        }

        pub fn thermal_zones(&self) -> BTreeMap<String, f64> {
            self.last_thermal_zones.clone()
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_pdh_engine_memory_process_and_thermals() {
        assert_eq!(
            parse_pdh_luid("pid_4212_luid_0x00000000_0x00010A2B_phys_0_eng_0_engtype_3D"),
            Some("luid_0x00000000_0x00010a2b".to_string())
        );
        let samples = vec![
            PdhCounterSample {
                instance: "pid_100_luid_0x00000000_0x00010A2B_phys_0_eng_0_engtype_3D".to_string(),
                value: 25.0,
            },
            PdhCounterSample {
                instance: "pid_200_luid_0x00000000_0x00010A2B_phys_0_eng_0_engtype_3D".to_string(),
                value: 15.5,
            },
        ];
        let usage = aggregate_pdh_gpu_engine(&samples);
        assert_eq!(usage.get("luid_0x00000000_0x00010a2b"), Some(&40.5));
        let proc_gpu = aggregate_pdh_process_gpu(&samples);
        assert_eq!(proc_gpu.get(&100), Some(&25.0));
        let mem = aggregate_pdh_adapter_memory(&[PdhCounterSample {
            instance: "luid_0x00000000_0x00010A2B_phys_0".to_string(),
            value: 2_147_483_648.0,
        }]);
        assert_eq!(mem.get("luid_0x00000000_0x00010a2b"), Some(&2048.0));

        assert_eq!(
            combine_win_gpu_memory(128.0, 8192.0, 64.0, 1024.0),
            (8320.0, 1088.0)
        );
        let (zones, gpu_t) = parse_pdh_thermal_zones(&[
            PdhCounterSample {
                instance: r"\_TZ.THRM".to_string(),
                value: 3152.0,
            },
            PdhCounterSample {
                instance: r"\_TZ.GFX0".to_string(),
                value: 3281.5,
            },
        ]);
        assert_eq!(zones.get(r"\_TZ.THRM"), Some(&42.05));
        assert_eq!(gpu_t, 55.0);
    }

    #[test]
    fn parses_drm_fdinfo_and_nvidia_smi() {
        let fdinfo = "drm-pdev: 0000:03:00.0\ndrm-client-id: 7\ndrm-engine-gfx: 500000000 ns\n";
        let rec = parse_drm_fdinfo(fdinfo).unwrap();
        assert_eq!(rec.pdev, "0000:03:00.0");
        assert_eq!(rec.engines["gfx"].ns, 500_000_000);

        let smi = parse_nvidia_smi_csv("0, NVIDIA GeForce RTX 4090, 42, 6144, 24564, 58, 210.5\n");
        assert_eq!(smi.len(), 1);
        assert_eq!(smi[0].usage_pct, 42.0);
        assert_eq!(smi[0].temp_c, 58.0);
    }

    #[test]
    fn parses_ioaccelerator_gpus_and_creator_pid() {
        let sample = r#"
+-o AGXAcceleratorG15S  <class AGXAcceleratorG15S, id 0x100000412>
  {
    "model" = "Apple M3 Pro"
    "gpu-core-count" = 18
    "PerformanceStatistics" = {"Alloc system memory"=2147483648,"Device Utilization %"=37,"In use system memory"=1073741824,"Renderer Utilization %"=35,"Tiler Utilization %"=12}
  }
"#;
        let gpus = parse_ioaccelerator_gpus(sample);
        assert_eq!(gpus.len(), 1);
        assert_eq!(gpus[0].name, "Apple M3 Pro");
        assert_eq!(gpus[0].usage_pct, 37.0);
        assert_eq!(gpus[0].renderer_pct, 35.0);
        assert_eq!(gpus[0].cores, 18);
        assert_eq!(gpus[0].mem_used_mb, 1024.0);
        assert_eq!(
            parse_iouserclient_creator_pid("pid 1234, WindowServer"),
            Some(1234)
        );
    }

    #[test]
    fn local_gpu_collector_smoke() {
        let mut c = GpuCollector::new();
        let _info = c.info();
        let metrics = c.collect();
        for g in &metrics {
            assert!(!g.id.is_empty());
            assert!(!g.name.is_empty());
            assert!((0.0..=100.0).contains(&g.usage_pct));
        }
    }
}
