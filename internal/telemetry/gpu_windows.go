//go:build windows

package telemetry

import (
	"context"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
	"unsafe"

	"rdev/internal/protocol"
)

const (
	nvmlTemperatureGPUWin = 0
	dxgiVendorNVIDIA      = 0x10DE
	dxgiAdapterFlagSW     = 2
	pdhFmtDouble          = 0x00000200
	pdhStatusMoreData     = 0x800007D2
	winCreateNoWindow     = 0x08000000
)

type winGUID struct {
	Data1 uint32
	Data2 uint16
	Data3 uint16
	Data4 [8]byte
}

var iidIDXGIFactory1Tel = winGUID{
	Data1: 0x770aae78,
	Data2: 0xf26f,
	Data3: 0x4dba,
	Data4: [8]byte{0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87},
}

type dxgiAdapterDesc1 struct {
	Description           [128]uint16
	VendorID              uint32
	DeviceID              uint32
	SubSysID              uint32
	Revision              uint32
	DedicatedVideoMemory  uintptr
	DedicatedSystemMemory uintptr
	SharedSystemMemory    uintptr
	AdapterLuidLow        uint32
	AdapterLuidHigh       int32
	Flags                 uint32
}

type nvmlUtilizationWin struct {
	GPU    uint32
	Memory uint32
}

type nvmlMemoryWin struct {
	Total uint64
	Free  uint64
	Used  uint64
}

type nvmlProcUtilSampleWin struct {
	PID       uint32
	_         uint32
	TimeStamp uint64
	SMUtil    uint32
	MemUtil   uint32
	EncUtil   uint32
	DecUtil   uint32
}

type winNVMLDevice struct {
	id         string
	name       string
	handle     uintptr
	memTotalMB float64
}

type winNVML struct {
	procUtil     *syscall.Proc
	procEncUtil  *syscall.Proc
	procDecUtil  *syscall.Proc
	procProcUtil *syscall.Proc
	procMem      *syscall.Proc
	procTemp     *syscall.Proc
	procPower    *syscall.Proc
	devices      []winNVMLDevice
	lastProcTS   uint64
}

type winDXGIAdapter struct {
	id               string
	luid             string
	name             string
	vendorID         uint32
	dedicatedTotalMB float64
	sharedTotalMB    float64
	memTotalMB       float64
}

// PDH_FMT_COUNTERVALUE_ITEM_W is 24 bytes on both 32-bit and 64-bit Windows
// because MSVC aligns PDH_FMT_COUNTERVALUE (containing double) to 8 bytes.
type pdhFmtCounterValueItemW struct {
	SzName      *uint16
	_           [8 - int(unsafe.Sizeof(uintptr(0)))]byte
	CStatus     uint32
	_           uint32
	DoubleValue float64
}

type winCOMObject struct {
	vtbl *[32]uintptr
}

type winPDH struct {
	query            uintptr
	engineCounter    uintptr
	dedicatedCounter uintptr
	sharedCounter    uintptr
	thermalCounter   uintptr
	procCollect      *syscall.Proc
	procGetArrayW    *syscall.Proc
	primed           bool
}

type gpuCollector struct {
	mu                sync.Mutex
	nvml              *winNVML
	nvidiaSMIPath     string
	nvidiaSMIInFlight atomic.Bool
	adapters          []winDXGIAdapter
	pdh               *winPDH
	lastEngineSamples []pdhCounterSample
	lastThermalZones  map[string]float64
	lastThermalGPU    float64
}

var (
	winSharedPDHMu    sync.RWMutex
	winSharedThermal  map[string]float64
	winSharedPDHQuery *winPDH
)

func newGPUCollector() *gpuCollector {
	nvml := openWinNVML()
	hasNVML := nvml != nil && len(nvml.devices) > 0
	var nvidiaSMIPath string
	if !hasNVML {
		if p, err := exec.LookPath("nvidia-smi"); err == nil && p != "" {
			nvidiaSMIPath = p
		}
	}

	adapters := enumerateWinDXGIAdapters()
	if hasNVML || nvidiaSMIPath != "" {
		filtered := adapters[:0]
		for _, a := range adapters {
			if a.vendorID != dxgiVendorNVIDIA {
				filtered = append(filtered, a)
			}
		}
		adapters = filtered
	}
	pdh := openWinPDH()
	if pdh != nil {
		winSharedPDHMu.Lock()
		winSharedPDHQuery = pdh
		winSharedPDHMu.Unlock()
	}
	return &gpuCollector{
		nvml:          nvml,
		nvidiaSMIPath: nvidiaSMIPath,
		adapters:      adapters,
		pdh:           pdh,
	}
}

func openWinNVML() *winNVML {
	candidates := []string{"nvml.dll"}
	if pf := os.Getenv("ProgramFiles"); pf != "" {
		candidates = append(candidates, filepath.Join(pf, "NVIDIA Corporation", "NVSMI", "nvml.dll"))
	}
	if sysRoot := os.Getenv("SystemRoot"); sysRoot != "" {
		candidates = append(candidates, filepath.Join(sysRoot, "System32", "nvml.dll"))
	}
	var dll *syscall.DLL
	for _, path := range candidates {
		if d, err := syscall.LoadDLL(path); err == nil {
			dll = d
			break
		}
	}
	if dll == nil {
		return nil
	}
	findAny := func(names ...string) *syscall.Proc {
		for _, n := range names {
			if p, err := dll.FindProc(n); err == nil {
				return p
			}
		}
		return nil
	}
	procInit := findAny("nvmlInit_v2", "nvmlInit")
	procCount := findAny("nvmlDeviceGetCount_v2", "nvmlDeviceGetCount")
	procByIdx := findAny("nvmlDeviceGetHandleByIndex_v2", "nvmlDeviceGetHandleByIndex")
	if procInit == nil || procCount == nil || procByIdx == nil {
		return nil
	}
	if r, _, _ := procInit.Call(); uint32(r) != 0 {
		return nil
	}
	var count uint32
	if r, _, _ := procCount.Call(uintptr(unsafe.Pointer(&count))); uint32(r) != 0 || count == 0 {
		return nil
	}
	if count > 16 {
		count = 16
	}
	procName := findAny("nvmlDeviceGetName")
	procUtil := findAny("nvmlDeviceGetUtilizationRates")
	procEncUtil := findAny("nvmlDeviceGetEncoderUtilization")
	procDecUtil := findAny("nvmlDeviceGetDecoderUtilization")
	procProcUtil := findAny("nvmlDeviceGetProcessUtilization")
	procMem := findAny("nvmlDeviceGetMemoryInfo")
	procTemp := findAny("nvmlDeviceGetTemperature")
	procPower := findAny("nvmlDeviceGetPowerUsage")

	devices := make([]winNVMLDevice, 0, count)
	for i := uint32(0); i < count; i++ {
		var h uintptr
		if r, _, _ := procByIdx.Call(uintptr(i), uintptr(unsafe.Pointer(&h))); uint32(r) != 0 || h == 0 {
			continue
		}
		name := fmt.Sprintf("NVIDIA GPU %d", i)
		if procName != nil {
			var buf [96]byte
			if r, _, _ := procName.Call(h, uintptr(unsafe.Pointer(&buf[0])), uintptr(len(buf))); uint32(r) == 0 {
				if parsed := cStringBytesWin(buf[:]); parsed != "" {
					name = parsed
				}
			}
		}
		var totalMB float64
		if procMem != nil {
			var mem nvmlMemoryWin
			if r, _, _ := procMem.Call(h, uintptr(unsafe.Pointer(&mem))); uint32(r) == 0 && mem.Total > 0 {
				totalMB = twoDecimals(float64(mem.Total) / (1024 * 1024))
			}
		}
		devices = append(devices, winNVMLDevice{
			id:         fmt.Sprintf("nvidia-%d", i),
			name:       name,
			handle:     h,
			memTotalMB: totalMB,
		})
	}
	if len(devices) == 0 {
		return nil
	}
	return &winNVML{
		procUtil:     procUtil,
		procEncUtil:  procEncUtil,
		procDecUtil:  procDecUtil,
		procProcUtil: procProcUtil,
		procMem:      procMem,
		procTemp:     procTemp,
		procPower:    procPower,
		devices:      devices,
	}
}

func cStringBytesWin(b []byte) string {
	for i, c := range b {
		if c == 0 {
			return strings.TrimSpace(string(b[:i]))
		}
	}
	return strings.TrimSpace(string(b))
}

func enumerateWinDXGIAdapters() []winDXGIAdapter {
	dll, err := syscall.LoadDLL("dxgi.dll")
	if err != nil {
		return nil
	}
	procCreate, err := dll.FindProc("CreateDXGIFactory1")
	if err != nil {
		return nil
	}
	var factory *winCOMObject
	hr, _, _ := procCreate.Call(uintptr(unsafe.Pointer(&iidIDXGIFactory1Tel)), uintptr(unsafe.Pointer(&factory)))
	if int32(hr) < 0 || factory == nil {
		return nil
	}
	defer winCOMCall(factory, 2) // Release

	var out []winDXGIAdapter
	seenLUID := make(map[string]bool)
	for i := uint32(0); i < 16; i++ {
		var adapter *winCOMObject
		hr := winCOMCall(factory, 12, uintptr(i), uintptr(unsafe.Pointer(&adapter))) // EnumAdapters1
		if int32(hr) < 0 || adapter == nil {
			break
		}
		var desc dxgiAdapterDesc1
		descHR := winCOMCall(adapter, 10, uintptr(unsafe.Pointer(&desc))) // GetDesc1
		winCOMCall(adapter, 2)                                            // Release
		if int32(descHR) < 0 {
			continue
		}
		if desc.Flags&dxgiAdapterFlagSW != 0 {
			continue
		}
		name := strings.TrimSpace(syscall.UTF16ToString(desc.Description[:]))
		if name == "" || strings.Contains(strings.ToLower(name), "microsoft basic render") {
			continue
		}
		luid := fmt.Sprintf("luid_0x%08x_0x%08x", uint32(desc.AdapterLuidHigh), desc.AdapterLuidLow)
		if seenLUID[luid] {
			continue
		}
		seenLUID[luid] = true
		dedMB := twoDecimals(float64(desc.DedicatedVideoMemory) / (1024 * 1024))
		sharedMB := twoDecimals(float64(desc.SharedSystemMemory) / (1024 * 1024))
		totalMB, _ := combineWinGPUMemory(dedMB, sharedMB, 0, 0)
		out = append(out, winDXGIAdapter{
			id:               fmt.Sprintf("gpu-%d", len(out)),
			luid:             luid,
			name:             name,
			vendorID:         desc.VendorID,
			dedicatedTotalMB: dedMB,
			sharedTotalMB:    sharedMB,
			memTotalMB:       totalMB,
		})
	}
	return out
}

func winCOMCall(obj *winCOMObject, methodIndex int, args ...uintptr) uintptr {
	fn := obj.vtbl[methodIndex]
	all := make([]uintptr, 0, len(args)+1)
	all = append(all, uintptr(unsafe.Pointer(obj)))
	all = append(all, args...)
	r, _, _ := syscall.SyscallN(fn, all...)
	return r
}

func openWinPDH() *winPDH {
	dll, err := syscall.LoadDLL("pdh.dll")
	if err != nil {
		return nil
	}
	procOpen, err := dll.FindProc("PdhOpenQueryW")
	if err != nil {
		return nil
	}
	procAdd, err := dll.FindProc("PdhAddEnglishCounterW")
	if err != nil {
		return nil
	}
	procCollect, err := dll.FindProc("PdhCollectQueryData")
	if err != nil {
		return nil
	}
	procGetArray, err := dll.FindProc("PdhGetFormattedCounterArrayW")
	if err != nil {
		return nil
	}

	var query uintptr
	if r, _, _ := procOpen.Call(0, 0, uintptr(unsafe.Pointer(&query))); uint32(r) != 0 || query == 0 {
		return nil
	}

	addCounter := func(path string) uintptr {
		p, err := syscall.UTF16PtrFromString(path)
		if err != nil {
			return 0
		}
		var h uintptr
		if r, _, _ := procAdd.Call(query, uintptr(unsafe.Pointer(p)), 0, uintptr(unsafe.Pointer(&h))); uint32(r) == 0 {
			return h
		}
		return 0
	}

	engineCounter := addCounter(`\GPU Engine(*)\Utilization Percentage`)
	dedicatedCounter := addCounter(`\GPU Adapter Memory(*)\Dedicated Usage`)
	sharedCounter := addCounter(`\GPU Adapter Memory(*)\Shared Usage`)
	thermalCounter := addCounter(`\Thermal Zone Information(*)\High Precision Temperature`)

	if engineCounter == 0 && dedicatedCounter == 0 && sharedCounter == 0 && thermalCounter == 0 {
		if procClose, err := dll.FindProc("PdhCloseQuery"); err == nil {
			_, _, _ = procClose.Call(query)
		}
		return nil
	}

	p := &winPDH{
		query:            query,
		engineCounter:    engineCounter,
		dedicatedCounter: dedicatedCounter,
		sharedCounter:    sharedCounter,
		thermalCounter:   thermalCounter,
		procCollect:      procCollect,
		procGetArrayW:    procGetArray,
	}
	if r, _, _ := p.procCollect.Call(p.query); uint32(r) == 0 {
		p.primed = true
	}
	return p
}

func (p *winPDH) sample() (
	engineSamples []pdhCounterSample,
	usageByLUID map[string]float64,
	dedMBByLUID map[string]float64,
	sharedMBByLUID map[string]float64,
	thermalZones map[string]float64,
	gpuTempC float64,
) {
	if p == nil || p.query == 0 {
		return nil, nil, nil, nil, nil, 0
	}
	if r, _, _ := p.procCollect.Call(p.query); uint32(r) != 0 {
		return nil, nil, nil, nil, nil, 0
	}
	if p.thermalCounter != 0 {
		thermalZones, gpuTempC = parsePDHThermalZones(p.readArray(p.thermalCounter))
	}
	if !p.primed {
		p.primed = true
		return nil, nil, nil, nil, thermalZones, gpuTempC
	}
	if p.engineCounter != 0 {
		engineSamples = p.readArray(p.engineCounter)
		usageByLUID = aggregatePDHGPUEngine(engineSamples)
	}
	if p.dedicatedCounter != 0 {
		dedMBByLUID = aggregatePDHAdapterMemory(p.readArray(p.dedicatedCounter))
	}
	if p.sharedCounter != 0 {
		sharedMBByLUID = aggregatePDHAdapterMemory(p.readArray(p.sharedCounter))
	}
	return engineSamples, usageByLUID, dedMBByLUID, sharedMBByLUID, thermalZones, gpuTempC
}

func (p *winPDH) readArray(counter uintptr) []pdhCounterSample {
	var bufSize, itemCount uint32
	r, _, _ := p.procGetArrayW.Call(
		counter,
		pdhFmtDouble,
		uintptr(unsafe.Pointer(&bufSize)),
		uintptr(unsafe.Pointer(&itemCount)),
		0,
	)
	if uint32(r) != pdhStatusMoreData || bufSize == 0 {
		return nil
	}
	buf := make([]byte, bufSize)
	r, _, _ = p.procGetArrayW.Call(
		counter,
		pdhFmtDouble,
		uintptr(unsafe.Pointer(&bufSize)),
		uintptr(unsafe.Pointer(&itemCount)),
		uintptr(unsafe.Pointer(&buf[0])),
	)
	if uint32(r) != 0 || itemCount == 0 {
		return nil
	}
	itemSize := unsafe.Sizeof(pdhFmtCounterValueItemW{})
	maxItems := uint32(uintptr(len(buf)) / itemSize)
	if itemCount > maxItems {
		itemCount = maxItems
	}
	items := unsafe.Slice((*pdhFmtCounterValueItemW)(unsafe.Pointer(&buf[0])), itemCount)
	out := make([]pdhCounterSample, 0, len(items))
	for _, it := range items {
		if it.CStatus != 0 || it.SzName == nil {
			continue
		}
		name := utf16PtrToString(it.SzName)
		if name == "" {
			continue
		}
		out = append(out, pdhCounterSample{instance: name, value: it.DoubleValue})
	}
	return out
}

func utf16PtrToString(ptr *uint16) string {
	if ptr == nil {
		return ""
	}
	raw := unsafe.Slice(ptr, 512)
	for i, u := range raw {
		if u == 0 {
			return syscall.UTF16ToString(raw[:i])
		}
	}
	return syscall.UTF16ToString(raw)
}

func (g *gpuCollector) sampleNvidiaSMIFallback() []protocol.HostGPUMetric {
	if g == nil || g.nvidiaSMIPath == "" {
		return nil
	}
	if !g.nvidiaSMIInFlight.CompareAndSwap(false, true) {
		return nil
	}
	defer g.nvidiaSMIInFlight.Store(false)

	ctx, cancel := context.WithTimeout(context.Background(), 1500*time.Millisecond)
	defer cancel()
	cmd := exec.CommandContext(
		ctx,
		g.nvidiaSMIPath,
		"--query-gpu=index,name,utilization.gpu,memory.used,memory.total,temperature.gpu,power.draw",
		"--format=csv,noheader,nounits",
	)
	cmd.SysProcAttr = &syscall.SysProcAttr{CreationFlags: winCreateNoWindow}
	out, err := cmd.Output()
	if err != nil || len(out) == 0 {
		return nil
	}
	return parseNvidiaSMICSV(string(out))
}

func (g *gpuCollector) info() []protocol.HostGPUInfo {
	if g == nil {
		return nil
	}
	var out []protocol.HostGPUInfo
	if g.nvml != nil {
		for _, d := range g.nvml.devices {
			out = append(out, protocol.HostGPUInfo{
				ID:         d.id,
				Name:       d.name,
				MemTotalMB: d.memTotalMB,
			})
		}
	} else if g.nvidiaSMIPath != "" {
		for _, m := range g.sampleNvidiaSMIFallback() {
			out = append(out, protocol.HostGPUInfo{
				ID:         m.ID,
				Name:       m.Name,
				MemTotalMB: m.MemTotalMB,
			})
		}
	}
	for _, a := range g.adapters {
		out = append(out, protocol.HostGPUInfo{
			ID:         a.id,
			Name:       a.name,
			MemTotalMB: a.memTotalMB,
		})
	}
	return out
}

func (g *gpuCollector) collect() []protocol.HostGPUMetric {
	if g == nil {
		return nil
	}
	g.mu.Lock()
	defer g.mu.Unlock()

	var out []protocol.HostGPUMetric
	if g.nvml != nil {
		for _, dev := range g.nvml.devices {
			m := protocol.HostGPUMetric{
				ID:         dev.id,
				Name:       dev.name,
				MemTotalMB: dev.memTotalMB,
			}
			if g.nvml.procUtil != nil {
				var util nvmlUtilizationWin
				if r, _, _ := g.nvml.procUtil.Call(dev.handle, uintptr(unsafe.Pointer(&util))); uint32(r) == 0 {
					m.UsagePct = clampPercent(float64(util.GPU))
				}
			}
			if g.nvml.procEncUtil != nil {
				var enc, period uint32
				if r, _, _ := g.nvml.procEncUtil.Call(dev.handle, uintptr(unsafe.Pointer(&enc)), uintptr(unsafe.Pointer(&period))); uint32(r) == 0 && enc > 0 {
					m.EncPct = clampPercent(float64(enc))
				}
			}
			if g.nvml.procDecUtil != nil {
				var dec, period uint32
				if r, _, _ := g.nvml.procDecUtil.Call(dev.handle, uintptr(unsafe.Pointer(&dec)), uintptr(unsafe.Pointer(&period))); uint32(r) == 0 && dec > 0 {
					m.DecPct = clampPercent(float64(dec))
				}
			}
			if g.nvml.procMem != nil {
				var mem nvmlMemoryWin
				if r, _, _ := g.nvml.procMem.Call(dev.handle, uintptr(unsafe.Pointer(&mem))); uint32(r) == 0 {
					if mem.Total > 0 {
						m.MemTotalMB = twoDecimals(float64(mem.Total) / (1024 * 1024))
					}
					m.MemUsedMB = twoDecimals(float64(mem.Used) / (1024 * 1024))
				}
			}
			if g.nvml.procTemp != nil {
				var temp uint32
				if r, _, _ := g.nvml.procTemp.Call(dev.handle, nvmlTemperatureGPUWin, uintptr(unsafe.Pointer(&temp))); uint32(r) == 0 && temp > 0 && temp < 200 {
					m.TempC = float64(temp)
				}
			}
			if g.nvml.procPower != nil {
				var mw uint32
				if r, _, _ := g.nvml.procPower.Call(dev.handle, uintptr(unsafe.Pointer(&mw))); uint32(r) == 0 && mw > 0 {
					m.PowerW = twoDecimals(float64(mw) / 1000.0)
				}
			}
			out = append(out, m)
		}
	} else if g.nvidiaSMIPath != "" {
		out = append(out, g.sampleNvidiaSMIFallback()...)
	}

	if g.pdh != nil {
		engineSamples, usageMap, dedMap, sharedMap, zones, gpuTempC := g.pdh.sample()
		g.lastEngineSamples = engineSamples
		g.lastThermalZones = zones
		g.lastThermalGPU = gpuTempC

		winSharedPDHMu.Lock()
		winSharedThermal = zones
		winSharedPDHMu.Unlock()

		for _, a := range g.adapters {
			totalMB, usedMB := combineWinGPUMemory(a.dedicatedTotalMB, a.sharedTotalMB, dedMap[a.luid], sharedMap[a.luid])
			m := protocol.HostGPUMetric{
				ID:         a.id,
				Name:       a.name,
				MemTotalMB: totalMB,
				MemUsedMB:  usedMB,
			}
			if u, ok := usageMap[a.luid]; ok {
				m.UsagePct = clampPercent(u)
			}
			if gpuTempC > 0 {
				m.TempC = gpuTempC
			}
			out = append(out, m)
		}
	}
	return out
}

func (g *gpuCollector) collectProcessGPU() map[int32]float64 {
	if g == nil {
		return nil
	}
	g.mu.Lock()
	defer g.mu.Unlock()
	out := make(map[int32]float64)

	// 1. NVML per-process utilization.
	if g.nvml != nil && g.nvml.procProcUtil != nil {
		since := g.nvml.lastProcTS
		if since == 0 {
			since = uint64(time.Now().Add(-3 * time.Second).UnixMicro())
		}
		var maxTS uint64
		var samples [64]nvmlProcUtilSampleWin
		for _, dev := range g.nvml.devices {
			count := uint32(len(samples))
			r, _, _ := g.nvml.procProcUtil.Call(
				dev.handle,
				uintptr(unsafe.Pointer(&samples[0])),
				uintptr(unsafe.Pointer(&count)),
				uintptr(since),
			)
			if uint32(r) != 0 || count == 0 {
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
			g.nvml.lastProcTS = maxTS
		}
	}

	// 2. PDH "\GPU Engine(*)\Utilization Percentage" per-PID (works for all GPUs!).
	engineSamples := g.lastEngineSamples
	if len(engineSamples) == 0 && g.pdh != nil {
		engineSamples, _, _, _, _, _ = g.pdh.sample()
	}
	for pid, pct := range aggregatePDHProcessGPU(engineSamples) {
		if pct > out[pid] {
			out[pid] = pct
		}
	}
	if len(out) == 0 {
		return nil
	}
	return out
}

func readWinCachedThermalZones() map[string]float64 {
	winSharedPDHMu.RLock()
	zones := winSharedThermal
	winSharedPDHMu.RUnlock()
	if len(zones) == 0 {
		return nil
	}
	cp := make(map[string]float64, len(zones))
	for k, v := range zones {
		cp[k] = v
	}
	return cp
}
