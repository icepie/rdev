//go:build windows

package telemetry

import (
	"unsafe"

	"golang.org/x/sys/windows"
)

type systemPowerStatus struct {
	ACLineStatus        byte
	BatteryFlag         byte
	BatteryLifePercent  byte
	SystemStatusFlag    byte
	BatteryLifeTime     uint32
	BatteryFullLifeTime uint32
}

var (
	kernel32Battery          = windows.NewLazySystemDLL("kernel32.dll")
	procGetSystemPowerStatus = kernel32Battery.NewProc("GetSystemPowerStatus")
)

func collectBattery() (percent float64, state string, ok bool) {
	if err := procGetSystemPowerStatus.Find(); err != nil {
		return 0, "", false
	}
	var st systemPowerStatus
	r1, _, _ := procGetSystemPowerStatus.Call(uintptr(unsafe.Pointer(&st)))
	if r1 == 0 {
		return 0, "", false
	}
	// 128 = no system battery, 255 = unknown.
	if st.BatteryFlag&128 != 0 || st.BatteryLifePercent == 255 {
		return 0, "", false
	}
	pct := float64(st.BatteryLifePercent)
	if pct > 100 {
		pct = 100
	}
	switch {
	case st.BatteryFlag&8 != 0:
		state = "charging"
	case st.ACLineStatus == 1 && st.BatteryLifePercent >= 99:
		state = "full"
	case st.ACLineStatus == 1:
		state = "idle"
	case st.ACLineStatus == 0:
		state = "discharging"
	default:
		state = "unknown"
	}
	return pct, state, true
}
