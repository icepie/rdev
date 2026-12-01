//go:build !linux && !darwin && !windows

package telemetry

import "rdev/internal/protocol"

func enrichMemoryPlatform(_ *protocol.HostMetrics) {}
