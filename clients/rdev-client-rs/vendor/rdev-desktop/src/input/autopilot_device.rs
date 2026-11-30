use std::collections::HashSet;
use std::time::Instant;

use tracing::warn;

use crate::capturable::{Capturable, Geometry};
use crate::input::device::{InputDevice, InputDeviceType};
use crate::input::mac_pointer::{
    is_mac_modifier_keycode, mac_keycode, map_global_point, MacMouseAction, MacMouseButton,
    MacMouseEventKind, MacPointerState,
};
#[cfg(target_os = "macos")]
use crate::input::mac_touch::macos_runtime::{
    post_mac_gesture, post_mac_pen_action, post_mac_touch_scroll, MacNativeTouchHid,
};
use crate::input::mac_touch::{MacPenState, MacTouchAction, MacTouchWorkaround};
use crate::protocol::{
    KeyboardEvent, KeyboardEventType, PointerEvent, PointerType, TextInputEvent, WheelEvent,
};

/// Posts a mouse event directly through CoreGraphics so dragging emits
/// `LeftMouseDragged` / `RightMouseDragged` / `OtherMouseDragged` with click
/// state and deltas, instead of `autopilot::mouse::move_to`'s `MouseMoved`.
#[cfg(target_os = "macos")]
fn post_mac_mouse_action(action: &MacMouseAction) {
    use core_graphics::event::{
        CGEvent, CGEventTapLocation, CGEventType, CGMouseButton, EventField,
    };
    use core_graphics::event_source::{CGEventSource, CGEventSourceStateID};
    use core_graphics::geometry::CGPoint;

    let Ok(source) = CGEventSource::new(CGEventSourceStateID::HIDSystemState) else {
        warn!("Could not create CGEventSource for mouse input");
        return;
    };
    let (event_type, cg_button, other_button_number) = match (action.kind, action.button) {
        (MacMouseEventKind::Moved, _) => (CGEventType::MouseMoved, CGMouseButton::Left, None),
        (MacMouseEventKind::Down, MacMouseButton::Left) => {
            (CGEventType::LeftMouseDown, CGMouseButton::Left, None)
        }
        (MacMouseEventKind::Up, MacMouseButton::Left) => {
            (CGEventType::LeftMouseUp, CGMouseButton::Left, None)
        }
        (MacMouseEventKind::Dragged, MacMouseButton::Left) => {
            (CGEventType::LeftMouseDragged, CGMouseButton::Left, None)
        }
        (MacMouseEventKind::Down, MacMouseButton::Right) => {
            (CGEventType::RightMouseDown, CGMouseButton::Right, None)
        }
        (MacMouseEventKind::Up, MacMouseButton::Right) => {
            (CGEventType::RightMouseUp, CGMouseButton::Right, None)
        }
        (MacMouseEventKind::Dragged, MacMouseButton::Right) => {
            (CGEventType::RightMouseDragged, CGMouseButton::Right, None)
        }
        (MacMouseEventKind::Down, MacMouseButton::Center) => {
            (CGEventType::OtherMouseDown, CGMouseButton::Center, Some(2))
        }
        (MacMouseEventKind::Up, MacMouseButton::Center) => {
            (CGEventType::OtherMouseUp, CGMouseButton::Center, Some(2))
        }
        (MacMouseEventKind::Dragged, MacMouseButton::Center) => (
            CGEventType::OtherMouseDragged,
            CGMouseButton::Center,
            Some(2),
        ),
        (MacMouseEventKind::Down, MacMouseButton::Other(n)) => {
            (CGEventType::OtherMouseDown, CGMouseButton::Center, Some(n))
        }
        (MacMouseEventKind::Up, MacMouseButton::Other(n)) => {
            (CGEventType::OtherMouseUp, CGMouseButton::Center, Some(n))
        }
        (MacMouseEventKind::Dragged, MacMouseButton::Other(n)) => (
            CGEventType::OtherMouseDragged,
            CGMouseButton::Center,
            Some(n),
        ),
    };
    let point = CGPoint::new(action.x, action.y);
    let Ok(event) = CGEvent::new_mouse_event(source, event_type, point, cg_button) else {
        warn!("Could not create mouse event {:?}", action.kind);
        return;
    };
    if let Some(button_number) = other_button_number {
        event.set_integer_value_field(EventField::MOUSE_EVENT_BUTTON_NUMBER, button_number);
    }
    if action.click_state > 0 {
        event.set_integer_value_field(EventField::MOUSE_EVENT_CLICK_STATE, action.click_state);
    }
    if matches!(
        action.kind,
        MacMouseEventKind::Moved | MacMouseEventKind::Dragged
    ) {
        event.set_integer_value_field(EventField::MOUSE_EVENT_DELTA_X, action.dx);
        event.set_integer_value_field(EventField::MOUSE_EVENT_DELTA_Y, action.dy);
    }
    event.post(CGEventTapLocation::HID);
}

#[cfg(target_os = "macos")]
fn post_mac_wheel(dx: i32, dy: i32) {
    use core_graphics::event::{CGEvent, CGEventTapLocation, ScrollEventUnit};
    use core_graphics::event_source::{CGEventSource, CGEventSourceStateID};

    if dx == 0 && dy == 0 {
        return;
    }
    let Ok(source) = CGEventSource::new(CGEventSourceStateID::HIDSystemState) else {
        warn!("Could not create CGEventSource for wheel input");
        return;
    };
    // Protocol dy is already positive-up; dx is DOM positive-right while Quartz is positive-left.
    let Ok(event) = CGEvent::new_scroll_event(source, ScrollEventUnit::PIXEL, 2, dy, -dx, 0) else {
        warn!("Could not create scroll wheel event");
        return;
    };
    event.post(CGEventTapLocation::HID);
}

/// Posts a key event directly through CoreGraphics so keycode `0` (`KeyA`),
/// forward `Delete` (`0x75`), left/right modifiers, and key auto-repeat all
/// work reliably without autopilot's macOS bugs.
#[cfg(target_os = "macos")]
fn post_mac_key(
    keycode: u16,
    down: bool,
    repeat: bool,
    ctrl: bool,
    alt: bool,
    shift: bool,
    meta: bool,
) {
    use core_graphics::event::{CGEvent, CGEventFlags, CGEventTapLocation, EventField};
    use core_graphics::event_source::{CGEventSource, CGEventSourceStateID};

    let Ok(source) = CGEventSource::new(CGEventSourceStateID::HIDSystemState) else {
        warn!("Could not create CGEventSource for keyboard input");
        return;
    };
    let Ok(event) = CGEvent::new_keyboard_event(source, keycode, down) else {
        warn!("Could not create keyboard event for keycode {keycode}");
        return;
    };
    let mut event_flags = CGEventFlags::empty();
    if shift {
        event_flags |= CGEventFlags::CGEventFlagShift;
    }
    if ctrl {
        event_flags |= CGEventFlags::CGEventFlagControl;
    }
    if alt {
        event_flags |= CGEventFlags::CGEventFlagAlternate;
    }
    if meta {
        event_flags |= CGEventFlags::CGEventFlagCommand;
    }
    if down {
        match keycode {
            0x38 | 0x3c => event_flags |= CGEventFlags::CGEventFlagShift,
            0x3b | 0x3e => event_flags |= CGEventFlags::CGEventFlagControl,
            0x3a | 0x3d => event_flags |= CGEventFlags::CGEventFlagAlternate,
            0x37 | 0x36 => event_flags |= CGEventFlags::CGEventFlagCommand,
            _ => {}
        }
    }
    event.set_flags(event_flags);
    if repeat {
        event.set_integer_value_field(EventField::KEYBOARD_EVENT_AUTOREPEAT, 1);
    }
    // HID tap so macOS applies the modifier flags before dispatching the key.
    event.post(CGEventTapLocation::HID);
}

#[cfg(target_os = "macos")]
fn post_mac_unicode_text(text: &str) {
    use core_graphics::event::{CGEvent, CGEventTapLocation};
    use core_graphics::event_source::{CGEventSource, CGEventSourceStateID};

    let units: Vec<u16> = text.encode_utf16().collect();
    if units.is_empty() {
        return;
    }
    let Ok(source) = CGEventSource::new(CGEventSourceStateID::HIDSystemState) else {
        warn!("Could not create CGEventSource for text input");
        return;
    };
    // CGEventKeyboardSetUnicodeString supports up to 20 UTF-16 code units per event.
    for chunk in units.chunks(16) {
        if let Ok(down) = CGEvent::new_keyboard_event(source.clone(), 0, true) {
            down.set_string_from_utf16_unchecked(chunk);
            down.post(CGEventTapLocation::HID);
        }
        if let Ok(up) = CGEvent::new_keyboard_event(source.clone(), 0, false) {
            up.set_string_from_utf16_unchecked(chunk);
            up.post(CGEventTapLocation::HID);
        }
    }
}

pub struct AutoPilotDevice {
    capturable: Box<dyn Capturable>,
    pointer: MacPointerState,
    touch_workaround: MacTouchWorkaround,
    pen: MacPenState,
    #[cfg(target_os = "macos")]
    native_touch: MacNativeTouchHid,
    pressed_keys: HashSet<u16>,
}

impl AutoPilotDevice {
    pub fn new(capturable: Box<dyn Capturable>) -> Self {
        Self {
            capturable,
            pointer: MacPointerState::new(),
            touch_workaround: MacTouchWorkaround::new(),
            pen: MacPenState::new(),
            #[cfg(target_os = "macos")]
            native_touch: MacNativeTouchHid::new(),
            pressed_keys: HashSet::new(),
        }
    }

    #[cfg(target_os = "macos")]
    fn target_display_id(&self) -> u32 {
        if let Some(display_cap) =
            self.capturable
                .as_any()
                .downcast_ref::<crate::capturable::core_graphics::CGDisplayCapturable>()
        {
            return display_cap.display_id();
        }
        core_graphics::display::CGDisplay::main().id
    }

    #[cfg(target_os = "macos")]
    fn dispatch_touch_actions(actions: &[MacTouchAction]) {
        for action in actions {
            match *action {
                MacTouchAction::Mouse(ref mouse) => post_mac_mouse_action(mouse),
                MacTouchAction::Scroll { dx, dy } => post_mac_touch_scroll(dx, dy),
                MacTouchAction::Gesture {
                    kind,
                    phase,
                    amount,
                } => post_mac_gesture(kind, phase, amount),
            }
        }
    }
}

impl Drop for AutoPilotDevice {
    fn drop(&mut self) {
        self.release_keyboard();
        #[cfg(target_os = "macos")]
        {
            self.native_touch.reset();
            let touch_cleanup = self.touch_workaround.cancel_all();
            Self::dispatch_touch_actions(&touch_cleanup);
            for action in self.pen.cancel() {
                post_mac_pen_action(&action);
            }
            for action in self.pointer.release_all() {
                post_mac_mouse_action(&action);
            }
        }
    }
}

impl InputDevice for AutoPilotDevice {
    fn send_wheel_event(&mut self, event: &WheelEvent) {
        #[cfg(target_os = "macos")]
        post_mac_wheel(event.dx, event.dy);
    }

    fn send_pointer_event(&mut self, event: &PointerEvent) {
        // Multi-touch events carry non-primary contacts (2nd, 3rd, ... fingers);
        // only gate non-primary events for mouse/unknown pointers.
        if !event.is_primary && !matches!(event.pointer_type, PointerType::Touch) {
            return;
        }
        if let Err(err) = self.capturable.before_input() {
            warn!("Failed to activate window, sending no input ({})", err);
            return;
        }
        let geometry = match self.capturable.geometry() {
            Ok(Geometry::Relative(x, y, width, height)) => (x, y, width, height),
            #[cfg(target_os = "windows")]
            Ok(_) => {
                warn!("Failed to get window geometry, sending no input");
                return;
            }
            Err(err) => {
                warn!("Failed to query capturable geometry: {}", err);
                return;
            }
        };
        #[cfg(target_os = "macos")]
        {
            let screen_bounds = match crate::capturable::core_graphics::screen_coordsys() {
                Ok(bounds) => bounds,
                Err(err) => {
                    warn!("Could not determine global coordinate system: {}", err);
                    return;
                }
            };
            let (x, y) = map_global_point(event.x, event.y, geometry, screen_bounds);
            let now = Instant::now();
            match event.pointer_type {
                PointerType::Touch => {
                    let display_id = self.target_display_id();
                    if self.native_touch.handle_event(display_id, event) {
                        return;
                    }
                    let actions = self.touch_workaround.handle_event(event, x, y, now);
                    Self::dispatch_touch_actions(&actions);
                }
                PointerType::Pen => {
                    for action in self.pen.handle_event(event, x, y) {
                        post_mac_pen_action(&action);
                    }
                }
                PointerType::Mouse | PointerType::Unknown => {
                    for action in self.pointer.handle_event(event, x, y, now) {
                        post_mac_mouse_action(&action);
                    }
                }
            }
        }
    }

    fn send_keyboard_event(&mut self, event: &KeyboardEvent) {
        let (down, repeat) = match event.event_type {
            KeyboardEventType::UP => (false, false),
            KeyboardEventType::DOWN => (true, false),
            KeyboardEventType::REPEAT => (true, true),
        };

        if let Some(keycode) = mac_keycode(&event.code) {
            if down {
                self.pressed_keys.insert(keycode);
            } else {
                self.pressed_keys.remove(&keycode);
            }
            #[cfg(target_os = "macos")]
            post_mac_key(
                keycode,
                down,
                repeat,
                event.ctrl,
                event.alt,
                event.shift,
                event.meta,
            );
            return;
        }

        // Unmapped printable character fallback (e.g. non-US layout keys without physical code).
        if down && !event.ctrl && !event.alt && !event.meta {
            let mut chars = event.key.chars();
            if let (Some(ch), None) = (chars.next(), chars.next()) {
                if !ch.is_control() {
                    #[cfg(target_os = "macos")]
                    post_mac_unicode_text(&event.key);
                }
            }
        }
    }

    fn send_text_input_event(&mut self, event: &TextInputEvent) {
        if event.text.is_empty() {
            return;
        }
        #[cfg(target_os = "macos")]
        post_mac_unicode_text(&event.text);
    }

    fn release_keyboard(&mut self) {
        let keys: Vec<u16> = self.pressed_keys.drain().collect();
        for &release_modifiers in &[false, true] {
            for &keycode in &keys {
                if is_mac_modifier_keycode(keycode) != release_modifiers {
                    continue;
                }
                #[cfg(target_os = "macos")]
                post_mac_key(keycode, false, false, false, false, false, false);
            }
        }
    }

    fn set_capturable(&mut self, capturable: Box<dyn Capturable>) {
        self.capturable = capturable;
    }

    fn device_type(&self) -> InputDeviceType {
        InputDeviceType::AutoPilotDevice
    }
}

#[cfg(test)]
mod tests {
    use super::mac_keycode;

    #[test]
    fn mac_a_keycode_is_valid_zero() {
        assert_eq!(mac_keycode("KeyA"), Some(0));
    }
}
