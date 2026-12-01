use std::collections::{BTreeMap, HashMap, HashSet};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use serde::{Deserialize, Serialize};
use sysinfo::{
    Components, Disks, Networks, Pid, ProcessRefreshKind, ProcessesToUpdate, System, UpdateKind,
};
use tokio::sync::mpsc;
use tokio::task::JoinHandle;

use crate::protocol::{Message, MessageType};
use crate::session::OutboundEvent;
use crate::telemetry_extra::{
    collect_battery_and_power, collect_memory_extra, lookup_process_user,
    record_process_memory_hint, DiskIoTracker, HostBattery, SystemPowerTracker,
};
use crate::telemetry_gpu::{GpuCollector, HostGPUInfo, HostGPUMetric};
use crate::telemetry_icons::resolve_process_icon;
use crate::telemetry_proc_detail::{
    classify_process_app, collect_process_extras, normalize_process_status, process_icon_key,
    HostProcessConnection,
};

const IDLE_INTERVAL_MS: u64 = 15_000;
const MIN_LIVE_INTERVAL_MS: u64 = 1_000;
const MAX_LIVE_INTERVAL_MS: u64 = 60_000;

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct HostProfile {
    #[serde(skip_serializing_if = "String::is_empty")]
    pub collected_at: String,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub hostname: String,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub client_flavor: String,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub os: String,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub os_name: String,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub os_id: String,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub kernel: String,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub arch: String,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub cpu_model: String,
    #[serde(skip_serializing_if = "is_zero_usize")]
    pub cpu_cores: usize,
    #[serde(skip_serializing_if = "is_zero_usize")]
    pub cpu_threads: usize,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub memory_total: u64,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub swap_total: u64,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub boot_time: u64,
    #[serde(skip_serializing_if = "Vec::is_empty")]
    pub local_ips: Vec<String>,
    #[serde(skip_serializing_if = "Vec::is_empty")]
    pub gpus: Vec<HostGPUInfo>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct HostDiskMetric {
    pub mountpoint: String,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub device: String,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub fs_type: String,
    pub total: u64,
    pub used: u64,
    pub pct: f64,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct HostNetMetric {
    pub name: String,
    #[serde(skip_serializing_if = "Vec::is_empty")]
    pub addrs: Vec<String>,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub rx_bps: u64,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub tx_bps: u64,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub total_rx: u64,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub total_tx: u64,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct HostMetrics {
    pub ts: i64,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub uptime_sec: u64,
    pub cpu: f64,
    #[serde(skip_serializing_if = "Vec::is_empty")]
    pub cpu_per_core: Vec<u8>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub load_avg: Option<[f64; 3]>,
    #[serde(skip_serializing_if = "std::ops::Not::not")]
    pub has_load_avg: bool,
    pub mem_total: u64,
    pub mem_used: u64,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub mem_buff_cache: u64,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub mem_wired: u64,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub mem_compressed: u64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub mem_pressure: f64,
    #[serde(skip_serializing_if = "is_zero_i32")]
    pub mem_pressure_level: i32,
    pub mem_pct: f64,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub swap_total: u64,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub swap_used: u64,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub disk_total: u64,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub disk_used: u64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub disk_pct: f64,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub disk_read_bps: u64,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub disk_write_bps: u64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub disk_read_ops: f64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub disk_write_ops: f64,
    #[serde(skip_serializing_if = "Vec::is_empty")]
    pub disks: Vec<HostDiskMetric>,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub net_rx_bps: u64,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub net_tx_bps: u64,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub net_rx_total: u64,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub net_tx_total: u64,
    #[serde(skip_serializing_if = "Vec::is_empty")]
    pub net_ifaces: Vec<HostNetMetric>,
    #[serde(skip_serializing_if = "BTreeMap::is_empty")]
    pub temperatures: BTreeMap<String, f64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub battery_pct: Option<f64>,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub battery_state: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub battery: Option<HostBattery>,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub power_w: f64,
    #[serde(skip_serializing_if = "Vec::is_empty")]
    pub gpus: Vec<HostGPUMetric>,
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub client_rss: u64,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct HostProcess {
    pub pid: i32,
    #[serde(skip_serializing_if = "is_zero_i32", default)]
    pub ppid: i32,
    pub name: String,
    #[serde(skip_serializing_if = "String::is_empty", default)]
    pub app_name: String,
    #[serde(skip_serializing_if = "std::ops::Not::not", default)]
    pub is_helper: bool,
    #[serde(skip_serializing_if = "String::is_empty", default)]
    pub state: String,
    #[serde(skip_serializing_if = "String::is_empty", default)]
    pub user: String,
    pub cpu_pct: f64,
    #[serde(skip_serializing_if = "is_zero_f64", default)]
    pub cpu_time_sec: f64,
    #[serde(skip_serializing_if = "is_zero_f64", default)]
    pub gpu_pct: f64,
    pub mem_bytes: u64,
    pub mem_pct: f64,
    #[serde(skip_serializing_if = "is_zero_u64", default)]
    pub disk_read_bps: u64,
    #[serde(skip_serializing_if = "is_zero_u64", default)]
    pub disk_write_bps: u64,
    #[serde(skip_serializing_if = "is_zero_i32", default)]
    pub threads: i32,
    #[serde(skip_serializing_if = "is_zero_i32", default)]
    pub nice: i32,
    #[serde(skip_serializing_if = "is_zero_i64", default)]
    pub start_time: i64,
    #[serde(skip_serializing_if = "String::is_empty", default)]
    pub exe: String,
    #[serde(skip_serializing_if = "String::is_empty", default)]
    pub icon: String,
    #[serde(skip_serializing_if = "String::is_empty", default)]
    pub icon_key: String,
    #[serde(skip_serializing_if = "String::is_empty", default)]
    pub command: String,
    #[serde(skip_serializing_if = "std::ops::Not::not", default)]
    pub restricted: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct HostProcessDetail {
    pub process: HostProcess,
    #[serde(skip_serializing_if = "String::is_empty", default)]
    pub command_full: String,
    #[serde(skip_serializing_if = "String::is_empty", default)]
    pub cwd: String,
    #[serde(skip_serializing_if = "Option::is_none", default)]
    pub parent: Option<HostProcess>,
    #[serde(skip_serializing_if = "Vec::is_empty", default)]
    pub children: Vec<HostProcess>,
    #[serde(skip_serializing_if = "is_zero_u64", default)]
    pub mem_vms: u64,
    #[serde(skip_serializing_if = "is_zero_u64", default)]
    pub disk_read_total: u64,
    #[serde(skip_serializing_if = "is_zero_u64", default)]
    pub disk_write_total: u64,
    #[serde(skip_serializing_if = "is_zero_i32", default)]
    pub open_fds: i32,
    #[serde(skip_serializing_if = "Vec::is_empty", default)]
    pub ports: Vec<i32>,
    #[serde(skip_serializing_if = "Vec::is_empty", default)]
    pub connections: Vec<HostProcessConnection>,
    #[serde(skip_serializing_if = "Vec::is_empty", default)]
    pub awake_reasons: Vec<String>,
    #[serde(skip_serializing_if = "is_zero_f64", default)]
    pub power_w: f64,
    #[serde(skip_serializing_if = "is_zero_f64", default)]
    pub wakeups_per_sec: f64,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct HostInspectResult {
    pub action: String,
    #[serde(skip_serializing_if = "Option::is_none", default)]
    pub profile: Option<HostProfile>,
    #[serde(skip_serializing_if = "Vec::is_empty", default)]
    pub processes: Vec<HostProcess>,
    #[serde(skip_serializing_if = "BTreeMap::is_empty", default)]
    pub icons: BTreeMap<String, String>,
    #[serde(skip_serializing_if = "is_zero_usize", default)]
    pub total_count: usize,
    #[serde(skip_serializing_if = "is_zero_usize", default)]
    pub restricted: usize,
    #[serde(skip_serializing_if = "Option::is_none", default)]
    pub process_detail: Option<HostProcessDetail>,
    #[serde(skip_serializing_if = "String::is_empty", default)]
    pub error: String,
}

fn is_zero_u64(v: &u64) -> bool {
    *v == 0
}
fn is_zero_usize(v: &usize) -> bool {
    *v == 0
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

fn canonical_os() -> &'static str {
    match std::env::consts::OS {
        "macos" => "darwin",
        other => other,
    }
}

fn canonical_arch() -> &'static str {
    match std::env::consts::ARCH {
        "x86_64" => "amd64",
        "aarch64" => "arm64",
        "x86" => "386",
        other => other,
    }
}

fn should_skip_fs(fs_type: &str, mount: &str) -> bool {
    let fs = fs_type.trim().to_ascii_lowercase();
    if matches!(
        fs.as_str(),
        "tmpfs"
            | "devtmpfs"
            | "overlay"
            | "squashfs"
            | "proc"
            | "sysfs"
            | "cgroup"
            | "cgroup2"
            | "nsfs"
            | "autofs"
            | "devfs"
            | "devpts"
            | "iso9660"
            | "udf"
            | "vfat"
            | "fuse.lxcfs"
            | "fuse.portal"
    ) {
        return true;
    }
    if mount.is_empty() {
        return true;
    }
    if cfg!(target_os = "linux")
        && (mount.starts_with("/snap/")
            || mount.starts_with("/boot/efi")
            || mount.starts_with("/run/")
            || mount.starts_with("/var/lib/docker/")
            || mount.starts_with("/var/lib/containerd/"))
    {
        return true;
    }
    if cfg!(target_os = "macos")
        && mount.starts_with("/System/Volumes/")
        && mount != "/System/Volumes/Data"
    {
        return true;
    }
    false
}

fn is_root_mount(mount: &str) -> bool {
    if cfg!(windows) {
        let up = mount.to_ascii_uppercase();
        up == "C:" || up == "C:\\"
    } else {
        mount == "/" || mount == "/System/Volumes/Data"
    }
}

fn skip_nic(name: &str) -> bool {
    let lower = name.trim().to_ascii_lowercase();
    if lower.is_empty() || lower == "lo" || lower.starts_with("lo0") || lower.contains("loopback") {
        return true;
    }
    const PREFIXES: &[&str] = &[
        "veth",
        "docker",
        "br-",
        "virbr",
        "cni",
        "flannel",
        "cali",
        "kube",
        "podman",
        "wg",
        "tailscale",
        "utun",
        "awdl",
        "llw",
        "anpi",
        "ap1",
        "bridge",
        "gif",
        "stf",
        "vethernet",
    ];
    PREFIXES.iter().any(|p| lower.starts_with(p))
}

struct NetBaseline {
    rx: u64,
    tx: u64,
    at: Instant,
}

struct ProcDiskBaseline {
    read: u64,
    write: u64,
    at: Instant,
}

pub struct TelemetryCollector {
    sys: System,
    disks: Disks,
    networks: Networks,
    net_baselines: HashMap<String, NetBaseline>,
    proc_disk_baselines: HashMap<(i32, i64), ProcDiskBaseline>,
    disk_io: DiskIoTracker,
    power_tracker: SystemPowerTracker,
    gpu: GpuCollector,
    self_pid: Option<Pid>,
}

impl Default for TelemetryCollector {
    fn default() -> Self {
        Self::new()
    }
}

impl TelemetryCollector {
    pub fn new() -> Self {
        let mut sys = System::new();
        sys.refresh_cpu_all();
        sys.refresh_memory();
        let disks = Disks::new_with_refreshed_list();
        let networks = Networks::new_with_refreshed_list();
        let now = Instant::now();
        let mut net_baselines = HashMap::new();
        for (name, data) in &networks {
            if skip_nic(name) {
                continue;
            }
            net_baselines.insert(
                name.clone(),
                NetBaseline {
                    rx: data.total_received(),
                    tx: data.total_transmitted(),
                    at: now,
                },
            );
        }
        let self_pid = sysinfo::get_current_pid().ok();
        Self {
            sys,
            disks,
            networks,
            net_baselines,
            proc_disk_baselines: HashMap::new(),
            disk_io: DiskIoTracker::default(),
            power_tracker: SystemPowerTracker::default(),
            gpu: GpuCollector::new(),
            self_pid,
        }
    }

    pub fn profile(&mut self) -> HostProfile {
        self.sys.refresh_cpu_all();
        self.sys.refresh_memory();
        self.networks.refresh(true);

        let kernel = System::kernel_version().unwrap_or_default();
        let (detected_name, detected_id) = if cfg!(target_os = "linux") {
            detect_linux_distro(&kernel)
        } else {
            (String::new(), String::new())
        };
        let os_name = if !detected_name.is_empty() {
            detected_name
        } else {
            System::long_os_version()
                .or_else(System::name)
                .unwrap_or_else(|| canonical_os().to_string())
                .trim()
                .to_string()
        };
        let os_id = if !detected_id.is_empty() {
            detected_id
        } else if cfg!(target_os = "linux") {
            let d = System::distribution_id().trim().to_ascii_lowercase();
            if d == "linux" {
                String::new()
            } else {
                d
            }
        } else {
            String::new()
        };
        let hostname = System::host_name().unwrap_or_default();
        let cpu_model = self
            .sys
            .cpus()
            .first()
            .map(|c| c.brand().trim().to_string())
            .unwrap_or_default();
        let cpu_threads = self.sys.cpus().len();
        let cpu_cores = System::physical_core_count().unwrap_or(cpu_threads);

        let mut ip_set = HashSet::new();
        let mut local_ips = Vec::new();
        for (name, data) in &self.networks {
            if skip_nic(name) {
                continue;
            }
            for ip_net in data.ip_networks() {
                let ip = ip_net.addr;
                if ip.is_loopback() || ip.is_unspecified() {
                    continue;
                }
                let s = ip.to_string();
                if s.starts_with("fe80:") || s.starts_with("169.254.") {
                    continue;
                }
                if ip_set.insert(s.clone()) {
                    local_ips.push(s);
                }
            }
        }
        local_ips.sort();
        local_ips.truncate(8);

        HostProfile {
            collected_at: chrono::Utc::now().to_rfc3339(),
            hostname,
            client_flavor: "rust".to_string(),
            os: canonical_os().to_string(),
            os_name,
            os_id,
            kernel,
            arch: canonical_arch().to_string(),
            cpu_model,
            cpu_cores,
            cpu_threads,
            memory_total: self.sys.total_memory(),
            swap_total: self.sys.total_swap(),
            boot_time: System::boot_time(),
            local_ips,
            gpus: self.gpu.info(),
        }
    }

    pub fn collect(&mut self, detail: bool) -> HostMetrics {
        let ts = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map(|d| d.as_millis() as i64)
            .unwrap_or(0);
        let now = Instant::now();

        self.sys.refresh_cpu_all();
        self.sys.refresh_memory();
        self.disks.refresh(true);
        self.networks.refresh(true);

        let cpu = two_decimals(clamp_pct(self.sys.global_cpu_usage() as f64));
        let cpu_per_core = if detail {
            self.sys
                .cpus()
                .iter()
                .map(|c| clamp_pct(c.cpu_usage() as f64).round() as u8)
                .collect()
        } else {
            Vec::new()
        };

        let load = System::load_average();
        let has_load_avg = !cfg!(windows)
            && (load.one > 0.0 || load.five > 0.0 || load.fifteen > 0.0 || cfg!(unix));
        let load_avg = if has_load_avg {
            Some([
                two_decimals(load.one),
                two_decimals(load.five),
                two_decimals(load.fifteen),
            ])
        } else {
            None
        };

        let mem_total = self.sys.total_memory();
        let mut mem_used = self.sys.used_memory();
        let mem_available = self.sys.available_memory();
        let mem_free = self.sys.free_memory();
        let mut mem_buff_cache = mem_available.saturating_sub(mem_free);
        let mem_extra = collect_memory_extra(mem_total, mem_used);
        if let Some(u) = mem_extra.mem_used_override {
            mem_used = u;
        }
        if let Some(bc) = mem_extra.mem_buff_cache {
            mem_buff_cache = bc;
        }
        let mem_pct = if mem_total > 0 {
            two_decimals(clamp_pct((mem_used as f64 / mem_total as f64) * 100.0))
        } else {
            0.0
        };

        let swap_total = mem_extra
            .swap_total_override
            .unwrap_or_else(|| self.sys.total_swap());
        let swap_used = mem_extra
            .swap_used_override
            .unwrap_or_else(|| self.sys.used_swap());

        let mut seen_devices = HashSet::new();
        let mut disk_metrics = Vec::new();
        let mut root_disk: Option<(u64, u64, f64)> = None;
        for d in &self.disks {
            let mount = d.mount_point().to_string_lossy().into_owned();
            let fs_type = d.file_system().to_string_lossy().into_owned();
            let device = d.name().to_string_lossy().into_owned();
            if should_skip_fs(&fs_type, &mount) {
                continue;
            }
            if !device.is_empty() && !seen_devices.insert(device.clone()) && !is_root_mount(&mount)
            {
                continue;
            }
            let total = d.total_space();
            if total == 0 {
                continue;
            }
            let used = total.saturating_sub(d.available_space());
            let pct = two_decimals(clamp_pct((used as f64 / total as f64) * 100.0));
            if is_root_mount(&mount) && root_disk.is_none() {
                root_disk = Some((total, used, pct));
            }
            disk_metrics.push(HostDiskMetric {
                mountpoint: mount,
                device,
                fs_type,
                total,
                used,
                pct,
            });
        }
        let (disk_total, disk_used, disk_pct) = root_disk.unwrap_or_else(|| {
            disk_metrics
                .iter()
                .max_by_key(|d| d.total)
                .map(|d| (d.total, d.used, d.pct))
                .unwrap_or((0, 0, 0.0))
        });
        if detail {
            disk_metrics.sort_by(|a, b| {
                is_root_mount(&b.mountpoint)
                    .cmp(&is_root_mount(&a.mountpoint))
                    .then_with(|| a.mountpoint.cmp(&b.mountpoint))
            });
        } else {
            disk_metrics.clear();
        }

        let mut sum_rx_bps: u64 = 0;
        let mut sum_tx_bps: u64 = 0;
        let mut sum_rx_total: u64 = 0;
        let mut sum_tx_total: u64 = 0;
        let mut net_ifaces = Vec::new();

        for (name, data) in &self.networks {
            if skip_nic(name) {
                continue;
            }
            let total_rx = data.total_received();
            let total_tx = data.total_transmitted();
            let addrs: Vec<String> = data
                .ip_networks()
                .iter()
                .map(|n| n.addr.to_string())
                .filter(|s| !s.starts_with("fe80:") && !s.starts_with("127.") && s != "::1")
                .collect();
            if total_rx == 0 && total_tx == 0 && addrs.is_empty() {
                continue;
            }
            sum_rx_total = sum_rx_total.saturating_add(total_rx);
            sum_tx_total = sum_tx_total.saturating_add(total_tx);

            let (rx_bps, tx_bps) = if let Some(prev) = self.net_baselines.get(name) {
                let elapsed = now.duration_since(prev.at).as_secs_f64();
                if elapsed > 0.05 {
                    (
                        (total_rx.saturating_sub(prev.rx) as f64 / elapsed) as u64,
                        (total_tx.saturating_sub(prev.tx) as f64 / elapsed) as u64,
                    )
                } else {
                    (0, 0)
                }
            } else {
                (0, 0)
            };
            self.net_baselines.insert(
                name.clone(),
                NetBaseline {
                    rx: total_rx,
                    tx: total_tx,
                    at: now,
                },
            );
            sum_rx_bps = sum_rx_bps.saturating_add(rx_bps);
            sum_tx_bps = sum_tx_bps.saturating_add(tx_bps);

            if detail {
                net_ifaces.push(HostNetMetric {
                    name: name.clone(),
                    addrs,
                    rx_bps,
                    tx_bps,
                    total_rx,
                    total_tx,
                });
            }
        }
        if detail {
            net_ifaces.sort_by(|a, b| a.name.cmp(&b.name));
        }

        // Create Components locally per sample rather than storing it on
        // TelemetryCollector: on macOS Apple Silicon (aarch64), sysinfo's
        // Components wraps a !Send IOHIDEventSystemClient handle.
        let components = Components::new_with_refreshed_list();
        let mut temperatures = BTreeMap::new();
        for comp in &components {
            if let Some(temp) = comp.temperature() {
                let t = temp as f64;
                if t > 0.0 && t < 200.0 {
                    let key = comp.label().trim().to_string();
                    if !key.is_empty() {
                        let rounded = two_decimals(t);
                        temperatures
                            .entry(key)
                            .and_modify(|prev: &mut f64| {
                                if rounded > *prev {
                                    *prev = rounded;
                                }
                            })
                            .or_insert(rounded);
                    }
                }
            }
        }

        let gpus = self.gpu.collect();
        for (k, v) in self.gpu.extra_temperatures() {
            if v > 0.0 && v < 200.0 {
                temperatures
                    .entry(k)
                    .and_modify(|prev: &mut f64| {
                        if v > *prev {
                            *prev = v;
                        }
                    })
                    .or_insert(v);
            }
        }
        let has_gpu_temp = temperatures.keys().any(|k| {
            let l = k.to_ascii_lowercase();
            l.contains("gpu")
                || l.contains("amdgpu")
                || l.contains("nvidia")
                || l.contains("radeon")
                || l.contains("nouveau")
                || l.contains("gfx")
        });
        if !has_gpu_temp {
            for g in &gpus {
                if g.temp_c > 0.0 && g.temp_c < 200.0 {
                    let key = if g.name.is_empty() {
                        format!("gpu:{}", g.id)
                    } else {
                        format!("gpu:{}", g.name)
                    };
                    temperatures.insert(key, g.temp_c);
                }
            }
        }

        let client_rss = self
            .self_pid
            .map(|pid| {
                self.sys.refresh_processes_specifics(
                    ProcessesToUpdate::Some(&[pid]),
                    false,
                    ProcessRefreshKind::nothing().with_memory(),
                );
                self.sys.process(pid).map(|p| p.memory()).unwrap_or(0)
            })
            .unwrap_or(0);

        let disk_io = self.disk_io.sample();
        let (battery, mac_power_w) = collect_battery_and_power();
        let (battery_pct, battery_state) = match &battery {
            Some(b) => (Some(two_decimals(b.percent)), b.state.clone()),
            None => (None, String::new()),
        };
        let rapl_power_w = self.power_tracker.sample();
        let power_w = if rapl_power_w > 0.0 {
            rapl_power_w
        } else if mac_power_w > 0.0 {
            mac_power_w
        } else if let Some(b) = &battery {
            if b.power_w != 0.0 {
                two_decimals(b.power_w.abs())
            } else {
                0.0
            }
        } else {
            0.0
        };

        HostMetrics {
            ts,
            uptime_sec: System::uptime(),
            cpu,
            cpu_per_core,
            load_avg,
            has_load_avg,
            mem_total,
            mem_used,
            mem_buff_cache,
            mem_wired: mem_extra.mem_wired,
            mem_compressed: mem_extra.mem_compressed,
            mem_pressure: mem_extra.mem_pressure,
            mem_pressure_level: mem_extra.mem_pressure_level,
            mem_pct,
            swap_total,
            swap_used,
            disk_total,
            disk_used,
            disk_pct,
            disk_read_bps: disk_io.read_bps,
            disk_write_bps: disk_io.write_bps,
            disk_read_ops: disk_io.read_ops,
            disk_write_ops: disk_io.write_ops,
            disks: disk_metrics,
            net_rx_bps: sum_rx_bps,
            net_tx_bps: sum_tx_bps,
            net_rx_total: sum_rx_total,
            net_tx_total: sum_tx_total,
            net_ifaces,
            temperatures,
            battery_pct,
            battery_state,
            battery,
            power_w,
            gpus,
            client_rss,
        }
    }

    pub fn collect_processes(
        &mut self,
        limit: usize,
    ) -> (Vec<HostProcess>, BTreeMap<String, String>, usize, usize) {
        let limit = limit.clamp(1, 500);
        let gpu_by_pid = self.gpu.collect_process_gpu();
        self.sys.refresh_memory();
        self.sys.refresh_processes_specifics(
            ProcessesToUpdate::All,
            true,
            ProcessRefreshKind::nothing()
                .with_cpu()
                .with_memory()
                .with_disk_usage()
                .with_cmd(UpdateKind::OnlyIfNotSet)
                .with_exe(UpdateKind::OnlyIfNotSet),
        );
        let total_mem = self.sys.total_memory().max(1) as f64;
        let now = Instant::now();
        let mut next_baselines = HashMap::with_capacity(self.sys.processes().len());

        let mut all: Vec<HostProcess> = Vec::with_capacity(self.sys.processes().len());
        let mut by_pid: HashMap<i32, usize> = HashMap::with_capacity(self.sys.processes().len());

        for (pid, p) in self.sys.processes() {
            let pid_i32 = pid.as_u32() as i32;
            let row = build_host_process(
                pid_i32,
                p,
                total_mem,
                gpu_by_pid.get(&pid_i32).copied().unwrap_or(0.0),
                &self.proc_disk_baselines,
                &mut next_baselines,
                now,
            );
            by_pid.insert(pid_i32, all.len());
            all.push(row);
        }
        self.proc_disk_baselines = next_baselines;

        let total_count = all.len();
        if total_count == 0 {
            return (Vec::new(), BTreeMap::new(), 0, 0);
        }

        let mut order: Vec<usize> = (0..total_count).collect();
        order.sort_by(|&a, &b| cmp_host_process(&all[a], &all[b]));

        let mut selected: HashSet<i32> = HashSet::with_capacity(total_count.min(limit));
        if total_count <= limit {
            for row in &all {
                selected.insert(row.pid);
            }
        } else {
            for &idx in order.iter().take(limit) {
                selected.insert(all[idx].pid);
            }
            let mut children_of: HashMap<i32, Vec<i32>> = HashMap::new();
            for row in &all {
                if row.ppid > 0 && row.ppid != row.pid {
                    children_of.entry(row.ppid).or_default().push(row.pid);
                }
            }
            let hard_cap = limit + 80;
            let initial: Vec<i32> = selected.iter().copied().collect();
            for pid in initial {
                let mut cur = pid;
                for _ in 0..16 {
                    let Some(&idx) = by_pid.get(&cur) else {
                        break;
                    };
                    let ppid = all[idx].ppid;
                    if ppid <= 0 || ppid == cur || !by_pid.contains_key(&ppid) {
                        break;
                    }
                    if selected.len() < hard_cap {
                        selected.insert(ppid);
                    }
                    cur = ppid;
                }
            }
            for &idx in order.iter().take(30) {
                if selected.len() >= hard_cap {
                    break;
                }
                if let Some(kids) = children_of.get(&all[idx].pid) {
                    for &kid in kids {
                        if selected.len() >= hard_cap {
                            break;
                        }
                        selected.insert(kid);
                    }
                }
            }
        }

        let mut out = Vec::with_capacity(selected.len());
        let mut icons = BTreeMap::new();
        let mut resolved_keys = HashSet::new();

        for &idx in &order {
            let mut row = all[idx].clone();
            if !selected.contains(&row.pid) {
                continue;
            }
            if row.user.is_empty() && row.pid > 0 {
                row.user = lookup_process_user(row.pid as u32);
            }
            let key = process_icon_key(&row.name, &row.app_name, &row.exe);
            if !key.is_empty() {
                if !resolved_keys.contains(&key) && resolved_keys.len() < 96 {
                    resolved_keys.insert(key.clone());
                    let data = resolve_process_icon(&row.name, &row.exe);
                    if !data.is_empty() {
                        icons.insert(key.clone(), data);
                    }
                }
                if icons.contains_key(&key) {
                    row.icon_key = key;
                }
            }
            out.push(row);
        }

        let restricted = out.iter().filter(|p| p.restricted).count();
        (out, icons, total_count, restricted)
    }

    pub fn process_detail(
        &mut self,
        pid: i32,
    ) -> Result<(HostProcessDetail, BTreeMap<String, String>), String> {
        if pid <= 0 {
            return Err(format!("invalid pid: {pid}"));
        }
        let gpu_by_pid = self.gpu.collect_process_gpu();
        self.sys.refresh_memory();
        self.sys.refresh_processes_specifics(
            ProcessesToUpdate::All,
            true,
            ProcessRefreshKind::nothing()
                .with_cpu()
                .with_memory()
                .with_disk_usage()
                .with_cwd(UpdateKind::Always)
                .with_cmd(UpdateKind::OnlyIfNotSet)
                .with_exe(UpdateKind::OnlyIfNotSet),
        );
        let total_mem = self.sys.total_memory().max(1) as f64;
        let now = Instant::now();
        let target_pid = Pid::from_u32(pid as u32);
        let Some(p) = self.sys.process(target_pid) else {
            return Err(format!("process {pid} not found"));
        };

        let mut next_baselines = HashMap::new();
        let mut row = build_host_process(
            pid,
            p,
            total_mem,
            gpu_by_pid.get(&pid).copied().unwrap_or(0.0),
            &self.proc_disk_baselines,
            &mut next_baselines,
            now,
        );
        if row.user.is_empty() && row.pid > 0 {
            row.user = lookup_process_user(row.pid as u32);
        }
        for (k, v) in next_baselines {
            self.proc_disk_baselines.insert(k, v);
        }

        let mut command_full = p
            .cmd()
            .iter()
            .map(|s| s.to_string_lossy().into_owned())
            .collect::<Vec<_>>()
            .join(" ");
        if command_full.len() > 4096 {
            let mut cut = 4096;
            while cut > 0 && !command_full.is_char_boundary(cut) {
                cut -= 1;
            }
            command_full.truncate(cut);
            command_full.push('…');
        }
        let cwd = p
            .cwd()
            .map(|c| c.to_string_lossy().into_owned())
            .unwrap_or_default();
        let mem_vms = p.virtual_memory();
        let du = p.disk_usage();
        let disk_read_total = du.total_read_bytes;
        let disk_write_total = du.total_written_bytes;

        let mut icons = BTreeMap::new();
        let mut attach_icon = |hp: &mut HostProcess| {
            let key = process_icon_key(&hp.name, &hp.app_name, &hp.exe);
            if key.is_empty() {
                return;
            }
            if !icons.contains_key(&key) {
                let data = resolve_process_icon(&hp.name, &hp.exe);
                if !data.is_empty() {
                    icons.insert(key.clone(), data);
                }
            }
            if icons.contains_key(&key) {
                hp.icon_key = key;
            }
        };
        attach_icon(&mut row);

        let parent = if row.ppid > 0 && row.ppid != row.pid {
            self.sys.process(Pid::from_u32(row.ppid as u32)).map(|pp| {
                let mut dummy = HashMap::new();
                let mut prow = build_host_process(
                    row.ppid,
                    pp,
                    total_mem,
                    gpu_by_pid.get(&row.ppid).copied().unwrap_or(0.0),
                    &self.proc_disk_baselines,
                    &mut dummy,
                    now,
                );
                if prow.user.is_empty() && prow.pid > 0 {
                    prow.user = lookup_process_user(prow.pid as u32);
                }
                attach_icon(&mut prow);
                prow
            })
        } else {
            None
        };

        let mut children = Vec::new();
        let mut dummy = HashMap::new();
        for (cpid, cp) in self.sys.processes() {
            let cpid_i32 = cpid.as_u32() as i32;
            if cpid_i32 == pid {
                continue;
            }
            let cppid = cp.parent().map(|x| x.as_u32() as i32).unwrap_or(0);
            if cppid != pid {
                continue;
            }
            let mut crow = build_host_process(
                cpid_i32,
                cp,
                total_mem,
                gpu_by_pid.get(&cpid_i32).copied().unwrap_or(0.0),
                &self.proc_disk_baselines,
                &mut dummy,
                now,
            );
            if crow.user.is_empty() && crow.pid > 0 {
                crow.user = lookup_process_user(crow.pid as u32);
            }
            attach_icon(&mut crow);
            children.push(crow);
        }
        children.sort_by(cmp_host_process);
        children.truncate(128);

        let (ports, mut connections, open_fds, awake_reasons) = collect_process_extras(pid);
        connections.truncate(64);

        Ok((
            HostProcessDetail {
                process: row,
                command_full,
                cwd,
                parent,
                children,
                mem_vms,
                disk_read_total,
                disk_write_total,
                open_fds,
                ports,
                connections,
                awake_reasons,
                power_w: 0.0,
                wakeups_per_sec: 0.0,
            },
            icons,
        ))
    }
}

fn build_host_process(
    pid: i32,
    p: &sysinfo::Process,
    total_mem: f64,
    gpu_pct: f64,
    prev_baselines: &HashMap<(i32, i64), ProcDiskBaseline>,
    next_baselines: &mut HashMap<(i32, i64), ProcDiskBaseline>,
    now: Instant,
) -> HostProcess {
    let mem_bytes = p.memory();
    let name = p.name().to_string_lossy().into_owned();
    record_process_memory_hint(&name, mem_bytes);
    let mem_pct = two_decimals(clamp_pct((mem_bytes as f64 / total_mem) * 100.0));
    let full_cmd = p
        .cmd()
        .iter()
        .map(|s| s.to_string_lossy().into_owned())
        .collect::<Vec<_>>()
        .join(" ");
    let mut command = full_cmd.clone();
    if command.len() > 200 {
        let mut cut = 200;
        while cut > 0 && !command.is_char_boundary(cut) {
            cut -= 1;
        }
        command.truncate(cut);
        command.push('…');
    }
    let exe = p
        .exe()
        .map(|e| e.to_string_lossy().into_owned())
        .unwrap_or_default();
    let ppid = p.parent().map(|x| x.as_u32() as i32).unwrap_or(0);
    let start_time = p.start_time() as i64;
    let threads = p.tasks().map(|t| t.len() as i32).unwrap_or(0);
    let cpu_time_sec = two_decimals(p.accumulated_cpu_time() as f64 / 1000.0);
    let state = normalize_process_status(p.status());

    let du = p.disk_usage();
    let mut disk_read_bps = 0u64;
    let mut disk_write_bps = 0u64;
    let key = (pid, start_time);
    if let Some(prev) = prev_baselines.get(&key) {
        let dt = now.duration_since(prev.at).as_secs_f64();
        if (0.25..=120.0).contains(&dt) {
            if du.total_read_bytes >= prev.read {
                disk_read_bps = ((du.total_read_bytes - prev.read) as f64 / dt) as u64;
            }
            if du.total_written_bytes >= prev.write {
                disk_write_bps = ((du.total_written_bytes - prev.write) as f64 / dt) as u64;
            }
        }
    }
    if du.total_read_bytes > 0 || du.total_written_bytes > 0 {
        next_baselines.insert(
            key,
            ProcDiskBaseline {
                read: du.total_read_bytes,
                write: du.total_written_bytes,
                at: now,
            },
        );
    }

    let (app_name, is_helper) = classify_process_app(&name, &exe, &full_cmd);
    let restricted = exe.is_empty() && full_cmd.is_empty();

    HostProcess {
        pid,
        ppid,
        name,
        app_name,
        is_helper,
        state,
        user: String::new(),
        cpu_pct: two_decimals(p.cpu_usage() as f64),
        cpu_time_sec,
        gpu_pct: two_decimals(gpu_pct),
        mem_bytes,
        mem_pct,
        disk_read_bps,
        disk_write_bps,
        threads,
        nice: 0,
        start_time,
        exe,
        icon: String::new(),
        icon_key: String::new(),
        command,
        restricted,
    }
}

fn cmp_host_process(a: &HostProcess, b: &HostProcess) -> std::cmp::Ordering {
    b.cpu_pct
        .total_cmp(&a.cpu_pct)
        .then_with(|| b.gpu_pct.total_cmp(&a.gpu_pct))
        .then_with(|| b.mem_bytes.cmp(&a.mem_bytes))
        .then_with(|| {
            (b.disk_read_bps + b.disk_write_bps).cmp(&(a.disk_read_bps + a.disk_write_bps))
        })
        .then_with(|| a.pid.cmp(&b.pid))
}

#[derive(Debug, Clone, Copy)]
struct SubUpdate {
    interval_ms: i32,
    detail: bool,
}

#[derive(Clone)]
pub struct TelemetryRunner {
    collector: Arc<Mutex<TelemetryCollector>>,
    state: Arc<Mutex<RunnerState>>,
}

#[derive(Default)]
struct RunnerState {
    sub_tx: Option<mpsc::Sender<SubUpdate>>,
    task: Option<JoinHandle<()>>,
}

impl Default for TelemetryRunner {
    fn default() -> Self {
        Self::new()
    }
}

impl TelemetryRunner {
    pub fn new() -> Self {
        Self {
            collector: Arc::new(Mutex::new(TelemetryCollector::new())),
            state: Arc::new(Mutex::new(RunnerState::default())),
        }
    }

    pub fn start(&self, out_tx: mpsc::Sender<OutboundEvent>) {
        self.stop();
        let (sub_tx, mut sub_rx) = mpsc::channel::<SubUpdate>(8);
        let collector = self.collector.clone();
        let task = tokio::spawn(async move {
            // Send initial HostProfile right after registration.
            if let Ok(Some(p)) = tokio::task::spawn_blocking({
                let collector = collector.clone();
                move || collector.lock().ok().map(|mut c| c.profile())
            })
            .await
            {
                if let Ok(val) = serde_json::to_value(p) {
                    let _ = out_tx
                        .send(OutboundEvent::Message(Message {
                            ty: Some(MessageType::HostProfile),
                            host_profile: Some(val),
                            ..Default::default()
                        }))
                        .await;
                }
            }

            let mut detail = false;
            let mut interval = tokio::time::interval(Duration::from_millis(IDLE_INTERVAL_MS));
            interval.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Skip);
            // Consume initial immediate tick; send warmup sample after 1.2s.
            interval.tick().await;
            let warmup = tokio::time::sleep(Duration::from_millis(1200));
            tokio::pin!(warmup);
            let mut warmup_done = false;

            loop {
                tokio::select! {
                    _ = &mut warmup, if !warmup_done => {
                        warmup_done = true;
                        send_sample(&collector, &out_tx, detail).await;
                    }
                    maybe_sub = sub_rx.recv() => {
                        let Some(sub) = maybe_sub else { break; };
                        if sub.interval_ms <= 0 {
                            detail = false;
                            interval = tokio::time::interval(Duration::from_millis(IDLE_INTERVAL_MS));
                            interval.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Skip);
                            interval.tick().await;
                        } else {
                            let ms = (sub.interval_ms as u64).clamp(MIN_LIVE_INTERVAL_MS, MAX_LIVE_INTERVAL_MS);
                            detail = sub.detail;
                            interval = tokio::time::interval(Duration::from_millis(ms));
                            interval.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Skip);
                            interval.tick().await;
                            send_sample(&collector, &out_tx, detail).await;
                        }
                    }
                    _ = interval.tick() => {
                        send_sample(&collector, &out_tx, detail).await;
                    }
                }
            }
        });

        if let Ok(mut guard) = self.state.lock() {
            guard.sub_tx = Some(sub_tx);
            guard.task = Some(task);
        }
    }

    pub fn subscribe(&self, interval_ms: i32, detail: bool) {
        let tx = self.state.lock().ok().and_then(|g| g.sub_tx.clone());
        if let Some(tx) = tx {
            let _ = tx.try_send(SubUpdate {
                interval_ms,
                detail,
            });
        }
    }

    pub fn handle_inspect(
        &self,
        request_id: String,
        action: String,
        pid: i32,
        out_tx: mpsc::Sender<OutboundEvent>,
    ) {
        let collector = self.collector.clone();
        tokio::spawn(async move {
            let result = tokio::task::spawn_blocking(move || {
                let mut guard = match collector.lock() {
                    Ok(g) => g,
                    Err(_) => {
                        return HostInspectResult {
                            action,
                            error: "collector lock poisoned".to_string(),
                            ..Default::default()
                        };
                    }
                };
                match action.as_str() {
                    "profile" => HostInspectResult {
                        action,
                        profile: Some(guard.profile()),
                        ..Default::default()
                    },
                    "processes" => {
                        let (processes, icons, total_count, restricted) =
                            guard.collect_processes(300);
                        HostInspectResult {
                            action,
                            processes,
                            icons,
                            total_count,
                            restricted,
                            ..Default::default()
                        }
                    }
                    "process_detail" => match guard.process_detail(pid) {
                        Ok((detail, icons)) => HostInspectResult {
                            action,
                            process_detail: Some(detail),
                            icons,
                            ..Default::default()
                        },
                        Err(err) => HostInspectResult {
                            action,
                            error: err,
                            ..Default::default()
                        },
                    },
                    _ => HostInspectResult {
                        error: format!("unsupported inspect action: {action}"),
                        action,
                        ..Default::default()
                    },
                }
            })
            .await
            .unwrap_or_else(|err| HostInspectResult {
                error: err.to_string(),
                ..Default::default()
            });

            if let Some(ref prof) = result.profile {
                if let Ok(val) = serde_json::to_value(prof) {
                    let _ = out_tx
                        .send(OutboundEvent::Message(Message {
                            ty: Some(MessageType::HostProfile),
                            host_profile: Some(val),
                            ..Default::default()
                        }))
                        .await;
                }
            }
            if let Ok(val) = serde_json::to_value(&result) {
                let _ = out_tx
                    .send(OutboundEvent::Message(Message {
                        ty: Some(MessageType::HostInspectResult),
                        request_id,
                        inspect_result: Some(val),
                        ..Default::default()
                    }))
                    .await;
            }
        });
    }

    pub fn stop(&self) {
        if let Ok(mut guard) = self.state.lock() {
            guard.sub_tx = None;
            if let Some(task) = guard.task.take() {
                task.abort();
            }
        }
    }
}

pub struct TelemetryCleanup(pub TelemetryRunner);

impl Drop for TelemetryCleanup {
    fn drop(&mut self) {
        self.0.stop();
    }
}

async fn send_sample(
    collector: &Arc<Mutex<TelemetryCollector>>,
    out_tx: &mpsc::Sender<OutboundEvent>,
    detail: bool,
) {
    let collector = collector.clone();
    let sample =
        tokio::task::spawn_blocking(move || collector.lock().ok().map(|mut c| c.collect(detail)))
            .await
            .ok()
            .flatten();
    if let Some(m) = sample {
        if let Ok(val) = serde_json::to_value(m) {
            let _ = out_tx
                .send(OutboundEvent::Message(Message {
                    ty: Some(MessageType::HostMetrics),
                    host_metrics: Some(val),
                    ..Default::default()
                }))
                .await;
        }
    }
}

#[derive(Default)]
struct LinuxDistroProbe {
    kernel: String,
    os_release: String,
    issue: String,
    trim_version: String,
    has_trim_dir: bool,
    synology_ver: String,
    unraid_ver: String,
    has_pve: bool,
    etc_version: String,
    qnap_conf: String,
    armbian_release: String,
    openwrt_release: String,
}

fn read_small_text(path: &str) -> String {
    std::fs::read_to_string(path).unwrap_or_default()
}

fn detect_linux_distro(kernel: &str) -> (String, String) {
    let mut os_release = read_small_text("/etc/os-release");
    if os_release.is_empty() {
        os_release = read_small_text("/usr/lib/os-release");
    }
    let mut trim_version = read_small_text("/etc/trim_version");
    if trim_version.is_empty() {
        trim_version = read_small_text("/usr/trim/etc/version");
    }
    let probe = LinuxDistroProbe {
        kernel: kernel.to_string(),
        os_release,
        issue: read_small_text("/etc/issue"),
        trim_version,
        has_trim_dir: std::path::Path::new("/usr/trim").exists(),
        synology_ver: read_small_text("/etc.defaults/VERSION"),
        unraid_ver: read_small_text("/etc/unraid-version"),
        has_pve: std::path::Path::new("/etc/pve").exists()
            || std::path::Path::new("/usr/bin/pveversion").exists(),
        etc_version: read_small_text("/etc/version"),
        qnap_conf: read_small_text("/etc/config/uLinux.conf"),
        armbian_release: read_small_text("/etc/armbian-release"),
        openwrt_release: read_small_text("/etc/openwrt_release"),
    };
    detect_linux_distro_from_probe(&probe)
}

fn detect_linux_distro_from_probe(p: &LinuxDistroProbe) -> (String, String) {
    let (base_name, base_id) = parse_os_release(&p.os_release);
    let lower_kernel = p.kernel.to_ascii_lowercase();

    // 1. fnOS (飞牛私有云)
    let has_fnos = p.has_trim_dir
        || lower_kernel.contains("-trim")
        || p.issue.to_ascii_lowercase().contains("fnos");
    let fnos_ver = parse_fnos_version(&p.issue, &p.trim_version);
    if !fnos_ver.is_empty() || has_fnos {
        let name = if fnos_ver.is_empty() {
            "fnOS".to_string()
        } else {
            format!("fnOS {fnos_ver}")
        };
        return (name, "fnos".to_string());
    }

    // 2. Synology DSM
    let syn_ver = parse_kv_field(&p.synology_ver, "productversion");
    if !syn_ver.is_empty() {
        return (format!("Synology DSM {syn_ver}"), "synology".to_string());
    }
    if format!("{base_id} {base_name}")
        .to_ascii_lowercase()
        .contains("synology")
    {
        let name = if base_name.is_empty() {
            "Synology DSM".to_string()
        } else {
            base_name
        };
        return (name, "synology".to_string());
    }

    // 3. Unraid
    let unraid_ver = parse_kv_field(&p.unraid_ver, "version");
    if !unraid_ver.is_empty() {
        return (format!("Unraid {unraid_ver}"), "unraid".to_string());
    }

    // 4. Proxmox VE
    if p.has_pve || lower_kernel.contains("-pve") {
        return ("Proxmox VE".to_string(), "proxmox".to_string());
    }

    // 5. TrueNAS
    if let Some(first) = first_non_empty_line(&p.etc_version) {
        if first.to_ascii_lowercase().starts_with("truenas") {
            return (first.to_string(), "truenas".to_string());
        }
    }

    // 6. QNAP QTS / QuTS
    if !p.qnap_conf.is_empty() {
        let lower_conf = p.qnap_conf.to_ascii_lowercase();
        if lower_conf.contains("qts") || lower_conf.contains("qnap") {
            let ver = parse_kv_field(&p.qnap_conf, "Version");
            let name = if ver.is_empty() {
                "QNAP QTS".to_string()
            } else {
                format!("QNAP QTS {ver}")
            };
            return (name, "qnap".to_string());
        }
    }

    // 7. Armbian
    if !p.armbian_release.is_empty() {
        let ver = parse_kv_field(&p.armbian_release, "VERSION");
        let name = if ver.is_empty() {
            "Armbian".to_string()
        } else {
            format!("Armbian {ver}")
        };
        return (name, "armbian".to_string());
    }

    // 8. OpenWrt / ImmortalWrt
    if !p.openwrt_release.is_empty() {
        let desc = parse_kv_field(&p.openwrt_release, "DISTRIB_DESCRIPTION");
        let name = if !desc.is_empty() {
            desc
        } else if !base_name.is_empty() {
            base_name
        } else {
            "OpenWrt".to_string()
        };
        return (name, "openwrt".to_string());
    }

    (base_name, base_id)
}

fn parse_os_release(content: &str) -> (String, String) {
    let mut pretty = String::new();
    let mut name = String::new();
    let mut version_id = String::new();
    let mut id = String::new();
    let mut id_like = String::new();

    for raw in content.lines() {
        let line = raw.trim();
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let Some((k, v)) = line.split_once('=') else {
            continue;
        };
        let val = v.trim().trim_matches(|c| c == '"' || c == '\'');
        match k.trim() {
            "PRETTY_NAME" => pretty = val.to_string(),
            "NAME" => name = val.to_string(),
            "VERSION_ID" => version_id = val.to_string(),
            "ID" => id = val.trim().to_ascii_lowercase(),
            "ID_LIKE" => id_like = val.trim().to_ascii_lowercase(),
            _ => {}
        }
    }
    let os_name = if !pretty.is_empty() {
        pretty
    } else if !name.is_empty() {
        format!("{name} {version_id}").trim().to_string()
    } else {
        id.clone()
    };
    let os_id = if !id.is_empty() {
        id
    } else {
        id_like
            .split_whitespace()
            .next()
            .unwrap_or_default()
            .to_string()
    };
    (os_name, os_id)
}

fn parse_fnos_version(issue: &str, trim_version: &str) -> String {
    if let Some(v) = first_non_empty_line(trim_version) {
        return v.to_string();
    }
    let lower = issue.to_ascii_lowercase();
    let Some(idx) = lower.find("fnos") else {
        return String::new();
    };
    let rest = issue[idx + 4..].trim();
    let Some(tok) = rest.split_whitespace().next() else {
        return String::new();
    };
    let tok = tok.trim_matches(|c| matches!(c, ',' | ';' | '(' | ')'));
    if tok
        .as_bytes()
        .first()
        .is_some_and(|b| matches!(b, b'v' | b'V' | b'0'..=b'9'))
    {
        tok.to_string()
    } else {
        String::new()
    }
}

fn parse_kv_field(content: &str, key: &str) -> String {
    for raw in content.lines() {
        let line = raw.trim();
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let Some((k, v)) = line.split_once('=') else {
            continue;
        };
        if k.trim().eq_ignore_ascii_case(key) {
            return v.trim().trim_matches(|c| c == '"' || c == '\'').to_string();
        }
    }
    String::new()
}

fn first_non_empty_line(s: &str) -> Option<&str> {
    s.lines().map(str::trim).find(|l| !l.is_empty())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn collects_profile_and_metrics_with_go_compatible_json() {
        let mut collector = TelemetryCollector::new();
        let profile = collector.profile();
        assert_eq!(profile.client_flavor, "rust");
        assert!(!profile.os.is_empty());
        assert!(!profile.arch.is_empty());
        assert!(profile.memory_total > 0);

        let val = serde_json::to_value(&profile).expect("serialize profile");
        assert!(val.get("clientFlavor").is_some());
        assert!(val.get("memoryTotal").is_some());

        std::thread::sleep(Duration::from_millis(80));
        let metrics = collector.collect(true);
        assert!(metrics.ts > 0);
        assert!(metrics.mem_total > 0);
        assert!((0.0..=100.0).contains(&metrics.cpu));
        assert!((0.0..=100.0).contains(&metrics.mem_pct));

        let mval = serde_json::to_value(&metrics).expect("serialize metrics");
        assert!(mval.get("memTotal").is_some());
        assert!(mval.get("memPct").is_some());
    }

    #[test]
    fn filters_pseudo_fs_and_virtual_nics() {
        assert!(should_skip_fs("tmpfs", "/run"));
        assert!(should_skip_fs("overlay", "/var/lib/docker/overlay2/x"));
        assert!(!should_skip_fs("ext4", "/"));
        assert!(skip_nic("lo"));
        assert!(skip_nic("veth1234"));
        assert!(skip_nic("docker0"));
        assert!(!skip_nic("eth0"));
    }

    #[test]
    fn detects_fnos_and_nas_linux_distros() {
        let debian = "PRETTY_NAME=\"Debian GNU/Linux 12 (bookworm)\"\nID=debian\n";
        let (name, id) = detect_linux_distro_from_probe(&LinuxDistroProbe {
            kernel: "6.6.38-trim".to_string(),
            os_release: debian.to_string(),
            issue: "OS version: fnOS v0.8.45\n".to_string(),
            has_trim_dir: true,
            ..Default::default()
        });
        assert_eq!(name, "fnOS v0.8.45");
        assert_eq!(id, "fnos");

        let (name, id) = detect_linux_distro_from_probe(&LinuxDistroProbe {
            os_release: debian.to_string(),
            has_pve: true,
            ..Default::default()
        });
        assert_eq!(name, "Proxmox VE");
        assert_eq!(id, "proxmox");

        let (name, id) = detect_linux_distro_from_probe(&LinuxDistroProbe {
            synology_ver: "productversion=\"7.2.1\"\n".to_string(),
            ..Default::default()
        });
        assert_eq!(name, "Synology DSM 7.2.1");
        assert_eq!(id, "synology");

        let (name, id) = detect_linux_distro_from_probe(&LinuxDistroProbe {
            os_release: "NAME=\"Alpine Linux\"\nID=alpine\nVERSION_ID=3.20.3\n".to_string(),
            ..Default::default()
        });
        assert_eq!(name, "Alpine Linux 3.20.3");
        assert_eq!(id, "alpine");
    }
}
