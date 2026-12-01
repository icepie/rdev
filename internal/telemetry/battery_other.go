//go:build !linux && !windows && !darwin

package telemetry

import "rdev/internal/protocol"

func collectBattery() *protocol.HostBattery {
	return nil
}
