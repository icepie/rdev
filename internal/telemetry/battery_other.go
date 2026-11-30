//go:build !linux && !windows

package telemetry

func collectBattery() (percent float64, state string, ok bool) {
	return 0, "", false
}
