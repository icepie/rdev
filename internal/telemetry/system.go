package telemetry

import (
	"bufio"
	"fmt"
	"os"
	"runtime"
	"strings"
	"time"

	"rdev/internal/protocol"

	"github.com/shirou/gopsutil/v4/cpu"
	"github.com/shirou/gopsutil/v4/host"
	"github.com/shirou/gopsutil/v4/mem"
)

// Profile gathers static/slow-changing host details (Beszel's refreshSystemDetails).
func (c *Collector) Profile() *protocol.HostProfile {
	p := &protocol.HostProfile{
		CollectedAt:  time.Now().UTC().Format(time.RFC3339),
		ClientFlavor: "go",
		OS:           runtime.GOOS,
		Arch:         runtime.GOARCH,
	}
	if h, err := os.Hostname(); err == nil {
		p.Hostname = strings.TrimSpace(h)
	}
	if arch, err := host.KernelArch(); err == nil && strings.TrimSpace(arch) != "" {
		p.Arch = strings.TrimSpace(arch)
	}

	platform, _, version, _ := host.PlatformInformation()
	switch {
	case runtime.GOOS == "darwin" || platform == "darwin":
		p.OSName = strings.TrimSpace(fmt.Sprintf("macOS %s", version))
		p.Kernel, _ = host.KernelVersion()
	case runtime.GOOS == "windows" || strings.Contains(strings.ToLower(platform), "windows"):
		p.OSName = strings.TrimSpace(strings.TrimPrefix(platform, "Microsoft "))
		if p.OSName == "" {
			p.OSName = "Windows"
		}
		p.Kernel = strings.TrimSpace(version)
	default:
		if pretty := readOSPrettyName(); pretty != "" {
			p.OSName = pretty
		} else if platform != "" {
			p.OSName = strings.TrimSpace(platform + " " + version)
		} else {
			p.OSName = runtime.GOOS
		}
		p.Kernel, _ = host.KernelVersion()
	}

	if boot, err := host.BootTime(); err == nil {
		p.BootTime = boot
	}
	if name, _ := time.Now().Zone(); name != "" {
		p.Timezone = name
	}

	if model := detectHostModel(); model != "" {
		p.HostModel = model
	}

	if infos, err := cpu.Info(); err == nil && len(infos) > 0 {
		p.CPUModel = strings.TrimSpace(infos[0].ModelName)
		p.CPUSockets = countCPUSockets(infos)
	}
	if p.CPUModel == "" && runtime.GOOS == "linux" {
		p.CPUModel = readCPUModelFromProc()
	}
	if cores, err := cpu.Counts(false); err == nil && cores > 0 {
		p.CPUCores = cores
	}
	if threads, err := cpu.Counts(true); err == nil && threads > 0 {
		p.CPUThreads = threads
	}
	if p.CPUCores == 0 {
		p.CPUCores = runtime.NumCPU()
	}
	if p.CPUThreads == 0 {
		p.CPUThreads = runtime.NumCPU()
	}
	if p.CPUThreads < p.CPUCores {
		p.CPUCores = p.CPUThreads
	}

	if v, err := mem.VirtualMemory(); err == nil && v != nil {
		p.MemoryTotal = v.Total
		swapTotal, _ := hostSwap(v)
		p.SwapTotal = swapTotal
	}

	_, ips := collectInterfaceAddrs()
	if len(ips) > 0 {
		if len(ips) > 8 {
			ips = ips[:8]
		}
		p.LocalIPs = ips
	}
	if c.gpu != nil {
		p.GPUs = c.gpu.info()
	}
	return p
}

func countCPUSockets(infos []cpu.InfoStat) int {
	sockets := make(map[string]struct{})
	for _, info := range infos {
		id := strings.TrimSpace(info.PhysicalID)
		if id != "" {
			sockets[id] = struct{}{}
		}
	}
	if len(sockets) > 0 {
		return len(sockets)
	}
	return 1
}

func readOSPrettyName() string {
	f, err := os.Open("/etc/os-release")
	if err != nil {
		return ""
	}
	defer f.Close()
	scanner := bufio.NewScanner(f)
	for scanner.Scan() {
		line := strings.TrimSpace(scanner.Text())
		if strings.HasPrefix(line, "PRETTY_NAME=") {
			val := strings.TrimPrefix(line, "PRETTY_NAME=")
			return strings.Trim(val, `"'`)
		}
	}
	return ""
}

func readCPUModelFromProc() string {
	f, err := os.Open("/proc/cpuinfo")
	if err != nil {
		return ""
	}
	defer f.Close()
	scanner := bufio.NewScanner(f)
	for scanner.Scan() {
		line := scanner.Text()
		lower := strings.ToLower(line)
		if strings.HasPrefix(lower, "model name") || strings.HasPrefix(lower, "hardware") || strings.HasPrefix(lower, "cpu model") {
			if _, val, ok := strings.Cut(line, ":"); ok {
				if trimmed := strings.TrimSpace(val); trimmed != "" {
					return trimmed
				}
			}
		}
	}
	return ""
}

func detectHostModel() string {
	if runtime.GOOS == "linux" {
		name := strings.TrimSpace(readTextFile("/sys/class/dmi/id/product_name"))
		vendor := strings.TrimSpace(readTextFile("/sys/class/dmi/id/sys_vendor"))
		if isPlaceholderDMI(name) {
			name = ""
		}
		if isPlaceholderDMI(vendor) {
			vendor = ""
		}
		if name != "" && vendor != "" && !strings.HasPrefix(strings.ToLower(name), strings.ToLower(vendor)) {
			return vendor + " " + name
		}
		if name != "" {
			return name
		}
		if model := strings.TrimSpace(strings.TrimRight(readTextFile("/proc/device-tree/model"), "\x00")); model != "" {
			return model
		}
	}
	if info, err := host.Info(); err == nil && info != nil {
		if info.VirtualizationRole == "guest" && info.VirtualizationSystem != "" {
			return info.VirtualizationSystem + " VM"
		}
	}
	return ""
}

func isPlaceholderDMI(s string) bool {
	lower := strings.ToLower(strings.TrimSpace(s))
	return lower == "" ||
		strings.Contains(lower, "to be filled") ||
		strings.Contains(lower, "default string") ||
		lower == "none" ||
		lower == "not specified" ||
		lower == "system product name" ||
		lower == "system manufacturer"
}

func readTextFile(path string) string {
	b, err := os.ReadFile(path)
	if err != nil {
		return ""
	}
	return string(b)
}
