//go:build linux

package telemetry

import (
	"bufio"
	"os"
	"strconv"
	"strings"

	"rdev/internal/protocol"
)

// enrichMemoryPlatform fills Linux Wired, Compressed (Zswap), exact Cached
// (Buffers + Cached + SReclaimable - Shmem), and PSI memory pressure (Pulse §3.2).
func enrichMemoryPlatform(out *protocol.HostMetrics) {
	if out == nil {
		return
	}
	info := readLinuxMeminfoBytes()
	if len(info) > 0 {
		total := info["MemTotal"]
		if total == 0 {
			total = out.MemTotal
		}
		used := out.MemUsed
		if avail, ok := info["MemAvailable"]; ok && total > 0 {
			used = saturatingSub(total, min(avail, total))
			out.MemUsed = used
			out.MemPct = twoDecimals(clampPercent(float64(used) / float64(total) * 100.0))
		}
		cached := info["Buffers"] + info["Cached"] + info["SReclaimable"]
		cached = saturatingSub(cached, min(info["Shmem"], cached))
		if total > 0 && cached > total {
			cached = total
		}
		out.MemBuffCache = cached

		wired := info["Unevictable"] + info["KernelStack"] + info["PageTables"] + info["SUnreclaim"]
		if used > 0 && wired > used {
			wired = used
		}
		out.MemWired = wired
		out.MemCompressed = info["Zswap"]
	}

	if psi, ok := parseLinuxMemoryPSI(readTextFile("/proc/pressure/memory")); ok {
		out.MemPressure = twoDecimals(clampPercent(psi))
	} else if out.MemTotal > 0 {
		out.MemPressure = twoDecimals(clampPercent(float64(out.MemUsed) / float64(out.MemTotal) * 100.0))
	}
	switch {
	case out.MemPressure >= 40.0:
		out.MemPressureLevel = 2
	case out.MemPressure >= 10.0:
		out.MemPressureLevel = 1
	default:
		out.MemPressureLevel = 0
	}
}

func readLinuxMeminfoBytes() map[string]uint64 {
	f, err := os.Open("/proc/meminfo")
	if err != nil {
		return nil
	}
	defer f.Close()
	out := make(map[string]uint64, 16)
	scanner := bufio.NewScanner(f)
	for scanner.Scan() {
		key, rest, ok := strings.Cut(scanner.Text(), ":")
		if !ok {
			continue
		}
		fields := strings.Fields(rest)
		if len(fields) == 0 {
			continue
		}
		v, err := strconv.ParseUint(fields[0], 10, 64)
		if err != nil {
			continue
		}
		if len(fields) >= 2 && strings.EqualFold(fields[1], "kB") {
			v *= 1024
		}
		out[strings.TrimSpace(key)] = v
	}
	return out
}
