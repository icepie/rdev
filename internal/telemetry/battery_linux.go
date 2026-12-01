//go:build linux

package telemetry

import (
	"math"
	"os"
	"path/filepath"
	"strconv"
	"strings"

	"rdev/internal/protocol"
)

func linuxMainsOnline() bool {
	entries, err := os.ReadDir("/sys/class/power_supply")
	if err != nil {
		return false
	}
	for _, e := range entries {
		base := filepath.Join("/sys/class/power_supply", e.Name())
		if strings.EqualFold(strings.TrimSpace(readTextFile(filepath.Join(base, "type"))), "Mains") {
			if strings.TrimSpace(readTextFile(filepath.Join(base, "online"))) == "1" {
				return true
			}
		}
	}
	return false
}

// collectBattery reads /sys/class/power_supply/BAT* with Pulse §3.6 formulas
// (percent, state, onAC, cycles, voltage, capacity/health, signed power, ETA).
func collectBattery() *protocol.HostBattery {
	entries, err := os.ReadDir("/sys/class/power_supply")
	if err != nil {
		return nil
	}
	onAC := linuxMainsOnline()
	var sumPct float64
	var count int
	var primary *protocol.HostBattery

	for _, entry := range entries {
		base := filepath.Join("/sys/class/power_supply", entry.Name())
		if strings.TrimSpace(readTextFile(filepath.Join(base, "type"))) != "Battery" {
			continue
		}
		if strings.TrimSpace(readTextFile(filepath.Join(base, "scope"))) == "Device" {
			continue
		}
		capStr := strings.TrimSpace(readTextFile(filepath.Join(base, "capacity")))
		if capStr == "" {
			continue
		}
		v, err := strconv.Atoi(capStr)
		if err != nil {
			continue
		}
		if v < 0 {
			v = 0
		} else if v > 100 {
			v = 100
		}
		sumPct += float64(v)
		count++
		if primary != nil {
			continue
		}

		statusRaw := strings.TrimSpace(readTextFile(filepath.Join(base, "status")))
		statusLower := strings.ToLower(statusRaw)
		state := "unknown"
		charging := false
		full := false
		switch statusLower {
		case "charging":
			state = "charging"
			charging = true
		case "discharging":
			state = "discharging"
		case "full":
			state = "full"
			full = true
		case "not charging":
			state = "idle"
		}

		cycles, _ := readUint64File(filepath.Join(base, "cycle_count"))
		voltMicro, _ := readUint64File(filepath.Join(base, "voltage_now"))
		voltageV := float64(voltMicro) / 1e6

		var fullCapMAh, designCapMAh, curCapMAh float64
		energyFull, _ := readUint64File(filepath.Join(base, "energy_full"))
		if energyFull > 0 && voltageV > 0 {
			energyDesign, _ := readUint64File(filepath.Join(base, "energy_full_design"))
			energyNow, _ := readUint64File(filepath.Join(base, "energy_now"))
			fullCapMAh = float64(energyFull) / voltageV / 1000.0
			designCapMAh = float64(energyDesign) / voltageV / 1000.0
			curCapMAh = float64(energyNow) / voltageV / 1000.0
		} else {
			chargeFull, _ := readUint64File(filepath.Join(base, "charge_full"))
			chargeDesign, _ := readUint64File(filepath.Join(base, "charge_full_design"))
			chargeNow, _ := readUint64File(filepath.Join(base, "charge_now"))
			fullCapMAh = float64(chargeFull) / 1000.0
			designCapMAh = float64(chargeDesign) / 1000.0
			curCapMAh = float64(chargeNow) / 1000.0
		}

		var healthPct float64
		condition := "Normal"
		if designCapMAh > 0 && fullCapMAh > 0 {
			healthPct = twoDecimals(math.Min(100.0, fullCapMAh/designCapMAh*100.0))
			if healthPct < 80.0 {
				condition = "Service Recommended"
			}
		}

		var powerW float64
		if pMicro, ok := readUint64File(filepath.Join(base, "power_now")); ok && pMicro > 0 {
			powerW = float64(pMicro) / 1e6
		} else if curMicro, ok := readUint64File(filepath.Join(base, "current_now")); ok && curMicro > 0 && voltageV > 0 {
			powerW = (float64(curMicro) / 1e6) * voltageV
		}
		if powerW > 0 && !charging {
			powerW = -powerW
		}

		var timeToEmptySec int64
		if powerW < 0 && curCapMAh > 0 && voltageV > 0 {
			hours := (curCapMAh / 1000.0) * voltageV / (-powerW)
			if hours > 0 && hours < 240 {
				timeToEmptySec = int64(math.Round(hours * 3600.0))
			}
		}

		primary = &protocol.HostBattery{
			Percent:        float64(v),
			State:          state,
			OnAC:           onAC || charging || full,
			Charging:       charging,
			Full:           full,
			Cycles:         int(cycles),
			HealthPct:      healthPct,
			Condition:      condition,
			VoltageV:       twoDecimals(voltageV),
			PowerW:         twoDecimals(powerW),
			TimeToEmptySec: timeToEmptySec,
		}
	}

	if count == 0 || primary == nil {
		return nil
	}
	primary.Percent = twoDecimals(sumPct / float64(count))
	return primary
}
