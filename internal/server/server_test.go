package server

import (
	"bytes"
	"context"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/lxzan/gws"
	"rdev/internal/protocol"
)

func TestProxySessionHistoryReplayAndLimit(t *testing.T) {
	sess := &ProxySession{}
	sess.BroadcastOutput([]byte("hello "))
	sess.BroadcastStderr([]byte("world"))

	history, writeCh, stderrCh, done := sess.AddObserver("obs-1")
	if got := bytes.Join(history, nil); string(got) != "hello world" {
		t.Fatalf("history = %q, want hello world", got)
	}

	sess.BroadcastOutput([]byte(" live"))
	select {
	case got := <-writeCh:
		if string(got) != " live" {
			t.Fatalf("live output = %q, want live", got)
		}
	case <-time.After(time.Second):
		t.Fatal("expected live output after observer registration")
	}

	sess.NotifyObserversClose()
	select {
	case <-done:
	case <-time.After(time.Second):
		t.Fatal("expected observer done after close notification")
	}
	select {
	case got := <-stderrCh:
		t.Fatalf("unexpected stderr after history replay: %q", got)
	default:
	}

	large := bytes.Repeat([]byte("x"), sessionHistoryLimit+128)
	limited := &ProxySession{}
	limited.BroadcastOutput(large)
	limitedHistory := bytes.Join(limited.HistorySnapshot(), nil)
	if len(limitedHistory) != sessionHistoryLimit {
		t.Fatalf("limited history size = %d, want %d", len(limitedHistory), sessionHistoryLimit)
	}
	if !bytes.Equal(limitedHistory, large[len(large)-sessionHistoryLimit:]) {
		t.Fatal("history should keep the newest bytes")
	}
}

func TestFastestReleaseDownloadCandidate(t *testing.T) {
	payload := bytes.Repeat([]byte("x"), releaseDownloadProbeBytes)
	fast := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if got := r.Header.Get("Range"); got != "bytes=0-65535" {
			t.Errorf("Range = %q, want bytes=0-65535", got)
		}
		_, _ = w.Write(payload)
	}))
	defer fast.Close()
	slow := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		time.Sleep(50 * time.Millisecond)
		_, _ = w.Write(payload)
	}))
	defer slow.Close()

	got := fastestReleaseDownloadCandidate(context.Background(), []string{slow.URL, fast.URL})
	if got != fast.URL {
		t.Fatalf("fastestReleaseDownloadCandidate() = %q, want %q", got, fast.URL)
	}
}

func TestHandleReleaseDownloadRedirectsCachedChoice(t *testing.T) {
	asset, tag := "rdev-client-windows-amd64.exe", "v0.2.114"
	key := releaseDownloadChoiceKey(asset, tag)
	candidate := "https://downloads.example/rdev-client-windows-amd64.exe"
	cacheReleaseDownloadChoice(key, candidate, time.Now())
	defer func() {
		releaseDownloadChoiceMu.Lock()
		delete(releaseDownloadChoices, key)
		releaseDownloadChoiceMu.Unlock()
	}()

	req := httptest.NewRequest(http.MethodGet, "/download-release?asset="+asset+"&tag="+tag, nil)
	res := httptest.NewRecorder()
	NewServer().HandleReleaseDownload(res, req)
	if res.Code != http.StatusFound {
		t.Fatalf("status = %d, want %d", res.Code, http.StatusFound)
	}
	if got := res.Header().Get("Location"); got != candidate {
		t.Fatalf("Location = %q, want %q", got, candidate)
	}
}

func TestHandleReleaseDownloadProxyServesCachedAsset(t *testing.T) {
	asset, tag := "rdev-client-linux-amd64", "v9.9.9"
	dir := t.TempDir()
	srv := NewServer()
	srv.DataDir = dir
	cachePath := filepath.Join(dir, "release-cache", tag, asset)
	if err := os.MkdirAll(filepath.Dir(cachePath), 0o755); err != nil {
		t.Fatal(err)
	}
	body := []byte("cached-binary-payload")
	if err := os.WriteFile(cachePath, body, 0o644); err != nil {
		t.Fatal(err)
	}

	/* The cached copy must be served from disk; with no reachable upstream
	 * (this asset/tag does not exist), any network access would fail the
	 * request instead. */
	req := httptest.NewRequest(http.MethodGet, "/download-release-proxy?asset="+asset+"&tag="+tag, nil)
	res := httptest.NewRecorder()
	srv.HandleReleaseDownloadProxy(res, req)
	if res.Code != http.StatusOK {
		t.Fatalf("status = %d, want %d", res.Code, http.StatusOK)
	}
	if got := res.Body.Bytes(); !bytes.Equal(got, body) {
		t.Fatalf("body = %q, want %q", got, body)
	}
	if got := res.Header().Get("Content-Disposition"); !strings.Contains(got, asset) {
		t.Fatalf("Content-Disposition = %q, want attachment naming %q", got, asset)
	}
}

func TestReleaseDownloadRejectsHTML(t *testing.T) {
	if !isHTMLContent([]byte("<!DOCTYPE html><html><body>not found</body></html>")) {
		t.Fatal("HTML error page was not detected")
	}
	if isHTMLContent([]byte{0x7f, 'E', 'L', 'F', 2, 1, 1, 0}) {
		t.Fatal("ELF header was misdetected as HTML")
	}

	path := filepath.Join(t.TempDir(), "asset")
	if err := os.WriteFile(path, []byte("\n  <html>error</html>"), 0o644); err != nil {
		t.Fatal(err)
	}
	if !cachedFileIsHTML(path) {
		t.Fatal("cached HTML file was not detected")
	}
	if err := os.WriteFile(path, []byte("binary payload"), 0o644); err != nil {
		t.Fatal(err)
	}
	if cachedFileIsHTML(path) {
		t.Fatal("plain payload was misdetected as HTML")
	}
}

func TestReleaseCachePathSkipsLatest(t *testing.T) {
	srv := NewServer()
	srv.DataDir = t.TempDir()
	if got := srv.releaseCachePath("latest", "x"); got != "" {
		t.Fatalf("latest tag must not be cached, got %q", got)
	}
	if got := srv.releaseCachePath("v1.0.0", "x"); got == "" {
		t.Fatal("concrete tag should produce a cache path")
	}
	srv.DataDir = ""
	if got := srv.releaseCachePath("v1.0.0", "x"); got != "" {
		t.Fatalf("empty DataDir disables caching, got %q", got)
	}
}

func TestReleaseDirServesLocalAssetsWithoutGitHub(t *testing.T) {
	dir := t.TempDir()
	assetDir := filepath.Join(dir, "v0.3.0")
	if err := os.MkdirAll(assetDir, 0o755); err != nil {
		t.Fatal(err)
	}
	body := []byte("local-release-payload")
	if err := os.WriteFile(filepath.Join(assetDir, "rdev-client-linux-amd64"), body, 0o644); err != nil {
		t.Fatal(err)
	}
	srv := NewServer()
	srv.ReleaseDir = dir

	/* Both the redirect and the streaming endpoint must serve the local
	 * file; with ReleaseDir set, no external URL is ever produced. */
	for _, path := range []string{
		"/download-release?asset=rdev-client-linux-amd64&tag=v0.3.0",
		"/download-release-proxy?asset=rdev-client-linux-amd64&tag=v0.3.0",
		"/download-release-proxy?asset=rdev-client-linux-amd64&tag=latest",
	} {
		req := httptest.NewRequest(http.MethodGet, path, nil)
		res := httptest.NewRecorder()
		if strings.HasPrefix(path, "/download-release?") {
			srv.HandleReleaseDownload(res, req)
		} else {
			srv.HandleReleaseDownloadProxy(res, req)
		}
		if res.Code != http.StatusOK {
			t.Fatalf("%s: status = %d, want %d", path, res.Code, http.StatusOK)
		}
		if got := res.Body.Bytes(); !bytes.Equal(got, body) {
			t.Fatalf("%s: body = %q, want %q", path, got, body)
		}
		if loc := res.Header().Get("Location"); loc != "" {
			t.Fatalf("%s: unexpected redirect to %q", path, loc)
		}
	}

	/* Missing assets must 404 locally, never fall back to GitHub. */
	req := httptest.NewRequest(http.MethodGet, "/download-release-proxy?asset=nope&tag=v0.3.0", nil)
	res := httptest.NewRecorder()
	srv.HandleReleaseDownloadProxy(res, req)
	if res.Code != http.StatusNotFound {
		t.Fatalf("missing asset: status = %d, want %d", res.Code, http.StatusNotFound)
	}
}

func TestLocalLatestReleaseTagPicksHighestSemver(t *testing.T) {
	dir := t.TempDir()
	for _, name := range []string{"v0.2.9", "v0.2.126", "v0.10.0", "v0.10.0-rc1", "junk", "v0.2"} {
		if err := os.Mkdir(filepath.Join(dir, name), 0o755); err != nil {
			t.Fatal(err)
		}
	}
	/* A regular file with a tag-like name must be ignored. */
	if err := os.WriteFile(filepath.Join(dir, "v9.9.9"), []byte("x"), 0o644); err != nil {
		t.Fatal(err)
	}
	if got := localLatestReleaseTag(dir, ""); got != "v0.10.0" {
		t.Fatalf("localLatestReleaseTag = %q, want v0.10.0", got)
	}

	srv := NewServer()
	srv.ReleaseDir = dir
	tag, fresh := srv.latestReleaseTag(context.Background())
	if tag != "v0.10.0" || !fresh {
		t.Fatalf("latestReleaseTag = %q fresh=%v, want v0.10.0 fresh=true", tag, fresh)
	}
}

func TestDesktopPointerMovesPreserveFinalPositionAndIndependentContacts(t *testing.T) {
	bc := &desktopBrowserConn{authOK: true, session: "drag", client: &ClientConn{Desktop: &protocol.DesktopCapabilities{Input: true}}, frameWidth: 800, frameHeight: 600}
	for i, typ := range []string{"cursor_move", "mouse_down", "mouse_move", "mouse_move", "mouse_move", "mouse_up"} {
		id := 1
		if i == 3 {
			id = 2 // A second contact must not consume the first contact's move.
		}
		got, ok := bc.prepareInput(desktopMsg{InputType: typ, PointerType: "touch", PointerID: id, X: 100 * i, Y: i, ShiftKey: true})
		if !ok || got.InputType != typ || got.PointerID != id || got.X != 100*i || !got.ShiftKey {
			t.Fatalf("input %d (%s) lost: %+v", i, typ, got)
		}
	}
}

func TestDesktopRequestNegotiatesKnownFormats(t *testing.T) {
	request := desktopRequestFromQuery(httptest.NewRequest(http.MethodGet, "/desktop?format=h264&encoderBackend=hardware", nil))
	if request.Format != "h264" || request.EncoderBackend != "hardware" {
		t.Fatalf("h264 request = %+v, want format=h264 encoderBackend=hardware", request)
	}
	request = desktopRequestFromQuery(httptest.NewRequest(http.MethodGet, "/desktop?format=unknown&encoderBackend=bogus", nil))
	if request.Format != "" || request.EncoderBackend != "" {
		t.Fatalf("unknown request = %+v, want empty format and encoderBackend", request)
	}
	merged := mergeDesktopRequest(
		desktopRequestFromQuery(httptest.NewRequest(http.MethodGet, "/desktop?format=h264&encoderBackend=cpu", nil)),
		desktopMsg{Op: "auth", Mode: "manual"},
	)
	if merged.EncoderBackend != "cpu" {
		t.Fatalf("auth lost encoderBackend: %+v", merged)
	}
}

func TestServerUpdateTargetPriority(t *testing.T) {
	srv := NewServer()
	if urlStr, only := srv.serverUpdateTarget(); urlStr != "" || only {
		t.Fatalf("without ReleaseDir: got (%q, %v), want (\"\", false)", urlStr, only)
	}
	srv.ReleaseDir = t.TempDir()
	srv.HTTPHost = "192.168.1.44:8480"
	if urlStr, only := srv.serverUpdateTarget(); urlStr != "http://192.168.1.44:8480" || !only {
		t.Fatalf("HTTPHost fallback: got (%q, %v)", urlStr, only)
	}
	if urlStr, only := srv.serverUpdateTarget("https://r.niceaigc.net"); urlStr != "https://r.niceaigc.net" || !only {
		t.Fatalf("reqBase priority: got (%q, %v)", urlStr, only)
	}
	srv.PublicServer = "tcp://r.geofun.cn:8481,kcp://r.geofun.cn:8482,wss://r.geofun.cn"
	if urlStr, only := srv.serverUpdateTarget("http://127.0.0.1:8480"); urlStr != "https://r.geofun.cn" || !only {
		t.Fatalf("PublicServer priority: got (%q, %v)", urlStr, only)
	}
	srv.TunnelBase = "wss://tunnel.example.com"
	if urlStr, only := srv.serverUpdateTarget(); urlStr != "https://tunnel.example.com" || !only {
		t.Fatalf("TunnelBase priority: got (%q, %v)", urlStr, only)
	}
}

func TestDesktopAuthPreservesAdaptiveRequest(t *testing.T) {
	base := desktopRequestFromQuery(httptest.NewRequest(http.MethodGet, "/desktop?fps=30&quality=75&width=1280&height=720&format=h264", nil))
	for _, mode := range []string{"auto", "manual"} {
		got := mergeDesktopRequest(base, desktopMsg{Op: "auth", Mode: mode})
		if got.FPS != 30 || got.Quality != 75 || got.Width != 1280 || got.Height != 720 || got.Format != "h264" {
			t.Errorf("%s auth lost negotiated stream settings: %+v", mode, got)
		}
	}
	if got := mergeDesktopRequest(base, desktopMsg{FPS: 120}); got.FPS != 120 {
		t.Errorf("high request FPS unexpectedly clamped: %d", got.FPS)
	}
	if got := mergeDesktopRequest(base, desktopMsg{FPS: 500}); got.FPS != 240 {
		t.Errorf("uncapped request FPS: %d", got.FPS)
	}
}

func TestDesktopH264QueueRetainsDependentFrames(t *testing.T) {
	bc := &desktopBrowserConn{request: protocol.Message{Format: "h264"}, frameCh: make(chan []byte, 4), done: make(chan struct{})}
	bc.enqueueFrame([]byte{1})
	bc.enqueueFrame([]byte{2})
	if first := <-bc.frameCh; !bytes.Equal(first, []byte{1}) {
		t.Fatalf("first H264 frame = %v, want [1]", first)
	}
	if second := <-bc.frameCh; !bytes.Equal(second, []byte{2}) {
		t.Fatalf("second H264 frame = %v, want [2]", second)
	}
}

func TestDesktopH264QueueOverflowClosesWithoutBlocking(t *testing.T) {
	bc := &desktopBrowserConn{request: protocol.Message{Format: "h264"}, frameCh: make(chan []byte, 1), done: make(chan struct{})}
	bc.enqueueFrame([]byte{1})
	// Second frame overflows a stalled browser queue: must return immediately
	// and close only this browser connection.
	done := make(chan struct{})
	go func() {
		bc.enqueueFrame([]byte{2})
		close(done)
	}()
	select {
	case <-done:
	case <-time.After(time.Second):
		t.Fatal("enqueueFrame blocked on full H.264 queue")
	}
	select {
	case <-bc.done:
	case <-time.After(time.Second):
		t.Fatal("stalled H.264 browser connection was not closed on overflow")
	}
}

func TestRegisterClientReplacesAuthenticatedReconnect(t *testing.T) {
	s := NewServer()
	oldConn := &gws.Conn{}

	newConn := &gws.Conn{}
	oldClient := &ClientConn{ID: "device", RequestedID: "device", InstanceID: "inst-1", Conn: oldConn, Sessions: make(map[string]*ProxySession), Forwards: make(map[string]*ProxyForward)}
	enrollIdentityTestClient(t, s, oldClient)
	newClient := &ClientConn{ID: "device", RequestedID: "device", InstanceID: "inst-2", DeviceIdentity: oldClient.DeviceIdentity, ReconnectProof: oldClient.ReconnectProof, Conn: newConn, Sessions: make(map[string]*ProxySession), Forwards: make(map[string]*ProxyForward)}

	if old, assigned, duplicate := s.registerClient(oldClient); old != nil || assigned != "device" || duplicate {
		t.Fatalf("first registration = (%#v, %q, %v), want nil device false", old, assigned, duplicate)
	}
	old, assigned, duplicate := s.registerClient(newClient)
	if old != oldClient || assigned != "device" || duplicate {
		t.Fatalf("same-instance reconnect = (%#v, %q, %v), want oldClient device false", old, assigned, duplicate)
	}
	if got := s.clients["device"]; got != newClient {
		t.Fatalf("current client = %#v, want newClient", got)
	}
	if _, ok := s.clients["device-2"]; ok {
		t.Fatal("same device reconnect should not allocate a suffixed ID")
	}
}

func TestRegisterClientDuplicateIDGetsSuffix(t *testing.T) {
	s := NewServer()
	first := &ClientConn{ID: "device", RequestedID: "device", InstanceID: "inst-1", Conn: &gws.Conn{}, Sessions: make(map[string]*ProxySession), Forwards: make(map[string]*ProxyForward)}
	second := &ClientConn{ID: "device", RequestedID: "device", InstanceID: "inst-2", Conn: &gws.Conn{}, Sessions: make(map[string]*ProxySession), Forwards: make(map[string]*ProxyForward)}
	enrollIdentityTestClient(t, s, first)
	enrollIdentityTestClient(t, s, second)

	if old, assigned, duplicate := s.registerClient(first); old != nil || assigned != "device" || duplicate {
		t.Fatalf("first registration = (%#v, %q, %v), want nil device false", old, assigned, duplicate)
	}
	old, assigned, duplicate := s.registerClient(second)
	if old != nil || assigned != "device-2" || duplicate {
		t.Fatalf("duplicate enrollment registration = (%#v, %q, %v), want nil device-2 false", old, assigned, duplicate)
	}
	if got := s.clients["device"]; got != first {
		t.Fatalf("original client = %#v, want first", got)
	}
	if got := s.clients["device-2"]; got != second {
		t.Fatalf("duplicate client = %#v, want second", got)
	}
}

func TestClientGPUDesktopAvailableFromCapabilities(t *testing.T) {
	s := NewServer()
	for _, backend := range []string{"rdev-desktop", "gpu-desktop-tunnel", "pipewire"} {
		client := &ClientConn{
			ID: "device-" + backend,
			Desktop: &protocol.DesktopCapabilities{
				Supported: true,
				Backends:  []string{backend},
			},
		}
		if !s.clientGPUDesktopAvailable(client) {
			t.Fatalf("clientGPUDesktopAvailable(%q) = false, want true", backend)
		}
	}
}

func TestClientGPUDesktopAvailableRequiresSupportedCapability(t *testing.T) {
	s := NewServer()
	client := &ClientConn{
		ID: "device",
		Desktop: &protocol.DesktopCapabilities{
			Supported: false,
			Backends:  []string{"rdev-desktop"},
		},
	}
	if s.clientGPUDesktopAvailable(client) {
		t.Fatal("clientGPUDesktopAvailable should ignore unsupported desktop capability")
	}
}

func TestUnregisterClientIgnoresStaleSocket(t *testing.T) {
	s := NewServer()
	oldConn := &gws.Conn{}
	newConn := &gws.Conn{}
	newClient := &ClientConn{ID: "device", Conn: newConn, Sessions: make(map[string]*ProxySession), Forwards: make(map[string]*ProxyForward)}
	s.clients["device"] = newClient

	if removed, ok := s.unregisterClient("device", oldConn); ok || removed != nil {
		t.Fatalf("stale unregister removed %#v", removed)
	}
	if got := s.clients["device"]; got != newClient {
		t.Fatalf("stale unregister changed current client to %#v", got)
	}
	removed, ok := s.unregisterClient("device", newConn)
	if !ok || removed != newClient {
		t.Fatalf("current unregister = (%#v, %v), want newClient true", removed, ok)
	}
	if got := s.clients["device"]; got != nil {
		t.Fatalf("current unregister should remove device, got %#v", got)
	}
}

func TestTerminalSessionEnvAdvertisesImageProtocols(t *testing.T) {
	env := strings.Join(terminalSessionEnv(), "\n")
	for _, want := range []string{
		"COLORTERM=truecolor",
		"TERM_PROGRAM=RDev",
		"RDEV_IMAGE_PROTOCOLS=sixel,iterm2,kitty",
	} {
		if !strings.Contains(env, want) {
			t.Fatalf("terminalSessionEnv() missing %q in %q", want, env)
		}
	}
}

func TestProxyForwardOpenAndFailSignals(t *testing.T) {
	fwd := &ProxyForward{OpenCh: make(chan struct{})}
	fwd.SignalOpen()
	select {
	case <-fwd.OpenCh:
	case <-time.After(time.Second):
		t.Fatal("expected open signal")
	}
	fwd.SignalOpen()

	failed := &ProxyForward{OpenCh: make(chan struct{})}
	failed.SignalFail("dial refused")
	select {
	case <-failed.OpenCh:
	case <-time.After(time.Second):
		t.Fatal("expected fail to signal open waiters")
	}
	if got := failed.FailError(); got != "dial refused" {
		t.Fatalf("FailError() = %q, want dial refused", got)
	}
}

func TestForwardRegisterLimitAndTCPFail(t *testing.T) {
	s := NewServer()
	s.MaxForwards = 1
	client := &ClientConn{ID: "device", Forwards: make(map[string]*ProxyForward)}
	first := &ProxyForward{ID: "f1", ClientID: "device", WriteCh: make(chan []byte), CloseCh: make(chan struct{}), OpenCh: make(chan struct{})}
	second := &ProxyForward{ID: "f2", ClientID: "device", WriteCh: make(chan []byte), CloseCh: make(chan struct{}), OpenCh: make(chan struct{})}

	if !s.RegisterForward(first, client) {
		t.Fatal("expected first forward registration to succeed")
	}
	if s.RegisterForward(second, client) {
		t.Fatal("expected second forward registration to hit limit")
	}

	closed := false
	first.CloseSSH = func() { closed = true }
	s.handleClientMessage(client, &protocol.Message{Type: protocol.MsgTCPFail, ForwardID: "f1", Error: "refused"})

	select {
	case <-first.OpenCh:
	case <-time.After(time.Second):
		t.Fatal("expected TCP fail to wake open waiters")
	}
	if !closed {
		t.Fatal("expected TCP fail to close SSH channel")
	}
	if first.FailError() != "refused" {
		t.Fatalf("FailError() = %q, want refused", first.FailError())
	}
	if got := s.getForward("f1"); got != nil {
		t.Fatalf("forward should be removed after TCP fail, got %#v", got)
	}
}

func TestReverseForwardOpenFailAndRegistry(t *testing.T) {
	s := NewServer()
	rev := &ReverseForward{ID: "listen-1", ClientID: "device", OpenCh: make(chan struct{})}
	s.RegisterReverseForward(rev)
	if got := s.getReverseForward("listen-1"); got != rev {
		t.Fatalf("getReverseForward() = %#v, want rev", got)
	}

	s.handleClientMessage(&ClientConn{ID: "device"}, &protocol.Message{Type: protocol.MsgTCPListenOK, ListenID: "listen-1", Port: 4321})
	select {
	case <-rev.OpenCh:
	case <-time.After(time.Second):
		t.Fatal("expected listen ok to wake waiters")
	}
	if port, errText := rev.Result(); port != 4321 || errText != "" {
		t.Fatalf("Result() = (%d, %q), want (4321, '')", port, errText)
	}

	failed := &ReverseForward{ID: "listen-2", ClientID: "device", OpenCh: make(chan struct{})}
	s.RegisterReverseForward(failed)
	s.handleClientMessage(&ClientConn{ID: "device"}, &protocol.Message{Type: protocol.MsgTCPListenOK, ListenID: "listen-2", Error: "bind failed"})
	select {
	case <-failed.OpenCh:
	case <-time.After(time.Second):
		t.Fatal("expected listen fail to wake waiters")
	}
	if _, errText := failed.Result(); errText != "bind failed" {
		t.Fatalf("listen fail error = %q, want bind failed", errText)
	}

	s.removeReverseForward("listen-1")
	if got := s.getReverseForward("listen-1"); got != nil {
		t.Fatalf("reverse forward should be removed, got %#v", got)
	}
}

func TestValidClientID(t *testing.T) {
	for _, id := range []string{"device", "PC-01", "my.host_1", "a", "Z9.-_"} {
		if !validClientID(id) {
			t.Fatalf("validClientID(%q) = false, want true", id)
		}
	}
	invalid := []string{
		"",           // empty
		"has space",  // space
		"slash/path", // slash
		"quote\"id",  // quote
		"colon:id",   // colon
		"unié",       // non-ASCII
		"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", // 65 chars
	}
	for _, id := range invalid {
		if validClientID(id) {
			t.Fatalf("validClientID(%q) = true, want false", id)
		}
	}
	// Boundary: exactly 64 chars is allowed.
	sixtyFour := ""
	for len(sixtyFour) < 64 {
		sixtyFour += "x"
	}
	if !validClientID(sixtyFour) {
		t.Fatal("validClientID(64 chars) = false, want true")
	}
}

func TestStaticPageHandlerFreshHTML(t *testing.T) {
	srv := &Server{}
	for _, method := range []string{http.MethodGet, http.MethodHead} {
		response := httptest.NewRecorder()
		srv.StaticPageHandler("app.html")(response, httptest.NewRequest(method, "/terminal", nil))
		if response.Code != 200 || response.Header().Get("Cache-Control") != "no-cache" || !strings.HasPrefix(response.Header().Get("Content-Type"), "text/html") {
			t.Fatalf("status=%d headers=%v", response.Code, response.Header())
		}
		if method == http.MethodHead && response.Body.Len() != 0 {
			t.Fatal("HEAD page has a body")
		}
	}
}
