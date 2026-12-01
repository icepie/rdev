//go:build linux && (amd64 || arm64)

package telemetry

import (
	"fmt"
	"strings"
	"sync"
	"time"
	"unsafe"

	"rdev/internal/protocol"

	"github.com/ebitengine/purego"
)

const nvmlTemperatureGPU = 0

type nvmlUtilization struct {
	GPU    uint32
	Memory uint32
}

type nvmlMemory struct {
	Total uint64
	Free  uint64
	Used  uint64
}

// nvmlProcessUtilizationSample matches NVML C struct nvmlProcessUtilizationSample_t (32 bytes).
type nvmlProcessUtilizationSample struct {
	PID       uint32
	_         uint32
	TimeStamp uint64
	SMUtil    uint32
	MemUtil   uint32
	EncUtil   uint32
	DecUtil   uint32
}

type nvmlCollector struct {
	mu         sync.Mutex
	ready      bool
	devices    []nvmlDevice
	lastProcTS uint64
}

type nvmlDevice struct {
	id         string
	name       string
	handle     uintptr
	memTotalMB float64
}

var (
	nvmlLoadOnce sync.Once
	nvmlLoaded   bool

	nvmlInitFn           func() int32
	nvmlDeviceCountFn    func(*uint32) int32
	nvmlDeviceByIndexFn  func(uint32, *uintptr) int32
	nvmlDeviceNameFn     func(uintptr, *byte, uint32) int32
	nvmlDeviceUtilFn     func(uintptr, *nvmlUtilization) int32
	nvmlDeviceEncUtilFn  func(uintptr, *uint32, *uint32) int32
	nvmlDeviceDecUtilFn  func(uintptr, *uint32, *uint32) int32
	nvmlDeviceProcUtilFn func(uintptr, *nvmlProcessUtilizationSample, *uint32, uint64) int32
	nvmlDeviceMemFn      func(uintptr, *nvmlMemory) int32
	nvmlDeviceTempFn     func(uintptr, uint32, *uint32) int32
	nvmlDevicePowerFn    func(uintptr, *uint32) int32
)

func loadNVML() bool {
	nvmlLoadOnce.Do(func() {
		defer func() {
			if recover() != nil {
				nvmlLoaded = false
			}
		}()
		var handle uintptr
		var err error
		for _, lib := range []string{"libnvidia-ml.so.1", "libnvidia-ml.so"} {
			handle, err = purego.Dlopen(lib, purego.RTLD_NOW|purego.RTLD_LOCAL)
			if err == nil && handle != 0 {
				break
			}
		}
		if handle == 0 {
			return
		}
		if sym, err := purego.Dlsym(handle, "nvmlInit_v2"); err == nil && sym != 0 {
			purego.RegisterFunc(&nvmlInitFn, sym)
		} else if sym, err := purego.Dlsym(handle, "nvmlInit"); err == nil && sym != 0 {
			purego.RegisterFunc(&nvmlInitFn, sym)
		} else {
			return
		}
		if sym, err := purego.Dlsym(handle, "nvmlDeviceGetCount_v2"); err == nil && sym != 0 {
			purego.RegisterFunc(&nvmlDeviceCountFn, sym)
		} else if sym, err := purego.Dlsym(handle, "nvmlDeviceGetCount"); err == nil && sym != 0 {
			purego.RegisterFunc(&nvmlDeviceCountFn, sym)
		} else {
			return
		}
		if sym, err := purego.Dlsym(handle, "nvmlDeviceGetHandleByIndex_v2"); err == nil && sym != 0 {
			purego.RegisterFunc(&nvmlDeviceByIndexFn, sym)
		} else if sym, err := purego.Dlsym(handle, "nvmlDeviceGetHandleByIndex"); err == nil && sym != 0 {
			purego.RegisterFunc(&nvmlDeviceByIndexFn, sym)
		} else {
			return
		}
		if sym, err := purego.Dlsym(handle, "nvmlDeviceGetName"); err == nil && sym != 0 {
			purego.RegisterFunc(&nvmlDeviceNameFn, sym)
		}
		if sym, err := purego.Dlsym(handle, "nvmlDeviceGetUtilizationRates"); err == nil && sym != 0 {
			purego.RegisterFunc(&nvmlDeviceUtilFn, sym)
		}
		if sym, err := purego.Dlsym(handle, "nvmlDeviceGetEncoderUtilization"); err == nil && sym != 0 {
			purego.RegisterFunc(&nvmlDeviceEncUtilFn, sym)
		}
		if sym, err := purego.Dlsym(handle, "nvmlDeviceGetDecoderUtilization"); err == nil && sym != 0 {
			purego.RegisterFunc(&nvmlDeviceDecUtilFn, sym)
		}
		if sym, err := purego.Dlsym(handle, "nvmlDeviceGetProcessUtilization"); err == nil && sym != 0 {
			purego.RegisterFunc(&nvmlDeviceProcUtilFn, sym)
		}
		if sym, err := purego.Dlsym(handle, "nvmlDeviceGetMemoryInfo"); err == nil && sym != 0 {
			purego.RegisterFunc(&nvmlDeviceMemFn, sym)
		}
		if sym, err := purego.Dlsym(handle, "nvmlDeviceGetTemperature"); err == nil && sym != 0 {
			purego.RegisterFunc(&nvmlDeviceTempFn, sym)
		}
		if sym, err := purego.Dlsym(handle, "nvmlDeviceGetPowerUsage"); err == nil && sym != 0 {
			purego.RegisterFunc(&nvmlDevicePowerFn, sym)
		}
		if nvmlInitFn() != 0 {
			return
		}
		nvmlLoaded = true
	})
	return nvmlLoaded
}

func newNVMLCollector() *nvmlCollector {
	if !loadNVML() {
		return nil
	}
	var count uint32
	if nvmlDeviceCountFn(&count) != 0 || count == 0 {
		return nil
	}
	if count > 16 {
		count = 16
	}
	devices := make([]nvmlDevice, 0, count)
	for i := uint32(0); i < count; i++ {
		var h uintptr
		if nvmlDeviceByIndexFn(i, &h) != 0 || h == 0 {
			continue
		}
		name := fmt.Sprintf("NVIDIA GPU %d", i)
		if nvmlDeviceNameFn != nil {
			var buf [96]byte
			if nvmlDeviceNameFn(h, &buf[0], uint32(len(buf))) == 0 {
				if parsed := cStringBytes(buf[:]); parsed != "" {
					name = parsed
				}
			}
		}
		var totalMB float64
		if nvmlDeviceMemFn != nil {
			var mem nvmlMemory
			if nvmlDeviceMemFn(h, &mem) == 0 && mem.Total > 0 {
				totalMB = twoDecimals(float64(mem.Total) / (1024 * 1024))
			}
		}
		devices = append(devices, nvmlDevice{
			id:         fmt.Sprintf("nvidia-%d", i),
			name:       name,
			handle:     h,
			memTotalMB: totalMB,
		})
	}
	if len(devices) == 0 {
		return nil
	}
	return &nvmlCollector{ready: true, devices: devices}
}

func (n *nvmlCollector) info() []protocol.HostGPUInfo {
	if n == nil || !n.ready {
		return nil
	}
	out := make([]protocol.HostGPUInfo, 0, len(n.devices))
	for _, dev := range n.devices {
		out = append(out, protocol.HostGPUInfo{
			ID:         dev.id,
			Name:       dev.name,
			MemTotalMB: dev.memTotalMB,
		})
	}
	return out
}

func (n *nvmlCollector) collect() []protocol.HostGPUMetric {
	if n == nil || !n.ready {
		return nil
	}
	n.mu.Lock()
	defer n.mu.Unlock()
	out := make([]protocol.HostGPUMetric, 0, len(n.devices))
	for _, dev := range n.devices {
		m := protocol.HostGPUMetric{
			ID:         dev.id,
			Name:       dev.name,
			MemTotalMB: dev.memTotalMB,
		}
		if nvmlDeviceUtilFn != nil {
			var util nvmlUtilization
			if nvmlDeviceUtilFn(dev.handle, &util) == 0 {
				m.UsagePct = clampPercent(float64(util.GPU))
			}
		}
		if nvmlDeviceEncUtilFn != nil {
			var enc, period uint32
			if nvmlDeviceEncUtilFn(dev.handle, &enc, &period) == 0 && enc > 0 {
				m.EncPct = clampPercent(float64(enc))
			}
		}
		if nvmlDeviceDecUtilFn != nil {
			var dec, period uint32
			if nvmlDeviceDecUtilFn(dev.handle, &dec, &period) == 0 && dec > 0 {
				m.DecPct = clampPercent(float64(dec))
			}
		}
		if nvmlDeviceMemFn != nil {
			var mem nvmlMemory
			if nvmlDeviceMemFn(dev.handle, &mem) == 0 {
				if mem.Total > 0 {
					m.MemTotalMB = twoDecimals(float64(mem.Total) / (1024 * 1024))
				}
				m.MemUsedMB = twoDecimals(float64(mem.Used) / (1024 * 1024))
			}
		}
		if nvmlDeviceTempFn != nil {
			var temp uint32
			if nvmlDeviceTempFn(dev.handle, nvmlTemperatureGPU, &temp) == 0 && temp > 0 && temp < 200 {
				m.TempC = float64(temp)
			}
		}
		if nvmlDevicePowerFn != nil {
			var mw uint32
			if nvmlDevicePowerFn(dev.handle, &mw) == 0 && mw > 0 {
				m.PowerW = twoDecimals(float64(mw) / 1000.0)
			}
		}
		out = append(out, m)
	}
	return out
}

func (n *nvmlCollector) collectProcessGPU() map[int32]float64 {
	if n == nil || !n.ready || nvmlDeviceProcUtilFn == nil {
		return nil
	}
	n.mu.Lock()
	defer n.mu.Unlock()
	since := n.lastProcTS
	if since == 0 {
		// Look back 3 seconds on the first call.
		since = uint64(time.Now().Add(-3 * time.Second).UnixMicro())
	}
	var maxTS uint64
	out := make(map[int32]float64)
	var samples [64]nvmlProcessUtilizationSample
	for _, dev := range n.devices {
		count := uint32(len(samples))
		if nvmlDeviceProcUtilFn(dev.handle, &samples[0], &count, since) != 0 || count == 0 {
			continue
		}
		if count > uint32(len(samples)) {
			count = uint32(len(samples))
		}
		for i := uint32(0); i < count; i++ {
			s := samples[i]
			if s.TimeStamp > maxTS {
				maxTS = s.TimeStamp
			}
			if s.PID == 0 {
				continue
			}
			best := max(s.SMUtil, max(s.EncUtil, s.DecUtil))
			if best == 0 {
				continue
			}
			pct := twoDecimals(clampPercent(float64(best)))
			pid := int32(s.PID)
			if pct > out[pid] {
				out[pid] = pct
			}
		}
	}
	if maxTS > 0 {
		n.lastProcTS = maxTS
	}
	if len(out) == 0 {
		return nil
	}
	return out
}

func cStringBytes(b []byte) string {
	for i, c := range b {
		if c == 0 {
			return strings.TrimSpace(string(b[:i]))
		}
	}
	return strings.TrimSpace(string(b))
}

var _ = unsafe.Pointer(nil)
