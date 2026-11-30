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
    #[serde(skip_serializing_if = "is_zero_u64")]
    pub client_rss: u64,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct HostProcess {
    pub pid: i32,
    pub name: String,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub user: String,
    pub cpu_pct: f64,
    pub mem_bytes: u64,
    pub mem_pct: f64,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub command: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct HostInspectResult {
    pub action: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub profile: Option<HostProfile>,
    #[serde(skip_serializing_if = "Vec::is_empty")]
    pub processes: Vec<HostProcess>,
    #[serde(skip_serializing_if = "String::is_empty")]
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

pub struct TelemetryCollector {
    sys: System,
    disks: Disks,
    networks: Networks,
    net_baselines: HashMap<String, NetBaseline>,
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
            self_pid,
        }
    }

    pub fn profile(&mut self) -> HostProfile {
        self.sys.refresh_cpu_all();
        self.sys.refresh_memory();
        self.networks.refresh(true);

        let os_name = System::long_os_version()
            .or_else(System::name)
            .unwrap_or_else(|| canonical_os().to_string())
            .trim()
            .to_string();
        let kernel = System::kernel_version().unwrap_or_default();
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
            kernel,
            arch: canonical_arch().to_string(),
            cpu_model,
            cpu_cores,
            cpu_threads,
            memory_total: self.sys.total_memory(),
            swap_total: self.sys.total_swap(),
            boot_time: System::boot_time(),
            local_ips,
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
        let mem_used = self.sys.used_memory();
        let mem_available = self.sys.available_memory();
        let mem_buff_cache = mem_total
            .saturating_sub(mem_used)
            .saturating_sub(mem_available);
        let mem_pct = if mem_total > 0 {
            two_decimals(clamp_pct((mem_used as f64 / mem_total as f64) * 100.0))
        } else {
            0.0
        };

        let swap_total = self.sys.total_swap();
        let swap_used = self.sys.used_swap();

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
            mem_pct,
            swap_total,
            swap_used,
            disk_total,
            disk_used,
            disk_pct,
            disk_read_bps: 0,
            disk_write_bps: 0,
            disks: disk_metrics,
            net_rx_bps: sum_rx_bps,
            net_tx_bps: sum_tx_bps,
            net_rx_total: sum_rx_total,
            net_tx_total: sum_tx_total,
            net_ifaces,
            temperatures,
            client_rss,
        }
    }

    pub fn top_processes(&mut self, limit: usize) -> Vec<HostProcess> {
        let limit = limit.clamp(1, 50);
        self.sys.refresh_memory();
        self.sys.refresh_processes_specifics(
            ProcessesToUpdate::All,
            true,
            ProcessRefreshKind::nothing()
                .with_cpu()
                .with_memory()
                .with_cmd(UpdateKind::OnlyIfNotSet),
        );
        let total_mem = self.sys.total_memory().max(1) as f64;
        let mut rows: Vec<HostProcess> = self
            .sys
            .processes()
            .iter()
            .map(|(pid, p)| {
                let mem_bytes = p.memory();
                let mem_pct = two_decimals(clamp_pct((mem_bytes as f64 / total_mem) * 100.0));
                let mut command = p
                    .cmd()
                    .iter()
                    .map(|s| s.to_string_lossy().into_owned())
                    .collect::<Vec<_>>()
                    .join(" ");
                if command.len() > 200 {
                    command.truncate(200);
                    command.push('…');
                }
                HostProcess {
                    pid: pid.as_u32() as i32,
                    name: p.name().to_string_lossy().into_owned(),
                    user: String::new(),
                    cpu_pct: two_decimals(p.cpu_usage() as f64),
                    mem_bytes,
                    mem_pct,
                    command,
                }
            })
            .collect();
        rows.sort_by(|a, b| {
            b.cpu_pct
                .total_cmp(&a.cpu_pct)
                .then_with(|| b.mem_bytes.cmp(&a.mem_bytes))
                .then_with(|| a.pid.cmp(&b.pid))
        });
        rows.truncate(limit);
        rows
    }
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
                    "processes" => HostInspectResult {
                        action,
                        processes: guard.top_processes(20),
                        ..Default::default()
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
}
