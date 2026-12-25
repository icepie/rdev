package server

import (
	"context"
	"encoding/json"
	"net"
	"net/http"
	"net/http/httptest"
	"net/url"
	"strconv"
	"strings"
	"testing"
	"time"

	"rdev/internal/protocol"
	"rdev/internal/transport"
)

func TestNativeDesktopDeviceFromPath(t *testing.T) {
	device, ok := nativeDesktopDeviceFromPath("/native-desktop/dev-1/display/main")
	if !ok || device != "dev-1" {
		t.Fatalf("device=%q ok=%v", device, ok)
	}
	if _, ok := nativeDesktopDeviceFromPath("/native-desktop/"); ok {
		t.Fatal("empty device path accepted")
	}
}

func TestInjectNativeDesktopBase(t *testing.T) {
	body := []byte(`<html><head><meta charset="utf-8"></head><body></body></html>`)
	got := string(injectNativeDesktopBase(body, "/native-desktop/dev-1/"))
	for _, want := range []string{
		`<base href="/native-desktop/dev-1/">`,
		`window.__trBasePath="/native-desktop/dev-1/";`,
		`<meta charset="utf-8">`,
	} {
		if !strings.Contains(got, want) {
			t.Fatalf("missing %q in %s", want, got)
		}
	}
}

func TestInjectNativeDesktopBaseRewritesRootRelativeURLs(t *testing.T) {
	body := []byte(`<html><head><link rel="stylesheet" href="/style.css"><script type="module" src="/app.js"></script></head><body><img src="//cdn.example/icon.svg"><a href="https://example.com/x">x</a><a href="/native-desktop/dev-1/already">y</a></body></html>`)
	got := string(injectNativeDesktopBase(body, "/native-desktop/dev-1/"))
	for _, want := range []string{
		`href="/native-desktop/dev-1/style.css"`,
		`src="/native-desktop/dev-1/app.js"`,
		`src="//cdn.example/icon.svg"`,
		`href="https://example.com/x"`,
		`href="/native-desktop/dev-1/already"`,
		`window.__trBasePath="/native-desktop/dev-1/";`,
		`var b="/native-desktop/dev-1",p=b+"/";`,
		`window.fetch=function`,
	} {
		if !strings.Contains(got, want) {
			t.Fatalf("missing %q in %s", want, got)
		}
	}
	if strings.Contains(got, `/native-desktop/dev-1/native-desktop/dev-1/`) {
		t.Fatalf("double-prefixed URL in %s", got)
	}
}

func TestNativeDesktopAuthCookieIsAccepted(t *testing.T) {
	r := httptest.NewRequest("GET", "/native-desktop/dev-1/", nil)
	r.AddCookie(&http.Cookie{Name: nativeDesktopAuthCookie, Value: "secret"})
	if got := extractAuthToken(r); got != "secret" {
		t.Fatalf("token=%q", got)
	}
}

func TestStripNativeDesktopAuthCookie(t *testing.T) {
	got := stripNativeDesktopAuthCookie("theme=dark; rdev_native_auth=secret; lang=zh")
	if got != "theme=dark; lang=zh" {
		t.Fatalf("cookie=%q", got)
	}
}

func TestNativeDesktopAgentLeaseExcludesViewer(t *testing.T) {
	s := NewServer()
	if s.nativeDesktopAgentControlled("dev") {
		t.Fatal("device without lease treated as agent-controlled")
	}
	s.desktopOwners = map[string]desktopAutomationLease{
		"dev": {owner: &agentAutomation{}, until: time.Now().Add(time.Minute)},
	}
	if !s.nativeDesktopAgentControlled("dev") {
		t.Fatal("active agent lease did not exclude native viewer")
	}
	s.desktopOwners["dev"] = desktopAutomationLease{
		owner: &agentAutomation{}, manual: 1, until: time.Now().Add(time.Minute),
	}
	if s.nativeDesktopAgentControlled("dev") {
		t.Fatal("manual takeover should allow native viewer")
	}
	s.desktopOwners["dev"] = desktopAutomationLease{
		owner: &agentAutomation{}, until: time.Now().Add(-time.Second),
	}
	if s.nativeDesktopAgentControlled("dev") {
		t.Fatal("expired agent lease should allow native viewer")
	}
}

func TestNativeDesktopTunnelHTTPRejectsAgentLease(t *testing.T) {
	s := NewServer()
	identity, proof := strings.Repeat("a", 64), strings.Repeat("b", 64)
	id, _, _, err := s.authenticateRegistration(identity, "device", proof)
	if err != nil {
		t.Fatal(err)
	}
	client := &ClientConn{
		ID:             id,
		DeviceIdentity: identity,
		ReconnectProof: proof,
		NativeDesktop:  &protocol.NativeDesktopCapabilities{Supported: true},
	}
	if _, assigned, _ := s.registerClient(client); assigned != id {
		t.Fatal("registration failed")
	}
	s.desktopOwners = map[string]desktopAutomationLease{
		id: {owner: &agentAutomation{}, until: time.Now().Add(time.Minute)},
	}
	path := "/native-desktop-tunnel?" + url.Values{
		"device":         []string{id},
		"deviceIdentity": []string{identity},
		"reconnectProof": []string{proof},
	}.Encode()
	rec := httptest.NewRecorder()
	s.HandleNativeDesktopTunnel(rec, httptest.NewRequest(http.MethodGet, path, nil))
	if rec.Code != http.StatusLocked {
		t.Fatalf("agent lease response = %d %s", rec.Code, rec.Body.String())
	}

	delete(s.desktopOwners, id)
	rec = httptest.NewRecorder()
	s.HandleNativeDesktopTunnel(rec, httptest.NewRequest(http.MethodGet, path, nil))
	if rec.Code == http.StatusLocked || rec.Code == http.StatusUnauthorized {
		t.Fatalf("released lease still rejected: %d %s", rec.Code, rec.Body.String())
	}
}

func TestAgentClaimClosesNativeDesktopTunnel(t *testing.T) {
	s := NewServer()
	identity, proof := strings.Repeat("a", 64), strings.Repeat("b", 64)
	id, _, _, err := s.authenticateRegistration(identity, "device", proof)
	if err != nil {
		t.Fatal(err)
	}
	client := &ClientConn{
		ID:             id,
		DeviceIdentity: identity,
		ReconnectProof: proof,
		NativeDesktop:  &protocol.NativeDesktopCapabilities{Supported: true},
	}
	if _, assigned, _ := s.registerClient(client); assigned != id {
		t.Fatal("registration failed")
	}
	first := newGPUDesktopTunnel(id, nil)
	if !s.registerNativeDesktopTunnel(first, client, proof) {
		t.Fatal("native tunnel registration failed")
	}
	tool := testAutomation(t, s, id, "thread")
	if err := tool.claim(id); err != nil {
		t.Fatal(err)
	}
	select {
	case <-first.closed:
	default:
		t.Fatal("agent claim did not close native viewer tunnel")
	}
	if s.nativeDesktopTunnel(id) != nil {
		t.Fatal("closed native tunnel remained registered")
	}
	blocked := newGPUDesktopTunnel(id, nil)
	t.Cleanup(blocked.close)
	if s.registerNativeDesktopTunnel(blocked, client, proof) {
		t.Fatal("agent lease did not block native tunnel registration")
	}
	finishTakeover := s.beginDesktopManualInput(id)
	finishTakeover()
	after := newGPUDesktopTunnel(id, nil)
	if !s.registerNativeDesktopTunnel(after, client, proof) {
		t.Fatal("native tunnel not restored after lease expiry")
	}
	s.unregisterNativeDesktopTunnel(after)
	after.close()
}

func TestNativeDesktopViewerFromServer(t *testing.T) {
	s := NewServer()
	client := &ClientConn{ID: "nx-test", Password: "password", NativeDesktop: &protocol.NativeDesktopCapabilities{Supported: true}}
	s.clients[client.ID] = client
	prefix := nativeDesktopPathPrefix(client.ID)
	rec := httptest.NewRecorder()
	s.HandleNativeDesktopProxy(rec, httptest.NewRequest(http.MethodGet, prefix+"?password=password", nil))
	if rec.Code != http.StatusOK || !strings.Contains(rec.Body.String(), `window.__trBasePath="/native-desktop/nx-test/";`) {
		t.Fatalf("viewer response: %d", rec.Code)
	}
	cookies := rec.Result().Cookies()
	if len(cookies) != 1 || !cookies[0].HttpOnly || cookies[0].Path != prefix {
		t.Fatal("missing scoped viewer grant")
	}
	for _, path := range []string{"app.js", "i18n/zh-Hans.json", "display/main"} {
		req := httptest.NewRequest(http.MethodGet, prefix+path, nil)
		req.AddCookie(cookies[0])
		rec = httptest.NewRecorder()
		s.HandleNativeDesktopProxy(rec, req)
		if rec.Code != http.StatusOK {
			t.Fatalf("%s: %d", path, rec.Code)
		}
	}
	req := httptest.NewRequest(http.MethodPost, prefix+"api/wake", nil)
	req.AddCookie(cookies[0])
	rec = httptest.NewRecorder()
	s.HandleNativeDesktopProxy(rec, req)
	if rec.Code != http.StatusNotFound {
		t.Fatal("LAN wake is available through NX")
	}
	client.Password = "changed"
	rec = httptest.NewRecorder()
	s.HandleNativeDesktopProxy(rec, req)
	if rec.Code != http.StatusUnauthorized {
		t.Fatal("stale viewer grant accepted")
	}
}

func TestNativeDesktopICERequiresAuthAndSelectsDeviceTURN(t *testing.T) {
	s := NewServer()
	s.NativeDesktopICE = NativeDesktopICEConfig{
		TurnURL:          "turn:global.example.com",
		TurnSharedSecret: "global-test-secret",
		DeviceTurnURLs:   map[string]string{"relay": "turn:relay.example.com"},
		DeviceTurnSecret: "device-test-secret",
	}
	s.WebRTCICEServers = []protocol.IceServer{{URLs: []string{"stun:default.example.com"}}}
	for _, tc := range []struct {
		deviceID string
		policy   string
		urls     []string
	}{
		{"relay", "relay", []string{"turn:relay.example.com"}},
		{"global", "", []string{"stun:default.example.com", "turn:global.example.com"}},
	} {
		t.Run(tc.deviceID, func(t *testing.T) {
			s.clients[tc.deviceID] = &ClientConn{
				ID: tc.deviceID, Password: "test-password",
				NativeDesktop: &protocol.NativeDesktopCapabilities{Supported: true},
			}
			path := nativeDesktopPathPrefix(tc.deviceID) + "api/webrtc-config"
			rec := httptest.NewRecorder()
			s.HandleNativeDesktopProxy(rec, httptest.NewRequest(http.MethodGet, path, nil))
			if rec.Code != http.StatusUnauthorized {
				t.Fatalf("unauthenticated ICE response: %d", rec.Code)
			}

			req := httptest.NewRequest(http.MethodGet, path+"?password=test-password", nil)
			req.RemoteAddr = "192.0.2.2:1234"
			rec = httptest.NewRecorder()
			earliestExpiry := time.Now().Add(10 * time.Minute).Unix()
			s.HandleNativeDesktopProxy(rec, req)
			if rec.Code != http.StatusOK || rec.Header().Get("Cache-Control") != "no-store" {
				t.Fatalf("ICE response: status=%d cache=%q", rec.Code, rec.Header().Get("Cache-Control"))
			}
			var config struct {
				IceServers         []protocol.IceServer
				ICETransportPolicy string
			}
			if err := json.Unmarshal(rec.Body.Bytes(), &config); err != nil {
				t.Fatal(err)
			}
			if config.ICETransportPolicy != tc.policy || len(config.IceServers) != len(tc.urls) {
				t.Fatalf("ICE response: policy=%q servers=%d", config.ICETransportPolicy, len(config.IceServers))
			}
			for i, want := range tc.urls {
				if urls := config.IceServers[i].URLs; len(urls) != 1 || urls[0] != want {
					t.Fatalf("ICE server %d URLs = %v, want [%s]", i, urls, want)
				}
			}
			turn := config.IceServers[len(config.IceServers)-1]
			expiry, label, _ := strings.Cut(turn.Username, ":")
			expires, err := strconv.ParseInt(expiry, 10, 64)
			if err != nil || expires < earliestExpiry || expires > time.Now().Add(10*time.Minute).Unix() ||
				label != "rdev-nx" || turn.Credential == "" {
				t.Fatal("missing or invalid short-lived TURN credentials")
			}
		})
	}
}

func TestNativeDesktopQUIC(t *testing.T) {
	s := NewServer()
	identity, proof := strings.Repeat("a", 64), strings.Repeat("b", 64)
	id, _, _, err := s.authenticateRegistration(identity, "nx-test", proof)
	if err != nil {
		t.Fatal(err)
	}
	client := &ClientConn{ID: id, DeviceIdentity: identity, ReconnectProof: proof, NativeDesktop: &protocol.NativeDesktopCapabilities{Supported: true}}
	s.clients[id] = client
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	dir := t.TempDir()
	go func() { _ = s.ServeAirhandQUIC(ctx, "127.0.0.1:0", dir) }()
	waitFor(t, "QUIC listener", func() bool { return s.AirhandQUICStatus().Running })
	_, port, err := net.SplitHostPort(s.AirhandQUICStatus().Address)
	if err != nil {
		t.Fatal(err)
	}
	t.Setenv("RDEV_NX_QUIC_HOST", "127.0.0.1")
	t.Setenv("RDEV_NX_QUIC_PORT", port)
	fingerprint := s.nativeQUICFingerprint(client)
	auth := transport.NativeQUICAuth{DeviceID: id, Identity: identity, Proof: proof}
	const server = "wss://nx.example.invalid"
	if q, err := transport.DialNativeQUIC(server, strings.Repeat("0", 64), auth); err == nil {
		q.Close()
		t.Fatal("accepted incorrect server certificate")
	}
	wrong := auth
	wrong.Proof = strings.Repeat("c", 64)
	if q, err := transport.DialNativeQUIC(server, fingerprint, wrong); err == nil {
		q.Close()
		t.Fatal("accepted incorrect reconnect proof")
	}
	q, err := transport.DialNativeQUIC(server, fingerprint, auth)
	if err != nil {
		t.Fatal(err)
	}
	defer q.Close()
	tunnel := s.nativeDesktopTunnel(id)
	if tunnel.nativeTransport() != "quic" {
		t.Fatal("QUIC tunnel not registered")
	}
	stream, err := tunnel.openStream()
	if err != nil {
		t.Fatal(err)
	}
	frame, err := q.Read()
	if err != nil || len(frame) < 9 || frame[0] != gpuDesktopTunnelFrameOpen {
		t.Fatalf("open frame: %v %v", frame, err)
	}
	frame[0] = gpuDesktopTunnelFrameData
	if err := q.Write(append(frame[:9], "response"...)); err != nil {
		t.Fatal(err)
	}
	select {
	case data := <-stream.data:
		if string(data) != "response" {
			t.Fatalf("received %q", data)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("no stream data")
	}
	q.Close()
	waitFor(t, "QUIC disconnect", func() bool { return s.nativeDesktopTunnel(id) == nil })
}
