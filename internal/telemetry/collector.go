// Package telemetry collects host hardware profiles and live system metrics.
// Collector algorithms and cross-platform heuristics are adapted from
// henrygd/beszel (MIT License; see docs/licenses/beszel.txt).
package telemetry

import (
	"context"
	"math"
	"os"
	"sync"
	"time"

	"rdev/internal/protocol"

	"github.com/shirou/gopsutil/v4/cpu"
	"github.com/shirou/gopsutil/v4/disk"
	"github.com/shirou/gopsutil/v4/host"
	"github.com/shirou/gopsutil/v4/load"
	psnet "github.com/shirou/gopsutil/v4/net"
	"github.com/shirou/gopsutil/v4/process"
)

const (
	DefaultIntervalKey = 15000 // 15s idle summary cadence
	LiveIntervalKey    = 2000  // 2s subscribed live cadence
)

type diskCounterSample struct {
	readBytes  uint64
	writeBytes uint64
	at         time.Time
}

type netCounterSample struct {
	rxBytes uint64
	txBytes uint64
	at      time.Time
}

// Collector maintains per-interval delta baselines so idle summary heartbeats
// and fast live subscriptions never interfere with each other's rate deltas.
type Collector struct {
	mu                  sync.Mutex
	lastCPUTimes        map[int]cpu.TimesStat
	lastPerCoreCPUTimes map[int][]cpu.TimesStat
	lastDiskIO          map[int]map[string]diskCounterSample
	lastNetIO           map[int]map[string]netCounterSample
	selfProc            *process.Process
	gpu                 *gpuCollector
}

// NewCollector initializes delta baselines immediately without blocking.
func NewCollector() *Collector {
	c := &Collector{
		lastCPUTimes:        make(map[int]cpu.TimesStat),
		lastPerCoreCPUTimes: make(map[int][]cpu.TimesStat),
		lastDiskIO:          make(map[int]map[string]diskCounterSample),
		lastNetIO:           make(map[int]map[string]netCounterSample),
		gpu:                 newGPUCollector(),
	}
	if p, err := process.NewProcess(int32(os.Getpid())); err == nil {
		c.selfProc = p
	}
	now := time.Now()
	if times, err := cpu.Times(false); err == nil && len(times) > 0 {
		c.lastCPUTimes[DefaultIntervalKey] = times[0]
	}
	if perCore, err := cpu.Times(true); err == nil && len(perCore) > 0 {
		c.lastPerCoreCPUTimes[DefaultIntervalKey] = perCore
	}
	if ioMap, err := disk.IOCounters(); err == nil && len(ioMap) > 0 {
		snap := make(map[string]diskCounterSample, len(ioMap))
		for k, v := range ioMap {
			snap[k] = diskCounterSample{readBytes: v.ReadBytes, writeBytes: v.WriteBytes, at: now}
		}
		c.lastDiskIO[DefaultIntervalKey] = snap
	}
	if netIO, err := psnet.IOCounters(true); err == nil && len(netIO) > 0 {
		snap := make(map[string]netCounterSample, len(netIO))
		for _, v := range netIO {
			if skipNetworkInterface(v.Name) {
				continue
			}
			snap[v.Name] = netCounterSample{rxBytes: v.BytesRecv, txBytes: v.BytesSent, at: now}
		}
		c.lastNetIO[DefaultIntervalKey] = snap
	}
	return c
}

// Collect gathers a non-blocking HostMetrics sample for the given interval key.
// When detail is false (idle heartbeat), heavy per-core/per-mount/per-NIC
// breakdowns are omitted to keep heartbeat payloads compact.
func (c *Collector) Collect(intervalKey int, detail bool) *protocol.HostMetrics {
	if intervalKey <= 0 {
		intervalKey = DefaultIntervalKey
	}
	now := time.Now()
	m := &protocol.HostMetrics{
		TS: now.UnixMilli(),
	}

	if uptime, err := host.Uptime(); err == nil {
		m.UptimeSec = uptime
	}

	c.collectCPU(intervalKey, detail, m)

	if avg, err := load.Avg(); err == nil && avg != nil {
		m.LoadAvg = [3]float64{twoDecimals(avg.Load1), twoDecimals(avg.Load5), twoDecimals(avg.Load15)}
		m.HasLoadAvg = true
	}

	collectMemory(m)
	c.collectDisk(intervalKey, detail, now, m)
	c.collectNetwork(intervalKey, detail, now, m)

	if temps := collectTemperatures(context.Background()); len(temps) > 0 {
		m.Temperatures = temps
	}
	if pct, state, ok := collectBattery(); ok {
		v := twoDecimals(pct)
		m.BatteryPct = &v
		m.BatteryState = state
	}
	if c.gpu != nil {
		if gpus := c.gpu.collect(); len(gpus) > 0 {
			m.GPUs = gpus
		}
	}
	if c.selfProc != nil {
		if memInfo, err := c.selfProc.MemoryInfo(); err == nil && memInfo != nil {
			m.ClientRSS = memInfo.RSS
		}
	}

	return m
}

func twoDecimals(v float64) float64 {
	if math.IsNaN(v) || math.IsInf(v, 0) {
		return 0
	}
	return math.Round(v*100) / 100
}

func clampPercent(v float64) float64 {
	if math.IsNaN(v) || math.IsInf(v, 0) {
		return 0
	}
	if v < 0 {
		return 0
	}
	if v > 100 {
		return 100
	}
	return v
}

func saturatingSub(a, b uint64) uint64 {
	if a <= b {
		return 0
	}
	return a - b
}
