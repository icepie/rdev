//go:build darwin

package telemetry

import (
	"sync"
	"unsafe"

	"github.com/ebitengine/purego"
)

const (
	cfStringEncodingUTF8 = 0x08000100
	cfNumberSInt64Type   = 4
	cfNumberFloat64Type  = 6
)

type darwinIOKitAPI struct {
	available bool

	// CoreFoundation
	cfRelease              func(uintptr)
	cfGetTypeID            func(uintptr) uintptr
	cfDictGetTypeID        func() uintptr
	cfStringGetTypeID      func() uintptr
	cfNumberGetTypeID      func() uintptr
	cfBooleanGetTypeID     func() uintptr
	cfDataGetTypeID        func() uintptr
	cfDictGetValue         func(uintptr, uintptr) uintptr
	cfStringCreateWithCStr func(uintptr, *byte, uint32) uintptr
	cfStringGetCString     func(uintptr, *byte, int, uint32) uint8
	cfNumberGetValue       func(uintptr, int, unsafe.Pointer) uint8
	cfBooleanGetValue      func(uintptr) uint8
	cfDataCreate           func(uintptr, *byte, int) uintptr
	cfDataGetLength        func(uintptr) int
	cfDataGetBytePtr       func(uintptr) uintptr
	cfPlistCreateWithData  func(uintptr, uintptr, uintptr, *uintptr, *uintptr) uintptr

	dictTypeID    uintptr
	stringTypeID  uintptr
	numberTypeID  uintptr
	booleanTypeID uintptr
	dataTypeID    uintptr

	// IOKit
	ioServiceMatching        func(*byte) uintptr
	ioServiceGetMatchingSvcs func(uint32, uintptr, *uint32) int32
	ioIteratorNext           func(uint32) uint32
	ioRegEntryCreateCFProps  func(uint32, *uintptr, uintptr, uint32) int32
	ioRegEntryGetChildIter   func(uint32, *byte, *uint32) int32
	ioObjectRelease          func(uint32) int32
}

var (
	darwinIOKitOnce sync.Once
	darwinIOKit     darwinIOKitAPI
)

func initDarwinIOKit() *darwinIOKitAPI {
	darwinIOKitOnce.Do(func() {
		cf, err := purego.Dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", purego.RTLD_NOW|purego.RTLD_GLOBAL)
		if err != nil {
			return
		}
		iokit, err := purego.Dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", purego.RTLD_NOW|purego.RTLD_GLOBAL)
		if err != nil {
			return
		}

		// Verify essential symbols before registering.
		for _, sym := range []string{
			"CFRelease", "CFGetTypeID", "CFDictionaryGetTypeID", "CFStringGetTypeID",
			"CFNumberGetTypeID", "CFBooleanGetTypeID", "CFDictionaryGetValue",
			"CFStringCreateWithCString", "CFStringGetCString", "CFNumberGetValue", "CFBooleanGetValue",
		} {
			if _, err := purego.Dlsym(cf, sym); err != nil {
				return
			}
		}
		for _, sym := range []string{
			"IOServiceMatching", "IOServiceGetMatchingServices", "IOIteratorNext",
			"IORegistryEntryCreateCFProperties", "IOObjectRelease",
		} {
			if _, err := purego.Dlsym(iokit, sym); err != nil {
				return
			}
		}

		purego.RegisterLibFunc(&darwinIOKit.cfRelease, cf, "CFRelease")
		purego.RegisterLibFunc(&darwinIOKit.cfGetTypeID, cf, "CFGetTypeID")
		purego.RegisterLibFunc(&darwinIOKit.cfDictGetTypeID, cf, "CFDictionaryGetTypeID")
		purego.RegisterLibFunc(&darwinIOKit.cfStringGetTypeID, cf, "CFStringGetTypeID")
		purego.RegisterLibFunc(&darwinIOKit.cfNumberGetTypeID, cf, "CFNumberGetTypeID")
		purego.RegisterLibFunc(&darwinIOKit.cfBooleanGetTypeID, cf, "CFBooleanGetTypeID")
		purego.RegisterLibFunc(&darwinIOKit.cfDictGetValue, cf, "CFDictionaryGetValue")
		purego.RegisterLibFunc(&darwinIOKit.cfStringCreateWithCStr, cf, "CFStringCreateWithCString")
		purego.RegisterLibFunc(&darwinIOKit.cfStringGetCString, cf, "CFStringGetCString")
		purego.RegisterLibFunc(&darwinIOKit.cfNumberGetValue, cf, "CFNumberGetValue")
		purego.RegisterLibFunc(&darwinIOKit.cfBooleanGetValue, cf, "CFBooleanGetValue")

		if _, err := purego.Dlsym(cf, "CFDataGetTypeID"); err == nil {
			purego.RegisterLibFunc(&darwinIOKit.cfDataGetTypeID, cf, "CFDataGetTypeID")
			darwinIOKit.dataTypeID = darwinIOKit.cfDataGetTypeID()
		}
		if _, err := purego.Dlsym(cf, "CFDataCreate"); err == nil {
			purego.RegisterLibFunc(&darwinIOKit.cfDataCreate, cf, "CFDataCreate")
		}
		if _, err := purego.Dlsym(cf, "CFDataGetLength"); err == nil {
			purego.RegisterLibFunc(&darwinIOKit.cfDataGetLength, cf, "CFDataGetLength")
		}
		if _, err := purego.Dlsym(cf, "CFDataGetBytePtr"); err == nil {
			purego.RegisterLibFunc(&darwinIOKit.cfDataGetBytePtr, cf, "CFDataGetBytePtr")
		}
		if _, err := purego.Dlsym(cf, "CFPropertyListCreateWithData"); err == nil {
			purego.RegisterLibFunc(&darwinIOKit.cfPlistCreateWithData, cf, "CFPropertyListCreateWithData")
		}

		darwinIOKit.dictTypeID = darwinIOKit.cfDictGetTypeID()
		darwinIOKit.stringTypeID = darwinIOKit.cfStringGetTypeID()
		darwinIOKit.numberTypeID = darwinIOKit.cfNumberGetTypeID()
		darwinIOKit.booleanTypeID = darwinIOKit.cfBooleanGetTypeID()

		purego.RegisterLibFunc(&darwinIOKit.ioServiceMatching, iokit, "IOServiceMatching")
		purego.RegisterLibFunc(&darwinIOKit.ioServiceGetMatchingSvcs, iokit, "IOServiceGetMatchingServices")
		purego.RegisterLibFunc(&darwinIOKit.ioIteratorNext, iokit, "IOIteratorNext")
		purego.RegisterLibFunc(&darwinIOKit.ioRegEntryCreateCFProps, iokit, "IORegistryEntryCreateCFProperties")
		purego.RegisterLibFunc(&darwinIOKit.ioObjectRelease, iokit, "IOObjectRelease")
		if _, err := purego.Dlsym(iokit, "IORegistryEntryGetChildIterator"); err == nil {
			purego.RegisterLibFunc(&darwinIOKit.ioRegEntryGetChildIter, iokit, "IORegistryEntryGetChildIterator")
		}

		darwinIOKit.available = true
	})
	if !darwinIOKit.available {
		return nil
	}
	return &darwinIOKit
}

func cStringPtr(s string) *byte {
	b := make([]byte, len(s)+1)
	copy(b, s)
	return &b[0]
}

func (a *darwinIOKitAPI) iterateServices(className string, fn func(svc uint32, props uintptr)) bool {
	if a == nil || !a.available {
		return false
	}
	matching := a.ioServiceMatching(cStringPtr(className))
	if matching == 0 {
		return false
	}
	var iter uint32
	// IOServiceGetMatchingServices consumes one reference on matching.
	if a.ioServiceGetMatchingSvcs(0, matching, &iter) != 0 || iter == 0 {
		return false
	}
	defer a.ioObjectRelease(iter)

	for {
		svc := a.ioIteratorNext(iter)
		if svc == 0 {
			break
		}
		var props uintptr
		if a.ioRegEntryCreateCFProps(svc, &props, 0, 0) == 0 && props != 0 {
			fn(svc, props)
			a.cfRelease(props)
		}
		a.ioObjectRelease(svc)
	}
	return true
}

func (a *darwinIOKitAPI) iterateChildren(parent uint32, fn func(child uint32, props uintptr)) {
	if a == nil || a.ioRegEntryGetChildIter == nil || parent == 0 {
		return
	}
	var iter uint32
	if a.ioRegEntryGetChildIter(parent, cStringPtr("IOService"), &iter) != 0 || iter == 0 {
		return
	}
	defer a.ioObjectRelease(iter)

	for {
		child := a.ioIteratorNext(iter)
		if child == 0 {
			break
		}
		var props uintptr
		if a.ioRegEntryCreateCFProps(child, &props, 0, 0) == 0 && props != 0 {
			fn(child, props)
			a.cfRelease(props)
		}
		a.ioObjectRelease(child)
	}
}

func (a *darwinIOKitAPI) dictValue(dict uintptr, key string) uintptr {
	if dict == 0 || a.cfGetTypeID(dict) != a.dictTypeID {
		return 0
	}
	cfKey := a.cfStringCreateWithCStr(0, cStringPtr(key), cfStringEncodingUTF8)
	if cfKey == 0 {
		return 0
	}
	defer a.cfRelease(cfKey)
	return a.cfDictGetValue(dict, cfKey)
}

func (a *darwinIOKitAPI) dictSubDict(dict uintptr, key string) uintptr {
	v := a.dictValue(dict, key)
	if v == 0 || a.cfGetTypeID(v) != a.dictTypeID {
		return 0
	}
	return v
}

func (a *darwinIOKitAPI) dictString(dict uintptr, key string) (string, bool) {
	v := a.dictValue(dict, key)
	if v == 0 || a.cfGetTypeID(v) != a.stringTypeID {
		return "", false
	}
	var buf [512]byte
	if a.cfStringGetCString(v, &buf[0], len(buf), cfStringEncodingUTF8) == 0 {
		return "", false
	}
	for i, b := range buf {
		if b == 0 {
			return string(buf[:i]), true
		}
	}
	return string(buf[:]), true
}

func (a *darwinIOKitAPI) dictInt64(dict uintptr, key string) (int64, bool) {
	v := a.dictValue(dict, key)
	if v == 0 {
		return 0, false
	}
	tid := a.cfGetTypeID(v)
	if tid == a.numberTypeID {
		var out int64
		if a.cfNumberGetValue(v, cfNumberSInt64Type, unsafe.Pointer(&out)) != 0 {
			return out, true
		}
		var outF float64
		if a.cfNumberGetValue(v, cfNumberFloat64Type, unsafe.Pointer(&outF)) != 0 {
			return int64(outF), true
		}
		return 0, false
	}
	return 0, false
}

func (a *darwinIOKitAPI) dictFloat64(dict uintptr, key string) (float64, bool) {
	v := a.dictValue(dict, key)
	if v == 0 || a.cfGetTypeID(v) != a.numberTypeID {
		return 0, false
	}
	var out float64
	if a.cfNumberGetValue(v, cfNumberFloat64Type, unsafe.Pointer(&out)) != 0 {
		return out, true
	}
	var outI int64
	if a.cfNumberGetValue(v, cfNumberSInt64Type, unsafe.Pointer(&outI)) != 0 {
		return float64(outI), true
	}
	return 0, false
}

func (a *darwinIOKitAPI) dictBool(dict uintptr, key string) (bool, bool) {
	v := a.dictValue(dict, key)
	if v == 0 {
		return false, false
	}
	tid := a.cfGetTypeID(v)
	if tid == a.booleanTypeID {
		return a.cfBooleanGetValue(v) != 0, true
	}
	if tid == a.numberTypeID {
		if n, ok := a.dictInt64(dict, key); ok {
			return n != 0, true
		}
	}
	return false, false
}
