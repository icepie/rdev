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
		p.Kernel, _ = host.KernelVersion()
		if name, id := detectLinuxDistro(p.Kernel); name != "" || id != "" {
			p.OSName = name
			p.OSID = id
		}
		if p.OSName == "" {
			if platform != "" {
				p.OSName = strings.TrimSpace(platform + " " + version)
			} else {
				p.OSName = runtime.GOOS
			}
		}
		if p.OSID == "" && platform != "" {
			p.OSID = strings.ToLower(strings.TrimSpace(platform))
		}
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

type linuxDistroProbe struct {
	kernel         string
	osRelease      string
	issue          string
	trimVersion    string
	hasTrimDir     bool
	synologyVer    string
	unraidVer      string
	hasPVE         bool
	etcVersion     string
	qnapConf       string
	armbianRelease string
	openwrtRelease string
}

func detectLinuxDistro(kernel string) (osName, osID string) {
	if runtime.GOOS != "linux" {
		osRelease := readTextFile("/etc/os-release")
		if osRelease == "" {
			osRelease = readTextFile("/usr/lib/os-release")
		}
		return parseOSRelease(osRelease)
	}
	osRelease := readTextFile("/etc/os-release")
	if osRelease == "" {
		osRelease = readTextFile("/usr/lib/os-release")
	}
	trimVer := readTextFile("/etc/trim_version")
	if trimVer == "" {
		trimVer = readTextFile("/usr/trim/etc/version")
	}
	probe := linuxDistroProbe{
		kernel:         kernel,
		osRelease:      osRelease,
		issue:          readTextFile("/etc/issue"),
		trimVersion:    trimVer,
		hasTrimDir:     pathExists("/usr/trim"),
		synologyVer:    readTextFile("/etc.defaults/VERSION"),
		unraidVer:      readTextFile("/etc/unraid-version"),
		hasPVE:         pathExists("/etc/pve") || pathExists("/usr/bin/pveversion"),
		etcVersion:     readTextFile("/etc/version"),
		qnapConf:       readTextFile("/etc/config/uLinux.conf"),
		armbianRelease: readTextFile("/etc/armbian-release"),
		openwrtRelease: readTextFile("/etc/openwrt_release"),
	}
	return detectLinuxDistroFromProbe(probe)
}

func pathExists(path string) bool {
	_, err := os.Stat(path)
	return err == nil
}

func detectLinuxDistroFromProbe(p linuxDistroProbe) (osName, osID string) {
	baseName, baseID := parseOSRelease(p.osRelease)
	lowerKernel := strings.ToLower(p.kernel)

	// 1. fnOS (飞牛私有云): built on Debian, identified via /etc/issue, /usr/trim,
	// /etc/trim_version, or *-trim kernel.
	hasFnOS := p.hasTrimDir || strings.Contains(lowerKernel, "-trim") || strings.Contains(strings.ToLower(p.issue), "fnos")
	if ver := parseFnOSVersion(p.issue, p.trimVersion); ver != "" || hasFnOS {
		if ver != "" {
			return "fnOS " + ver, "fnos"
		}
		return "fnOS", "fnos"
	}

	// 2. Synology DSM: /etc.defaults/VERSION contains productversion="7.2.1".
	if ver := parseKeyValueField(p.synologyVer, "productversion"); ver != "" {
		return "Synology DSM " + ver, "synology"
	}
	if strings.Contains(strings.ToLower(baseID+" "+baseName), "synology") {
		if baseName == "" {
			baseName = "Synology DSM"
		}
		return baseName, "synology"
	}

	// 3. Unraid: /etc/unraid-version contains version="6.12.10".
	if ver := parseKeyValueField(p.unraidVer, "version"); ver != "" {
		return "Unraid " + ver, "unraid"
	}

	// 4. Proxmox VE: Debian base + /etc/pve, /usr/bin/pveversion, or *-pve kernel.
	if p.hasPVE || strings.Contains(lowerKernel, "-pve") {
		return "Proxmox VE", "proxmox"
	}

	// 5. TrueNAS (SCALE / Community Edition): /etc/version starts with TrueNAS.
	if verLine := strings.TrimSpace(firstNonEmptyLine(p.etcVersion)); strings.HasPrefix(strings.ToLower(verLine), "truenas") {
		return verLine, "truenas"
	}

	// 6. QNAP QTS / QuTS hero: /etc/config/uLinux.conf.
	if p.qnapConf != "" {
		lowerConf := strings.ToLower(p.qnapConf)
		if strings.Contains(lowerConf, "qts") || strings.Contains(lowerConf, "qnap") {
			ver := parseINIField(p.qnapConf, "Version")
			if ver != "" {
				return "QNAP QTS " + ver, "qnap"
			}
			return "QNAP QTS", "qnap"
		}
	}

	// 7. Armbian: /etc/armbian-release (often has Debian/Ubuntu in /etc/os-release).
	if p.armbianRelease != "" {
		ver := parseKeyValueField(p.armbianRelease, "VERSION")
		if ver != "" {
			return "Armbian " + ver, "armbian"
		}
		return "Armbian", "armbian"
	}

	// 8. OpenWrt / ImmortalWrt: /etc/openwrt_release.
	if p.openwrtRelease != "" {
		desc := parseKeyValueField(p.openwrtRelease, "DISTRIB_DESCRIPTION")
		if desc == "" {
			desc = baseName
		}
		if desc == "" {
			desc = "OpenWrt"
		}
		return desc, "openwrt"
	}

	return baseName, baseID
}

func parseOSRelease(content string) (osName, osID string) {
	if strings.TrimSpace(content) == "" {
		return "", ""
	}
	var pretty, name, versionID, id, idLike string
	scanner := bufio.NewScanner(strings.NewReader(content))
	for scanner.Scan() {
		line := strings.TrimSpace(scanner.Text())
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		k, v, ok := strings.Cut(line, "=")
		if !ok {
			continue
		}
		v = strings.Trim(strings.TrimSpace(v), `"'`)
		switch strings.TrimSpace(k) {
		case "PRETTY_NAME":
			pretty = v
		case "NAME":
			name = v
		case "VERSION_ID":
			versionID = v
		case "ID":
			id = strings.ToLower(strings.TrimSpace(v))
		case "ID_LIKE":
			idLike = strings.ToLower(strings.TrimSpace(v))
		}
	}
	osName = pretty
	if osName == "" {
		osName = strings.TrimSpace(strings.TrimSpace(name) + " " + strings.TrimSpace(versionID))
	}
	if osName == "" {
		osName = id
	}
	osID = id
	if osID == "" && idLike != "" {
		if fields := strings.Fields(idLike); len(fields) > 0 {
			osID = fields[0]
		}
	}
	return osName, osID
}

func parseFnOSVersion(issue, trimVersion string) string {
	if v := strings.TrimSpace(firstNonEmptyLine(trimVersion)); v != "" {
		return v
	}
	lower := strings.ToLower(issue)
	idx := strings.Index(lower, "fnos")
	if idx < 0 {
		return ""
	}
	rest := strings.TrimSpace(issue[idx+len("fnos"):])
	if rest == "" {
		return ""
	}
	fields := strings.Fields(rest)
	if len(fields) == 0 {
		return ""
	}
	token := strings.Trim(fields[0], ",;()")
	if len(token) > 0 && (token[0] == 'v' || token[0] == 'V' || (token[0] >= '0' && token[0] <= '9')) {
		return token
	}
	return ""
}

func parseKeyValueField(content, key string) string {
	if strings.TrimSpace(content) == "" {
		return ""
	}
	scanner := bufio.NewScanner(strings.NewReader(content))
	for scanner.Scan() {
		line := strings.TrimSpace(scanner.Text())
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		k, v, ok := strings.Cut(line, "=")
		if !ok {
			continue
		}
		if strings.EqualFold(strings.TrimSpace(k), key) {
			return strings.Trim(strings.TrimSpace(v), `"'`)
		}
	}
	return ""
}

func parseINIField(content, key string) string {
	return parseKeyValueField(content, key)
}

func firstNonEmptyLine(s string) string {
	for _, line := range strings.Split(s, "\n") {
		if trimmed := strings.TrimSpace(line); trimmed != "" {
			return trimmed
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
