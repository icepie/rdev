package telemetry

import (
	"runtime"

	"rdev/internal/protocol"

	"github.com/shirou/gopsutil/v4/mem"
)

// hostSwap mirrors Beszel's hostSwap helper: gopsutil's VirtualMemory only
// populates SwapTotal/SwapFree on Linux, so non-Linux platforms fall back to
// SwapMemory.
func hostSwap(v *mem.VirtualMemoryStat) (total, free uint64) {
	if v != nil && v.SwapTotal > 0 {
		return v.SwapTotal, v.SwapFree
	}
	if runtime.GOOS != "linux" {
		if s, err := mem.SwapMemory(); err == nil && s != nil {
			return s.Total, s.Free
		}
	}
	if v == nil {
		return 0, 0
	}
	return v.SwapTotal, v.SwapFree
}

func calculateHostMemoryUsage(v *mem.VirtualMemoryStat) (used, buffCache uint64) {
	if v == nil {
		return 0, 0
	}
	switch runtime.GOOS {
	case "linux":
		// Match Beszel / free(1): Used = Total - Available, BuffCache = Buffers + Cached + SReclaimable.
		if v.Available > 0 && v.Total >= v.Available {
			used = v.Total - v.Available
		} else {
			used = v.Used
		}
		buffCache = v.Buffers + v.Cached + v.Sreclaimable
		if used+buffCache > v.Total {
			buffCache = saturatingSub(v.Total, used)
		}
	case "darwin":
		used = v.Used
		if v.Inactive > 0 {
			buffCache = v.Inactive
		}
	default:
		used = v.Used
		buffCache = v.Cached
	}
	return used, buffCache
}

func collectMemory(out *protocol.HostMetrics) {
	v, err := mem.VirtualMemory()
	if err != nil || v == nil {
		return
	}
	used, buffCache := calculateHostMemoryUsage(v)
	out.MemTotal = v.Total
	out.MemUsed = used
	out.MemBuffCache = buffCache
	if v.Total > 0 {
		out.MemPct = twoDecimals(clampPercent(float64(used) / float64(v.Total) * 100))
	}
	swapTotal, swapFree := hostSwap(v)
	out.SwapTotal = swapTotal
	out.SwapUsed = saturatingSub(swapTotal, swapFree)
	enrichMemoryPlatform(out)
}
