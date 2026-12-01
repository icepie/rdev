//go:build windows

package telemetry

import (
	"unsafe"

	"rdev/internal/protocol"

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

// collectBattery queries Win32 GetSystemPowerStatus (Pulse §5.6).
func collectBattery() *protocol.HostBattery {
	if err := procGetSystemPowerStatus.Find(); err != nil {
		return nil
	}
	var st systemPowerStatus
	r1, _, _ := procGetSystemPowerStatus.Call(uintptr(unsafe.Pointer(&st)))
	if r1 == 0 {
		return nil
	}
	// 0x80 = NoSystemBattery, 0xff = unknown, >100 = invalid (Pulse §5.6).
	if st.BatteryFlag == 0x80 || st.BatteryFlag == 0xff || st.BatteryFlag&128 != 0 || st.BatteryLifePercent > 100 {
		return nil
	}
	pct := float64(st.BatteryLifePercent)
	onAC := st.ACLineStatus == 1
	charging := st.BatteryFlag&8 != 0
	full := onAC && pct >= 100

	state := "unknown"
	switch {
	case charging:
		state = "charging"
	case full || (onAC && pct >= 99):
		state = "full"
	case onAC:
		state = "idle"
	case st.ACLineStatus == 0:
		state = "discharging"
	}

	var timeToEmptySec int64
	if !onAC && st.BatteryLifeTime != 0xffffffff && st.BatteryLifeTime > 0 {
		timeToEmptySec = int64(st.BatteryLifeTime)
	}

	return &protocol.HostBattery{
		Percent:        twoDecimals(pct),
		State:          state,
		OnAC:           onAC,
		Charging:       charging,
		Full:           full,
		Condition:      "Normal",
		TimeToEmptySec: timeToEmptySec,
	}
}
