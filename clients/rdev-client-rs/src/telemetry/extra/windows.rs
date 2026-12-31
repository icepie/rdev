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
                    if let Ok(fn_ps) = psapi
                        .get::<unsafe extern "system" fn(*mut PerformanceInformation, u32) -> i32>(
                            b"GetPerformanceInfo\0",
                        )
                    {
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
