//! Platform-native screen capture, input injection, and clipboard helpers for Airhand.
//! Adapted from AuroraOps `client-rs/src/desktop.rs`.

mod clipboard;
#[cfg(target_os = "linux")]
mod linux_x11;
#[cfg(target_os = "macos")]
mod macos_cg;
#[cfg(target_os = "windows")]
mod windows_gdi;

pub(crate) use clipboard::{read_host_clipboard, write_host_clipboard};
#[cfg(target_os = "linux")]
pub(crate) use linux_x11::RawDesktopBackend;
#[cfg(target_os = "macos")]
pub(crate) use macos_cg::RawDesktopBackend;
#[cfg(target_os = "windows")]
pub(crate) use windows_gdi::RawDesktopBackend;

use serde::{Deserialize, Serialize};
use std::collections::HashMap;

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub struct DesktopSource {
    pub id: String,
    pub label: String,
    pub kind: String,
    pub backend: String,
    #[serde(default)]
    pub width: i32,
    #[serde(default)]
    pub height: i32,
    #[serde(default)]
    pub primary: bool,
}

#[derive(Debug, Clone, Deserialize, Default)]
#[serde(rename_all = "camelCase")]
pub(crate) struct DesktopInputEvent {
    #[serde(rename = "type", default)]
    pub(crate) ev_type: String,
    #[serde(default)]
    pub(crate) x: i32,
    #[serde(default)]
    pub(crate) y: i32,
    #[serde(default)]
    pub(crate) button: i32,
    #[serde(default)]
    pub(crate) delta_x: f64,
    #[serde(default)]
    pub(crate) delta_y: f64,
    #[serde(default)]
    pub(crate) key: String,
    #[serde(default)]
    pub(crate) code: String,
    #[serde(default)]
    #[allow(dead_code)]
    pub(crate) text: String,
}

/// Tracks held keyboard keys and mouse buttons so blur (`release_all`) or
/// session disconnect automatically releases every held input (non-modifiers
/// before modifiers, then mouse buttons) to prevent stuck keys.
#[derive(Debug, Default)]
#[cfg_attr(
    not(any(target_os = "linux", target_os = "windows", target_os = "macos")),
    allow(dead_code)
)]
struct HeldInputTracker {
    held_keys: HashMap<String, DesktopInputEvent>,
    held_buttons: HashMap<i32, DesktopInputEvent>,
}

#[cfg_attr(
    not(any(target_os = "linux", target_os = "windows", target_os = "macos")),
    allow(dead_code)
)]
impl HeldInputTracker {
    fn key_identity(ev: &DesktopInputEvent) -> String {
        if !ev.code.is_empty() && ev.code != "Unidentified" {
            return ev.code.clone();
        }
        if ev.key.len() == 1 && ev.key.as_bytes()[0].is_ascii_lowercase() {
            return ev.key.to_ascii_uppercase();
        }
        ev.key.clone()
    }

    fn is_modifier(id: &str) -> bool {
        matches!(
            id,
            "ShiftLeft"
                | "ShiftRight"
                | "Shift"
                | "ControlLeft"
                | "ControlRight"
                | "Control"
                | "AltLeft"
                | "AltRight"
                | "Alt"
                | "AltGraph"
                | "MetaLeft"
                | "MetaRight"
                | "Meta"
                | "OSLeft"
                | "OSRight"
        )
    }

    fn record(&mut self, ev: &DesktopInputEvent) {
        match ev.ev_type.as_str() {
            "key_down" => {
                let id = Self::key_identity(ev);
                if !id.is_empty() {
                    self.held_keys.insert(id, ev.clone());
                }
            }
            "key_up" => {
                let id = Self::key_identity(ev);
                self.held_keys.remove(&id);
            }
            "mouse_down" => {
                self.held_buttons.insert(ev.button, ev.clone());
            }
            "mouse_up" => {
                self.held_buttons.remove(&ev.button);
            }
            _ => {}
        }
    }

    fn drain_release_events(&mut self) -> Vec<DesktopInputEvent> {
        let mut out = Vec::with_capacity(self.held_keys.len() + self.held_buttons.len());
        for want_modifier in [false, true] {
            for (id, ev) in &self.held_keys {
                if Self::is_modifier(id) == want_modifier {
                    let mut up = ev.clone();
                    up.ev_type = "key_up".to_string();
                    out.push(up);
                }
            }
        }
        for ev in self.held_buttons.values() {
            let mut up = ev.clone();
            up.ev_type = "mouse_up".to_string();
            out.push(up);
        }
        self.held_keys.clear();
        self.held_buttons.clear();
        out
    }
}

#[cfg(any(target_os = "linux", target_os = "windows"))]
fn parallel_bgrx_to_rgb(src: &[u8], dst: &mut [u8], pixels: usize) {
    const PARALLEL_PIXEL_THRESHOLD: usize = 512 * 512;
    let max_pixels = pixels.min(src.len() / 4).min(dst.len() / 3);
    if max_pixels == 0 {
        return;
    }
    let workers = std::thread::available_parallelism()
        .map(|n| n.get())
        .unwrap_or(1)
        .min(16);
    if workers <= 1 || max_pixels < PARALLEL_PIXEL_THRESHOLD {
        for (s, d) in src[..max_pixels * 4]
            .chunks_exact(4)
            .zip(dst[..max_pixels * 3].chunks_exact_mut(3))
        {
            d[0] = s[2];
            d[1] = s[1];
            d[2] = s[0];
        }
        return;
    }
    let pixels_per_worker = max_pixels.div_ceil(workers);
    std::thread::scope(|scope| {
        for (chunk_idx, dst_chunk) in dst[..max_pixels * 3]
            .chunks_mut(pixels_per_worker * 3)
            .enumerate()
        {
            let start_px = chunk_idx * pixels_per_worker;
            let count_px = dst_chunk.len() / 3;
            let src_chunk = &src[start_px * 4..(start_px + count_px) * 4];
            scope.spawn(move || {
                for (s, d) in src_chunk.chunks_exact(4).zip(dst_chunk.chunks_exact_mut(3)) {
                    d[0] = s[2];
                    d[1] = s[1];
                    d[2] = s[0];
                }
            });
        }
    });
}
