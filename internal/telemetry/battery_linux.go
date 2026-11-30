//go:build linux

package telemetry

import (
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

func collectBattery() (percent float64, state string, ok bool) {
	entries, err := os.ReadDir("/sys/class/power_supply")
	if err != nil {
		return 0, "", false
	}
	var sumPct float64
	var count int
	primaryState := "unknown"
	for _, entry := range entries {
		base := filepath.Join("/sys/class/power_supply", entry.Name())
		typ := strings.TrimSpace(readTextFile(filepath.Join(base, "type")))
		if typ != "Battery" {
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
		if count == 1 {
			switch strings.ToLower(strings.TrimSpace(readTextFile(filepath.Join(base, "status")))) {
			case "charging":
				primaryState = "charging"
			case "discharging":
				primaryState = "discharging"
			case "full":
				primaryState = "full"
			case "not charging":
				primaryState = "idle"
			}
		}
	}
	if count == 0 {
		return 0, "", false
	}
	return sumPct / float64(count), primaryState, true
}
