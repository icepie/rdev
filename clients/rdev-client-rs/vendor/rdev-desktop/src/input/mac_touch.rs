use std::collections::BTreeMap;
use std::time::{Duration, Instant};

use crate::input::mac_pointer::{MacMouseAction, MacMouseButton, MacMouseEventKind};
use crate::protocol::{Button, PointerEvent, PointerEventType};

pub const MAX_TOUCH_CONTACTS: usize = 16;
pub const HID_CONTACT_BYTES: usize = 6;
pub const HID_REPORT_SIZE: usize = MAX_TOUCH_CONTACTS * HID_CONTACT_BYTES + 1;

const TOUCH_CURSOR_WAIT: Duration = Duration::from_millis(50);
const TOUCH_GESTURE_DECISION_WINDOW: Duration = Duration::from_millis(36);
const TOUCH_GESTURE_OUTPUT_INTERVAL: Duration = Duration::from_millis(8);
const TOUCH_DOUBLE_TAP_WINDOW: Duration = Duration::from_millis(250);
const TOUCH_DRAG_DELAY: Duration = Duration::from_millis(100);
const TOUCH_LONG_PRESS_DELAY: Duration = Duration::from_millis(650);
const TOUCH_TWO_FINGER_TAP_WINDOW: Duration = Duration::from_millis(250);

const TOUCH_DOUBLE_TAP_DISTANCE: f64 = 0.025;
const TOUCH_DRAG_THRESHOLD: f64 = 0.02;
const TOUCH_DRAG_IMMEDIATE_THRESHOLD: f64 = 0.035;
const TOUCH_STATIONARY_DEAD_ZONE_PT: f64 = 4.242_640_687_119_285; // hypot(3.0, 3.0)
const TOUCH_TWO_FINGER_TAP_MAX_PT: f64 = 12.0;
const TOUCH_SCROLL_GAIN: f64 = 1.2;
const MAGNIFY_SPEED_DIFF: f64 = 160.0;
const ROTATE_MIN_DEG: f64 = 10.0;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MacGestureKind {
    Magnify,
    Rotate,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MacGesturePhase {
    Began,
    Changed,
    Ended,
    Cancelled,
}

impl MacGesturePhase {
    pub fn cg_phase(self) -> i64 {
        match self {
            Self::Began => 1,
            Self::Changed => 2,
            Self::Ended => 4,
            Self::Cancelled => 8,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum MacTouchAction {
    Mouse(MacMouseAction),
    Scroll {
        dx: i32,
        dy: i32,
    },
    Gesture {
        kind: MacGestureKind,
        phase: MacGesturePhase,
        amount: f64,
    },
}

#[derive(Clone, Copy, Debug)]
struct TouchPoint {
    norm_x: f64,
    norm_y: f64,
    x: f64,
    y: f64,
    start_norm_x: f64,
    start_norm_y: f64,
    start_x: f64,
    start_y: f64,
    down_at: Instant,
}

#[derive(Clone, Copy, Debug)]
struct LastTap {
    at: Instant,
    norm_x: f64,
    norm_y: f64,
    x: f64,
    y: f64,
}

#[derive(Clone, Copy, Debug)]
struct TwoFingerAnchor {
    started_at: Instant,
    last_emit_at: Instant,
    start_p0: (f64, f64),
    start_p1: (f64, f64),
    start_cx: f64,
    start_cy: f64,
    start_sep: f64,
    start_angle_rad: f64,
    prev_cx: f64,
    prev_cy: f64,
    prev_sep: f64,
    prev_angle_rad: f64,
    max_move_pt: f64,
}

#[derive(Clone, Copy, Debug)]
enum TouchGestureMode {
    Idle,
    SinglePending {
        pointer_id: i64,
        click_state: i64,
        resolved_x: f64,
        resolved_y: f64,
        cursor_moved: bool,
    },
    SingleDrag {
        pointer_id: i64,
        click_state: i64,
        last_x: f64,
        last_y: f64,
    },
    SingleConsumed,
    TwoFingerPending(TwoFingerAnchor),
    TwoFingerScroll {
        anchor: TwoFingerAnchor,
        carry_x: f64,
        carry_y: f64,
    },
    TwoFingerMagnify {
        anchor: TwoFingerAnchor,
        pending_d_sep: f64,
    },
    TwoFingerRotate {
        anchor: TwoFingerAnchor,
        pending_d_angle_deg: f64,
    },
}

/// CanvasHost-compatible macOS multi-touch workaround state machine.
///
/// Works on all macOS versions without private entitlements or virtual HID drivers:
/// - Single finger: 50ms two-finger grace, tap/double-tap, drag (>2% + >100ms), 650ms long-press right-click
/// - Two fingers: 36ms gesture classification into native Quartz Magnify (`CGEventType(29)` subtype 8),
///   Rotate (subtype 5), smooth pixel Scroll (1.2x with sub-pixel carry), or quick two-finger tap right-click.
pub struct MacTouchWorkaround {
    contacts: BTreeMap<i64, TouchPoint>,
    mode: TouchGestureMode,
    last_tap: Option<LastTap>,
}

impl Default for MacTouchWorkaround {
    fn default() -> Self {
        Self::new()
    }
}

impl MacTouchWorkaround {
    pub fn new() -> Self {
        Self {
            contacts: BTreeMap::new(),
            mode: TouchGestureMode::Idle,
            last_tap: None,
        }
    }

    pub fn has_active_contacts(&self) -> bool {
        !self.contacts.is_empty()
    }

    pub fn handle_event(
        &mut self,
        event: &PointerEvent,
        x: f64,
        y: f64,
        now: Instant,
    ) -> Vec<MacTouchAction> {
        let mut actions = Vec::new();
        match event.event_type {
            PointerEventType::OVER | PointerEventType::ENTER => return actions,
            PointerEventType::DOWN => {
                self.on_down(event.pointer_id, event.x, event.y, x, y, now, &mut actions);
            }
            PointerEventType::MOVE => {
                self.on_move(event.pointer_id, event.x, event.y, x, y, now, &mut actions);
            }
            PointerEventType::UP => {
                self.on_up(event.pointer_id, event.x, event.y, x, y, now, &mut actions);
            }
            PointerEventType::CANCEL | PointerEventType::LEAVE | PointerEventType::OUT => {
                self.on_cancel(event.pointer_id, &mut actions);
            }
        }
        actions
    }

    /// Evaluates time-based transitions (50ms cursor move and 650ms long-press right-click)
    /// when a finger is held stationary without incoming move events.
    pub fn tick(&mut self, now: Instant) -> Vec<MacTouchAction> {
        let mut actions = Vec::new();
        if let TouchGestureMode::SinglePending {
            pointer_id,
            resolved_x,
            resolved_y,
            cursor_moved,
            ..
        } = self.mode
        {
            if let Some(contact) = self.contacts.get(&pointer_id).copied() {
                let elapsed = now.saturating_duration_since(contact.down_at);
                let dist_pt = (contact.x - contact.start_x).hypot(contact.y - contact.start_y);
                if elapsed >= TOUCH_LONG_PRESS_DELAY && dist_pt <= TOUCH_STATIONARY_DEAD_ZONE_PT {
                    emit_click(
                        MacMouseButton::Right,
                        resolved_x,
                        resolved_y,
                        1,
                        &mut actions,
                    );
                    self.last_tap = None;
                    self.mode = TouchGestureMode::SingleConsumed;
                } else if !cursor_moved && elapsed >= TOUCH_CURSOR_WAIT {
                    actions.push(MacTouchAction::Mouse(MacMouseAction {
                        kind: MacMouseEventKind::Moved,
                        button: MacMouseButton::Left,
                        x: resolved_x,
                        y: resolved_y,
                        click_state: 0,
                        dx: 0,
                        dy: 0,
                    }));
                    if let TouchGestureMode::SinglePending { cursor_moved, .. } = &mut self.mode {
                        *cursor_moved = true;
                    }
                }
            }
        }
        actions
    }

    pub fn cancel_all(&mut self) -> Vec<MacTouchAction> {
        let mut actions = Vec::new();
        match self.mode {
            TouchGestureMode::SingleDrag {
                click_state,
                last_x,
                last_y,
                ..
            } => {
                actions.push(MacTouchAction::Mouse(MacMouseAction {
                    kind: MacMouseEventKind::Up,
                    button: MacMouseButton::Left,
                    x: last_x,
                    y: last_y,
                    click_state,
                    dx: 0,
                    dy: 0,
                }));
            }
            TouchGestureMode::TwoFingerMagnify { .. } => {
                actions.push(MacTouchAction::Gesture {
                    kind: MacGestureKind::Magnify,
                    phase: MacGesturePhase::Cancelled,
                    amount: 0.0,
                });
            }
            TouchGestureMode::TwoFingerRotate { .. } => {
                actions.push(MacTouchAction::Gesture {
                    kind: MacGestureKind::Rotate,
                    phase: MacGesturePhase::Cancelled,
                    amount: 0.0,
                });
            }
            _ => {}
        }
        self.contacts.clear();
        self.mode = TouchGestureMode::Idle;
        actions
    }

    #[allow(clippy::too_many_arguments)]
    fn on_down(
        &mut self,
        pointer_id: i64,
        norm_x: f64,
        norm_y: f64,
        x: f64,
        y: f64,
        now: Instant,
        actions: &mut Vec<MacTouchAction>,
    ) {
        if self.contacts.len() >= MAX_TOUCH_CONTACTS && !self.contacts.contains_key(&pointer_id) {
            return;
        }
        self.contacts.insert(
            pointer_id,
            TouchPoint {
                norm_x,
                norm_y,
                x,
                y,
                start_norm_x: norm_x,
                start_norm_y: norm_y,
                start_x: x,
                start_y: y,
                down_at: now,
            },
        );

        match self.contacts.len() {
            1 => {
                let (click_state, resolved_x, resolved_y) = match self.last_tap {
                    Some(prev)
                        if now.saturating_duration_since(prev.at) <= TOUCH_DOUBLE_TAP_WINDOW
                            && (norm_x - prev.norm_x).hypot(norm_y - prev.norm_y)
                                <= TOUCH_DOUBLE_TAP_DISTANCE =>
                    {
                        (2, prev.x, prev.y)
                    }
                    _ => (1, x, y),
                };
                self.mode = TouchGestureMode::SinglePending {
                    pointer_id,
                    click_state,
                    resolved_x,
                    resolved_y,
                    cursor_moved: false,
                };
            }
            2 => {
                // If single-finger drag already started, release left mouse button cleanly before
                // transitioning to two-finger gesture tracking.
                if let TouchGestureMode::SingleDrag {
                    click_state,
                    last_x,
                    last_y,
                    ..
                } = self.mode
                {
                    actions.push(MacTouchAction::Mouse(MacMouseAction {
                        kind: MacMouseEventKind::Up,
                        button: MacMouseButton::Left,
                        x: last_x,
                        y: last_y,
                        click_state,
                        dx: 0,
                        dy: 0,
                    }));
                }
                self.last_tap = None;
                if let Some((p0, p1, cx, cy, sep, angle)) = self.two_finger_metrics() {
                    self.mode = TouchGestureMode::TwoFingerPending(TwoFingerAnchor {
                        started_at: now,
                        last_emit_at: now,
                        start_p0: p0,
                        start_p1: p1,
                        start_cx: cx,
                        start_cy: cy,
                        start_sep: sep,
                        start_angle_rad: angle,
                        prev_cx: cx,
                        prev_cy: cy,
                        prev_sep: sep,
                        prev_angle_rad: angle,
                        max_move_pt: 0.0,
                    });
                }
            }
            _ => {
                // 3+ fingers: cleanly end any active two-finger gesture and consume until lift.
                self.end_active_gesture(MacGesturePhase::Ended, actions);
                self.mode = TouchGestureMode::SingleConsumed;
            }
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn on_move(
        &mut self,
        pointer_id: i64,
        norm_x: f64,
        norm_y: f64,
        x: f64,
        y: f64,
        now: Instant,
        actions: &mut Vec<MacTouchAction>,
    ) {
        let Some(contact) = self.contacts.get_mut(&pointer_id) else {
            return;
        };
        contact.norm_x = norm_x;
        contact.norm_y = norm_y;
        contact.x = x;
        contact.y = y;
        let contact = *contact;

        match self.mode {
            TouchGestureMode::SinglePending {
                pointer_id: active_id,
                click_state,
                resolved_x,
                resolved_y,
                cursor_moved,
            } if active_id == pointer_id => {
                let elapsed = now.saturating_duration_since(contact.down_at);
                let dist_pt = (x - contact.start_x).hypot(y - contact.start_y);
                let norm_dist =
                    (norm_x - contact.start_norm_x).hypot(norm_y - contact.start_norm_y);

                if elapsed >= TOUCH_LONG_PRESS_DELAY && dist_pt <= TOUCH_STATIONARY_DEAD_ZONE_PT {
                    emit_click(MacMouseButton::Right, resolved_x, resolved_y, 1, actions);
                    self.last_tap = None;
                    self.mode = TouchGestureMode::SingleConsumed;
                    return;
                }

                let start_drag = (norm_dist > TOUCH_DRAG_THRESHOLD && elapsed >= TOUCH_DRAG_DELAY)
                    || norm_dist > TOUCH_DRAG_IMMEDIATE_THRESHOLD;
                if start_drag {
                    actions.push(MacTouchAction::Mouse(MacMouseAction {
                        kind: MacMouseEventKind::Down,
                        button: MacMouseButton::Left,
                        x: resolved_x,
                        y: resolved_y,
                        click_state,
                        dx: 0,
                        dy: 0,
                    }));
                    let dx = (x - resolved_x).round() as i64;
                    let dy = (y - resolved_y).round() as i64;
                    actions.push(MacTouchAction::Mouse(MacMouseAction {
                        kind: MacMouseEventKind::Dragged,
                        button: MacMouseButton::Left,
                        x,
                        y,
                        click_state,
                        dx,
                        dy,
                    }));
                    self.last_tap = None;
                    self.mode = TouchGestureMode::SingleDrag {
                        pointer_id,
                        click_state,
                        last_x: x,
                        last_y: y,
                    };
                } else if !cursor_moved && elapsed >= TOUCH_CURSOR_WAIT {
                    actions.push(MacTouchAction::Mouse(MacMouseAction {
                        kind: MacMouseEventKind::Moved,
                        button: MacMouseButton::Left,
                        x: resolved_x,
                        y: resolved_y,
                        click_state: 0,
                        dx: 0,
                        dy: 0,
                    }));
                    if let TouchGestureMode::SinglePending { cursor_moved, .. } = &mut self.mode {
                        *cursor_moved = true;
                    }
                }
            }
            TouchGestureMode::SingleDrag {
                pointer_id: active_id,
                click_state,
                last_x,
                last_y,
            } if active_id == pointer_id => {
                let dx = (x - last_x).round() as i64;
                let dy = (y - last_y).round() as i64;
                actions.push(MacTouchAction::Mouse(MacMouseAction {
                    kind: MacMouseEventKind::Dragged,
                    button: MacMouseButton::Left,
                    x,
                    y,
                    click_state,
                    dx,
                    dy,
                }));
                self.mode = TouchGestureMode::SingleDrag {
                    pointer_id,
                    click_state,
                    last_x: x,
                    last_y: y,
                };
            }
            TouchGestureMode::TwoFingerPending(mut anchor) => {
                let Some((p0, p1, cx, cy, sep, angle)) = self.two_finger_metrics() else {
                    return;
                };
                let d_cx = cx - anchor.start_cx;
                let d_cy = cy - anchor.start_cy;
                let d_centroid = d_cx.hypot(d_cy);
                let d_sep = sep - anchor.start_sep;
                let d_angle_deg = wrap_angle_deg(angle - anchor.start_angle_rad);
                anchor.max_move_pt = anchor.max_move_pt.max(d_centroid).max(d_sep.abs());

                let elapsed = now.saturating_duration_since(anchor.started_at);
                if elapsed < TOUCH_GESTURE_DECISION_WINDOW {
                    anchor.prev_cx = cx;
                    anchor.prev_cy = cy;
                    anchor.prev_sep = sep;
                    anchor.prev_angle_rad = angle;
                    self.mode = TouchGestureMode::TwoFingerPending(anchor);
                    return;
                }

                let v0x = p0.0 - anchor.start_p0.0;
                let v0y = p0.1 - anchor.start_p0.1;
                let v1x = p1.0 - anchor.start_p1.0;
                let v1y = p1.1 - anchor.start_p1.1;
                let m0 = v0x.hypot(v0y);
                let m1 = v1x.hypot(v1y);
                let dot = v0x * v1x + v0y * v1y;

                let dt = elapsed
                    .as_secs_f64()
                    .max(TOUCH_GESTURE_DECISION_WINDOW.as_secs_f64());
                let is_magnify = (d_sep.abs() - d_centroid) >= MAGNIFY_SPEED_DIFF * dt
                    || (d_sep.abs() >= 18.0 && d_sep.abs() > d_centroid * 1.35);
                // Require both fingers to have moved in non-parallel directions so a staggered
                // two-finger scroll frame (where finger 1 moves before finger 2) is never
                // misclassified as a twist rotation.
                let is_rotate = !is_magnify
                    && m0 >= 8.0
                    && m1 >= 8.0
                    && dot <= 0.25 * m0 * m1
                    && d_angle_deg.abs() >= ROTATE_MIN_DEG
                    && d_centroid < 20.0
                    && d_sep.abs() < 28.0;

                anchor.prev_cx = cx;
                anchor.prev_cy = cy;
                anchor.prev_sep = sep;
                anchor.prev_angle_rad = angle;
                anchor.last_emit_at = now;

                if is_magnify {
                    actions.push(MacTouchAction::Gesture {
                        kind: MacGestureKind::Magnify,
                        phase: MacGesturePhase::Began,
                        amount: 0.0,
                    });
                    let amount = (d_sep / 300.0).exp_m1();
                    if amount.abs() > f64::EPSILON {
                        actions.push(MacTouchAction::Gesture {
                            kind: MacGestureKind::Magnify,
                            phase: MacGesturePhase::Changed,
                            amount,
                        });
                    }
                    self.mode = TouchGestureMode::TwoFingerMagnify {
                        anchor,
                        pending_d_sep: 0.0,
                    };
                } else if is_rotate {
                    actions.push(MacTouchAction::Gesture {
                        kind: MacGestureKind::Rotate,
                        phase: MacGesturePhase::Began,
                        amount: 0.0,
                    });
                    if d_angle_deg.abs() > f64::EPSILON {
                        actions.push(MacTouchAction::Gesture {
                            kind: MacGestureKind::Rotate,
                            phase: MacGesturePhase::Changed,
                            amount: d_angle_deg,
                        });
                    }
                    self.mode = TouchGestureMode::TwoFingerRotate {
                        anchor,
                        pending_d_angle_deg: 0.0,
                    };
                } else if d_centroid >= 3.0 {
                    let mut carry_x = d_cx * TOUCH_SCROLL_GAIN;
                    let mut carry_y = d_cy * TOUCH_SCROLL_GAIN;
                    let ix = carry_x.trunc() as i32;
                    let iy = carry_y.trunc() as i32;
                    carry_x -= f64::from(ix);
                    carry_y -= f64::from(iy);
                    if ix != 0 || iy != 0 {
                        actions.push(MacTouchAction::Scroll { dx: ix, dy: iy });
                    }
                    self.mode = TouchGestureMode::TwoFingerScroll {
                        anchor,
                        carry_x,
                        carry_y,
                    };
                } else {
                    self.mode = TouchGestureMode::TwoFingerPending(anchor);
                }
            }
            TouchGestureMode::TwoFingerScroll {
                mut anchor,
                mut carry_x,
                mut carry_y,
            } => {
                let Some((_, _, cx, cy, sep, angle)) = self.two_finger_metrics() else {
                    return;
                };
                carry_x += (cx - anchor.prev_cx) * TOUCH_SCROLL_GAIN;
                carry_y += (cy - anchor.prev_cy) * TOUCH_SCROLL_GAIN;
                anchor.prev_cx = cx;
                anchor.prev_cy = cy;
                anchor.prev_sep = sep;
                anchor.prev_angle_rad = angle;
                if now.saturating_duration_since(anchor.last_emit_at)
                    >= TOUCH_GESTURE_OUTPUT_INTERVAL
                {
                    let ix = carry_x.trunc() as i32;
                    let iy = carry_y.trunc() as i32;
                    if ix != 0 || iy != 0 {
                        carry_x -= f64::from(ix);
                        carry_y -= f64::from(iy);
                        anchor.last_emit_at = now;
                        actions.push(MacTouchAction::Scroll { dx: ix, dy: iy });
                    }
                }
                self.mode = TouchGestureMode::TwoFingerScroll {
                    anchor,
                    carry_x,
                    carry_y,
                };
            }
            TouchGestureMode::TwoFingerMagnify {
                mut anchor,
                mut pending_d_sep,
            } => {
                let Some((_, _, cx, cy, sep, angle)) = self.two_finger_metrics() else {
                    return;
                };
                pending_d_sep += sep - anchor.prev_sep;
                anchor.prev_cx = cx;
                anchor.prev_cy = cy;
                anchor.prev_sep = sep;
                anchor.prev_angle_rad = angle;
                if now.saturating_duration_since(anchor.last_emit_at)
                    >= TOUCH_GESTURE_OUTPUT_INTERVAL
                    && pending_d_sep.abs() > 0.25
                {
                    let amount = (pending_d_sep / 300.0).exp_m1();
                    pending_d_sep = 0.0;
                    anchor.last_emit_at = now;
                    actions.push(MacTouchAction::Gesture {
                        kind: MacGestureKind::Magnify,
                        phase: MacGesturePhase::Changed,
                        amount,
                    });
                }
                self.mode = TouchGestureMode::TwoFingerMagnify {
                    anchor,
                    pending_d_sep,
                };
            }
            TouchGestureMode::TwoFingerRotate {
                mut anchor,
                mut pending_d_angle_deg,
            } => {
                let Some((_, _, cx, cy, sep, angle)) = self.two_finger_metrics() else {
                    return;
                };
                pending_d_angle_deg += wrap_angle_deg(angle - anchor.prev_angle_rad);
                anchor.prev_cx = cx;
                anchor.prev_cy = cy;
                anchor.prev_sep = sep;
                anchor.prev_angle_rad = angle;
                if now.saturating_duration_since(anchor.last_emit_at)
                    >= TOUCH_GESTURE_OUTPUT_INTERVAL
                    && pending_d_angle_deg.abs() > 0.25
                {
                    let amount = pending_d_angle_deg;
                    pending_d_angle_deg = 0.0;
                    anchor.last_emit_at = now;
                    actions.push(MacTouchAction::Gesture {
                        kind: MacGestureKind::Rotate,
                        phase: MacGesturePhase::Changed,
                        amount,
                    });
                }
                self.mode = TouchGestureMode::TwoFingerRotate {
                    anchor,
                    pending_d_angle_deg,
                };
            }
            TouchGestureMode::Idle | TouchGestureMode::SingleConsumed => {}
            TouchGestureMode::SinglePending { .. } | TouchGestureMode::SingleDrag { .. } => {}
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn on_up(
        &mut self,
        pointer_id: i64,
        norm_x: f64,
        norm_y: f64,
        x: f64,
        y: f64,
        now: Instant,
        actions: &mut Vec<MacTouchAction>,
    ) {
        let Some(contact) = self.contacts.remove(&pointer_id) else {
            return;
        };

        match self.mode {
            TouchGestureMode::SinglePending {
                pointer_id: active_id,
                click_state,
                resolved_x,
                resolved_y,
                ..
            } if active_id == pointer_id => {
                let elapsed = now.saturating_duration_since(contact.down_at);
                let dist_pt = (x - contact.start_x).hypot(y - contact.start_y);
                if elapsed >= TOUCH_LONG_PRESS_DELAY && dist_pt <= TOUCH_STATIONARY_DEAD_ZONE_PT {
                    emit_click(MacMouseButton::Right, resolved_x, resolved_y, 1, actions);
                    self.last_tap = None;
                } else {
                    emit_click(
                        MacMouseButton::Left,
                        resolved_x,
                        resolved_y,
                        click_state,
                        actions,
                    );
                    if click_state == 1 {
                        self.last_tap = Some(LastTap {
                            at: now,
                            norm_x,
                            norm_y,
                            x: resolved_x,
                            y: resolved_y,
                        });
                    } else {
                        self.last_tap = None;
                    }
                }
            }
            TouchGestureMode::SingleDrag {
                pointer_id: active_id,
                click_state,
                last_x,
                last_y,
            } if active_id == pointer_id => {
                let dx = (x - last_x).round() as i64;
                let dy = (y - last_y).round() as i64;
                actions.push(MacTouchAction::Mouse(MacMouseAction {
                    kind: MacMouseEventKind::Up,
                    button: MacMouseButton::Left,
                    x,
                    y,
                    click_state,
                    dx,
                    dy,
                }));
            }
            TouchGestureMode::TwoFingerPending(anchor) => {
                let elapsed = now.saturating_duration_since(anchor.started_at);
                if elapsed <= TOUCH_TWO_FINGER_TAP_WINDOW
                    && anchor.max_move_pt <= TOUCH_TWO_FINGER_TAP_MAX_PT
                {
                    emit_click(
                        MacMouseButton::Right,
                        anchor.start_cx,
                        anchor.start_cy,
                        1,
                        actions,
                    );
                }
            }
            TouchGestureMode::TwoFingerScroll {
                carry_x, carry_y, ..
            } => {
                let ix = carry_x.round() as i32;
                let iy = carry_y.round() as i32;
                if ix != 0 || iy != 0 {
                    actions.push(MacTouchAction::Scroll { dx: ix, dy: iy });
                }
            }
            TouchGestureMode::TwoFingerMagnify { pending_d_sep, .. } => {
                if pending_d_sep.abs() > 0.25 {
                    actions.push(MacTouchAction::Gesture {
                        kind: MacGestureKind::Magnify,
                        phase: MacGesturePhase::Changed,
                        amount: (pending_d_sep / 300.0).exp_m1(),
                    });
                }
                actions.push(MacTouchAction::Gesture {
                    kind: MacGestureKind::Magnify,
                    phase: MacGesturePhase::Ended,
                    amount: 0.0,
                });
            }
            TouchGestureMode::TwoFingerRotate {
                pending_d_angle_deg,
                ..
            } => {
                if pending_d_angle_deg.abs() > 0.25 {
                    actions.push(MacTouchAction::Gesture {
                        kind: MacGestureKind::Rotate,
                        phase: MacGesturePhase::Changed,
                        amount: pending_d_angle_deg,
                    });
                }
                actions.push(MacTouchAction::Gesture {
                    kind: MacGestureKind::Rotate,
                    phase: MacGesturePhase::Ended,
                    amount: 0.0,
                });
            }
            TouchGestureMode::Idle | TouchGestureMode::SingleConsumed => {}
            TouchGestureMode::SinglePending { .. } | TouchGestureMode::SingleDrag { .. } => {}
        }

        if self.contacts.is_empty() {
            self.mode = TouchGestureMode::Idle;
        } else {
            self.mode = TouchGestureMode::SingleConsumed;
        }
    }

    fn on_cancel(&mut self, pointer_id: i64, actions: &mut Vec<MacTouchAction>) {
        if self.contacts.remove(&pointer_id).is_none() {
            return;
        }
        match self.mode {
            TouchGestureMode::SingleDrag {
                pointer_id: active_id,
                click_state,
                last_x,
                last_y,
            } if active_id == pointer_id => {
                actions.push(MacTouchAction::Mouse(MacMouseAction {
                    kind: MacMouseEventKind::Up,
                    button: MacMouseButton::Left,
                    x: last_x,
                    y: last_y,
                    click_state,
                    dx: 0,
                    dy: 0,
                }));
            }
            TouchGestureMode::TwoFingerMagnify { .. } => {
                actions.push(MacTouchAction::Gesture {
                    kind: MacGestureKind::Magnify,
                    phase: MacGesturePhase::Cancelled,
                    amount: 0.0,
                });
            }
            TouchGestureMode::TwoFingerRotate { .. } => {
                actions.push(MacTouchAction::Gesture {
                    kind: MacGestureKind::Rotate,
                    phase: MacGesturePhase::Cancelled,
                    amount: 0.0,
                });
            }
            _ => {}
        }
        if self.contacts.is_empty() {
            self.mode = TouchGestureMode::Idle;
        } else {
            self.mode = TouchGestureMode::SingleConsumed;
        }
    }

    fn end_active_gesture(&mut self, phase: MacGesturePhase, actions: &mut Vec<MacTouchAction>) {
        match self.mode {
            TouchGestureMode::TwoFingerMagnify { .. } => {
                actions.push(MacTouchAction::Gesture {
                    kind: MacGestureKind::Magnify,
                    phase,
                    amount: 0.0,
                });
            }
            TouchGestureMode::TwoFingerRotate { .. } => {
                actions.push(MacTouchAction::Gesture {
                    kind: MacGestureKind::Rotate,
                    phase,
                    amount: 0.0,
                });
            }
            _ => {}
        }
    }

    fn two_finger_metrics(&self) -> Option<((f64, f64), (f64, f64), f64, f64, f64, f64)> {
        let mut iter = self.contacts.values();
        let a = iter.next()?;
        let b = iter.next()?;
        let cx = (a.x + b.x) * 0.5;
        let cy = (a.y + b.y) * 0.5;
        let dx = b.x - a.x;
        let dy = b.y - a.y;
        Some(((a.x, a.y), (b.x, b.y), cx, cy, dx.hypot(dy), dy.atan2(dx)))
    }
}

fn emit_click(
    button: MacMouseButton,
    x: f64,
    y: f64,
    click_state: i64,
    actions: &mut Vec<MacTouchAction>,
) {
    actions.push(MacTouchAction::Mouse(MacMouseAction {
        kind: MacMouseEventKind::Down,
        button,
        x,
        y,
        click_state,
        dx: 0,
        dy: 0,
    }));
    actions.push(MacTouchAction::Mouse(MacMouseAction {
        kind: MacMouseEventKind::Up,
        button,
        x,
        y,
        click_state,
        dx: 0,
        dy: 0,
    }));
}

fn wrap_angle_deg(delta_rad: f64) -> f64 {
    let mut deg = delta_rad.to_degrees();
    while deg > 180.0 {
        deg -= 360.0;
    }
    while deg < -180.0 {
        deg += 360.0;
    }
    deg
}

// ---------------------------------------------------------------------------
// Native Quartz Pen (kCGEventTabletProximity + TabletPoint)
// ---------------------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum MacPenAction {
    Proximity {
        entering: bool,
        eraser: bool,
        device_id: i64,
    },
    Point {
        kind: MacMouseEventKind,
        button: MacMouseButton,
        x: f64,
        y: f64,
        pressure: f64,
        tilt_x: f64,
        tilt_y: f64,
        rotation: f64,
        buttons_mask: i64,
        device_id: i64,
    },
}

pub struct MacPenState {
    in_proximity: bool,
    eraser: bool,
    tip_down: bool,
    barrel_down: bool,
    device_id: i64,
    last_point: (f64, f64),
}

impl Default for MacPenState {
    fn default() -> Self {
        Self::new()
    }
}

impl MacPenState {
    pub fn new() -> Self {
        Self {
            in_proximity: false,
            eraser: false,
            tip_down: false,
            barrel_down: false,
            device_id: 1,
            last_point: (0.0, 0.0),
        }
    }

    pub fn handle_event(&mut self, event: &PointerEvent, x: f64, y: f64) -> Vec<MacPenAction> {
        let mut actions = Vec::new();
        self.last_point = (x, y);

        match event.event_type {
            PointerEventType::LEAVE | PointerEventType::OUT | PointerEventType::CANCEL => {
                return self.cancel();
            }
            PointerEventType::OVER | PointerEventType::ENTER => {
                let eraser =
                    event.buttons.contains(Button::ERASER) || event.button == Button::ERASER;
                self.ensure_proximity(eraser, &mut actions);
                return actions;
            }
            _ => {}
        }

        let eraser = event.buttons.contains(Button::ERASER) || event.button == Button::ERASER;
        let barrel = event.buttons.contains(Button::SECONDARY) || event.button == Button::SECONDARY;
        self.ensure_proximity(eraser, &mut actions);

        let pressure = event.pressure.clamp(0.0, 1.0);
        let tilt_x = (f64::from(event.tilt_x.clamp(-90, 90))) / 90.0;
        let tilt_y = (f64::from(event.tilt_y.clamp(-90, 90))) / 90.0;
        let rotation = f64::from(event.twist.rem_euclid(360));

        let build_buttons_mask = |tip: bool, barrel_flag: bool| -> i64 {
            let mut mask = 0i64;
            if tip {
                mask |= 1;
            }
            if barrel_flag {
                mask |= 2;
            }
            mask
        };

        match event.event_type {
            PointerEventType::DOWN => {
                if event.button == Button::SECONDARY {
                    self.barrel_down = true;
                    actions.push(MacPenAction::Point {
                        kind: MacMouseEventKind::Down,
                        button: MacMouseButton::Right,
                        x,
                        y,
                        pressure: pressure.max(0.5),
                        tilt_x,
                        tilt_y,
                        rotation,
                        buttons_mask: build_buttons_mask(self.tip_down, true),
                        device_id: self.device_id,
                    });
                } else {
                    self.tip_down = true;
                    let p = if pressure > 0.0 { pressure } else { 0.5 };
                    actions.push(MacPenAction::Point {
                        kind: MacMouseEventKind::Down,
                        button: MacMouseButton::Left,
                        x,
                        y,
                        pressure: p,
                        tilt_x,
                        tilt_y,
                        rotation,
                        buttons_mask: build_buttons_mask(true, barrel),
                        device_id: self.device_id,
                    });
                }
            }
            PointerEventType::UP => {
                if event.button == Button::SECONDARY && self.barrel_down {
                    self.barrel_down = false;
                    actions.push(MacPenAction::Point {
                        kind: MacMouseEventKind::Up,
                        button: MacMouseButton::Right,
                        x,
                        y,
                        pressure: 0.0,
                        tilt_x,
                        tilt_y,
                        rotation,
                        buttons_mask: build_buttons_mask(self.tip_down, false),
                        device_id: self.device_id,
                    });
                } else if self.tip_down || event.button == Button::PRIMARY || eraser {
                    self.tip_down = false;
                    actions.push(MacPenAction::Point {
                        kind: MacMouseEventKind::Up,
                        button: MacMouseButton::Left,
                        x,
                        y,
                        pressure: 0.0,
                        tilt_x,
                        tilt_y,
                        rotation,
                        buttons_mask: build_buttons_mask(false, barrel),
                        device_id: self.device_id,
                    });
                }
            }
            PointerEventType::MOVE => {
                let in_contact = self.tip_down
                    || event.buttons.contains(Button::PRIMARY)
                    || event.buttons.contains(Button::ERASER);
                if in_contact && !self.tip_down {
                    self.tip_down = true;
                    let p = if pressure > 0.0 { pressure } else { 0.5 };
                    actions.push(MacPenAction::Point {
                        kind: MacMouseEventKind::Down,
                        button: MacMouseButton::Left,
                        x,
                        y,
                        pressure: p,
                        tilt_x,
                        tilt_y,
                        rotation,
                        buttons_mask: build_buttons_mask(true, barrel),
                        device_id: self.device_id,
                    });
                } else if !in_contact && self.tip_down {
                    self.tip_down = false;
                    actions.push(MacPenAction::Point {
                        kind: MacMouseEventKind::Up,
                        button: MacMouseButton::Left,
                        x,
                        y,
                        pressure: 0.0,
                        tilt_x,
                        tilt_y,
                        rotation,
                        buttons_mask: build_buttons_mask(false, barrel),
                        device_id: self.device_id,
                    });
                }
                let (kind, button, p) = if self.tip_down {
                    (
                        MacMouseEventKind::Dragged,
                        MacMouseButton::Left,
                        if pressure > 0.0 { pressure } else { 0.5 },
                    )
                } else if self.barrel_down {
                    (MacMouseEventKind::Dragged, MacMouseButton::Right, pressure)
                } else {
                    (MacMouseEventKind::Moved, MacMouseButton::Left, 0.0)
                };
                actions.push(MacPenAction::Point {
                    kind,
                    button,
                    x,
                    y,
                    pressure: p,
                    tilt_x,
                    tilt_y,
                    rotation,
                    buttons_mask: build_buttons_mask(self.tip_down, self.barrel_down || barrel),
                    device_id: self.device_id,
                });
            }
            _ => {}
        }

        actions
    }

    pub fn cancel(&mut self) -> Vec<MacPenAction> {
        let mut actions = Vec::new();
        let (x, y) = self.last_point;
        if self.tip_down {
            self.tip_down = false;
            actions.push(MacPenAction::Point {
                kind: MacMouseEventKind::Up,
                button: MacMouseButton::Left,
                x,
                y,
                pressure: 0.0,
                tilt_x: 0.0,
                tilt_y: 0.0,
                rotation: 0.0,
                buttons_mask: 0,
                device_id: self.device_id,
            });
        }
        if self.barrel_down {
            self.barrel_down = false;
            actions.push(MacPenAction::Point {
                kind: MacMouseEventKind::Up,
                button: MacMouseButton::Right,
                x,
                y,
                pressure: 0.0,
                tilt_x: 0.0,
                tilt_y: 0.0,
                rotation: 0.0,
                buttons_mask: 0,
                device_id: self.device_id,
            });
        }
        if self.in_proximity {
            self.in_proximity = false;
            actions.push(MacPenAction::Proximity {
                entering: false,
                eraser: self.eraser,
                device_id: self.device_id,
            });
        }
        actions
    }

    fn ensure_proximity(&mut self, eraser: bool, actions: &mut Vec<MacPenAction>) {
        if self.in_proximity && self.eraser != eraser {
            actions.push(MacPenAction::Proximity {
                entering: false,
                eraser: self.eraser,
                device_id: self.device_id,
            });
            self.in_proximity = false;
        }
        if !self.in_proximity {
            self.eraser = eraser;
            self.in_proximity = true;
            actions.push(MacPenAction::Proximity {
                entering: true,
                eraser,
                device_id: self.device_id,
            });
        }
    }
}

// ---------------------------------------------------------------------------
// macOS 27+ Virtual HID Multi-Touch Descriptor & 97-byte Report Encoder
// ---------------------------------------------------------------------------

const HID_TOUCH_HEADER: [u8; 6] = [
    0x05, 0x0d, // Usage Page (Digitizers)
    0x09, 0x04, // Usage (Touch Screen)
    0xa1, 0x01, // Collection (Application)
];

const HID_TOUCH_FINGER_COLLECTION: [u8; 56] = [
    0x05, 0x0d, // Usage Page (Digitizers)
    0x09, 0x22, // Usage (Finger)
    0xa1, 0x02, // Collection (Logical)
    0x09, 0x42, //   Usage (Tip Switch)
    0x09, 0x32, //   Usage (In Range)
    0x09, 0x47, //   Usage (Confidence)
    0x15, 0x00, //   Logical Minimum (0)
    0x25, 0x01, //   Logical Maximum (1)
    0x75, 0x01, //   Report Size (1)
    0x95, 0x03, //   Report Count (3)
    0x81, 0x02, //   Input (Data, Var, Abs)
    0x75, 0x05, //   Report Size (5)
    0x95, 0x01, //   Report Count (1)
    0x81, 0x03, //   Input (Const, Var, Abs)
    0x09, 0x51, //   Usage (Contact Identifier)
    0x25, 0x7f, //   Logical Maximum (127)
    0x75, 0x08, //   Report Size (8)
    0x95, 0x01, //   Report Count (1)
    0x81, 0x02, //   Input (Data, Var, Abs)
    0x05, 0x01, //   Usage Page (Generic Desktop)
    0x09, 0x30, //   Usage (X)
    0x09, 0x31, //   Usage (Y)
    0x27, 0xff, 0xff, 0x00, 0x00, // Logical Maximum (65535)
    0x75, 0x10, //   Report Size (16)
    0x95, 0x02, //   Report Count (2)
    0x81, 0x02, //   Input (Data, Var, Abs)
    0xc0, // End Collection (Logical)
];

const HID_TOUCH_TRAILER: [u8; 15] = [
    0x05,
    0x0d, // Usage Page (Digitizers)
    0x09,
    0x54, // Usage (Contact Count)
    0x15,
    0x00, // Logical Minimum (0)
    0x25,
    MAX_TOUCH_CONTACTS as u8, // Logical Maximum (16)
    0x75,
    0x08, // Report Size (8)
    0x95,
    0x01, // Report Count (1)
    0x81,
    0x02, // Input (Data, Var, Abs)
    0xc0, // End Collection (Application)
];

pub fn create_touch_hid_descriptor() -> Vec<u8> {
    let mut desc = Vec::with_capacity(
        HID_TOUCH_HEADER.len()
            + HID_TOUCH_FINGER_COLLECTION.len() * MAX_TOUCH_CONTACTS
            + HID_TOUCH_TRAILER.len(),
    );
    desc.extend_from_slice(&HID_TOUCH_HEADER);
    for _ in 0..MAX_TOUCH_CONTACTS {
        desc.extend_from_slice(&HID_TOUCH_FINGER_COLLECTION);
    }
    desc.extend_from_slice(&HID_TOUCH_TRAILER);
    desc
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct HidContactState {
    pub slot_id: u8,
    pub flags: u8,
    pub x: u16,
    pub y: u16,
}

const HID_FLAG_TIP_SWITCH: u8 = 0x01;
const HID_FLAG_IN_RANGE: u8 = 0x02;
const HID_FLAG_CONFIDENCE: u8 = 0x04;

pub struct MacHidTouchContacts {
    slots: [Option<(i64, HidContactState)>; MAX_TOUCH_CONTACTS],
}

impl Default for MacHidTouchContacts {
    fn default() -> Self {
        Self::new()
    }
}

impl MacHidTouchContacts {
    pub fn new() -> Self {
        Self {
            slots: [None; MAX_TOUCH_CONTACTS],
        }
    }

    pub fn update(&mut self, event: &PointerEvent) -> Option<[u8; HID_REPORT_SIZE]> {
        match event.event_type {
            PointerEventType::OVER | PointerEventType::ENTER => return None,
            PointerEventType::DOWN | PointerEventType::MOVE => {
                let x = normalized_to_u16(event.x);
                let y = normalized_to_u16(event.y);
                let idx = self.find_or_alloc_slot(event.pointer_id)?;
                self.slots[idx] = Some((
                    event.pointer_id,
                    HidContactState {
                        slot_id: (idx + 1) as u8,
                        flags: HID_FLAG_TIP_SWITCH | HID_FLAG_IN_RANGE | HID_FLAG_CONFIDENCE,
                        x,
                        y,
                    },
                ));
                Some(self.encode_report())
            }
            PointerEventType::UP
            | PointerEventType::CANCEL
            | PointerEventType::LEAVE
            | PointerEventType::OUT => {
                let idx = self.find_slot(event.pointer_id)?;
                let x = normalized_to_u16(event.x);
                let y = normalized_to_u16(event.y);
                let flags = if matches!(event.event_type, PointerEventType::CANCEL) {
                    0
                } else {
                    HID_FLAG_CONFIDENCE
                };
                self.slots[idx] = Some((
                    event.pointer_id,
                    HidContactState {
                        slot_id: (idx + 1) as u8,
                        flags,
                        x,
                        y,
                    },
                ));
                let report = self.encode_report();
                self.slots[idx] = None;
                Some(report)
            }
        }
    }

    pub fn cancel_all(&mut self) -> Option<[u8; HID_REPORT_SIZE]> {
        let mut had_any = false;
        for slot in &mut self.slots {
            if let Some((_, state)) = slot {
                had_any = true;
                state.flags = 0;
            }
        }
        if !had_any {
            return None;
        }
        let report = self.encode_report();
        self.slots = [None; MAX_TOUCH_CONTACTS];
        Some(report)
    }

    fn find_slot(&self, pointer_id: i64) -> Option<usize> {
        self.slots
            .iter()
            .position(|slot| matches!(slot, Some((id, _)) if *id == pointer_id))
    }

    fn find_or_alloc_slot(&self, pointer_id: i64) -> Option<usize> {
        if let Some(idx) = self.find_slot(pointer_id) {
            return Some(idx);
        }
        self.slots.iter().position(|slot| slot.is_none())
    }

    fn encode_report(&self) -> [u8; HID_REPORT_SIZE] {
        let mut report = [0u8; HID_REPORT_SIZE];
        let mut count = 0u8;
        for slot in self.slots.iter().flatten() {
            let state = slot.1;
            let offset = usize::from(count) * HID_CONTACT_BYTES;
            report[offset] = state.flags;
            report[offset + 1] = state.slot_id;
            let [x_lo, x_hi] = state.x.to_le_bytes();
            let [y_lo, y_hi] = state.y.to_le_bytes();
            report[offset + 2] = x_lo;
            report[offset + 3] = x_hi;
            report[offset + 4] = y_lo;
            report[offset + 5] = y_hi;
            count += 1;
        }
        report[HID_REPORT_SIZE - 1] = count;
        report
    }
}

fn normalized_to_u16(value: f64) -> u16 {
    if !value.is_finite() {
        return 0;
    }
    (value.clamp(0.0, 1.0) * 65535.0).round() as u16
}

pub fn parse_macos_major_version(version_str: &str) -> Option<u32> {
    version_str.trim().split('.').next()?.parse::<u32>().ok()
}

// ---------------------------------------------------------------------------
// macOS CoreGraphics & Dynamic IOKit HID Runtime Implementation
// ---------------------------------------------------------------------------

#[cfg(target_os = "macos")]
pub mod macos_runtime {
    use std::ffi::{c_char, c_void, CStr, CString};
    use std::ptr;
    use std::thread;
    use std::time::{Duration, Instant};

    use core_foundation::base::{CFRelease, CFTypeRef, TCFType};
    use core_foundation::boolean::CFBoolean;
    use core_foundation::data::CFData;
    use core_foundation::dictionary::CFMutableDictionary;
    use core_foundation::number::CFNumber;
    use core_foundation::string::CFString;
    use core_graphics::event::{
        CGEvent, CGEventFlags, CGEventTapLocation, CGEventType, CGMouseButton, EventField,
        ScrollEventUnit,
    };
    use core_graphics::event_source::{CGEventSource, CGEventSourceStateID};
    use core_graphics::geometry::CGPoint;
    use tracing::{info, warn};

    use super::{
        create_touch_hid_descriptor, parse_macos_major_version, MacGestureKind, MacGesturePhase,
        MacHidTouchContacts, MacPenAction, HID_REPORT_SIZE,
    };
    use crate::input::mac_pointer::{MacMouseButton, MacMouseEventKind};
    use crate::protocol::PointerEvent;

    const CG_EVENT_TYPE_GESTURE: u32 = 29;
    const CG_EVENT_TYPE_TABLET_PROXIMITY: u32 = 24;
    const CG_GESTURE_FLAGS: u64 = 0x100;
    const CG_FIELD_GESTURE_TYPE: u32 = 0x6e;
    const CG_FIELD_GESTURE_PHASE: u32 = 0x84;
    const CG_FIELD_GESTURE_MAGNIFY: u32 = 0x71;
    const CG_FIELD_GESTURE_ROTATE: u32 = 0x72;
    const CG_GESTURE_SUBTYPE_ROTATE: i64 = 5;
    const CG_GESTURE_SUBTYPE_MAGNIFY: i64 = 8;

    const TABLET_PROX_VENDOR_ID: u32 = 100;
    const TABLET_PROX_TABLET_ID: u32 = 101;
    const TABLET_PROX_POINTER_ID: u32 = 102;
    const TABLET_PROX_DEVICE_ID: u32 = 103;
    const TABLET_PROX_SYSTEM_TABLET_ID: u32 = 104;
    const TABLET_PROX_POINTER_TYPE: u32 = 108;
    const TABLET_PROX_ENTER_PROXIMITY: u32 = 109;

    const TABLET_POINT_BUTTONS: u32 = 18;
    const TABLET_POINT_PRESSURE: u32 = 19;
    const TABLET_POINT_TILT_X: u32 = 20;
    const TABLET_POINT_TILT_Y: u32 = 21;
    const TABLET_POINT_ROTATION: u32 = 22;
    const TABLET_POINT_DEVICE_ID: u32 = 24;

    const NX_SUBTYPE_TABLET_POINT: i64 = 1;
    const TABLET_POINTER_TYPE_PEN: i64 = 1;
    const TABLET_POINTER_TYPE_ERASER: i64 = 3;

    #[link(name = "CoreGraphics", kind = "framework")]
    extern "C" {
        fn CGEventCreate(source: *const c_void) -> *mut c_void;
        fn CGEventSetType(event: *mut c_void, event_type: u32);
        fn CGEventSetFlags(event: *mut c_void, flags: u64);
        fn CGEventSetIntegerValueField(event: *mut c_void, field: u32, value: i64);
        fn CGEventSetDoubleValueField(event: *mut c_void, field: u32, value: f64);
        fn CGEventPost(tap: u32, event: *mut c_void);
    }

    extern "C" {
        fn mach_absolute_time() -> u64;
        fn CFUUIDCreateString(allocator: CFTypeRef, uuid: CFTypeRef) -> CFTypeRef;
    }

    pub fn post_mac_touch_scroll(dx: i32, dy: i32) {
        if dx == 0 && dy == 0 {
            return;
        }
        let Ok(source) = CGEventSource::new(CGEventSourceStateID::HIDSystemState) else {
            warn!("Could not create CGEventSource for touch scroll");
            return;
        };
        let Ok(event) = CGEvent::new_scroll_event(source, ScrollEventUnit::PIXEL, 2, dy, dx, 0)
        else {
            warn!("Could not create touch scroll event");
            return;
        };
        event.post(CGEventTapLocation::HID);
    }

    pub fn post_mac_gesture(kind: MacGestureKind, phase: MacGesturePhase, amount: f64) {
        unsafe {
            let ev = CGEventCreate(ptr::null());
            if ev.is_null() {
                warn!("Could not create CoreGraphics gesture event");
                return;
            }
            CGEventSetType(ev, CG_EVENT_TYPE_GESTURE);
            CGEventSetFlags(ev, CG_GESTURE_FLAGS);
            let subtype = match kind {
                MacGestureKind::Magnify => CG_GESTURE_SUBTYPE_MAGNIFY,
                MacGestureKind::Rotate => CG_GESTURE_SUBTYPE_ROTATE,
            };
            CGEventSetIntegerValueField(ev, CG_FIELD_GESTURE_TYPE, subtype);
            CGEventSetIntegerValueField(ev, CG_FIELD_GESTURE_PHASE, phase.cg_phase());
            match kind {
                MacGestureKind::Magnify => {
                    CGEventSetDoubleValueField(ev, CG_FIELD_GESTURE_MAGNIFY, amount);
                }
                MacGestureKind::Rotate => {
                    CGEventSetDoubleValueField(ev, CG_FIELD_GESTURE_ROTATE, amount);
                }
            }
            CGEventPost(0, ev); // kCGHIDEventTap = 0
            CFRelease(ev as CFTypeRef);
        }
    }

    pub fn post_mac_pen_action(action: &MacPenAction) {
        match *action {
            MacPenAction::Proximity {
                entering,
                eraser,
                device_id,
            } => unsafe {
                let ev = CGEventCreate(ptr::null());
                if ev.is_null() {
                    warn!("Could not create CoreGraphics tablet proximity event");
                    return;
                }
                CGEventSetType(ev, CG_EVENT_TYPE_TABLET_PROXIMITY);
                CGEventSetIntegerValueField(ev, TABLET_PROX_VENDOR_ID, 0x1209);
                CGEventSetIntegerValueField(ev, TABLET_PROX_TABLET_ID, 1);
                CGEventSetIntegerValueField(ev, TABLET_PROX_POINTER_ID, 1);
                CGEventSetIntegerValueField(ev, TABLET_PROX_DEVICE_ID, device_id);
                CGEventSetIntegerValueField(ev, TABLET_PROX_SYSTEM_TABLET_ID, 1);
                CGEventSetIntegerValueField(
                    ev,
                    TABLET_PROX_POINTER_TYPE,
                    if eraser {
                        TABLET_POINTER_TYPE_ERASER
                    } else {
                        TABLET_POINTER_TYPE_PEN
                    },
                );
                CGEventSetIntegerValueField(
                    ev,
                    TABLET_PROX_ENTER_PROXIMITY,
                    if entering { 1 } else { 0 },
                );
                CGEventPost(0, ev);
                CFRelease(ev as CFTypeRef);
            },
            MacPenAction::Point {
                kind,
                button,
                x,
                y,
                pressure,
                tilt_x,
                tilt_y,
                rotation,
                buttons_mask,
                device_id,
            } => {
                let Ok(source) = CGEventSource::new(CGEventSourceStateID::HIDSystemState) else {
                    warn!("Could not create CGEventSource for pen input");
                    return;
                };
                let (event_type, cg_button) = match (kind, button) {
                    (MacMouseEventKind::Moved, _) => (CGEventType::MouseMoved, CGMouseButton::Left),
                    (MacMouseEventKind::Down, MacMouseButton::Right) => {
                        (CGEventType::RightMouseDown, CGMouseButton::Right)
                    }
                    (MacMouseEventKind::Up, MacMouseButton::Right) => {
                        (CGEventType::RightMouseUp, CGMouseButton::Right)
                    }
                    (MacMouseEventKind::Dragged, MacMouseButton::Right) => {
                        (CGEventType::RightMouseDragged, CGMouseButton::Right)
                    }
                    (MacMouseEventKind::Down, _) => {
                        (CGEventType::LeftMouseDown, CGMouseButton::Left)
                    }
                    (MacMouseEventKind::Up, _) => (CGEventType::LeftMouseUp, CGMouseButton::Left),
                    (MacMouseEventKind::Dragged, _) => {
                        (CGEventType::LeftMouseDragged, CGMouseButton::Left)
                    }
                };
                let Ok(event) =
                    CGEvent::new_mouse_event(source, event_type, CGPoint::new(x, y), cg_button)
                else {
                    warn!("Could not create pen mouse event");
                    return;
                };
                event.set_flags(CGEventFlags::empty());
                event.set_integer_value_field(
                    EventField::MOUSE_EVENT_SUB_TYPE,
                    NX_SUBTYPE_TABLET_POINT,
                );
                event.set_integer_value_field(TABLET_POINT_BUTTONS, buttons_mask);
                event.set_double_value_field(TABLET_POINT_PRESSURE, pressure);
                event.set_double_value_field(TABLET_POINT_TILT_X, tilt_x);
                event.set_double_value_field(TABLET_POINT_TILT_Y, tilt_y);
                event.set_double_value_field(TABLET_POINT_ROTATION, rotation);
                event.set_integer_value_field(TABLET_POINT_DEVICE_ID, device_id);
                event.post(CGEventTapLocation::HID);
            }
        }
    }

    type FnCreateUserDevice = unsafe extern "C" fn(CFTypeRef, CFTypeRef) -> *mut c_void;
    type FnCopyService = unsafe extern "C" fn(*mut c_void) -> u32;
    type FnHandleReport = unsafe extern "C" fn(*mut c_void, u64, *const u8, isize) -> i32;
    type FnCreateIterator = unsafe extern "C" fn(u32, *const c_char, u32, *mut u32) -> i32;
    type FnIteratorNext = unsafe extern "C" fn(u32) -> u32;
    type FnObjectConformsTo = unsafe extern "C" fn(u32, *const c_char) -> u32;
    type FnObjectRelease = unsafe extern "C" fn(u32) -> i32;
    type FnDisplayCreateUuid = unsafe extern "C" fn(u32) -> CFTypeRef;

    struct HidApi {
        _iokit_handle: *mut c_void,
        create_user_device: FnCreateUserDevice,
        copy_service: Option<FnCopyService>,
        handle_report: FnHandleReport,
        create_iterator: Option<FnCreateIterator>,
        iterator_next: Option<FnIteratorNext>,
        object_conforms_to: Option<FnObjectConformsTo>,
        object_release: Option<FnObjectRelease>,
        display_create_uuid: Option<FnDisplayCreateUuid>,
    }

    impl HidApi {
        fn load() -> Option<Self> {
            unsafe {
                let path = CString::new("/System/Library/Frameworks/IOKit.framework/IOKit").ok()?;
                let handle = libc::dlopen(path.as_ptr(), libc::RTLD_LAZY);
                if handle.is_null() {
                    return None;
                }
                let create_user_device: FnCreateUserDevice =
                    dlsym_fn(handle, b"IOHIDUserDeviceCreateWithProperties\0")?;
                let handle_report: FnHandleReport =
                    dlsym_fn(handle, b"IOHIDUserDeviceHandleReportWithTimeStamp\0")?;
                let copy_service: Option<FnCopyService> =
                    dlsym_fn(handle, b"IOHIDUserDeviceCopyService\0");
                let create_iterator: Option<FnCreateIterator> =
                    dlsym_fn(handle, b"IORegistryEntryCreateIterator\0");
                let iterator_next: Option<FnIteratorNext> = dlsym_fn(handle, b"IOIteratorNext\0");
                let object_conforms_to: Option<FnObjectConformsTo> =
                    dlsym_fn(handle, b"IOObjectConformsTo\0");
                let object_release: Option<FnObjectRelease> =
                    dlsym_fn(handle, b"IOObjectRelease\0");
                let display_create_uuid: Option<FnDisplayCreateUuid> =
                    dlsym_fn(libc::RTLD_DEFAULT, b"CGDisplayCreateUUIDFromDisplayID\0");

                Some(Self {
                    _iokit_handle: handle,
                    create_user_device,
                    copy_service,
                    handle_report,
                    create_iterator,
                    iterator_next,
                    object_conforms_to,
                    object_release,
                    display_create_uuid,
                })
            }
        }
    }

    unsafe fn dlsym_fn<T: Copy>(handle: *mut c_void, name: &[u8]) -> Option<T> {
        let sym = libc::dlsym(handle, name.as_ptr() as *const c_char);
        if sym.is_null() {
            return None;
        }
        Some(std::mem::transmute_copy(&sym))
    }

    fn macos_product_version_major() -> Option<u32> {
        let key = CString::new("kern.osproductversion").ok()?;
        let mut buf = [0u8; 64];
        let mut size = buf.len();
        let rc = unsafe {
            libc::sysctlbyname(
                key.as_ptr(),
                buf.as_mut_ptr() as *mut c_void,
                &mut size,
                ptr::null_mut(),
                0,
            )
        };
        if rc != 0 || size == 0 {
            return None;
        }
        let cstr = CStr::from_bytes_until_nul(&buf[..size.min(buf.len())]).ok()?;
        parse_macos_major_version(cstr.to_str().ok()?)
    }

    fn native_hid_allowed() -> bool {
        if let Ok(val) = std::env::var("RDEV_MACOS_NATIVE_TOUCH_HID") {
            let trimmed = val.trim().to_ascii_lowercase();
            if matches!(trimmed.as_str(), "0" | "false" | "no" | "off") {
                return false;
            }
            if matches!(trimmed.as_str(), "1" | "true" | "yes" | "on") {
                return true;
            }
        }
        macos_product_version_major().is_some_and(|major| major >= 27)
    }

    /// macOS 27+ virtual HID touchscreen backed by `IOHIDUserDeviceCreateWithProperties`.
    /// Transparently disabled on macOS < 27 or when IOKit refuses virtual HID creation,
    /// allowing `AutoPilotDevice` to seamlessly fall back to `MacTouchWorkaround`.
    pub struct MacNativeTouchHid {
        api: Option<HidApi>,
        device: *mut c_void,
        bound_display_id: u32,
        permanently_disabled: bool,
        contacts: MacHidTouchContacts,
    }

    impl Default for MacNativeTouchHid {
        fn default() -> Self {
            Self::new()
        }
    }

    impl MacNativeTouchHid {
        pub fn new() -> Self {
            let disabled = !native_hid_allowed();
            Self {
                api: if disabled { None } else { HidApi::load() },
                device: ptr::null_mut(),
                bound_display_id: 0,
                permanently_disabled: disabled,
                contacts: MacHidTouchContacts::new(),
            }
        }

        pub fn handle_event(&mut self, display_id: u32, event: &PointerEvent) -> bool {
            if self.permanently_disabled {
                return false;
            }
            if !self.ensure_device(display_id) {
                return false;
            }
            let Some(report) = self.contacts.update(event) else {
                return true;
            };
            self.submit_report(&report)
        }

        pub fn reset(&mut self) {
            if let Some(report) = self.contacts.cancel_all() {
                let _ = self.submit_report(&report);
            }
        }

        fn ensure_device(&mut self, display_id: u32) -> bool {
            if !self.device.is_null() && self.bound_display_id == display_id {
                return true;
            }
            self.destroy_device();
            let Some(api) = &self.api else {
                self.permanently_disabled = true;
                return false;
            };

            let descriptor = create_touch_hid_descriptor();
            let mut props = CFMutableDictionary::<CFString, CFTypeRef>::new();
            let product = CFString::new("RDev Virtual Touch Screen");
            let transport = CFString::new("Virtual");
            let vendor_id = CFNumber::from(0x1209i32);
            let product_id = CFNumber::from(0x4c53i32);
            let report_desc = CFData::from_buffer(&descriptor);
            let display_num = CFNumber::from(display_id as i64);
            let display_integrated = CFBoolean::true_value();
            let digitizer_dispatch = CFBoolean::true_value();

            let uuid_cfstring: Option<CFString> = api.display_create_uuid.and_then(|f| unsafe {
                let uuid = f(display_id);
                if uuid.is_null() {
                    return None;
                }
                let str_ref = CFUUIDCreateString(ptr::null(), uuid);
                CFRelease(uuid);
                if str_ref.is_null() {
                    None
                } else {
                    Some(CFString::wrap_under_create_rule(str_ref as _))
                }
            });

            props.set(CFString::new("Product"), product.as_CFTypeRef());
            props.set(CFString::new("VendorID"), vendor_id.as_CFTypeRef());
            props.set(CFString::new("ProductID"), product_id.as_CFTypeRef());
            props.set(CFString::new("Transport"), transport.as_CFTypeRef());
            props.set(
                CFString::new("ReportDescriptor"),
                report_desc.as_CFTypeRef(),
            );
            props.set(
                CFString::new("CGDirectDisplayID"),
                display_num.as_CFTypeRef(),
            );
            props.set(
                CFString::new("DisplayIntegrated"),
                display_integrated.as_CFTypeRef(),
            );
            props.set(
                CFString::new("DigitizerCollectionDispatch"),
                digitizer_dispatch.as_CFTypeRef(),
            );
            if let Some(ref uuid_str) = uuid_cfstring {
                props.set(CFString::new("displayUUID"), uuid_str.as_CFTypeRef());
            }

            let device = unsafe { (api.create_user_device)(ptr::null(), props.as_CFTypeRef()) };
            if device.is_null() {
                warn!("IOHIDUserDeviceCreateWithProperties returned null; falling back to Quartz touch gestures");
                self.permanently_disabled = true;
                return false;
            }

            self.wait_for_service(api, device);
            self.device = device;
            self.bound_display_id = display_id;
            info!(
                "Initialized macOS native virtual HID touchscreen on display {}",
                display_id
            );
            true
        }

        fn wait_for_service(&self, api: &HidApi, device: *mut c_void) {
            let (
                Some(copy_service),
                Some(create_iter),
                Some(iter_next),
                Some(conforms),
                Some(release),
            ) = (
                api.copy_service,
                api.create_iterator,
                api.iterator_next,
                api.object_conforms_to,
                api.object_release,
            )
            else {
                thread::sleep(Duration::from_millis(150));
                return;
            };

            let service = unsafe { copy_service(device) };
            if service == 0 {
                thread::sleep(Duration::from_millis(150));
                return;
            }

            let plane = b"IOService\0";
            let class_name = b"AppleUserHIDEventService\0";
            let deadline = Instant::now() + Duration::from_millis(1500);
            let mut found = false;

            while Instant::now() < deadline {
                let mut iter: u32 = 0;
                // kIORegistryIterateRecursively = 1
                let kr =
                    unsafe { create_iter(service, plane.as_ptr() as *const c_char, 1, &mut iter) };
                if kr == 0 && iter != 0 {
                    loop {
                        let entry = unsafe { iter_next(iter) };
                        if entry == 0 {
                            break;
                        }
                        let matched =
                            unsafe { conforms(entry, class_name.as_ptr() as *const c_char) != 0 };
                        unsafe { release(entry) };
                        if matched {
                            found = true;
                            break;
                        }
                    }
                    unsafe { release(iter) };
                }
                if found {
                    break;
                }
                thread::sleep(Duration::from_millis(10));
            }

            unsafe { release(service) };
            if found {
                thread::sleep(Duration::from_millis(150));
            }
        }

        fn submit_report(&mut self, report: &[u8; HID_REPORT_SIZE]) -> bool {
            let Some(api) = &self.api else {
                return false;
            };
            if self.device.is_null() {
                return false;
            }
            let ts = unsafe { mach_absolute_time() };
            let kr = unsafe {
                (api.handle_report)(self.device, ts, report.as_ptr(), report.len() as isize)
            };
            if kr != 0 {
                warn!(
                    "IOHIDUserDeviceHandleReportWithTimeStamp failed (0x{:x}); falling back to Quartz touch gestures",
                    kr as u32
                );
                self.destroy_device();
                self.permanently_disabled = true;
                return false;
            }
            true
        }

        fn destroy_device(&mut self) {
            if !self.device.is_null() {
                if let Some(report) = self.contacts.cancel_all() {
                    if let Some(api) = &self.api {
                        let ts = unsafe { mach_absolute_time() };
                        unsafe {
                            let _ = (api.handle_report)(
                                self.device,
                                ts,
                                report.as_ptr(),
                                report.len() as isize,
                            );
                        }
                    }
                }
                unsafe { CFRelease(self.device as CFTypeRef) };
                self.device = ptr::null_mut();
                self.bound_display_id = 0;
            }
        }
    }

    impl Drop for MacNativeTouchHid {
        fn drop(&mut self) {
            self.destroy_device();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::protocol::PointerType;

    fn touch_ev(
        event_type: PointerEventType,
        pointer_id: i64,
        norm_x: f64,
        norm_y: f64,
    ) -> PointerEvent {
        let button = if matches!(event_type, PointerEventType::DOWN | PointerEventType::UP) {
            Button::PRIMARY
        } else {
            Button::NONE
        };
        let buttons = if matches!(event_type, PointerEventType::DOWN | PointerEventType::MOVE) {
            Button::PRIMARY
        } else {
            Button::NONE
        };
        PointerEvent {
            event_type,
            pointer_id,
            timestamp: 0,
            is_primary: pointer_id == 1,
            pointer_type: PointerType::Touch,
            button,
            buttons,
            x: norm_x,
            y: norm_y,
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

    fn pen_ev(
        event_type: PointerEventType,
        button: Button,
        buttons: Button,
        pressure: f64,
        tilt_x: i32,
        tilt_y: i32,
        twist: i32,
    ) -> PointerEvent {
        PointerEvent {
            event_type,
            pointer_id: 7,
            timestamp: 0,
            is_primary: true,
            pointer_type: PointerType::Pen,
            button,
            buttons,
            x: 0.5,
            y: 0.5,
            movement_x: 0,
            movement_y: 0,
            pressure,
            tilt_x,
            tilt_y,
            twist,
            width: 0.0,
            height: 0.0,
        }
    }

    #[test]
    fn single_tap_and_double_tap_reuse_point_with_click_state_2() {
        let mut wt = MacTouchWorkaround::new();
        let t0 = Instant::now();

        let down1 = wt.handle_event(
            &touch_ev(PointerEventType::DOWN, 1, 0.5, 0.5),
            500.0,
            400.0,
            t0,
        );
        assert!(
            down1.is_empty(),
            "50ms grace defers mouse down on touch down"
        );

        let up1 = wt.handle_event(
            &touch_ev(PointerEventType::UP, 1, 0.5, 0.5),
            500.0,
            400.0,
            t0 + Duration::from_millis(30),
        );
        assert_eq!(up1.len(), 2);
        assert!(matches!(
            up1[0],
            MacTouchAction::Mouse(MacMouseAction {
                kind: MacMouseEventKind::Down,
                button: MacMouseButton::Left,
                click_state: 1,
                ..
            })
        ));
        assert!(matches!(
            up1[1],
            MacTouchAction::Mouse(MacMouseAction {
                kind: MacMouseEventKind::Up,
                button: MacMouseButton::Left,
                click_state: 1,
                ..
            })
        ));

        // Second tap within 250ms & 2.5% distance should click at previous point with click_state=2.
        let t1 = t0 + Duration::from_millis(120);
        wt.handle_event(
            &touch_ev(PointerEventType::DOWN, 2, 0.505, 0.505),
            505.0,
            404.0,
            t1,
        );
        let up2 = wt.handle_event(
            &touch_ev(PointerEventType::UP, 2, 0.505, 0.505),
            505.0,
            404.0,
            t1 + Duration::from_millis(25),
        );
        assert_eq!(up2.len(), 2);
        match up2[0] {
            MacTouchAction::Mouse(m) => {
                assert_eq!(m.kind, MacMouseEventKind::Down);
                assert_eq!(m.click_state, 2);
                assert_eq!(m.x, 500.0);
                assert_eq!(m.y, 400.0);
            }
            other => panic!("expected mouse down, got {other:?}"),
        }
    }

    #[test]
    fn single_finger_drag_emits_down_dragged_up() {
        let mut wt = MacTouchWorkaround::new();
        let t0 = Instant::now();

        wt.handle_event(
            &touch_ev(PointerEventType::DOWN, 1, 0.2, 0.2),
            200.0,
            200.0,
            t0,
        );
        let drag = wt.handle_event(
            &touch_ev(PointerEventType::MOVE, 1, 0.25, 0.22),
            250.0,
            220.0,
            t0 + Duration::from_millis(110),
        );
        assert_eq!(drag.len(), 2);
        assert!(matches!(
            drag[0],
            MacTouchAction::Mouse(MacMouseAction {
                kind: MacMouseEventKind::Down,
                button: MacMouseButton::Left,
                ..
            })
        ));
        assert!(matches!(
            drag[1],
            MacTouchAction::Mouse(MacMouseAction {
                kind: MacMouseEventKind::Dragged,
                button: MacMouseButton::Left,
                dx: 50,
                dy: 20,
                ..
            })
        ));

        let up = wt.handle_event(
            &touch_ev(PointerEventType::UP, 1, 0.26, 0.22),
            260.0,
            220.0,
            t0 + Duration::from_millis(140),
        );
        assert_eq!(up.len(), 1);
        assert!(matches!(
            up[0],
            MacTouchAction::Mouse(MacMouseAction {
                kind: MacMouseEventKind::Up,
                button: MacMouseButton::Left,
                ..
            })
        ));
    }

    #[test]
    fn single_finger_long_press_emits_right_click() {
        let mut wt = MacTouchWorkaround::new();
        let t0 = Instant::now();

        wt.handle_event(
            &touch_ev(PointerEventType::DOWN, 1, 0.3, 0.3),
            300.0,
            300.0,
            t0,
        );
        let actions = wt.tick(t0 + Duration::from_millis(660));
        assert_eq!(actions.len(), 2);
        assert!(matches!(
            actions[0],
            MacTouchAction::Mouse(MacMouseAction {
                kind: MacMouseEventKind::Down,
                button: MacMouseButton::Right,
                ..
            })
        ));
        assert!(matches!(
            actions[1],
            MacTouchAction::Mouse(MacMouseAction {
                kind: MacMouseEventKind::Up,
                button: MacMouseButton::Right,
                ..
            })
        ));
        // Lifting after long-press should NOT emit another click.
        let up = wt.handle_event(
            &touch_ev(PointerEventType::UP, 1, 0.3, 0.3),
            300.0,
            300.0,
            t0 + Duration::from_millis(700),
        );
        assert!(up.is_empty());
    }

    #[test]
    fn two_finger_pinch_emits_magnify_began_changed_ended() {
        let mut wt = MacTouchWorkaround::new();
        let t0 = Instant::now();

        wt.handle_event(
            &touch_ev(PointerEventType::DOWN, 1, 0.4, 0.5),
            400.0,
            500.0,
            t0,
        );
        wt.handle_event(
            &touch_ev(PointerEventType::DOWN, 2, 0.6, 0.5),
            600.0,
            500.0,
            t0 + Duration::from_millis(10),
        );

        // Spread fingers outward by 120pt total separation after 40ms decision window.
        wt.handle_event(
            &touch_ev(PointerEventType::MOVE, 1, 0.34, 0.5),
            340.0,
            500.0,
            t0 + Duration::from_millis(55),
        );
        let mag = wt.handle_event(
            &touch_ev(PointerEventType::MOVE, 2, 0.66, 0.5),
            660.0,
            500.0,
            t0 + Duration::from_millis(65),
        );
        assert!(mag.iter().any(|a| matches!(
            a,
            MacTouchAction::Gesture {
                kind: MacGestureKind::Magnify,
                phase: MacGesturePhase::Changed,
                amount,
            } if *amount > 0.0
        )));

        let ended = wt.handle_event(
            &touch_ev(PointerEventType::UP, 2, 0.66, 0.5),
            660.0,
            500.0,
            t0 + Duration::from_millis(80),
        );
        assert!(ended.iter().any(|a| matches!(
            a,
            MacTouchAction::Gesture {
                kind: MacGestureKind::Magnify,
                phase: MacGesturePhase::Ended,
                ..
            }
        )));
    }

    #[test]
    fn two_finger_parallel_drag_emits_smooth_scroll() {
        let mut wt = MacTouchWorkaround::new();
        let t0 = Instant::now();

        wt.handle_event(
            &touch_ev(PointerEventType::DOWN, 1, 0.4, 0.5),
            400.0,
            500.0,
            t0,
        );
        wt.handle_event(
            &touch_ev(PointerEventType::DOWN, 2, 0.5, 0.5),
            500.0,
            500.0,
            t0 + Duration::from_millis(10),
        );

        // Move both fingers down by 40pt after 40ms window.
        let s1 = wt.handle_event(
            &touch_ev(PointerEventType::MOVE, 1, 0.4, 0.54),
            400.0,
            540.0,
            t0 + Duration::from_millis(55),
        );
        let s2 = wt.handle_event(
            &touch_ev(PointerEventType::MOVE, 2, 0.5, 0.54),
            500.0,
            540.0,
            t0 + Duration::from_millis(65),
        );
        let total_dy: i32 = s1
            .iter()
            .chain(s2.iter())
            .filter_map(|a| match a {
                MacTouchAction::Scroll { dy, .. } => Some(*dy),
                _ => None,
            })
            .sum();
        assert!(
            total_dy >= 40,
            "expected >=40px smooth scroll, got {total_dy}"
        );
    }

    #[test]
    fn two_finger_twist_emits_rotate_gesture() {
        let mut wt = MacTouchWorkaround::new();
        let t0 = Instant::now();

        // Start horizontal around (500, 500) with radius 100pt.
        wt.handle_event(
            &touch_ev(PointerEventType::DOWN, 1, 0.4, 0.5),
            400.0,
            500.0,
            t0,
        );
        wt.handle_event(
            &touch_ev(PointerEventType::DOWN, 2, 0.6, 0.5),
            600.0,
            500.0,
            t0 + Duration::from_millis(10),
        );

        // Rotate by 30 degrees keeping separation and centroid constant.
        let angle = 30.0_f64.to_radians();
        let dx = 100.0 * angle.cos();
        let dy = 100.0 * angle.sin();
        wt.handle_event(
            &touch_ev(PointerEventType::MOVE, 1, 0.4, 0.45),
            500.0 - dx,
            500.0 - dy,
            t0 + Duration::from_millis(30),
        );
        let rot = wt.handle_event(
            &touch_ev(PointerEventType::MOVE, 2, 0.6, 0.55),
            500.0 + dx,
            500.0 + dy,
            t0 + Duration::from_millis(55),
        );
        assert!(rot.iter().any(|a| matches!(
            a,
            MacTouchAction::Gesture {
                kind: MacGestureKind::Rotate,
                phase: MacGesturePhase::Began,
                ..
            }
        )));
        assert!(rot.iter().any(|a| matches!(
            a,
            MacTouchAction::Gesture {
                kind: MacGestureKind::Rotate,
                phase: MacGesturePhase::Changed,
                amount,
            } if *amount > 15.0
        )));
    }

    #[test]
    fn pen_state_emits_proximity_pressure_tilt_and_eraser_switch() {
        let mut pen = MacPenState::new();

        let down = pen.handle_event(
            &pen_ev(
                PointerEventType::DOWN,
                Button::PRIMARY,
                Button::PRIMARY,
                0.75,
                45,
                -45,
                180,
            ),
            200.0,
            300.0,
        );
        assert_eq!(down.len(), 2);
        assert_eq!(
            down[0],
            MacPenAction::Proximity {
                entering: true,
                eraser: false,
                device_id: 1,
            }
        );
        match down[1] {
            MacPenAction::Point {
                kind,
                pressure,
                tilt_x,
                tilt_y,
                rotation,
                buttons_mask,
                ..
            } => {
                assert_eq!(kind, MacMouseEventKind::Down);
                assert!((pressure - 0.75).abs() < 1e-6);
                assert!((tilt_x - 0.5).abs() < 1e-6);
                assert!((tilt_y + 0.5).abs() < 1e-6);
                assert!((rotation - 180.0).abs() < 1e-6);
                assert_eq!(buttons_mask, 1);
            }
            other => panic!("expected Point, got {other:?}"),
        }

        let leave = pen.cancel();
        assert_eq!(leave.len(), 2);
        assert!(matches!(
            leave[1],
            MacPenAction::Proximity {
                entering: false,
                ..
            }
        ));
    }

    #[test]
    fn hid_descriptor_and_report_encoding_match_canvashost_layout() {
        let desc = create_touch_hid_descriptor();
        assert_eq!(desc.len(), 6 + 16 * 56 + 15);
        assert_eq!(&desc[..6], &HID_TOUCH_HEADER);
        assert_eq!(desc[desc.len() - 1], 0xc0);

        let mut contacts = MacHidTouchContacts::new();
        let r1 = contacts
            .update(&touch_ev(PointerEventType::DOWN, 42, 0.5, 1.0))
            .expect("down report");
        assert_eq!(r1[0], 0x07); // TipSwitch | InRange | Confidence
        assert_eq!(r1[1], 1); // slot 1
        assert_eq!(u16::from_le_bytes([r1[2], r1[3]]), 32768);
        assert_eq!(u16::from_le_bytes([r1[4], r1[5]]), 65535);
        assert_eq!(r1[HID_REPORT_SIZE - 1], 1);

        let r2 = contacts
            .update(&touch_ev(PointerEventType::DOWN, 99, 0.0, 0.25))
            .expect("second finger report");
        assert_eq!(r2[6], 0x07);
        assert_eq!(r2[7], 2);
        assert_eq!(r2[HID_REPORT_SIZE - 1], 2);

        let r3 = contacts
            .update(&touch_ev(PointerEventType::UP, 42, 0.5, 1.0))
            .expect("lift report");
        // Lifting contact reports Confidence=1, TipSwitch=0, InRange=0 in the final packet
        assert_eq!(r3[0], 0x04);
        assert_eq!(r3[1], 1);
        assert_eq!(r3[HID_REPORT_SIZE - 1], 2);

        // Next update has only contact 99 remaining
        let r4 = contacts
            .update(&touch_ev(PointerEventType::MOVE, 99, 0.1, 0.25))
            .expect("remaining finger report");
        assert_eq!(r4[0], 0x07);
        assert_eq!(r4[1], 2);
        assert_eq!(r4[HID_REPORT_SIZE - 1], 1);
    }

    #[test]
    fn parses_macos_major_version() {
        assert_eq!(parse_macos_major_version("15.4.1"), Some(15));
        assert_eq!(parse_macos_major_version("27.0"), Some(27));
        assert_eq!(parse_macos_major_version("27.1.2\n"), Some(27));
        assert_eq!(parse_macos_major_version("invalid"), None);
    }
}
