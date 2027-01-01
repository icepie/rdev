package server

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"testing"
	"time"

	"rdev/internal/protocol"
)

type stubUpdateTransport struct {
	onText func(msg *protocol.Message)
}

func (t *stubUpdateTransport) WriteJSON(data []byte) error {
	if t.onText != nil {
		var msg protocol.Message
		if err := json.Unmarshal(data, &msg); err == nil {
			t.onText(&msg)
		}
	}
	return nil
}

func (t *stubUpdateTransport) WriteBinary(data []byte) error { return nil }
func (t *stubUpdateTransport) WritePing(data []byte) error   { return nil }
func (t *stubUpdateTransport) Close(reason string) error     { return nil }
func (t *stubUpdateTransport) RemoteAddr() string            { return "127.0.0.1:12345" }

func TestHandleClientUpdateAndroidLegacyAndModern(t *testing.T) {
	srv := NewServer()
	srv.releaseLatestTag = "v0.2.159"
	srv.releaseLatestAt = time.Now()

	androidClient := &ClientConn{
		ID:          "android-1",
		OS:          "android",
		Version:     "android/0.2.158",
		ConnectedAt: time.Now(),
		Sessions:    make(map[string]*ProxySession),
		Forwards:    make(map[string]*ProxyForward),
	}
	legacyClient := &ClientConn{
		ID:            "legacy-1",
		OS:            "linux",
		Version:       "tailremote/0.2.157",
		CanSelfUpdate: false,
		ConnectedAt:   time.Now(),
		Sessions:      make(map[string]*ProxySession),
		Forwards:      make(map[string]*ProxyForward),
	}

	var receivedUpdate *protocol.Message
	modernClient := &ClientConn{
		ID:            "modern-1",
		OS:            "linux",
		Version:       "go/v0.2.158",
		CanSelfUpdate: true,
		ConnectedAt:   time.Now(),
		Sessions:      make(map[string]*ProxySession),
		Forwards:      make(map[string]*ProxyForward),
	}
	modernClient.Transport = &stubUpdateTransport{
		onText: func(msg *protocol.Message) {
			if msg.Type == protocol.MsgClientUpdate {
				receivedUpdate = msg
				go srv.handleClientUpdateResult(modernClient, &protocol.Message{
					Type:      protocol.MsgClientUpdateResult,
					RequestID: msg.RequestID,
					ClientUpdateResult: &protocol.ClientUpdateResult{
						Status:         "updating",
						CurrentVersion: "tailremote/0.2.158",
						TargetVersion:  "v0.2.159",
						Message:        "update applied, restarting client",
					},
				})
			}
		},
	}

	srv.mu.Lock()
	srv.clients[androidClient.ID] = androidClient
	srv.clients[legacyClient.ID] = legacyClient
	srv.clients[modernClient.ID] = modernClient
	srv.mu.Unlock()

	postUpdate := func(device string) (int, protocol.ClientUpdateResult) {
		body, _ := json.Marshal(map[string]string{"device": device})
		req := httptest.NewRequest(http.MethodPost, "https://rdev.example.com/api/clients/update", bytes.NewReader(body))
		req.Header.Set("Origin", "https://rdev.example.com")
		rec := httptest.NewRecorder()
		srv.HandleClientUpdate(rec, req)
		var out protocol.ClientUpdateResult
		_ = json.Unmarshal(rec.Body.Bytes(), &out)
		return rec.Code, out
	}

	// 1. Android returns unsupported + APK download URL
	code, res := postUpdate("android-1")
	if code != http.StatusOK || res.Status != "unsupported" || res.DownloadURL == "" {
		t.Fatalf("android update = (%d, %+v)", code, res)
	}

	// 2. Legacy client returns legacy_unsupported immediately
	code, res = postUpdate("legacy-1")
	if code != http.StatusOK || res.Status != "legacy_unsupported" || res.TargetVersion != "v0.2.159" || res.CurrentVersion != "nx/0.2.157" {
		t.Fatalf("legacy update = (%d, %+v)", code, res)
	}

	// 3. Modern client round-trips MsgClientUpdate -> MsgClientUpdateResult
	code, res = postUpdate("modern-1")
	if code != http.StatusOK || res.Status != "updating" || res.TargetVersion != "v0.2.159" || res.CurrentVersion != "nx/0.2.158" {
		t.Fatalf("modern update = (%d, %+v)", code, res)
	}
	if receivedUpdate == nil || receivedUpdate.UpdateServerURL != "https://rdev.example.com" {
		t.Fatalf("unexpected received MsgClientUpdate: %+v", receivedUpdate)
	}
}

func TestNativeClientVersionConvertsLegacyPrefixWithoutCapabilities(t *testing.T) {
	client := &ClientConn{Version: "tailremote/0.2.157"}
	if got := nativeClientVersion(client); got != "nx/0.2.157" {
		t.Fatalf("converted version = %q", got)
	}
}

func TestHandleClientUpdateFlavorSwitching(t *testing.T) {
	srv := NewServer()
	srv.releaseLatestTag = "v0.2.204"
	srv.releaseLatestAt = time.Now()

	oldModern := &ClientConn{
		ID:              "go-old",
		OS:              "linux",
		Version:         "go/v0.2.203",
		CanSelfUpdate:   true,
		CanSwitchFlavor: false,
		ConnectedAt:     time.Now(),
		Sessions:        make(map[string]*ProxySession),
		Forwards:        make(map[string]*ProxyForward),
	}

	var receivedUpdate *protocol.Message
	switchable := &ClientConn{
		ID:              "go-new",
		OS:              "linux",
		Version:         "go/v0.2.204",
		CanSelfUpdate:   true,
		CanSwitchFlavor: true,
		ConnectedAt:     time.Now(),
		Sessions:        make(map[string]*ProxySession),
		Forwards:        make(map[string]*ProxyForward),
		Telemetry: &deviceTelemetry{
			profile: &protocol.HostProfile{Arch: "arm64", ClientFlavor: "go"},
		},
	}
	switchable.Transport = &stubUpdateTransport{
		onText: func(msg *protocol.Message) {
			if msg.Type == protocol.MsgClientUpdate {
				receivedUpdate = msg
				go srv.handleClientUpdateResult(switchable, &protocol.Message{
					Type:      protocol.MsgClientUpdateResult,
					RequestID: msg.RequestID,
					ClientUpdateResult: &protocol.ClientUpdateResult{
						Status:         "updating",
						CurrentVersion: "v0.2.204",
						TargetVersion:  "v0.2.204",
						TargetFlavor:   msg.UpdateFlavor,
						Message:        "switched client to rust (v0.2.204), restarting",
					},
				})
			}
		},
	}

	srv.mu.Lock()
	srv.clients[oldModern.ID] = oldModern
	srv.clients[switchable.ID] = switchable
	srv.mu.Unlock()

	post := func(payload map[string]string) (int, protocol.ClientUpdateResult) {
		body, _ := json.Marshal(payload)
		req := httptest.NewRequest(http.MethodPost, "https://rdev.example.com/api/clients/update", bytes.NewReader(body))
		req.Header.Set("Origin", "https://rdev.example.com")
		rec := httptest.NewRecorder()
		srv.HandleClientUpdate(rec, req)
		var out protocol.ClientUpdateResult
		_ = json.Unmarshal(rec.Body.Bytes(), &out)
		return rec.Code, out
	}

	// 1. Invalid flavor -> 400
	if code, res := post(map[string]string{"device": "go-new", "flavor": "ruby"}); code != http.StatusBadRequest || res.Status != "error" {
		t.Fatalf("invalid flavor = (%d, %+v)", code, res)
	}

	// 2. Old client without CanSwitchFlavor -> unsupported
	if code, res := post(map[string]string{"device": "go-old", "flavor": "rs"}); code != http.StatusOK || res.Status != "unsupported" {
		t.Fatalf("old client switch = (%d, %+v)", code, res)
	}

	// 3. Unsupported platform flavor (linux/arm64 -> nx) -> unsupported
	if code, res := post(map[string]string{"device": "go-new", "flavor": "nx"}); code != http.StatusOK || res.Status != "unsupported" {
		t.Fatalf("linux/arm64 nx switch = (%d, %+v)", code, res)
	}

	// 4. Valid switch (go -> rs alias normalized to rust) -> forwards UpdateFlavor="rust"
	code, res := post(map[string]string{"device": "go-new", "flavor": "rs"})
	if code != http.StatusOK || res.Status != "updating" || res.TargetFlavor != "rust" {
		t.Fatalf("valid switch = (%d, %+v)", code, res)
	}
	if receivedUpdate == nil || receivedUpdate.UpdateFlavor != "rust" {
		t.Fatalf("expected UpdateFlavor=rust, got %+v", receivedUpdate)
	}

	// 5. Musl Linux (OpenWrt/Alpine) only offers "go" flavor
	openwrtClient := &ClientConn{
		ID:      "openwrt-1",
		OS:      "linux",
		Version: "go/v0.2.205",
		Telemetry: &deviceTelemetry{
			profile: &protocol.HostProfile{Arch: "x86_64", OSID: "openwrt", ClientFlavor: "go"},
		},
	}
	gotFlavors := availableClientFlavors(openwrtClient)
	if len(gotFlavors) != 1 || gotFlavors[0] != "go" {
		t.Fatalf("openwrt availableClientFlavors = %v, want [go]", gotFlavors)
	}
}
