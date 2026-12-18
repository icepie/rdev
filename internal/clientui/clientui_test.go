package clientui

import (
	"strings"
	"testing"
)

func TestResolveLaunchMode(t *testing.T) {
	if ok, _ := ResolveLaunchMode(ModeFlags{HasGUIBuilt: false}); ok {
		t.Fatal("expected false when GUI not built")
	}
	if ok, reason := ResolveLaunchMode(ModeFlags{HasGUIBuilt: true, DisableGUI: true}); ok || !strings.Contains(reason, "--no-gui") {
		t.Fatalf("expected --no-gui fallback, got ok=%v reason=%q", ok, reason)
	}
	if ok, _ := ResolveLaunchMode(ModeFlags{HasGUIBuilt: true, EnvNoGUI: "1"}); ok {
		t.Fatal("expected RDEV_NO_GUI=1 to disable GUI")
	}
	if ok, _ := ResolveLaunchMode(ModeFlags{HasGUIBuilt: true, EnvGUI: "0"}); ok {
		t.Fatal("expected RDEV_GUI=0 to disable GUI")
	}
	if ok, _ := ResolveLaunchMode(ModeFlags{HasGUIBuilt: true, ForceGUI: true}); !ok {
		t.Fatal("expected ForceGUI to enable GUI")
	}
	if ok, _ := ResolveLaunchMode(ModeFlags{HasGUIBuilt: true, EnvGUI: "true"}); !ok {
		t.Fatal("expected RDEV_GUI=true to enable GUI")
	}
}

func TestParseSchemeURL(t *testing.T) {
	req, err := ParseSchemeURL("rdev://connect?server=tcp%3A%2F%2F1.2.3.4%3A8081%2Cwss%3A%2F%2Frdev.example.com&id=dev1&name=Lab&password=secret&auto=1")
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if req.Action != "connect" || req.ServerURL != "tcp://1.2.3.4:8081,wss://rdev.example.com" || req.ClientID != "dev1" || req.DisplayName != "Lab" || req.Password != "secret" || !req.AutoConnect {
		t.Fatalf("unexpected parsed request: %+v", req)
	}

	openReq, err := ParseSchemeURL("rdev://open")
	if err != nil || openReq.Action != "open" {
		t.Fatalf("expected open action, got %+v err=%v", openReq, err)
	}

	for _, bad := range []string{
		"http://example.com",
		"rdev://user@connect?server=ws://1.2.3.4:8080",
		"rdev://exec?server=ws://1.2.3.4:8080",
		"rdev://connect",
		"rdev://connect?server=javascript://alert(1)",
		"rdev://connect?server=ws://1.2.3.4:8080%20--shell%20/bin/sh",
	} {
		if _, err := ParseSchemeURL(bad); err == nil {
			t.Errorf("expected error for %q", bad)
		}
	}
}

func TestTrustedServers(t *testing.T) {
	var cfg SavedConfig
	RememberTrustedServer(&cfg, "wss://rdev.example.com")
	if !IsTrustedServer(cfg.TrustedServers, "wss://rdev.example.com") {
		t.Fatal("expected server to be trusted")
	}
	if IsTrustedServer(cfg.TrustedServers, "wss://evil.example.com") {
		t.Fatal("did not expect unknown server to be trusted")
	}
}

func TestLogRingBounds(t *testing.T) {
	ring := NewLogRing(3, nil)
	_, _ = ring.Write([]byte("line 1\nwarn: line 2\nerror: line 3\nline 4\n"))
	snap := ring.Snapshot()
	if len(snap) != 3 {
		t.Fatalf("expected 3 entries, got %d", len(snap))
	}
	if snap[0].Level != "WARN" || snap[1].Level != "ERROR" || snap[2].Text != "line 4" {
		t.Fatalf("unexpected log ring snapshot: %+v", snap)
	}
}
