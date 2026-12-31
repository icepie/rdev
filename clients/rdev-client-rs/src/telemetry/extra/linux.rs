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
