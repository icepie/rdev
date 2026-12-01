package telemetry

import (
	"context"
	"os"
	"testing"
)

func TestParseProcNetTableAndInhibitor(t *testing.T) {
	rawTCP := `  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode
   0: 0100007F:1F90 00000000:0000 0A 00000000:00000000 00:00000000 00000000  1000        0 424242 1 0000000000000000 100 0 0 10 0
   1: 0100007F:C350 0100007F:1F90 01 00000000:00000000 00:00000000 00000000  1000        0 999999 1 0000000000000000 100 0 0 10 0
`
	inodes := map[uint64]struct{}{424242: {}, 999999: {}}
	conns, ports := parseProcNetTable("tcp", rawTCP, inodes)
	if len(conns) != 2 {
		t.Fatalf("expected 2 connections, got %d: %+v", len(conns), conns)
	}
	if len(ports) != 1 || ports[0] != 8080 {
		t.Fatalf("expected listening port [8080], got %v", ports)
	}
	if conns[0].LocalAddr != "127.0.0.1:8080" || conns[0].State != "LISTEN" || conns[0].RemoteAddr != "" {
		t.Fatalf("unexpected listen conn: %+v", conns[0])
	}
	if conns[1].LocalAddr != "127.0.0.1:50000" || conns[1].RemoteAddr != "127.0.0.1:8080" || conns[1].State != "ESTABLISHED" {
		t.Fatalf("unexpected established conn: %+v", conns[1])
	}

	inhibit := "WHO=Chrome\nWHAT=sleep:idle\nWHY=Video playback\nPID=12345\n"
	if got := parseSystemdInhibitor(inhibit, 12345); got != "sleep:idle: Video playback" {
		t.Fatalf("unexpected inhibitor reason: %q", got)
	}
	if got := parseSystemdInhibitor(inhibit, 999); got != "" {
		t.Fatalf("expected empty inhibitor for other pid, got %q", got)
	}
}

func TestParseLsofAndPmset(t *testing.T) {
	lsof := `COMMAND   PID USER   FD   TYPE             DEVICE SIZE/OFF NODE NAME
rdev-serv 123 user    5u  IPv4 0x1234567890abcdef      0t0  TCP 127.0.0.1:8080 (LISTEN)
rdev-serv 123 user    6u  IPv6 0x1234567890abcde0      0t0  TCP [::1]:8080->[::1]:54321 (ESTABLISHED)
`
	conns, ports := parseLsofConnections(lsof)
	if len(conns) != 2 || len(ports) != 1 || ports[0] != 8080 {
		t.Fatalf("unexpected lsof parse: conns=%+v ports=%v", conns, ports)
	}
	if conns[1].Proto != "tcp6" || conns[1].RemoteAddr != "[::1]:54321" || conns[1].State != "ESTABLISHED" {
		t.Fatalf("unexpected ipv6 lsof conn: %+v", conns[1])
	}

	pmset := `Listed by owning process:
   pid 123(caffeinate): [0x0000000100000123] 00:12:34 PreventUserIdleSystemSleep named: "Active remote desktop"
   pid 999(other): [0x0000000100000999] 00:01:00 PreventSystemSleep named: "Other"
`
	reasons := parsePmsetAssertions(pmset, 123)
	if len(reasons) != 1 || reasons[0] != "PreventUserIdleSystemSleep: Active remote desktop" {
		t.Fatalf("unexpected pmset reasons: %v", reasons)
	}
}

func TestClassifyProcessApp(t *testing.T) {
	app, helper := classifyProcessApp(
		"Google Chrome Helper (Renderer)",
		"/Applications/Google Chrome.app/Contents/Frameworks/Google Chrome Framework.framework/Versions/130/Helpers/Google Chrome Helper (Renderer).app/Contents/MacOS/Google Chrome Helper (Renderer)",
		"--type=renderer",
	)
	if app != "Google Chrome" || !helper {
		t.Fatalf("expected app=Google Chrome helper=true, got app=%q helper=%v", app, helper)
	}
}

func TestCollectProcessesAndSelfDetail(t *testing.T) {
	c := NewCollector()
	res := c.CollectProcesses(context.Background(), 100)
	if len(res.Processes) == 0 || res.TotalCount == 0 {
		t.Fatalf("expected non-empty processes, got %+v", res)
	}

	selfPID := int32(os.Getpid())
	detail, _, err := c.ProcessDetail(context.Background(), selfPID)
	if err != nil {
		t.Fatalf("ProcessDetail(self) failed: %v", err)
	}
	if detail.Process.PID != selfPID || detail.Process.Name == "" {
		t.Fatalf("unexpected self detail: %+v", detail.Process)
	}
	if detail.Cwd == "" {
		t.Fatalf("expected non-empty cwd for self process")
	}
}
