//go:build linux

package client

import (
	"encoding/binary"
	"fmt"
	"image"
	"log"
	"os"
	"os/exec"
	"strings"
	"syscall"
	"time"
	"unsafe"
)

const (
	evSyn = 0x00
	evKey = 0x01
	evRel = 0x02
	evAbs = 0x03

	synReport = 0

	relX      = 0x00
	relY      = 0x01
	relHWheel = 0x06
	relWheel  = 0x08

	absX            = 0x00
	absY            = 0x01
	absPressure     = 0x18
	absTiltX        = 0x1a
	absTiltY        = 0x1b
	absMtSlot       = 0x2f
	absMtPositionX  = 0x35
	absMtPositionY  = 0x36
	absMtTrackingID = 0x39
	absMtPressure   = 0x3a

	inputPropDirect = 0x01

	btnLeft       = 0x110
	btnRight      = 0x111
	btnMiddle     = 0x112
	btnSide       = 0x113
	btnExtra      = 0x114
	btnBack       = 0x116
	btnForward    = 0x115
	btnToolPen    = 0x140
	btnToolRubber = 0x141
	btnToolFinger = 0x145
	btnTouch      = 0x14a
	btnStylus     = 0x14b
	btnStylus2    = 0x14c

	uinputMaxTouchSlots = 16

	busUSB = 0x03

	uinputReadyTimeout = 2 * time.Second
	uinputCreateDelay  = 150 * time.Millisecond
)

const (
	uinputIOCTLBase = uintptr('U')
	uiDevCreate     = uintptr(0x5501)
	uiDevDestroy    = uintptr(0x5502)
)

type uinputTouchSlot struct {
	active     bool
	pointerID  int
	trackingID int32
}

type uinputDesktopInput struct {
	keyboard       *uinputDevice
	mouse          *uinputDevice
	touch          *uinputDevice
	pen            *uinputDevice
	bounds         image.Rectangle
	touchSlots     [uinputMaxTouchSlots]uinputTouchSlot
	nextTrackingID int32
	penToolActive  int
	penTipDown     bool
	penBarrelDown  bool
}

type uinputDevice struct {
	file   *os.File
	emitFn func(typ, code int, value int32) error
	lastX  int
	lastY  int
	hasPt  bool
}

type uinputAbsConfig struct {
	Code       int
	Minimum    int32
	Maximum    int32
	Resolution int32
}

type inputID struct {
	BusType uint16
	Vendor  uint16
	Product uint16
	Version uint16
}

type uinputSetup struct {
	ID           inputID
	Name         [80]byte
	FFEffectsMax uint32
}

type inputAbsInfo struct {
	Value      int32
	Minimum    int32
	Maximum    int32
	Fuzz       int32
	Flat       int32
	Resolution int32
}

type uinputAbsSetup struct {
	Code    uint16
	Pad     [3]uint16
	AbsInfo inputAbsInfo
}

type inputEvent struct {
	Time  syscall.Timeval
	Type  uint16
	Code  uint16
	Value int32
}

func uinputAvailable() bool {
	file, err := prepareUInputFile()
	if err != nil {
		return false
	}
	file.Close()
	return true
}

func prepareUInputFile() (*os.File, error) {
	file, err := openUInputFile()
	if err == nil {
		return file, nil
	}
	if os.Geteuid() != 0 {
		return nil, err
	}
	loadUInputModule()
	deadline := time.Now().Add(uinputReadyTimeout)
	for {
		file, err = openUInputFile()
		if err == nil {
			return file, nil
		}
		if time.Now().After(deadline) {
			return nil, err
		}
		time.Sleep(50 * time.Millisecond)
	}
}

func openUInputFile() (*os.File, error) {
	paths := []string{"/dev/uinput", "/dev/input/uinput"}
	var errors []string
	for _, path := range paths {
		file, err := os.OpenFile(path, os.O_WRONLY|syscall.O_NONBLOCK, 0)
		if err == nil {
			return file, nil
		}
		errors = append(errors, fmt.Sprintf("%s: %v", path, err))
	}
	return nil, fmt.Errorf("open uinput: %s", strings.Join(errors, "; "))
}

func loadUInputModule() {
	candidates := []string{"modprobe", "/sbin/modprobe", "/usr/sbin/modprobe"}
	for _, command := range candidates {
		if strings.Contains(command, "/") {
			if _, err := os.Stat(command); err != nil {
				continue
			}
		} else if _, err := exec.LookPath(command); err != nil {
			continue
		}
		if err := exec.Command(command, "uinput").Run(); err == nil {
			return
		}
	}
}

func newUInputDesktopInput() (desktopInput, error) {
	input := &uinputDesktopInput{}
	var errors []string
	var err error
	input.keyboard, err = newUInputDevice("RDev keyboard", uinputKeyboardKeys(), nil, nil, nil)
	if err != nil {
		errors = append(errors, err.Error())
	}
	input.mouse, err = newUInputDevice("RDev mouse", []int{btnLeft, btnRight, btnMiddle, btnSide, btnExtra, btnBack, btnForward}, []int{relX, relY, relWheel, relHWheel}, nil, nil)
	if err != nil {
		errors = append(errors, err.Error())
	}
	input.touch, err = newUInputDevice(
		"RDev touch",
		[]int{btnTouch, btnToolFinger},
		nil,
		[]uinputAbsConfig{
			{Code: absX, Maximum: 65535, Resolution: 10},
			{Code: absY, Maximum: 65535, Resolution: 10},
			{Code: absMtSlot, Maximum: uinputMaxTouchSlots - 1},
			{Code: absMtTrackingID, Maximum: 65535},
			{Code: absMtPositionX, Maximum: 65535, Resolution: 10},
			{Code: absMtPositionY, Maximum: 65535, Resolution: 10},
			{Code: absMtPressure, Maximum: 1024},
		},
		[]int{inputPropDirect},
	)
	if err != nil {
		errors = append(errors, err.Error())
	}
	input.pen, err = newUInputDevice(
		"RDev pen",
		[]int{btnTouch, btnToolPen, btnToolRubber, btnStylus, btnStylus2},
		nil,
		[]uinputAbsConfig{
			{Code: absX, Maximum: 65535, Resolution: 10},
			{Code: absY, Maximum: 65535, Resolution: 10},
			{Code: absPressure, Maximum: 1024},
			{Code: absTiltX, Minimum: -90, Maximum: 90},
			{Code: absTiltY, Minimum: -90, Maximum: 90},
		},
		[]int{inputPropDirect},
	)
	if err != nil {
		errors = append(errors, err.Error())
	}
	if input.keyboard == nil && input.mouse == nil && input.touch == nil && input.pen == nil {
		input.Close()
		return nil, fmt.Errorf("initialize uinput devices: %s", strings.Join(errors, "; "))
	}
	if len(errors) > 0 {
		log.Printf("uinput initialized with partial device support: %s", strings.Join(errors, "; "))
	}
	time.Sleep(uinputCreateDelay)
	return input, nil
}

func (u *uinputDesktopInput) Backend() string { return "uinput" }

func (u *uinputDesktopInput) SetBounds(bounds image.Rectangle) { u.bounds = bounds }

func (u *uinputDesktopInput) Close() error {
	u.releaseActiveTouchSlots()
	u.releaseActivePen()
	var first error
	for _, device := range []*uinputDevice{u.keyboard, u.mouse, u.touch, u.pen} {
		if device == nil {
			continue
		}
		if err := device.Close(); err != nil && first == nil {
			first = err
		}
	}
	u.keyboard, u.mouse, u.touch, u.pen = nil, nil, nil, nil
	return first
}

func (u *uinputDesktopInput) Apply(event desktopInputEvent) error {
	switch event.Type {
	case "key_down", "key_up":
		if u.keyboard == nil {
			return nil
		}
		if key := uinputKeycode(event); key != 0 {
			value := int32(1)
			if event.Type == "key_up" {
				value = 0
			}
			return u.keyboard.key(key, value)
		}
		return nil
	case "mouse_move", "mouse_down", "mouse_up":
		if event.PointerType == "touch" && u.touch != nil {
			return u.applyTouch(event)
		}
		if event.PointerType == "pen" && u.pen != nil {
			return u.applyPen(event)
		}
		if u.mouse == nil {
			return nil
		}
		return u.applyMouse(event)
	case "wheel":
		if u.mouse == nil {
			return nil
		}
		return u.applyWheel(event)
	}
	return nil
}

func (u *uinputDesktopInput) applyMouse(event desktopInputEvent) error {
	switch event.Type {
	case "mouse_move":
		return u.mouse.moveTo(event.X, event.Y)
	case "mouse_down":
		if err := u.mouse.moveTo(event.X, event.Y); err != nil {
			return err
		}
		return u.mouse.key(uinputButton(event.Button), 1)
	case "mouse_up":
		if err := u.mouse.moveTo(event.X, event.Y); err != nil {
			return err
		}
		return u.mouse.key(uinputButton(event.Button), 0)
	}
	return nil
}

func (u *uinputDesktopInput) applyWheel(event desktopInputEvent) error {
	if event.DeltaY != 0 {
		if err := u.mouse.emit(evRel, relWheel, int32(wheelStep(-event.DeltaY))); err != nil {
			return err
		}
	}
	if event.DeltaX != 0 {
		if err := u.mouse.emit(evRel, relHWheel, int32(wheelStep(event.DeltaX))); err != nil {
			return err
		}
	}
	return u.mouse.sync()
}

func (u *uinputDesktopInput) findTouchSlot(pointerID int) int {
	for i := range u.touchSlots {
		if u.touchSlots[i].active && u.touchSlots[i].pointerID == pointerID {
			return i
		}
	}
	return -1
}

func (u *uinputDesktopInput) allocTouchSlot(pointerID int) int {
	if idx := u.findTouchSlot(pointerID); idx >= 0 {
		return idx
	}
	for i := range u.touchSlots {
		if !u.touchSlots[i].active {
			return i
		}
	}
	return -1
}

func (u *uinputDesktopInput) activeTouchCount() int {
	n := 0
	for i := range u.touchSlots {
		if u.touchSlots[i].active {
			n++
		}
	}
	return n
}

func (u *uinputDesktopInput) applyTouch(event desktopInputEvent) error {
	absXVal := int32(u.scaleAbsX(event.X))
	absYVal := int32(u.scaleAbsY(event.Y))
	pressure := int32(min(1, max(0, event.Pressure)) * 1024)
	if event.Type != "mouse_up" && pressure == 0 {
		pressure = 512
	}

	switch event.Type {
	case "mouse_down":
		slot := u.allocTouchSlot(event.PointerID)
		if slot < 0 {
			return nil
		}
		wasEmpty := u.activeTouchCount() == 0
		if !u.touchSlots[slot].active {
			u.nextTrackingID++
			if u.nextTrackingID > 65535 || u.nextTrackingID <= 0 {
				u.nextTrackingID = 1
			}
			u.touchSlots[slot] = uinputTouchSlot{
				active:     true,
				pointerID:  event.PointerID,
				trackingID: u.nextTrackingID,
			}
		}
		if err := u.touch.emit(evAbs, absMtSlot, int32(slot)); err != nil {
			return err
		}
		if err := u.touch.emit(evAbs, absMtTrackingID, u.touchSlots[slot].trackingID); err != nil {
			return err
		}
		if err := u.touch.emit(evAbs, absMtPositionX, absXVal); err != nil {
			return err
		}
		if err := u.touch.emit(evAbs, absMtPositionY, absYVal); err != nil {
			return err
		}
		if err := u.touch.emit(evAbs, absMtPressure, pressure); err != nil {
			return err
		}
		if wasEmpty {
			if err := u.touch.emit(evKey, btnTouch, 1); err != nil {
				return err
			}
			if err := u.touch.emit(evKey, btnToolFinger, 1); err != nil {
				return err
			}
		}
		if err := u.touch.emit(evAbs, absX, absXVal); err != nil {
			return err
		}
		if err := u.touch.emit(evAbs, absY, absYVal); err != nil {
			return err
		}
		return u.touch.sync()
	case "mouse_move":
		slot := u.findTouchSlot(event.PointerID)
		if slot < 0 {
			return nil
		}
		if err := u.touch.emit(evAbs, absMtSlot, int32(slot)); err != nil {
			return err
		}
		if err := u.touch.emit(evAbs, absMtPositionX, absXVal); err != nil {
			return err
		}
		if err := u.touch.emit(evAbs, absMtPositionY, absYVal); err != nil {
			return err
		}
		if err := u.touch.emit(evAbs, absMtPressure, pressure); err != nil {
			return err
		}
		if slot == 0 {
			if err := u.touch.emit(evAbs, absX, absXVal); err != nil {
				return err
			}
			if err := u.touch.emit(evAbs, absY, absYVal); err != nil {
				return err
			}
		}
		return u.touch.sync()
	case "mouse_up":
		slot := u.findTouchSlot(event.PointerID)
		if slot < 0 {
			return nil
		}
		u.touchSlots[slot] = uinputTouchSlot{}
		if err := u.touch.emit(evAbs, absMtSlot, int32(slot)); err != nil {
			return err
		}
		if err := u.touch.emit(evAbs, absMtTrackingID, -1); err != nil {
			return err
		}
		if u.activeTouchCount() == 0 {
			if err := u.touch.emit(evKey, btnTouch, 0); err != nil {
				return err
			}
			if err := u.touch.emit(evKey, btnToolFinger, 0); err != nil {
				return err
			}
		}
		return u.touch.sync()
	}
	return nil
}

func (u *uinputDesktopInput) releaseActiveTouchSlots() {
	if u.touch == nil {
		return
	}
	released := false
	for i := range u.touchSlots {
		if !u.touchSlots[i].active {
			continue
		}
		released = true
		u.touchSlots[i] = uinputTouchSlot{}
		_ = u.touch.emit(evAbs, absMtSlot, int32(i))
		_ = u.touch.emit(evAbs, absMtTrackingID, -1)
	}
	if released {
		_ = u.touch.emit(evKey, btnTouch, 0)
		_ = u.touch.emit(evKey, btnToolFinger, 0)
		_ = u.touch.sync()
	}
}

func (u *uinputDesktopInput) applyPen(event desktopInputEvent) error {
	tool := btnToolPen
	if event.Button == 5 {
		tool = btnToolRubber
	}
	if u.penToolActive != 0 && u.penToolActive != tool {
		if err := u.pen.emit(evKey, u.penToolActive, 0); err != nil {
			return err
		}
		u.penToolActive = 0
	}
	if u.penToolActive == 0 {
		if err := u.pen.emit(evKey, tool, 1); err != nil {
			return err
		}
		u.penToolActive = tool
	}

	if err := u.pen.emit(evAbs, absX, int32(u.scaleAbsX(event.X))); err != nil {
		return err
	}
	if err := u.pen.emit(evAbs, absY, int32(u.scaleAbsY(event.Y))); err != nil {
		return err
	}
	if err := u.pen.emit(evAbs, absTiltX, int32(clampInt(event.TiltX, -90, 90))); err != nil {
		return err
	}
	if err := u.pen.emit(evAbs, absTiltY, int32(clampInt(event.TiltY, -90, 90))); err != nil {
		return err
	}

	pressure := int32(min(1, max(0, event.Pressure)) * 1024)
	switch event.Type {
	case "mouse_down":
		if event.Button == 2 {
			u.penBarrelDown = true
			if err := u.pen.emit(evKey, btnStylus, 1); err != nil {
				return err
			}
		} else {
			u.penTipDown = true
			if pressure == 0 {
				pressure = 512
			}
			if err := u.pen.emit(evAbs, absPressure, pressure); err != nil {
				return err
			}
			if err := u.pen.emit(evKey, btnTouch, 1); err != nil {
				return err
			}
		}
	case "mouse_move":
		if u.penTipDown {
			if pressure == 0 {
				pressure = 512
			}
			if err := u.pen.emit(evAbs, absPressure, pressure); err != nil {
				return err
			}
		} else {
			if err := u.pen.emit(evAbs, absPressure, 0); err != nil {
				return err
			}
		}
	case "mouse_up":
		if event.Button == 2 && u.penBarrelDown {
			u.penBarrelDown = false
			if err := u.pen.emit(evKey, btnStylus, 0); err != nil {
				return err
			}
		} else {
			u.penTipDown = false
			if err := u.pen.emit(evAbs, absPressure, 0); err != nil {
				return err
			}
			if err := u.pen.emit(evKey, btnTouch, 0); err != nil {
				return err
			}
		}
	}
	return u.pen.sync()
}

func (u *uinputDesktopInput) releaseActivePen() {
	if u.pen == nil {
		return
	}
	changed := false
	if u.penTipDown {
		u.penTipDown = false
		_ = u.pen.emit(evAbs, absPressure, 0)
		_ = u.pen.emit(evKey, btnTouch, 0)
		changed = true
	}
	if u.penBarrelDown {
		u.penBarrelDown = false
		_ = u.pen.emit(evKey, btnStylus, 0)
		changed = true
	}
	if u.penToolActive != 0 {
		_ = u.pen.emit(evKey, u.penToolActive, 0)
		u.penToolActive = 0
		changed = true
	}
	if changed {
		_ = u.pen.sync()
	}
}

func (u *uinputDesktopInput) scaleAbsX(value int) int {
	return scaleAbsCoord(value, u.bounds.Min.X, u.bounds.Max.X)
}

func (u *uinputDesktopInput) scaleAbsY(value int) int {
	return scaleAbsCoord(value, u.bounds.Min.Y, u.bounds.Max.Y)
}

func scaleAbsCoord(value, minValue, maxValue int) int {
	if maxValue <= minValue {
		return scaleAbs(value)
	}
	if value < minValue {
		value = minValue
	}
	if value >= maxValue {
		value = maxValue - 1
	}
	return (value - minValue) * 65535 / (maxValue - minValue)
}

func scaleAbs(value int) int {
	if value < 0 {
		return 0
	}
	if value > 65535 {
		return 65535
	}
	return value
}

func wheelStep(delta int) int {
	if delta == 0 {
		return 0
	}
	step := delta / 120
	if step == 0 {
		if delta > 0 {
			return 1
		}
		return -1
	}
	return step
}

func newUInputDevice(name string, keyBits, relBits []int, absAxes []uinputAbsConfig, propBits []int) (*uinputDevice, error) {
	file, err := prepareUInputFile()
	if err != nil {
		return nil, fmt.Errorf("open uinput for %s: %w", name, err)
	}
	device := &uinputDevice{file: file}
	if err := device.setup(name, keyBits, relBits, absAxes, propBits); err != nil {
		device.Close()
		return nil, err
	}
	return device, nil
}

func (d *uinputDevice) setup(name string, keyBits, relBits []int, absAxes []uinputAbsConfig, propBits []int) error {
	if len(keyBits) > 0 {
		if err := d.ioctl(uiSetEVBit, evKey); err != nil {
			return fmt.Errorf("uinput set EV_KEY for %s: %w", name, err)
		}
		for _, key := range keyBits {
			if err := d.ioctl(uiSetKeyBit, key); err != nil {
				return fmt.Errorf("uinput set keybit %d for %s: %w", key, name, err)
			}
		}
	}
	if len(relBits) > 0 {
		if err := d.ioctl(uiSetEVBit, evRel); err != nil {
			return fmt.Errorf("uinput set EV_REL for %s: %w", name, err)
		}
		for _, rel := range relBits {
			if err := d.ioctl(uiSetRelBit, rel); err != nil {
				return fmt.Errorf("uinput set relbit %d for %s: %w", rel, name, err)
			}
		}
	}
	if len(absAxes) > 0 {
		if err := d.ioctl(uiSetEVBit, evAbs); err != nil {
			return fmt.Errorf("uinput set EV_ABS for %s: %w", name, err)
		}
		for _, axis := range absAxes {
			if err := d.ioctl(uiSetAbsBit, axis.Code); err != nil {
				return fmt.Errorf("uinput set absbit %d for %s: %w", axis.Code, name, err)
			}
			if err := d.setupAbs(axis.Code, axis.Minimum, axis.Maximum, axis.Resolution); err != nil {
				return err
			}
		}
	}
	for _, prop := range propBits {
		if err := d.ioctl(uiSetPropBit, prop); err != nil {
			return fmt.Errorf("uinput set propbit %d for %s: %w", prop, name, err)
		}
	}
	setup := uinputSetup{ID: inputID{BusType: busUSB, Vendor: 0x5244, Product: 0x4556, Version: 1}}
	copy(setup.Name[:], []byte(name))
	if err := d.ioctlPtr(uiDevSetup, unsafe.Pointer(&setup)); err != nil {
		return fmt.Errorf("uinput setup device %s: %w", name, err)
	}
	if err := d.ioctl(uiDevCreate, 0); err != nil {
		return fmt.Errorf("uinput create device %s: %w", name, err)
	}
	time.Sleep(uinputCreateDelay)
	return nil
}

func (d *uinputDevice) Close() error {
	if d.file == nil {
		return nil
	}
	_ = d.ioctl(uiDevDestroy, 0)
	err := d.file.Close()
	d.file = nil
	return err
}

func (d *uinputDevice) moveTo(x, y int) error {
	if !d.hasPt {
		d.lastX, d.lastY, d.hasPt = x, y, true
		return nil
	}
	dx := x - d.lastX
	dy := y - d.lastY
	d.lastX, d.lastY = x, y
	if dx == 0 && dy == 0 {
		return nil
	}
	if err := d.emit(evRel, relX, int32(dx)); err != nil {
		return err
	}
	if err := d.emit(evRel, relY, int32(dy)); err != nil {
		return err
	}
	return d.sync()
}

func (d *uinputDevice) key(code int, value int32) error {
	if code == 0 {
		return nil
	}
	if err := d.emit(evKey, code, value); err != nil {
		return err
	}
	return d.sync()
}

func (d *uinputDevice) sync() error { return d.emit(evSyn, synReport, 0) }

func (d *uinputDevice) emit(typ, code int, value int32) error {
	if d.emitFn != nil {
		return d.emitFn(typ, code, value)
	}
	event := inputEvent{Type: uint16(typ), Code: uint16(code), Value: value}
	return binary.Write(d.file, binary.LittleEndian, event)
}

func (d *uinputDevice) setupAbs(code int, minValue, maxValue, resolution int32) error {
	setup := uinputAbsSetup{Code: uint16(code), AbsInfo: inputAbsInfo{Minimum: minValue, Maximum: maxValue, Resolution: resolution}}
	if err := d.ioctlPtr(uiAbsSetup, unsafe.Pointer(&setup)); err != nil {
		return fmt.Errorf("uinput setup abs %d: %w", code, err)
	}
	return nil
}

func (d *uinputDevice) ioctl(req uintptr, value int) error {
	_, _, errno := syscall.Syscall(syscall.SYS_IOCTL, d.file.Fd(), req, uintptr(value))
	if errno != 0 {
		return errno
	}
	return nil
}

func (d *uinputDevice) ioctlPtr(req uintptr, ptr unsafe.Pointer) error {
	_, _, errno := syscall.Syscall(syscall.SYS_IOCTL, d.file.Fd(), req, uintptr(ptr))
	if errno != 0 {
		return errno
	}
	return nil
}

func uiIOW(nr uintptr, size uintptr) uintptr {
	return (1 << 30) | (size << 16) | (uinputIOCTLBase << 8) | nr
}

var (
	uiDevSetup   = uiIOW(3, unsafe.Sizeof(uinputSetup{}))
	uiAbsSetup   = uiIOW(4, unsafe.Sizeof(uinputAbsSetup{}))
	uiSetEVBit   = uiIOW(100, unsafe.Sizeof(int32(0)))
	uiSetKeyBit  = uiIOW(101, unsafe.Sizeof(int32(0)))
	uiSetRelBit  = uiIOW(102, unsafe.Sizeof(int32(0)))
	uiSetAbsBit  = uiIOW(103, unsafe.Sizeof(int32(0)))
	uiSetPropBit = uiIOW(110, unsafe.Sizeof(int32(0)))
)

func uinputButton(button int) int {
	switch button {
	case 1:
		return btnMiddle
	case 2:
		return btnRight
	case 3:
		return btnSide
	case 4:
		return btnExtra
	default:
		return btnLeft
	}
}

func uinputKeyboardKeys() []int {
	keys := []int{}
	for _, key := range []int{1, 14, 15, 28, 29, 42, 54, 55, 56, 57, 58, 69, 70, 87, 88, 96, 97, 98, 99, 100, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111, 119, 125, 126, 127} {
		keys = append(keys, key)
	}
	for key := 2; key <= 13; key++ {
		keys = append(keys, key)
	}
	for key := 16; key <= 53; key++ {
		keys = append(keys, key)
	}
	for key := 59; key <= 68; key++ {
		keys = append(keys, key)
	}
	for key := 71; key <= 83; key++ {
		keys = append(keys, key)
	}
	for key := 86; key <= 88; key++ {
		keys = append(keys, key)
	}
	return keys
}

func uinputKeycode(event desktopInputEvent) int {
	code := event.Code
	if (code == "" || code == "Unidentified") && len(event.Key) == 1 {
		ch := event.Key[0]
		if ch >= 'a' && ch <= 'z' {
			code = "Key" + string(ch-('a'-'A'))
		} else if ch >= 'A' && ch <= 'Z' {
			code = "Key" + string(ch)
		} else if ch >= '0' && ch <= '9' {
			code = "Digit" + string(ch)
		}
	}
	if strings.HasPrefix(code, "Key") && len(code) == 4 {
		return map[byte]int{
			'A': 30, 'B': 48, 'C': 46, 'D': 32, 'E': 18, 'F': 33, 'G': 34, 'H': 35, 'I': 23, 'J': 36, 'K': 37, 'L': 38, 'M': 50,
			'N': 49, 'O': 24, 'P': 25, 'Q': 16, 'R': 19, 'S': 31, 'T': 20, 'U': 22, 'V': 47, 'W': 17, 'X': 45, 'Y': 21, 'Z': 44,
		}[code[3]]
	}
	if strings.HasPrefix(code, "Digit") && len(code) == 6 {
		return map[byte]int{'1': 2, '2': 3, '3': 4, '4': 5, '5': 6, '6': 7, '7': 8, '8': 9, '9': 10, '0': 11}[code[5]]
	}
	switch code {
	case "Escape":
		return 1
	case "Backspace":
		return 14
	case "Tab":
		return 15
	case "Enter":
		return 28
	case "NumpadEnter":
		return 96
	case "ControlLeft":
		return 29
	case "ShiftLeft":
		return 42
	case "ShiftRight":
		return 54
	case "AltLeft":
		return 56
	case "Space":
		return 57
	case "CapsLock":
		return 58
	case "F1":
		return 59
	case "F2":
		return 60
	case "F3":
		return 61
	case "F4":
		return 62
	case "F5":
		return 63
	case "F6":
		return 64
	case "F7":
		return 65
	case "F8":
		return 66
	case "F9":
		return 67
	case "F10":
		return 68
	case "F11":
		return 87
	case "F12":
		return 88
	case "Home":
		return 102
	case "ArrowUp":
		return 103
	case "PageUp":
		return 104
	case "ArrowLeft":
		return 105
	case "ArrowRight":
		return 106
	case "End":
		return 107
	case "ArrowDown":
		return 108
	case "PageDown":
		return 109
	case "Insert":
		return 110
	case "Delete":
		return 111
	case "MetaLeft", "OSLeft":
		return 125
	case "MetaRight", "OSRight":
		return 126
	case "ContextMenu":
		return 127
	case "NumLock":
		return 69
	case "ScrollLock":
		return 70
	case "IntlBackslash":
		return 86
	case "PrintScreen":
		return 99
	case "Pause":
		return 119
	case "ControlRight":
		return 97
	case "AltRight":
		return 100
	case "Minus":
		return 12
	case "Equal":
		return 13
	case "BracketLeft":
		return 26
	case "BracketRight":
		return 27
	case "Backslash":
		return 43
	case "Semicolon":
		return 39
	case "Quote":
		return 40
	case "Backquote":
		return 41
	case "Comma":
		return 51
	case "Period":
		return 52
	case "Slash":
		return 53
	case "Numpad0":
		return 82
	case "Numpad1":
		return 79
	case "Numpad2":
		return 80
	case "Numpad3":
		return 81
	case "Numpad4":
		return 75
	case "Numpad5":
		return 76
	case "Numpad6":
		return 77
	case "Numpad7":
		return 71
	case "Numpad8":
		return 72
	case "Numpad9":
		return 73
	case "NumpadAdd":
		return 78
	case "NumpadSubtract":
		return 74
	case "NumpadMultiply":
		return 55
	case "NumpadDivide":
		return 98
	case "NumpadDecimal":
		return 83
	}
	return 0
}
