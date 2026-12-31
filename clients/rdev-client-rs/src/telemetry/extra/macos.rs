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
            let cf_path =
                CString::new("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
                    .ok()?;
            let io_path = CString::new("/System/Library/Frameworks/IOKit.framework/IOKit").ok()?;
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
            let cf_dict_tid: unsafe extern "C" fn() -> usize = sym!(cf, "CFDictionaryGetTypeID");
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
            let cf_key =
                (self.cf_string_create)(std::ptr::null(), ckey.as_ptr(), CF_STRING_ENCODING_UTF8);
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
                health_pct = two_decimals((full_cap as f64 / design_cap as f64 * 100.0).min(100.0));
                if health_pct < 80.0 {
                    condition = "Service Recommended".to_string();
                }
            }

            let voltage_v = two_decimals(api.dict_f64(props, "Voltage").unwrap_or(0.0) / 1000.0);
            let amperage_a = two_decimals(api.dict_f64(props, "Amperage").unwrap_or(0.0) / 1000.0);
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
