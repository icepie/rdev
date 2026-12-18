use std::collections::VecDeque;
use std::path::PathBuf;
use std::sync::{Arc, Mutex};
use std::time::SystemTime;

use serde::{Deserialize, Serialize};
use tokio::sync::watch;

#[cfg(feature = "gui")]
mod app;
pub mod scheme;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ConnectionState {
    Disconnected,
    Connecting,
    Connected,
    Reconnecting,
    Replaced,
}

impl ConnectionState {
    pub fn label(self) -> &'static str {
        match self {
            Self::Disconnected => "未连接",
            Self::Connecting => "连接中…",
            Self::Connected => "已连接",
            Self::Reconnecting => "重连中…",
            Self::Replaced => "连接已被其他实例替换",
        }
    }
}

#[derive(Debug, Clone)]
pub struct ClientStatusSnapshot {
    pub state: ConnectionState,
    pub server_url: String,
    pub active_endpoint: String,
    pub transport_kind: String,
    pub client_id: String,
    pub display_name: String,
    pub ssh_port: String,
    pub http_host: String,
    pub last_error: String,
    pub desktop_enabled: bool,
}

impl Default for ClientStatusSnapshot {
    fn default() -> Self {
        Self {
            state: ConnectionState::Disconnected,
            server_url: String::new(),
            active_endpoint: String::new(),
            transport_kind: String::new(),
            client_id: String::new(),
            display_name: String::new(),
            ssh_port: String::new(),
            http_host: String::new(),
            last_error: String::new(),
            desktop_enabled: true,
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(default)]
pub struct SavedConfig {
    pub server_url: String,
    pub client_id: String,
    pub display_name: String,
    pub remember_password: bool,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub password: String,
    pub shell: String,
    pub auto_update: bool,
    pub auto_connect: bool,
    pub theme: String,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub trusted_servers: Vec<String>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub recent_servers: Vec<String>,
}

impl Default for SavedConfig {
    fn default() -> Self {
        Self {
            server_url: String::new(),
            client_id: String::new(),
            display_name: String::new(),
            remember_password: false,
            password: String::new(),
            shell: String::new(),
            auto_update: true,
            auto_connect: false,
            theme: "system".to_string(),
            trusted_servers: Vec::new(),
            recent_servers: Vec::new(),
        }
    }
}

pub fn config_path() -> Option<PathBuf> {
    #[cfg(windows)]
    {
        if let Ok(appdata) = std::env::var("APPDATA") {
            if !appdata.trim().is_empty() {
                return Some(PathBuf::from(appdata).join("rdev").join("client-ui.json"));
            }
        }
    }
    #[cfg(target_os = "macos")]
    {
        if let Ok(home) = std::env::var("HOME") {
            if !home.trim().is_empty() {
                return Some(
                    PathBuf::from(home)
                        .join("Library")
                        .join("Application Support")
                        .join("rdev")
                        .join("client-ui.json"),
                );
            }
        }
    }
    if let Ok(xdg) = std::env::var("XDG_CONFIG_HOME") {
        if !xdg.trim().is_empty() {
            return Some(PathBuf::from(xdg).join("rdev").join("client-ui.json"));
        }
    }
    let home = std::env::var("HOME").ok()?;
    if home.trim().is_empty() {
        return None;
    }
    Some(
        PathBuf::from(home)
            .join(".config")
            .join("rdev")
            .join("client-ui.json"),
    )
}

pub fn load_saved_config() -> SavedConfig {
    let Some(path) = config_path() else {
        return SavedConfig::default();
    };
    let Ok(raw) = std::fs::read_to_string(path) else {
        return SavedConfig::default();
    };
    let mut cfg: SavedConfig = serde_json::from_str(&raw).unwrap_or_default();
    if cfg.theme != "light" && cfg.theme != "dark" && cfg.theme != "system" {
        cfg.theme = "system".to_string();
    }
    cfg
}

pub fn save_config(mut cfg: SavedConfig) -> anyhow::Result<()> {
    if !cfg.remember_password {
        cfg.password.clear();
    }
    let path = config_path().ok_or_else(|| anyhow::anyhow!("unable to determine config path"))?;
    if let Some(parent) = path.parent() {
        std::fs::create_dir_all(parent)?;
    }
    let data = serde_json::to_string_pretty(&cfg)?;
    let tmp = path.with_extension("json.tmp");
    std::fs::write(&tmp, data)?;
    std::fs::rename(tmp, path)?;
    Ok(())
}

pub fn normalize_server_list(raw: &str) -> String {
    raw.split(',')
        .filter_map(|part| {
            let mut u = part.trim().to_string();
            if u.is_empty() {
                return None;
            }
            for scheme in ["tcp", "kcp", "udp", "ws", "wss", "http", "https"] {
                let triple = format!("{scheme}:///");
                if u.starts_with(&triple) {
                    let rest = u[format!("{scheme}://").len()..].trim_start_matches('/');
                    u = format!("{scheme}://{rest}");
                }
            }
            if !u.contains("://") {
                u = format!("tcp://{u}");
            }
            Some(u)
        })
        .collect::<Vec<_>>()
        .join(",")
}

pub fn is_trusted_server(trusted: &[String], server_url: &str) -> bool {
    let want = normalize_server_list(server_url);
    if want.is_empty() {
        return false;
    }
    trusted
        .iter()
        .any(|s| normalize_server_list(s).eq_ignore_ascii_case(&want))
}

pub fn remember_trusted_server(cfg: &mut SavedConfig, server_url: &str) {
    let norm = normalize_server_list(server_url);
    if norm.is_empty() {
        return;
    }
    if !is_trusted_server(&cfg.trusted_servers, &norm) {
        cfg.trusted_servers.push(norm.clone());
    }
    let mut recent = vec![norm.clone()];
    for item in &cfg.recent_servers {
        if !normalize_server_list(item).eq_ignore_ascii_case(&norm) {
            recent.push(item.clone());
        }
        if recent.len() >= 8 {
            break;
        }
    }
    cfg.recent_servers = recent;
}

#[derive(Debug, Clone)]
pub struct LogEntry {
    pub time: SystemTime,
    pub level: String,
    pub text: String,
}

#[derive(Clone)]
pub struct LogRing {
    inner: Arc<Mutex<LogRingInner>>,
}

struct LogRingInner {
    max_lines: usize,
    entries: VecDeque<LogEntry>,
    on_append: Option<Arc<dyn Fn() + Send + Sync>>,
}

impl LogRing {
    pub fn new(max_lines: usize) -> Self {
        Self {
            inner: Arc::new(Mutex::new(LogRingInner {
                max_lines: max_lines.max(64),
                entries: VecDeque::with_capacity(256),
                on_append: None,
            })),
        }
    }

    pub fn set_on_append(&self, cb: Arc<dyn Fn() + Send + Sync>) {
        if let Ok(mut guard) = self.inner.lock() {
            guard.on_append = Some(cb);
        }
    }

    pub fn push(&self, level: &str, text: String) {
        let cb = {
            let Ok(mut guard) = self.inner.lock() else {
                return;
            };
            guard.entries.push_back(LogEntry {
                time: SystemTime::now(),
                level: level.to_string(),
                text,
            });
            while guard.entries.len() > guard.max_lines {
                guard.entries.pop_front();
            }
            guard.on_append.clone()
        };
        if let Some(cb) = cb {
            cb();
        }
    }

    pub fn snapshot(&self) -> Vec<LogEntry> {
        self.inner
            .lock()
            .map(|g| g.entries.iter().cloned().collect())
            .unwrap_or_default()
    }

    pub fn clear(&self) {
        if let Ok(mut guard) = self.inner.lock() {
            guard.entries.clear();
        }
    }
}

pub fn supported() -> bool {
    cfg!(feature = "gui")
}

pub fn has_gui_environment() -> (bool, &'static str) {
    #[cfg(target_os = "linux")]
    {
        let wayland = std::env::var("WAYLAND_DISPLAY").unwrap_or_default();
        let display = std::env::var("DISPLAY").unwrap_or_default();
        if !wayland.trim().is_empty() || !display.trim().is_empty() {
            return (true, "");
        }
        (false, "no DISPLAY or WAYLAND_DISPLAY environment variable")
    }
    #[cfg(target_os = "macos")]
    {
        let ssh = !std::env::var("SSH_CONNECTION")
            .unwrap_or_default()
            .trim()
            .is_empty()
            || !std::env::var("SSH_TTY")
                .unwrap_or_default()
                .trim()
                .is_empty();
        let has_gui_term = !std::env::var("TERM_PROGRAM")
            .unwrap_or_default()
            .trim()
            .is_empty()
            || !std::env::var("Apple_PubSub_Socket_Render")
                .unwrap_or_default()
                .trim()
                .is_empty();
        if ssh && !has_gui_term {
            return (false, "headless SSH session on macOS");
        }
        if std::env::var("CI")
            .unwrap_or_default()
            .eq_ignore_ascii_case("true")
        {
            return (false, "CI environment");
        }
        return (true, "");
    }
    #[cfg(target_os = "windows")]
    {
        if std::env::var("CI")
            .unwrap_or_default()
            .eq_ignore_ascii_case("true")
        {
            return (false, "CI environment");
        }
        let session_name = std::env::var("SESSIONNAME").unwrap_or_default();
        if session_name.eq_ignore_ascii_case("Services") {
            return (false, "Windows service Session 0");
        }
        return (true, "");
    }
    #[cfg(not(any(target_os = "linux", target_os = "macos", target_os = "windows")))]
    {
        (false, "unsupported platform for desktop GUI")
    }
}

pub fn resolve_launch_mode(
    force_gui: bool,
    disable_gui: bool,
    has_scheme_arg: bool,
) -> (bool, &'static str) {
    if !supported() {
        return (false, "GUI feature not compiled into this binary");
    }
    if disable_gui {
        return (false, "--no-gui / RDEV_NO_GUI specified");
    }
    if force_gui || has_scheme_arg {
        return (true, "explicitly enabled");
    }
    has_gui_environment()
}

pub enum GuiCommand {
    Connect(Box<crate::config::Args>),
    Disconnect,
}

pub struct GuiLaunch {
    pub initial_args: crate::config::Args,
    pub server_explicit: bool,
    pub initial_scheme: Option<String>,
    pub cmd_tx: tokio::sync::mpsc::UnboundedSender<GuiCommand>,
    pub status_rx: watch::Receiver<ClientStatusSnapshot>,
    pub logs: LogRing,
}

#[cfg(feature = "gui")]
pub fn run(launch: GuiLaunch) -> anyhow::Result<()> {
    app::run(launch)
}

#[cfg(not(feature = "gui"))]
pub fn run(_launch: GuiLaunch) -> anyhow::Result<()> {
    anyhow::bail!("GUI feature is not compiled into this binary")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn resolve_launch_mode_respects_no_gui() {
        let (use_gui, _) = resolve_launch_mode(false, true, false);
        assert!(!use_gui);
    }

    #[test]
    fn trusted_servers_dedup_and_match() {
        let mut cfg = SavedConfig::default();
        remember_trusted_server(&mut cfg, "wss://rdev.example.com");
        assert!(is_trusted_server(
            &cfg.trusted_servers,
            "wss://rdev.example.com"
        ));
        assert!(!is_trusted_server(
            &cfg.trusted_servers,
            "wss://other.example.com"
        ));
    }

    #[test]
    fn log_ring_bounds_entries() {
        let ring = LogRing::new(64);
        for i in 0..80 {
            ring.push("INFO", format!("msg {i}"));
        }
        let snap = ring.snapshot();
        assert_eq!(snap.len(), 64);
        assert_eq!(snap.last().unwrap().text, "msg 79");
    }
}
