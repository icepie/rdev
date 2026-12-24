package server

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func TestHandleClientDownloadsAPI(t *testing.T) {
	srv := &Server{
		TCPPort: "8081",
		KCPPort: "8082",
	}
	req := httptest.NewRequest(http.MethodGet, "https://rdev.example.com/api/client-downloads", nil)
	req.Header.Set("X-Forwarded-Proto", "https")
	rec := httptest.NewRecorder()

	srv.HandleClientDownloadsAPI(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("expected 200, got %d", rec.Code)
	}
	var body clientDownloadsResponse
	if err := json.Unmarshal(rec.Body.Bytes(), &body); err != nil {
		t.Fatalf("decode response: %v", err)
	}
	if body.SchemePrefix != "rdev://connect" {
		t.Fatalf("unexpected scheme prefix: %q", body.SchemePrefix)
	}
	wantServer := "tcp://rdev.example.com:8081,kcp://rdev.example.com:8082,wss://rdev.example.com"
	if body.ConnectServer != wantServer {
		t.Fatalf("connectServer = %q, want %q", body.ConnectServer, wantServer)
	}
	if len(body.Items) < 10 {
		t.Fatalf("expected desktop & mobile download items, got %d", len(body.Items))
	}
	nxAssets := map[string]bool{}
	for _, item := range body.Items {
		if !strings.HasPrefix(item.ProxyURL, "/download-release-proxy?asset=") {
			t.Errorf("unexpected proxyUrl for %s: %s", item.ID, item.ProxyURL)
		}
		if item.Flavor == "nx" {
			nxAssets[item.Asset] = true
		}
	}
	for _, asset := range []string{
		"rdev-native-linux-amd64",
		"rdev-native-windows-amd64.exe",
		"rdev-native-darwin-arm64",
	} {
		if !nxAssets[asset] {
			t.Errorf("missing NX downloadable asset %q", asset)
		}
	}
}

func TestHandleClientDownloadsPublicServerOverride(t *testing.T) {
	srv := &Server{
		PublicServer: "wss://pub.example.com",
	}
	req := httptest.NewRequest(http.MethodGet, "http://127.0.0.1:8080/api/client-downloads", nil)
	rec := httptest.NewRecorder()
	srv.HandleClientDownloadsAPI(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("expected 200, got %d", rec.Code)
	}
	var body clientDownloadsResponse
	_ = json.Unmarshal(rec.Body.Bytes(), &body)
	if body.ConnectServer != "wss://pub.example.com" {
		t.Fatalf("expected public server override, got %q", body.ConnectServer)
	}
}
