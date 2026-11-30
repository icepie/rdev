package telemetry

import (
	"math"
	"runtime"

	"rdev/internal/protocol"

	"github.com/shirou/gopsutil/v4/cpu"
)

func getAllBusy(t cpu.TimesStat) (total float64, busy float64) {
	total = t.User + t.System + t.Idle + t.Nice + t.Iowait + t.Irq +
		t.Softirq + t.Steal + t.Guest + t.GuestNice
	if runtime.GOOS == "linux" {
		// Linux /proc/stat already includes guest time inside user/nice.
		total -= t.Guest + t.GuestNice
	}
	busy = total - t.Idle - t.Iowait
	if busy < 0 {
		busy = 0
	}
	return total, busy
}

func calculateCPUBusy(t1, t2 cpu.TimesStat) float64 {
	t1All, t1Busy := getAllBusy(t1)
	t2All, t2Busy := getAllBusy(t2)
	if t2All <= t1All || t2Busy <= t1Busy {
		return 0
	}
	return clampPercent((t2Busy - t1Busy) / (t2All - t1All) * 100)
}

func (c *Collector) collectCPU(intervalKey int, detail bool, out *protocol.HostMetrics) {
	times, err := cpu.Times(false)
	if err == nil && len(times) > 0 {
		current := times[0]
		c.mu.Lock()
		prev, ok := c.lastCPUTimes[intervalKey]
		if !ok {
			prev, ok = c.lastCPUTimes[DefaultIntervalKey]
		}
		c.lastCPUTimes[intervalKey] = current
		c.mu.Unlock()

		if ok {
			t1All, _ := getAllBusy(prev)
			t2All, _ := getAllBusy(current)
			totalDelta := t2All - t1All
			if totalDelta > 0 {
				out.CPU = twoDecimals(calculateCPUBusy(prev, current))
				if detail {
					out.CPUBreakdown = []float64{
						twoDecimals(clampPercent((current.User - prev.User) / totalDelta * 100)),
						twoDecimals(clampPercent((current.System - prev.System) / totalDelta * 100)),
						twoDecimals(clampPercent((current.Iowait - prev.Iowait) / totalDelta * 100)),
						twoDecimals(clampPercent((current.Steal - prev.Steal) / totalDelta * 100)),
						twoDecimals(clampPercent((current.Idle - prev.Idle) / totalDelta * 100)),
						twoDecimals(clampPercent((current.Irq - prev.Irq) / totalDelta * 100)),
						twoDecimals(clampPercent((current.Softirq - prev.Softirq) / totalDelta * 100)),
						twoDecimals(clampPercent((current.Nice - prev.Nice) / totalDelta * 100)),
					}
				}
			}
		}
	}

	if !detail {
		return
	}

	perCore, err := cpu.Times(true)
	if err != nil || len(perCore) == 0 {
		return
	}
	c.mu.Lock()
	prevCores, ok := c.lastPerCoreCPUTimes[intervalKey]
	if !ok {
		prevCores, ok = c.lastPerCoreCPUTimes[DefaultIntervalKey]
	}
	c.lastPerCoreCPUTimes[intervalKey] = perCore
	c.mu.Unlock()

	if !ok || len(prevCores) == 0 {
		return
	}
	n := min(len(prevCores), len(perCore))
	usage := make([]uint8, n)
	for i := range n {
		usage[i] = uint8(math.Round(calculateCPUBusy(prevCores[i], perCore[i])))
	}
	out.CPUPerCore = usage
}
