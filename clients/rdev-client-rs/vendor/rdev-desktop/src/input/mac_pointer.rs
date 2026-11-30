use std::time::{Duration, Instant};

use crate::protocol::{Button, PointerEvent, PointerEventType, PointerType};

const DOUBLE_CLICK_INTERVAL: Duration = Duration::from_millis(500);
const CLICK_SLOP: f64 = 4.0;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MacMouseButton {
    Left,
    Right,
    Center,
    Other(i64),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MacMouseEventKind {
    Moved,
    Down,
    Up,
    Dragged,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct MacMouseAction {
    pub kind: MacMouseEventKind,
    pub button: MacMouseButton,
    pub x: f64,
    pub y: f64,
    pub click_state: i64,
    pub dx: i64,
    pub dy: i64,
}

#[derive(Clone, Copy, Debug)]
struct MacClick {
    when: Instant,
    x: f64,
    y: f64,
    button_idx: usize,
    count: i64,
}

impl MacClick {
    fn near(&self, x: f64, y: f64) -> bool {
        (x - self.x).abs() <= CLICK_SLOP && (y - self.y).abs() <= CLICK_SLOP
    }
}

const BUTTON_SLOTS: [(Button, MacMouseButton); 5] = [
    (Button::PRIMARY, MacMouseButton::Left),
    (Button::SECONDARY, MacMouseButton::Right),
    (Button::AUXILARY, MacMouseButton::Center),
    (Button::FOURTH, MacMouseButton::Other(3)),
    (Button::FIFTH, MacMouseButton::Other(4)),
];

fn slot_for_button(button: Button) -> Option<usize> {
    BUTTON_SLOTS
        .iter()
        .position(|(flag, _)| *flag == button)
}

/// Maps normalized capturable coordinates into macOS global display points,
/// preserving negative origins on multi-display arrangements.
pub fn map_global_point(
    event_x: f64,
    event_y: f64,
    geometry: (f64, f64, f64, f64),
    screen_bounds: (f64, f64, f64, f64),
) -> (f64, f64) {
    let (x_rel, y_rel, width_rel, height_rel) = geometry;
    let (x0, y0, width, height) = screen_bounds;
    (
        x0 + (event_x * width_rel + x_rel) * width,
        y0 + (event_y * height_rel + y_rel) * height,
    )
}

#[derive(Default)]
pub struct MacPointerState {
    button_counts: [i64; 5],
    last_click: Option<MacClick>,
    last_point: Option<(f64, f64)>,
}

impl MacPointerState {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn handle_event(
        &mut self,
        event: &PointerEvent,
        x: f64,
        y: f64,
        now: Instant,
    ) -> Vec<MacMouseAction> {
        let mut actions = Vec::new();
        match event.event_type {
            PointerEventType::OVER | PointerEventType::ENTER => {
                // Boundary events may report button == PRIMARY with buttons == NONE;
                // never synthesize mouse down/up or break an active drag.
                return actions;
            }
            PointerEventType::LEAVE | PointerEventType::OUT => {
                if matches!(event.pointer_type, PointerType::Mouse) {
                    let (dx, dy) = self.delta(x, y);
                    let mut released = false;
                    for (idx, (flag, _)) in BUTTON_SLOTS.iter().enumerate() {
                        if self.button_counts[idx] != 0 && !event.buttons.contains(*flag) {
                            self.release_button(idx, x, y, dx, dy, &mut actions);
                            released = true;
                        }
                    }
                    if released {
                        self.last_point = Some((x, y));
                    }
                }
                return actions;
            }
            _ => {}
        }

        let (dx, dy) = self.delta(x, y);
        self.last_point = Some((x, y));

        match event.event_type {
            PointerEventType::DOWN => {
                if let Some(idx) = slot_for_button(event.button) {
                    self.press_button(idx, x, y, dx, dy, now, &mut actions);
                } else {
                    for (idx, (flag, _)) in BUTTON_SLOTS.iter().enumerate() {
                        if event.buttons.contains(*flag) && self.button_counts[idx] == 0 {
                            self.press_button(idx, x, y, dx, dy, now, &mut actions);
                        }
                    }
                }
            }
            PointerEventType::UP => {
                if let Some(idx) = slot_for_button(event.button) {
                    self.release_button(idx, x, y, dx, dy, &mut actions);
                } else {
                    for (idx, (flag, _)) in BUTTON_SLOTS.iter().enumerate() {
                        if self.button_counts[idx] != 0 && !event.buttons.contains(*flag) {
                            self.release_button(idx, x, y, dx, dy, &mut actions);
                        }
                    }
                }
            }
            PointerEventType::MOVE => {
                // Pointer Events report chorded button presses/releases as pointermove.
                if let Some(idx) = slot_for_button(event.button) {
                    if event.buttons.contains(event.button) {
                        self.press_button(idx, x, y, dx, dy, now, &mut actions);
                    } else if self.button_counts[idx] != 0 {
                        self.release_button(idx, x, y, dx, dy, &mut actions);
                    }
                }
                // Reconcile any mouse button released while outside the browser viewport.
                if matches!(event.pointer_type, PointerType::Mouse) {
                    for (idx, (flag, _)) in BUTTON_SLOTS.iter().enumerate() {
                        if self.button_counts[idx] != 0 && !event.buttons.contains(*flag) {
                            self.release_button(idx, x, y, dx, dy, &mut actions);
                        }
                    }
                }
                if actions.is_empty() || dx != 0 || dy != 0 {
                    if let Some((idx, count)) = self
                        .button_counts
                        .iter()
                        .copied()
                        .enumerate()
                        .find(|(_, count)| *count != 0)
                    {
                        actions.push(MacMouseAction {
                            kind: MacMouseEventKind::Dragged,
                            button: BUTTON_SLOTS[idx].1,
                            x,
                            y,
                            click_state: count,
                            dx,
                            dy,
                        });
                    } else {
                        actions.push(MacMouseAction {
                            kind: MacMouseEventKind::Moved,
                            button: MacMouseButton::Left,
                            x,
                            y,
                            click_state: 0,
                            dx,
                            dy,
                        });
                    }
                }
                if self.last_click.is_some_and(|click| !click.near(x, y)) {
                    self.last_click = None;
                }
            }
            PointerEventType::CANCEL => {
                for idx in 0..BUTTON_SLOTS.len() {
                    if self.button_counts[idx] != 0 {
                        self.release_button(idx, x, y, dx, dy, &mut actions);
                    }
                }
            }
            PointerEventType::OVER
            | PointerEventType::ENTER
            | PointerEventType::LEAVE
            | PointerEventType::OUT => unreachable!(),
        }

        actions
    }

    pub fn release_all(&mut self) -> Vec<MacMouseAction> {
        let (x, y) = self.last_point.unwrap_or((0.0, 0.0));
        let mut actions = Vec::new();
        for idx in 0..BUTTON_SLOTS.len() {
            if self.button_counts[idx] != 0 {
                self.release_button(idx, x, y, 0, 0, &mut actions);
            }
        }
        actions
    }

    fn delta(&self, x: f64, y: f64) -> (i64, i64) {
        match self.last_point {
            Some((last_x, last_y)) => ((x - last_x).round() as i64, (y - last_y).round() as i64),
            None => (0, 0),
        }
    }

    fn press_button(
        &mut self,
        idx: usize,
        x: f64,
        y: f64,
        dx: i64,
        dy: i64,
        now: Instant,
        actions: &mut Vec<MacMouseAction>,
    ) {
        if self.button_counts[idx] != 0 {
            return;
        }
        let count = match self.last_click {
            Some(click)
                if click.button_idx == idx
                    && click.near(x, y)
                    && now.saturating_duration_since(click.when) <= DOUBLE_CLICK_INTERVAL =>
            {
                click.count + 1
            }
            _ => 1,
        };
        self.last_click = Some(MacClick {
            when: now,
            x,
            y,
            button_idx: idx,
            count,
        });
        self.button_counts[idx] = count;
        actions.push(MacMouseAction {
            kind: MacMouseEventKind::Down,
            button: BUTTON_SLOTS[idx].1,
            x,
            y,
            click_state: count,
            dx,
            dy,
        });
    }

    fn release_button(
        &mut self,
        idx: usize,
        x: f64,
        y: f64,
        dx: i64,
        dy: i64,
        actions: &mut Vec<MacMouseAction>,
    ) {
        let count = self.button_counts[idx].max(1);
        self.button_counts[idx] = 0;
        actions.push(MacMouseAction {
            kind: MacMouseEventKind::Up,
            button: BUTTON_SLOTS[idx].1,
            x,
            y,
            click_state: count,
            dx,
            dy,
        });
        if self.last_click.is_some_and(|click| !click.near(x, y)) {
            self.last_click = None;
        }
    }
}

/// Maps DOM `KeyboardEvent.code` to macOS virtual `CGKeyCode`.
/// Note: `KeyA` is `0x00` (valid in CoreGraphics) and `Delete` is forward delete (`0x75`),
/// distinct from `Backspace` (`0x33`).
pub fn mac_keycode(code: &str) -> Option<u16> {
    let keycode = match code {
        "KeyA" => 0x00,
        "KeyS" => 0x01,
        "KeyD" => 0x02,
        "KeyF" => 0x03,
        "KeyH" => 0x04,
        "KeyG" => 0x05,
        "KeyZ" => 0x06,
        "KeyX" => 0x07,
        "KeyC" => 0x08,
        "KeyV" => 0x09,
        "IntlBackslash" => 0x0a,
        "KeyB" => 0x0b,
        "KeyQ" => 0x0c,
        "KeyW" => 0x0d,
        "KeyE" => 0x0e,
        "KeyR" => 0x0f,
        "KeyY" => 0x10,
        "KeyT" => 0x11,
        "Digit1" => 0x12,
        "Digit2" => 0x13,
        "Digit3" => 0x14,
        "Digit4" => 0x15,
        "Digit6" => 0x16,
        "Digit5" => 0x17,
        "Equal" => 0x18,
        "Digit9" => 0x19,
        "Digit7" => 0x1a,
        "Minus" => 0x1b,
        "Digit8" => 0x1c,
        "Digit0" => 0x1d,
        "BracketRight" => 0x1e,
        "KeyO" => 0x1f,
        "KeyU" => 0x20,
        "BracketLeft" => 0x21,
        "KeyI" => 0x22,
        "KeyP" => 0x23,
        "Enter" => 0x24,
        "KeyL" => 0x25,
        "KeyJ" => 0x26,
        "Quote" => 0x27,
        "KeyK" => 0x28,
        "Semicolon" => 0x29,
        "Backslash" => 0x2a,
        "Comma" => 0x2b,
        "Slash" => 0x2c,
        "KeyN" => 0x2d,
        "KeyM" => 0x2e,
        "Period" => 0x2f,
        "Tab" => 0x30,
        "Space" => 0x31,
        "Backquote" => 0x32,
        "Backspace" => 0x33,
        "Escape" => 0x35,
        "MetaRight" | "OSRight" => 0x36,
        "MetaLeft" | "OSLeft" => 0x37,
        "ShiftLeft" => 0x38,
        "CapsLock" => 0x39,
        "AltLeft" => 0x3a,
        "ControlLeft" => 0x3b,
        "ShiftRight" => 0x3c,
        "AltRight" => 0x3d,
        "ControlRight" => 0x3e,
        "F17" => 0x40,
        "NumpadDecimal" => 0x41,
        "NumpadMultiply" => 0x43,
        "NumpadAdd" => 0x45,
        "NumLock" | "NumpadClear" => 0x47,
        "NumpadDivide" => 0x4b,
        "NumpadEnter" => 0x4c,
        "NumpadSubtract" => 0x4e,
        "F18" => 0x4f,
        "F19" => 0x50,
        "NumpadEqual" => 0x51,
        "Numpad0" => 0x52,
        "Numpad1" => 0x53,
        "Numpad2" => 0x54,
        "Numpad3" => 0x55,
        "Numpad4" => 0x56,
        "Numpad5" => 0x57,
        "Numpad6" => 0x58,
        "Numpad7" => 0x59,
        "F20" => 0x5a,
        "Numpad8" => 0x5b,
        "Numpad9" => 0x5c,
        "IntlYen" => 0x5d,
        "IntlRo" => 0x5e,
        "NumpadComma" => 0x5f,
        "F5" => 0x60,
        "F6" => 0x61,
        "F7" => 0x62,
        "F3" => 0x63,
        "F8" => 0x64,
        "F9" => 0x65,
        "Lang2" => 0x66,
        "F11" => 0x67,
        "Lang1" => 0x68,
        "F13" => 0x69,
        "F16" => 0x6a,
        "F14" => 0x6b,
        "F10" => 0x6d,
        "F12" => 0x6f,
        "F15" => 0x71,
        "Insert" | "Help" => 0x72,
        "Home" => 0x73,
        "PageUp" => 0x74,
        "Delete" => 0x75,
        "F4" => 0x76,
        "End" => 0x77,
        "F2" => 0x78,
        "PageDown" => 0x79,
        "F1" => 0x7a,
        "ArrowLeft" => 0x7b,
        "ArrowRight" => 0x7c,
        "ArrowDown" => 0x7d,
        "ArrowUp" => 0x7e,
        _ => return None,
    };
    Some(keycode)
}

pub fn is_mac_modifier_keycode(keycode: u16) -> bool {
    matches!(keycode, 0x36..=0x38 | 0x3a..=0x3e)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn pointer_event(
        event_type: PointerEventType,
        button: Button,
        buttons: Button,
        pointer_type: PointerType,
    ) -> PointerEvent {
        PointerEvent {
            event_type,
            pointer_id: 1,
            timestamp: 0,
            is_primary: true,
            pointer_type,
            button,
            buttons,
            x: 0.0,
            y: 0.0,
            movement_x: 0,
            movement_y: 0,
            pressure: 0.5,
            tilt_x: 0,
            tilt_y: 0,
            twist: 0,
            width: 0.0,
            height: 0.0,
        }
    }

    #[test]
    fn left_drag_posts_dragged_events_without_mouse_moved() {
        let mut state = MacPointerState::new();
        let t0 = Instant::now();

        let down = state.handle_event(
            &pointer_event(
                PointerEventType::DOWN,
                Button::PRIMARY,
                Button::PRIMARY,
                PointerType::Mouse,
            ),
            100.0,
            200.0,
            t0,
        );
        assert_eq!(
            down,
            vec![MacMouseAction {
                kind: MacMouseEventKind::Down,
                button: MacMouseButton::Left,
                x: 100.0,
                y: 200.0,
                click_state: 1,
                dx: 0,
                dy: 0,
            }]
        );

        let drag1 = state.handle_event(
            &pointer_event(
                PointerEventType::MOVE,
                Button::NONE,
                Button::PRIMARY,
                PointerType::Mouse,
            ),
            125.0,
            210.0,
            t0 + Duration::from_millis(16),
        );
        assert_eq!(
            drag1,
            vec![MacMouseAction {
                kind: MacMouseEventKind::Dragged,
                button: MacMouseButton::Left,
                x: 125.0,
                y: 210.0,
                click_state: 1,
                dx: 25,
                dy: 10,
            }]
        );

        let up = state.handle_event(
            &pointer_event(
                PointerEventType::UP,
                Button::PRIMARY,
                Button::NONE,
                PointerType::Mouse,
            ),
            150.0,
            220.0,
            t0 + Duration::from_millis(32),
        );
        assert_eq!(
            up,
            vec![MacMouseAction {
                kind: MacMouseEventKind::Up,
                button: MacMouseButton::Left,
                x: 150.0,
                y: 220.0,
                click_state: 1,
                dx: 25,
                dy: 10,
            }]
        );

        let hover = state.handle_event(
            &pointer_event(
                PointerEventType::MOVE,
                Button::NONE,
                Button::NONE,
                PointerType::Mouse,
            ),
            160.0,
            225.0,
            t0 + Duration::from_millis(48),
        );
        assert_eq!(
            hover,
            vec![MacMouseAction {
                kind: MacMouseEventKind::Moved,
                button: MacMouseButton::Left,
                x: 160.0,
                y: 225.0,
                click_state: 0,
                dx: 10,
                dy: 5,
            }]
        );
    }

    #[test]
    fn right_and_middle_drag_emit_matching_drag_events() {
        let mut state = MacPointerState::new();
        let t0 = Instant::now();

        state.handle_event(
            &pointer_event(
                PointerEventType::DOWN,
                Button::SECONDARY,
                Button::SECONDARY,
                PointerType::Mouse,
            ),
            50.0,
            60.0,
            t0,
        );
        let right_drag = state.handle_event(
            &pointer_event(
                PointerEventType::MOVE,
                Button::NONE,
                Button::SECONDARY,
                PointerType::Mouse,
            ),
            70.0,
            80.0,
            t0 + Duration::from_millis(10),
        );
        assert_eq!(right_drag[0].kind, MacMouseEventKind::Dragged);
        assert_eq!(right_drag[0].button, MacMouseButton::Right);
        state.handle_event(
            &pointer_event(
                PointerEventType::UP,
                Button::SECONDARY,
                Button::NONE,
                PointerType::Mouse,
            ),
            70.0,
            80.0,
            t0 + Duration::from_millis(20),
        );

        state.handle_event(
            &pointer_event(
                PointerEventType::DOWN,
                Button::AUXILARY,
                Button::AUXILARY,
                PointerType::Mouse,
            ),
            70.0,
            80.0,
            t0 + Duration::from_millis(30),
        );
        let middle_drag = state.handle_event(
            &pointer_event(
                PointerEventType::MOVE,
                Button::NONE,
                Button::AUXILARY,
                PointerType::Mouse,
            ),
            90.0,
            85.0,
            t0 + Duration::from_millis(40),
        );
        assert_eq!(middle_drag[0].kind, MacMouseEventKind::Dragged);
        assert_eq!(middle_drag[0].button, MacMouseButton::Center);
    }

    #[test]
    fn double_click_and_drag_preserves_click_state() {
        let mut state = MacPointerState::new();
        let t0 = Instant::now();

        let d1 = state.handle_event(
            &pointer_event(
                PointerEventType::DOWN,
                Button::PRIMARY,
                Button::PRIMARY,
                PointerType::Mouse,
            ),
            100.0,
            100.0,
            t0,
        );
        assert_eq!(d1[0].click_state, 1);
        let u1 = state.handle_event(
            &pointer_event(
                PointerEventType::UP,
                Button::PRIMARY,
                Button::NONE,
                PointerType::Mouse,
            ),
            101.0,
            101.0,
            t0 + Duration::from_millis(50),
        );
        assert_eq!(u1[0].click_state, 1);

        let d2 = state.handle_event(
            &pointer_event(
                PointerEventType::DOWN,
                Button::PRIMARY,
                Button::PRIMARY,
                PointerType::Mouse,
            ),
            102.0,
            100.0,
            t0 + Duration::from_millis(120),
        );
        assert_eq!(d2[0].click_state, 2);

        let drag = state.handle_event(
            &pointer_event(
                PointerEventType::MOVE,
                Button::NONE,
                Button::PRIMARY,
                PointerType::Mouse,
            ),
            200.0,
            100.0,
            t0 + Duration::from_millis(150),
        );
        assert_eq!(drag[0].kind, MacMouseEventKind::Dragged);
        assert_eq!(drag[0].click_state, 2);

        let u2 = state.handle_event(
            &pointer_event(
                PointerEventType::UP,
                Button::PRIMARY,
                Button::NONE,
                PointerType::Mouse,
            ),
            200.0,
            100.0,
            t0 + Duration::from_millis(200),
        );
        assert_eq!(u2[0].click_state, 2);

        // Moving away reset last_click, so a follow-up press starts back at 1.
        let d3 = state.handle_event(
            &pointer_event(
                PointerEventType::DOWN,
                Button::PRIMARY,
                Button::PRIMARY,
                PointerType::Mouse,
            ),
            200.0,
            100.0,
            t0 + Duration::from_millis(250),
        );
        assert_eq!(d3[0].click_state, 1);
    }

    #[test]
    fn boundary_events_do_not_toggle_buttons_or_break_drag() {
        let mut state = MacPointerState::new();
        let t0 = Instant::now();

        // Browser pointerenter/pointerover often carry button == PRIMARY with buttons == NONE.
        let enter = state.handle_event(
            &pointer_event(
                PointerEventType::ENTER,
                Button::PRIMARY,
                Button::NONE,
                PointerType::Mouse,
            ),
            10.0,
            10.0,
            t0,
        );
        assert!(enter.is_empty());

        state.handle_event(
            &pointer_event(
                PointerEventType::DOWN,
                Button::PRIMARY,
                Button::PRIMARY,
                PointerType::Mouse,
            ),
            10.0,
            10.0,
            t0 + Duration::from_millis(10),
        );

        // Dragging across edge with button still down should not release it.
        let leave_dragging = state.handle_event(
            &pointer_event(
                PointerEventType::LEAVE,
                Button::PRIMARY,
                Button::PRIMARY,
                PointerType::Mouse,
            ),
            10.0,
            10.0,
            t0 + Duration::from_millis(20),
        );
        assert!(leave_dragging.is_empty());

        let drag = state.handle_event(
            &pointer_event(
                PointerEventType::MOVE,
                Button::NONE,
                Button::PRIMARY,
                PointerType::Mouse,
            ),
            40.0,
            40.0,
            t0 + Duration::from_millis(30),
        );
        assert_eq!(drag[0].kind, MacMouseEventKind::Dragged);
    }

    #[test]
    fn mouse_move_releases_stale_held_button_when_buttons_mask_is_empty() {
        let mut state = MacPointerState::new();
        let t0 = Instant::now();

        state.handle_event(
            &pointer_event(
                PointerEventType::DOWN,
                Button::PRIMARY,
                Button::PRIMARY,
                PointerType::Mouse,
            ),
            10.0,
            20.0,
            t0,
        );
        let actions = state.handle_event(
            &pointer_event(
                PointerEventType::MOVE,
                Button::NONE,
                Button::NONE,
                PointerType::Mouse,
            ),
            30.0,
            40.0,
            t0 + Duration::from_millis(20),
        );
        assert_eq!(actions.len(), 2);
        assert_eq!(actions[0].kind, MacMouseEventKind::Up);
        assert_eq!(actions[0].button, MacMouseButton::Left);
        assert_eq!(actions[1].kind, MacMouseEventKind::Moved);
    }

    #[test]
    fn cancel_and_release_all_release_held_buttons() {
        let mut state = MacPointerState::new();
        let t0 = Instant::now();

        state.handle_event(
            &pointer_event(
                PointerEventType::DOWN,
                Button::PRIMARY,
                Button::PRIMARY,
                PointerType::Touch,
            ),
            15.0,
            25.0,
            t0,
        );
        let cancel = state.handle_event(
            &pointer_event(
                PointerEventType::CANCEL,
                Button::NONE,
                Button::PRIMARY,
                PointerType::Touch,
            ),
            20.0,
            30.0,
            t0 + Duration::from_millis(10),
        );
        assert_eq!(cancel.len(), 1);
        assert_eq!(cancel[0].kind, MacMouseEventKind::Up);
        assert_eq!(cancel[0].button, MacMouseButton::Left);

        state.handle_event(
            &pointer_event(
                PointerEventType::DOWN,
                Button::SECONDARY,
                Button::SECONDARY,
                PointerType::Mouse,
            ),
            55.0,
            65.0,
            t0 + Duration::from_millis(20),
        );
        let released = state.release_all();
        assert_eq!(released.len(), 1);
        assert_eq!(released[0].kind, MacMouseEventKind::Up);
        assert_eq!(released[0].button, MacMouseButton::Right);
        assert_eq!((released[0].x, released[0].y), (55.0, 65.0));
        assert!(state.release_all().is_empty());
    }

    #[test]
    fn map_global_point_preserves_negative_multimonitor_origin() {
        // Left monitor: (-1920, 0, 1920, 1080), primary monitor: (0, 0, 1920, 1080)
        // screen_coordsys = (-1920, 0, 3840, 1080)
        // left monitor geometry = (0.0, 0.0, 0.5, 1.0)
        let (x, y) = map_global_point(0.5, 0.5, (0.0, 0.0, 0.5, 1.0), (-1920.0, 0.0, 3840.0, 1080.0));
        assert_eq!((x, y), (-960.0, 540.0));
    }

    #[test]
    fn mac_keycode_maps_all_critical_keys_distinctly() {
        assert_eq!(mac_keycode("KeyA"), Some(0x00));
        assert_eq!(mac_keycode("Backspace"), Some(0x33));
        assert_eq!(mac_keycode("Delete"), Some(0x75));
        assert_eq!(mac_keycode("Enter"), Some(0x24));
        assert_eq!(mac_keycode("NumpadEnter"), Some(0x4c));
        assert_eq!(mac_keycode("ShiftLeft"), Some(0x38));
        assert_eq!(mac_keycode("ShiftRight"), Some(0x3c));
        assert_eq!(mac_keycode("ControlLeft"), Some(0x3b));
        assert_eq!(mac_keycode("ControlRight"), Some(0x3e));
        assert_eq!(mac_keycode("AltLeft"), Some(0x3a));
        assert_eq!(mac_keycode("AltRight"), Some(0x3d));
        assert_eq!(mac_keycode("MetaLeft"), Some(0x37));
        assert_eq!(mac_keycode("OSLeft"), Some(0x37));
        assert_eq!(mac_keycode("MetaRight"), Some(0x36));
        assert_eq!(mac_keycode("OSRight"), Some(0x36));
        assert!(is_mac_modifier_keycode(0x37));
        assert!(!is_mac_modifier_keycode(0x00));
    }
}
