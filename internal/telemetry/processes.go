package telemetry

import (
	"context"
	"fmt"
	"path/filepath"
	"sort"
	"strings"
	"time"

	"rdev/internal/protocol"

	"github.com/shirou/gopsutil/v4/process"
)

const (
	defaultProcessLimit = 300
	maxProcessLimit     = 500
	maxProcessIcons     = 96
	maxCommandPreview   = 200
	maxCommandFull      = 4096
	maxDetailChildren   = 128
	maxDetailConns      = 64
)

type procKey struct {
	pid       int32
	startTime int64
}

type procSample struct {
	cpuTimeSec float64
	diskRead   uint64
	diskWrite  uint64
	at         time.Time
}

type procCachedMeta struct {
	exe        string
	user       string
	restricted bool
}

// ProcessListResult bundles a tree-preserving process snapshot with deduplicated icons.
type ProcessListResult struct {
	Processes  []protocol.HostProcess
	Icons      map[string]string
	TotalCount int
	Restricted int
}

// TopProcesses returns up to limit running processes sorted by CPU% desc,
// then GPU% desc, then resident memory desc.
func (c *Collector) TopProcesses(ctx context.Context, limit int) []protocol.HostProcess {
	if limit <= 0 || limit > maxProcessLimit {
		limit = 20
	}
	res := c.CollectProcesses(ctx, limit)
	// Preserve legacy inline Icon field for direct TopProcesses callers.
	for i := range res.Processes {
		if res.Processes[i].Icon == "" && res.Processes[i].IconKey != "" {
			res.Processes[i].Icon = res.Icons[res.Processes[i].IconKey]
		}
	}
	return res.Processes
}

// CollectProcesses returns a Pulse-aligned process snapshot preserving parent-child
// hierarchies (ppid -> pid), per-process disk I/O rates, state, app/helper metadata,
// and deduplicated app icons.
func (c *Collector) CollectProcesses(ctx context.Context, limit int) ProcessListResult {
	if limit <= 0 || limit > maxProcessLimit {
		limit = defaultProcessLimit
	}
	if ctx == nil {
		ctx = context.Background()
	}
	ctx, cancel := context.WithTimeout(ctx, 5*time.Second)
	defer cancel()

	var gpuByPID map[int32]float64
	if c != nil && c.gpu != nil {
		gpuByPID = c.gpu.collectProcessGPU()
	}

	now := time.Now()
	prevSamples := c.snapshotProcSamples()

	var all []protocol.HostProcess
	var byPID map[int32]int
	restrictedCount := 0

	if platformAll, platformSamples, platformRestricted, ok := collectPlatformProcesses(ctx, c, gpuByPID, prevSamples, now); ok {
		all = platformAll
		restrictedCount = platformRestricted
		c.storeProcSamples(platformSamples)
		byPID = make(map[int32]int, len(all))
		for i := range all {
			byPID[all[i].PID] = i
		}
	} else {
		procs, err := process.ProcessesWithContext(ctx)
		if err != nil || len(procs) == 0 {
			return ProcessListResult{}
		}
		nextSamples := make(map[procKey]procSample, len(procs))
		all = make([]protocol.HostProcess, 0, len(procs))
		byPID = make(map[int32]int, len(procs))

		for _, p := range procs {
			if ctx.Err() != nil {
				break
			}
			row, sample, ok := collectOneProcess(ctx, p, gpuByPID[p.Pid], prevSamples, now, false)
			if !ok {
				restrictedCount++
				continue
			}
			if row.Restricted {
				restrictedCount++
			}
			if sample != nil {
				nextSamples[procKey{pid: row.PID, startTime: row.StartTime}] = *sample
			}
			byPID[row.PID] = len(all)
			all = append(all, row)
		}
		c.storeProcSamples(nextSamples)
	}

	totalCount := len(all)
	if totalCount == 0 {
		return ProcessListResult{Restricted: restrictedCount}
	}

	// Rank indices by activity so top active processes are always retained.
	order := make([]int, totalCount)
	for i := range order {
		order[i] = i
	}
	sort.Slice(order, func(a, b int) bool {
		return compareHostProcess(all[order[a]], all[order[b]])
	})

	selected := make(map[int32]bool, minInt(totalCount, limit))
	if totalCount <= limit {
		for i := range all {
			selected[all[i].PID] = true
		}
	} else {
		// Seed with top active processes.
		for _, idx := range order[:limit] {
			selected[all[idx].PID] = true
		}
		// Build children map so direct children of top active parents stay visible.
		childrenOf := make(map[int32][]int32)
		for i := range all {
			if all[i].PPID > 0 && all[i].PPID != all[i].PID {
				childrenOf[all[i].PPID] = append(childrenOf[all[i].PPID], all[i].PID)
			}
		}
		hardCap := limit + 80
		// Preserve ancestor chains for every selected process.
		initialPIDs := make([]int32, 0, len(selected))
		for pid := range selected {
			initialPIDs = append(initialPIDs, pid)
		}
		for _, pid := range initialPIDs {
			cur := pid
			for depth := 0; depth < 16; depth++ {
				idx, ok := byPID[cur]
				if !ok {
					break
				}
				ppid := all[idx].PPID
				if ppid <= 0 || ppid == cur {
					break
				}
				if _, exists := byPID[ppid]; !exists {
					break
				}
				if !selected[ppid] && len(selected) < hardCap {
					selected[ppid] = true
				}
				cur = ppid
			}
		}
		// Preserve direct children of the top 30 active parents up to hardCap.
		topParents := minInt(30, len(order))
		for _, idx := range order[:topParents] {
			if len(selected) >= hardCap {
				break
			}
			for _, childPID := range childrenOf[all[idx].PID] {
				if len(selected) >= hardCap {
					break
				}
				selected[childPID] = true
			}
		}
	}

	out := make([]protocol.HostProcess, 0, len(selected))
	for _, idx := range order {
		if !selected[all[idx].PID] {
			continue
		}
		out = append(out, all[idx])
	}

	// Enrich selected processes (e.g. Windows exe/user via PROCESS_QUERY_LIMITED_INFORMATION)
	// before computing icon keys and extracting icons.
	enrichSelectedPlatformProcesses(ctx, c, out)
	if restrictedCount == 0 {
		for i := range out {
			if out[i].Restricted {
				restrictedCount++
			}
		}
	}

	icons := make(map[string]string)
	resolvedKeys := make(map[string]bool)
	iconDeadline := time.Now().Add(2500 * time.Millisecond)

	for i := range out {
		key := processIconKey(out[i].Name, out[i].AppName, out[i].Exe)
		if key != "" {
			if !resolvedKeys[key] && len(resolvedKeys) < maxProcessIcons && time.Now().Before(iconDeadline) {
				resolvedKeys[key] = true
				if icon := resolveProcessIcon(out[i].Name, out[i].Exe); icon != "" {
					icons[key] = icon
				}
			}
			if _, ok := icons[key]; ok {
				out[i].IconKey = key
			}
		}
	}

	if len(icons) == 0 {
		icons = nil
	}
	return ProcessListResult{
		Processes:  out,
		Icons:      icons,
		TotalCount: totalCount,
		Restricted: restrictedCount,
	}
}

// ProcessDetail collects a deep Pulse-aligned snapshot for a single PID on demand.
func (c *Collector) ProcessDetail(ctx context.Context, pid int32) (*protocol.HostProcessDetail, map[string]string, error) {
	if pid <= 0 {
		return nil, nil, fmt.Errorf("invalid pid: %d", pid)
	}
	if ctx == nil {
		ctx = context.Background()
	}
	ctx, cancel := context.WithTimeout(ctx, 5*time.Second)
	defer cancel()

	p, err := process.NewProcessWithContext(ctx, pid)
	if err != nil {
		return nil, nil, fmt.Errorf("process %d not found: %w", pid, err)
	}

	var gpuByPID map[int32]float64
	if c != nil && c.gpu != nil {
		gpuByPID = c.gpu.collectProcessGPU()
	}

	now := time.Now()
	prevSamples := c.snapshotProcSamples()
	row, sample, ok := collectOneProcess(ctx, p, gpuByPID[pid], prevSamples, now, true)
	if !ok {
		return nil, nil, fmt.Errorf("process %d is no longer available", pid)
	}
	if sample != nil {
		c.updateOneProcSample(procKey{pid: row.PID, startTime: row.StartTime}, *sample)
	}

	icons := make(map[string]string)
	attachIcon := func(hp *protocol.HostProcess) {
		if hp == nil {
			return
		}
		key := processIconKey(hp.Name, hp.AppName, hp.Exe)
		if key == "" {
			return
		}
		if _, exists := icons[key]; !exists {
			if icon := resolveProcessIcon(hp.Name, hp.Exe); icon != "" {
				icons[key] = icon
			}
		}
		if _, exists := icons[key]; exists {
			hp.IconKey = key
		}
	}
	attachIcon(&row)

	cmdFull, _ := p.CmdlineWithContext(ctx)
	if len(cmdFull) > maxCommandFull {
		cmdFull = cmdFull[:maxCommandFull] + "…"
	}
	cwd, _ := p.CwdWithContext(ctx)

	var memVMS uint64
	if mi, err := p.MemoryInfoWithContext(ctx); err == nil && mi != nil {
		memVMS = mi.VMS
	}

	var diskReadTotal, diskWriteTotal uint64
	if ioStat, err := p.IOCountersWithContext(ctx); err == nil && ioStat != nil {
		diskReadTotal = ioStat.ReadBytes
		diskWriteTotal = ioStat.WriteBytes
	}

	openFDs := 0
	if n, err := p.NumFDsWithContext(ctx); err == nil && n > 0 {
		openFDs = int(n)
	}

	var parentRow *protocol.HostProcess
	if row.PPID > 0 && row.PPID != row.PID {
		if pp, err := process.NewProcessWithContext(ctx, row.PPID); err == nil {
			if prow, _, pok := collectOneProcess(ctx, pp, gpuByPID[row.PPID], prevSamples, now, false); pok {
				attachIcon(&prow)
				parentRow = &prow
			}
		}
	}

	// Scan direct children of pid.
	var children []protocol.HostProcess
	for _, childPID := range findDirectChildPIDs(ctx, pid) {
		if ctx.Err() != nil {
			break
		}
		cp, err := process.NewProcessWithContext(ctx, childPID)
		if err != nil {
			continue
		}
		if crow, _, cok := collectOneProcess(ctx, cp, gpuByPID[childPID], prevSamples, now, false); cok {
			attachIcon(&crow)
			children = append(children, crow)
		}
	}
	sort.Slice(children, func(i, j int) bool {
		return compareHostProcess(children[i], children[j])
	})
	if len(children) > maxDetailChildren {
		children = children[:maxDetailChildren]
	}

	ports, conns, fdFallback := collectProcessConnections(ctx, pid)
	if openFDs == 0 && fdFallback > 0 {
		openFDs = fdFallback
	}
	if len(conns) > maxDetailConns {
		conns = conns[:maxDetailConns]
	}
	awakeReasons := collectProcessAwakeReasons(ctx, pid)

	detail := &protocol.HostProcessDetail{
		Process:        row,
		CommandFull:    cmdFull,
		Cwd:            cwd,
		Parent:         parentRow,
		Children:       children,
		MemVMS:         memVMS,
		DiskReadTotal:  diskReadTotal,
		DiskWriteTotal: diskWriteTotal,
		OpenFDs:        openFDs,
		Ports:          ports,
		Connections:    conns,
		AwakeReasons:   awakeReasons,
	}
	if len(icons) == 0 {
		icons = nil
	}
	return detail, icons, nil
}

func collectOneProcess(
	ctx context.Context,
	p *process.Process,
	gpuPct float64,
	prevSamples map[procKey]procSample,
	now time.Time,
	deep bool,
) (protocol.HostProcess, *procSample, bool) {
	name, err := p.NameWithContext(ctx)
	if err != nil || strings.TrimSpace(name) == "" {
		return protocol.HostProcess{}, nil, false
	}
	ppid, _ := p.PpidWithContext(ctx)
	createMs, _ := p.CreateTimeWithContext(ctx)
	startTime := createMs / 1000

	var cpuTimeSec float64
	if times, err := p.TimesWithContext(ctx); err == nil && times != nil {
		cpuTimeSec = times.User + times.System
	}

	cpuPct, _ := p.CPUPercentWithContext(ctx)
	memPct, _ := p.MemoryPercentWithContext(ctx)
	var rss uint64
	if mi, err := p.MemoryInfoWithContext(ctx); err == nil && mi != nil {
		rss = mi.RSS
	}
	recordProcessMemoryHint(name, rss)

	threads, _ := p.NumThreadsWithContext(ctx)
	niceVal, _ := p.NiceWithContext(ctx)
	user, userErr := p.UsernameWithContext(ctx)
	cmd, cmdErr := p.CmdlineWithContext(ctx)
	exe, exeErr := p.ExeWithContext(ctx)

	var state string
	if statuses, err := p.StatusWithContext(ctx); err == nil && len(statuses) > 0 {
		state = normalizeProcessState(statuses[0])
	}

	var diskRead, diskWrite uint64
	var diskReadBps, diskWriteBps uint64
	hasIO := false
	if ioStat, err := p.IOCountersWithContext(ctx); err == nil && ioStat != nil {
		diskRead = ioStat.ReadBytes
		diskWrite = ioStat.WriteBytes
		hasIO = true
	}

	key := procKey{pid: p.Pid, startTime: startTime}
	var sample *procSample
	if cpuTimeSec > 0 || hasIO {
		sample = &procSample{
			cpuTimeSec: cpuTimeSec,
			diskRead:   diskRead,
			diskWrite:  diskWrite,
			at:         now,
		}
		if prev, ok := prevSamples[key]; ok {
			dt := now.Sub(prev.at).Seconds()
			if dt >= 0.25 && dt <= 120 {
				if cpuPct == 0 && cpuTimeSec > prev.cpuTimeSec {
					cpuPct = ((cpuTimeSec - prev.cpuTimeSec) / dt) * 100.0
				}
				if hasIO && diskRead >= prev.diskRead {
					diskReadBps = uint64(float64(diskRead-prev.diskRead) / dt)
				}
				if hasIO && diskWrite >= prev.diskWrite {
					diskWriteBps = uint64(float64(diskWrite-prev.diskWrite) / dt)
				}
			}
		}
	}

	appName, isHelper := classifyProcessApp(name, exe, cmd)

	cmdPreview := cmd
	if len(cmdPreview) > maxCommandPreview {
		cmdPreview = cmdPreview[:maxCommandPreview] + "…"
	}

	restricted := exeErr != nil && cmdErr != nil && userErr != nil && !deep

	return protocol.HostProcess{
		PID:          p.Pid,
		PPID:         ppid,
		Name:         name,
		AppName:      appName,
		IsHelper:     isHelper,
		State:        state,
		User:         user,
		CPUPct:       twoDecimals(cpuPct),
		CPUTimeSec:   twoDecimals(cpuTimeSec),
		GPUPct:       twoDecimals(gpuPct),
		MemBytes:     rss,
		MemPct:       twoDecimals(float64(memPct)),
		DiskReadBps:  diskReadBps,
		DiskWriteBps: diskWriteBps,
		Threads:      int(threads),
		Nice:         niceVal,
		StartTime:    startTime,
		Exe:          exe,
		Command:      cmdPreview,
		Restricted:   restricted,
	}, sample, true
}

func (c *Collector) snapshotProcSamples() map[procKey]procSample {
	if c == nil {
		return nil
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if len(c.procSamples) == 0 {
		return nil
	}
	cp := make(map[procKey]procSample, len(c.procSamples))
	for k, v := range c.procSamples {
		cp[k] = v
	}
	return cp
}

func (c *Collector) storeProcSamples(next map[procKey]procSample) {
	if c == nil || len(next) == 0 {
		return
	}
	c.mu.Lock()
	c.procSamples = next
	c.mu.Unlock()
}

func (c *Collector) snapshotProcMeta() map[procKey]procCachedMeta {
	if c == nil {
		return nil
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if len(c.procMeta) == 0 {
		return nil
	}
	cp := make(map[procKey]procCachedMeta, len(c.procMeta))
	for k, v := range c.procMeta {
		cp[k] = v
	}
	return cp
}

func (c *Collector) storeProcMeta(next map[procKey]procCachedMeta) {
	if c == nil || len(next) == 0 {
		return
	}
	c.mu.Lock()
	c.procMeta = next
	c.mu.Unlock()
}

func (c *Collector) updateOneProcSample(key procKey, s procSample) {
	if c == nil {
		return
	}
	c.mu.Lock()
	if c.procSamples == nil {
		c.procSamples = make(map[procKey]procSample)
	}
	c.procSamples[key] = s
	c.mu.Unlock()
}

func compareHostProcess(a, b protocol.HostProcess) bool {
	if a.CPUPct != b.CPUPct {
		return a.CPUPct > b.CPUPct
	}
	if a.GPUPct != b.GPUPct {
		return a.GPUPct > b.GPUPct
	}
	if a.MemBytes != b.MemBytes {
		return a.MemBytes > b.MemBytes
	}
	aIO := a.DiskReadBps + a.DiskWriteBps
	bIO := b.DiskReadBps + b.DiskWriteBps
	if aIO != bIO {
		return aIO > bIO
	}
	return a.PID < b.PID
}

func normalizeProcessState(raw string) string {
	switch strings.ToLower(strings.TrimSpace(raw)) {
	case "r", "running", "run":
		return "Running"
	case "s", "sleep", "sleeping", "i", "idle", "w":
		return "Sleeping"
	case "d", "disk-sleep", "wait", "uninterruptible":
		return "Disk"
	case "t", "stop", "stopped", "tracing-stop":
		return "Stopped"
	case "z", "zombie", "dead":
		return "Zombie"
	default:
		if raw == "" {
			return ""
		}
		return raw
	}
}

// classifyProcessApp extracts an app display name (macOS .app bundle) and detects
// helper/renderer/XPC child processes across macOS, Linux, and Windows.
func classifyProcessApp(name, exe, cmd string) (appName string, isHelper bool) {
	normExe := strings.ReplaceAll(exe, `\`, "/")
	lowerExe := strings.ToLower(normExe)
	lowerName := strings.ToLower(name)
	lowerCmd := strings.ToLower(cmd)

	// macOS .app bundle detection: pick the outermost Foo.app name; mark nested
	// .app or .xpc bundles as helpers (Pulse §4.8).
	if idx := strings.Index(lowerExe, ".app/"); idx > 0 {
		prefix := normExe[:idx]
		base := filepath.Base(prefix)
		if base != "" && base != "." && base != "/" {
			appName = base
		}
		rest := lowerExe[idx+5:]
		if strings.Contains(rest, ".app/") || strings.Contains(rest, ".xpc/") {
			isHelper = true
		}
	} else if strings.Contains(lowerExe, ".xpc/") {
		isHelper = true
	}

	if strings.Contains(lowerName, "helper") ||
		strings.Contains(lowerName, "renderer") ||
		strings.Contains(lowerName, "crashpad") ||
		strings.Contains(lowerName, "webcontent") ||
		strings.Contains(lowerCmd, "--type=renderer") ||
		strings.Contains(lowerCmd, "--type=gpu-process") ||
		strings.Contains(lowerCmd, "--type=utility") ||
		strings.Contains(lowerCmd, "--type=zygote") ||
		strings.Contains(lowerCmd, "--type=crashpad-handler") ||
		strings.Contains(lowerCmd, "--type=broker") {
		isHelper = true
	}

	return appName, isHelper
}

func processIconKey(name, appName, exe string) string {
	if exe != "" {
		return "exe:" + strings.ToLower(exe)
	}
	if appName != "" {
		return "app:" + strings.ToLower(appName)
	}
	if name != "" {
		return "name:" + strings.ToLower(name)
	}
	return ""
}

func minInt(a, b int) int {
	if a < b {
		return a
	}
	return b
}
