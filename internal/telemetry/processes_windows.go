//go:build windows

package telemetry

import (
	"context"
	"errors"
	"sync"
	"time"
	"unsafe"

	"rdev/internal/protocol"

	"github.com/shirou/gopsutil/v4/mem"
	"golang.org/x/sys/windows"
)

const (
	winFiletimeEpochDiff = int64(116444736000000000) // 100ns intervals between 1601-01-01 and 1970-01-01
	winMaxProcBufBytes   = 32 * 1024 * 1024
)

var (
	winSIDCacheMu sync.RWMutex
	winSIDCache   = make(map[string]string)
)

type winRawProc struct {
	pid        int32
	ppid       int32
	name       string
	threads    int
	startTime  int64
	cpuTimeSec float64
	rss        uint64
	diskRead   uint64
	diskWrite  uint64
}

func queryWindowsSystemProcesses() ([]winRawProc, error) {
	bufSize := uint32(512 * 1024)
	var buf []byte
	for {
		buf = make([]byte, bufSize)
		var retLen uint32
		err := windows.NtQuerySystemInformation(
			windows.SystemProcessInformation,
			unsafe.Pointer(&buf[0]),
			bufSize,
			&retLen,
		)
		if err == nil {
			break
		}
		if !errors.Is(err, windows.STATUS_INFO_LENGTH_MISMATCH) {
			return nil, err
		}
		nextSize := bufSize * 2
		if retLen > nextSize {
			nextSize = retLen + 64*1024
		}
		if nextSize > winMaxProcBufBytes {
			return nil, err
		}
		bufSize = nextSize
	}

	minSize := uintptr(unsafe.Sizeof(windows.SYSTEM_PROCESS_INFORMATION{}))
	out := make([]winRawProc, 0, 256)
	offset := uintptr(0)
	for offset+minSize <= uintptr(len(buf)) {
		spi := (*windows.SYSTEM_PROCESS_INFORMATION)(unsafe.Pointer(&buf[offset]))
		pid := int32(spi.UniqueProcessID)
		if pid > 0 {
			name := spi.ImageName.String()
			if name == "" && pid == 4 {
				name = "System"
			}
			var startTime int64
			if spi.CreateTime > winFiletimeEpochDiff {
				startTime = (spi.CreateTime - winFiletimeEpochDiff) / 10_000_000
			}
			cpuTimeSec := float64(spi.UserTime+spi.KernelTime) / 1e7
			var readBytes, writeBytes uint64
			if spi.ReadTransferCount > 0 {
				readBytes = uint64(spi.ReadTransferCount)
			}
			if spi.WriteTransferCount > 0 {
				writeBytes = uint64(spi.WriteTransferCount)
			}
			out = append(out, winRawProc{
				pid:        pid,
				ppid:       int32(spi.InheritedFromUniqueProcessID),
				name:       name,
				threads:    int(spi.NumberOfThreads),
				startTime:  startTime,
				cpuTimeSec: cpuTimeSec,
				rss:        uint64(spi.WorkingSetSize),
				diskRead:   readBytes,
				diskWrite:  writeBytes,
			})
		}
		if spi.NextEntryOffset == 0 {
			break
		}
		nextOffset := offset + uintptr(spi.NextEntryOffset)
		if nextOffset <= offset || nextOffset >= uintptr(len(buf)) {
			break
		}
		offset = nextOffset
	}
	return out, nil
}

func collectPlatformProcesses(
	_ context.Context,
	c *Collector,
	gpuByPID map[int32]float64,
	prevSamples map[procKey]procSample,
	now time.Time,
) ([]protocol.HostProcess, map[procKey]procSample, int, bool) {
	raw, err := queryWindowsSystemProcesses()
	if err != nil || len(raw) == 0 {
		return nil, nil, 0, false
	}

	var totalMem uint64
	if vm, err := mem.VirtualMemory(); err == nil && vm != nil {
		totalMem = vm.Total
	}

	cachedMeta := c.snapshotProcMeta()
	nextSamples := make(map[procKey]procSample, len(raw))
	all := make([]protocol.HostProcess, 0, len(raw))

	for _, r := range raw {
		if r.name == "" {
			continue
		}
		recordProcessMemoryHint(r.name, r.rss)
		key := procKey{pid: r.pid, startTime: r.startTime}

		var cpuPct float64
		var diskReadBps, diskWriteBps uint64
		sample := procSample{
			cpuTimeSec: r.cpuTimeSec,
			diskRead:   r.diskRead,
			diskWrite:  r.diskWrite,
			at:         now,
		}
		nextSamples[key] = sample
		if prev, ok := prevSamples[key]; ok {
			dt := now.Sub(prev.at).Seconds()
			if dt >= 0.25 && dt <= 120 {
				if r.cpuTimeSec > prev.cpuTimeSec {
					cpuPct = ((r.cpuTimeSec - prev.cpuTimeSec) / dt) * 100.0
				}
				if r.diskRead >= prev.diskRead {
					diskReadBps = uint64(float64(r.diskRead-prev.diskRead) / dt)
				}
				if r.diskWrite >= prev.diskWrite {
					diskWriteBps = uint64(float64(r.diskWrite-prev.diskWrite) / dt)
				}
			}
		}

		var memPct float64
		if totalMem > 0 && r.rss > 0 {
			memPct = (float64(r.rss) * 100.0) / float64(totalMem)
		}

		var exe, user string
		var restricted bool
		if meta, ok := cachedMeta[key]; ok {
			exe = meta.exe
			user = meta.user
			restricted = meta.restricted
		}
		appName, isHelper := classifyProcessApp(r.name, exe, "")

		all = append(all, protocol.HostProcess{
			PID:          r.pid,
			PPID:         r.ppid,
			Name:         r.name,
			AppName:      appName,
			IsHelper:     isHelper,
			State:        "Running",
			User:         user,
			CPUPct:       twoDecimals(cpuPct),
			CPUTimeSec:   twoDecimals(r.cpuTimeSec),
			GPUPct:       twoDecimals(gpuByPID[r.pid]),
			MemBytes:     r.rss,
			MemPct:       twoDecimals(memPct),
			DiskReadBps:  diskReadBps,
			DiskWriteBps: diskWriteBps,
			Threads:      r.threads,
			StartTime:    r.startTime,
			Exe:          exe,
			Restricted:   restricted,
		})
	}
	return all, nextSamples, 0, true
}

func enrichSelectedPlatformProcesses(ctx context.Context, c *Collector, rows []protocol.HostProcess) {
	if len(rows) == 0 {
		return
	}
	cached := c.snapshotProcMeta()
	nextMeta := make(map[procKey]procCachedMeta, len(rows))
	for i := range rows {
		key := procKey{pid: rows[i].PID, startTime: rows[i].StartTime}
		if meta, ok := cached[key]; ok {
			rows[i].Exe = meta.exe
			rows[i].User = meta.user
			rows[i].Restricted = meta.restricted
			if meta.exe != "" {
				rows[i].AppName, rows[i].IsHelper = classifyProcessApp(rows[i].Name, meta.exe, rows[i].Command)
			}
			nextMeta[key] = meta
			continue
		}
		if ctx != nil && ctx.Err() != nil {
			break
		}
		meta := queryWindowsProcessMeta(rows[i].PID)
		rows[i].Exe = meta.exe
		rows[i].User = meta.user
		rows[i].Restricted = meta.restricted
		if meta.exe != "" {
			rows[i].AppName, rows[i].IsHelper = classifyProcessApp(rows[i].Name, meta.exe, rows[i].Command)
		}
		nextMeta[key] = meta
	}
	c.storeProcMeta(nextMeta)
}

func queryWindowsProcessMeta(pid int32) procCachedMeta {
	if pid <= 4 {
		return procCachedMeta{restricted: true}
	}
	h, err := windows.OpenProcess(windows.PROCESS_QUERY_LIMITED_INFORMATION, false, uint32(pid))
	if err != nil {
		return procCachedMeta{restricted: true}
	}
	defer windows.CloseHandle(h)

	var exe string
	buf := make([]uint16, 1024)
	size := uint32(len(buf))
	if err := windows.QueryFullProcessImageName(h, 0, &buf[0], &size); err == nil && size > 0 {
		exe = windows.UTF16ToString(buf[:size])
	}

	user := queryWindowsProcessUser(h)
	return procCachedMeta{
		exe:        exe,
		user:       user,
		restricted: exe == "" && user == "",
	}
}

func queryWindowsProcessUser(procHandle windows.Handle) string {
	var token windows.Token
	if err := windows.OpenProcessToken(procHandle, windows.TOKEN_QUERY, &token); err != nil {
		return ""
	}
	defer token.Close()

	tu, err := token.GetTokenUser()
	if err != nil || tu == nil || tu.User.Sid == nil {
		return ""
	}
	sidStr := tu.User.Sid.String()
	winSIDCacheMu.RLock()
	if cached, ok := winSIDCache[sidStr]; ok {
		winSIDCacheMu.RUnlock()
		return cached
	}
	winSIDCacheMu.RUnlock()

	account, domain, _, err := tu.User.Sid.LookupAccount("")
	if err != nil {
		return ""
	}
	full := account
	if domain != "" && account != "" {
		full = domain + `\` + account
	}
	winSIDCacheMu.Lock()
	winSIDCache[sidStr] = full
	winSIDCacheMu.Unlock()
	return full
}

func findDirectChildPIDs(_ context.Context, pid int32) []int32 {
	raw, err := queryWindowsSystemProcesses()
	if err != nil {
		return nil
	}
	var out []int32
	for _, r := range raw {
		if r.pid != pid && r.ppid == pid {
			out = append(out, r.pid)
		}
	}
	return out
}
