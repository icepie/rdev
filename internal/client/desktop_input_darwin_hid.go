//go:build darwin

package client

import (
	"image"
	"log"
	"os"
	"strings"
	"sync"
	"syscall"
	"time"
	"unsafe"

	"github.com/ebitengine/purego"
)

const (
	cfNumberSInt32Type = 3
)

type darwinHIDAPI struct {
	available bool

	// CoreFoundation
	cfRelease              func(uintptr)
	cfDataCreate           func(uintptr, uintptr, int) uintptr
	cfStringCreateWithCStr func(uintptr, *byte, uint32) uintptr
	cfNumberCreate         func(uintptr, int, uintptr) uintptr
	cfDictCreateMutable    func(uintptr, int, uintptr, uintptr) uintptr
	cfDictSetValue         func(uintptr, uintptr, uintptr)
	cfUUIDCreateString     func(uintptr, uintptr) uintptr
	cfBooleanTrue          uintptr
	cfTypeDictKeyCBs       uintptr
	cfTypeDictValueCBs     uintptr

	// CoreGraphics / Mach
	cgMainDisplayID            func() uint32
	cgDisplayCreateUUIDFromID  func(uint32) uintptr
	machAbsoluteTime           func() uint64

	// IOKit HID User Device
	hidCreateWithProps   func(uintptr, uintptr) uintptr
	hidCopyService       func(uintptr) uint32
	hidHandleReportTS    func(uintptr, uint64, uintptr, int) int32
	ioRegCreateIterator  func(uint32, *byte, uint32, *uint32) int32
	ioIteratorNext       func(uint32) uint32
	ioObjectConformsTo   func(uint32, *byte) uint32
	ioObjectRelease      func(uint32) int32
}

var (
	darwinHIDOnce sync.Once
	darwinHID     darwinHIDAPI
)

func darwinNativeTouchHIDAllowed() bool {
	if raw := strings.TrimSpace(strings.ToLower(os.Getenv("RDEV_MACOS_NATIVE_TOUCH_HID"))); raw != "" {
		switch raw {
		case "0", "false", "no", "off":
			return false
		case "1", "true", "yes", "on":
			return true
		}
	}
	ver, err := syscall.Sysctl("kern.osproductversion")
	if err != nil {
		return false
	}
	return parseMacOSMajorVersion(ver) >= 27
}

func initDarwinHID() *darwinHIDAPI {
	darwinHIDOnce.Do(func() {
		cf, err := purego.Dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", purego.RTLD_NOW|purego.RTLD_GLOBAL)
		if err != nil {
			return
		}
		iokit, err := purego.Dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", purego.RTLD_NOW|purego.RTLD_GLOBAL)
		if err != nil {
			return
		}
		cg, err := purego.Dlopen("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics", purego.RTLD_NOW|purego.RTLD_GLOBAL)
		if err != nil {
			return
		}
		libSystem, err := purego.Dlopen("/usr/lib/libSystem.B.dylib", purego.RTLD_NOW|purego.RTLD_GLOBAL)
		if err != nil {
			return
		}

		// Verify required IOHIDUserDevice symbols exist before registering.
		if _, err := purego.Dlsym(iokit, "IOHIDUserDeviceCreateWithProperties"); err != nil {
			return
		}
		if _, err := purego.Dlsym(iokit, "IOHIDUserDeviceHandleReportWithTimeStamp"); err != nil {
			return
		}

		boolTrueSym, err := purego.Dlsym(cf, "kCFBooleanTrue")
		if err != nil || boolTrueSym == 0 {
			return
		}
		keyCBs, err := purego.Dlsym(cf, "kCFTypeDictionaryKeyCallBacks")
		if err != nil {
			return
		}
		valCBs, err := purego.Dlsym(cf, "kCFTypeDictionaryValueCallBacks")
		if err != nil {
			return
		}

		darwinHID.cfBooleanTrue = *(*uintptr)(unsafe.Pointer(boolTrueSym))
		darwinHID.cfTypeDictKeyCBs = keyCBs
		darwinHID.cfTypeDictValueCBs = valCBs

		purego.RegisterLibFunc(&darwinHID.cfRelease, cf, "CFRelease")
		purego.RegisterLibFunc(&darwinHID.cfDataCreate, cf, "CFDataCreate")
		purego.RegisterLibFunc(&darwinHID.cfStringCreateWithCStr, cf, "CFStringCreateWithCString")
		purego.RegisterLibFunc(&darwinHID.cfNumberCreate, cf, "CFNumberCreate")
		purego.RegisterLibFunc(&darwinHID.cfDictCreateMutable, cf, "CFDictionaryCreateMutable")
		purego.RegisterLibFunc(&darwinHID.cfDictSetValue, cf, "CFDictionarySetValue")
		purego.RegisterLibFunc(&darwinHID.cfUUIDCreateString, cf, "CFUUIDCreateString")

		purego.RegisterLibFunc(&darwinHID.cgMainDisplayID, cg, "CGMainDisplayID")
		if _, err := purego.Dlsym(cg, "CGDisplayCreateUUIDFromDisplayID"); err == nil {
			purego.RegisterLibFunc(&darwinHID.cgDisplayCreateUUIDFromID, cg, "CGDisplayCreateUUIDFromDisplayID")
		}
		purego.RegisterLibFunc(&darwinHID.machAbsoluteTime, libSystem, "mach_absolute_time")

		purego.RegisterLibFunc(&darwinHID.hidCreateWithProps, iokit, "IOHIDUserDeviceCreateWithProperties")
		purego.RegisterLibFunc(&darwinHID.hidHandleReportTS, iokit, "IOHIDUserDeviceHandleReportWithTimeStamp")
		if _, err := purego.Dlsym(iokit, "IOHIDUserDeviceCopyService"); err == nil {
			purego.RegisterLibFunc(&darwinHID.hidCopyService, iokit, "IOHIDUserDeviceCopyService")
		}
		if _, err := purego.Dlsym(iokit, "IORegistryEntryCreateIterator"); err == nil {
			purego.RegisterLibFunc(&darwinHID.ioRegCreateIterator, iokit, "IORegistryEntryCreateIterator")
		}
		if _, err := purego.Dlsym(iokit, "IOIteratorNext"); err == nil {
			purego.RegisterLibFunc(&darwinHID.ioIteratorNext, iokit, "IOIteratorNext")
		}
		if _, err := purego.Dlsym(iokit, "IOObjectConformsTo"); err == nil {
			purego.RegisterLibFunc(&darwinHID.ioObjectConformsTo, iokit, "IOObjectConformsTo")
		}
		if _, err := purego.Dlsym(iokit, "IOObjectRelease"); err == nil {
			purego.RegisterLibFunc(&darwinHID.ioObjectRelease, iokit, "IOObjectRelease")
		}
		darwinHID.available = true
	})
	if !darwinHID.available {
		return nil
	}
	return &darwinHID
}

type darwinNativeTouchHID struct {
	api                 *darwinHIDAPI
	device              uintptr
	permanentlyDisabled bool
	contacts            macHidTouchContacts
}

func newDarwinNativeTouchHID() *darwinNativeTouchHID {
	if !darwinNativeTouchHIDAllowed() {
		return &darwinNativeTouchHID{permanentlyDisabled: true}
	}
	api := initDarwinHID()
	return &darwinNativeTouchHID{
		api:                 api,
		permanentlyDisabled: api == nil,
	}
}

func (h *darwinNativeTouchHID) Handle(e desktopInputEvent, bounds image.Rectangle) bool {
	if h == nil || h.permanentlyDisabled {
		return false
	}
	if !h.ensureDevice() {
		return false
	}
	report, ok := h.contacts.Update(e, bounds)
	if !ok {
		return true
	}
	return h.submitReport(&report)
}

func (h *darwinNativeTouchHID) Close() {
	if h == nil || h.device == 0 || h.api == nil {
		return
	}
	if report, ok := h.contacts.CancelAll(); ok {
		h.submitReport(&report)
	}
	h.api.cfRelease(h.device)
	h.device = 0
}

func (h *darwinNativeTouchHID) cfString(s string) uintptr {
	buf := append([]byte(s), 0)
	return h.api.cfStringCreateWithCStr(0, &buf[0], cfStringEncodingUTF8)
}

func (h *darwinNativeTouchHID) cfInt32(v int32) uintptr {
	return h.api.cfNumberCreate(0, cfNumberSInt32Type, uintptr(unsafe.Pointer(&v)))
}

func (h *darwinNativeTouchHID) cfInt64(v int64) uintptr {
	return h.api.cfNumberCreate(0, cfNumberSInt64Type, uintptr(unsafe.Pointer(&v)))
}

func (h *darwinNativeTouchHID) ensureDevice() bool {
	if h.device != 0 {
		return true
	}
	if h.api == nil {
		h.permanentlyDisabled = true
		return false
	}
	dict := h.api.cfDictCreateMutable(0, 0, h.api.cfTypeDictKeyCBs, h.api.cfTypeDictValueCBs)
	if dict == 0 {
		h.permanentlyDisabled = true
		return false
	}
	var owned []uintptr
	defer func() {
		for _, ref := range owned {
			if ref != 0 {
				h.api.cfRelease(ref)
			}
		}
		h.api.cfRelease(dict)
	}()

	setOwned := func(key string, val uintptr) {
		k := h.cfString(key)
		owned = append(owned, k, val)
		if k != 0 && val != 0 {
			h.api.cfDictSetValue(dict, k, val)
		}
	}
	setStatic := func(key string, val uintptr) {
		k := h.cfString(key)
		owned = append(owned, k)
		if k != 0 && val != 0 {
			h.api.cfDictSetValue(dict, k, val)
		}
	}

	desc := macHidTouchDescriptor()
	descData := h.api.cfDataCreate(0, uintptr(unsafe.Pointer(&desc[0])), len(desc))
	displayID := h.api.cgMainDisplayID()

	setOwned("Product", h.cfString("RDev Virtual Touch Screen"))
	setOwned("Transport", h.cfString("Virtual"))
	setOwned("VendorID", h.cfInt32(0x1209))
	setOwned("ProductID", h.cfInt32(0x4c53))
	setOwned("ReportDescriptor", descData)
	setOwned("CGDirectDisplayID", h.cfInt64(int64(displayID)))
	setStatic("DisplayIntegrated", h.api.cfBooleanTrue)
	setStatic("DigitizerCollectionDispatch", h.api.cfBooleanTrue)

	if h.api.cgDisplayCreateUUIDFromID != nil {
		if uuid := h.api.cgDisplayCreateUUIDFromID(displayID); uuid != 0 {
			uuidStr := h.api.cfUUIDCreateString(0, uuid)
			h.api.cfRelease(uuid)
			if uuidStr != 0 {
				setOwned("displayUUID", uuidStr)
			}
		}
	}

	dev := h.api.hidCreateWithProps(0, dict)
	if dev == 0 {
		log.Printf("macOS IOHIDUserDeviceCreateWithProperties returned null; falling back to Quartz touch gestures")
		h.permanentlyDisabled = true
		return false
	}

	h.waitForService(dev)
	h.device = dev
	log.Printf("macOS native virtual HID touchscreen initialized on display %d", displayID)
	return true
}

func (h *darwinNativeTouchHID) waitForService(dev uintptr) {
	if h.api.hidCopyService == nil || h.api.ioRegCreateIterator == nil || h.api.ioIteratorNext == nil || h.api.ioObjectConformsTo == nil || h.api.ioObjectRelease == nil {
		time.Sleep(150 * time.Millisecond)
		return
	}
	svc := h.api.hidCopyService(dev)
	if svc == 0 {
		time.Sleep(150 * time.Millisecond)
		return
	}
	defer h.api.ioObjectRelease(svc)

	plane := append([]byte("IOService"), 0)
	className := append([]byte("AppleUserHIDEventService"), 0)
	deadline := time.Now().Add(1500 * time.Millisecond)
	found := false
	for time.Now().Before(deadline) {
		var iter uint32
		if h.api.ioRegCreateIterator(svc, &plane[0], 1, &iter) == 0 && iter != 0 {
			for {
				entry := h.api.ioIteratorNext(iter)
				if entry == 0 {
					break
				}
				matched := h.api.ioObjectConformsTo(entry, &className[0]) != 0
				h.api.ioObjectRelease(entry)
				if matched {
					found = true
					break
				}
			}
			h.api.ioObjectRelease(iter)
		}
		if found {
			break
		}
		time.Sleep(10 * time.Millisecond)
	}
	if found {
		time.Sleep(150 * time.Millisecond)
	}
}

func (h *darwinNativeTouchHID) submitReport(report *[macHidReportSize]byte) bool {
	if h.api == nil || h.device == 0 {
		return false
	}
	ts := h.api.machAbsoluteTime()
	kr := h.api.hidHandleReportTS(h.device, ts, uintptr(unsafe.Pointer(&report[0])), len(report))
	if kr != 0 {
		log.Printf("macOS IOHIDUserDeviceHandleReportWithTimeStamp failed (0x%x); falling back to Quartz touch gestures", uint32(kr))
		h.api.cfRelease(h.device)
		h.device = 0
		h.permanentlyDisabled = true
		return false
	}
	return true
}
