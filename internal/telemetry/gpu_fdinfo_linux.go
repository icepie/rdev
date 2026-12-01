//go:build linux

package telemetry

import (
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"time"
)

type drmFdinfoKey struct {
	pdev   string
	client string
	engine string
}

type drmFdinfoPrev struct {
	ns     uint64
	cycles uint64
	total  uint64
	at     time.Time
}

type drmFdinfoSampler struct {
	mu   sync.Mutex
	prev map[drmFdinfoKey]drmFdinfoPrev
}

func newDRMFDInfoSampler() *drmFdinfoSampler {
	return &drmFdinfoSampler{
		prev: make(map[drmFdinfoKey]drmFdinfoPrev),
	}
}

// sample scans /proc/<pid>/fd -> /dev/dri/* and reads /proc/<pid>/fdinfo/<fd>
// to compute per-card (by PCI slot name) and per-PID GPU engine utilization %
// (Pulse §3.5c). Only readable user-accessible PIDs are inspected; unreadable
// entries are skipped silently.
func (s *drmFdinfoSampler) sample(wantPdevs map[string]bool) (cardPct map[string]float64, pidPct map[int32]float64) {
	if s == nil {
		return nil, nil
	}
	entries, err := os.ReadDir("/proc")
	if err != nil {
		return nil, nil
	}
	now := time.Now()
	type clientReading struct {
		pid int32
		rec drmFDInfoRecord
	}
	seenClient := make(map[string]bool)
	readings := make([]clientReading, 0, 32)

	for _, e := range entries {
		if !e.IsDir() {
			continue
		}
		pid64, err := strconv.ParseInt(e.Name(), 10, 32)
		if err != nil || pid64 <= 0 {
			continue
		}
		pid := int32(pid64)
		fdDir := filepath.Join("/proc", e.Name(), "fd")
		fds, err := os.ReadDir(fdDir)
		if err != nil {
			continue
		}
		for _, fd := range fds {
			target, err := os.Readlink(filepath.Join(fdDir, fd.Name()))
			if err != nil || !strings.HasPrefix(target, "/dev/dri/") {
				continue
			}
			raw, err := os.ReadFile(filepath.Join("/proc", e.Name(), "fdinfo", fd.Name()))
			if err != nil || len(raw) == 0 {
				continue
			}
			rec, ok := parseDRMFDInfo(string(raw))
			if !ok || rec.pdev == "" || len(rec.engines) == 0 {
				continue
			}
			if len(wantPdevs) > 0 && !wantPdevs[rec.pdev] {
				continue
			}
			dedupKey := rec.pdev + "|" + rec.clientID
			if rec.clientID != "" {
				if seenClient[dedupKey] {
					continue
				}
				seenClient[dedupKey] = true
			}
			readings = append(readings, clientReading{pid: pid, rec: rec})
		}
	}

	s.mu.Lock()
	defer s.mu.Unlock()
	if s.prev == nil {
		s.prev = make(map[drmFdinfoKey]drmFdinfoPrev)
	}

	nextKeys := make(map[drmFdinfoKey]struct{}, len(readings)*2)
	// Per (pdev, engine) sum across clients -> card usage takes max engine.
	engineSum := make(map[string]float64)
	enginePdev := make(map[string]string)
	pidEngineSum := make(map[int32]map[string]float64)

	for _, r := range readings {
		clientKey := r.rec.clientID
		if clientKey == "" {
			clientKey = strconv.Itoa(int(r.pid))
		}
		for engName, eng := range r.rec.engines {
			k := drmFdinfoKey{pdev: r.rec.pdev, client: clientKey, engine: engName}
			nextKeys[k] = struct{}{}
			if prev, ok := s.prev[k]; ok {
				dtNs := float64(now.Sub(prev.at).Nanoseconds())
				if dtNs > 50_000_000 {
					var busy float64
					if eng.ns > prev.ns {
						capFactor := float64(max(eng.capacity, 1))
						busy = clampPercent(float64(eng.ns-prev.ns) / (dtNs * capFactor) * 100.0)
					} else if eng.cycles > prev.cycles && eng.total > prev.total {
						busy = clampPercent(float64(eng.cycles-prev.cycles) / float64(eng.total-prev.total) * 100.0)
					}
					if busy > 0 {
						ek := r.rec.pdev + "|" + engName
						engineSum[ek] += busy
						enginePdev[ek] = r.rec.pdev
						if pidEngineSum[r.pid] == nil {
							pidEngineSum[r.pid] = make(map[string]float64)
						}
						pidEngineSum[r.pid][ek] += busy
					}
				}
			}
			s.prev[k] = drmFdinfoPrev{
				ns:     eng.ns,
				cycles: eng.cycles,
				total:  eng.total,
				at:     now,
			}
		}
	}

	// Prune stale keys from closed clients.
	for k := range s.prev {
		if _, alive := nextKeys[k]; !alive {
			delete(s.prev, k)
		}
	}

	if len(engineSum) > 0 {
		cardPct = make(map[string]float64)
		for ek, sum := range engineSum {
			pdev := enginePdev[ek]
			clamped := twoDecimals(clampPercent(sum))
			if clamped > cardPct[pdev] {
				cardPct[pdev] = clamped
			}
		}
	}
	if len(pidEngineSum) > 0 {
		pidPct = make(map[int32]float64)
		for pid, engs := range pidEngineSum {
			var best float64
			for _, v := range engs {
				if v > best {
					best = v
				}
			}
			if best >= 0.05 {
				pidPct[pid] = twoDecimals(clampPercent(best))
			}
		}
	}
	return cardPct, pidPct
}

func readDRMPCIAddress(devPath string) string {
	raw := readTextFile(filepath.Join(devPath, "uevent"))
	for _, line := range strings.Split(raw, "\n") {
		if strings.HasPrefix(line, "PCI_SLOT_NAME=") {
			return strings.TrimSpace(strings.TrimPrefix(line, "PCI_SLOT_NAME="))
		}
	}
	return ""
}
