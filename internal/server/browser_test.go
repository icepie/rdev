package server

import (
	"bufio"
	"context"
	"encoding/json"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/url"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/lxzan/gws"
)

func TestBrowserProxyRejectsReplacedDeviceConnection(t *testing.T) {
	s, old, transport := newProxyTestServer(t, "device", "")
	s.clients["device"] = &ClientConn{ID: "device"}
	local, remote := net.Pipe()
	defer local.Close()
	defer remote.Close()
	finished := make(chan struct{})
	go func() {
		defer close(finished)
		(&proxyConn{srv: s, conn: local, reader: bufio.NewReader(local), boundClient: old}).run()
	}()
	_, _ = io.WriteString(remote, "CONNECT example.test:443 HTTP/1.1\r\nHost: example.test:443\r\n\r\n")
	response, err := http.ReadResponse(bufio.NewReader(remote), nil)
	if err != nil {
		t.Fatal(err)
	}
	response.Body.Close()
	if response.StatusCode != 407 {
		t.Fatalf("replaced connection: %d", response.StatusCode)
	}
	<-finished
	if transport.lastMsg() != nil {
		t.Fatal("stale browser dialed through old device")
	}
}

func TestBrowserAPIRequiresAdminAndDeviceAuth(t *testing.T) {
	s, _, _ := newProxyTestServer(t, "device", "password")
	s.BrowserEnabled = true
	s.AdminToken = "admin"
	request := func(body, token string) int {
		req := httptest.NewRequest("POST", "/api/browser", strings.NewReader(body))
		req.Header.Set("X-RDev-Token", token)
		response := httptest.NewRecorder()
		s.HandleBrowserAPI(response, req)
		return response.Code
	}
	if got := request(`{"device":"device"}`, ""); got != 401 {
		t.Fatalf("unauthorized = %d", got)
	}
	if got := request(`{"device":"absent"}`, "admin"); got != 409 {
		t.Fatalf("offline = %d", got)
	}
	s.AdminToken = ""
	if got := request(`{"device":"device","password":"wrong"}`, ""); got != 403 {
		t.Fatalf("bad password = %d", got)
	}
	t.Setenv("RDEV_CHROME_PATH", "/does-not-exist/rdev-chrome")
	s.authLimiter.Success("device")
	if got := request(`{"device":"device","password":"password"}`, ""); got != 503 {
		t.Fatalf("missing Chrome = %d", got)
	}
	s.CloseBrowsers()
}

func TestBrowserViewScopesAssetsAndFiltersTargets(t *testing.T) {
	backend := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Header.Get("Authorization") != "" || r.Header.Get("Cookie") != "" || r.Header.Get("X-RDev-Token") != "" {
			t.Error("credentials forwarded to Chrome")
		}
		if r.URL.Path == "/json/list" {
			io.WriteString(w, `[{"id":"page","type":"page","title":"hello"},{"id":"worker","type":"service_worker"}]`)
			return
		}
		io.WriteString(w, r.URL.Path)
	}))
	defer backend.Close()
	endpoint, _ := url.Parse(backend.URL)
	ready := make(chan struct{})
	close(ready)
	s := NewServer()
	s.BrowserEnabled = true
	s.browsers = map[string]*browserSession{"device": {device: "device", capability: "cap", endpoint: endpoint, ready: ready}}
	for _, tc := range []struct {
		path   string
		status int
		body   string
	}{
		{"bad/targets", 404, ""}, {"cap/devtools/browser/root", 404, ""}, {"cap/json/version", 404, ""},
		{"cap/devtools/../json/version", 404, ""}, {"cap/devtools/entrypoints/inspector/inspector.js", 200, "/devtools/entrypoints/inspector/inspector.js"},
	} {
		req := httptest.NewRequest("GET", "/api/browser/view/"+tc.path, nil)
		req.Header.Set("Authorization", "Bearer secret")
		req.Header.Set("Cookie", "token=secret")
		req.Header.Set("X-RDev-Token", "secret")
		response := httptest.NewRecorder()
		s.HandleBrowserView(response, req)
		if response.Code != tc.status || (tc.body != "" && response.Body.String() != tc.body) {
			t.Fatalf("%s: %d %s", tc.path, response.Code, response.Body.String())
		}
	}
	response := httptest.NewRecorder()
	s.HandleBrowserView(response, httptest.NewRequest("GET", "/api/browser/view/cap/targets", nil))
	var targets []browserTarget
	if err := json.Unmarshal(response.Body.Bytes(), &targets); err != nil || len(targets) != 1 || targets[0].ID != "page" {
		t.Fatalf("targets: %s", response.Body)
	}
}

func TestBrowserConcurrentAttachSharesStartupFailure(t *testing.T) {
	t.Setenv("RDEV_CHROME_PATH", "/does-not-exist/rdev-chrome")
	s, client, _ := newProxyTestServer(t, "device", "")
	var wg sync.WaitGroup
	for i := 0; i < 8; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			if _, err := s.browserFor(context.Background(), client); err == nil {
				t.Error("expected startup failure")
			}
		}()
	}
	wg.Wait()
	s.CloseBrowsers()
}

func TestBrowserDisabledByDefault(t *testing.T) {
	s := NewServer()
	for _, test := range []struct {
		path   string
		handle http.HandlerFunc
	}{
		{"/api/browser", s.HandleBrowserAPI}, {"/api/browser/view/anything/targets", s.HandleBrowserView},
	} {
		response := httptest.NewRecorder()
		test.handle(response, httptest.NewRequest("GET", test.path, nil))
		if response.Code != http.StatusNotFound {
			t.Fatalf("%s returned %d", test.path, response.Code)
		}
	}
	for _, enabled := range []bool{false, true} {
		s.BrowserEnabled = enabled
		response := httptest.NewRecorder()
		s.HandleConfigAPI(response, httptest.NewRequest("GET", "/api/config", nil))
		var config map[string]string
		if err := json.Unmarshal(response.Body.Bytes(), &config); err != nil {
			t.Fatal(err)
		}
		if (config["browserEnabled"] == "true") != enabled {
			t.Fatalf("wrong browser capability: %v", config)
		}
	}
}

func TestConfigReportsDeviceAuthBypassOnlyForValidAdmin(t *testing.T) {
	s := NewServer()
	s.AdminToken = "admin-secret"
	for _, test := range []struct {
		name  string
		token string
		want  string
	}{
		{name: "missing", want: "false"},
		{name: "wrong", token: "wrong", want: "false"},
		{name: "valid", token: "admin-secret", want: "true"},
	} {
		t.Run(test.name, func(t *testing.T) {
			request := httptest.NewRequest("GET", "/api/config", nil)
			if test.token != "" {
				request.Header.Set("X-RDev-Token", test.token)
			}
			response := httptest.NewRecorder()
			s.HandleConfigAPI(response, request)
			var config map[string]string
			if err := json.Unmarshal(response.Body.Bytes(), &config); err != nil {
				t.Fatal(err)
			}
			if config["deviceAuthBypassed"] != test.want {
				t.Fatalf("deviceAuthBypassed = %q, want %q", config["deviceAuthBypassed"], test.want)
			}
		})
	}
}

func TestBrowserPreviewInjectsBridgeOnlyForEmbeddedView(t *testing.T) {
	const html = "<!DOCTYPE html><html><meta charset=\"utf-8\"><body>Chrome inspector</body></html>"
	backend := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { io.WriteString(w, html) }))
	defer backend.Close()
	endpoint, _ := url.Parse(backend.URL)
	ready := make(chan struct{})
	close(ready)
	s := NewServer()
	s.BrowserEnabled = true
	s.browsers = map[string]*browserSession{"device": {capability: "cap", endpoint: endpoint, ready: ready}}
	for _, mode := range []struct{ preview, localized bool }{{}, {preview: true}, {localized: true}, {preview: true, localized: true}} {
		query := url.Values{}
		if mode.preview {
			query.Set("rdevPreview", "1")
		}
		if mode.localized {
			query.Set("rdevLang", "zh")
		}
		path := "/api/browser/view/cap/devtools/inspector.html?" + query.Encode()
		response := httptest.NewRecorder()
		s.HandleBrowserView(response, httptest.NewRequest("GET", path, nil))
		body := response.Body.String()
		if response.Code != 200 || strings.Contains(body, "rdev-bridge.js") != mode.preview || strings.Contains(body, "rdev-locale.js") != mode.localized {
			t.Fatalf("mode %+v: %s", mode, body)
		}
		if !strings.Contains(body, "Chrome inspector") {
			t.Fatal("inspector document lost")
		}
		if mode.localized && strings.Count(body, "rdev-locale.js") != 1 {
			t.Fatal("locale bootstrap injected more than once")
		}
	}
}

type browserNavigateCDPHandler struct {
	gws.BuiltinEventHandler
	navigated chan string
}

func (h *browserNavigateCDPHandler) OnMessage(socket *gws.Conn, message *gws.Message) {
	defer message.Close()
	var request struct {
		ID     int    `json:"id"`
		Method string `json:"method"`
		Params struct {
			URL string `json:"url"`
		} `json:"params"`
	}
	if json.Unmarshal(message.Bytes(), &request) != nil || request.Method != "Page.navigate" {
		return
	}
	h.navigated <- request.Params.URL
	response, _ := json.Marshal(map[string]any{"id": request.ID, "result": map[string]any{"frameId": "frame-1"}})
	_ = socket.WriteMessage(gws.OpcodeText, response)
}

func TestBrowserViewNavigateUsesValidatedExistingTarget(t *testing.T) {
	handler := &browserNavigateCDPHandler{navigated: make(chan string, 1)}
	upgrader := gws.NewUpgrader(handler, nil)
	backend := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/json/list" {
			_, _ = io.WriteString(w, `[{"id":"page-1","type":"page"},{"id":"worker-1","type":"service_worker"}]`)
			return
		}
		if r.URL.Path != "/devtools/page/page-1" {
			http.NotFound(w, r)
			return
		}
		socket, err := upgrader.Upgrade(w, r)
		if err == nil {
			go socket.ReadLoop()
		}
	}))
	defer backend.Close()
	endpoint, _ := url.Parse(backend.URL)
	ready := make(chan struct{})
	close(ready)
	s := NewServer()
	s.BrowserEnabled = true
	s.browsers = map[string]*browserSession{"device": {device: "device", capability: "cap", endpoint: endpoint, ready: ready}}

	request := func(body string) *httptest.ResponseRecorder {
		t.Helper()
		response := httptest.NewRecorder()
		req := httptest.NewRequest(http.MethodPost, "/api/browser/view/cap/navigate", strings.NewReader(body))
		s.HandleBrowserView(response, req)
		return response
	}
	if response := request(`{"target":"../version","url":"https://example.test"}`); response.Code != http.StatusBadRequest {
		t.Fatalf("invalid target status = %d", response.Code)
	}
	if response := request(`{"target":"page-1","url":"javascript:alert(1)"}`); response.Code != http.StatusBadRequest {
		t.Fatalf("unsafe URL status = %d", response.Code)
	}
	if response := request(`{"target":"missing","url":"https://example.test"}`); response.Code != http.StatusNotFound {
		t.Fatalf("missing target status = %d", response.Code)
	}
	response := request(`{"target":"page-1","url":"https://example.test/path"}`)
	if response.Code != http.StatusNoContent {
		t.Fatalf("navigate status = %d, body=%s", response.Code, response.Body.String())
	}
	select {
	case got := <-handler.navigated:
		if got != "https://example.test/path" {
			t.Fatalf("navigated to %q", got)
		}
	case <-time.After(time.Second):
		t.Fatal("Chrome did not receive Page.navigate")
	}
}
