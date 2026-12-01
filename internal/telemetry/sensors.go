package telemetry

import (
	"context"
	"strings"
	"sync/atomic"
	"time"

	"github.com/shirou/gopsutil/v4/sensors"
)

const sensorReadTimeout = 1500 * time.Millisecond

var sensorInFlight atomic.Bool

// collectTemperatures mirrors Beszel's timeout + panic-safe temperature read
// (guards against gopsutil sensor panics on malformed hwmon/ACPI nodes).
func collectTemperatures(parent context.Context) map[string]float64 {
	if !sensorInFlight.CompareAndSwap(false, true) {
		return nil
	}
	ctx, cancel := context.WithTimeout(parent, sensorReadTimeout)
	defer cancel()

	ch := make(chan []sensors.TemperatureStat, 1)
	go func() {
		defer sensorInFlight.Store(false)
		defer func() { _ = recover() }()
		stats, err := sensors.TemperaturesWithContext(ctx)
		if err != nil && len(stats) == 0 {
			ch <- nil
			return
		}
		ch <- stats
	}()

	select {
	case stats := <-ch:
		out := make(map[string]float64, len(stats))
		for _, st := range stats {
			if st.Temperature <= 0 || st.Temperature >= 200 {
				continue
			}
			key := strings.TrimSpace(st.SensorKey)
			if key == "" {
				continue
			}
			// Keep highest reading if duplicate label appears.
			val := twoDecimals(st.Temperature)
			if prev, ok := out[key]; !ok || val > prev {
				out[key] = val
			}
		}
		for k, v := range collectPlatformTemperatures(parent) {
			if v <= 0 || v >= 200 {
				continue
			}
			if prev, ok := out[k]; !ok || v > prev {
				out[k] = v
			}
		}
		if len(out) == 0 {
			return nil
		}
		return out
	case <-ctx.Done():
		if extra := collectPlatformTemperatures(parent); len(extra) > 0 {
			return extra
		}
		return nil
	}
}
