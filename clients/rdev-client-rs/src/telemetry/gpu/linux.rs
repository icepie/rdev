use super::parsers::{parse_drm_fdinfo, parse_nvidia_smi_csv, DrmFdinfoRecord};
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
            let count_fn: unsafe extern "C" fn(*mut c_uint) -> c_int = std::mem::transmute(count_p);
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
            let name_fn: Option<unsafe extern "C" fn(*mut c_void, *mut c_char, c_uint) -> c_int> =
                if name_p.is_null() {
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
                                (eng.cycles - prev.cycles) as f64 / (eng.total - prev.total) as f64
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
