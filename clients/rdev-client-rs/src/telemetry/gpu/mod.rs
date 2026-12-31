use std::collections::{BTreeMap, HashMap};

use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct HostGPUInfo {
    #[serde(skip_serializing_if = "String::is_empty")]
    pub id: String,
    pub name: String,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub mem_total_mb: f64,
    #[serde(skip_serializing_if = "is_zero_i32")]
    pub cores: i32,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct HostGPUMetric {
    pub id: String,
    pub name: String,
    pub usage_pct: f64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub renderer_pct: f64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub tiler_pct: f64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub enc_pct: f64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub dec_pct: f64,
    #[serde(skip_serializing_if = "is_zero_i32")]
    pub cores: i32,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub mem_used_mb: f64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub mem_total_mb: f64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub temp_c: f64,
    #[serde(skip_serializing_if = "is_zero_f64")]
    pub power_w: f64,
}

fn is_zero_f64(v: &f64) -> bool {
    *v == 0.0
}

fn is_zero_i32(v: &i32) -> bool {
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

pub struct GpuCollector {
    #[cfg(target_os = "linux")]
    inner: linux::LinuxGpuCollector,
    #[cfg(target_os = "macos")]
    inner: macos::MacGpuCollector,
    #[cfg(windows)]
    inner: windows::WinGpuCollector,
}

impl Default for GpuCollector {
    fn default() -> Self {
        Self::new()
    }
}

impl GpuCollector {
    pub fn new() -> Self {
        Self {
            #[cfg(target_os = "linux")]
            inner: linux::LinuxGpuCollector::new(),
            #[cfg(target_os = "macos")]
            inner: macos::MacGpuCollector::new(),
            #[cfg(windows)]
            inner: windows::WinGpuCollector::new(),
        }
    }

    pub fn info(&mut self) -> Vec<HostGPUInfo> {
        #[cfg(any(target_os = "linux", target_os = "macos", windows))]
        {
            self.inner.info()
        }
        #[cfg(not(any(target_os = "linux", target_os = "macos", windows)))]
        {
            Vec::new()
        }
    }

    pub fn collect(&mut self) -> Vec<HostGPUMetric> {
        #[cfg(any(target_os = "linux", target_os = "macos", windows))]
        {
            self.inner.collect()
        }
        #[cfg(not(any(target_os = "linux", target_os = "macos", windows)))]
        {
            Vec::new()
        }
    }

    pub fn collect_process_gpu(&mut self) -> HashMap<i32, f64> {
        #[cfg(any(target_os = "linux", target_os = "macos", windows))]
        {
            self.inner.collect_process_gpu()
        }
        #[cfg(not(any(target_os = "linux", target_os = "macos", windows)))]
        {
            HashMap::new()
        }
    }

    pub fn extra_temperatures(&self) -> BTreeMap<String, f64> {
        #[cfg(windows)]
        {
            self.inner.thermal_zones()
        }
        #[cfg(not(windows))]
        {
            BTreeMap::new()
        }
    }
}

mod parsers;

#[cfg(target_os = "linux")]
mod linux;

#[cfg(target_os = "macos")]
mod macos;

#[cfg(windows)]
mod windows;

#[cfg(test)]
mod tests {
    use super::parsers::*;
    use super::*;

    #[test]
    fn parses_pdh_engine_memory_process_and_thermals() {
        assert_eq!(
            parse_pdh_luid("pid_4212_luid_0x00000000_0x00010A2B_phys_0_eng_0_engtype_3D"),
            Some("luid_0x00000000_0x00010a2b".to_string())
        );
        let samples = vec![
            PdhCounterSample {
                instance: "pid_100_luid_0x00000000_0x00010A2B_phys_0_eng_0_engtype_3D".to_string(),
                value: 25.0,
            },
            PdhCounterSample {
                instance: "pid_200_luid_0x00000000_0x00010A2B_phys_0_eng_0_engtype_3D".to_string(),
                value: 15.5,
            },
        ];
        let usage = aggregate_pdh_gpu_engine(&samples);
        assert_eq!(usage.get("luid_0x00000000_0x00010a2b"), Some(&40.5));
        let proc_gpu = aggregate_pdh_process_gpu(&samples);
        assert_eq!(proc_gpu.get(&100), Some(&25.0));
        let mem = aggregate_pdh_adapter_memory(&[PdhCounterSample {
            instance: "luid_0x00000000_0x00010A2B_phys_0".to_string(),
            value: 2_147_483_648.0,
        }]);
        assert_eq!(mem.get("luid_0x00000000_0x00010a2b"), Some(&2048.0));

        assert_eq!(
            combine_win_gpu_memory(128.0, 8192.0, 64.0, 1024.0),
            (8320.0, 1088.0)
        );
        let (zones, gpu_t) = parse_pdh_thermal_zones(&[
            PdhCounterSample {
                instance: r"\_TZ.THRM".to_string(),
                value: 3152.0,
            },
            PdhCounterSample {
                instance: r"\_TZ.GFX0".to_string(),
                value: 3281.5,
            },
        ]);
        assert_eq!(zones.get(r"\_TZ.THRM"), Some(&42.05));
        assert_eq!(gpu_t, 55.0);
    }

    #[test]
    fn parses_drm_fdinfo_and_nvidia_smi() {
        let fdinfo = "drm-pdev: 0000:03:00.0\ndrm-client-id: 7\ndrm-engine-gfx: 500000000 ns\n";
        let rec = parse_drm_fdinfo(fdinfo).unwrap();
        assert_eq!(rec.pdev, "0000:03:00.0");
        assert_eq!(rec.engines["gfx"].ns, 500_000_000);

        let smi = parse_nvidia_smi_csv("0, NVIDIA GeForce RTX 4090, 42, 6144, 24564, 58, 210.5\n");
        assert_eq!(smi.len(), 1);
        assert_eq!(smi[0].usage_pct, 42.0);
        assert_eq!(smi[0].temp_c, 58.0);
    }

    #[test]
    fn parses_ioaccelerator_gpus_and_creator_pid() {
        let sample = r#"
+-o AGXAcceleratorG15S  <class AGXAcceleratorG15S, id 0x100000412>
  {
    "model" = "Apple M3 Pro"
    "gpu-core-count" = 18
    "PerformanceStatistics" = {"Alloc system memory"=2147483648,"Device Utilization %"=37,"In use system memory"=1073741824,"Renderer Utilization %"=35,"Tiler Utilization %"=12}
  }
"#;
        let gpus = parse_ioaccelerator_gpus(sample);
        assert_eq!(gpus.len(), 1);
        assert_eq!(gpus[0].name, "Apple M3 Pro");
        assert_eq!(gpus[0].usage_pct, 37.0);
        assert_eq!(gpus[0].renderer_pct, 35.0);
        assert_eq!(gpus[0].cores, 18);
        assert_eq!(gpus[0].mem_used_mb, 1024.0);
        assert_eq!(
            parse_iouserclient_creator_pid("pid 1234, WindowServer"),
            Some(1234)
        );
    }

    #[test]
    fn local_gpu_collector_smoke() {
        let mut c = GpuCollector::new();
        let _info = c.info();
        let metrics = c.collect();
        for g in &metrics {
            assert!(!g.id.is_empty());
            assert!(!g.name.is_empty());
            assert!((0.0..=100.0).contains(&g.usage_pct));
        }
    }
}
