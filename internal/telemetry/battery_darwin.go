//go:build darwin

package telemetry

import (
	"context"
	"math"
	"os/exec"
	"strings"
	"sync/atomic"
	"time"

	"rdev/internal/protocol"
)

var darwinLastSysPowerBits atomic.Uint64

func firstPositiveInt64(vals ...int64) int64 {
	for _, v := range vals {
		if v > 0 {
			return v
		}
	}
	return 0
}

func collectBatteryAndPowerDarwin() (*protocol.HostBattery, float64) {
	if api := initDarwinIOKit(); api != nil {
		var bat *protocol.HostBattery
		var sysPowerW float64
		api.iterateServices("AppleSmartBattery", func(_ uint32, props uintptr) {
			if bat != nil {
				return
			}
			curCap, hasCur := api.dictFloat64(props, "CurrentCapacity")
			maxCap, hasMax := api.dictFloat64(props, "MaxCapacity")
			if !hasCur || !hasMax || maxCap <= 0 {
				return
			}
			pct := clampPercent(curCap / maxCap * 100.0)
			charging, _ := api.dictBool(props, "IsCharging")
			onAC, _ := api.dictBool(props, "ExternalConnected")
			full, _ := api.dictBool(props, "FullyCharged")

			state := "unknown"
			switch {
			case charging:
				state = "charging"
			case full || (onAC && pct >= 99):
				state = "full"
			case onAC:
				state = "idle"
			default:
				state = "discharging"
			}

			cycles, _ := api.dictInt64(props, "CycleCount")
			designRaw, _ := api.dictInt64(props, "DesignCapacity")
			nomCap, _ := api.dictInt64(props, "NominalChargeCapacity")
			rawMax, _ := api.dictInt64(props, "AppleRawMaxCapacity")
			fullCapRaw, _ := api.dictInt64(props, "FullChargeCapacity")

			designCap := firstPositiveInt64(designRaw, nomCap)
			fullCap := firstPositiveInt64(rawMax, nomCap, fullCapRaw, int64(maxCap))

			var healthPct float64
			condition := "Normal"
			if designCap > 0 && fullCap > 0 {
				healthPct = twoDecimals(math.Min(100.0, float64(fullCap)/float64(designCap)*100.0))
				if healthPct < 80.0 {
					condition = "Service Recommended"
				}
			}

			voltMV, _ := api.dictFloat64(props, "Voltage")
			ampMA, _ := api.dictFloat64(props, "Amperage")
			tempCenti, _ := api.dictFloat64(props, "Temperature")

			voltageV := twoDecimals(voltMV / 1000.0)
			amperageA := twoDecimals(ampMA / 1000.0)
			powerW := twoDecimals(voltageV * amperageA)
			var tempC float64
			if tempCenti > 0 && tempCenti < 20000 {
				tempC = twoDecimals(tempCenti / 100.0)
			}

			var timeToEmptySec, timeToFullSec int64
			if !onAC {
				if mins, ok := api.dictInt64(props, "AvgTimeToEmpty"); ok && mins > 0 && mins < 65535 {
					timeToEmptySec = mins * 60
				}
			}
			if charging {
				if mins, ok := api.dictInt64(props, "AvgTimeToFull"); ok && mins > 0 && mins < 65535 {
					timeToFullSec = mins * 60
				}
			}

			var adapterWatts int
			var adapterName string
			if ad := api.dictSubDict(props, "AdapterDetails"); ad != 0 && onAC {
				if w, ok := api.dictInt64(ad, "Watts"); ok && w > 0 {
					adapterWatts = int(w)
				}
				if n, ok := api.dictString(ad, "Name"); ok {
					adapterName = strings.TrimSpace(n)
				}
			}

			// System power: PowerTelemetryData.SystemLoad ?? SystemPowerIn (mW -> W, Pulse §4.6).
			if pt := api.dictSubDict(props, "PowerTelemetryData"); pt != 0 {
				if v, ok := api.dictInt64(pt, "SystemLoad"); ok && v > 0 {
					sysPowerW = twoDecimals(float64(v) / 1000.0)
				} else if v, ok := api.dictInt64(pt, "SystemPowerIn"); ok && v > 0 {
					sysPowerW = twoDecimals(float64(v) / 1000.0)
				}
			}

			bat = &protocol.HostBattery{
				Percent:        twoDecimals(pct),
				State:          state,
				OnAC:           onAC,
				Charging:       charging,
				Full:           full,
				Cycles:         int(cycles),
				HealthPct:      healthPct,
				Condition:      condition,
				TempC:          tempC,
				VoltageV:       voltageV,
				AmperageA:      amperageA,
				PowerW:         powerW,
				TimeToEmptySec: timeToEmptySec,
				TimeToFullSec:  timeToFullSec,
				AdapterWatts:   adapterWatts,
				AdapterName:    adapterName,
			}
		})
		if bat != nil || sysPowerW > 0 {
			return bat, sysPowerW
		}
	}

	// Bounded-timeout pmset fallback when IOKit symbols are unavailable.
	ctx, cancel := context.WithTimeout(context.Background(), 1500*time.Millisecond)
	defer cancel()
	out, err := exec.CommandContext(ctx, "/usr/bin/pmset", "-g", "batt").Output()
	if err != nil || len(out) == 0 {
		return nil, 0
	}
	pct, state, ok := parsePMSetBattery(string(out))
	if !ok {
		return nil, 0
	}
	return &protocol.HostBattery{
		Percent:  twoDecimals(pct),
		State:    state,
		Charging: state == "charging",
		Full:     state == "full",
		OnAC:     state == "charging" || state == "full" || state == "idle",
	}, 0
}

func collectBattery() *protocol.HostBattery {
	bat, sysPowerW := collectBatteryAndPowerDarwin()
	darwinLastSysPowerBits.Store(math.Float64bits(sysPowerW))
	return bat
}

func (c *Collector) collectSystemPower() float64 {
	return math.Float64frombits(darwinLastSysPowerBits.Load())
}
