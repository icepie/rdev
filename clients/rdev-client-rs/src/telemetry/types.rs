use std::collections::BTreeMap;

use serde::{Deserialize, Serialize};

use super::extra::HostBattery;
use super::gpu::{HostGPUInfo, HostGPUMetric};
use super::proc_detail::HostProcessConnection;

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
