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
// then GPU% desc, then resident memory desc. Intended for on-demand inspect requests only.
func (c *Collector) TopProcesses(ctx context.Context, limit int) []protocol.HostProcess {
	if limit <= 0 || limit > 50 {
		limit = 20
	}
	if ctx == nil {
		ctx = context.Background()
	}
	ctx, cancel := context.WithTimeout(ctx, 4*time.Second)
	defer cancel()

	var gpuByPID map[int32]float64
	if c != nil && c.gpu != nil {
		gpuByPID = c.gpu.collectProcessGPU()
	}

	procs, err := process.ProcessesWithContext(ctx)
	if err != nil || len(procs) == 0 {
		return nil
	}

	type procRow struct {
		row  protocol.HostProcess
		proc *process.Process
	}
	rows := make([]procRow, 0, len(procs))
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
		recordProcessMemoryHint(name, rss)
		threads, _ := p.NumThreadsWithContext(ctx)
		user, _ := p.UsernameWithContext(ctx)
		cmd, _ := p.CmdlineWithContext(ctx)
		if len(cmd) > 200 {
			cmd = cmd[:200] + "…"
		}
		rows = append(rows, procRow{
			row: protocol.HostProcess{
				PID:      p.Pid,
				Name:     name,
				User:     user,
				CPUPct:   twoDecimals(cpuPct),
				GPUPct:   gpuByPID[p.Pid],
				MemBytes: rss,
				MemPct:   twoDecimals(float64(memPct)),
				Threads:  int(threads),
				Command:  cmd,
			},
			proc: p,
		})
	}
	sort.Slice(rows, func(i, j int) bool {
		if rows[i].row.CPUPct != rows[j].row.CPUPct {
			return rows[i].row.CPUPct > rows[j].row.CPUPct
		}
		if rows[i].row.GPUPct != rows[j].row.GPUPct {
			return rows[i].row.GPUPct > rows[j].row.GPUPct
		}
		if rows[i].row.MemBytes != rows[j].row.MemBytes {
			return rows[i].row.MemBytes > rows[j].row.MemBytes
		}
		return rows[i].row.PID < rows[j].row.PID
	})
	if len(rows) > limit {
		rows = rows[:limit]
	}

	out := make([]protocol.HostProcess, len(rows))
	for i, item := range rows {
		r := item.row
		if ctx.Err() == nil && item.proc != nil {
			exe, _ := item.proc.ExeWithContext(ctx)
			if icon := resolveProcessIcon(r.Name, exe); icon != "" {
				r.Icon = icon
			}
		}
		out[i] = r
	}
	return out
}
