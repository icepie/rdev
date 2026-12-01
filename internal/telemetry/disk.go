package telemetry

import (
	"runtime"
	"sort"
	"strings"
	"time"

	"rdev/internal/protocol"

	"github.com/shirou/gopsutil/v4/disk"
)

var ignoredFSTypes = map[string]struct{}{
	"autofs":      {},
	"binfmt_misc": {},
	"bpf":         {},
	"cgroup":      {},
	"cgroup2":     {},
	"configfs":    {},
	"debugfs":     {},
	"devfs":       {},
	"devpts":      {},
	"devtmpfs":    {},
	"efivarfs":    {},
	"fuse.lxcfs":  {},
	"fuse.portal": {},
	"fusectl":     {},
	"hugetlbfs":   {},
	"iso9660":     {},
	"mqueue":      {},
	"nsfs":        {},
	"overlay":     {},
	"proc":        {},
	"pstore":      {},
	"ramfs":       {},
	"rpc_pipefs":  {},
	"securityfs":  {},
	"selinuxfs":   {},
	"squashfs":    {},
	"sysfs":       {},
	"tmpfs":       {},
	"tracefs":     {},
	"udf":         {},
	"vfat":        {},
}

func shouldSkipPartition(p disk.PartitionStat) bool {
	fs := strings.ToLower(strings.TrimSpace(p.Fstype))
	if _, skip := ignoredFSTypes[fs]; skip {
		return true
	}
	mp := p.Mountpoint
	if mp == "" {
		return true
	}
	if runtime.GOOS == "linux" {
		if strings.HasPrefix(mp, "/snap/") ||
			strings.HasPrefix(mp, "/boot/efi") ||
			strings.HasPrefix(mp, "/run/") ||
			strings.HasPrefix(mp, "/sys/") ||
			strings.HasPrefix(mp, "/proc/") ||
			strings.HasPrefix(mp, "/dev/") ||
			strings.HasPrefix(mp, "/var/lib/docker/") ||
			strings.HasPrefix(mp, "/var/lib/containerd/") {
			return true
		}
	}
	if runtime.GOOS == "darwin" {
		if strings.HasPrefix(mp, "/System/Volumes/") && mp != "/System/Volumes/Data" {
			return true
		}
		if strings.HasPrefix(mp, "/dev") {
			return true
		}
	}
	return false
}

func isRootMount(mp string) bool {
	if runtime.GOOS == "windows" {
		u := strings.ToUpper(mp)
		return u == "C:" || u == `C:\`
	}
	return mp == "/" || mp == "/System/Volumes/Data"
}

func (c *Collector) collectDisk(intervalKey int, detail bool, now time.Time, out *protocol.HostMetrics) {
	parts, err := disk.Partitions(false)
	if err == nil && len(parts) > 0 {
		seenDevice := make(map[string]struct{}, len(parts))
		disks := make([]protocol.HostDiskMetric, 0, len(parts))
		var rootFound bool

		for _, p := range parts {
			if shouldSkipPartition(p) {
				continue
			}
			// Deduplicate bind mounts pointing to the same block device (keep first/root).
			devKey := p.Device
			if devKey != "" && devKey != "none" {
				if _, dup := seenDevice[devKey]; dup && !isRootMount(p.Mountpoint) {
					continue
				}
				seenDevice[devKey] = struct{}{}
			}
			usage, uErr := disk.Usage(p.Mountpoint)
			if uErr != nil || usage == nil || usage.Total == 0 {
				continue
			}
			pct := twoDecimals(clampPercent(usage.UsedPercent))
			dm := protocol.HostDiskMetric{
				Mountpoint: p.Mountpoint,
				Device:     p.Device,
				FSType:     p.Fstype,
				Total:      usage.Total,
				Used:       usage.Used,
				Pct:        pct,
			}
			disks = append(disks, dm)
			if isRootMount(p.Mountpoint) && !rootFound {
				rootFound = true
				out.DiskTotal = usage.Total
				out.DiskUsed = usage.Used
				out.DiskPct = pct
			}
		}

		// Fall back to the largest volume if root mount wasn't matched.
		if !rootFound && len(disks) > 0 {
			best := disks[0]
			for _, d := range disks[1:] {
				if d.Total > best.Total {
					best = d
				}
			}
			out.DiskTotal = best.Total
			out.DiskUsed = best.Used
			out.DiskPct = best.Pct
		}

		if detail && len(disks) > 0 {
			sort.Slice(disks, func(i, j int) bool {
				if isRootMount(disks[i].Mountpoint) != isRootMount(disks[j].Mountpoint) {
					return isRootMount(disks[i].Mountpoint)
				}
				return disks[i].Mountpoint < disks[j].Mountpoint
			})
			out.Disks = disks
		}
	}

	// Disk I/O throughput (delta bytes/sec per interval key).
	ioMap, err := disk.IOCounters()
	if err != nil || len(ioMap) == 0 {
		return
	}
	c.mu.Lock()
	prevMap, ok := c.lastDiskIO[intervalKey]
	if !ok {
		prevMap, ok = c.lastDiskIO[DefaultIntervalKey]
	}
	nextMap := make(map[string]diskCounterSample, len(ioMap))
	var totalReadBps, totalWriteBps uint64
	var totalReadOps, totalWriteOps float64
	for name, st := range ioMap {
		nextMap[name] = diskCounterSample{
			readBytes:  st.ReadBytes,
			writeBytes: st.WriteBytes,
			readCount:  st.ReadCount,
			writeCount: st.WriteCount,
			at:         now,
		}
		if !ok || skipDiskIOCounter(name) {
			continue
		}
		if prev, exists := prevMap[name]; exists {
			elapsed := now.Sub(prev.at).Seconds()
			if elapsed > 0.05 {
				totalReadBps += uint64(float64(saturatingSub(st.ReadBytes, prev.readBytes)) / elapsed)
				totalWriteBps += uint64(float64(saturatingSub(st.WriteBytes, prev.writeBytes)) / elapsed)
				totalReadOps += float64(saturatingSub(st.ReadCount, prev.readCount)) / elapsed
				totalWriteOps += float64(saturatingSub(st.WriteCount, prev.writeCount)) / elapsed
			}
		}
	}
	c.lastDiskIO[intervalKey] = nextMap
	c.mu.Unlock()

	out.DiskReadBps = totalReadBps
	out.DiskWriteBps = totalWriteBps
	if totalReadOps > 0 {
		out.DiskReadOps = twoDecimals(totalReadOps)
	}
	if totalWriteOps > 0 {
		out.DiskWriteOps = twoDecimals(totalWriteOps)
	}
}

// skipDiskIOCounter avoids double-counting Linux partition entries (e.g. sda1,
// nvme0n1p1) when the parent whole-disk counter is also present, and ignores
// loop/ram pseudo-devices.
func skipDiskIOCounter(name string) bool {
	if runtime.GOOS != "linux" {
		return false
	}
	if strings.HasPrefix(name, "loop") || strings.HasPrefix(name, "ram") || strings.HasPrefix(name, "zram") {
		return true
	}
	if strings.HasPrefix(name, "nvme") && strings.Contains(name, "p") {
		idx := strings.LastIndex(name, "p")
		if idx > 0 && idx < len(name)-1 && name[idx+1] >= '0' && name[idx+1] <= '9' {
			return true
		}
	}
	if (strings.HasPrefix(name, "sd") || strings.HasPrefix(name, "vd") || strings.HasPrefix(name, "xvd") || strings.HasPrefix(name, "hd")) && len(name) > 3 {
		last := name[len(name)-1]
		if last >= '0' && last <= '9' {
			return true
		}
	}
	return false
}
