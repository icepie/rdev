package telemetry

import (
	"context"
	"sort"
	"strings"
	"time"

	"rdev/internal/protocol"

	"github.com/shirou/gopsutil/v4/process"
)

// TopProcesses returns up to limit running processes sorted by CPU% desc,
// then resident memory desc. Intended for on-demand inspect requests only.
func (c *Collector) TopProcesses(ctx context.Context, limit int) []protocol.HostProcess {
	if limit <= 0 || limit > 50 {
		limit = 20
	}
	if ctx == nil {
		ctx = context.Background()
	}
	ctx, cancel := context.WithTimeout(ctx, 4*time.Second)
	defer cancel()

	procs, err := process.ProcessesWithContext(ctx)
	if err != nil || len(procs) == 0 {
		return nil
	}
	rows := make([]protocol.HostProcess, 0, len(procs))
	for _, p := range procs {
		if ctx.Err() != nil {
			break
		}
		name, err := p.NameWithContext(ctx)
		if err != nil || strings.TrimSpace(name) == "" {
			continue
		}
		cpuPct, _ := p.CPUPercentWithContext(ctx)
		memPct, _ := p.MemoryPercentWithContext(ctx)
		var rss uint64
		if mi, err := p.MemoryInfoWithContext(ctx); err == nil && mi != nil {
			rss = mi.RSS
		}
		user, _ := p.UsernameWithContext(ctx)
		cmd, _ := p.CmdlineWithContext(ctx)
		if len(cmd) > 200 {
			cmd = cmd[:200] + "…"
		}
		rows = append(rows, protocol.HostProcess{
			PID:      p.Pid,
			Name:     name,
			User:     user,
			CPUPct:   twoDecimals(cpuPct),
			MemBytes: rss,
			MemPct:   twoDecimals(float64(memPct)),
			Command:  cmd,
		})
	}
	sort.Slice(rows, func(i, j int) bool {
		if rows[i].CPUPct != rows[j].CPUPct {
			return rows[i].CPUPct > rows[j].CPUPct
		}
		if rows[i].MemBytes != rows[j].MemBytes {
			return rows[i].MemBytes > rows[j].MemBytes
		}
		return rows[i].PID < rows[j].PID
	})
	if len(rows) > limit {
		rows = rows[:limit]
	}
	return rows
}
