mod collector;
mod distro;
pub mod extra;
pub mod gpu;
pub mod icons;
pub mod proc_detail;
mod runner;
mod types;

pub use collector::TelemetryCollector;
pub use runner::{TelemetryCleanup, TelemetryRunner};
pub use types::{
    HostDiskMetric, HostInspectResult, HostMetrics, HostNetMetric, HostProcess, HostProcessDetail,
    HostProfile,
};
