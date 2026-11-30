package client

import (
	"encoding/binary"
	"image"
	"math"
	"testing"
	"time"
)

func TestMacTouchWorkaroundSingleTapAndDoubleTap(t *testing.T) {
	wt := newMacTouchWorkaround()
	bounds := image.Rect(0, 0, 1000, 1000)
	t0 := time.Unix(1000, 0)

	down1 := wt.Handle(desktopInputEvent{Type: "mouse_down", PointerType: "touch", PointerID: 1, X: 500, Y: 400}, bounds, t0)
	if len(down1) != 0 {
		t.Fatalf("expected 50ms grace to defer down, got %+v", down1)
	}
	up1 := wt.Handle(desktopInputEvent{Type: "mouse_up", PointerType: "touch", PointerID: 1, X: 500, Y: 400}, bounds, t0.Add(30*time.Millisecond))
	if len(up1) != 2 || up1[0].Kind != macTouchActionMouseDown || up1[0].ClickState != 1 || up1[1].Kind != macTouchActionMouseUp {
		t.Fatalf("unexpected tap actions: %+v", up1)
	}

	// Second tap within 250ms & 2.5% diagonal reuses first tap point with ClickState=2.
	t1 := t0.Add(120 * time.Millisecond)
	wt.Handle(desktopInputEvent{Type: "mouse_down", PointerType: "touch", PointerID: 2, X: 505, Y: 404}, bounds, t1)
	up2 := wt.Handle(desktopInputEvent{Type: "mouse_up", PointerType: "touch", PointerID: 2, X: 505, Y: 404}, bounds, t1.Add(25*time.Millisecond))
	if len(up2) != 2 || up2[0].ClickState != 2 || up2[0].X != 500 || up2[0].Y != 400 {
		t.Fatalf("unexpected double-tap actions: %+v", up2)
	}
}

func TestMacTouchWorkaroundDragAndLongPress(t *testing.T) {
	bounds := image.Rect(0, 0, 1000, 1000)
	t0 := time.Unix(2000, 0)

	wt := newMacTouchWorkaround()
	wt.Handle(desktopInputEvent{Type: "mouse_down", PointerType: "touch", PointerID: 1, X: 200, Y: 200}, bounds, t0)
	drag := wt.Handle(desktopInputEvent{Type: "mouse_move", PointerType: "touch", PointerID: 1, X: 250, Y: 220}, bounds, t0.Add(110*time.Millisecond))
	if len(drag) != 2 || drag[0].Kind != macTouchActionMouseDown || drag[1].Kind != macTouchActionMouseDrag {
		t.Fatalf("unexpected drag actions: %+v", drag)
	}
	up := wt.Handle(desktopInputEvent{Type: "mouse_up", PointerType: "touch", PointerID: 1, X: 260, Y: 220}, bounds, t0.Add(140*time.Millisecond))
	if len(up) != 1 || up[0].Kind != macTouchActionMouseUp {
		t.Fatalf("unexpected drag up actions: %+v", up)
	}

	// Long press (>= 650ms stationary) -> right click.
	wt2 := newMacTouchWorkaround()
	wt2.Handle(desktopInputEvent{Type: "mouse_down", PointerType: "touch", PointerID: 5, X: 300, Y: 300}, bounds, t0)
	rc := wt2.Tick(t0.Add(660 * time.Millisecond))
	if len(rc) != 2 || rc[0].Kind != macTouchActionMouseDown || rc[0].Button != 2 || rc[1].Kind != macTouchActionMouseUp || rc[1].Button != 2 {
		t.Fatalf("expected right-click on long press, got %+v", rc)
	}
	if lift := wt2.Handle(desktopInputEvent{Type: "mouse_up", PointerType: "touch", PointerID: 5, X: 300, Y: 300}, bounds, t0.Add(700*time.Millisecond)); len(lift) != 0 {
		t.Fatalf("expected no click after long-press lift, got %+v", lift)
	}
}

func TestMacTouchWorkaroundTwoFingerGestures(t *testing.T) {
	bounds := image.Rect(0, 0, 1000, 1000)
	t0 := time.Unix(3000, 0)

	// 1. Pinch -> Magnify
	wt := newMacTouchWorkaround()
	wt.Handle(desktopInputEvent{Type: "mouse_down", PointerType: "touch", PointerID: 1, X: 400, Y: 500}, bounds, t0)
	wt.Handle(desktopInputEvent{Type: "mouse_down", PointerType: "touch", PointerID: 2, X: 600, Y: 500}, bounds, t0.Add(10*time.Millisecond))
	wt.Handle(desktopInputEvent{Type: "mouse_move", PointerType: "touch", PointerID: 1, X: 340, Y: 500}, bounds, t0.Add(55*time.Millisecond))
	mag := wt.Handle(desktopInputEvent{Type: "mouse_move", PointerType: "touch", PointerID: 2, X: 660, Y: 500}, bounds, t0.Add(65*time.Millisecond))
	hasMag := false
	for _, a := range mag {
		if a.Kind == macTouchActionGesture && a.Gesture == macGestureMagnify && a.Phase == macGesturePhaseChanged && a.Amount > 0 {
			hasMag = true
		}
	}
	if !hasMag {
		t.Fatalf("expected magnify changed gesture, got %+v", mag)
	}
	end := wt.Handle(desktopInputEvent{Type: "mouse_up", PointerType: "touch", PointerID: 2, X: 660, Y: 500}, bounds, t0.Add(80*time.Millisecond))
	if len(end) == 0 || end[len(end)-1].Phase != macGesturePhaseEnded {
		t.Fatalf("expected magnify ended, got %+v", end)
	}

	// 2. Parallel drag -> Smooth Scroll (even with staggered finger frames)
	wtScroll := newMacTouchWorkaround()
	wtScroll.Handle(desktopInputEvent{Type: "mouse_down", PointerType: "touch", PointerID: 1, X: 400, Y: 500}, bounds, t0)
	wtScroll.Handle(desktopInputEvent{Type: "mouse_down", PointerType: "touch", PointerID: 2, X: 500, Y: 500}, bounds, t0.Add(10*time.Millisecond))
	s1 := wtScroll.Handle(desktopInputEvent{Type: "mouse_move", PointerType: "touch", PointerID: 1, X: 400, Y: 540}, bounds, t0.Add(55*time.Millisecond))
	s2 := wtScroll.Handle(desktopInputEvent{Type: "mouse_move", PointerType: "touch", PointerID: 2, X: 500, Y: 540}, bounds, t0.Add(65*time.Millisecond))
	var totalDY int32
	for _, a := range append(s1, s2...) {
		if a.Kind == macTouchActionScroll {
			totalDY += a.ScrollDY
		}
	}
	if totalDY < 40 {
		t.Fatalf("expected >=40px smooth scroll, got %d", totalDY)
	}

	// 3. Twist -> Rotate
	wtRot := newMacTouchWorkaround()
	wtRot.Handle(desktopInputEvent{Type: "mouse_down", PointerType: "touch", PointerID: 1, X: 400, Y: 500}, bounds, t0)
	wtRot.Handle(desktopInputEvent{Type: "mouse_down", PointerType: "touch", PointerID: 2, X: 600, Y: 500}, bounds, t0.Add(10*time.Millisecond))
	ang := 30.0 * math.Pi / 180.0
	dx := int(math.Round(100.0 * math.Cos(ang)))
	dy := int(math.Round(100.0 * math.Sin(ang)))
	wtRot.Handle(desktopInputEvent{Type: "mouse_move", PointerType: "touch", PointerID: 1, X: 500 - dx, Y: 500 - dy}, bounds, t0.Add(30*time.Millisecond))
	rot := wtRot.Handle(desktopInputEvent{Type: "mouse_move", PointerType: "touch", PointerID: 2, X: 500 + dx, Y: 500 + dy}, bounds, t0.Add(55*time.Millisecond))
	hasRot := false
	for _, a := range rot {
		if a.Kind == macTouchActionGesture && a.Gesture == macGestureRotate && a.Phase == macGesturePhaseChanged && a.Amount > 15 {
			hasRot = true
		}
	}
	if !hasRot {
		t.Fatalf("expected rotate gesture, got %+v", rot)
	}
}

func TestMacPenStateAndHidDescriptor(t *testing.T) {
	pen := newMacPenState()
	down := pen.Handle(desktopInputEvent{
		Type:        "mouse_down",
		PointerType: "pen",
		Button:      0,
		X:           120,
		Y:           240,
		Pressure:    0.8,
		TiltX:       45,
		TiltY:       -45,
		Twist:       90,
	})
	if len(down) != 2 || !down[0].IsProximity || !down[0].Entering || down[0].Eraser {
		t.Fatalf("unexpected pen proximity: %+v", down)
	}
	if math.Abs(down[1].Pressure-0.8) > 1e-6 || math.Abs(down[1].TiltX-0.5) > 1e-6 || math.Abs(down[1].TiltY+0.5) > 1e-6 {
		t.Fatalf("unexpected pen tablet point: %+v", down[1])
	}
	cancel := pen.Cancel()
	if len(cancel) != 2 || !cancel[1].IsProximity || cancel[1].Entering {
		t.Fatalf("unexpected pen cancel: %+v", cancel)
	}

	desc := macHidTouchDescriptor()
	if len(desc) != 6+16*56+15 {
		t.Fatalf("unexpected HID descriptor length %d", len(desc))
	}

	bounds := image.Rect(0, 0, 1001, 1001)
	var hid macHidTouchContacts
	r1, ok := hid.Update(desktopInputEvent{Type: "mouse_down", PointerType: "touch", PointerID: 42, X: 500, Y: 1000}, bounds)
	if !ok {
		t.Fatal("expected HID report")
	}
	if r1[0] != 0x07 || r1[1] != 1 || binary.LittleEndian.Uint16(r1[2:4]) != 32768 || binary.LittleEndian.Uint16(r1[4:6]) != 65535 || r1[macHidReportSize-1] != 1 {
		t.Fatalf("unexpected HID report: %x", r1[:8])
	}
	r2, ok := hid.Update(desktopInputEvent{Type: "mouse_up", PointerType: "touch", PointerID: 42, X: 500, Y: 1000}, bounds)
	if !ok || r2[0] != 0x04 || r2[macHidReportSize-1] != 1 {
		t.Fatalf("unexpected HID lift report: %x", r2[:8])
	}

	if parseMacOSMajorVersion("27.0.1") != 27 || parseMacOSMajorVersion("15.4") != 15 {
		t.Fatal("parseMacOSMajorVersion failed")
	}
}
