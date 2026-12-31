use super::parsers::{
    aggregate_pdh_adapter_memory, aggregate_pdh_gpu_engine, aggregate_pdh_process_gpu,
    combine_win_gpu_memory, parse_nvidia_smi_csv, parse_pdh_thermal_zones, PdhCounterSample,
};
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
            let name_fn: Option<unsafe extern "C" fn(*mut c_void, *mut c_char, c_uint) -> c_int> =
                lib.get(b"nvmlDeviceGetName\0").ok().map(|s| *s);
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
            let add_counter = |path: &str| -> *mut c_void {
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
                let name = String::from_utf16_lossy(std::slice::from_raw_parts(it.sz_name, len));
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
                                m.mem_total_mb = two_decimals(mem.total as f64 / (1024.0 * 1024.0));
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
