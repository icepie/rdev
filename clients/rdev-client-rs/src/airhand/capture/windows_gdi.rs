use super::{parallel_bgrx_to_rgb, DesktopInputEvent, DesktopSource, HeldInputTracker};
use image::RgbImage;
use windows_sys::Win32::Graphics::Gdi::{
    BitBlt, CreateCompatibleBitmap, CreateCompatibleDC, DeleteDC, DeleteObject, GetDC, GetDIBits,
    ReleaseDC, SelectObject, BITMAPINFO, BITMAPINFOHEADER, BI_RGB, DIB_RGB_COLORS, SRCCOPY,
};
use windows_sys::Win32::System::StationsAndDesktops::{
    CloseDesktop, OpenInputDesktop, SetThreadDesktop, HDESK,
};
use windows_sys::Win32::UI::Input::KeyboardAndMouse::{
    SendInput, INPUT, INPUT_0, INPUT_KEYBOARD, INPUT_MOUSE, KEYBDINPUT, KEYEVENTF_KEYUP,
    MOUSEEVENTF_ABSOLUTE, MOUSEEVENTF_HWHEEL, MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP,
    MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP, MOUSEEVENTF_MOVE, MOUSEEVENTF_RIGHTDOWN,
    MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_VIRTUALDESK, MOUSEEVENTF_WHEEL, MOUSEINPUT,
};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    GetSystemMetrics, SM_CXVIRTUALSCREEN, SM_CYVIRTUALSCREEN, SM_XVIRTUALSCREEN, SM_YVIRTUALSCREEN,
};

const DESKTOP_CAPTURE_ACCESS: u32 = 0x01FF;

pub(super) struct InputDesktopGuard(HDESK);

impl Drop for InputDesktopGuard {
    fn drop(&mut self) {
        unsafe {
            if !self.0.is_null() {
                CloseDesktop(self.0);
            }
        }
    }
}

fn attach_thread_to_input_desktop() -> Option<InputDesktopGuard> {
    unsafe {
        let desktop = OpenInputDesktop(0, 0, DESKTOP_CAPTURE_ACCESS);
        if desktop.is_null() {
            return None;
        }
        let _ = SetThreadDesktop(desktop);
        Some(InputDesktopGuard(desktop))
    }
}

pub(super) fn attach_input_desktop_pub() -> Option<InputDesktopGuard> {
    attach_thread_to_input_desktop()
}

pub(super) fn virtual_rect_pub() -> (i32, i32, i32, i32) {
    virtual_rect()
}

pub(super) fn capture_gdi_rgb_pub(x: i32, y: i32, w: i32, h: i32) -> anyhow::Result<RgbImage> {
    capture_gdi_rgb(x, y, w, h)
}

pub(super) fn apply_win_input_pub(vx: i32, vy: i32, vw: i32, vh: i32, ev: &DesktopInputEvent) {
    apply_win_input(vx, vy, vw, vh, ev);
}

fn virtual_rect() -> (i32, i32, i32, i32) {
    unsafe {
        let x = GetSystemMetrics(SM_XVIRTUALSCREEN);
        let y = GetSystemMetrics(SM_YVIRTUALSCREEN);
        let w = GetSystemMetrics(SM_CXVIRTUALSCREEN).max(1);
        let h = GetSystemMetrics(SM_CYVIRTUALSCREEN).max(1);
        (x, y, w, h)
    }
}

fn capture_gdi_rgb(x: i32, y: i32, w: i32, h: i32) -> anyhow::Result<RgbImage> {
    if w <= 0 || h <= 0 {
        anyhow::bail!("invalid GDI capture size");
    }
    unsafe {
        let hdc_screen = GetDC(std::ptr::null_mut());
        if hdc_screen.is_null() {
            anyhow::bail!("GetDC failed");
        }
        let hdc_mem = CreateCompatibleDC(hdc_screen);
        let hbm = CreateCompatibleBitmap(hdc_screen, w, h);
        let old = SelectObject(hdc_mem, hbm);
        let ok = BitBlt(hdc_mem, 0, 0, w, h, hdc_screen, x, y, SRCCOPY) != 0;
        let mut bi: BITMAPINFO = std::mem::zeroed();
        bi.bmiHeader.biSize = std::mem::size_of::<BITMAPINFOHEADER>() as u32;
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h; // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        let mut bgra = vec![0u8; (w as usize) * (h as usize) * 4];
        let rows = if ok {
            GetDIBits(
                hdc_mem,
                hbm,
                0,
                h as u32,
                bgra.as_mut_ptr() as *mut _,
                &mut bi,
                DIB_RGB_COLORS,
            )
        } else {
            0
        };
        SelectObject(hdc_mem, old);
        DeleteObject(hbm);
        DeleteDC(hdc_mem);
        ReleaseDC(std::ptr::null_mut(), hdc_screen);
        if rows <= 0 {
            anyhow::bail!("BitBlt/GetDIBits failed");
        }
        let pixels = (w as usize) * (h as usize);
        let mut rgb = vec![0u8; pixels * 3];
        parallel_bgrx_to_rgb(&bgra, &mut rgb, pixels);
        RgbImage::from_raw(w as u32, h as u32, rgb)
            .ok_or_else(|| anyhow::anyhow!("failed to construct RGB image"))
    }
}

fn apply_win_input(vx: i32, vy: i32, vw: i32, vh: i32, ev: &DesktopInputEvent) {
    let norm_x = (((ev.x as i64) * 65535) / (vw.max(2) as i64 - 1)).clamp(0, 65535) as i32;
    let norm_y = (((ev.y as i64) * 65535) / (vh.max(2) as i64 - 1)).clamp(0, 65535) as i32;
    let _ = (vx, vy);
    let send_mouse = |flags: u32, mouse_data: u32| {
        let input = INPUT {
            r#type: INPUT_MOUSE,
            Anonymous: INPUT_0 {
                mi: MOUSEINPUT {
                    dx: norm_x,
                    dy: norm_y,
                    mouseData: mouse_data,
                    dwFlags: flags | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK,
                    time: 0,
                    dwExtraInfo: 0,
                },
            },
        };
        unsafe {
            SendInput(1, &input, std::mem::size_of::<INPUT>() as i32);
        }
    };
    const MOUSEEVENTF_XDOWN: u32 = 0x0080;
    const MOUSEEVENTF_XUP: u32 = 0x0100;
    const KEYEVENTF_EXTENDEDKEY: u32 = 0x0001;
    const KEYEVENTF_UNICODE: u32 = 0x0004;

    match ev.ev_type.as_str() {
        "mouse_move" => send_mouse(MOUSEEVENTF_MOVE, 0),
        "mouse_down" => match ev.button {
            1 => send_mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_MIDDLEDOWN, 0),
            2 => send_mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_RIGHTDOWN, 0),
            3 => send_mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_XDOWN, 1),
            4 => send_mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_XDOWN, 2),
            _ => send_mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_LEFTDOWN, 0),
        },
        "mouse_up" => match ev.button {
            1 => send_mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_MIDDLEUP, 0),
            2 => send_mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_RIGHTUP, 0),
            3 => send_mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_XUP, 1),
            4 => send_mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_XUP, 2),
            _ => send_mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_LEFTUP, 0),
        },
        "wheel" => {
            if ev.delta_y != 0.0 {
                let raw = (-ev.delta_y * 1.2).round() as i32;
                let delta = if raw == 0 {
                    if ev.delta_y < 0.0 {
                        30
                    } else {
                        -30
                    }
                } else {
                    raw.clamp(-600, 600)
                };
                send_mouse(MOUSEEVENTF_WHEEL, delta as u32);
            }
            if ev.delta_x != 0.0 {
                let raw = (ev.delta_x * 1.2).round() as i32;
                let delta = if raw == 0 {
                    if ev.delta_x > 0.0 {
                        30
                    } else {
                        -30
                    }
                } else {
                    raw.clamp(-600, 600)
                };
                send_mouse(MOUSEEVENTF_HWHEEL, delta as u32);
            }
        }
        "key_down" | "key_up" => {
            if let Some((vk, extended)) = win_vk(&ev.code, &ev.key) {
                let mut flags = if ev.ev_type == "key_up" {
                    KEYEVENTF_KEYUP
                } else {
                    0
                };
                if extended {
                    flags |= KEYEVENTF_EXTENDEDKEY;
                }
                let input = INPUT {
                    r#type: INPUT_KEYBOARD,
                    Anonymous: INPUT_0 {
                        ki: KEYBDINPUT {
                            wVk: vk,
                            wScan: 0,
                            dwFlags: flags,
                            time: 0,
                            dwExtraInfo: 0,
                        },
                    },
                };
                unsafe {
                    SendInput(1, &input, std::mem::size_of::<INPUT>() as i32);
                }
            }
        }
        "text" => {
            let mut inputs: Vec<INPUT> = Vec::new();
            for ch in ev.text.chars() {
                if ch == '\r' || ch == '\n' {
                    for flags in [0u32, KEYEVENTF_KEYUP] {
                        inputs.push(INPUT {
                            r#type: INPUT_KEYBOARD,
                            Anonymous: INPUT_0 {
                                ki: KEYBDINPUT {
                                    wVk: 0x0D,
                                    wScan: 0,
                                    dwFlags: flags,
                                    time: 0,
                                    dwExtraInfo: 0,
                                },
                            },
                        });
                    }
                    continue;
                }
                if ch == '\t' {
                    for flags in [0u32, KEYEVENTF_KEYUP] {
                        inputs.push(INPUT {
                            r#type: INPUT_KEYBOARD,
                            Anonymous: INPUT_0 {
                                ki: KEYBDINPUT {
                                    wVk: 0x09,
                                    wScan: 0,
                                    dwFlags: flags,
                                    time: 0,
                                    dwExtraInfo: 0,
                                },
                            },
                        });
                    }
                    continue;
                }
                if ch.is_control() {
                    continue;
                }
                let mut buf = [0u16; 2];
                for &unit in ch.encode_utf16(&mut buf).iter() {
                    for flags in [KEYEVENTF_UNICODE, KEYEVENTF_UNICODE | KEYEVENTF_KEYUP] {
                        inputs.push(INPUT {
                            r#type: INPUT_KEYBOARD,
                            Anonymous: INPUT_0 {
                                ki: KEYBDINPUT {
                                    wVk: 0,
                                    wScan: unit,
                                    dwFlags: flags,
                                    time: 0,
                                    dwExtraInfo: 0,
                                },
                            },
                        });
                    }
                }
            }
            if !inputs.is_empty() {
                unsafe {
                    SendInput(
                        inputs.len() as u32,
                        inputs.as_ptr(),
                        std::mem::size_of::<INPUT>() as i32,
                    );
                }
            }
        }
        _ => {}
    }
}

fn win_vk(code: &str, key: &str) -> Option<(u16, bool)> {
    if let Some(rest) = code.strip_prefix("Key") {
        let b = rest.as_bytes().first().copied()?;
        if b.is_ascii_uppercase() {
            return Some((b as u16, false));
        }
    }
    if let Some(rest) = code.strip_prefix("Digit") {
        let b = rest.as_bytes().first().copied()?;
        if b.is_ascii_digit() {
            return Some((b as u16, false));
        }
    }
    let res = match code {
        "Backspace" => (0x08, false),
        "Tab" => (0x09, false),
        "Enter" => (0x0D, false),
        "NumpadEnter" => (0x0D, true),
        "ShiftLeft" => (0xA0, false),
        "ShiftRight" => (0xA1, true),
        "ControlLeft" => (0xA2, false),
        "ControlRight" => (0xA3, true),
        "AltLeft" => (0xA4, false),
        "AltRight" => (0xA5, true),
        "CapsLock" => (0x14, false),
        "Escape" => (0x1B, false),
        "Space" => (0x20, false),
        "PageUp" => (0x21, true),
        "PageDown" => (0x22, true),
        "End" => (0x23, true),
        "Home" => (0x24, true),
        "ArrowLeft" => (0x25, true),
        "ArrowUp" => (0x26, true),
        "ArrowRight" => (0x27, true),
        "ArrowDown" => (0x28, true),
        "Insert" => (0x2D, true),
        "Delete" => (0x2E, true),
        "MetaLeft" | "OSLeft" => (0x5B, true),
        "MetaRight" | "OSRight" => (0x5C, true),
        "ContextMenu" => (0x5D, true),
        "F1" => (0x70, false),
        "F2" => (0x71, false),
        "F3" => (0x72, false),
        "F4" => (0x73, false),
        "F5" => (0x74, false),
        "F6" => (0x75, false),
        "F7" => (0x76, false),
        "F8" => (0x77, false),
        "F9" => (0x78, false),
        "F10" => (0x79, false),
        "F11" => (0x7A, false),
        "F12" => (0x7B, false),
        "Semicolon" => (0xBA, false),
        "Equal" => (0xBB, false),
        "Comma" => (0xBC, false),
        "Minus" => (0xBD, false),
        "Period" => (0xBE, false),
        "Slash" => (0xBF, false),
        "Backquote" => (0xC0, false),
        "BracketLeft" => (0xDB, false),
        "Backslash" => (0xDC, false),
        "BracketRight" => (0xDD, false),
        "Quote" => (0xDE, false),
        _ => {
            if key.len() == 1 {
                let b = key.as_bytes()[0].to_ascii_uppercase();
                if b.is_ascii_alphanumeric() {
                    return Some((b as u16, false));
                }
            }
            return None;
        }
    };
    Some(res)
}

pub(crate) struct RawDesktopBackend {
    sources: Vec<DesktopSource>,
    held: HeldInputTracker,
}

impl RawDesktopBackend {
    pub(crate) fn open() -> anyhow::Result<Self> {
        let (_x, _y, w, h) = virtual_rect_pub();
        let sources = vec![DesktopSource {
            id: "auto".into(),
            label: format!("主屏幕 ({w}x{h})"),
            kind: "screen".into(),
            backend: "win32-gdi".into(),
            width: w,
            height: h,
            primary: true,
        }];
        Ok(Self {
            sources,
            held: HeldInputTracker::default(),
        })
    }

    pub(crate) fn sources(&self) -> &[DesktopSource] {
        &self.sources
    }

    pub(crate) fn capture_rgb(
        &self,
        _source: &str,
    ) -> anyhow::Result<(RgbImage, (i32, i32, i32, i32))> {
        let _guard = attach_input_desktop_pub();
        let (x, y, w, h) = virtual_rect_pub();
        let img = capture_gdi_rgb_pub(x, y, w, h)?;
        Ok((img, (x, y, w, h)))
    }

    pub(crate) fn inject_input(&mut self, bounds: (i32, i32, i32, i32), ev: &DesktopInputEvent) {
        let _guard = attach_input_desktop_pub();
        if ev.ev_type == "release_all" {
            for rel in self.held.drain_release_events() {
                apply_win_input_pub(bounds.0, bounds.1, bounds.2, bounds.3, &rel);
            }
            return;
        }
        self.held.record(ev);
        apply_win_input_pub(bounds.0, bounds.1, bounds.2, bounds.3, ev);
    }

    pub(crate) fn release_all(&mut self, bounds: (i32, i32, i32, i32)) {
        let ev = DesktopInputEvent {
            ev_type: "release_all".into(),
            ..Default::default()
        };
        self.inject_input(bounds, &ev);
    }
}
