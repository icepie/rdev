//go:build linux

package telemetry

import (
	"path/filepath"
	"time"
)

const linuxRAPLRoot = "/sys/class/powercap/intel-rapl:0"

// collectSystemPower samples Intel/AMD RAPL package energy_uj delta (Pulse §3.6).
func (c *Collector) collectSystemPower() float64 {
	energy, ok := readUint64File(filepath.Join(linuxRAPLRoot, "energy_uj"))
	if !ok {
		return 0
	}
	maxRange, _ := readUint64File(filepath.Join(linuxRAPLRoot, "max_energy_range_uj"))
	now := time.Now()

	c.mu.Lock()
	prevEnergy := c.lastRAPLEnergyUJ
	prevAt := c.lastRAPLAt
	c.lastRAPLEnergyUJ = energy
	c.lastRAPLAt = now
	c.mu.Unlock()

	if prevAt.IsZero() {
		return 0
	}
	dt := now.Sub(prevAt).Seconds()
	if dt < 0.05 {
		return 0
	}
	var delta uint64
	if energy >= prevEnergy {
		delta = energy - prevEnergy
	} else if maxRange > prevEnergy {
		delta = (maxRange - prevEnergy) + energy
	} else {
		return 0
	}
	watts := float64(delta) / dt / 1e6
	if watts <= 0 || watts > 2000 {
		return 0
	}
	return twoDecimals(watts)
}
