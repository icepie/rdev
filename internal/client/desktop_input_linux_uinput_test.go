//go:build linux

package client

import (
	"image"
	"testing"
)

type recordedUInputEvent struct {
	typ   int
	code  int
	value int32
}

func TestUInputMultiTouchProtocolBAndClose(t *testing.T) {
	var events []recordedUInputEvent
	u := &uinputDesktopInput{
		bounds: image.Rect(0, 0, 1000, 1000),
		touch: &uinputDevice{
			emitFn: func(typ, code int, value int32) error {
				events = append(events, recordedUInputEvent{typ, code, value})
				return nil
			},
		},
	}

	// Finger 1 down -> slot 0, tracking ID 1, BTN_TOUCH=1
	if err := u.Apply(desktopInputEvent{Type: "mouse_down", PointerType: "touch", PointerID: 10, X: 250, Y: 500, Pressure: 0.6}); err != nil {
		t.Fatal(err)
	}
	// Finger 2 down -> slot 1, tracking ID 2 (BTN_TOUCH NOT re-emitted as 0)
	if err := u.Apply(desktopInputEvent{Type: "mouse_down", PointerType: "touch", PointerID: 20, X: 750, Y: 500, Pressure: 0.8}); err != nil {
		t.Fatal(err)
	}
	// Finger 1 up -> slot 0 tracking ID -1, BTN_TOUCH stays down while finger 2 is active
	if err := u.Apply(desktopInputEvent{Type: "mouse_up", PointerType: "touch", PointerID: 10, X: 250, Y: 500}); err != nil {
		t.Fatal(err)
	}
	if u.activeTouchCount() != 1 {
		t.Fatalf("expected 1 active touch slot remaining, got %d", u.activeTouchCount())
	}
	for _, ev := range events {
		if ev.typ == evKey && ev.code == btnTouch && ev.value == 0 {
			t.Fatal("BTN_TOUCH released prematurely while second finger was still active")
		}
	}

	// Close releases remaining finger 2 cleanly (slot 1 tracking ID -1 + BTN_TOUCH=0)
	if err := u.Close(); err != nil {
		t.Fatal(err)
	}
	if u.activeTouchCount() != 0 {
		t.Fatalf("expected 0 active touch slots after Close, got %d", u.activeTouchCount())
	}
	hasSlot1Release := false
	hasBtnTouchUp := false
	for _, ev := range events {
		if ev.typ == evAbs && ev.code == absMtTrackingID && ev.value == -1 {
			hasSlot1Release = true
		}
		if ev.typ == evKey && ev.code == btnTouch && ev.value == 0 {
			hasBtnTouchUp = true
		}
	}
	if !hasSlot1Release || !hasBtnTouchUp {
		t.Fatalf("expected MT release and BTN_TOUCH=0 on Close, events=%+v", events)
	}
}

func TestUInputPenTiltEraserAndClose(t *testing.T) {
	var events []recordedUInputEvent
	u := &uinputDesktopInput{
		bounds: image.Rect(0, 0, 1000, 1000),
		pen: &uinputDevice{
			emitFn: func(typ, code int, value int32) error {
				events = append(events, recordedUInputEvent{typ, code, value})
				return nil
			},
		},
	}

	if err := u.Apply(desktopInputEvent{
		Type:        "mouse_down",
		PointerType: "pen",
		Button:      5, // eraser
		X:           500,
		Y:           500,
		Pressure:    0.75,
		TiltX:       30,
		TiltY:       -45,
	}); err != nil {
		t.Fatal(err)
	}

	hasRubber := false
	hasTiltX := false
	hasTiltY := false
	hasPressure := false
	for _, ev := range events {
		if ev.typ == evKey && ev.code == btnToolRubber && ev.value == 1 {
			hasRubber = true
		}
		if ev.typ == evAbs && ev.code == absTiltX && ev.value == 30 {
			hasTiltX = true
		}
		if ev.typ == evAbs && ev.code == absTiltY && ev.value == -45 {
			hasTiltY = true
		}
		if ev.typ == evAbs && ev.code == absPressure && ev.value == 768 {
			hasPressure = true
		}
	}
	if !hasRubber || !hasTiltX || !hasTiltY || !hasPressure {
		t.Fatalf("missing pen events rubber=%v tiltX=%v tiltY=%v pressure=%v", hasRubber, hasTiltX, hasTiltY, hasPressure)
	}

	if err := u.Close(); err != nil {
		t.Fatal(err)
	}
	if u.penTipDown || u.penToolActive != 0 {
		t.Fatalf("pen state not cleared on Close")
	}
}
