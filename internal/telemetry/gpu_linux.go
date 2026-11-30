//go:build linux

package telemetry

import (
	"os"
	"path/filepath"
	"strconv"
	"strings"

	"rdev/internal/protocol"
)

type gpuCollector struct {
	drmCards []drmCard
}

type drmCard struct {
	id         string
	vendor     string
	name       string
	devicePath string
}

func newGPUCollector() *gpuCollector {
	matches, err := filepath.Glob("/sys/class/drm/card*")
	if err != nil || len(matches) == 0 {
		return &gpuCollector{}
	}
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
		// Only register cards that actually expose live sysfs busy/vram metrics
		// (e.g. AMD amdgpu, Intel i915/xe) so headless/stub DRM devices don't create empty charts.
		hasBusy := fileExists(filepath.Join(devPath, "gpu_busy_percent"))
		hasVRAM := fileExists(filepath.Join(devPath, "mem_info_vram_total"))
		if !hasBusy && !hasVRAM {
			continue
		}
		name := strings.TrimSpace(readTextFile(filepath.Join(devPath, "product_name")))
		if name == "" {
			switch vendor {
			case "0x1002":
				name = "AMD GPU (" + base + ")"
			case "0x8086":
				name = "Intel GPU (" + base + ")"
			case "0x10de":
				name = "NVIDIA GPU (" + base + ")"
			}
		}
		cards = append(cards, drmCard{
			id:         base,
			vendor:     vendor,
			name:       name,
			devicePath: devPath,
		})
	}
	return &gpuCollector{drmCards: cards}
}

func (g *gpuCollector) info() []protocol.HostGPUInfo {
	if g == nil || len(g.drmCards) == 0 {
		return nil
	}
	out := make([]protocol.HostGPUInfo, 0, len(g.drmCards))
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
	if g == nil || len(g.drmCards) == 0 {
		return nil
	}
	out := make([]protocol.HostGPUMetric, 0, len(g.drmCards))
	for _, card := range g.drmCards {
		metric := protocol.HostGPUMetric{
			ID:   card.id,
			Name: card.name,
		}
		if busy, ok := readUint64File(filepath.Join(card.devicePath, "gpu_busy_percent")); ok {
			metric.UsagePct = clampPercent(float64(busy))
		}
		if vTotal, ok := readUint64File(filepath.Join(card.devicePath, "mem_info_vram_total")); ok && vTotal > 0 {
			metric.MemTotalMB = twoDecimals(float64(vTotal) / (1024 * 1024))
		}
		if vUsed, ok := readUint64File(filepath.Join(card.devicePath, "mem_info_vram_used")); ok {
			metric.MemUsedMB = twoDecimals(float64(vUsed) / (1024 * 1024))
		}
		if hwmons, err := filepath.Glob(filepath.Join(card.devicePath, "hwmon", "hwmon*")); err == nil && len(hwmons) > 0 {
			if tempMilli, ok := readUint64File(filepath.Join(hwmons[0], "temp1_input")); ok && tempMilli > 0 {
				metric.TempC = twoDecimals(float64(tempMilli) / 1000)
			}
			if powerMicro, ok := readUint64File(filepath.Join(hwmons[0], "power1_average")); ok && powerMicro > 0 {
				metric.PowerW = twoDecimals(float64(powerMicro) / 1_000_000)
			}
		}
		out = append(out, metric)
	}
	return out
}

func fileExists(path string) bool {
	_, err := os.Stat(path)
	return err == nil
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
