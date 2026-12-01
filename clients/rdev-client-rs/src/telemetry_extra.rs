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
mod linux {
    use super::*;
    use std::collections::HashMap;
    use std::path::Path;
    use std::sync::OnceLock;

    fn read_u64(path: &Path) -> Option<u64> {
        std::fs::read_to_string(path).ok()?.trim().parse().ok()
    }

    fn read_str(path: &Path) -> String {
        std::fs::read_to_string(path)
            .map(|s| s.trim().to_string())
            .unwrap_or_default()
    }

    fn mains_online() -> bool {
        let Ok(entries) = std::fs::read_dir("/sys/class/power_supply") else {
            return false;
        };
        for entry in entries.flatten() {
            let base = entry.path();
            if read_str(&base.join("type")).eq_ignore_ascii_case("Mains")
                && read_str(&base.join("online")) == "1"
            {
                return true;
            }
        }
        false
    }

    pub fn collect_battery() -> Option<HostBattery> {
        let entries = std::fs::read_dir("/sys/class/power_supply").ok()?;
        let on_ac = mains_online();
        let mut sum_pct = 0.0;
        let mut count = 0usize;
        let mut primary: Option<HostBattery> = None;

        for entry in entries.flatten() {
            let base = entry.path();
            if read_str(&base.join("type")) != "Battery" {
                continue;
            }
            if read_str(&base.join("scope")) == "Device" {
                continue;
            }
            let Some(cap) = read_u64(&base.join("capacity")) else {
                continue;
            };
            let pct = (cap as f64).clamp(0.0, 100.0);
            sum_pct += pct;
            count += 1;
            if primary.is_some() {
                continue;
            }

            let status = read_str(&base.join("status")).to_ascii_lowercase();
            let (state, charging, full) = match status.as_str() {
                "charging" => ("charging", true, false),
                "discharging" => ("discharging", false, false),
                "full" => ("full", false, true),
                "not charging" => ("idle", false, false),
                _ => ("unknown", false, false),
            };

            let cycles = read_u64(&base.join("cycle_count")).unwrap_or(0) as i32;
            let voltage_v = read_u64(&base.join("voltage_now")).unwrap_or(0) as f64 / 1e6;

            let energy_full = read_u64(&base.join("energy_full")).unwrap_or(0);
            let (full_mah, design_mah, cur_mah) = if energy_full > 0 && voltage_v > 0.0 {
                let design = read_u64(&base.join("energy_full_design")).unwrap_or(0) as f64;
                let now = read_u64(&base.join("energy_now")).unwrap_or(0) as f64;
                (
                    energy_full as f64 / voltage_v / 1000.0,
                    design / voltage_v / 1000.0,
                    now / voltage_v / 1000.0,
                )
            } else {
                (
                    read_u64(&base.join("charge_full")).unwrap_or(0) as f64 / 1000.0,
                    read_u64(&base.join("charge_full_design")).unwrap_or(0) as f64 / 1000.0,
                    read_u64(&base.join("charge_now")).unwrap_or(0) as f64 / 1000.0,
                )
            };

            let mut health_pct = 0.0;
            let mut condition = "Normal".to_string();
            if design_mah > 0.0 && full_mah > 0.0 {
                health_pct = two_decimals((full_mah / design_mah * 100.0).min(100.0));
                if health_pct < 80.0 {
                    condition = "Service Recommended".to_string();
                }
            }

            let mut power_w = if let Some(p_uw) = read_u64(&base.join("power_now")) {
                if p_uw > 0 {
                    p_uw as f64 / 1e6
                } else {
                    0.0
                }
            } else if let Some(cur_ua) = read_u64(&base.join("current_now")) {
                if cur_ua > 0 && voltage_v > 0.0 {
                    (cur_ua as f64 / 1e6) * voltage_v
                } else {
                    0.0
                }
            } else {
                0.0
            };
            if power_w > 0.0 && !charging {
                power_w = -power_w;
            }

            let mut time_to_empty_sec = 0i64;
            if power_w < 0.0 && cur_mah > 0.0 && voltage_v > 0.0 {
                let hours = (cur_mah / 1000.0) * voltage_v / (-power_w);
                if hours > 0.0 && hours < 240.0 {
                    time_to_empty_sec = (hours * 3600.0).round() as i64;
                }
            }

            primary = Some(HostBattery {
                percent: pct,
                state: state.to_string(),
                on_ac: on_ac || charging || full,
                charging,
                full,
                cycles,
                health_pct,
                condition,
                voltage_v: two_decimals(voltage_v),
                power_w: two_decimals(power_w),
                time_to_empty_sec,
                ..Default::default()
            });
        }

        let mut bat = primary?;
        if count > 0 {
            bat.percent = two_decimals(sum_pct / count as f64);
        }
        Some(bat)
    }

    pub fn sample_rapl_power(prev: &mut Option<(u64, Instant)>) -> f64 {
        let energy = match read_u64(Path::new("/sys/class/powercap/intel-rapl:0/energy_uj")) {
            Some(v) => v,
            None => return 0.0,
        };
        let max_range = read_u64(Path::new(
            "/sys/class/powercap/intel-rapl:0/max_energy_range_uj",
        ))
        .unwrap_or(0);
        let now = Instant::now();
        let watts = if let Some((prev_e, prev_at)) = *prev {
            let dt = now.duration_since(prev_at).as_secs_f64();
            if dt >= 0.05 {
                let delta = if energy >= prev_e {
                    energy - prev_e
                } else if max_range > prev_e {
                    (max_range - prev_e) + energy
                } else {
                    0
                };
                let w = delta as f64 / dt / 1e6;
                if w > 0.0 && w < 2000.0 {
                    two_decimals(w)
                } else {
                    0.0
                }
            } else {
                0.0
            }
        } else {
            0.0
        };
        *prev = Some((energy, now));
        watts
    }

    pub fn collect_memory_extra(mem_total: u64, mem_used: u64) -> MemoryExtra {
        let mut extra = MemoryExtra::default();
        let mut kv: HashMap<String, u64> = HashMap::new();
        if let Ok(content) = std::fs::read_to_string("/proc/meminfo") {
            for line in content.lines() {
                let Some((k, rest)) = line.split_once(':') else {
                    continue;
                };
                let mut it = rest.split_whitespace();
                let Some(val_s) = it.next() else {
                    continue;
                };
                let Ok(mut val) = val_s.parse::<u64>() else {
                    continue;
                };
                if it.next().is_some_and(|u| u.eq_ignore_ascii_case("kB")) {
                    val = val.saturating_mul(1024);
                }
                kv.insert(k.trim().to_string(), val);
            }
        }

        let total = kv.get("MemTotal").copied().unwrap_or(mem_total);
        let used = if let Some(&avail) = kv.get("MemAvailable") {
            if total > 0 {
                let u = total.saturating_sub(avail.min(total));
                extra.mem_used_override = Some(u);
                u
            } else {
                mem_used
            }
        } else {
            mem_used
        };

        if !kv.is_empty() {
            let buffers = kv.get("Buffers").copied().unwrap_or(0);
            let cached_raw = kv.get("Cached").copied().unwrap_or(0);
            let sreclaim = kv.get("SReclaimable").copied().unwrap_or(0);
            let shmem = kv.get("Shmem").copied().unwrap_or(0);
            let mut cached = buffers.saturating_add(cached_raw).saturating_add(sreclaim);
            cached = cached.saturating_sub(shmem.min(cached));
            if total > 0 {
                cached = cached.min(total);
            }
            extra.mem_buff_cache = Some(cached);

            let wired = kv
                .get("Unevictable")
                .copied()
                .unwrap_or(0)
                .saturating_add(kv.get("KernelStack").copied().unwrap_or(0))
                .saturating_add(kv.get("PageTables").copied().unwrap_or(0))
                .saturating_add(kv.get("SUnreclaim").copied().unwrap_or(0));
            extra.mem_wired = if used > 0 { wired.min(used) } else { wired };
            extra.mem_compressed = kv.get("Zswap").copied().unwrap_or(0);
        }

        let pressure = std::fs::read_to_string("/proc/pressure/memory")
            .ok()
            .and_then(|s| parse_linux_memory_psi(&s))
            .unwrap_or_else(|| {
                if total > 0 {
                    clamp_pct(used as f64 / total as f64 * 100.0)
                } else {
                    0.0
                }
            });
        extra.mem_pressure = two_decimals(pressure);
        extra.mem_pressure_level = if pressure >= 40.0 {
            2
        } else if pressure >= 10.0 {
            1
        } else {
            0
        };
        extra
    }

    pub fn read_disk_counters() -> Option<(u64, u64, u64, u64)> {
        let text = std::fs::read_to_string("/proc/diskstats").ok()?;
        let mut r_bytes = 0u64;
        let mut w_bytes = 0u64;
        let mut r_ops = 0u64;
        let mut w_ops = 0u64;
        for line in text.lines() {
            let cols: Vec<&str> = line.split_whitespace().collect();
            if cols.len() < 10 {
                continue;
            }
            let dev = cols[2];
            if dev.starts_with("loop") || dev.starts_with("ram") || dev.starts_with("zram") {
                continue;
            }
            // Only count whole-disk entries present in /sys/block/<dev> (Pulse §3.3).
            if !Path::new("/sys/block").join(dev).exists() {
                continue;
            }
            if let Ok(reads) = cols[3].parse::<u64>() {
                r_ops = r_ops.saturating_add(reads);
            }
            if let Ok(sec_r) = cols[5].parse::<u64>() {
                r_bytes = r_bytes.saturating_add(sec_r.saturating_mul(512));
            }
            if let Ok(writes) = cols[7].parse::<u64>() {
                w_ops = w_ops.saturating_add(writes);
            }
            if let Ok(sec_w) = cols[9].parse::<u64>() {
                w_bytes = w_bytes.saturating_add(sec_w.saturating_mul(512));
            }
        }
        Some((r_bytes, w_bytes, r_ops, w_ops))
    }

    fn passwd_map() -> &'static HashMap<u32, String> {
        static MAP: OnceLock<HashMap<u32, String>> = OnceLock::new();
        MAP.get_or_init(|| {
            let mut m = HashMap::new();
            if let Ok(text) = std::fs::read_to_string("/etc/passwd") {
                for line in text.lines() {
                    let parts: Vec<&str> = line.split(':').collect();
                    if parts.len() >= 3 {
                        if let Ok(uid) = parts[2].parse::<u32>() {
                            m.entry(uid).or_insert_with(|| parts[0].to_string());
                        }
                    }
                }
            }
            m
        })
    }

    pub fn lookup_process_user(pid: u32) -> String {
        let Ok(status) = std::fs::read_to_string(format!("/proc/{pid}/status")) else {
            return String::new();
        };
        for line in status.lines() {
            if let Some(rest) = line.strip_prefix("Uid:") {
                if let Some(uid_str) = rest.split_whitespace().next() {
                    if let Ok(uid) = uid_str.parse::<u32>() {
                        return passwd_map()
                            .get(&uid)
                            .cloned()
                            .unwrap_or_else(|| uid.to_string());
                    }
                }
                break;
            }
        }
        String::new()
    }
}

#[cfg(target_os = "macos")]
pub(crate) mod macos {
    use super::*;
    use std::ffi::{c_char, c_int, c_void, CString};
    use std::process::Command;
    use std::sync::OnceLock;

    const CF_STRING_ENCODING_UTF8: u32 = 0x0800_0100;
    const CF_NUMBER_SINT64_TYPE: isize = 4;
    const CF_NUMBER_FLOAT64_TYPE: isize = 6;
    const HOST_VM_INFO64: i32 = 4;
    const HOST_VM_INFO64_COUNT: u32 = 38;

    #[repr(C)]
    struct VmStatistics64 {
        free_count: u32,
        active_count: u32,
        inactive_count: u32,
        wire_count: u32,
        zero_fill_count: u64,
        reactivations: u64,
        pageins: u64,
        pageouts: u64,
        faults: u64,
        cow_faults: u64,
        lookups: u64,
        hits: u64,
        purges: u64,
        purgeable_count: u32,
        speculative_count: u32,
        decompressions: u64,
        compressions: u64,
        swapins: u64,
        swapouts: u64,
        compressor_page_count: u32,
        throttled_count: u32,
        external_page_count: u32,
        internal_page_count: u32,
        total_uncompressed_in_comp: u64,
    }

    pub struct DarwinIOKit {
        cf_release: unsafe extern "C" fn(*const c_void),
        cf_get_type_id: unsafe extern "C" fn(*const c_void) -> usize,
        cf_dict_get_value: unsafe extern "C" fn(*const c_void, *const c_void) -> *const c_void,
        cf_string_create: unsafe extern "C" fn(*const c_void, *const c_char, u32) -> *const c_void,
        cf_string_get_cstring: unsafe extern "C" fn(*const c_void, *mut c_char, isize, u32) -> u8,
        cf_number_get_value: unsafe extern "C" fn(*const c_void, isize, *mut c_void) -> u8,
        cf_boolean_get_value: unsafe extern "C" fn(*const c_void) -> u8,
        dict_tid: usize,
        string_tid: usize,
        number_tid: usize,
        boolean_tid: usize,

        io_service_matching: unsafe extern "C" fn(*const c_char) -> *mut c_void,
        io_service_get_matching: unsafe extern "C" fn(u32, *mut c_void, *mut u32) -> i32,
        io_iterator_next: unsafe extern "C" fn(u32) -> u32,
        io_reg_create_props: unsafe extern "C" fn(u32, *mut *mut c_void, *const c_void, u32) -> i32,
        io_reg_child_iter: Option<unsafe extern "C" fn(u32, *const c_char, *mut u32) -> i32>,
        io_object_release: unsafe extern "C" fn(u32) -> i32,
    }

    unsafe impl Send for DarwinIOKit {}
    unsafe impl Sync for DarwinIOKit {}

    pub fn iokit() -> Option<&'static DarwinIOKit> {
        static API: OnceLock<Option<DarwinIOKit>> = OnceLock::new();
        API.get_or_init(DarwinIOKit::load).as_ref()
    }

    impl DarwinIOKit {
        #[allow(clippy::missing_transmute_annotations)]
        fn load() -> Option<Self> {
            unsafe {
                let cf_path = CString::new(
                    "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation",
                )
                .ok()?;
                let io_path =
                    CString::new("/System/Library/Frameworks/IOKit.framework/IOKit").ok()?;
                let cf = libc::dlopen(cf_path.as_ptr(), libc::RTLD_NOW | libc::RTLD_GLOBAL);
                let io = libc::dlopen(io_path.as_ptr(), libc::RTLD_NOW | libc::RTLD_GLOBAL);
                if cf.is_null() || io.is_null() {
                    return None;
                }
                macro_rules! sym {
                    ($lib:expr, $name:literal) => {{
                        let p = libc::dlsym($lib, concat!($name, "\0").as_ptr() as *const c_char);
                        if p.is_null() {
                            return None;
                        }
                        std::mem::transmute(p)
                    }};
                }
                let cf_dict_tid: unsafe extern "C" fn() -> usize =
                    sym!(cf, "CFDictionaryGetTypeID");
                let cf_str_tid: unsafe extern "C" fn() -> usize = sym!(cf, "CFStringGetTypeID");
                let cf_num_tid: unsafe extern "C" fn() -> usize = sym!(cf, "CFNumberGetTypeID");
                let cf_bool_tid: unsafe extern "C" fn() -> usize = sym!(cf, "CFBooleanGetTypeID");

                let child_ptr = libc::dlsym(
                    io,
                    b"IORegistryEntryGetChildIterator\0".as_ptr() as *const c_char,
                );
                let io_reg_child_iter = if child_ptr.is_null() {
                    None
                } else {
                    Some(std::mem::transmute(child_ptr))
                };

                Some(Self {
                    cf_release: sym!(cf, "CFRelease"),
                    cf_get_type_id: sym!(cf, "CFGetTypeID"),
                    cf_dict_get_value: sym!(cf, "CFDictionaryGetValue"),
                    cf_string_create: sym!(cf, "CFStringCreateWithCString"),
                    cf_string_get_cstring: sym!(cf, "CFStringGetCString"),
                    cf_number_get_value: sym!(cf, "CFNumberGetValue"),
                    cf_boolean_get_value: sym!(cf, "CFBooleanGetValue"),
                    dict_tid: cf_dict_tid(),
                    string_tid: cf_str_tid(),
                    number_tid: cf_num_tid(),
                    boolean_tid: cf_bool_tid(),
                    io_service_matching: sym!(io, "IOServiceMatching"),
                    io_service_get_matching: sym!(io, "IOServiceGetMatchingServices"),
                    io_iterator_next: sym!(io, "IOIteratorNext"),
                    io_reg_create_props: sym!(io, "IORegistryEntryCreateCFProperties"),
                    io_reg_child_iter,
                    io_object_release: sym!(io, "IOObjectRelease"),
                })
            }
        }

        pub fn iterate_services<F: FnMut(u32, *const c_void)>(&self, class_name: &str, mut f: F) {
            let Ok(cname) = CString::new(class_name) else {
                return;
            };
            unsafe {
                let matching = (self.io_service_matching)(cname.as_ptr());
                if matching.is_null() {
                    return;
                }
                let mut iter: u32 = 0;
                if (self.io_service_get_matching)(0, matching, &mut iter) != 0 || iter == 0 {
                    return;
                }
                loop {
                    let svc = (self.io_iterator_next)(iter);
                    if svc == 0 {
                        break;
                    }
                    let mut props: *mut c_void = std::ptr::null_mut();
                    if (self.io_reg_create_props)(svc, &mut props, std::ptr::null(), 0) == 0
                        && !props.is_null()
                    {
                        f(svc, props as *const c_void);
                        (self.cf_release)(props as *const c_void);
                    }
                    (self.io_object_release)(svc);
                }
                (self.io_object_release)(iter);
            }
        }

        pub fn iterate_children<F: FnMut(*const c_void)>(&self, parent: u32, mut f: F) {
            let Some(child_iter_fn) = self.io_reg_child_iter else {
                return;
            };
            unsafe {
                let mut iter: u32 = 0;
                if child_iter_fn(parent, b"IOService\0".as_ptr() as *const c_char, &mut iter) != 0
                    || iter == 0
                {
                    return;
                }
                loop {
                    let child = (self.io_iterator_next)(iter);
                    if child == 0 {
                        break;
                    }
                    let mut props: *mut c_void = std::ptr::null_mut();
                    if (self.io_reg_create_props)(child, &mut props, std::ptr::null(), 0) == 0
                        && !props.is_null()
                    {
                        f(props as *const c_void);
                        (self.cf_release)(props as *const c_void);
                    }
                    (self.io_object_release)(child);
                }
                (self.io_object_release)(iter);
            }
        }

        pub fn dict_val(&self, dict: *const c_void, key: &str) -> *const c_void {
            if dict.is_null() {
                return std::ptr::null();
            }
            let Ok(ckey) = CString::new(key) else {
                return std::ptr::null();
            };
            unsafe {
                if (self.cf_get_type_id)(dict) != self.dict_tid {
                    return std::ptr::null();
                }
                let cf_key = (self.cf_string_create)(
                    std::ptr::null(),
                    ckey.as_ptr(),
                    CF_STRING_ENCODING_UTF8,
                );
                if cf_key.is_null() {
                    return std::ptr::null();
                }
                let v = (self.cf_dict_get_value)(dict, cf_key);
                (self.cf_release)(cf_key);
                v
            }
        }

        pub fn dict_subdict(&self, dict: *const c_void, key: &str) -> *const c_void {
            let v = self.dict_val(dict, key);
            if v.is_null() {
                return std::ptr::null();
            }
            unsafe {
                if (self.cf_get_type_id)(v) == self.dict_tid {
                    v
                } else {
                    std::ptr::null()
                }
            }
        }

        pub fn dict_string(&self, dict: *const c_void, key: &str) -> Option<String> {
            let v = self.dict_val(dict, key);
            if v.is_null() {
                return None;
            }
            unsafe {
                if (self.cf_get_type_id)(v) != self.string_tid {
                    return None;
                }
                let mut buf = [0 as c_char; 512];
                if (self.cf_string_get_cstring)(
                    v,
                    buf.as_mut_ptr(),
                    buf.len() as isize,
                    CF_STRING_ENCODING_UTF8,
                ) == 0
                {
                    return None;
                }
                let bytes: Vec<u8> = buf
                    .iter()
                    .take_while(|&&b| b != 0)
                    .map(|&b| b as u8)
                    .collect();
                Some(String::from_utf8_lossy(&bytes).into_owned())
            }
        }

        pub fn dict_i64(&self, dict: *const c_void, key: &str) -> Option<i64> {
            let v = self.dict_val(dict, key);
            if v.is_null() {
                return None;
            }
            unsafe {
                if (self.cf_get_type_id)(v) != self.number_tid {
                    return None;
                }
                let mut out: i64 = 0;
                if (self.cf_number_get_value)(
                    v,
                    CF_NUMBER_SINT64_TYPE,
                    &mut out as *mut _ as *mut c_void,
                ) != 0
                {
                    return Some(out);
                }
                let mut out_f: f64 = 0.0;
                if (self.cf_number_get_value)(
                    v,
                    CF_NUMBER_FLOAT64_TYPE,
                    &mut out_f as *mut _ as *mut c_void,
                ) != 0
                {
                    return Some(out_f as i64);
                }
                None
            }
        }

        pub fn dict_f64(&self, dict: *const c_void, key: &str) -> Option<f64> {
            let v = self.dict_val(dict, key);
            if v.is_null() {
                return None;
            }
            unsafe {
                if (self.cf_get_type_id)(v) != self.number_tid {
                    return None;
                }
                let mut out: f64 = 0.0;
                if (self.cf_number_get_value)(
                    v,
                    CF_NUMBER_FLOAT64_TYPE,
                    &mut out as *mut _ as *mut c_void,
                ) != 0
                {
                    return Some(out);
                }
                let mut out_i: i64 = 0;
                if (self.cf_number_get_value)(
                    v,
                    CF_NUMBER_SINT64_TYPE,
                    &mut out_i as *mut _ as *mut c_void,
                ) != 0
                {
                    return Some(out_i as f64);
                }
                None
            }
        }

        pub fn dict_bool(&self, dict: *const c_void, key: &str) -> Option<bool> {
            let v = self.dict_val(dict, key);
            if v.is_null() {
                return None;
            }
            unsafe {
                let tid = (self.cf_get_type_id)(v);
                if tid == self.boolean_tid {
                    return Some((self.cf_boolean_get_value)(v) != 0);
                }
                if tid == self.number_tid {
                    return self.dict_i64(dict, key).map(|n| n != 0);
                }
                None
            }
        }
    }

    pub fn collect_battery_and_power() -> (Option<HostBattery>, f64) {
        if let Some(api) = iokit() {
            let mut bat: Option<HostBattery> = None;
            let mut sys_power_w = 0.0f64;
            api.iterate_services("AppleSmartBattery", |_, props| {
                if bat.is_some() {
                    return;
                }
                let (Some(cur), Some(max_cap)) = (
                    api.dict_f64(props, "CurrentCapacity"),
                    api.dict_f64(props, "MaxCapacity"),
                ) else {
                    return;
                };
                if max_cap <= 0.0 {
                    return;
                }
                let pct = clamp_pct(cur / max_cap * 100.0);
                let charging = api.dict_bool(props, "IsCharging").unwrap_or(false);
                let on_ac = api.dict_bool(props, "ExternalConnected").unwrap_or(false);
                let full = api.dict_bool(props, "FullyCharged").unwrap_or(false);
                let state = if charging {
                    "charging"
                } else if full || (on_ac && pct >= 99.0) {
                    "full"
                } else if on_ac {
                    "idle"
                } else {
                    "discharging"
                };

                let cycles = api.dict_i64(props, "CycleCount").unwrap_or(0) as i32;
                let design_cap = api
                    .dict_i64(props, "DesignCapacity")
                    .filter(|&v| v > 0)
                    .or_else(|| {
                        api.dict_i64(props, "NominalChargeCapacity")
                            .filter(|&v| v > 0)
                    })
                    .unwrap_or(0);
                let full_cap = api
                    .dict_i64(props, "AppleRawMaxCapacity")
                    .filter(|&v| v > 0)
                    .or_else(|| {
                        api.dict_i64(props, "NominalChargeCapacity")
                            .filter(|&v| v > 0)
                    })
                    .or_else(|| api.dict_i64(props, "FullChargeCapacity").filter(|&v| v > 0))
                    .unwrap_or(max_cap as i64);

                let mut health_pct = 0.0;
                let mut condition = "Normal".to_string();
                if design_cap > 0 && full_cap > 0 {
                    health_pct =
                        two_decimals((full_cap as f64 / design_cap as f64 * 100.0).min(100.0));
                    if health_pct < 80.0 {
                        condition = "Service Recommended".to_string();
                    }
                }

                let voltage_v =
                    two_decimals(api.dict_f64(props, "Voltage").unwrap_or(0.0) / 1000.0);
                let amperage_a =
                    two_decimals(api.dict_f64(props, "Amperage").unwrap_or(0.0) / 1000.0);
                let power_w = two_decimals(voltage_v * amperage_a);
                let temp_c = api
                    .dict_f64(props, "Temperature")
                    .filter(|&t| t > 0.0 && t < 20000.0)
                    .map(|t| two_decimals(t / 100.0))
                    .unwrap_or(0.0);

                let time_to_empty_sec = if !on_ac {
                    api.dict_i64(props, "AvgTimeToEmpty")
                        .filter(|&m| m > 0 && m < 65535)
                        .map(|m| m * 60)
                        .unwrap_or(0)
                } else {
                    0
                };
                let time_to_full_sec = if charging {
                    api.dict_i64(props, "AvgTimeToFull")
                        .filter(|&m| m > 0 && m < 65535)
                        .map(|m| m * 60)
                        .unwrap_or(0)
                } else {
                    0
                };

                let mut adapter_watts = 0i32;
                let mut adapter_name = String::new();
                let ad = api.dict_subdict(props, "AdapterDetails");
                if !ad.is_null() && on_ac {
                    if let Some(w) = api.dict_i64(ad, "Watts").filter(|&w| w > 0) {
                        adapter_watts = w as i32;
                    }
                    if let Some(n) = api.dict_string(ad, "Name") {
                        adapter_name = n.trim().to_string();
                    }
                }

                let pt = api.dict_subdict(props, "PowerTelemetryData");
                if !pt.is_null() {
                    if let Some(v) = api.dict_i64(pt, "SystemLoad").filter(|&v| v > 0) {
                        sys_power_w = two_decimals(v as f64 / 1000.0);
                    } else if let Some(v) = api.dict_i64(pt, "SystemPowerIn").filter(|&v| v > 0) {
                        sys_power_w = two_decimals(v as f64 / 1000.0);
                    }
                }

                bat = Some(HostBattery {
                    percent: two_decimals(pct),
                    state: state.to_string(),
                    on_ac,
                    charging,
                    full,
                    cycles,
                    health_pct,
                    condition,
                    temp_c,
                    voltage_v,
                    amperage_a,
                    power_w,
                    time_to_empty_sec,
                    time_to_full_sec,
                    adapter_watts,
                    adapter_name,
                });
            });
            if bat.is_some() || sys_power_w > 0.0 {
                return (bat, sys_power_w);
            }
        }

        // Bounded pmset fallback when IOKit symbols are unavailable.
        let Ok(out) = Command::new("/usr/bin/pmset").args(["-g", "batt"]).output() else {
            return (None, 0.0);
        };
        if !out.status.success() {
            return (None, 0.0);
        }
        let text = String::from_utf8_lossy(&out.stdout);
        for raw_line in text.lines() {
            let line = raw_line.trim();
            if !line.contains("InternalBattery") {
                continue;
            }
            if let Some(pct_idx) = line.find('%') {
                let prefix = &line[..pct_idx];
                let num_start = prefix
                    .rfind(|c: char| !c.is_ascii_digit())
                    .map(|i| i + 1)
                    .unwrap_or(0);
                if let Ok(v) = prefix[num_start..].parse::<f64>() {
                    let lower = line.to_ascii_lowercase();
                    let state = if lower.contains("discharging") {
                        "discharging"
                    } else if lower.contains("finishing charge") || lower.contains("; charging") {
                        "charging"
                    } else if lower.contains("charged") {
                        "full"
                    } else if lower.contains("ac attached") || lower.contains("not charging") {
                        "idle"
                    } else {
                        "unknown"
                    };
                    return (
                        Some(HostBattery {
                            percent: two_decimals(clamp_pct(v)),
                            state: state.to_string(),
                            charging: state == "charging",
                            full: state == "full",
                            on_ac: matches!(state, "charging" | "full" | "idle"),
                            ..Default::default()
                        }),
                        0.0,
                    );
                }
            }
        }
        (None, 0.0)
    }

    pub fn read_disk_counters() -> Option<(u64, u64, u64, u64)> {
        let api = iokit()?;
        let mut r_bytes = 0u64;
        let mut w_bytes = 0u64;
        let mut r_ops = 0u64;
        let mut w_ops = 0u64;
        let mut found = false;
        api.iterate_services("IOBlockStorageDriver", |_, props| {
            let stats = api.dict_subdict(props, "Statistics");
            if stats.is_null() {
                return;
            }
            found = true;
            if let Some(v) = api.dict_i64(stats, "Bytes (Read)").filter(|&v| v > 0) {
                r_bytes = r_bytes.saturating_add(v as u64);
            }
            if let Some(v) = api.dict_i64(stats, "Bytes (Write)").filter(|&v| v > 0) {
                w_bytes = w_bytes.saturating_add(v as u64);
            }
            if let Some(v) = api.dict_i64(stats, "Operations (Read)").filter(|&v| v > 0) {
                r_ops = r_ops.saturating_add(v as u64);
            }
            if let Some(v) = api.dict_i64(stats, "Operations (Write)").filter(|&v| v > 0) {
                w_ops = w_ops.saturating_add(v as u64);
            }
        });
        if found {
            Some((r_bytes, w_bytes, r_ops, w_ops))
        } else {
            None
        }
    }

    fn sysctl_u32(name: &str) -> Option<u32> {
        let cname = CString::new(name).ok()?;
        let mut val: u32 = 0;
        let mut size = std::mem::size_of::<u32>();
        let rc = unsafe {
            libc::sysctlbyname(
                cname.as_ptr(),
                &mut val as *mut _ as *mut c_void,
                &mut size,
                std::ptr::null_mut(),
                0,
            )
        };
        if rc == 0 {
            Some(val)
        } else {
            None
        }
    }

    pub fn collect_memory_extra(mem_total: u64) -> MemoryExtra {
        let mut extra = MemoryExtra::default();
        if let Some(level) = sysctl_u32("kern.memorystatus_level") {
            if level <= 100 {
                extra.mem_pressure = two_decimals(clamp_pct(100.0 - level as f64));
            }
        }
        if let Some(raw) = sysctl_u32("kern.memorystatus_vm_pressure_level") {
            extra.mem_pressure_level = if raw >= 4 {
                2
            } else if raw >= 2 {
                1
            } else {
                0
            };
        }

        // host_statistics64(HOST_VM_INFO64) via libSystem (0 subprocesses, Pulse §4.2).
        unsafe {
            extern "C" {
                fn mach_host_self() -> u32;
                fn host_statistics64(
                    host: u32,
                    flavor: c_int,
                    info: *mut c_void,
                    count: *mut u32,
                ) -> c_int;
            }
            let page_size = sysctl_u32("hw.pagesize").unwrap_or(4096) as u64;
            let mut vm: VmStatistics64 = std::mem::zeroed();
            let mut count = HOST_VM_INFO64_COUNT;
            if host_statistics64(
                mach_host_self(),
                HOST_VM_INFO64,
                &mut vm as *mut _ as *mut c_void,
                &mut count,
            ) == 0
            {
                let internal = vm.internal_page_count as u64;
                let purgeable = vm.purgeable_count as u64;
                let app = internal.saturating_sub(purgeable.min(internal)) * page_size;
                let wired = vm.wire_count as u64 * page_size;
                let compressed = vm.compressor_page_count as u64 * page_size;
                let cached = (vm.external_page_count as u64 + purgeable) * page_size;
                extra.mem_wired = wired;
                extra.mem_compressed = compressed;
                extra.mem_buff_cache = Some(cached);
                if mem_total > 0 {
                    extra.mem_used_override = Some((app + wired + compressed).min(mem_total));
                }
            }
        }
        extra
    }
}

#[cfg(windows)]
mod windows {
    use super::*;
    use libloading::Library;
    use std::ffi::c_void;
    use std::sync::atomic::{AtomicU64, Ordering};

    const IOCTL_DISK_PERFORMANCE: u32 = 0x0007_0020;
    const GENERIC_READ: u32 = 0x8000_0000;
    const FILE_SHARE_READ: u32 = 0x0000_0001;
    const FILE_SHARE_WRITE: u32 = 0x0000_0002;
    const OPEN_EXISTING: u32 = 3;
    const INVALID_HANDLE_VALUE: *mut c_void = (-1isize) as *mut c_void;

    static MEM_COMPRESSION_BYTES: AtomicU64 = AtomicU64::new(0);

    pub fn record_process_memory_hint(name: &str, rss: u64) {
        if name.trim().eq_ignore_ascii_case("Memory Compression") && rss > 0 {
            MEM_COMPRESSION_BYTES.store(rss, Ordering::Relaxed);
        }
    }

    #[repr(C)]
    struct SystemPowerStatus {
        ac_line_status: u8,
        battery_flag: u8,
        battery_life_percent: u8,
        system_status_flag: u8,
        battery_life_time: u32,
        battery_full_life_time: u32,
    }

    #[repr(C)]
    struct MemoryStatusEx {
        dw_length: u32,
        dw_memory_load: u32,
        ull_total_phys: u64,
        ull_avail_phys: u64,
        ull_total_page_file: u64,
        ull_avail_page_file: u64,
        ull_total_virtual: u64,
        ull_avail_virtual: u64,
        ull_avail_extended_virtual: u64,
    }

    #[repr(C)]
    struct PerformanceInformation {
        cb: u32,
        commit_total: usize,
        commit_limit: usize,
        commit_peak: usize,
        physical_total: usize,
        physical_available: usize,
        system_cache: usize,
        kernel_total: usize,
        kernel_paged: usize,
        kernel_nonpaged: usize,
        page_size: usize,
        handle_count: u32,
        process_count: u32,
        thread_count: u32,
    }

    // DISK_PERFORMANCE (88 bytes, Pulse §5.3).
    #[repr(C)]
    struct DiskPerformance {
        bytes_read: i64,
        bytes_written: i64,
        read_time: i64,
        write_time: i64,
        idle_time: i64,
        read_count: u32,
        write_count: u32,
        queue_depth: u32,
        split_count: u32,
        query_time: i64,
        storage_device_number: u32,
        storage_manager_name: [u16; 8],
    }

    pub fn collect_battery() -> Option<HostBattery> {
        unsafe {
            let k32 = Library::new("kernel32.dll").ok()?;
            let func = k32
                .get::<unsafe extern "system" fn(*mut SystemPowerStatus) -> i32>(
                    b"GetSystemPowerStatus\0",
                )
                .ok()?;
            let mut st: SystemPowerStatus = std::mem::zeroed();
            if func(&mut st) == 0 {
                return None;
            }
            if st.battery_flag == 0x80
                || st.battery_flag == 0xff
                || (st.battery_flag & 128) != 0
                || st.battery_life_percent > 100
            {
                return None;
            }
            let pct = st.battery_life_percent as f64;
            let on_ac = st.ac_line_status == 1;
            let charging = (st.battery_flag & 8) != 0;
            let full = on_ac && pct >= 100.0;
            let state = if charging {
                "charging"
            } else if full || (on_ac && pct >= 99.0) {
                "full"
            } else if on_ac {
                "idle"
            } else if st.ac_line_status == 0 {
                "discharging"
            } else {
                "unknown"
            };
            let time_to_empty_sec = if !on_ac && st.battery_life_time != 0xffff_ffff {
                st.battery_life_time as i64
            } else {
                0
            };
            Some(HostBattery {
                percent: two_decimals(pct),
                state: state.to_string(),
                on_ac,
                charging,
                full,
                condition: "Normal".to_string(),
                time_to_empty_sec,
                ..Default::default()
            })
        }
    }

    pub fn collect_memory_extra(mem_total: u64, mem_used: u64) -> MemoryExtra {
        let mut extra = MemoryExtra::default();
        unsafe {
            if let Ok(k32) = Library::new("kernel32.dll") {
                if let Ok(gms) = k32.get::<unsafe extern "system" fn(*mut MemoryStatusEx) -> i32>(
                    b"GlobalMemoryStatusEx\0",
                ) {
                    let mut st: MemoryStatusEx = std::mem::zeroed();
                    st.dw_length = std::mem::size_of::<MemoryStatusEx>() as u32;
                    if gms(&mut st) != 0 {
                        let load = clamp_pct(st.dw_memory_load as f64);
                        extra.mem_pressure = two_decimals(load);
                        extra.mem_pressure_level = if load >= 95.0 {
                            2
                        } else if load >= 85.0 {
                            1
                        } else {
                            0
                        };
                    }
                }

                let mut perf: PerformanceInformation = std::mem::zeroed();
                perf.cb = std::mem::size_of::<PerformanceInformation>() as u32;
                let mut got_perf = false;
                if let Ok(fn_k32) = k32
                    .get::<unsafe extern "system" fn(*mut PerformanceInformation, u32) -> i32>(
                        b"K32GetPerformanceInfo\0",
                    )
                {
                    got_perf = fn_k32(&mut perf, perf.cb) != 0;
                }
                if !got_perf {
                    if let Ok(psapi) = Library::new("psapi.dll") {
                        if let Ok(fn_ps) = psapi.get::<unsafe extern "system" fn(
                            *mut PerformanceInformation,
                            u32,
                        )
                            -> i32>(
                            b"GetPerformanceInfo\0"
                        ) {
                            got_perf = fn_ps(&mut perf, perf.cb) != 0;
                        }
                    }
                }
                if got_perf && perf.page_size > 0 {
                    let ps = perf.page_size as u64;
                    let cached = (perf.system_cache as u64).saturating_mul(ps);
                    extra.mem_buff_cache = Some(if mem_total > 0 {
                        cached.min(mem_total)
                    } else {
                        cached
                    });
                    let wired = (perf.kernel_nonpaged as u64).saturating_mul(ps);
                    extra.mem_wired = if mem_used > 0 {
                        wired.min(mem_used)
                    } else {
                        wired
                    };
                }
            }
        }
        let comp = MEM_COMPRESSION_BYTES.load(Ordering::Relaxed);
        if comp > 0 && mem_used > extra.mem_wired {
            extra.mem_compressed = comp.min(mem_used - extra.mem_wired);
        }
        extra
    }

    pub fn read_disk_counters() -> Option<(u64, u64, u64, u64)> {
        unsafe {
            let k32 = Library::new("kernel32.dll").ok()?;
            let create_file = k32
                .get::<unsafe extern "system" fn(
                    *const u16,
                    u32,
                    u32,
                    *mut c_void,
                    u32,
                    u32,
                    *mut c_void,
                ) -> *mut c_void>(b"CreateFileW\0")
                .ok()?;
            let dev_io = k32
                .get::<unsafe extern "system" fn(
                    *mut c_void,
                    u32,
                    *mut c_void,
                    u32,
                    *mut c_void,
                    u32,
                    *mut u32,
                    *mut c_void,
                ) -> i32>(b"DeviceIoControl\0")
                .ok()?;
            let close_handle = k32
                .get::<unsafe extern "system" fn(*mut c_void) -> i32>(b"CloseHandle\0")
                .ok()?;

            let mut r_bytes = 0u64;
            let mut w_bytes = 0u64;
            let mut r_ops = 0u64;
            let mut w_ops = 0u64;
            let mut found = false;

            for n in 0..16u32 {
                let path = format!("\\\\.\\PhysicalDrive{n}");
                let wide: Vec<u16> = path.encode_utf16().chain(std::iter::once(0)).collect();
                let h = create_file(
                    wide.as_ptr(),
                    GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                    std::ptr::null_mut(),
                    OPEN_EXISTING,
                    0,
                    std::ptr::null_mut(),
                );
                if h.is_null() || h == INVALID_HANDLE_VALUE {
                    continue;
                }
                let mut perf: DiskPerformance = std::mem::zeroed();
                let mut ret: u32 = 0;
                if dev_io(
                    h,
                    IOCTL_DISK_PERFORMANCE,
                    std::ptr::null_mut(),
                    0,
                    &mut perf as *mut _ as *mut c_void,
                    std::mem::size_of::<DiskPerformance>() as u32,
                    &mut ret,
                    std::ptr::null_mut(),
                ) != 0
                {
                    found = true;
                    if perf.bytes_read > 0 {
                        r_bytes = r_bytes.saturating_add(perf.bytes_read as u64);
                    }
                    if perf.bytes_written > 0 {
                        w_bytes = w_bytes.saturating_add(perf.bytes_written as u64);
                    }
                    r_ops = r_ops.saturating_add(perf.read_count as u64);
                    w_ops = w_ops.saturating_add(perf.write_count as u64);
                }
                close_handle(h);
            }
            if found {
                Some((r_bytes, w_bytes, r_ops, w_ops))
            } else {
                None
            }
        }
    }
}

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
