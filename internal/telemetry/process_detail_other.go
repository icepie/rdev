//go:build !linux && !darwin && !windows

package telemetry

import (
	"context"

	"rdev/internal/protocol"
)

func collectProcessConnections(_ context.Context, _ int32) ([]int, []protocol.HostProcessConnection, int) {
	return nil, nil, 0
}

func collectProcessAwakeReasons(_ context.Context, _ int32) []string {
	return nil
}
