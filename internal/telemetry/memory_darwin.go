//go:build darwin

package telemetry

import (
	"sync"
	"unsafe"

	"rdev/internal/protocol"

	"github.com/ebitengine/purego"
	"golang.org/x/sys/unix"
)

const (
	darwinHostVMInfo64      = 4
	darwinHostVMInfo64Count = 38
)

// vmStatistics64 matches macOS <mach/vm_statistics.h> vm_statistics64_data_t (152 bytes).
type vmStatistics64 struct {
	FreeCount               uint32
	ActiveCount             uint32
	InactiveCount           uint32
	WireCount               uint32
	ZeroFillCount           uint64
	Reactivations           uint64
	Pageins                 uint64
	Pageouts                uint64
	Faults                  uint64
	CowFaults               uint64
	Lookups                 uint64
	Hits                    uint64
	Purges                  uint64
	PurgeableCount          uint32
	SpeculativeCount        uint32
	Decompressions          uint64
	Compressions            uint64
	Swapins                 uint64
	Swapouts                uint64
	CompressorPageCount     uint32
	ThrottledCount          uint32
	ExternalPageCount       uint32
	InternalPageCount       uint32
	TotalUncompressedInComp uint64
}

var (
	darwinMachOnce         sync.Once
	darwinMachHostSelf     func() uint32
	darwinHostStatistics64 func(uint32, int32, unsafe.Pointer, *uint32) int32
)

func initDarwinMach() bool {
	darwinMachOnce.Do(func() {
		lib, err := purego.Dlopen("/usr/lib/libSystem.B.dylib", purego.RTLD_NOW|purego.RTLD_GLOBAL)
		if err != nil {
			return
		}
		if _, err := purego.Dlsym(lib, "mach_host_self"); err != nil {
			return
		}
		if _, err := purego.Dlsym(lib, "host_statistics64"); err != nil {
			return
		}
		purego.RegisterLibFunc(&darwinMachHostSelf, lib, "mach_host_self")
		purego.RegisterLibFunc(&darwinHostStatistics64, lib, "host_statistics64")
	})
	return darwinMachHostSelf != nil && darwinHostStatistics64 != nil
}

// enrichMemoryPlatform fills macOS Wired/Compressed/Cached/Used and memory pressure
// via host_statistics64(HOST_VM_INFO64) + sysctl kern.memorystatus_* (Pulse §4.2).
func enrichMemoryPlatform(out *protocol.HostMetrics) {
	if out == nil {
		return
	}
	if initDarwinMach() {
		pageSize := uint64(unix.Getpagesize())
		if ps, err := unix.SysctlUint32("hw.pagesize"); err == nil && ps > 0 {
			pageSize = uint64(ps)
		}
		var vm vmStatistics64
		count := uint32(darwinHostVMInfo64Count)
		if darwinHostStatistics64(darwinMachHostSelf(), darwinHostVMInfo64, unsafe.Pointer(&vm), &count) == 0 && pageSize > 0 {
			internal := uint64(vm.InternalPageCount)
			purgeable := uint64(vm.PurgeableCount)
			app := saturatingSub(internal, min(purgeable, internal)) * pageSize
			wired := uint64(vm.WireCount) * pageSize
			compressed := uint64(vm.CompressorPageCount) * pageSize
			cached := (uint64(vm.ExternalPageCount) + purgeable) * pageSize

			out.MemWired = wired
			out.MemCompressed = compressed
			out.MemBuffCache = cached
			if out.MemTotal > 0 {
				used := min(app+wired+compressed, out.MemTotal)
				out.MemUsed = used
				out.MemPct = twoDecimals(clampPercent(float64(used) / float64(out.MemTotal) * 100.0))
			}
		}
	}

	if level, err := unix.SysctlUint32("kern.memorystatus_level"); err == nil && level <= 100 {
		out.MemPressure = twoDecimals(clampPercent(100.0 - float64(level)))
	}
	if rawLevel, err := unix.SysctlUint32("kern.memorystatus_vm_pressure_level"); err == nil {
		switch {
		case rawLevel >= 4:
			out.MemPressureLevel = 2
		case rawLevel >= 2:
			out.MemPressureLevel = 1
		default:
			out.MemPressureLevel = 0
		}
	}
}
