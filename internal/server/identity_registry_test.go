package server

import (
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestIdentityEnrollmentProofRestartAndRevocation(t *testing.T) {
	dir := t.TempDir()
	s := NewServer()
	s.DataDir = dir
	identity := strings.Repeat("1", 64)
	proof := strings.Repeat("2", 64)
	assigned, _, _, err := s.authenticateRegistration(identity, "device", proof)
	if err != nil || assigned != "device" {
		t.Fatalf("enrollment = %q, %v", assigned, err)
	}
	if _, _, _, err := s.authenticateRegistration(identity, "device", strings.Repeat("3", 64)); err == nil {
		t.Fatal("forged reconnect proof accepted")
	}
	newServer := NewServer()
	newServer.DataDir = dir
	assigned, _, resumed, err := newServer.authenticateRegistration(identity, "renamed", proof)
	if err != nil || !resumed || assigned != "device" {
		t.Fatalf("reconnect after restart = %q, %v, %v", assigned, resumed, err)
	}
	newServer.AdminToken = "admin"
	req := httptest.NewRequest(http.MethodPost, "/api/identity/revoke", strings.NewReader(`{"deviceIdentity":"`+identity+`"}`))
	req.Header.Set("Authorization", "Bearer admin")
	res := httptest.NewRecorder()
	newServer.HandleIdentityAPI(res, req)
	if res.Code != http.StatusNoContent {
		t.Fatalf("revoke status = %d: %s", res.Code, res.Body.String())
	}
	if _, _, _, err := newServer.authenticateRegistration(identity, "device", proof); err == nil {
		t.Fatal("revoked identity reconnected")
	}
	other, _, _, err := newServer.authenticateRegistration(strings.Repeat("4", 64), "device", strings.Repeat("5", 64))
	if err != nil || other == "device" {
		t.Fatalf("new identity reused revoked public ID %q: %v", other, err)
	}
	var disk struct {
		Records []identityRecord `json:"records"`
	}
	data, err := os.ReadFile(filepath.Join(dir, "identity-registry.json"))
	if err != nil {
		t.Fatal(err)
	}
	if err := json.Unmarshal(data, &disk); err != nil || len(disk.Records) != 2 {
		t.Fatalf("registry records=%d err=%v", len(disk.Records), err)
	}
}

func TestIdentityOpenModeDoesNotAllowPublicNameTakeover(t *testing.T) {
	s := NewServer()
	first := strings.Repeat("a", 64)
	proof := strings.Repeat("b", 64)
	assigned, _, _, err := s.authenticateRegistration(first, "device", proof)
	if err != nil || assigned != "device" {
		t.Fatalf("first enrollment: %q %v", assigned, err)
	}
	other, _, _, err := s.authenticateRegistration(strings.Repeat("c", 64), "device", strings.Repeat("d", 64))
	if err != nil || other == assigned {
		t.Fatalf("open mode takeover: %q %v", other, err)
	}
}

// Enroll through the real verifier path; fixture connections never bypass it.
func enrollIdentityTestClient(t *testing.T, s *Server, client *ClientConn) {
	t.Helper()
	if client.DeviceIdentity == "" {
		var credential [64]byte
		if _, err := rand.Read(credential[:]); err != nil {
			t.Fatal(err)
		}
		client.DeviceIdentity = hex.EncodeToString(credential[:32])
		client.ReconnectProof = hex.EncodeToString(credential[32:])
	}
	assigned, _, _, err := s.authenticateRegistration(client.DeviceIdentity, client.ID, client.ReconnectProof)
	if err != nil {
		t.Fatal(err)
	}
	client.ID = assigned
}

func TestIdentityRejectsAnonymousAndMalformedCredentials(t *testing.T) {
	s := NewServer()
	identity, proof := strings.Repeat("a", 64), strings.Repeat("b", 64)
	for _, credential := range [][2]string{{"", ""}, {identity, ""}, {identity, strings.Repeat("B", 64)}, {strings.Repeat("a", 63), proof}} {
		if _, _, _, err := s.authenticateRegistration(credential[0], "device", credential[1]); err == nil {
			t.Fatal("invalid credential accepted")
		}
	}
	if _, assigned, _ := s.registerClient(&ClientConn{ID: "device", InstanceID: "known"}); assigned != "" {
		t.Fatal("anonymous publication accepted")
	}
}

func TestIdentityLongNameCollisionSurvivesRestart(t *testing.T) {
	s := NewServer()
	s.DataDir = t.TempDir()
	name := strings.Repeat("a", 64)
	if _, _, _, err := s.authenticateRegistration(strings.Repeat("1", 64), name, strings.Repeat("2", 64)); err != nil {
		t.Fatal(err)
	}
	assigned, _, _, err := s.authenticateRegistration(strings.Repeat("3", 64), name, strings.Repeat("4", 64))
	if err != nil || !validClientID(assigned) || assigned == name {
		t.Fatalf("collision ID %q: %v", assigned, err)
	}
	restarted := NewServer()
	restarted.DataDir = s.DataDir
	got, _, _, err := restarted.authenticateRegistration(strings.Repeat("3", 64), name, strings.Repeat("4", 64))
	if err != nil || got != assigned {
		t.Fatalf("restart ID %q: %v", got, err)
	}
}

func TestIdentityRenamePersistsAndDisconnectsOnlineClient(t *testing.T) {
	s := NewServer()
	s.DataDir = t.TempDir()
	s.AdminToken = "admin"
	identity := strings.Repeat("1", 64)
	proof := strings.Repeat("2", 64)
	if assigned, _, _, err := s.authenticateRegistration(identity, "old-device", proof); err != nil || assigned != "old-device" {
		t.Fatalf("enrollment = %q, %v", assigned, err)
	}
	transport := &fakeDeviceTransport{}
	s.clients["old-device"] = &ClientConn{
		ID:             "old-device",
		RequestedID:    "old-device",
		DeviceIdentity: identity,
		Transport:      transport,
		Sessions:       make(map[string]*ProxySession),
		Forwards:       make(map[string]*ProxyForward),
	}
	req := httptest.NewRequest(http.MethodPost, "/api/identity/rename", strings.NewReader(`{"deviceIdentity":"`+identity+`","newClientId":"new-device"}`))
	req.Header.Set("Authorization", "Bearer admin")
	res := httptest.NewRecorder()
	s.HandleIdentityAPI(res, req)
	if res.Code != http.StatusNoContent {
		t.Fatalf("rename status = %d: %s", res.Code, res.Body.String())
	}
	if _, ok := s.clients["old-device"]; ok {
		t.Fatal("renamed client remained under old ID")
	}
	if assigned, _, resumed, err := s.authenticateRegistration(identity, "old-device", proof); err != nil || !resumed || assigned != "new-device" {
		t.Fatalf("renamed reconnect = %q, resumed=%v, err=%v", assigned, resumed, err)
	}
	restarted := NewServer()
	restarted.DataDir = s.DataDir
	if assigned, _, resumed, err := restarted.authenticateRegistration(identity, "old-device", proof); err != nil || !resumed || assigned != "new-device" {
		t.Fatalf("renamed restart reconnect = %q, resumed=%v, err=%v", assigned, resumed, err)
	}
}

func TestIdentityRenameDisplayNameAndTemporaryOffline(t *testing.T) {
	s := NewServer()
	s.DataDir = t.TempDir()
	identity, proof := strings.Repeat("a", 64), strings.Repeat("b", 64)
	if _, _, _, err := s.authenticateRegistration(identity, "workstation", proof); err != nil {
		t.Fatal(err)
	}
	transport := &fakeDeviceTransport{}
	client := &ClientConn{ID: "workstation", DeviceIdentity: identity, Transport: transport, Sessions: map[string]*ProxySession{}, Forwards: map[string]*ProxyForward{}}
	s.clients[client.ID] = client

	res := httptest.NewRecorder()
	req := httptest.NewRequest(http.MethodPost, "/api/identity/rename", strings.NewReader(`{"deviceIdentity":"`+identity+`","newDisplayName":"Build Mac"}`))
	s.HandleIdentityAPI(res, req)
	if res.Code != http.StatusNoContent || s.clientByID("workstation") != nil {
		t.Fatalf("display name update status=%d client=%v", res.Code, s.clientByID("workstation"))
	}
	if got := s.registeredDisplayName(identity); got != "Build Mac" {
		t.Fatalf("stored display name = %q", got)
	}
	if _, _, resumed, err := s.authenticateRegistration(identity, "workstation", proof); err != nil || !resumed {
		t.Fatalf("display name update revoked identity: resumed=%v err=%v", resumed, err)
	}

	client = &ClientConn{ID: "workstation", DeviceIdentity: identity, Transport: &fakeDeviceTransport{}, Sessions: map[string]*ProxySession{}, Forwards: map[string]*ProxyForward{}}
	s.clients[client.ID] = client
	res = httptest.NewRecorder()
	req = httptest.NewRequest(http.MethodPost, "/api/identity/offline", strings.NewReader(`{"deviceIdentity":"`+identity+`"}`))
	s.HandleIdentityAPI(res, req)
	if res.Code != http.StatusNoContent || s.clientByID("workstation") != nil {
		t.Fatalf("offline status=%d client=%v", res.Code, s.clientByID("workstation"))
	}
	if !s.validateReconnectProof(identity, proof) {
		t.Fatal("temporary offline revoked reconnect proof")
	}
}

func TestIdentityRenameRejectsReservedNames(t *testing.T) {
	for _, revoked := range []bool{false, true} {
		name := "active"
		if revoked {
			name = "revoked"
		}
		t.Run(name, func(t *testing.T) {
			s := NewServer()
			s.DataDir = t.TempDir()
			identity, proof := strings.Repeat("1", 64), strings.Repeat("2", 64)
			other, otherProof := strings.Repeat("3", 64), strings.Repeat("4", 64)
			if _, _, _, err := s.authenticateRegistration(identity, "device", proof); err != nil {
				t.Fatal(err)
			}
			if _, _, _, err := s.authenticateRegistration(other, "reserved", otherProof); err != nil {
				t.Fatal(err)
			}
			if revoked {
				res := httptest.NewRecorder()
				s.HandleIdentityAPI(res, httptest.NewRequest(http.MethodPost, "/api/identity/revoke", strings.NewReader(`{"deviceIdentity":"`+other+`"}`)))
				if res.Code != http.StatusNoContent {
					t.Fatalf("revoke status = %d: %s", res.Code, res.Body.String())
				}
			}
			res := httptest.NewRecorder()
			s.HandleIdentityAPI(res, httptest.NewRequest(http.MethodPost, "/api/identity/rename", strings.NewReader(`{"deviceIdentity":"`+identity+`","newClientId":"reserved"}`)))
			if res.Code != http.StatusConflict {
				t.Fatalf("rename status = %d: %s", res.Code, res.Body.String())
			}
			restarted := NewServer()
			restarted.DataDir = s.DataDir
			if assigned, _, resumed, err := restarted.authenticateRegistration(identity, "device", proof); err != nil || !resumed || assigned != "device" {
				t.Fatalf("restart reconnect = %q, resumed=%v, err=%v", assigned, resumed, err)
			}
			if restarted.validateReconnectProof(other, otherProof) == revoked {
				t.Fatal("reserved identity revocation changed")
			}
		})
	}
}

func TestIdentityRenamePersistenceFailureKeepsOnlineDevice(t *testing.T) {
	s := NewServer()
	s.DataDir = t.TempDir()
	identity, proof := strings.Repeat("1", 64), strings.Repeat("2", 64)
	if _, _, _, err := s.authenticateRegistration(identity, "device", proof); err != nil {
		t.Fatal(err)
	}
	client := &ClientConn{ID: "device", DeviceIdentity: identity}
	s.clients[client.ID] = client
	originalDir := s.DataDir
	// A regular file cannot serve as the registry's parent directory.
	s.DataDir = filepath.Join(originalDir, "identity-registry.json")
	res := httptest.NewRecorder()
	s.HandleIdentityAPI(res, httptest.NewRequest(http.MethodPost, "/api/identity/rename", strings.NewReader(`{"deviceIdentity":"`+identity+`","newClientId":"new-device"}`)))
	if res.Code != http.StatusServiceUnavailable {
		t.Fatalf("rename status = %d: %s", res.Code, res.Body.String())
	}
	if s.clientByID("device") != client || s.clientByID("new-device") != nil {
		t.Fatal("failed rename changed online device routing")
	}
	reg := s.identityRegistry()
	if reg.records[identity].ClientID != "device" || reg.audit[len(reg.audit)-1].Action != "registered" {
		t.Fatal("failed rename changed in-memory identity or audit")
	}
	restarted := NewServer()
	restarted.DataDir = originalDir
	if assigned, _, resumed, err := restarted.authenticateRegistration(identity, "device", proof); err != nil || !resumed || assigned != "device" {
		t.Fatalf("restart reconnect = %q, resumed=%v, err=%v", assigned, resumed, err)
	}
}

func TestIdentityAPIProtectsVerifierAndRejectsForeignOrigin(t *testing.T) {
	s := NewServer()
	s.AdminToken = "admin"
	identity, proof := strings.Repeat("a", 64), strings.Repeat("b", 64)
	if _, _, _, err := s.authenticateRegistration(identity, "device", proof); err != nil {
		t.Fatal(err)
	}
	denied := httptest.NewRecorder()
	s.HandleIdentityAPI(denied, httptest.NewRequest(http.MethodGet, "/api/identity", nil))
	if denied.Code != http.StatusUnauthorized {
		t.Fatal("identity list not protected")
	}
	req := httptest.NewRequest(http.MethodGet, "/api/identity", nil)
	req.Header.Set("Authorization", "Bearer admin")
	res := httptest.NewRecorder()
	s.HandleIdentityAPI(res, req)
	if res.Code != http.StatusOK || strings.Contains(res.Body.String(), proof) || strings.Contains(res.Body.String(), "proofHash") {
		t.Fatalf("unsafe identity response: %d %s", res.Code, res.Body.String())
	}
	req = httptest.NewRequest(http.MethodPost, "/api/identity/revoke", strings.NewReader(`{"deviceIdentity":"`+identity+`"}`))
	req.Header.Set("Authorization", "Bearer admin")
	req.Header.Set("Origin", "https://foreign.example")
	res = httptest.NewRecorder()
	s.HandleIdentityAPI(res, req)
	if res.Code != http.StatusForbidden || !s.validateReconnectProof(identity, proof) {
		t.Fatal("foreign-origin revoke accepted")
	}
}

func TestRevocationBetweenAuthenticationAndPublication(t *testing.T) {
	s := NewServer()
	s.DataDir = t.TempDir()
	client := &ClientConn{ID: "device"}
	enrollIdentityTestClient(t, s, client)
	req := httptest.NewRequest(http.MethodPost, "/api/identity/revoke", strings.NewReader(`{"deviceIdentity":"`+client.DeviceIdentity+`"}`))
	res := httptest.NewRecorder()
	s.HandleIdentityAPI(res, req)
	if res.Code != http.StatusNoContent {
		t.Fatalf("revoke: %d", res.Code)
	}
	if _, assigned, _ := s.registerClient(client); assigned != "" {
		t.Fatal("revoked enrollment published")
	}
	restarted := NewServer()
	restarted.DataDir = s.DataDir
	if _, _, _, err := restarted.authenticateRegistration(client.DeviceIdentity, "device", client.ReconnectProof); err == nil {
		t.Fatal("revocation lost after restart")
	}
}

func TestHandleAPIExposesDeviceIdentityWithoutProof(t *testing.T) {
	s := NewServer()
	s.AdminToken = "admin"
	identity := strings.Repeat("c", 64)
	proof := strings.Repeat("d", 64)
	if _, _, _, err := s.authenticateRegistration(identity, "box-1", proof); err != nil {
		t.Fatal(err)
	}
	s.clients["box-1"] = &ClientConn{
		ID:             "box-1",
		DisplayName:    "Lab Box",
		DeviceIdentity: identity,
		ReconnectProof: proof,
		Sessions:       map[string]*ProxySession{},
		Forwards:       map[string]*ProxyForward{},
	}

	req := httptest.NewRequest(http.MethodGet, "/api/clients", nil)
	req.Header.Set("Authorization", "Bearer admin")
	res := httptest.NewRecorder()
	s.HandleAPI(res, req)
	if res.Code != http.StatusOK {
		t.Fatalf("status = %d: %s", res.Code, res.Body.String())
	}
	body := res.Body.String()
	if strings.Contains(body, proof) {
		t.Fatalf("response leaked reconnect proof: %s", body)
	}
	var clients []struct {
		ID             string `json:"id"`
		DisplayName    string `json:"displayName"`
		DeviceIdentity string `json:"deviceIdentity"`
	}
	if err := json.Unmarshal(res.Body.Bytes(), &clients); err != nil {
		t.Fatalf("decode /api/clients: %v", err)
	}
	if len(clients) != 1 || clients[0].ID != "box-1" || clients[0].DisplayName != "Lab Box" || clients[0].DeviceIdentity != identity {
		t.Fatalf("unexpected clients payload: %+v", clients)
	}
}

func TestIdentityRenameNoOpDisplayNameDoesNotDisconnect(t *testing.T) {
	s := NewServer()
	s.DataDir = t.TempDir()
	identity, proof := strings.Repeat("e", 64), strings.Repeat("f", 64)
	if _, _, _, err := s.authenticateRegistration(identity, "workstation", proof); err != nil {
		t.Fatal(err)
	}
	if _, err := s.renameIdentity(identity, "", ptrString("Office Mac")); err != nil {
		t.Fatal(err)
	}
	client := &ClientConn{
		ID:             "workstation",
		DisplayName:    "Office Mac",
		DeviceIdentity: identity,
		Transport:      &fakeDeviceTransport{},
		Sessions:       map[string]*ProxySession{},
		Forwards:       map[string]*ProxyForward{},
	}
	s.clients[client.ID] = client

	res := httptest.NewRecorder()
	req := httptest.NewRequest(http.MethodPost, "/api/identity/rename", strings.NewReader(`{"deviceIdentity":"`+identity+`","newDisplayName":"Office Mac"}`))
	s.HandleIdentityAPI(res, req)
	if res.Code != http.StatusNoContent {
		t.Fatalf("status = %d: %s", res.Code, res.Body.String())
	}
	if s.clientByID("workstation") != client {
		t.Fatal("no-op rename disconnected online client")
	}
}

func TestIdentityAPIAuditLimitQuery(t *testing.T) {
	s := NewServer()
	s.AdminToken = "admin"
	id1, p1 := strings.Repeat("1", 64), strings.Repeat("2", 64)
	id2, p2 := strings.Repeat("3", 64), strings.Repeat("4", 64)
	if _, _, _, err := s.authenticateRegistration(id1, "dev-1", p1); err != nil {
		t.Fatal(err)
	}
	if _, _, _, err := s.authenticateRegistration(id2, "dev-2", p2); err != nil {
		t.Fatal(err)
	}

	get := func(path string) (int, identityAdminSnapshot) {
		req := httptest.NewRequest(http.MethodGet, path, nil)
		req.Header.Set("Authorization", "Bearer admin")
		res := httptest.NewRecorder()
		s.HandleIdentityAPI(res, req)
		var snap identityAdminSnapshot
		if res.Code == http.StatusOK {
			if err := json.Unmarshal(res.Body.Bytes(), &snap); err != nil {
				t.Fatalf("decode %s: %v", path, err)
			}
		}
		return res.Code, snap
	}

	if code, snap := get("/api/identity?auditLimit=0"); code != http.StatusOK || len(snap.Devices) != 2 || len(snap.Audit) != 0 {
		t.Fatalf("auditLimit=0: code=%d devices=%d audit=%d", code, len(snap.Devices), len(snap.Audit))
	}
	if code, snap := get("/api/identity?auditLimit=1"); code != http.StatusOK || len(snap.Audit) != 1 || snap.Audit[0].ClientID != "dev-2" {
		t.Fatalf("auditLimit=1: code=%d audit=%+v", code, snap.Audit)
	}
	if code, _ := get("/api/identity?auditLimit=-1"); code != http.StatusBadRequest {
		t.Fatalf("auditLimit=-1: code=%d", code)
	}
}

func ptrString(v string) *string { return &v }
