//go:build windows

package telemetry

import (
	"sync/atomic"
	"unsafe"

	"rdev/internal/protocol"

	"golang.org/x/sys/windows"
)

type winMemoryStatusEx struct {
	Length               uint32
	MemoryLoad           uint32
	TotalPhys            uint64
	AvailPhys            uint64
	TotalPageFile        uint64
	AvailPageFile        uint64
	TotalVirtual         uint64
	AvailVirtual         uint64
	AvailExtendedVirtual uint64
}

type winPerformanceInformation struct {
	Cb                uint32
	CommitTotal       uintptr
	CommitLimit       uintptr
	CommitPeak        uintptr
	PhysicalTotal     uintptr
	PhysicalAvailable uintptr
	SystemCache       uintptr
	KernelTotal       uintptr
	KernelPaged       uintptr
	KernelNonpaged    uintptr
	PageSize          uintptr
	HandleCount       uint32
	ProcessCount      uint32
	ThreadCount       uint32
}

var (
	kernel32Mem            = windows.NewLazySystemDLL("kernel32.dll")
	psapiMem               = windows.NewLazySystemDLL("psapi.dll")
	procGlobalMemoryStatus = kernel32Mem.NewProc("GlobalMemoryStatusEx")
	procGetPerfInfoK32     = kernel32Mem.NewProc("K32GetPerformanceInfo")
	procGetPerfInfoPsapi   = psapiMem.NewProc("GetPerformanceInfo")
	winMemCompressionBytes atomic.Uint64
)

func setWinMemoryCompressionBytes(b uint64) {
	winMemCompressionBytes.Store(b)
}

// enrichMemoryPlatform fills Windows Cached (SystemCache), Wired (KernelNonpaged),
// Compressed ("Memory Compression" working set), and Memory Pressure (Pulse §5.2).
func enrichMemoryPlatform(out *protocol.HostMetrics) {
	if out == nil {
		return
	}
	if err := procGlobalMemoryStatus.Find(); err == nil {
		var st winMemoryStatusEx
		st.Length = uint32(unsafe.Sizeof(st))
		if r1, _, _ := procGlobalMemoryStatus.Call(uintptr(unsafe.Pointer(&st))); r1 != 0 {
			load := clampPercent(float64(st.MemoryLoad))
			out.MemPressure = twoDecimals(load)
			switch {
			case load >= 95.0:
				out.MemPressureLevel = 2
			case load >= 85.0:
				out.MemPressureLevel = 1
			default:
				out.MemPressureLevel = 0
			}
		}
	}

	var perf winPerformanceInformation
	perf.Cb = uint32(unsafe.Sizeof(perf))
	var ok bool
	if err := procGetPerfInfoK32.Find(); err == nil {
		if r1, _, _ := procGetPerfInfoK32.Call(uintptr(unsafe.Pointer(&perf)), uintptr(perf.Cb)); r1 != 0 {
			ok = true
		}
	}
	if !ok {
		if err := procGetPerfInfoPsapi.Find(); err == nil {
			if r1, _, _ := procGetPerfInfoPsapi.Call(uintptr(unsafe.Pointer(&perf)), uintptr(perf.Cb)); r1 != 0 {
				ok = true
			}
		}
	}
	if ok && perf.PageSize > 0 {
		ps := uint64(perf.PageSize)
		cached := uint64(perf.SystemCache) * ps
		if out.MemTotal > 0 && cached > out.MemTotal {
			cached = out.MemTotal
		}
		out.MemBuffCache = cached

		wired := uint64(perf.KernelNonpaged) * ps
		if out.MemUsed > 0 && wired > out.MemUsed {
			wired = out.MemUsed
		}
		out.MemWired = wired

		if out.SwapTotal == 0 && out.MemTotal > 0 {
			commitLimit := uint64(perf.CommitLimit) * ps
			commitTotal := uint64(perf.CommitTotal) * ps
			if commitLimit > out.MemTotal {
				out.SwapTotal = commitLimit - out.MemTotal
				if commitTotal > out.MemTotal {
					out.SwapUsed = min(commitTotal-out.MemTotal, out.SwapTotal)
				}
			}
		}
	}

	if comp := winMemCompressionBytes.Load(); comp > 0 && out.MemUsed > out.MemWired {
		out.MemCompressed = min(comp, out.MemUsed-out.MemWired)
	}
}
