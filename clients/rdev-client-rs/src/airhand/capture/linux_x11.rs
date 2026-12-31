use super::{parallel_bgrx_to_rgb, DesktopInputEvent, DesktopSource, HeldInputTracker};
use image::RgbImage;
use std::collections::HashMap;
use std::path::PathBuf;
use x11rb::connection::Connection;
use x11rb::protocol::randr::ConnectionExt as RandrExt;
use x11rb::protocol::xproto::{
    ConnectionExt as XprotoExt, ImageFormat, ImageOrder, Screen, Visualtype,
};
use x11rb::protocol::xtest::ConnectionExt as XtestExt;
use x11rb::rust_connection::RustConnection;

#[derive(Clone, Copy)]
struct CaptureRect {
    x: i16,
    y: i16,
    w: u16,
    h: u16,
}

pub fn detect_display_env() -> (Option<String>, Option<PathBuf>) {
    let display = std::env::var("DISPLAY")
        .ok()
        .filter(|s| !s.trim().is_empty())
        .or_else(scan_x11_socket);
    let xauth = std::env::var_os("XAUTHORITY")
        .map(PathBuf::from)
        .filter(|p| p.is_file())
        .or_else(find_xauthority);
    (display, xauth)
}

fn scan_x11_socket() -> Option<String> {
    let entries = std::fs::read_dir("/tmp/.X11-unix").ok()?;
    let mut displays: Vec<u16> = entries
        .filter_map(Result::ok)
        .filter_map(|e| {
            let name = e.file_name().to_string_lossy().into_owned();
            name.strip_prefix('X')?.parse::<u16>().ok()
        })
        .collect();
    displays.sort();
    displays.first().map(|d| format!(":{d}"))
}

fn find_xauthority() -> Option<PathBuf> {
    let mut candidates = Vec::new();
    if let Some(home) = std::env::var_os("HOME") {
        candidates.push(PathBuf::from(home).join(".Xauthority"));
    }
    if let Ok(entries) = std::fs::read_dir("/home") {
        for entry in entries.filter_map(Result::ok) {
            candidates.push(entry.path().join(".Xauthority"));
        }
    }
    candidates.push(PathBuf::from("/root/.Xauthority"));
    candidates.into_iter().find(|p| {
        std::fs::metadata(p)
            .map(|m| m.is_file() && m.len() > 0)
            .unwrap_or(false)
    })
}

pub(super) fn connect_x11_pub() -> anyhow::Result<(RustConnection, usize, String)> {
    connect_x11()
}

pub(super) fn find_root_visual_pub(screen: &Screen) -> Option<Visualtype> {
    find_root_visual(screen)
}

#[allow(clippy::type_complexity)]
pub(super) fn enumerate_sources_pub(
    conn: &RustConnection,
    screen: &Screen,
    disp: &str,
) -> (Vec<DesktopSource>, HashMap<String, (i16, i16, u16, u16)>) {
    let (sources, rects) = enumerate_sources(conn, screen, disp);
    let mapped = rects
        .into_iter()
        .map(|(k, r)| (k, (r.x, r.y, r.w, r.h)))
        .collect();
    (sources, mapped)
}

pub(super) fn capture_x11_rgb_pub(
    conn: &RustConnection,
    screen: &Screen,
    visual: &Visualtype,
    rect: (i16, i16, u16, u16),
) -> anyhow::Result<RgbImage> {
    capture_x11_rgb(
        conn,
        screen,
        visual,
        CaptureRect {
            x: rect.0,
            y: rect.1,
            w: rect.2,
            h: rect.3,
        },
    )
}

pub(super) fn apply_xtest_input_pub(
    conn: &RustConnection,
    root: u32,
    rect: (i16, i16, u16, u16),
    ev: &DesktopInputEvent,
) {
    apply_xtest_input(
        conn,
        root,
        CaptureRect {
            x: rect.0,
            y: rect.1,
            w: rect.2,
            h: rect.3,
        },
        ev,
    );
}

fn connect_x11() -> anyhow::Result<(RustConnection, usize, String)> {
    let (display, xauth) = detect_display_env();
    if let Some(ref d) = display {
        if std::env::var_os("DISPLAY").is_none() {
            std::env::set_var("DISPLAY", d);
        }
    }
    if let Some(ref xa) = xauth {
        if std::env::var_os("XAUTHORITY").is_none() {
            std::env::set_var("XAUTHORITY", xa);
        }
    }
    let disp_str = display.clone().unwrap_or_else(|| ":0".to_string());
    let (conn, screen_num) = RustConnection::connect(Some(disp_str.as_str()))
        .or_else(|_| RustConnection::connect(None))?;
    Ok((conn, screen_num, disp_str))
}

fn find_root_visual(screen: &Screen) -> Option<Visualtype> {
    for depth in &screen.allowed_depths {
        for vis in &depth.visuals {
            if vis.visual_id == screen.root_visual {
                return Some(*vis);
            }
        }
    }
    None
}

fn enumerate_sources(
    conn: &RustConnection,
    screen: &Screen,
    disp: &str,
) -> (Vec<DesktopSource>, HashMap<String, CaptureRect>) {
    let full = CaptureRect {
        x: 0,
        y: 0,
        w: screen.width_in_pixels,
        h: screen.height_in_pixels,
    };
    let mut sources = vec![
        DesktopSource {
            id: "auto".into(),
            label: "自动".into(),
            kind: "screen".into(),
            backend: "x11".into(),
            width: full.w as i32,
            height: full.h as i32,
            primary: true,
        },
        DesktopSource {
            id: "screen:all".into(),
            label: format!("全部屏幕 ({disp})"),
            kind: "screen".into(),
            backend: "x11".into(),
            width: full.w as i32,
            height: full.h as i32,
            primary: true,
        },
    ];
    let mut rects = HashMap::new();
    rects.insert("auto".into(), full);
    rects.insert("".into(), full);
    rects.insert("screen:all".into(), full);

    if let Ok(cookie) = conn.randr_get_monitors(screen.root, true) {
        if let Ok(reply) = cookie.reply() {
            for (idx, m) in reply.monitors.iter().enumerate() {
                if m.width == 0 || m.height == 0 {
                    continue;
                }
                let id = format!("monitor:{idx}");
                let label = if m.primary {
                    format!("显示器 {} ({}x{}, 主屏)", idx + 1, m.width, m.height)
                } else {
                    format!("显示器 {} ({}x{})", idx + 1, m.width, m.height)
                };
                let rect = CaptureRect {
                    x: m.x,
                    y: m.y,
                    w: m.width,
                    h: m.height,
                };
                rects.insert(id.clone(), rect);
                sources.push(DesktopSource {
                    id,
                    label,
                    kind: "monitor".into(),
                    backend: "x11-randr".into(),
                    width: m.width as i32,
                    height: m.height as i32,
                    primary: m.primary,
                });
            }
        }
    }
    (sources, rects)
}

fn channel_shift_and_max(mask: u32) -> (u32, u32) {
    if mask == 0 {
        return (0, 255);
    }
    let shift = mask.trailing_zeros();
    let max = mask >> shift;
    (shift, max.max(1))
}

fn capture_x11_rgb(
    conn: &RustConnection,
    screen: &Screen,
    visual: &Visualtype,
    rect: CaptureRect,
) -> anyhow::Result<RgbImage> {
    let reply = conn
        .get_image(
            ImageFormat::Z_PIXMAP,
            screen.root,
            rect.x,
            rect.y,
            rect.w,
            rect.h,
            u32::MAX,
        )?
        .reply()?;
    let data = &reply.data;
    let w = rect.w as usize;
    let h = rect.h as usize;
    let pixels = w * h;
    if pixels == 0 {
        anyhow::bail!("empty capture rect");
    }
    let bpp = data.len() / pixels;
    if !(2..=4).contains(&bpp) {
        anyhow::bail!("unsupported X11 bytes-per-pixel: {bpp}");
    }
    let msb = conn.setup().image_byte_order == ImageOrder::MSB_FIRST;
    let (r_shift, r_max) = channel_shift_and_max(visual.red_mask);
    let (g_shift, g_max) = channel_shift_and_max(visual.green_mask);
    let (b_shift, b_max) = channel_shift_and_max(visual.blue_mask);
    let fast_bgrx = !msb
        && bpp == 4
        && visual.red_mask == 0x00ff0000
        && visual.green_mask == 0x0000ff00
        && visual.blue_mask == 0x000000ff;

    let mut rgb = vec![0u8; pixels * 3];
    if fast_bgrx {
        parallel_bgrx_to_rgb(data, &mut rgb, pixels);
    } else {
        for i in 0..pixels {
            let s = i * bpp;
            let v = match (bpp, msb) {
                (4, false) => u32::from_le_bytes([data[s], data[s + 1], data[s + 2], data[s + 3]]),
                (4, true) => u32::from_be_bytes([data[s], data[s + 1], data[s + 2], data[s + 3]]),
                (3, false) => {
                    (data[s] as u32) | ((data[s + 1] as u32) << 8) | ((data[s + 2] as u32) << 16)
                }
                (3, true) => {
                    ((data[s] as u32) << 16) | ((data[s + 1] as u32) << 8) | (data[s + 2] as u32)
                }
                (2, false) => u16::from_le_bytes([data[s], data[s + 1]]) as u32,
                (2, true) => u16::from_be_bytes([data[s], data[s + 1]]) as u32,
                _ => 0,
            };
            let d = i * 3;
            rgb[d] = (((v & visual.red_mask) >> r_shift) * 255 / r_max) as u8;
            rgb[d + 1] = (((v & visual.green_mask) >> g_shift) * 255 / g_max) as u8;
            rgb[d + 2] = (((v & visual.blue_mask) >> b_shift) * 255 / b_max) as u8;
        }
    }
    RgbImage::from_raw(rect.w as u32, rect.h as u32, rgb)
        .ok_or_else(|| anyhow::anyhow!("failed to construct RGB image"))
}

fn apply_xtest_input(conn: &RustConnection, root: u32, rect: CaptureRect, ev: &DesktopInputEvent) {
    let abs_x = (ev.x + rect.x as i32).clamp(i16::MIN as i32, i16::MAX as i32) as i16;
    let abs_y = (ev.y + rect.y as i32).clamp(i16::MIN as i32, i16::MAX as i32) as i16;
    const MOTION_NOTIFY: u8 = 6;
    const BUTTON_PRESS: u8 = 4;
    const BUTTON_RELEASE: u8 = 5;
    const KEY_PRESS: u8 = 2;
    const KEY_RELEASE: u8 = 3;
    const WHEEL_STEP: f64 = 60.0;

    while conn.poll_for_event().ok().flatten().is_some() {}

    static WHEEL_ACC: std::sync::OnceLock<std::sync::Mutex<(f64, f64)>> =
        std::sync::OnceLock::new();
    let wheel_acc = WHEEL_ACC.get_or_init(|| std::sync::Mutex::new((0.0, 0.0)));

    match ev.ev_type.as_str() {
        "mouse_move" => {
            let _ = conn.xtest_fake_input(MOTION_NOTIFY, 0, 0, root, abs_x, abs_y, 0);
        }
        "mouse_delta" => {
            let rx = ev.x.clamp(i16::MIN as i32, i16::MAX as i32) as i16;
            let ry = ev.y.clamp(i16::MIN as i32, i16::MAX as i32) as i16;
            let _ = conn.xtest_fake_input(MOTION_NOTIFY, 1, 0, root, rx, ry, 0);
        }
        "mouse_down" => {
            let btn = x11_button(ev.button);
            let _ = conn.xtest_fake_input(MOTION_NOTIFY, 0, 0, root, abs_x, abs_y, 0);
            let _ = conn.xtest_fake_input(BUTTON_PRESS, btn, 0, root, abs_x, abs_y, 0);
        }
        "mouse_up" => {
            let btn = x11_button(ev.button);
            let _ = conn.xtest_fake_input(MOTION_NOTIFY, 0, 0, root, abs_x, abs_y, 0);
            let _ = conn.xtest_fake_input(BUTTON_RELEASE, btn, 0, root, abs_x, abs_y, 0);
        }
        "wheel" => {
            if let Ok(mut acc) = wheel_acc.lock() {
                let add = |a: f64, d: f64| if a * d < 0.0 { d } else { a + d };
                if ev.delta_y != 0.0 {
                    let d = if ev.delta_y.abs() >= WHEEL_STEP {
                        ev.delta_y
                    } else {
                        ev.delta_y * 1.5
                    };
                    acc.1 = add(acc.1, d);
                    while acc.1.abs() >= WHEEL_STEP {
                        let btn = if acc.1 < 0.0 { 4 } else { 5 };
                        let _ = conn.xtest_fake_input(BUTTON_PRESS, btn, 0, root, abs_x, abs_y, 0);
                        let _ =
                            conn.xtest_fake_input(BUTTON_RELEASE, btn, 0, root, abs_x, abs_y, 0);
                        acc.1 -= WHEEL_STEP * acc.1.signum();
                    }
                }
                if ev.delta_x != 0.0 {
                    let d = if ev.delta_x.abs() >= WHEEL_STEP {
                        ev.delta_x
                    } else {
                        ev.delta_x * 1.5
                    };
                    acc.0 = add(acc.0, d);
                    while acc.0.abs() >= WHEEL_STEP {
                        let btn = if acc.0 < 0.0 { 6 } else { 7 };
                        let _ = conn.xtest_fake_input(BUTTON_PRESS, btn, 0, root, abs_x, abs_y, 0);
                        let _ =
                            conn.xtest_fake_input(BUTTON_RELEASE, btn, 0, root, abs_x, abs_y, 0);
                        acc.0 -= WHEEL_STEP * acc.0.signum();
                    }
                }
            }
        }
        "key_down" => {
            let kc = x11_keycode(&ev.code, &ev.key);
            if kc != 0 {
                let _ = conn.xtest_fake_input(KEY_PRESS, kc, 0, root, 0, 0, 0);
            }
        }
        "key_up" => {
            let kc = x11_keycode(&ev.code, &ev.key);
            if kc != 0 {
                let _ = conn.xtest_fake_input(KEY_RELEASE, kc, 0, root, 0, 0, 0);
            }
        }
        "text" => {
            const SHIFT_L: u8 = 50;
            for ch in ev.text.chars() {
                let (kc, shift) = match ch {
                    '\r' | '\n' => (36, false),
                    '\t' => (23, false),
                    ' ' => (65, false),
                    'a'..='z' => (x11_keycode("", &ch.to_string()), false),
                    'A'..='Z' => (x11_keycode("", &ch.to_string()), true),
                    '0'..='9' => (x11_keycode("", &ch.to_string()), false),
                    _ => (0, false),
                };
                if kc != 0 {
                    if shift {
                        let _ = conn.xtest_fake_input(KEY_PRESS, SHIFT_L, 0, root, 0, 0, 0);
                    }
                    let _ = conn.xtest_fake_input(KEY_PRESS, kc, 0, root, 0, 0, 0);
                    let _ = conn.xtest_fake_input(KEY_RELEASE, kc, 0, root, 0, 0, 0);
                    if shift {
                        let _ = conn.xtest_fake_input(KEY_RELEASE, SHIFT_L, 0, root, 0, 0, 0);
                    }
                }
            }
        }
        _ => {}
    }
    let _ = conn.flush();
}

fn x11_button(button: i32) -> u8 {
    match button {
        1 => 2,
        2 => 3,
        3 => 8,
        4 => 9,
        _ => 1,
    }
}

fn x11_keycode(code: &str, key: &str) -> u8 {
    let mut c = code.to_string();
    if (c.is_empty() || c == "Unidentified") && key.len() == 1 {
        let b = key.as_bytes()[0];
        if b.is_ascii_lowercase() {
            c = format!("Key{}", (b - b'a' + b'A') as char);
        } else if b.is_ascii_uppercase() {
            c = format!("Key{}", b as char);
        } else if b.is_ascii_digit() {
            c = format!("Digit{}", b as char);
        }
    }
    match c.as_str() {
        "KeyA" => 38,
        "KeyB" => 56,
        "KeyC" => 54,
        "KeyD" => 40,
        "KeyE" => 26,
        "KeyF" => 41,
        "KeyG" => 42,
        "KeyH" => 43,
        "KeyI" => 31,
        "KeyJ" => 44,
        "KeyK" => 45,
        "KeyL" => 46,
        "KeyM" => 58,
        "KeyN" => 57,
        "KeyO" => 32,
        "KeyP" => 33,
        "KeyQ" => 24,
        "KeyR" => 27,
        "KeyS" => 39,
        "KeyT" => 28,
        "KeyU" => 30,
        "KeyV" => 55,
        "KeyW" => 25,
        "KeyX" => 53,
        "KeyY" => 29,
        "KeyZ" => 52,
        "Digit1" => 10,
        "Digit2" => 11,
        "Digit3" => 12,
        "Digit4" => 13,
        "Digit5" => 14,
        "Digit6" => 15,
        "Digit7" => 16,
        "Digit8" => 17,
        "Digit9" => 18,
        "Digit0" => 19,
        "Escape" => 9,
        "Backspace" => 22,
        "Tab" => 23,
        "Enter" => 36,
        "NumpadEnter" => 104,
        "ControlLeft" => 37,
        "ShiftLeft" => 50,
        "ShiftRight" => 62,
        "AltLeft" => 64,
        "Space" => 65,
        "CapsLock" => 66,
        "F1" => 67,
        "F2" => 68,
        "F3" => 69,
        "F4" => 70,
        "F5" => 71,
        "F6" => 72,
        "F7" => 73,
        "F8" => 74,
        "F9" => 75,
        "F10" => 76,
        "F11" => 95,
        "F12" => 96,
        "Home" => 110,
        "ArrowUp" => 111,
        "PageUp" => 112,
        "ArrowLeft" => 113,
        "ArrowRight" => 114,
        "End" => 115,
        "ArrowDown" => 116,
        "PageDown" => 117,
        "Insert" => 118,
        "Delete" => 119,
        "MetaLeft" | "OSLeft" => 133,
        "MetaRight" | "OSRight" => 134,
        "ContextMenu" => 135,
        "NumLock" => 77,
        "ScrollLock" => 78,
        "IntlBackslash" => 94,
        "PrintScreen" => 107,
        "Pause" => 127,
        "ControlRight" => 105,
        "AltRight" => 108,
        "Minus" => 20,
        "Equal" => 21,
        "BracketLeft" => 34,
        "BracketRight" => 35,
        "Backslash" => 51,
        "Semicolon" => 47,
        "Quote" => 48,
        "Backquote" => 49,
        "Comma" => 59,
        "Period" => 60,
        "Slash" => 61,
        "Numpad0" => 90,
        "Numpad1" => 87,
        "Numpad2" => 88,
        "Numpad3" => 89,
        "Numpad4" => 83,
        "Numpad5" => 84,
        "Numpad6" => 85,
        "Numpad7" => 79,
        "Numpad8" => 80,
        "Numpad9" => 81,
        "NumpadAdd" => 86,
        "NumpadSubtract" => 82,
        "NumpadMultiply" => 63,
        "NumpadDivide" => 106,
        "NumpadDecimal" => 91,
        _ => 0,
    }
}

pub(crate) struct RawDesktopBackend {
    conn: x11rb::rust_connection::RustConnection,
    screen_num: usize,
    #[allow(dead_code)]
    disp: String,
    visual: x11rb::protocol::xproto::Visualtype,
    sources: Vec<DesktopSource>,
    rects: HashMap<String, (i16, i16, u16, u16)>,
    held: HeldInputTracker,
}

impl RawDesktopBackend {
    pub(crate) fn open() -> anyhow::Result<Self> {
        use x11rb::connection::Connection;
        let (conn, screen_num, disp) = connect_x11_pub()?;
        let screen = &conn.setup().roots[screen_num];
        let visual =
            find_root_visual_pub(screen).ok_or_else(|| anyhow::anyhow!("no root X11 visual"))?;
        let (sources, raw_rects) = enumerate_sources_pub(&conn, screen, &disp);
        let rects = raw_rects
            .into_iter()
            .map(|(k, r)| (k, (r.0, r.1, r.2, r.3)))
            .collect();
        Ok(Self {
            conn,
            screen_num,
            disp,
            visual,
            sources,
            rects,
            held: HeldInputTracker::default(),
        })
    }

    pub(crate) fn sources(&self) -> &[DesktopSource] {
        &self.sources
    }

    pub(crate) fn capture_rgb(
        &self,
        source: &str,
    ) -> anyhow::Result<(RgbImage, (i32, i32, i32, i32))> {
        use x11rb::connection::Connection;
        let screen = &self.conn.setup().roots[self.screen_num];
        let rect = self
            .rects
            .get(source)
            .or_else(|| self.rects.get("auto"))
            .copied()
            .unwrap_or((0, 0, screen.width_in_pixels, screen.height_in_pixels));
        let img = capture_x11_rgb_pub(&self.conn, screen, &self.visual, rect)?;
        Ok((
            img,
            (rect.0 as i32, rect.1 as i32, rect.2 as i32, rect.3 as i32),
        ))
    }

    pub(crate) fn inject_input(&mut self, bounds: (i32, i32, i32, i32), ev: &DesktopInputEvent) {
        use x11rb::connection::Connection;
        let screen = &self.conn.setup().roots[self.screen_num];
        let rect = (
            bounds.0 as i16,
            bounds.1 as i16,
            bounds.2 as u16,
            bounds.3 as u16,
        );
        if ev.ev_type == "release_all" {
            for rel in self.held.drain_release_events() {
                apply_xtest_input_pub(&self.conn, screen.root, rect, &rel);
            }
            return;
        }
        self.held.record(ev);
        apply_xtest_input_pub(&self.conn, screen.root, rect, ev);
    }

    pub(crate) fn release_all(&mut self, bounds: (i32, i32, i32, i32)) {
        let ev = DesktopInputEvent {
            ev_type: "release_all".into(),
            ..Default::default()
        };
        self.inject_input(bounds, &ev);
    }
}
