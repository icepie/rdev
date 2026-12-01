//go:build !windows

package telemetry

import (
	"context"
	"time"

	"rdev/internal/protocol"

	"github.com/shirou/gopsutil/v4/process"
)

func collectPlatformProcesses(
	_ context.Context,
	_ *Collector,
	_ map[int32]float64,
	_ map[procKey]procSample,
	_ time.Time,
) ([]protocol.HostProcess, map[procKey]procSample, int, bool) {
	return nil, nil, 0, false
}

func enrichSelectedPlatformProcesses(_ context.Context, _ *Collector, _ []protocol.HostProcess) {}

func findDirectChildPIDs(ctx context.Context, pid int32) []int32 {
	allProcs, err := process.ProcessesWithContext(ctx)
	if err != nil {
		return nil
	}
	var out []int32
	for _, cp := range allProcs {
		if ctx.Err() != nil {
			break
		}
		if cp.Pid == pid {
			continue
		}
		if ppid, err := cp.PpidWithContext(ctx); err == nil && ppid == pid {
			out = append(out, cp.Pid)
		}
	}
	return out
}
