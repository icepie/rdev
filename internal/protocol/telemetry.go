package protocol

import "math"

// HostGPUInfo describes a static GPU device detected on the host.
type HostGPUInfo struct {
	ID         string  `json:"id,omitempty"`
	Name       string  `json:"name"`
	MemTotalMB float64 `json:"memTotalMB,omitempty"`
	Cores      int     `json:"cores,omitempty"`
}

// HostProfile is the static/slow-changing host details snapshot (analogous to
// Beszel's system.Details). Sent once after registration and on manual refresh.
type HostProfile struct {
	CollectedAt  string        `json:"collectedAt,omitempty"`
	Hostname     string        `json:"hostname,omitempty"`
	ClientFlavor string        `json:"clientFlavor,omitempty"` // "go" | "rust" | "android"
	OS           string        `json:"os,omitempty"`           // canonical GOOS: linux/darwin/windows/android/freebsd
	OSName       string        `json:"osName,omitempty"`       // e.g. "Ubuntu 24.04.1 LTS", "fnOS 0.8.45", "macOS 15.2"
	OSID         string        `json:"osId,omitempty"`         // e.g. "ubuntu", "fnos", "proxmox", "synology"
	Kernel       string        `json:"kernel,omitempty"`
	Arch         string        `json:"arch,omitempty"`
	HostModel    string        `json:"hostModel,omitempty"`
	CPUModel     string        `json:"cpuModel,omitempty"`
	CPUCores     int           `json:"cpuCores,omitempty"`
	CPUThreads   int           `json:"cpuThreads,omitempty"`
	CPUSockets   int           `json:"cpuSockets,omitempty"`
	MemoryTotal  uint64        `json:"memoryTotal,omitempty"`
	SwapTotal    uint64        `json:"swapTotal,omitempty"`
	BootTime     uint64        `json:"bootTime,omitempty"`
	Timezone     string        `json:"timezone,omitempty"`
	LocalIPs     []string      `json:"localIps,omitempty"`
	GPUs         []HostGPUInfo `json:"gpus,omitempty"`
}

// HostDiskMetric reports space usage and optional I/O throughput for one mount.
type HostDiskMetric struct {
	Mountpoint string  `json:"mountpoint"`
	Device     string  `json:"device,omitempty"`
	FSType     string  `json:"fsType,omitempty"`
	Total      uint64  `json:"total"`
	Used       uint64  `json:"used"`
	Pct        float64 `json:"pct"`
	ReadBps    uint64  `json:"readBps,omitempty"`
	WriteBps   uint64  `json:"writeBps,omitempty"`
}

// HostNetMetric reports per-interface addresses and throughput counters.
type HostNetMetric struct {
	Name    string   `json:"name"`
	Addrs   []string `json:"addrs,omitempty"`
	RxBps   uint64   `json:"rxBps,omitempty"`
	TxBps   uint64   `json:"txBps,omitempty"`
	TotalRx uint64   `json:"totalRx,omitempty"`
	TotalTx uint64   `json:"totalTx,omitempty"`
}

// HostGPUMetric reports live telemetry for a single GPU (Beszel GPUData model
// extended with per-engine/core metrics).
type HostGPUMetric struct {
	ID          string  `json:"id"`
	Name        string  `json:"name"`
	UsagePct    float64 `json:"usagePct"`
	RendererPct float64 `json:"rendererPct,omitempty"`
	TilerPct    float64 `json:"tilerPct,omitempty"`
	EncPct      float64 `json:"encPct,omitempty"`
	DecPct      float64 `json:"decPct,omitempty"`
	Cores       int     `json:"cores,omitempty"`
	MemUsedMB   float64 `json:"memUsedMB,omitempty"`
	MemTotalMB  float64 `json:"memTotalMB,omitempty"`
	TempC       float64 `json:"tempC,omitempty"`
	PowerW      float64 `json:"powerW,omitempty"`
}

// HostBattery carries rich battery telemetry when a system battery is present.
type HostBattery struct {
	Percent        float64 `json:"percent"`
	State          string  `json:"state,omitempty"`
	OnAC           bool    `json:"onAC,omitempty"`
	Charging       bool    `json:"charging,omitempty"`
	Full           bool    `json:"full,omitempty"`
	Cycles         int     `json:"cycles,omitempty"`
	HealthPct      float64 `json:"healthPct,omitempty"` // 0..100
	Condition      string  `json:"condition,omitempty"` // "Normal" | "Service Recommended"
	TempC          float64 `json:"tempC,omitempty"`
	VoltageV       float64 `json:"voltageV,omitempty"`
	AmperageA      float64 `json:"amperageA,omitempty"`
	PowerW         float64 `json:"powerW,omitempty"` // signed: negative = discharging
	TimeToEmptySec int64   `json:"timeToEmptySec,omitempty"`
	TimeToFullSec  int64   `json:"timeToFullSec,omitempty"`
	AdapterWatts   int     `json:"adapterWatts,omitempty"`
	AdapterName    string  `json:"adapterName,omitempty"`
}

// HostMetrics is one time-series sample of host telemetry (analogous to
// Beszel's system.Stats).
type HostMetrics struct {
	TS               int64              `json:"ts"` // unix milliseconds
	UptimeSec        uint64             `json:"uptimeSec,omitempty"`
	CPU              float64            `json:"cpu"`
	CPUBreakdown     []float64          `json:"cpuBreakdown,omitempty"` // [user, system, iowait, steal, idle, irq, softirq, nice]
	CPUPerCore       []uint8            `json:"cpuPerCore,omitempty"`
	LoadAvg          [3]float64         `json:"loadAvg,omitempty"`
	HasLoadAvg       bool               `json:"hasLoadAvg,omitempty"`
	MemTotal         uint64             `json:"memTotal"`
	MemUsed          uint64             `json:"memUsed"`
	MemBuffCache     uint64             `json:"memBuffCache,omitempty"`
	MemWired         uint64             `json:"memWired,omitempty"`
	MemCompressed    uint64             `json:"memCompressed,omitempty"`
	MemPressure      float64            `json:"memPressure,omitempty"`      // 0..100
	MemPressureLevel int                `json:"memPressureLevel,omitempty"` // 0=normal, 1=warn, 2=critical
	MemPct           float64            `json:"memPct"`
	SwapTotal        uint64             `json:"swapTotal,omitempty"`
	SwapUsed         uint64             `json:"swapUsed,omitempty"`
	DiskTotal        uint64             `json:"diskTotal,omitempty"`
	DiskUsed         uint64             `json:"diskUsed,omitempty"`
	DiskPct          float64            `json:"diskPct,omitempty"`
	DiskReadBps      uint64             `json:"diskReadBps,omitempty"`
	DiskWriteBps     uint64             `json:"diskWriteBps,omitempty"`
	DiskReadOps      float64            `json:"diskReadOps,omitempty"`
	DiskWriteOps     float64            `json:"diskWriteOps,omitempty"`
	Disks            []HostDiskMetric   `json:"disks,omitempty"`
	NetRxBps         uint64             `json:"netRxBps,omitempty"`
	NetTxBps         uint64             `json:"netTxBps,omitempty"`
	NetRxTotal       uint64             `json:"netRxTotal,omitempty"`
	NetTxTotal       uint64             `json:"netTxTotal,omitempty"`
	NetIfaces        []HostNetMetric    `json:"netIfaces,omitempty"`
	Temperatures     map[string]float64 `json:"temperatures,omitempty"`
	BatteryPct       *float64           `json:"batteryPct,omitempty"`
	BatteryState     string             `json:"batteryState,omitempty"`
	Battery          *HostBattery       `json:"battery,omitempty"`
	PowerW           float64            `json:"powerW,omitempty"`
	GPUs             []HostGPUMetric    `json:"gpus,omitempty"`
	ClientRSS        uint64             `json:"clientRss,omitempty"`
}

// MetricsSummary is the compact per-device summary embedded on /api/clients
// (analogous to Beszel's system.Info for the All Systems table).
type MetricsSummary struct {
	TS           int64    `json:"ts"`
	UptimeSec    uint64   `json:"uptimeSec,omitempty"`
	CPU          float64  `json:"cpu"`
	MemPct       float64  `json:"memPct"`
	DiskPct      float64  `json:"diskPct"`
	NetRxBps     uint64   `json:"netRxBps,omitempty"`
	NetTxBps     uint64   `json:"netTxBps,omitempty"`
	Load1        *float64 `json:"load1,omitempty"`
	TempMax      *float64 `json:"tempMax,omitempty"`
	BatteryPct   *float64 `json:"batteryPct,omitempty"`
	BatteryState string   `json:"batteryState,omitempty"`
	GpuPct       *float64 `json:"gpuPct,omitempty"`
	PowerW       *float64 `json:"powerW,omitempty"`
	OSName       string   `json:"osName,omitempty"`
	OSID         string   `json:"osId,omitempty"`
	Arch         string   `json:"arch,omitempty"`
	ClientFlavor string   `json:"clientFlavor,omitempty"`
}

// HostProcess is one row in the on-demand processes tree/table.
type HostProcess struct {
	PID          int32   `json:"pid"`
	PPID         int32   `json:"ppid,omitempty"`
	Name         string  `json:"name"`
	AppName      string  `json:"appName,omitempty"`
	IsHelper     bool    `json:"isHelper,omitempty"`
	State        string  `json:"state,omitempty"` // "Running"|"Sleeping"|"Disk"|"Stopped"|"Zombie"
	User         string  `json:"user,omitempty"`
	CPUPct       float64 `json:"cpuPct"`
	CPUTimeSec   float64 `json:"cpuTimeSec,omitempty"`
	GPUPct       float64 `json:"gpuPct,omitempty"`
	MemBytes     uint64  `json:"memBytes"`
	MemPct       float64 `json:"memPct"`
	DiskReadBps  uint64  `json:"diskReadBps,omitempty"`
	DiskWriteBps uint64  `json:"diskWriteBps,omitempty"`
	Threads      int     `json:"threads,omitempty"`
	Nice         int32   `json:"nice,omitempty"`
	StartTime    int64   `json:"startTime,omitempty"` // unix seconds
	Exe          string  `json:"exe,omitempty"`
	Icon         string  `json:"icon,omitempty"`    // legacy inline data URI
	IconKey      string  `json:"iconKey,omitempty"` // deduplicated key in HostInspectResult.Icons
	Command      string  `json:"command,omitempty"` // preview (<=200 chars)
	Restricted   bool    `json:"restricted,omitempty"`
}

// HostProcessConnection describes a listening socket or active TCP/UDP connection
// owned by a single inspected process.
type HostProcessConnection struct {
	Proto      string `json:"proto"`                // "tcp"|"tcp6"|"udp"|"udp6"
	LocalAddr  string `json:"localAddr"`            // ip:port
	RemoteAddr string `json:"remoteAddr,omitempty"` // ip:port
	State      string `json:"state,omitempty"`      // "LISTEN"|"ESTABLISHED"|...
}

// HostProcessDetail carries an on-demand single-PID deep inspection snapshot.
type HostProcessDetail struct {
	Process        HostProcess             `json:"process"`
	CommandFull    string                  `json:"commandFull,omitempty"`
	Cwd            string                  `json:"cwd,omitempty"`
	Parent         *HostProcess            `json:"parent,omitempty"`
	Children       []HostProcess           `json:"children,omitempty"`
	MemVMS         uint64                  `json:"memVms,omitempty"`
	DiskReadTotal  uint64                  `json:"diskReadTotal,omitempty"`
	DiskWriteTotal uint64                  `json:"diskWriteTotal,omitempty"`
	OpenFDs        int                     `json:"openFds,omitempty"`
	Ports          []int                   `json:"ports,omitempty"`
	Connections    []HostProcessConnection `json:"connections,omitempty"`
	AwakeReasons   []string                `json:"awakeReasons,omitempty"`
	PowerW         float64                 `json:"powerW,omitempty"`
	WakeupsPerSec  float64                 `json:"wakeupsPerSec,omitempty"`
}

// HostInspectResult carries an on-demand host_inspect response.
type HostInspectResult struct {
	Action        string             `json:"action"` // "profile" | "processes" | "process_detail"
	Profile       *HostProfile       `json:"profile,omitempty"`
	Processes     []HostProcess      `json:"processes,omitempty"`
	Icons         map[string]string  `json:"icons,omitempty"` // iconKey -> data URI
	TotalCount    int                `json:"totalCount,omitempty"`
	Restricted    int                `json:"restricted,omitempty"`
	ProcessDetail *HostProcessDetail `json:"processDetail,omitempty"`
	Error         string             `json:"error,omitempty"`
}

// SummarizeMetrics distills a full HostMetrics + optional HostProfile into the
// compact table summary used by /api/clients.
func SummarizeMetrics(m *HostMetrics, p *HostProfile) *MetricsSummary {
	if m == nil {
		return nil
	}
	s := &MetricsSummary{
		TS:           m.TS,
		UptimeSec:    m.UptimeSec,
		CPU:          m.CPU,
		MemPct:       m.MemPct,
		DiskPct:      m.DiskPct,
		NetRxBps:     m.NetRxBps,
		NetTxBps:     m.NetTxBps,
		BatteryState: m.BatteryState,
	}
	if m.HasLoadAvg {
		v := m.LoadAvg[0]
		s.Load1 = &v
	}
	if m.BatteryPct != nil {
		v := *m.BatteryPct
		s.BatteryPct = &v
	}
	if len(m.Temperatures) > 0 {
		maxT := math.Inf(-1)
		for _, t := range m.Temperatures {
			if t > maxT && t > 0 && t < 200 {
				maxT = t
			}
		}
		if !math.IsInf(maxT, -1) {
			s.TempMax = &maxT
		}
	}
	if len(m.GPUs) > 0 {
		maxG := 0.0
		for _, g := range m.GPUs {
			if g.UsagePct > maxG {
				maxG = g.UsagePct
			}
		}
		s.GpuPct = &maxG
	}
	if m.PowerW > 0 {
		v := m.PowerW
		s.PowerW = &v
	}
	if p != nil {
		s.OSName = p.OSName
		s.OSID = p.OSID
		s.Arch = p.Arch
		s.ClientFlavor = p.ClientFlavor
	}
	return s
}
