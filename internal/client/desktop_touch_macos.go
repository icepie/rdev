package client

import (
	"encoding/binary"
	"image"
	"math"
	"sort"
	"strconv"
	"strings"
	"time"
)

const (
	macMaxTouchContacts = 16
	macHidContactBytes  = 6
	macHidReportSize    = macMaxTouchContacts*macHidContactBytes + 1

	macTouchCursorWait          = 50 * time.Millisecond
	macTouchGestureWindow       = 36 * time.Millisecond
	macTouchGestureInterval     = 8 * time.Millisecond
	macTouchDoubleTapWindow     = 250 * time.Millisecond
	macTouchDragDelay           = 100 * time.Millisecond
	macTouchLongPressDelay      = 650 * time.Millisecond
	macTouchTwoFingerTapWindow  = 250 * time.Millisecond
	macTouchDoubleTapDistance   = 0.025
	macTouchDragThreshold       = 0.02
	macTouchDragImmediateThresh = 0.035
	macTouchStationaryDeadZone  = 4.242640687119285 // hypot(3, 3)
	macTouchTwoFingerTapMaxPt   = 12.0
	macTouchScrollGain          = 1.2
	macTouchMagnifySpeedDiff    = 160.0
	macTouchRotateMinDeg        = 10.0
)

type macTouchActionKind int

const (
	macTouchActionMouseDown macTouchActionKind = iota + 1
	macTouchActionMouseUp
	macTouchActionMouseMove
	macTouchActionMouseDrag
	macTouchActionScroll
	macTouchActionGesture
)

type macGestureKind int

const (
	macGestureMagnify macGestureKind = 8
	macGestureRotate  macGestureKind = 5
)

type macGesturePhase int64

const (
	macGesturePhaseBegan     macGesturePhase = 1
	macGesturePhaseChanged   macGesturePhase = 2
	macGesturePhaseEnded     macGesturePhase = 4
	macGesturePhaseCancelled macGesturePhase = 8
)

type macTouchAction struct {
	Kind       macTouchActionKind
	Button     int // 0=left, 2=right
	X          float64
	Y          float64
	ClickState int64
	ScrollDX   int32
	ScrollDY   int32
	Gesture    macGestureKind
	Phase      macGesturePhase
	Amount     float64
}

type macTouchPoint struct {
	normX, normY           float64
	x, y                   float64
	startNormX, startNormY float64
	startX, startY         float64
	downAt                 time.Time
}

type macLastTap struct {
	valid        bool
	at           time.Time
	normX, normY float64
	x, y         float64
}

type macTwoFingerAnchor struct {
	startedAt     time.Time
	lastEmitAt    time.Time
	startP0X      float64
	startP0Y      float64
	startP1X      float64
	startP1Y      float64
	startCX       float64
	startCY       float64
	startSep      float64
	startAngleRad float64
	prevCX        float64
	prevCY        float64
	prevSep       float64
	prevAngleRad  float64
	maxMovePt     float64
}

type macTouchMode int

const (
	macTouchModeIdle macTouchMode = iota
	macTouchModeSinglePending
	macTouchModeSingleDrag
	macTouchModeSingleConsumed
	macTouchModeTwoFingerPending
	macTouchModeTwoFingerScroll
	macTouchModeTwoFingerMagnify
	macTouchModeTwoFingerRotate
)

type macTouchWorkaround struct {
	contacts map[int]*macTouchPoint
	mode     macTouchMode
	lastTap  macLastTap

	// Single-finger state
	activeID    int
	clickState  int64
	resolvedX   float64
	resolvedY   float64
	lastX       float64
	lastY       float64
	cursorMoved bool

	// Two-finger state
	anchor           macTwoFingerAnchor
	carryX, carryY   float64
	pendingDSep      float64
	pendingDAngleDeg float64
}

func newMacTouchWorkaround() *macTouchWorkaround {
	return &macTouchWorkaround{
		contacts: make(map[int]*macTouchPoint),
	}
}

func normalizeInBounds(x, y int, bounds image.Rectangle) (float64, float64) {
	w := bounds.Dx()
	h := bounds.Dy()
	if w <= 1 || h <= 1 {
		return 0.5, 0.5
	}
	nx := float64(x-bounds.Min.X) / float64(w-1)
	ny := float64(y-bounds.Min.Y) / float64(h-1)
	return clamp01(nx), clamp01(ny)
}

func clamp01(v float64) float64 {
	if math.IsNaN(v) || math.IsInf(v, 0) {
		return 0
	}
	if v < 0 {
		return 0
	}
	if v > 1 {
		return 1
	}
	return v
}

func (m *macTouchWorkaround) Handle(e desktopInputEvent, bounds image.Rectangle, now time.Time) []macTouchAction {
	nx, ny := normalizeInBounds(e.X, e.Y, bounds)
	x, y := float64(e.X), float64(e.Y)
	switch e.Type {
	case "mouse_down":
		return m.onDown(e.PointerID, nx, ny, x, y, now)
	case "mouse_move":
		return m.onMove(e.PointerID, nx, ny, x, y, now)
	case "mouse_up":
		return m.onUp(e.PointerID, nx, ny, x, y, now)
	default:
		return nil
	}
}

func (m *macTouchWorkaround) Tick(now time.Time) []macTouchAction {
	if m.mode != macTouchModeSinglePending {
		return nil
	}
	c, ok := m.contacts[m.activeID]
	if !ok {
		return nil
	}
	elapsed := now.Sub(c.downAt)
	distPt := math.Hypot(c.x-c.startX, c.y-c.startY)
	if elapsed >= macTouchLongPressDelay && distPt <= macTouchStationaryDeadZone {
		m.lastTap = macLastTap{}
		m.mode = macTouchModeSingleConsumed
		return macClickActions(2, m.resolvedX, m.resolvedY, 1)
	}
	if !m.cursorMoved && elapsed >= macTouchCursorWait {
		m.cursorMoved = true
		return []macTouchAction{{
			Kind: macTouchActionMouseMove,
			X:    m.resolvedX,
			Y:    m.resolvedY,
		}}
	}
	return nil
}

func (m *macTouchWorkaround) CancelAll() []macTouchAction {
	var actions []macTouchAction
	switch m.mode {
	case macTouchModeSingleDrag:
		actions = append(actions, macTouchAction{
			Kind:       macTouchActionMouseUp,
			Button:     0,
			X:          m.lastX,
			Y:          m.lastY,
			ClickState: max(1, m.clickState),
		})
	case macTouchModeTwoFingerMagnify:
		actions = append(actions, macTouchAction{
			Kind:    macTouchActionGesture,
			Gesture: macGestureMagnify,
			Phase:   macGesturePhaseCancelled,
		})
	case macTouchModeTwoFingerRotate:
		actions = append(actions, macTouchAction{
			Kind:    macTouchActionGesture,
			Gesture: macGestureRotate,
			Phase:   macGesturePhaseCancelled,
		})
	}
	clear(m.contacts)
	m.mode = macTouchModeIdle
	return actions
}

func (m *macTouchWorkaround) onDown(id int, nx, ny, x, y float64, now time.Time) []macTouchAction {
	if _, exists := m.contacts[id]; !exists && len(m.contacts) >= macMaxTouchContacts {
		return nil
	}
	m.contacts[id] = &macTouchPoint{
		normX:      nx,
		normY:      ny,
		x:          x,
		y:          y,
		startNormX: nx,
		startNormY: ny,
		startX:     x,
		startY:     y,
		downAt:     now,
	}

	var actions []macTouchAction
	switch len(m.contacts) {
	case 1:
		clickState := int64(1)
		rx, ry := x, y
		if m.lastTap.valid &&
			now.Sub(m.lastTap.at) <= macTouchDoubleTapWindow &&
			math.Hypot(nx-m.lastTap.normX, ny-m.lastTap.normY) <= macTouchDoubleTapDistance {
			clickState = 2
			rx, ry = m.lastTap.x, m.lastTap.y
		}
		m.mode = macTouchModeSinglePending
		m.activeID = id
		m.clickState = clickState
		m.resolvedX = rx
		m.resolvedY = ry
		m.cursorMoved = false
	case 2:
		if m.mode == macTouchModeSingleDrag {
			actions = append(actions, macTouchAction{
				Kind:       macTouchActionMouseUp,
				Button:     0,
				X:          m.lastX,
				Y:          m.lastY,
				ClickState: max(1, m.clickState),
			})
		}
		m.lastTap = macLastTap{}
		if p0x, p0y, p1x, p1y, cx, cy, sep, angle, ok := m.twoFingerMetrics(); ok {
			m.anchor = macTwoFingerAnchor{
				startedAt:     now,
				lastEmitAt:    now,
				startP0X:      p0x,
				startP0Y:      p0y,
				startP1X:      p1x,
				startP1Y:      p1y,
				startCX:       cx,
				startCY:       cy,
				startSep:      sep,
				startAngleRad: angle,
				prevCX:        cx,
				prevCY:        cy,
				prevSep:       sep,
				prevAngleRad:  angle,
			}
			m.carryX, m.carryY = 0, 0
			m.pendingDSep = 0
			m.pendingDAngleDeg = 0
			m.mode = macTouchModeTwoFingerPending
		}
	default:
		if m.mode == macTouchModeTwoFingerMagnify {
			actions = append(actions, macTouchAction{
				Kind:    macTouchActionGesture,
				Gesture: macGestureMagnify,
				Phase:   macGesturePhaseEnded,
			})
		} else if m.mode == macTouchModeTwoFingerRotate {
			actions = append(actions, macTouchAction{
				Kind:    macTouchActionGesture,
				Gesture: macGestureRotate,
				Phase:   macGesturePhaseEnded,
			})
		}
		m.mode = macTouchModeSingleConsumed
	}
	return actions
}

func (m *macTouchWorkaround) onMove(id int, nx, ny, x, y float64, now time.Time) []macTouchAction {
	c, ok := m.contacts[id]
	if !ok {
		return nil
	}
	c.normX, c.normY = nx, ny
	c.x, c.y = x, y

	var actions []macTouchAction
	switch m.mode {
	case macTouchModeSinglePending:
		if id != m.activeID {
			return nil
		}
		elapsed := now.Sub(c.downAt)
		distPt := math.Hypot(x-c.startX, y-c.startY)
		normDist := math.Hypot(nx-c.startNormX, ny-c.startNormY)
		if elapsed >= macTouchLongPressDelay && distPt <= macTouchStationaryDeadZone {
			m.lastTap = macLastTap{}
			m.mode = macTouchModeSingleConsumed
			return macClickActions(2, m.resolvedX, m.resolvedY, 1)
		}
		startDrag := (normDist > macTouchDragThreshold && elapsed >= macTouchDragDelay) ||
			normDist > macTouchDragImmediateThresh
		if startDrag {
			actions = append(actions,
				macTouchAction{
					Kind:       macTouchActionMouseDown,
					Button:     0,
					X:          m.resolvedX,
					Y:          m.resolvedY,
					ClickState: m.clickState,
				},
				macTouchAction{
					Kind:       macTouchActionMouseDrag,
					Button:     0,
					X:          x,
					Y:          y,
					ClickState: m.clickState,
				},
			)
			m.lastTap = macLastTap{}
			m.lastX, m.lastY = x, y
			m.mode = macTouchModeSingleDrag
		} else if !m.cursorMoved && elapsed >= macTouchCursorWait {
			m.cursorMoved = true
			actions = append(actions, macTouchAction{
				Kind: macTouchActionMouseMove,
				X:    m.resolvedX,
				Y:    m.resolvedY,
			})
		}
	case macTouchModeSingleDrag:
		if id != m.activeID {
			return nil
		}
		m.lastX, m.lastY = x, y
		actions = append(actions, macTouchAction{
			Kind:       macTouchActionMouseDrag,
			Button:     0,
			X:          x,
			Y:          y,
			ClickState: m.clickState,
		})
	case macTouchModeTwoFingerPending:
		p0x, p0y, p1x, p1y, cx, cy, sep, angle, ok := m.twoFingerMetrics()
		if !ok {
			return nil
		}
		dCX := cx - m.anchor.startCX
		dCY := cy - m.anchor.startCY
		dCentroid := math.Hypot(dCX, dCY)
		dSep := sep - m.anchor.startSep
		dAngleDeg := macWrapAngleDeg(angle - m.anchor.startAngleRad)
		m.anchor.maxMovePt = max(m.anchor.maxMovePt, max(dCentroid, math.Abs(dSep)))

		elapsed := now.Sub(m.anchor.startedAt)
		if elapsed < macTouchGestureWindow {
			m.anchor.prevCX, m.anchor.prevCY = cx, cy
			m.anchor.prevSep = sep
			m.anchor.prevAngleRad = angle
			return nil
		}

		v0x, v0y := p0x-m.anchor.startP0X, p0y-m.anchor.startP0Y
		v1x, v1y := p1x-m.anchor.startP1X, p1y-m.anchor.startP1Y
		m0 := math.Hypot(v0x, v0y)
		m1 := math.Hypot(v1x, v1y)
		dot := v0x*v1x + v0y*v1y

		dt := max(elapsed.Seconds(), macTouchGestureWindow.Seconds())
		isMagnify := (math.Abs(dSep)-dCentroid) >= macTouchMagnifySpeedDiff*dt ||
			(math.Abs(dSep) >= 18.0 && math.Abs(dSep) > dCentroid*1.35)
		isRotate := !isMagnify &&
			m0 >= 8.0 && m1 >= 8.0 &&
			dot <= 0.25*m0*m1 &&
			math.Abs(dAngleDeg) >= macTouchRotateMinDeg &&
			dCentroid < 20.0 &&
			math.Abs(dSep) < 28.0

		m.anchor.prevCX, m.anchor.prevCY = cx, cy
		m.anchor.prevSep = sep
		m.anchor.prevAngleRad = angle
		m.anchor.lastEmitAt = now

		switch {
		case isMagnify:
			actions = append(actions, macTouchAction{
				Kind:    macTouchActionGesture,
				Gesture: macGestureMagnify,
				Phase:   macGesturePhaseBegan,
			})
			amount := math.Expm1(dSep / 300.0)
			if math.Abs(amount) > 1e-9 {
				actions = append(actions, macTouchAction{
					Kind:    macTouchActionGesture,
					Gesture: macGestureMagnify,
					Phase:   macGesturePhaseChanged,
					Amount:  amount,
				})
			}
			m.pendingDSep = 0
			m.mode = macTouchModeTwoFingerMagnify
		case isRotate:
			actions = append(actions, macTouchAction{
				Kind:    macTouchActionGesture,
				Gesture: macGestureRotate,
				Phase:   macGesturePhaseBegan,
			})
			if math.Abs(dAngleDeg) > 1e-9 {
				actions = append(actions, macTouchAction{
					Kind:    macTouchActionGesture,
					Gesture: macGestureRotate,
					Phase:   macGesturePhaseChanged,
					Amount:  dAngleDeg,
				})
			}
			m.pendingDAngleDeg = 0
			m.mode = macTouchModeTwoFingerRotate
		case dCentroid >= 3.0:
			m.carryX = dCX * macTouchScrollGain
			m.carryY = dCY * macTouchScrollGain
			ix := int32(math.Trunc(m.carryX))
			iy := int32(math.Trunc(m.carryY))
			m.carryX -= float64(ix)
			m.carryY -= float64(iy)
			if ix != 0 || iy != 0 {
				actions = append(actions, macTouchAction{
					Kind:     macTouchActionScroll,
					ScrollDX: ix,
					ScrollDY: iy,
				})
			}
			m.mode = macTouchModeTwoFingerScroll
		}
	case macTouchModeTwoFingerScroll:
		_, _, _, _, cx, cy, sep, angle, ok := m.twoFingerMetrics()
		if !ok {
			return nil
		}
		m.carryX += (cx - m.anchor.prevCX) * macTouchScrollGain
		m.carryY += (cy - m.anchor.prevCY) * macTouchScrollGain
		m.anchor.prevCX, m.anchor.prevCY = cx, cy
		m.anchor.prevSep = sep
		m.anchor.prevAngleRad = angle
		if now.Sub(m.anchor.lastEmitAt) >= macTouchGestureInterval {
			ix := int32(math.Trunc(m.carryX))
			iy := int32(math.Trunc(m.carryY))
			if ix != 0 || iy != 0 {
				m.carryX -= float64(ix)
				m.carryY -= float64(iy)
				m.anchor.lastEmitAt = now
				actions = append(actions, macTouchAction{
					Kind:     macTouchActionScroll,
					ScrollDX: ix,
					ScrollDY: iy,
				})
			}
		}
	case macTouchModeTwoFingerMagnify:
		_, _, _, _, cx, cy, sep, angle, ok := m.twoFingerMetrics()
		if !ok {
			return nil
		}
		m.pendingDSep += sep - m.anchor.prevSep
		m.anchor.prevCX, m.anchor.prevCY = cx, cy
		m.anchor.prevSep = sep
		m.anchor.prevAngleRad = angle
		if now.Sub(m.anchor.lastEmitAt) >= macTouchGestureInterval && math.Abs(m.pendingDSep) > 0.25 {
			amount := math.Expm1(m.pendingDSep / 300.0)
			m.pendingDSep = 0
			m.anchor.lastEmitAt = now
			actions = append(actions, macTouchAction{
				Kind:    macTouchActionGesture,
				Gesture: macGestureMagnify,
				Phase:   macGesturePhaseChanged,
				Amount:  amount,
			})
		}
	case macTouchModeTwoFingerRotate:
		_, _, _, _, cx, cy, sep, angle, ok := m.twoFingerMetrics()
		if !ok {
			return nil
		}
		m.pendingDAngleDeg += macWrapAngleDeg(angle - m.anchor.prevAngleRad)
		m.anchor.prevCX, m.anchor.prevCY = cx, cy
		m.anchor.prevSep = sep
		m.anchor.prevAngleRad = angle
		if now.Sub(m.anchor.lastEmitAt) >= macTouchGestureInterval && math.Abs(m.pendingDAngleDeg) > 0.25 {
			amount := m.pendingDAngleDeg
			m.pendingDAngleDeg = 0
			m.anchor.lastEmitAt = now
			actions = append(actions, macTouchAction{
				Kind:    macTouchActionGesture,
				Gesture: macGestureRotate,
				Phase:   macGesturePhaseChanged,
				Amount:  amount,
			})
		}
	}
	return actions
}

func (m *macTouchWorkaround) onUp(id int, nx, ny, x, y float64, now time.Time) []macTouchAction {
	c, ok := m.contacts[id]
	if !ok {
		return nil
	}
	delete(m.contacts, id)

	var actions []macTouchAction
	switch m.mode {
	case macTouchModeSinglePending:
		if id == m.activeID {
			elapsed := now.Sub(c.downAt)
			distPt := math.Hypot(x-c.startX, y-c.startY)
			if elapsed >= macTouchLongPressDelay && distPt <= macTouchStationaryDeadZone {
				actions = append(actions, macClickActions(2, m.resolvedX, m.resolvedY, 1)...)
				m.lastTap = macLastTap{}
			} else {
				actions = append(actions, macClickActions(0, m.resolvedX, m.resolvedY, m.clickState)...)
				if m.clickState == 1 {
					m.lastTap = macLastTap{
						valid: true,
						at:    now,
						normX: nx,
						normY: ny,
						x:     m.resolvedX,
						y:     m.resolvedY,
					}
				} else {
					m.lastTap = macLastTap{}
				}
			}
		}
	case macTouchModeSingleDrag:
		if id == m.activeID {
			actions = append(actions, macTouchAction{
				Kind:       macTouchActionMouseUp,
				Button:     0,
				X:          x,
				Y:          y,
				ClickState: max(1, m.clickState),
			})
		}
	case macTouchModeTwoFingerPending:
		elapsed := now.Sub(m.anchor.startedAt)
		if elapsed <= macTouchTwoFingerTapWindow && m.anchor.maxMovePt <= macTouchTwoFingerTapMaxPt {
			actions = append(actions, macClickActions(2, m.anchor.startCX, m.anchor.startCY, 1)...)
		}
	case macTouchModeTwoFingerScroll:
		ix := int32(math.Round(m.carryX))
		iy := int32(math.Round(m.carryY))
		if ix != 0 || iy != 0 {
			actions = append(actions, macTouchAction{
				Kind:     macTouchActionScroll,
				ScrollDX: ix,
				ScrollDY: iy,
			})
		}
	case macTouchModeTwoFingerMagnify:
		if math.Abs(m.pendingDSep) > 0.25 {
			actions = append(actions, macTouchAction{
				Kind:    macTouchActionGesture,
				Gesture: macGestureMagnify,
				Phase:   macGesturePhaseChanged,
				Amount:  math.Expm1(m.pendingDSep / 300.0),
			})
		}
		actions = append(actions, macTouchAction{
			Kind:    macTouchActionGesture,
			Gesture: macGestureMagnify,
			Phase:   macGesturePhaseEnded,
		})
	case macTouchModeTwoFingerRotate:
		if math.Abs(m.pendingDAngleDeg) > 0.25 {
			actions = append(actions, macTouchAction{
				Kind:    macTouchActionGesture,
				Gesture: macGestureRotate,
				Phase:   macGesturePhaseChanged,
				Amount:  m.pendingDAngleDeg,
			})
		}
		actions = append(actions, macTouchAction{
			Kind:    macTouchActionGesture,
			Gesture: macGestureRotate,
			Phase:   macGesturePhaseEnded,
		})
	}

	if len(m.contacts) == 0 {
		m.mode = macTouchModeIdle
	} else {
		m.mode = macTouchModeSingleConsumed
	}
	return actions
}

func (m *macTouchWorkaround) twoFingerMetrics() (p0x, p0y, p1x, p1y, cx, cy, sep, angle float64, ok bool) {
	if len(m.contacts) < 2 {
		return 0, 0, 0, 0, 0, 0, 0, 0, false
	}
	ids := make([]int, 0, len(m.contacts))
	for id := range m.contacts {
		ids = append(ids, id)
	}
	sort.Ints(ids)
	a := m.contacts[ids[0]]
	b := m.contacts[ids[1]]
	cx = (a.x + b.x) * 0.5
	cy = (a.y + b.y) * 0.5
	dx := b.x - a.x
	dy := b.y - a.y
	return a.x, a.y, b.x, b.y, cx, cy, math.Hypot(dx, dy), math.Atan2(dy, dx), true
}

func macClickActions(button int, x, y float64, clickState int64) []macTouchAction {
	return []macTouchAction{
		{
			Kind:       macTouchActionMouseDown,
			Button:     button,
			X:          x,
			Y:          y,
			ClickState: clickState,
		},
		{
			Kind:       macTouchActionMouseUp,
			Button:     button,
			X:          x,
			Y:          y,
			ClickState: clickState,
		},
	}
}

func macWrapAngleDeg(deltaRad float64) float64 {
	deg := deltaRad * (180.0 / math.Pi)
	for deg > 180.0 {
		deg -= 360.0
	}
	for deg < -180.0 {
		deg += 360.0
	}
	return deg
}

// ---------------------------------------------------------------------------
// Native Quartz Pen State (kCGEventTabletProximity + TabletPoint)
// ---------------------------------------------------------------------------

type macPenAction struct {
	IsProximity bool
	Entering    bool
	Eraser      bool
	EventKind   macTouchActionKind
	Button      int
	X           float64
	Y           float64
	Pressure    float64
	TiltX       float64
	TiltY       float64
	Rotation    float64
	ButtonsMask int64
	DeviceID    int64
}

type macPenState struct {
	inProximity bool
	eraser      bool
	tipDown     bool
	barrelDown  bool
	deviceID    int64
	lastX       float64
	lastY       float64
}

func newMacPenState() *macPenState {
	return &macPenState{deviceID: 1}
}

func (p *macPenState) Handle(e desktopInputEvent) []macPenAction {
	var actions []macPenAction
	x, y := float64(e.X), float64(e.Y)
	p.lastX, p.lastY = x, y

	eraser := e.Button == 5
	barrel := e.Button == 2
	p.ensureProximity(eraser, &actions)

	pressure := clamp01(e.Pressure)
	tiltX := float64(clampInt(e.TiltX, -90, 90)) / 90.0
	tiltY := float64(clampInt(e.TiltY, -90, 90)) / 90.0
	rot := float64(((e.Twist % 360) + 360) % 360)

	buttonsMask := func(tip, barrelHeld bool) int64 {
		var mask int64
		if tip {
			mask |= 1
		}
		if barrelHeld {
			mask |= 2
		}
		return mask
	}

	switch e.Type {
	case "mouse_down":
		if barrel {
			p.barrelDown = true
			if pressure == 0 {
				pressure = 0.5
			}
			actions = append(actions, macPenAction{
				EventKind:   macTouchActionMouseDown,
				Button:      2,
				X:           x,
				Y:           y,
				Pressure:    pressure,
				TiltX:       tiltX,
				TiltY:       tiltY,
				Rotation:    rot,
				ButtonsMask: buttonsMask(p.tipDown, true),
				DeviceID:    p.deviceID,
			})
		} else {
			p.tipDown = true
			if pressure == 0 {
				pressure = 0.5
			}
			actions = append(actions, macPenAction{
				EventKind:   macTouchActionMouseDown,
				Button:      0,
				X:           x,
				Y:           y,
				Pressure:    pressure,
				TiltX:       tiltX,
				TiltY:       tiltY,
				Rotation:    rot,
				ButtonsMask: buttonsMask(true, p.barrelDown),
				DeviceID:    p.deviceID,
			})
		}
	case "mouse_up":
		if barrel && p.barrelDown {
			p.barrelDown = false
			actions = append(actions, macPenAction{
				EventKind:   macTouchActionMouseUp,
				Button:      2,
				X:           x,
				Y:           y,
				Pressure:    0,
				TiltX:       tiltX,
				TiltY:       tiltY,
				Rotation:    rot,
				ButtonsMask: buttonsMask(p.tipDown, false),
				DeviceID:    p.deviceID,
			})
		} else if p.tipDown || e.Button == 0 || eraser {
			p.tipDown = false
			actions = append(actions, macPenAction{
				EventKind:   macTouchActionMouseUp,
				Button:      0,
				X:           x,
				Y:           y,
				Pressure:    0,
				TiltX:       tiltX,
				TiltY:       tiltY,
				Rotation:    rot,
				ButtonsMask: buttonsMask(false, p.barrelDown),
				DeviceID:    p.deviceID,
			})
		}
	case "mouse_move":
		kind := macTouchActionMouseMove
		btn := 0
		effPressure := 0.0
		if p.tipDown {
			kind = macTouchActionMouseDrag
			btn = 0
			effPressure = pressure
			if effPressure == 0 {
				effPressure = 0.5
			}
		} else if p.barrelDown {
			kind = macTouchActionMouseDrag
			btn = 2
			effPressure = pressure
		}
		actions = append(actions, macPenAction{
			EventKind:   kind,
			Button:      btn,
			X:           x,
			Y:           y,
			Pressure:    effPressure,
			TiltX:       tiltX,
			TiltY:       tiltY,
			Rotation:    rot,
			ButtonsMask: buttonsMask(p.tipDown, p.barrelDown),
			DeviceID:    p.deviceID,
		})
	}
	return actions
}

func (p *macPenState) Cancel() []macPenAction {
	var actions []macPenAction
	if p.tipDown {
		p.tipDown = false
		actions = append(actions, macPenAction{
			EventKind: macTouchActionMouseUp,
			Button:    0,
			X:         p.lastX,
			Y:         p.lastY,
			DeviceID:  p.deviceID,
		})
	}
	if p.barrelDown {
		p.barrelDown = false
		actions = append(actions, macPenAction{
			EventKind: macTouchActionMouseUp,
			Button:    2,
			X:         p.lastX,
			Y:         p.lastY,
			DeviceID:  p.deviceID,
		})
	}
	if p.inProximity {
		p.inProximity = false
		actions = append(actions, macPenAction{
			IsProximity: true,
			Entering:    false,
			Eraser:      p.eraser,
			DeviceID:    p.deviceID,
		})
	}
	return actions
}

func (p *macPenState) ensureProximity(eraser bool, actions *[]macPenAction) {
	if p.inProximity && p.eraser != eraser {
		*actions = append(*actions, macPenAction{
			IsProximity: true,
			Entering:    false,
			Eraser:      p.eraser,
			DeviceID:    p.deviceID,
		})
		p.inProximity = false
	}
	if !p.inProximity {
		p.eraser = eraser
		p.inProximity = true
		*actions = append(*actions, macPenAction{
			IsProximity: true,
			Entering:    true,
			Eraser:      eraser,
			DeviceID:    p.deviceID,
		})
	}
}

func clampInt(v, minV, maxV int) int {
	if v < minV {
		return minV
	}
	if v > maxV {
		return maxV
	}
	return v
}

// ---------------------------------------------------------------------------
// macOS 27+ Virtual HID Multi-Touch Descriptor & 97-byte Report Encoder
// ---------------------------------------------------------------------------

var macHidTouchHeader = [...]byte{
	0x05, 0x0d, // Usage Page (Digitizers)
	0x09, 0x04, // Usage (Touch Screen)
	0xa1, 0x01, // Collection (Application)
}

var macHidTouchFinger = [...]byte{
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
}

var macHidTouchTrailer = [...]byte{
	0x05, 0x0d, // Usage Page (Digitizers)
	0x09, 0x54, // Usage (Contact Count)
	0x15, 0x00, // Logical Minimum (0)
	0x25, macMaxTouchContacts, // Logical Maximum (16)
	0x75, 0x08, // Report Size (8)
	0x95, 0x01, // Report Count (1)
	0x81, 0x02, // Input (Data, Var, Abs)
	0xc0, // End Collection (Application)
}

func macHidTouchDescriptor() []byte {
	desc := make([]byte, 0, len(macHidTouchHeader)+len(macHidTouchFinger)*macMaxTouchContacts+len(macHidTouchTrailer))
	desc = append(desc, macHidTouchHeader[:]...)
	for i := 0; i < macMaxTouchContacts; i++ {
		desc = append(desc, macHidTouchFinger[:]...)
	}
	desc = append(desc, macHidTouchTrailer[:]...)
	return desc
}

const (
	macHidFlagTipSwitch  = 0x01
	macHidFlagInRange    = 0x02
	macHidFlagConfidence = 0x04
)

type macHidSlot struct {
	occupied  bool
	pointerID int
	slotID    byte
	flags     byte
	x, y      uint16
}

type macHidTouchContacts struct {
	slots [macMaxTouchContacts]macHidSlot
}

func (c *macHidTouchContacts) Update(e desktopInputEvent, bounds image.Rectangle) ([macHidReportSize]byte, bool) {
	nx, ny := normalizeInBounds(e.X, e.Y, bounds)
	x := uint16(math.Round(nx * 65535.0))
	y := uint16(math.Round(ny * 65535.0))

	switch e.Type {
	case "mouse_down", "mouse_move":
		idx := c.findOrAlloc(e.PointerID)
		if idx < 0 {
			return [macHidReportSize]byte{}, false
		}
		c.slots[idx] = macHidSlot{
			occupied:  true,
			pointerID: e.PointerID,
			slotID:    byte(idx + 1),
			flags:     macHidFlagTipSwitch | macHidFlagInRange | macHidFlagConfidence,
			x:         x,
			y:         y,
		}
		return c.encode(), true
	case "mouse_up":
		idx := c.find(e.PointerID)
		if idx < 0 {
			return [macHidReportSize]byte{}, false
		}
		c.slots[idx].flags = macHidFlagConfidence
		c.slots[idx].x = x
		c.slots[idx].y = y
		report := c.encode()
		c.slots[idx] = macHidSlot{}
		return report, true
	default:
		return [macHidReportSize]byte{}, false
	}
}

func (c *macHidTouchContacts) CancelAll() ([macHidReportSize]byte, bool) {
	hadAny := false
	for i := range c.slots {
		if c.slots[i].occupied {
			hadAny = true
			c.slots[i].flags = 0
		}
	}
	if !hadAny {
		return [macHidReportSize]byte{}, false
	}
	report := c.encode()
	c.slots = [macMaxTouchContacts]macHidSlot{}
	return report, true
}

func (c *macHidTouchContacts) find(pointerID int) int {
	for i := range c.slots {
		if c.slots[i].occupied && c.slots[i].pointerID == pointerID {
			return i
		}
	}
	return -1
}

func (c *macHidTouchContacts) findOrAlloc(pointerID int) int {
	if idx := c.find(pointerID); idx >= 0 {
		return idx
	}
	for i := range c.slots {
		if !c.slots[i].occupied {
			return i
		}
	}
	return -1
}

func (c *macHidTouchContacts) encode() [macHidReportSize]byte {
	var report [macHidReportSize]byte
	var count byte
	for _, slot := range c.slots {
		if !slot.occupied {
			continue
		}
		off := int(count) * macHidContactBytes
		report[off] = slot.flags
		report[off+1] = slot.slotID
		binary.LittleEndian.PutUint16(report[off+2:off+4], slot.x)
		binary.LittleEndian.PutUint16(report[off+4:off+6], slot.y)
		count++
	}
	report[macHidReportSize-1] = count
	return report
}

func parseMacOSMajorVersion(version string) int {
	version = strings.TrimSpace(version)
	if version == "" {
		return 0
	}
	part, _, _ := strings.Cut(version, ".")
	major, err := strconv.Atoi(part)
	if err != nil || major < 0 {
		return 0
	}
	return major
}
