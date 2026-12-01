package telemetry

import (
	"fmt"
	"math"
	"strconv"
	"strings"

	"rdev/internal/protocol"
)

type pdhCounterSample struct {
	instance string
	value    float64
}

// parsePDHLUID extracts the canonical lowercase "luid_0xHHHHHHHH_0xLLLLLLLL"
// key from Windows PDH GPU Engine / GPU Adapter Memory instance names.
func parsePDHLUID(instance string) string {
	lower := strings.ToLower(instance)
	idx := strings.Index(lower, "luid_0x")
	if idx < 0 {
		return ""
	}
	rest := lower[idx:]
	parts := strings.Split(rest, "_")
	if len(parts) < 3 || parts[0] != "luid" || !strings.HasPrefix(parts[1], "0x") || !strings.HasPrefix(parts[2], "0x") {
		return ""
	}
	hi, err1 := strconv.ParseUint(strings.TrimPrefix(parts[1], "0x"), 16, 32)
	lo, err2 := strconv.ParseUint(strings.TrimPrefix(parts[2], "0x"), 16, 32)
	if err1 != nil || err2 != nil {
		return ""
	}
	return fmt.Sprintf("luid_0x%08x_0x%08x", hi, lo)
}

// parsePDHPID extracts the process ID from Windows PDH GPU Engine instance names
// like "pid_1234_luid_0x00000000_0x00012345_phys_0_eng_0_engtype_3D".
func parsePDHPID(instance string) (int32, bool) {
	lower := strings.ToLower(instance)
	if !strings.HasPrefix(lower, "pid_") {
		return 0, false
	}
	rest := lower[len("pid_"):]
	sep := strings.IndexByte(rest, '_')
	if sep <= 0 {
		return 0, false
	}
	v, err := strconv.ParseInt(rest[:sep], 10, 32)
	if err != nil || v <= 0 {
		return 0, false
	}
	return int32(v), true
}

// parsePDHEngineKey returns a per-engine grouping key ("luid_..._phys_N_eng_M_engtype_...")
// so multiple PIDs sharing the same GPU engine are summed before taking the max across engines.
func parsePDHEngineKey(instance string) (luid string, engineKey string) {
	luid = parsePDHLUID(instance)
	if luid == "" {
		return "", ""
	}
	lower := strings.ToLower(instance)
	idx := strings.Index(lower, "luid_0x")
	if idx < 0 {
		return luid, luid
	}
	return luid, lower[idx:]
}

// aggregatePDHGPUEngine mirrors Windows Task Manager GPU utilization:
// sum per-PID values for each engine on an adapter, then take the max engine per LUID.
func aggregatePDHGPUEngine(samples []pdhCounterSample) map[string]float64 {
	engineSums := make(map[string]float64)
	engineLUID := make(map[string]string)
	for _, s := range samples {
		if math.IsNaN(s.value) || math.IsInf(s.value, 0) || s.value < 0 {
			continue
		}
		luid, key := parsePDHEngineKey(s.instance)
		if luid == "" {
			continue
		}
		engineSums[key] += s.value
		engineLUID[key] = luid
	}
	byLUID := make(map[string]float64)
	for key, sum := range engineSums {
		luid := engineLUID[key]
		if sum > 100 {
			sum = 100
		}
		if sum > byLUID[luid] {
			byLUID[luid] = twoDecimals(sum)
		}
	}
	return byLUID
}

// aggregatePDHProcessGPU aggregates per-PID GPU utilization % from PDH
// "\GPU Engine(*)\Utilization Percentage" samples (Pulse §5.5).
func aggregatePDHProcessGPU(samples []pdhCounterSample) map[int32]float64 {
	// Sum per (pid, engineKey) then take max across engines per PID.
	pidEng := make(map[int32]map[string]float64)
	for _, s := range samples {
		if math.IsNaN(s.value) || math.IsInf(s.value, 0) || s.value <= 0 {
			continue
		}
		pid, ok := parsePDHPID(s.instance)
		if !ok {
			continue
		}
		_, key := parsePDHEngineKey(s.instance)
		if key == "" {
			key = s.instance
		}
		if pidEng[pid] == nil {
			pidEng[pid] = make(map[string]float64)
		}
		pidEng[pid][key] += s.value
	}
	if len(pidEng) == 0 {
		return nil
	}
	out := make(map[int32]float64, len(pidEng))
	for pid, engs := range pidEng {
		var best float64
		for _, v := range engs {
			if v > best {
				best = v
			}
		}
		if best >= 0.05 {
			out[pid] = twoDecimals(clampPercent(best))
		}
	}
	if len(out) == 0 {
		return nil
	}
	return out
}

func aggregatePDHAdapterMemory(samples []pdhCounterSample) map[string]float64 {
	byLUID := make(map[string]float64)
	for _, s := range samples {
		if math.IsNaN(s.value) || math.IsInf(s.value, 0) || s.value < 0 {
			continue
		}
		luid := parsePDHLUID(s.instance)
		if luid == "" {
			continue
		}
		mb := twoDecimals(s.value / (1024 * 1024))
		if mb > byLUID[luid] {
			byLUID[luid] = mb
		}
	}
	return byLUID
}

// combineWinGPUMemory selects accurate total & used GPU memory MB for both
// discrete GPUs (Dedicated >= 256 MiB) and integrated GPUs (Shared memory).
func combineWinGPUMemory(dedicatedTotalMB, sharedTotalMB, dedicatedUsedMB, sharedUsedMB float64) (totalMB, usedMB float64) {
	if dedicatedTotalMB >= 256 {
		totalMB = twoDecimals(dedicatedTotalMB)
		if dedicatedUsedMB > 0 {
			usedMB = twoDecimals(dedicatedUsedMB)
		} else if sharedUsedMB > 0 {
			usedMB = twoDecimals(sharedUsedMB)
		}
		return totalMB, usedMB
	}
	// Integrated GPU: combine dedicated + shared system memory.
	if dedicatedTotalMB > 0 || sharedTotalMB > 0 {
		totalMB = twoDecimals(dedicatedTotalMB + sharedTotalMB)
	}
	if dedicatedUsedMB > 0 || sharedUsedMB > 0 {
		usedMB = twoDecimals(dedicatedUsedMB + sharedUsedMB)
	}
	return totalMB, usedMB
}

// parsePDHThermalZones converts Windows PDH "\Thermal Zone Information(*)\High Precision Temperature"
// samples (tenths of Kelvin, Pulse §5.5) into °C map + optional GPU thermal zone reading.
func parsePDHThermalZones(samples []pdhCounterSample) (zones map[string]float64, gpuTempC float64) {
	for _, s := range samples {
		if math.IsNaN(s.value) || math.IsInf(s.value, 0) || s.value <= 0 {
			continue
		}
		// High Precision Temperature is in 0.1 K (e.g., 3102 -> 37.05°C).
		// Standard Temperature counter (if ever passed) is in whole K (~300).
		var c float64
		if s.value > 1500 {
			c = s.value/10.0 - 273.15
		} else if s.value > 200 {
			c = s.value - 273.15
		} else {
			continue
		}
		if c <= 0 || c >= 200 {
			continue
		}
		c = twoDecimals(c)
		name := strings.TrimSpace(s.instance)
		if name == "" {
			continue
		}
		if zones == nil {
			zones = make(map[string]float64)
		}
		if prev, ok := zones[name]; !ok || c > prev {
			zones[name] = c
		}
		upper := strings.ToUpper(name)
		if (strings.Contains(upper, "GPU") || strings.Contains(upper, "GFX")) && c > gpuTempC {
			gpuTempC = c
		}
	}
	return zones, gpuTempC
}

type drmFDInfoEngine struct {
	ns       uint64
	cycles   uint64
	total    uint64
	capacity uint64
}

type drmFDInfoRecord struct {
	pdev     string
	clientID string
	engines  map[string]drmFDInfoEngine
}

// parseDRMFDInfo parses Linux /proc/<pid>/fdinfo/<fd> DRM engine telemetry (Pulse §3.5c).
func parseDRMFDInfo(content string) (drmFDInfoRecord, bool) {
	rec := drmFDInfoRecord{}
	for _, rawLine := range strings.Split(content, "\n") {
		key, val, ok := strings.Cut(rawLine, ":")
		if !ok {
			continue
		}
		key = strings.TrimSpace(key)
		val = strings.TrimSpace(val)
		switch {
		case key == "drm-pdev":
			rec.pdev = val
		case key == "drm-client-id":
			rec.clientID = val
		case strings.HasPrefix(key, "drm-engine-capacity-"):
			eng := strings.TrimPrefix(key, "drm-engine-capacity-")
			if n, ok := parseLeadingUint64(val); ok && n > 0 {
				if rec.engines == nil {
					rec.engines = make(map[string]drmFDInfoEngine)
				}
				e := rec.engines[eng]
				e.capacity = n
				rec.engines[eng] = e
			}
		case strings.HasPrefix(key, "drm-engine-"):
			eng := strings.TrimPrefix(key, "drm-engine-")
			if n, ok := parseLeadingUint64(val); ok {
				if rec.engines == nil {
					rec.engines = make(map[string]drmFDInfoEngine)
				}
				e := rec.engines[eng]
				e.ns = n
				rec.engines[eng] = e
			}
		case strings.HasPrefix(key, "drm-cycles-"):
			eng := strings.TrimPrefix(key, "drm-cycles-")
			if n, ok := parseLeadingUint64(val); ok {
				if rec.engines == nil {
					rec.engines = make(map[string]drmFDInfoEngine)
				}
				e := rec.engines[eng]
				e.cycles = n
				rec.engines[eng] = e
			}
		case strings.HasPrefix(key, "drm-total-cycles-"):
			eng := strings.TrimPrefix(key, "drm-total-cycles-")
			if n, ok := parseLeadingUint64(val); ok {
				if rec.engines == nil {
					rec.engines = make(map[string]drmFDInfoEngine)
				}
				e := rec.engines[eng]
				e.total = n
				rec.engines[eng] = e
			}
		}
	}
	return rec, rec.pdev != "" && len(rec.engines) > 0
}

func parseLeadingUint64(s string) (uint64, bool) {
	fields := strings.Fields(s)
	if len(fields) == 0 {
		return 0, false
	}
	v, err := strconv.ParseUint(fields[0], 10, 64)
	if err != nil {
		return 0, false
	}
	return v, true
}

// parseLinuxMemoryPSI extracts "some avg10" percentage (0..100) from /proc/pressure/memory (Pulse §3.2).
func parseLinuxMemoryPSI(content string) (float64, bool) {
	for _, line := range strings.Split(content, "\n") {
		line = strings.TrimSpace(line)
		if !strings.HasPrefix(line, "some ") {
			continue
		}
		for _, tok := range strings.Fields(line[5:]) {
			if strings.HasPrefix(tok, "avg10=") {
				if v, err := strconv.ParseFloat(strings.TrimPrefix(tok, "avg10="), 64); err == nil && !math.IsNaN(v) && !math.IsInf(v, 0) && v >= 0 {
					return clampPercent(v), true
				}
			}
		}
	}
	return 0, false
}

// parseIOUserClientCreatorPID parses macOS IOUserClientCreator strings like
// "pid 1234, WindowServer" -> 1234 (Pulse §4.5b).
func parseIOUserClientCreatorPID(s string) (int32, bool) {
	s = strings.TrimSpace(s)
	lower := strings.ToLower(s)
	idx := strings.Index(lower, "pid ")
	if idx < 0 {
		return 0, false
	}
	rest := strings.TrimSpace(s[idx+4:])
	end := 0
	for end < len(rest) && rest[end] >= '0' && rest[end] <= '9' {
		end++
	}
	if end == 0 {
		return 0, false
	}
	v, err := strconv.ParseInt(rest[:end], 10, 32)
	if err != nil || v <= 0 {
		return 0, false
	}
	return int32(v), true
}

// parseNvidiaSMICSV parses output of:
// nvidia-smi --query-gpu=index,name,utilization.gpu,memory.used,memory.total,temperature.gpu,power.draw --format=csv,noheader,nounits
func parseNvidiaSMICSV(output string) []protocol.HostGPUMetric {
	var out []protocol.HostGPUMetric
	for _, line := range strings.Split(output, "\n") {
		line = strings.TrimSpace(line)
		if line == "" {
			continue
		}
		parts := strings.Split(line, ",")
		if len(parts) < 5 {
			continue
		}
		idx := strings.TrimSpace(parts[0])
		name := strings.TrimSpace(parts[1])
		if name == "" {
			name = "NVIDIA GPU " + idx
		}
		m := protocol.HostGPUMetric{
			ID:   "nvidia-" + idx,
			Name: name,
		}
		if v, err := strconv.ParseFloat(strings.TrimSpace(parts[2]), 64); err == nil {
			m.UsagePct = twoDecimals(clampPercent(v))
		}
		if v, err := strconv.ParseFloat(strings.TrimSpace(parts[3]), 64); err == nil && v >= 0 {
			m.MemUsedMB = twoDecimals(v)
		}
		if v, err := strconv.ParseFloat(strings.TrimSpace(parts[4]), 64); err == nil && v > 0 {
			m.MemTotalMB = twoDecimals(v)
		}
		if len(parts) >= 6 {
			if v, err := strconv.ParseFloat(strings.TrimSpace(parts[5]), 64); err == nil && v > 0 && v < 200 {
				m.TempC = twoDecimals(v)
			}
		}
		if len(parts) >= 7 {
			if v, err := strconv.ParseFloat(strings.TrimSpace(parts[6]), 64); err == nil && v > 0 {
				m.PowerW = twoDecimals(v)
			}
		}
		out = append(out, m)
	}
	return out
}

// parseIOAcceleratorGPUs parses output from `ioreg -r -d 1 -w 0 -c IOAccelerator`
// on macOS (both Apple Silicon and Intel/AMD Macs) without requiring root privileges.
func parseIOAcceleratorGPUs(output string) []protocol.HostGPUMetric {
	var out []protocol.HostGPUMetric
	lines := strings.Split(output, "\n")

	var curName string
	var curClass string
	var curPerf string
	var curVRAMTotalMB float64
	var curCores int
	inBlock := false
	idx := 0

	flush := func() {
		if !inBlock || curPerf == "" {
			return
		}
		usage, hasUsage := extractIORegNumber(curPerf, `"Device Utilization %"`)
		renderer, hasRenderer := extractIORegNumber(curPerf, `"Renderer Utilization %"`)
		tiler, hasTiler := extractIORegNumber(curPerf, `"Tiler Utilization %"`)
		if !hasUsage {
			if hasRenderer || hasTiler {
				usage = max(renderer, tiler)
				hasUsage = true
			} else {
				usage, hasUsage = extractIORegNumber(curPerf, `"GPU Activity(%)"`)
			}
		}
		var memUsedBytes float64
		if v, ok := extractIORegNumber(curPerf, `"In use system memory"`); ok && v > 0 {
			memUsedBytes = v
		} else if v, ok := extractIORegNumber(curPerf, `"vramUsedBytes"`); ok && v > 0 {
			memUsedBytes = v
		} else if v, ok := extractIORegNumber(curPerf, `"Alloc system memory"`); ok && v > 0 {
			memUsedBytes = v
		}
		if !hasUsage && memUsedBytes == 0 {
			return
		}
		name := strings.TrimSpace(curName)
		if name == "" {
			name = strings.TrimSpace(curClass)
		}
		if name == "" {
			name = fmt.Sprintf("Apple GPU %d", idx)
		}
		totalMB := curVRAMTotalMB
		if totalMB == 0 {
			if v, ok := extractIORegNumber(curPerf, `"Alloc system memory"`); ok && v > 0 && memUsedBytes > 0 && v >= memUsedBytes {
				totalMB = twoDecimals(v / (1024 * 1024))
			}
		}
		m := protocol.HostGPUMetric{
			ID:         fmt.Sprintf("gpu-%d", idx),
			Name:       name,
			UsagePct:   twoDecimals(clampPercent(usage)),
			Cores:      curCores,
			MemTotalMB: totalMB,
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
		if temp, ok := extractIORegNumber(curPerf, `"Temperature(C)"`); ok && temp > 0 && temp < 200 {
			m.TempC = twoDecimals(temp)
		}
		out = append(out, m)
		idx++
	}

	for _, rawLine := range lines {
		line := strings.TrimSpace(rawLine)
		if strings.HasPrefix(line, "+-o ") {
			flush()
			inBlock = true
			curName = ""
			curClass = ""
			curPerf = ""
			curVRAMTotalMB = 0
			curCores = 0
			if start := strings.Index(line, "<class "); start >= 0 {
				rest := line[start+len("<class "):]
				if end := strings.IndexAny(rest, ",>"); end > 0 {
					curClass = strings.TrimSpace(rest[:end])
				}
			}
			continue
		}
		if !inBlock {
			continue
		}
		if strings.HasPrefix(line, `"model" = `) {
			curName = trimIORegQuotes(strings.TrimPrefix(line, `"model" = `))
		} else if strings.HasPrefix(line, `"PerformanceStatistics" = `) {
			curPerf = strings.TrimPrefix(line, `"PerformanceStatistics" = `)
		} else if strings.HasPrefix(line, `"VRAM,totalMB" = `) {
			if v, err := strconv.ParseFloat(strings.TrimSpace(strings.TrimPrefix(line, `"VRAM,totalMB" = `)), 64); err == nil && v > 0 {
				curVRAMTotalMB = twoDecimals(v)
			}
		} else if strings.HasPrefix(line, `"gpu-core-count" = `) {
			if v, err := strconv.Atoi(strings.TrimSpace(strings.TrimPrefix(line, `"gpu-core-count" = `))); err == nil && v > 0 {
				curCores = v
			}
		}
	}
	flush()
	return out
}

func trimIORegQuotes(s string) string {
	s = strings.TrimSpace(s)
	s = strings.TrimPrefix(s, `"`)
	s = strings.TrimSuffix(s, `"`)
	return strings.TrimSpace(s)
}

func extractIORegNumber(dict, key string) (float64, bool) {
	idx := strings.Index(dict, key)
	if idx < 0 {
		return 0, false
	}
	rest := dict[idx+len(key):]
	eq := strings.IndexByte(rest, '=')
	if eq < 0 {
		return 0, false
	}
	rest = strings.TrimSpace(rest[eq+1:])
	end := 0
	for end < len(rest) {
		c := rest[end]
		if (c >= '0' && c <= '9') || c == '.' || (c == '-' && end == 0) {
			end++
		} else {
			break
		}
	}
	if end == 0 {
		return 0, false
	}
	v, err := strconv.ParseFloat(rest[:end], 64)
	if err != nil || math.IsNaN(v) || math.IsInf(v, 0) {
		return 0, false
	}
	return v, true
}

// parsePMSetBattery parses `pmset -g batt` output on macOS.
func parsePMSetBattery(output string) (percent float64, state string, ok bool) {
	for _, rawLine := range strings.Split(output, "\n") {
		line := strings.TrimSpace(rawLine)
		if !strings.Contains(line, "InternalBattery") {
			continue
		}
		pctIdx := strings.IndexByte(line, '%')
		if pctIdx <= 0 {
			continue
		}
		start := pctIdx - 1
		for start > 0 && line[start-1] >= '0' && line[start-1] <= '9' {
			start--
		}
		v, err := strconv.ParseFloat(line[start:pctIdx], 64)
		if err != nil {
			continue
		}
		lower := strings.ToLower(line)
		state = "unknown"
		switch {
		case strings.Contains(lower, "discharging"):
			state = "discharging"
		case strings.Contains(lower, "finishing charge") || strings.Contains(lower, "; charging"):
			state = "charging"
		case strings.Contains(lower, "charged"):
			state = "full"
		case strings.Contains(lower, "ac attached") || strings.Contains(lower, "not charging"):
			state = "idle"
		}
		return clampPercent(v), state, true
	}
	return 0, "", false
}
