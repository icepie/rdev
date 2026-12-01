//go:build linux

package telemetry

import (
	"bufio"
	"context"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"sync/atomic"
	"time"

	"rdev/internal/protocol"
)

type gpuCollector struct {
	nvml              *nvmlCollector
	nvidiaSMIPath     string
	nvidiaSMIInFlight atomic.Bool
	drmCards          []drmCard
	fdinfo            *drmFdinfoSampler
	needCardFdinfo    bool
}

type drmCard struct {
	id         string
	vendor     string
	name       string
	pdev       string
	devicePath string
	cardPath   string
	hasBusy    bool
	intelAct   string
	intelMax   string
}

func newGPUCollector() *gpuCollector {
	nvml := newNVMLCollector()
	hasNVML := nvml != nil && len(nvml.info()) > 0
	var nvidiaSMIPath string
	if !hasNVML {
		if p, err := exec.LookPath("nvidia-smi"); err == nil && p != "" {
			nvidiaSMIPath = p
		}
	}

	g := &gpuCollector{
		nvml:          nvml,
		nvidiaSMIPath: nvidiaSMIPath,
		fdinfo:        newDRMFDInfoSampler(),
	}

	matches, err := filepath.Glob("/sys/class/drm/card*")
	if err != nil || len(matches) == 0 {
		return g
	}
	sort.Strings(matches)
	cards := make([]drmCard, 0, len(matches))
	for _, cardPath := range matches {
		base := filepath.Base(cardPath)
		if strings.Contains(base, "-") {
			continue
		}
		devPath := filepath.Join(cardPath, "device")
		vendor := strings.ToLower(strings.TrimSpace(readTextFile(filepath.Join(devPath, "vendor"))))
		if vendor != "0x1002" && vendor != "0x8086" && vendor != "0x10de" {
			continue
		}
		// Avoid duplicating NVIDIA GPUs already collected via NVML or nvidia-smi.
		if vendor == "0x10de" && (hasNVML || nvidiaSMIPath != "") {
			continue
		}
		hasBusy := fileExists(filepath.Join(devPath, "gpu_busy_percent"))
		hasVRAM := fileExists(filepath.Join(devPath, "mem_info_vram_total"))
		intelAct, intelMax := findIntelFreqPaths(cardPath, devPath)
		hasHwmon := hasGPUHwmon(devPath)
		if !hasBusy && !hasVRAM && intelAct == "" && !hasHwmon {
			continue
		}

		deviceID := strings.ToLower(strings.TrimSpace(readTextFile(filepath.Join(devPath, "device"))))
		name := resolveLinuxGPUName(devPath, vendor, deviceID, base)
		pdev := readDRMPCIAddress(devPath)
		if !hasBusy && pdev != "" {
			g.needCardFdinfo = true
		}
		cards = append(cards, drmCard{
			id:         base,
			vendor:     vendor,
			name:       name,
			pdev:       pdev,
			devicePath: devPath,
			cardPath:   cardPath,
			hasBusy:    hasBusy,
			intelAct:   intelAct,
			intelMax:   intelMax,
		})
	}
	g.drmCards = cards
	return g
}

func findIntelFreqPaths(cardPath, devPath string) (actPath, maxPath string) {
	candidates := [][2]string{
		{filepath.Join(cardPath, "gt", "gt0", "rps_act_freq_mhz"), filepath.Join(cardPath, "gt", "gt0", "rps_max_freq_mhz")},
		{filepath.Join(cardPath, "gt_act_freq_mhz"), filepath.Join(cardPath, "gt_max_freq_mhz")},
		{filepath.Join(devPath, "tile0", "gt0", "freq0", "act_freq"), filepath.Join(devPath, "tile0", "gt0", "freq0", "max_freq")},
	}
	for _, pair := range candidates {
		if fileExists(pair[0]) && fileExists(pair[1]) {
			return pair[0], pair[1]
		}
	}
	return "", ""
}

func hasGPUHwmon(devPath string) bool {
	hwmons, err := filepath.Glob(filepath.Join(devPath, "hwmon", "hwmon*"))
	if err != nil || len(hwmons) == 0 {
		return false
	}
	h := hwmons[0]
	return fileExists(filepath.Join(h, "temp1_input")) ||
		fileExists(filepath.Join(h, "power1_average")) ||
		fileExists(filepath.Join(h, "power1_input"))
}

func resolveLinuxGPUName(devPath, vendor, deviceID, fallbackID string) string {
	if name := strings.TrimSpace(readTextFile(filepath.Join(devPath, "product_name"))); name != "" {
		return name
	}
	if model := lookupPCIIDsModel(vendor, deviceID); model != "" {
		return formatLinuxGPUName(vendor, model)
	}
	switch vendor {
	case "0x1002":
		return "AMD GPU (" + fallbackID + ")"
	case "0x8086":
		return "Intel GPU (" + fallbackID + ")"
	case "0x10de":
		return "NVIDIA GPU (" + fallbackID + ")"
	default:
		return "GPU (" + fallbackID + ")"
	}
}

func formatLinuxGPUName(vendor, raw string) string {
	name := strings.TrimSpace(raw)
	if idx := strings.IndexByte(name, '['); idx >= 0 {
		if end := strings.IndexByte(name[idx+1:], ']'); end > 0 {
			name = strings.TrimSpace(name[idx+1 : idx+1+end])
		}
	}
	lower := strings.ToLower(name)
	switch vendor {
	case "0x1002":
		if !strings.Contains(lower, "amd") {
			return "AMD " + name
		}
	case "0x8086":
		if !strings.Contains(lower, "intel") {
			return "Intel " + name
		}
	case "0x10de":
		if !strings.Contains(lower, "nvidia") {
			return "NVIDIA " + name
		}
	}
	return name
}

func lookupPCIIDsModel(vendorHex, deviceHex string) string {
	v := strings.TrimPrefix(strings.ToLower(strings.TrimSpace(vendorHex)), "0x")
	d := strings.TrimPrefix(strings.ToLower(strings.TrimSpace(deviceHex)), "0x")
	if len(v) != 4 || len(d) != 4 {
		return ""
	}
	for _, path := range []string{"/usr/share/hwdata/pci.ids", "/usr/share/misc/pci.ids", "/usr/share/pci.ids"} {
		if name := searchPCIIDsFile(path, v, d); name != "" {
			return name
		}
	}
	return ""
}

func searchPCIIDsFile(path, vendor, device string) string {
	f, err := os.Open(path)
	if err != nil {
		return ""
	}
	defer f.Close()

	inVendor := false
	scanner := bufio.NewScanner(f)
	for scanner.Scan() {
		line := scanner.Text()
		if len(line) == 0 || line[0] == '#' {
			continue
		}
		if line[0] != '\t' {
			if inVendor {
				return ""
			}
			if len(line) >= 4 && strings.EqualFold(line[:4], vendor) && (len(line) == 4 || line[4] == ' ' || line[4] == '\t') {
				inVendor = true
			}
			continue
		}
		if !inVendor {
			continue
		}
		// Single tab = device entry, double tab = subsystem entry.
		if len(line) < 6 || line[1] == '\t' {
			continue
		}
		if strings.EqualFold(line[1:5], device) && (line[5] == ' ' || line[5] == '\t') {
			return strings.TrimSpace(line[5:])
		}
	}
	return ""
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
	out, err := exec.CommandContext(
		ctx,
		g.nvidiaSMIPath,
		"--query-gpu=index,name,utilization.gpu,memory.used,memory.total,temperature.gpu,power.draw",
		"--format=csv,noheader,nounits",
	).Output()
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
		out = append(out, g.nvml.info()...)
	} else if g.nvidiaSMIPath != "" {
		for _, m := range g.sampleNvidiaSMIFallback() {
			out = append(out, protocol.HostGPUInfo{
				ID:         m.ID,
				Name:       m.Name,
				MemTotalMB: m.MemTotalMB,
			})
		}
	}
	for _, card := range g.drmCards {
		info := protocol.HostGPUInfo{ID: card.id, Name: card.name}
		if v, ok := readUint64File(filepath.Join(card.devicePath, "mem_info_vram_total")); ok && v > 0 {
			info.MemTotalMB = twoDecimals(float64(v) / (1024 * 1024))
		}
		out = append(out, info)
	}
	return out
}

func (g *gpuCollector) collect() []protocol.HostGPUMetric {
	if g == nil {
		return nil
	}
	var out []protocol.HostGPUMetric
	if g.nvml != nil {
		out = append(out, g.nvml.collect()...)
	} else if g.nvidiaSMIPath != "" {
		out = append(out, g.sampleNvidiaSMIFallback()...)
	}

	var fdinfoCardPct map[string]float64
	if g.needCardFdinfo && g.fdinfo != nil {
		want := make(map[string]bool)
		for _, card := range g.drmCards {
			if !card.hasBusy && card.pdev != "" {
				want[card.pdev] = true
			}
		}
		if len(want) > 0 {
			fdinfoCardPct, _ = g.fdinfo.sample(want)
		}
	}

	for _, card := range g.drmCards {
		metric := protocol.HostGPUMetric{
			ID:   card.id,
			Name: card.name,
		}
		if card.hasBusy {
			if busy, ok := readUint64File(filepath.Join(card.devicePath, "gpu_busy_percent")); ok {
				metric.UsagePct = clampPercent(float64(busy))
			}
		} else if pct, ok := fdinfoCardPct[card.pdev]; ok {
			metric.UsagePct = pct
		} else if card.intelAct != "" && card.intelMax != "" {
			if act, ok1 := readUint64File(card.intelAct); ok1 {
				if maxFreq, ok2 := readUint64File(card.intelMax); ok2 && maxFreq > 0 {
					metric.UsagePct = twoDecimals(clampPercent(float64(act) * 100 / float64(maxFreq)))
				}
			}
		}
		if vTotal, ok := readUint64File(filepath.Join(card.devicePath, "mem_info_vram_total")); ok && vTotal > 0 {
			metric.MemTotalMB = twoDecimals(float64(vTotal) / (1024 * 1024))
		}
		if vUsed, ok := readUint64File(filepath.Join(card.devicePath, "mem_info_vram_used")); ok {
			metric.MemUsedMB = twoDecimals(float64(vUsed) / (1024 * 1024))
		}
		if hwmons, err := filepath.Glob(filepath.Join(card.devicePath, "hwmon", "hwmon*")); err == nil && len(hwmons) > 0 {
			h := hwmons[0]
			if tempMilli, ok := readUint64File(filepath.Join(h, "temp1_input")); ok && tempMilli > 0 && tempMilli < 200_000 {
				metric.TempC = twoDecimals(float64(tempMilli) / 1000)
			}
			if powerMicro, ok := readUint64File(filepath.Join(h, "power1_average")); ok && powerMicro > 0 {
				metric.PowerW = twoDecimals(float64(powerMicro) / 1_000_000)
			} else if powerMicro, ok := readUint64File(filepath.Join(h, "power1_input")); ok && powerMicro > 0 {
				metric.PowerW = twoDecimals(float64(powerMicro) / 1_000_000)
			}
		}
		out = append(out, metric)
	}
	return out
}

// collectProcessGPU combines NVML per-process utilization and DRM fdinfo
// engine busy deltas for TopProcesses (Pulse §3.5b/c).
func (g *gpuCollector) collectProcessGPU() map[int32]float64 {
	if g == nil {
		return nil
	}
	out := make(map[int32]float64)
	if g.nvml != nil {
		for pid, pct := range g.nvml.collectProcessGPU() {
			if pct > out[pid] {
				out[pid] = pct
			}
		}
	}
	if len(g.drmCards) > 0 && g.fdinfo != nil {
		_, pidPct := g.fdinfo.sample(nil)
		for pid, pct := range pidPct {
			if pct > out[pid] {
				out[pid] = pct
			}
		}
	}
	if len(out) == 0 {
		return nil
	}
	return out
}

func fileExists(path string) bool {
	st, err := os.Stat(path)
	return err == nil && !st.IsDir()
}

func readUint64File(path string) (uint64, bool) {
	s := strings.TrimSpace(readTextFile(path))
	if s == "" {
		return 0, false
	}
	v, err := strconv.ParseUint(s, 10, 64)
	if err != nil {
		return 0, false
	}
	return v, true
}
