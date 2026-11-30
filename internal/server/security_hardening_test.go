package server

import (
	"bytes"
	"context"
	"crypto/rand"
	"crypto/rsa"
	"encoding/binary"
	"encoding/json"
	"net"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"github.com/gliderlabs/ssh"
	gossh "golang.org/x/crypto/ssh"
	"rdev/internal/protocol"
	tframe "rdev/internal/transport"
)

type stubSSHContext struct {
	context.Context
	user   string
	remote net.Addr
	values map[any]any
}

func newStubSSHContext(user, remote string) *stubSSHContext {
	addr, _ := net.ResolveTCPAddr("tcp", remote)
	return &stubSSHContext{
		Context: context.Background(),
		user:    user,
		remote:  addr,
		values:  make(map[any]any),
	}
}

func (c *stubSSHContext) Lock()                         {}
func (c *stubSSHContext) Unlock()                       {}
func (c *stubSSHContext) User() string                  { return c.user }
func (c *stubSSHContext) SessionID() string             { return "sess-1" }
func (c *stubSSHContext) ClientVersion() string         { return "SSH-2.0-test" }
func (c *stubSSHContext) ServerVersion() string         { return "SSH-2.0-rdev" }
func (c *stubSSHContext) RemoteAddr() net.Addr          { return c.remote }
func (c *stubSSHContext) LocalAddr() net.Addr           { return c.remote }
func (c *stubSSHContext) Permissions() *ssh.Permissions { return &ssh.Permissions{} }
func (c *stubSSHContext) SetValue(key, val any)         { c.values[key] = val }
func (c *stubSSHContext) Value(key any) any {
	if v, ok := c.values[key]; ok {
		return v
	}
	return c.Context.Value(key)
}

func TestSSHRejectsOfflineDeviceAndBindsAuthToClientInstance(t *testing.T) {
	srv := NewServer()
	sshSrv, err := NewSSHServer(srv, "127.0.0.1:0", "", "")
	if err != nil {
		t.Fatalf("NewSSHServer: %v", err)
	}

	key, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		t.Fatalf("rsa key: %v", err)
	}
	pub, err := gossh.NewPublicKey(&key.PublicKey)
	if err != nil {
		t.Fatalf("pub key: %v", err)
	}

	offlineCtx := newStubSSHContext("dev-1", "203.0.113.10:5555")
	if sshSrv.handlePassword(offlineCtx, "anything") {
		t.Fatal("handlePassword accepted offline device")
	}
	if sshSrv.handlePublicKey(offlineCtx, pub) {
		t.Fatal("handlePublicKey accepted offline device")
	}
	if sshSrv.handleKeyboardInteractive(offlineCtx, func(user, instruction string, questions []string, echos []bool) ([]string, error) {
		return []string{"anything"}, nil
	}) {
		t.Fatal("handleKeyboardInteractive accepted offline device")
	}
	if _, ok := sshAuthenticatedClient(offlineCtx, srv); ok {
		t.Fatal("offline context must not resolve to an authenticated client")
	}

	// Bring device online with a password.
	c1 := &ClientConn{ID: "dev-1", Password: "secret-1", Sessions: make(map[string]*ProxySession), Forwards: make(map[string]*ProxyForward)}
	srv.mu.Lock()
	srv.clients["dev-1"] = c1
	srv.mu.Unlock()

	// Previously unauthenticated context still cannot access the newly connected device.
	if _, ok := sshAuthenticatedClient(offlineCtx, srv); ok {
		t.Fatal("unauthenticated context gained access after device reconnected")
	}

	// Legitimate auth binds specifically to c1.
	authedCtx := newStubSSHContext("dev-1", "203.0.113.20:5556")
	if !sshSrv.handlePassword(authedCtx, "secret-1") {
		t.Fatal("valid password rejected")
	}
	gotClient, ok := sshAuthenticatedClient(authedCtx, srv)
	if !ok || gotClient != c1 {
		t.Fatal("authenticated context did not resolve to c1")
	}

	// If dev-1 reconnects with a new ClientConn (and possibly a new password),
	// the old SSH connection must not silently attach to c2.
	c2 := &ClientConn{ID: "dev-1", Password: "secret-2", Sessions: make(map[string]*ProxySession), Forwards: make(map[string]*ProxyForward)}
	srv.mu.Lock()
	srv.clients["dev-1"] = c2
	srv.mu.Unlock()
	if _, ok := sshAuthenticatedClient(authedCtx, srv); ok {
		t.Fatal("stale SSH auth attached to replaced ClientConn")
	}
}

func TestAdminTokenRateLimitPerIP(t *testing.T) {
	srv := NewServer()
	srv.AdminToken = "super-secret-token"

	// Missing token returns 401 and must not lock out future attempts.
	for range 3 {
		req := httptest.NewRequest(http.MethodGet, "/api/clients", nil)
		req.RemoteAddr = "198.51.100.1:4321"
		rec := httptest.NewRecorder()
		srv.HandleAPI(rec, req)
		if rec.Code != http.StatusUnauthorized {
			t.Fatalf("empty token status = %d, want 401", rec.Code)
		}
	}

	// Wrong token returns 401 and arms cooldown; immediate retry returns 429.
	reqBad := httptest.NewRequest(http.MethodGet, "/api/clients", nil)
	reqBad.RemoteAddr = "198.51.100.1:4321"
	reqBad.Header.Set("X-RDev-Token", "wrong")
	recBad := httptest.NewRecorder()
	srv.HandleAPI(recBad, reqBad)
	if recBad.Code != http.StatusUnauthorized {
		t.Fatalf("first wrong token status = %d, want 401", recBad.Code)
	}

	reqRetry := httptest.NewRequest(http.MethodGet, "/api/clients", nil)
	reqRetry.RemoteAddr = "198.51.100.1:4322"
	reqRetry.Header.Set("X-RDev-Token", "super-secret-token")
	recRetry := httptest.NewRecorder()
	srv.HandleAPI(recRetry, reqRetry)
	if recRetry.Code != http.StatusTooManyRequests {
		t.Fatalf("throttled retry status = %d, want 429", recRetry.Code)
	}
	if recRetry.Header().Get("Retry-After") == "" {
		t.Fatal("expected Retry-After header on 429")
	}

	// A different client IP is unaffected and succeeds immediately.
	reqOther := httptest.NewRequest(http.MethodGet, "/api/clients", nil)
	reqOther.RemoteAddr = "198.51.100.2:4323"
	reqOther.Header.Set("X-RDev-Token", "super-secret-token")
	recOther := httptest.NewRecorder()
	srv.HandleAPI(recOther, reqOther)
	if recOther.Code != http.StatusOK {
		t.Fatalf("other IP valid token status = %d, want 200", recOther.Code)
	}
}

func TestConfigAPIRedactsDetailsWhenUnauthenticated(t *testing.T) {
	srv := NewServer()
	srv.AdminToken = "secret"
	srv.HTTPHost = "10.0.0.5:8080"
	srv.SSHPort = "2222"
	srv.BrowserEnabled = true

	rec := httptest.NewRecorder()
	srv.HandleConfigAPI(rec, httptest.NewRequest(http.MethodGet, "/api/config", nil))
	var unauth map[string]string
	if err := json.Unmarshal(rec.Body.Bytes(), &unauth); err != nil {
		t.Fatal(err)
	}
	if unauth["authRequired"] != "true" || unauth["deviceAuthBypassed"] != "false" {
		t.Fatalf("unexpected unauth auth flags: %v", unauth)
	}
	if unauth["httpHost"] != "" || unauth["sshPort"] != "" || unauth["browserEnabled"] != "" {
		t.Fatalf("unauthenticated /api/config leaked server details: %v", unauth)
	}

	reqAuthed := httptest.NewRequest(http.MethodGet, "/api/config", nil)
	reqAuthed.Header.Set("X-RDev-Token", "secret")
	recAuthed := httptest.NewRecorder()
	srv.HandleConfigAPI(recAuthed, reqAuthed)
	var authed map[string]string
	if err := json.Unmarshal(recAuthed.Body.Bytes(), &authed); err != nil {
		t.Fatal(err)
	}
	if authed["httpHost"] != "10.0.0.5:8080" || authed["browserEnabled"] != "true" || authed["deviceAuthBypassed"] != "true" {
		t.Fatalf("authenticated /api/config missing expected fields: %v", authed)
	}
}

func TestDeviceAuthRateLimitIsolatedPerIP(t *testing.T) {
	srv := NewServer()
	srv.mu.Lock()
	srv.clients["dev-a"] = &ClientConn{ID: "dev-a", Password: "good-password"}
	srv.mu.Unlock()

	if _, ok := srv.authenticateProxyDeviceFrom("198.51.100.10", "dev-a", "bad"); ok {
		t.Fatal("bad password accepted")
	}
	// Attacker IP is now throttled even if it guesses right immediately.
	if _, ok := srv.authenticateProxyDeviceFrom("198.51.100.10", "dev-a", "good-password"); ok {
		t.Fatal("attacker IP should be throttled")
	}
	// Legitimate user on another IP is NOT locked out.
	if _, ok := srv.authenticateProxyDeviceFrom("198.51.100.20", "dev-a", "good-password"); !ok {
		t.Fatal("legitimate IP was locked out by another IP's failed attempts")
	}
}

func TestReleaseDownloadParamsRejectsHeaderInjectionChars(t *testing.T) {
	badAssets := []string{
		`foo"bar`,
		"foo;bar",
		"foo bar",
		"../secret",
		"a/b",
		`a\b`,
	}
	for _, asset := range badAssets {
		req := httptest.NewRequest(http.MethodGet, "/download-release?tag=v0.2.160", nil)
		q := req.URL.Query()
		q.Set("asset", asset)
		req.URL.RawQuery = q.Encode()
		if _, _, ok := releaseDownloadParams(req); ok {
			t.Fatalf("releaseDownloadParams accepted unsafe asset %q", asset)
		}
	}
	req := httptest.NewRequest(http.MethodGet, "/download-release?asset=rdev-client-linux-amd64&tag=v0.2.160", nil)
	if asset, tag, ok := releaseDownloadParams(req); !ok || asset != "rdev-client-linux-amd64" || tag != "v0.2.160" {
		t.Fatalf("valid asset rejected: %q %q %v", asset, tag, ok)
	}
}

func TestReadFrameLimitRejectsOversizedPreAuthFrame(t *testing.T) {
	var hdr [5]byte
	hdr[0] = tframe.KindJSON
	binary.BigEndian.PutUint32(hdr[1:], maxRegisterFramePayload+1)
	if _, err := tframe.ReadFrameLimit(bytes.NewReader(hdr[:]), maxRegisterFramePayload); err == nil {
		t.Fatal("expected oversized pre-registration frame to be rejected")
	}
}

func TestEnrollRateLimiterThrottlesNewIdentitiesOnly(t *testing.T) {
	srv := NewServer()
	now := time.Now()
	srv.enrollLimiter.now = func() time.Time { return now }

	makeHex := func(prefix byte, idx int) string {
		b := make([]byte, 32)
		b[0] = prefix
		b[1] = byte(idx >> 8)
		b[2] = byte(idx)
		const hexchars = "0123456789abcdef"
		out := make([]byte, 64)
		for i, v := range b {
			out[i*2] = hexchars[v>>4]
			out[i*2+1] = hexchars[v&0x0f]
		}
		return string(out)
	}

	firstID := makeHex(0xaa, 0)
	firstProof := makeHex(0xbb, 0)
	for i := 0; i < int(enrollBurstPerIP); i++ {
		id := makeHex(0xaa, i)
		proof := makeHex(0xbb, i)
		if _, _, _, err := srv.authenticateRegistrationFrom("203.0.113.55", id, "dev", proof); err != nil {
			t.Fatalf("registration %d unexpectedly failed: %v", i, err)
		}
	}
	// Next brand-new identity from the same non-loopback IP is throttled.
	if _, _, _, err := srv.authenticateRegistrationFrom("203.0.113.55", makeHex(0xaa, 999), "dev", makeHex(0xbb, 999)); err == nil {
		t.Fatal("expected flood of new identities to be throttled")
	}
	// Existing registered identity from the same IP still reconnects cleanly.
	if _, _, _, err := srv.authenticateRegistrationFrom("203.0.113.55", firstID, "dev", firstProof); err != nil {
		t.Fatalf("existing identity reconnect should not be throttled: %v", err)
	}
}

func TestCrossClientMessageIsolation(t *testing.T) {
	srv := NewServer()
	clientA := &ClientConn{ID: "dev-a", Sessions: make(map[string]*ProxySession), Forwards: make(map[string]*ProxyForward)}
	clientB := &ClientConn{ID: "dev-b", Sessions: make(map[string]*ProxySession), Forwards: make(map[string]*ProxyForward)}

	sess := &ProxySession{
		ID:       "sess-a",
		ClientID: "dev-a",
		WriteCh:  make(chan []byte, 4),
		StderrCh: make(chan []byte, 4),
		CloseCh:  make(chan struct{}, 1),
		Done:     make(chan struct{}),
		exitDone: make(chan struct{}),
	}
	srv.RegisterSession(sess, clientA)

	// Device B tries to inject stdout and close Device A's session.
	srv.handleClientBinary(clientB, protocol.EncodeBinFrame(protocol.BinData, "sess-a", []byte("spoofed")))
	srv.handleClientMessage(clientB, &protocol.Message{Type: protocol.MsgClose, SessionID: "sess-a"})
	select {
	case data := <-sess.WriteCh:
		t.Fatalf("cross-client binary output leaked: %q", string(data))
	default:
	}
	select {
	case <-sess.CloseCh:
		t.Fatal("cross-client MsgClose closed another device's session")
	default:
	}

	// Device B tries to satisfy Device A's inspect waiter.
	inspectCh := make(chan *protocol.HostInspectResult, 1)
	srv.telemetryInspectMu.Lock()
	srv.telemetryInspectWaiters = map[string]telemetryInspectWaiter{
		"req-a": {clientID: "dev-a", ch: inspectCh},
	}
	srv.telemetryInspectMu.Unlock()
	srv.handleClientMessage(clientB, &protocol.Message{
		Type:          protocol.MsgHostInspectResult,
		RequestID:     "req-a",
		InspectResult: &protocol.HostInspectResult{Action: "processes"},
	})
	select {
	case <-inspectCh:
		t.Fatal("cross-client inspect result delivered")
	default:
	}
}

func TestOriginChecksOnMutatingEndpoints(t *testing.T) {
	srv := NewServer()
	srv.AdminToken = "tok"
	srv.BrowserEnabled = true

	endpoints := []struct {
		method string
		path   string
		handle http.HandlerFunc
	}{
		{http.MethodPost, "/api/vnc/settings", srv.HandleVNCSettingsAPI},
		{http.MethodPost, "/api/browser", srv.HandleBrowserAPI},
		{http.MethodPost, "/api/schedules", srv.HandleSchedules},
		{http.MethodPost, "/api/upload", srv.HandleFileUpload},
	}
	for _, ep := range endpoints {
		req := httptest.NewRequest(ep.method, "https://r.example.com"+ep.path, strings.NewReader("{}"))
		req.Header.Set("X-RDev-Token", "tok")
		req.Header.Set("Origin", "https://evil.example.net")
		rec := httptest.NewRecorder()
		ep.handle(rec, req)
		if rec.Code != http.StatusForbidden {
			t.Fatalf("%s %s with foreign Origin returned %d, want 403", ep.method, ep.path, rec.Code)
		}
	}
}
