use super::{DesktopInputEvent, DesktopSource, HeldInputTracker};
use image::RgbImage;
use std::ffi::c_void;

#[repr(C)]
#[derive(Clone, Copy)]
struct CGPoint {
    x: f64,
    y: f64,
}
#[repr(C)]
#[derive(Clone, Copy)]
struct CGSize {
    width: f64,
    height: f64,
}
#[repr(C)]
#[derive(Clone, Copy)]
struct CGRect {
    origin: CGPoint,
    size: CGSize,
}

#[link(name = "CoreGraphics", kind = "framework")]
extern "C" {
    fn CGMainDisplayID() -> u32;
    fn CGDisplayBounds(display: u32) -> CGRect;
    fn CGDisplayCreateImage(display: u32) -> *mut c_void;
    fn CGImageGetWidth(image: *mut c_void) -> usize;
    fn CGImageGetHeight(image: *mut c_void) -> usize;
    fn CGImageGetBytesPerRow(image: *mut c_void) -> usize;
    fn CGImageGetDataProvider(image: *mut c_void) -> *mut c_void;
    fn CGDataProviderCopyData(provider: *mut c_void) -> *mut c_void;
    fn CGEventSourceCreate(state_id: i32) -> *mut c_void;
    fn CGEventSourceSetLocalEventsSuppressionInterval(source: *mut c_void, seconds: f64);
    fn CGEventCreateMouseEvent(
        source: *mut c_void,
        mouse_type: u32,
        pos: CGPoint,
        mouse_button: u32,
    ) -> *mut c_void;
    fn CGEventCreateScrollWheelEvent(
        source: *mut c_void,
        units: u32,
        wheel_count: u32,
        wheel1: i32,
        wheel2: i32,
    ) -> *mut c_void;
    fn CGEventCreateKeyboardEvent(
        source: *mut c_void,
        virtual_key: u16,
        key_down: bool,
    ) -> *mut c_void;
    fn CGEventKeyboardSetUnicodeString(
        event: *mut c_void,
        string_length: usize,
        unicode_string: *const u16,
    );
    fn CGEventSetFlags(event: *mut c_void, flags: u64);
    fn CGEventSetIntegerValueField(event: *mut c_void, field: u32, value: i64);
    fn CGEventPost(tap: u32, event: *mut c_void);
}
#[link(name = "CoreFoundation", kind = "framework")]
extern "C" {
    fn CFDataGetBytePtr(data: *mut c_void) -> *const u8;
    fn CFDataGetLength(data: *mut c_void) -> isize;
    fn CFRelease(cf: *mut c_void);
}

pub(super) fn capture_main_display_pub() -> anyhow::Result<(RgbImage, (f64, f64, f64, f64))> {
    let (img, r) = capture_main_display()?;
    Ok((img, (r.origin.x, r.origin.y, r.size.width, r.size.height)))
}

pub(super) fn apply_mac_input_pub(bounds: (i32, i32, i32, i32), ev: &DesktopInputEvent) {
    let rect = CGRect {
        origin: CGPoint {
            x: bounds.0 as f64,
            y: bounds.1 as f64,
        },
        size: CGSize {
            width: bounds.2.max(1) as f64,
            height: bounds.3.max(1) as f64,
        },
    };
    apply_mac_input(rect, bounds.2.max(1) as u32, bounds.3.max(1) as u32, ev);
}

fn capture_main_display() -> anyhow::Result<(RgbImage, CGRect)> {
    unsafe {
        let did = CGMainDisplayID();
        let bounds = CGDisplayBounds(did);
        let img = CGDisplayCreateImage(did);
        if img.is_null() {
            anyhow::bail!("CGDisplayCreateImage returned null (check Screen Recording permission)");
        }
        let w = CGImageGetWidth(img);
        let h = CGImageGetHeight(img);
        let bpr = CGImageGetBytesPerRow(img);
        let prov = CGImageGetDataProvider(img);
        let data = CGDataProviderCopyData(prov);
        if data.is_null() {
            CFRelease(img);
            anyhow::bail!("CGDataProviderCopyData failed");
        }
        let ptr = CFDataGetBytePtr(data);
        let len = CFDataGetLength(data) as usize;
        let raw = std::slice::from_raw_parts(ptr, len);
        let mut rgb = vec![0u8; w * h * 3];
        for y in 0..h {
            let row_off = y * bpr;
            for x in 0..w {
                let s = row_off + x * 4;
                if s + 3 < raw.len() {
                    let d = (y * w + x) * 3;
                    rgb[d] = raw[s + 2];
                    rgb[d + 1] = raw[s + 1];
                    rgb[d + 2] = raw[s];
                }
            }
        }
        CFRelease(data);
        CFRelease(img);
        let out = RgbImage::from_raw(w as u32, h as u32, rgb)
            .ok_or_else(|| anyhow::anyhow!("failed to construct RGB image"))?;
        Ok((out, bounds))
    }
}

const CG_EVENT_LEFT_MOUSE_DOWN: u32 = 1;
const CG_EVENT_LEFT_MOUSE_UP: u32 = 2;
const CG_EVENT_RIGHT_MOUSE_DOWN: u32 = 3;
const CG_EVENT_RIGHT_MOUSE_UP: u32 = 4;
const CG_EVENT_MOUSE_MOVED: u32 = 5;
const CG_EVENT_LEFT_MOUSE_DRAGGED: u32 = 6;
const CG_EVENT_RIGHT_MOUSE_DRAGGED: u32 = 7;
const CG_EVENT_OTHER_MOUSE_DOWN: u32 = 25;
const CG_EVENT_OTHER_MOUSE_UP: u32 = 26;
const CG_EVENT_OTHER_MOUSE_DRAGGED: u32 = 27;

const CG_MOUSE_EVENT_CLICK_STATE: u32 = 1;
const CG_MOUSE_EVENT_BUTTON_NUMBER: u32 = 3;
const CG_MOUSE_EVENT_DELTA_X: u32 = 4;
const CG_MOUSE_EVENT_DELTA_Y: u32 = 5;
const CG_KEYBOARD_EVENT_AUTOREPEAT: u32 = 8;
const CG_SCROLL_EVENT_UNIT_PIXEL: u32 = 0;
const MULTI_CLICK_MS: u128 = 500;
const MULTI_CLICK_SLOP: f64 = 4.0;
const TEXT_CHUNK: usize = 20;

// Device-independent kCGEventFlagMask* + left/right NX_DEVICE*KEYMASK (matching sqlpxc/airhand)
const FLAG_CAPS: u64 = 0x0001_0000;
const FLAG_SHIFT: u64 = 0x0002_0000;
const FLAG_CONTROL: u64 = 0x0004_0000;
const FLAG_OPTION: u64 = 0x0008_0000;
const FLAG_COMMAND: u64 = 0x0010_0000;
const FLAG_FN: u64 = 0x0080_0000;

fn modifier_flag_for_keycode(kc: u16) -> u64 {
    match kc {
        56 => FLAG_SHIFT | 0x02,     // ShiftLeft
        60 => FLAG_SHIFT | 0x04,     // ShiftRight
        59 => FLAG_CONTROL | 0x01,   // ControlLeft
        62 => FLAG_CONTROL | 0x2000, // ControlRight
        58 => FLAG_OPTION | 0x20,    // AltLeft / OptionLeft
        61 => FLAG_OPTION | 0x40,    // AltRight / OptionRight
        55 => FLAG_COMMAND | 0x08,   // MetaLeft / CommandLeft
        54 => FLAG_COMMAND | 0x10,   // MetaRight / CommandRight
        63 => FLAG_FN,               // Fn
        _ => 0,
    }
}

#[derive(Default)]
struct MacInputState {
    held_buttons: u8,
    held_keys: std::collections::HashSet<u16>,
    caps_lock: bool,
    last_pos: Option<(f64, f64)>,
    last_click_button: u32,
    last_click_at: Option<std::time::Instant>,
    last_click_pos: (f64, f64),
    click_count: i64,
    wheel_acc: (f64, f64),
    source_ptr: usize,
}

impl MacInputState {
    fn button_bit(button: i32) -> u8 {
        match button {
            2 => 1 << 2,
            1 => 1 << 1,
            _ => 1 << 0,
        }
    }

    fn event_source(&mut self) -> *mut c_void {
        if self.source_ptr == 0 {
            unsafe {
                let s = CGEventSourceCreate(0 /* kCGEventSourceStateCombinedSessionState */);
                if !s.is_null() {
                    CGEventSourceSetLocalEventsSuppressionInterval(s, 0.0);
                    self.source_ptr = s as usize;
                }
            }
        }
        self.source_ptr as *mut c_void
    }

    fn modifier_flags(&self) -> u64 {
        let mut flags = 0u64;
        for &kc in &self.held_keys {
            flags |= modifier_flag_for_keycode(kc);
        }
        if self.caps_lock {
            flags |= FLAG_CAPS;
        }
        flags
    }

    fn on_down(&mut self, button: i32, pt: CGPoint) -> (i64, u64, *mut c_void) {
        self.held_buttons |= Self::button_bit(button);
        self.last_pos = Some((pt.x, pt.y));
        let btn_id = button.max(0) as u32;
        let now = std::time::Instant::now();
        let same_click = self.last_click_button == btn_id
            && self
                .last_click_at
                .is_some_and(|t| t.elapsed().as_millis() <= MULTI_CLICK_MS)
            && (pt.x - self.last_click_pos.0).abs() <= MULTI_CLICK_SLOP
            && (pt.y - self.last_click_pos.1).abs() <= MULTI_CLICK_SLOP;
        self.click_count = if same_click { self.click_count + 1 } else { 1 };
        self.last_click_button = btn_id;
        self.last_click_at = Some(now);
        self.last_click_pos = (pt.x, pt.y);
        let flags = self.modifier_flags();
        let src = self.event_source();
        (self.click_count, flags, src)
    }

    fn on_up(&mut self, button: i32, pt: CGPoint) -> (i64, u64, *mut c_void) {
        self.held_buttons &= !Self::button_bit(button);
        self.last_pos = Some((pt.x, pt.y));
        let flags = self.modifier_flags();
        let src = self.event_source();
        (self.click_count.max(1), flags, src)
    }

    fn on_move(&mut self, pt: CGPoint) -> (u32, u32, i64, i64, i64, u64, *mut c_void) {
        let (dx, dy) = match self.last_pos {
            Some((lx, ly)) => ((pt.x - lx).round() as i64, (pt.y - ly).round() as i64),
            None => (0, 0),
        };
        self.last_pos = Some((pt.x, pt.y));
        let (ev_type, cg_btn) = if (self.held_buttons & (1 << 0)) != 0 {
            (CG_EVENT_LEFT_MOUSE_DRAGGED, 0)
        } else if (self.held_buttons & (1 << 2)) != 0 {
            (CG_EVENT_RIGHT_MOUSE_DRAGGED, 1)
        } else if (self.held_buttons & (1 << 1)) != 0 {
            (CG_EVENT_OTHER_MOUSE_DRAGGED, 2)
        } else {
            (CG_EVENT_MOUSE_MOVED, 0)
        };
        let click_count = if self.held_buttons != 0 {
            self.click_count.max(1)
        } else {
            0
        };
        let flags = self.modifier_flags();
        let src = self.event_source();
        (ev_type, cg_btn, dx, dy, click_count, flags, src)
    }

    fn on_wheel(&mut self, dx: f64, dy: f64) -> Option<(i32, i32, u64, *mut c_void)> {
        let acc = |a: f64, d: f64| if a * d < 0.0 { d } else { a + d };
        self.wheel_acc.0 = acc(self.wheel_acc.0, dx);
        self.wheel_acc.1 = acc(self.wheel_acc.1, dy);
        let px = self.wheel_acc.0.trunc();
        let py = self.wheel_acc.1.trunc();
        if px == 0.0 && py == 0.0 {
            return None;
        }
        self.wheel_acc.0 -= px;
        self.wheel_acc.1 -= py;
        let flags = self.modifier_flags();
        let src = self.event_source();
        Some(((-py) as i32, (-px) as i32, flags, src))
    }

    fn on_key(&mut self, kc: u16, down: bool) -> (bool, u64, *mut c_void) {
        let repeat = if down {
            !self.held_keys.insert(kc)
        } else {
            self.held_keys.remove(&kc);
            false
        };
        if kc == 57 && down && !repeat {
            self.caps_lock = !self.caps_lock;
        }
        let flags = self.modifier_flags();
        let src = self.event_source();
        (repeat, flags, src)
    }
}

fn input_state() -> &'static std::sync::Mutex<MacInputState> {
    static STATE: std::sync::OnceLock<std::sync::Mutex<MacInputState>> = std::sync::OnceLock::new();
    STATE.get_or_init(|| std::sync::Mutex::new(MacInputState::default()))
}

unsafe fn post_unicode_chunk(src: *mut c_void, units: &[u16]) {
    if units.is_empty() {
        return;
    }
    for down in [true, false] {
        let e = CGEventCreateKeyboardEvent(src, 0, down);
        if !e.is_null() {
            CGEventKeyboardSetUnicodeString(e, units.len(), units.as_ptr());
            CGEventSetFlags(e, 0);
            CGEventPost(0, e);
            CFRelease(e);
        }
    }
}

unsafe fn post_tap_key(src: *mut c_void, kc: u16) {
    for down in [true, false] {
        let e = CGEventCreateKeyboardEvent(src, kc, down);
        if !e.is_null() {
            CGEventSetFlags(e, 0);
            CGEventPost(0, e);
            CFRelease(e);
        }
    }
}

fn apply_mac_input(bounds: CGRect, src_w: u32, src_h: u32, ev: &DesktopInputEvent) {
    let sx = if src_w > 0 {
        bounds.size.width / src_w as f64
    } else {
        1.0
    };
    let sy = if src_h > 0 {
        bounds.size.height / src_h as f64
    } else {
        1.0
    };
    let pt = CGPoint {
        x: bounds.origin.x + ev.x as f64 * sx,
        y: bounds.origin.y + ev.y as f64 * sy,
    };
    unsafe {
        match ev.ev_type.as_str() {
            "mouse_move" => {
                let (t, b, dx, dy, click_count, flags, src) = input_state()
                    .lock()
                    .map(|mut s| s.on_move(pt))
                    .unwrap_or((CG_EVENT_MOUSE_MOVED, 0, 0, 0, 0, 0, std::ptr::null_mut()));
                let e = CGEventCreateMouseEvent(src, t, pt, b);
                if !e.is_null() {
                    CGEventSetIntegerValueField(e, CG_MOUSE_EVENT_DELTA_X, dx);
                    CGEventSetIntegerValueField(e, CG_MOUSE_EVENT_DELTA_Y, dy);
                    if click_count > 0 {
                        CGEventSetIntegerValueField(e, CG_MOUSE_EVENT_CLICK_STATE, click_count);
                    }
                    CGEventSetFlags(e, flags);
                    CGEventPost(0, e);
                    CFRelease(e);
                }
            }
            "mouse_down" => {
                let (click_count, flags, src) = input_state()
                    .lock()
                    .map(|mut s| s.on_down(ev.button, pt))
                    .unwrap_or((1, 0, std::ptr::null_mut()));
                let (t, b) = match ev.button {
                    2 => (CG_EVENT_RIGHT_MOUSE_DOWN, 1),
                    1 => (CG_EVENT_OTHER_MOUSE_DOWN, 2),
                    _ => (CG_EVENT_LEFT_MOUSE_DOWN, 0),
                };
                let e = CGEventCreateMouseEvent(src, t, pt, b);
                if !e.is_null() {
                    CGEventSetIntegerValueField(e, CG_MOUSE_EVENT_CLICK_STATE, click_count);
                    CGEventSetIntegerValueField(e, CG_MOUSE_EVENT_BUTTON_NUMBER, b as i64);
                    CGEventSetFlags(e, flags);
                    CGEventPost(0, e);
                    CFRelease(e);
                }
            }
            "mouse_up" => {
                let (click_count, flags, src) = input_state()
                    .lock()
                    .map(|mut s| s.on_up(ev.button, pt))
                    .unwrap_or((1, 0, std::ptr::null_mut()));
                let (t, b) = match ev.button {
                    2 => (CG_EVENT_RIGHT_MOUSE_UP, 1),
                    1 => (CG_EVENT_OTHER_MOUSE_UP, 2),
                    _ => (CG_EVENT_LEFT_MOUSE_UP, 0),
                };
                let e = CGEventCreateMouseEvent(src, t, pt, b);
                if !e.is_null() {
                    CGEventSetIntegerValueField(e, CG_MOUSE_EVENT_CLICK_STATE, click_count);
                    CGEventSetIntegerValueField(e, CG_MOUSE_EVENT_BUTTON_NUMBER, b as i64);
                    CGEventSetFlags(e, flags);
                    CGEventPost(0, e);
                    CFRelease(e);
                }
            }
            "wheel" => {
                let step = input_state()
                    .lock()
                    .ok()
                    .and_then(|mut s| s.on_wheel(ev.delta_x, ev.delta_y));
                if let Some((wy, wx, flags, src)) = step {
                    let e =
                        CGEventCreateScrollWheelEvent(src, CG_SCROLL_EVENT_UNIT_PIXEL, 2, wy, wx);
                    if !e.is_null() {
                        CGEventSetFlags(e, flags);
                        CGEventPost(0, e);
                        CFRelease(e);
                    }
                }
            }
            "key_down" | "key_up" => {
                if let Some(kc) = mac_keycode(&ev.code) {
                    let down = ev.ev_type == "key_down";
                    let (repeat, flags, src) = input_state()
                        .lock()
                        .map(|mut s| s.on_key(kc, down))
                        .unwrap_or((false, 0, std::ptr::null_mut()));
                    let e = CGEventCreateKeyboardEvent(src, kc, down);
                    if !e.is_null() {
                        if repeat {
                            CGEventSetIntegerValueField(e, CG_KEYBOARD_EVENT_AUTOREPEAT, 1);
                        }
                        CGEventSetFlags(e, flags);
                        CGEventPost(0, e);
                        CFRelease(e);
                    }
                }
            }
            "text" => {
                let src = input_state()
                    .lock()
                    .map(|mut s| s.event_source())
                    .unwrap_or(std::ptr::null_mut());
                let mut chunk: Vec<u16> = Vec::with_capacity(TEXT_CHUNK + 1);
                for ch in ev.text.chars() {
                    let special = match ch {
                        '\r' | '\n' => Some(36u16),
                        '\t' => Some(48u16),
                        c if c.is_control() => continue,
                        _ => None,
                    };
                    if let Some(kc) = special {
                        post_unicode_chunk(src, &chunk);
                        chunk.clear();
                        post_tap_key(src, kc);
                        continue;
                    }
                    let mut buf = [0u16; 2];
                    let units = ch.encode_utf16(&mut buf);
                    if chunk.len() + units.len() > TEXT_CHUNK {
                        post_unicode_chunk(src, &chunk);
                        chunk.clear();
                    }
                    chunk.extend_from_slice(units);
                }
                post_unicode_chunk(src, &chunk);
            }
            _ => {}
        }
    }
}

fn mac_keycode(code: &str) -> Option<u16> {
    let kc = match code {
        "KeyA" => 0,
        "KeyS" => 1,
        "KeyD" => 2,
        "KeyF" => 3,
        "KeyH" => 4,
        "KeyG" => 5,
        "KeyZ" => 6,
        "KeyX" => 7,
        "KeyC" => 8,
        "KeyV" => 9,
        "KeyB" => 11,
        "KeyQ" => 12,
        "KeyW" => 13,
        "KeyE" => 14,
        "KeyR" => 15,
        "KeyY" => 16,
        "KeyT" => 17,
        "Digit1" => 18,
        "Digit2" => 19,
        "Digit3" => 20,
        "Digit4" => 21,
        "Digit6" => 22,
        "Digit5" => 23,
        "Equal" => 24,
        "Digit9" => 25,
        "Digit7" => 26,
        "Minus" => 27,
        "Digit8" => 28,
        "Digit0" => 29,
        "BracketRight" => 30,
        "KeyO" => 31,
        "KeyU" => 32,
        "BracketLeft" => 33,
        "KeyI" => 34,
        "KeyP" => 35,
        "Enter" => 36,
        "KeyL" => 37,
        "KeyJ" => 38,
        "Quote" => 39,
        "KeyK" => 40,
        "Semicolon" => 41,
        "Backslash" => 42,
        "Comma" => 43,
        "Slash" => 44,
        "KeyN" => 45,
        "KeyM" => 46,
        "Period" => 47,
        "Tab" => 48,
        "Space" => 49,
        "Backquote" => 50,
        "Backspace" => 51,
        "Escape" => 53,
        "MetaLeft" | "MetaRight" => 55,
        "ShiftLeft" | "ShiftRight" => 56,
        "CapsLock" => 57,
        "AltLeft" | "AltRight" => 58,
        "ControlLeft" | "ControlRight" => 59,
        "Delete" => 117,
        "ArrowLeft" => 123,
        "ArrowRight" => 124,
        "ArrowDown" => 125,
        "ArrowUp" => 126,
        _ => return None,
    };
    Some(kc)
}

pub(crate) struct RawDesktopBackend {
    sources: Vec<DesktopSource>,
    held: HeldInputTracker,
}

impl RawDesktopBackend {
    pub(crate) fn open() -> anyhow::Result<Self> {
        Ok(Self {
            sources: vec![DesktopSource {
                id: "auto".into(),
                label: "主屏幕".into(),
                kind: "screen".into(),
                backend: "macos-cg".into(),
                width: 1920,
                height: 1080,
                primary: true,
            }],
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
        let (img, bounds) = capture_main_display_pub()?;
        Ok((
            img,
            (
                bounds.0 as i32,
                bounds.1 as i32,
                bounds.2 as i32,
                bounds.3 as i32,
            ),
        ))
    }

    pub(crate) fn inject_input(&mut self, bounds: (i32, i32, i32, i32), ev: &DesktopInputEvent) {
        if ev.ev_type == "release_all" {
            for rel in self.held.drain_release_events() {
                apply_mac_input_pub(bounds, &rel);
            }
            return;
        }
        self.held.record(ev);
        apply_mac_input_pub(bounds, ev);
    }

    pub(crate) fn release_all(&mut self, bounds: (i32, i32, i32, i32)) {
        let ev = DesktopInputEvent {
            ev_type: "release_all".into(),
            ..Default::default()
        };
        self.inject_input(bounds, &ev);
    }
}
