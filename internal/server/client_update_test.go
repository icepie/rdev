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
