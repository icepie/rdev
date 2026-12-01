//go:build windows

package telemetry

import "context"

func collectPlatformTemperatures(_ context.Context) map[string]float64 {
	return readWinCachedThermalZones()
}
