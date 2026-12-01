//go:build darwin

package telemetry

import (
	"context"
	"fmt"
	"os/exec"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"rdev/internal/protocol"
)

const darwinGPUReadTimeout = 1500 * time.Millisecond

type darwinProcGPUSample struct {
	accumNs uint64
	at      time.Time
}

type gpuCollector struct {
	mu       sync.Mutex
	cached   []protocol.HostGPUMetric
	procPrev map[int32]darwinProcGPUSample
	inFlight atomic.Bool
}

func newGPUCollector() *gpuCollector {
	g := &gpuCollector{
		procPrev: make(map[int32]darwinProcGPUSample),
	}
	g.cached = g.sample()
	return g
}

func (g *gpuCollector) info() []protocol.HostGPUInfo {
	if g == nil {
		return nil
	}
	g.mu.Lock()
	defer g.mu.Unlock()
	if len(g.cached) == 0 {
		g.cached = g.sample()
	}
	if len(g.cached) == 0 {
		return nil
	}
	out := make([]protocol.HostGPUInfo, 0, len(g.cached))
	for _, m := range g.cached {
		out = append(out, protocol.HostGPUInfo{
			ID:         m.ID,
			Name:       m.Name,
			MemTotalMB: m.MemTotalMB,
			Cores:      m.Cores,
		})
	}
	return out
}

func (g *gpuCollector) collect() []protocol.HostGPUMetric {
	if g == nil {
		return nil
	}
	metrics := g.sample()
	if len(metrics) == 0 {
		return nil
	}
	g.mu.Lock()
	g.cached = metrics
	g.mu.Unlock()
	return metrics
}

func (g *gpuCollector) sample() []protocol.HostGPUMetric {
	// Native zero-subprocess IOKit path (Pulse §4.5).
	if api := initDarwinIOKit(); api != nil {
		if metrics := g.sampleIOKit(api); len(metrics) > 0 {
			return metrics
		}
	}
	// Bounded-timeout ioreg fallback when IOKit symbols are unavailable.
	return g.sampleIORegFallback()
}

func (g *gpuCollector) sampleIOKit(api *darwinIOKitAPI) []protocol.HostGPUMetric {
	var out []protocol.HostGPUMetric
	idx := 0
	api.iterateServices("IOAccelerator", func(_ uint32, props uintptr) {
		perf := api.dictSubDict(props, "PerformanceStatistics")
		if perf == 0 {
			return
		}
		usage, hasUsage := api.dictFloat64(perf, "Device Utilization %")
		renderer, hasRenderer := api.dictFloat64(perf, "Renderer Utilization %")
		tiler, hasTiler := api.dictFloat64(perf, "Tiler Utilization %")
		if !hasUsage {
			if hasRenderer || hasTiler {
				usage = max(renderer, tiler)
				hasUsage = true
			} else if v, ok := api.dictFloat64(perf, "GPU Activity(%)"); ok {
				usage = v
				hasUsage = true
			}
		}

		var memUsedBytes float64
		if v, ok := api.dictFloat64(perf, "In use system memory"); ok && v > 0 {
			memUsedBytes = v
		} else if v, ok := api.dictFloat64(perf, "vramUsedBytes"); ok && v > 0 {
			memUsedBytes = v
		} else if v, ok := api.dictFloat64(perf, "Alloc system memory"); ok && v > 0 {
			memUsedBytes = v
		}
		if !hasUsage && memUsedBytes == 0 {
			return
		}

		name, _ := api.dictString(props, "model")
		name = strings.TrimSpace(name)
		if name == "" {
			if n, ok := api.dictString(perf, "model"); ok {
				name = strings.TrimSpace(n)
			}
		}
		if name == "" {
			name = fmt.Sprintf("Apple GPU %d", idx)
		}

		var cores int
		if c, ok := api.dictInt64(props, "gpu-core-count"); ok && c > 0 {
			cores = int(c)
		} else if c, ok := api.dictInt64(perf, "gpu-core-count"); ok && c > 0 {
			cores = int(c)
		}

		var memTotalMB float64
		if v, ok := api.dictFloat64(props, "VRAM,totalMB"); ok && v > 0 {
			memTotalMB = twoDecimals(v)
		} else if v, ok := api.dictFloat64(perf, "Alloc system memory"); ok && v > 0 && memUsedBytes > 0 && v >= memUsedBytes {
			memTotalMB = twoDecimals(v / (1024 * 1024))
		}

		m := protocol.HostGPUMetric{
			ID:         fmt.Sprintf("gpu-%d", idx),
			Name:       name,
			UsagePct:   twoDecimals(clampPercent(usage)),
			Cores:      cores,
			MemTotalMB: memTotalMB,
		}
		if hasRenderer && renderer > 0 {
			m.RendererPct = twoDecimals(clampPercent(renderer))
		}
		if hasTiler && tiler > 0 {
			m.TilerPct = twoDecimals(clampPercent(tiler))
		}
		if memUsedBytes > 0 {
			m.MemUsedMB = twoDecimals(memUsedBytes / (1024 * 1024))
		}
		if temp, ok := api.dictFloat64(perf, "Temperature(C)"); ok && temp > 0 && temp < 200 {
			m.TempC = twoDecimals(temp)
		}
		out = append(out, m)
		idx++
	})
	return out
}

// collectProcessGPU samples per-PID GPU utilization on Apple GPUs via
// IOAccelerator child entries (IOUserClientCreator + accumulatedGPUTime, Pulse §4.5b).
func (g *gpuCollector) collectProcessGPU() map[int32]float64 {
	if g == nil {
		return nil
	}
	api := initDarwinIOKit()
	if api == nil {
		return nil
	}
	now := time.Now()
	totals := make(map[int32]uint64)
	api.iterateServices("IOAccelerator", func(svc uint32, _ uintptr) {
		api.iterateChildren(svc, func(_ uint32, childProps uintptr) {
			creator, ok := api.dictString(childProps, "IOUserClientCreator")
			if !ok {
				return
			}
			pid, ok := parseIOUserClientCreatorPID(creator)
			if !ok || pid <= 0 {
				return
			}
			var accum int64
			if v, ok := api.dictInt64(childProps, "accumulatedGPUTime"); ok && v > 0 {
				accum = v
			} else if stats := api.dictSubDict(childProps, "AppUsage"); stats != 0 {
				if v, ok := api.dictInt64(stats, "accumulatedGPUTime"); ok && v > 0 {
					accum = v
				}
			}
			if accum > 0 {
				totals[pid] += uint64(accum)
			}
		})
	})
	if len(totals) == 0 {
		return nil
	}

	g.mu.Lock()
	defer g.mu.Unlock()
	if g.procPrev == nil {
		g.procPrev = make(map[int32]darwinProcGPUSample)
	}
	out := make(map[int32]float64)
	for pid, accum := range totals {
		if prev, ok := g.procPrev[pid]; ok {
			dtNs := float64(now.Sub(prev.at).Nanoseconds())
			if dtNs > 50_000_000 && accum > prev.accumNs {
				pct := clampPercent(float64(accum-prev.accumNs) / dtNs * 100.0)
				if pct >= 0.05 {
					out[pid] = twoDecimals(pct)
				}
			}
		}
		g.procPrev[pid] = darwinProcGPUSample{accumNs: accum, at: now}
	}
	// Prune exited PIDs.
	for pid := range g.procPrev {
		if _, alive := totals[pid]; !alive {
			delete(g.procPrev, pid)
		}
	}
	if len(out) == 0 {
		return nil
	}
	return out
}

func (g *gpuCollector) sampleIORegFallback() []protocol.HostGPUMetric {
	if !g.inFlight.CompareAndSwap(false, true) {
		return nil
	}
	defer g.inFlight.Store(false)

	ctx, cancel := context.WithTimeout(context.Background(), darwinGPUReadTimeout)
	defer cancel()
	out, err := exec.CommandContext(ctx, "/usr/sbin/ioreg", "-r", "-d", "1", "-w", "0", "-c", "IOAccelerator").Output()
	if err != nil || len(out) == 0 {
		return nil
	}
	return parseIOAcceleratorGPUs(string(out))
}
