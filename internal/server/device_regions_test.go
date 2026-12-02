package server

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"testing"
	"time"
)

func TestDeviceRegionAutoAndManualOverridePersistence(t *testing.T) {
	dataDir := t.TempDir()
	srv := NewServer()
	srv.DataDir = dataDir
	srv.AdminToken = "test-secret"
	srv.InitGeoIP()

	pubClient := &ClientConn{
		ID:             "node-cn",
		DisplayName:    "Beijing Node",
		DeviceIdentity: "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
		RemoteIP:       "114.114.114.114",
		Geo:            srv.lookupClientGeo("114.114.114.114"),
		ConnectedAt:    time.Now(),
	}
	lanClient := &ClientConn{
		ID:          "node-lan",
		DisplayName: "Office NAS",
		RemoteIP:    "192.168.1.44",
		Geo:         srv.lookupClientGeo("192.168.1.44"),
		ConnectedAt: time.Now(),
	}
	srv.mu.Lock()
	srv.clients[pubClient.ID] = pubClient
	srv.clients[lanClient.ID] = lanClient
	srv.mu.Unlock()

	// Verify /api/clients exposes auto-detected GeoIP & LAN regions.
	req := httptest.NewRequest(http.MethodGet, "/api/clients?token=test-secret", nil)
	rec := httptest.NewRecorder()
	srv.HandleAPI(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("GET /api/clients status = %d", rec.Code)
	}
	var list []struct {
		ID     string        `json:"id"`
		Region *DeviceRegion `json:"region"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &list); err != nil {
		t.Fatalf("unmarshal /api/clients: %v", err)
	}
	byID := map[string]*DeviceRegion{}
	for _, item := range list {
		byID[item.ID] = item.Region
	}
	if byID["node-cn"] == nil || byID["node-cn"].CountryCode != "CN" || byID["node-cn"].Source != "geoip" {
		t.Fatalf("node-cn region = %+v, want CN geoip", byID["node-cn"])
	}
	if byID["node-lan"] == nil || byID["node-lan"].CountryCode != "LAN" || byID["node-lan"].Source != "lan" {
		t.Fatalf("node-lan region = %+v, want LAN lan", byID["node-lan"])
	}

	// Unauthenticated PUT must be rejected.
	unauth := httptest.NewRequest(http.MethodPut, "/api/clients/region", bytes.NewBufferString(`{"deviceId":"node-cn","countryCode":"HK"}`))
	unauthRec := httptest.NewRecorder()
	srv.HandleClientRegionAPI(unauthRec, unauth)
	if unauthRec.Code != http.StatusUnauthorized {
		t.Fatalf("unauth PUT status = %d, want 401", unauthRec.Code)
	}

	// Invalid country code must return 400.
	badReq := httptest.NewRequest(http.MethodPut, "/api/clients/region?token=test-secret", bytes.NewBufferString(`{"deviceId":"node-cn","countryCode":"INVALID"}`))
	badRec := httptest.NewRecorder()
	srv.HandleClientRegionAPI(badRec, badReq)
	if badRec.Code != http.StatusBadRequest {
		t.Fatalf("invalid countryCode status = %d, want 400", badRec.Code)
	}

	// Apply manual override with countryCode + custom label.
	putBody := `{"deviceId":"node-cn","countryCode":"hk","label":"香港 · CMI"}`
	putReq := httptest.NewRequest(http.MethodPut, "/api/clients/region?token=test-secret", bytes.NewBufferString(putBody))
	putRec := httptest.NewRecorder()
	srv.HandleClientRegionAPI(putRec, putReq)
	if putRec.Code != http.StatusOK {
		t.Fatalf("PUT /api/clients/region status = %d body=%s", putRec.Code, putRec.Body.String())
	}
	var putResp struct {
		DeviceID string        `json:"deviceId"`
		Region   *DeviceRegion `json:"region"`
	}
	if err := json.Unmarshal(putRec.Body.Bytes(), &putResp); err != nil {
		t.Fatalf("unmarshal PUT resp: %v", err)
	}
	if putResp.Region == nil || putResp.Region.CountryCode != "HK" || putResp.Region.Label != "香港 · CMI" || putResp.Region.Source != "manual" {
		t.Fatalf("manual region = %+v", putResp.Region)
	}

	// Simulate server restart and verify override survives under DeviceIdentity even if ClientID changes.
	srv2 := NewServer()
	srv2.DataDir = dataDir
	srv2.AdminToken = "test-secret"
	reconnected := &ClientConn{
		ID:             "node-cn-renamed",
		DeviceIdentity: pubClient.DeviceIdentity,
		RemoteIP:       "114.114.114.114",
		Geo:            srv2.lookupClientGeo("114.114.114.114"),
		ConnectedAt:    time.Now(),
	}
	srv2.mu.Lock()
	srv2.clients[reconnected.ID] = reconnected
	srv2.mu.Unlock()

	resolved := srv2.resolveClientRegion(reconnected)
	if resolved == nil || resolved.CountryCode != "HK" || resolved.Label != "香港 · CMI" || resolved.Source != "manual" {
		t.Fatalf("persisted region after restart = %+v", resolved)
	}

	// Verify /api/telemetry includes resolved region.
	telReq := httptest.NewRequest(http.MethodGet, "/api/telemetry?device=node-cn-renamed&token=test-secret", nil)
	telRec := httptest.NewRecorder()
	srv2.HandleDeviceTelemetry(telRec, telReq)
	if telRec.Code != http.StatusOK {
		t.Fatalf("GET /api/telemetry status = %d", telRec.Code)
	}
	var telResp struct {
		Region *DeviceRegion `json:"region"`
	}
	if err := json.Unmarshal(telRec.Body.Bytes(), &telResp); err != nil {
		t.Fatalf("unmarshal telemetry: %v", err)
	}
	if telResp.Region == nil || telResp.Region.CountryCode != "HK" {
		t.Fatalf("telemetry region = %+v, want HK", telResp.Region)
	}

	// Clear override and confirm fallback to automatic GeoIP.
	clearReq := httptest.NewRequest(http.MethodPut, "/api/clients/region?token=test-secret", bytes.NewBufferString(`{"deviceId":"node-cn-renamed","clear":true}`))
	clearRec := httptest.NewRecorder()
	srv2.HandleClientRegionAPI(clearRec, clearReq)
	if clearRec.Code != http.StatusOK {
		t.Fatalf("clear PUT status = %d", clearRec.Code)
	}
	afterClear := srv2.resolveClientRegion(reconnected)
	if afterClear == nil || afterClear.CountryCode != "CN" || afterClear.Label != "" || afterClear.Source != "geoip" {
		t.Fatalf("region after clear = %+v, want CN geoip", afterClear)
	}
}

func TestRequestClientIPCloudflareHeader(t *testing.T) {
	req := httptest.NewRequest(http.MethodGet, "/ws", nil)
	req.RemoteAddr = "127.0.0.1:45678"
	req.Header.Set("CF-Connecting-IP", "8.8.8.8")
	req.Header.Set("X-Forwarded-For", "1.1.1.1")
	if got := requestClientIP(req); got != "8.8.8.8" {
		t.Fatalf("requestClientIP = %q, want 8.8.8.8", got)
	}

	// Untrusted non-loopback peer must ignore CF-Connecting-IP.
	direct := httptest.NewRequest(http.MethodGet, "/ws", nil)
	direct.RemoteAddr = "203.0.113.10:45678"
	direct.Header.Set("CF-Connecting-IP", "8.8.8.8")
	if got := requestClientIP(direct); got != "203.0.113.10" {
		t.Fatalf("direct requestClientIP = %q, want 203.0.113.10", got)
	}
}
