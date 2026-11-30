package telemetry

import (
	"context"
	"testing"
	"time"

	"github.com/shirou/gopsutil/v4/cpu"
	"github.com/shirou/gopsutil/v4/disk"
)

func TestCalculateCPUBusy(t *testing.T) {
	t1 := cpu.TimesStat{User: 100, System: 50, Idle: 850}
	t2 := cpu.TimesStat{User: 130, System: 70, Idle: 900}
	// total delta = 100, busy delta = 50 => 50%
	got := calculateCPUBusy(t1, t2)
	if got < 49.9 || got > 50.1 {
		t.Fatalf("calculateCPUBusy = %v, want 50", got)
	}
	// Counter reset/wrap returns 0 instead of negative/NaN.
	if wrapped := calculateCPUBusy(t2, t1); wrapped != 0 {
		t.Fatalf("wrapped calculateCPUBusy = %v, want 0", wrapped)
	}
}

func TestFiltersSkipPseudoDevices(t *testing.T) {
	if !shouldSkipPartition(disk.PartitionStat{Fstype: "tmpfs", Mountpoint: "/run"}) {
		t.Fatal("expected tmpfs to be skipped")
	}
	if !shouldSkipPartition(disk.PartitionStat{Fstype: "overlay", Mountpoint: "/var/lib/docker/overlay2/abc"}) {
		t.Fatal("expected overlay to be skipped")
	}
	if shouldSkipPartition(disk.PartitionStat{Fstype: "ext4", Mountpoint: "/"}) {
		t.Fatal("expected root ext4 partition not to be skipped")
	}
	for _, nic := range []string{"lo", "veth1234", "docker0", "br-abcdef"} {
		if !skipNetworkInterface(nic) {
			t.Fatalf("expected %s to be skipped", nic)
		}
	}
	if skipNetworkInterface("eth0") {
		t.Fatal("expected eth0 not to be skipped")
	}
}

func TestCollectorProfileAndLiveSample(t *testing.T) {
	c := NewCollector()
	p := c.Profile()
	if p == nil || p.OS == "" || p.Arch == "" || p.CPUThreads <= 0 || p.MemoryTotal == 0 {
		t.Fatalf("incomplete profile: %+v", p)
	}
	time.Sleep(80 * time.Millisecond)
	m := c.Collect(LiveIntervalKey, true)
	if m == nil || m.TS == 0 || m.MemTotal == 0 {
		t.Fatalf("incomplete metrics: %+v", m)
	}
	if m.CPU < 0 || m.CPU > 100 || m.MemPct < 0 || m.MemPct > 100 {
		t.Fatalf("out-of-range percentages: cpu=%v mem=%v", m.CPU, m.MemPct)
	}
	procs := c.TopProcesses(context.Background(), 5)
	if len(procs) == 0 {
		t.Fatal("expected at least one running process")
	}
}
