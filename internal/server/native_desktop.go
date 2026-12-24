package server

import (
	"bufio"
	"bytes"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"html"
	"io"
	"log"
	"net/http"
	"regexp"
	"strings"
	"time"

	"github.com/lxzan/gws"
	nxweb "rdev/clients/rdev-native/web"
)

const (
	nativeDesktopProxyPrefix = "/native-desktop"
	nativeDesktopAuthCookie  = "rdev_native_auth"
)

type nativeDesktopTunnelHandler struct {
	gws.BuiltinEventHandler
	srv      *Server
	deviceID string
	tunnel   *gpuDesktopTunnel
	client   *ClientConn
	proof    string
}

// HandleNativeDesktopTunnel accepts the device-side reverse tunnel used by
// native desktop hosts. The framing is shared with the GPU desktop tunnel:
// the server opens logical streams and the device proxies each one to its
// local native host.
func (s *Server) HandleNativeDesktopTunnel(w http.ResponseWriter, r *http.Request) {
	deviceID := strings.TrimSpace(r.URL.Query().Get("device"))
	if deviceID == "" {
		deviceID = strings.TrimSpace(r.URL.Query().Get("deviceId"))
	}
	if deviceID == "" {
		http.Error(w, "device is required", http.StatusBadRequest)
		return
	}
	client := s.clientByID(deviceID)
	if client == nil {
		http.Error(w, "device is not connected", http.StatusNotFound)
		return
	}
	identity := strings.TrimSpace(r.URL.Query().Get("deviceIdentity"))
	proof := strings.TrimSpace(r.URL.Query().Get("reconnectProof"))
	if identity != client.DeviceIdentity || !s.validateReconnectProof(identity, proof) {
		http.Error(w, "invalid device reconnect proof", http.StatusUnauthorized)
		return
	}
	if s.nativeDesktopAgentControlled(deviceID) {
		http.Error(w, "desktop is controlled by an agent", http.StatusLocked)
		return
	}

	handler := &nativeDesktopTunnelHandler{srv: s, deviceID: deviceID, client: client, proof: proof}
	upgrader := gws.NewUpgrader(handler, &gws.ServerOption{
		ReadMaxPayloadSize: 16 * 1024 * 1024,
		CheckUtf8Enabled:   false,
	})
	socket, err := upgrader.Upgrade(w, r)
	if err != nil {
		return
	}
	socket.ReadLoop()
}

func (s *Server) nativeDesktopAgentControlled(device string) bool {
	s.automationMu.Lock()
	defer s.automationMu.Unlock()
	lease, ok := s.desktopOwners[device]
	if !ok || lease.owner == nil || lease.cleaning || lease.manual > 0 {
		return false
	}
	return time.Now().Before(lease.until)
}

func (s *Server) closeNativeDesktopTunnel(device string) {
	s.nativeDesktopMu.Lock()
	tunnel := s.nativeDesktopTunnels[device]
	delete(s.nativeDesktopTunnels, device)
	s.nativeDesktopMu.Unlock()
	if tunnel != nil {
		tunnel.close()
	}
}

func (h *nativeDesktopTunnelHandler) OnOpen(socket *gws.Conn) {
	_ = socket.SetReadDeadline(time.Now().Add(gpuDesktopTunnelReadWait))
	tunnel := newGPUDesktopTunnel(h.deviceID, socket)
	if !h.srv.registerNativeDesktopTunnel(tunnel, h.client, h.proof) {
		tunnel.close()
		return
	}
	h.proof = ""
	h.tunnel = tunnel
	go tunnel.writeLoop()
}

func (h *nativeDesktopTunnelHandler) OnMessage(socket *gws.Conn, message *gws.Message) {
	defer message.Close()
	if h.tunnel == nil || message.Opcode != gws.OpcodeBinary {
		return
	}
	payload := message.Bytes()
	if len(payload) < 9 {
		return
	}
	frameType := payload[0]
	streamID := binary.BigEndian.Uint64(payload[1:9])
	body := payload[9:]
	switch frameType {
	case gpuDesktopTunnelFrameData:
		h.tunnel.dispatchData(streamID, body)
	case gpuDesktopTunnelFrameClose:
		h.tunnel.closeStream(streamID)
	}
}

func (h *nativeDesktopTunnelHandler) OnPing(socket *gws.Conn, payload []byte) {
	_ = socket.SetReadDeadline(time.Now().Add(gpuDesktopTunnelReadWait))
	_ = socket.SetWriteDeadline(time.Now().Add(gpuDesktopTunnelWriteWait))
	_ = socket.WritePong(payload)
}

func (h *nativeDesktopTunnelHandler) OnPong(socket *gws.Conn, payload []byte) {
	_ = socket.SetReadDeadline(time.Now().Add(gpuDesktopTunnelReadWait))
}

func (h *nativeDesktopTunnelHandler) OnClose(socket *gws.Conn, err error) {
	if h.tunnel != nil {
		h.srv.unregisterNativeDesktopTunnel(h.tunnel)
		h.tunnel.close()
	}
}

func (s *Server) registerNativeDesktopTunnel(tunnel *gpuDesktopTunnel, client *ClientConn, proof string) bool {
	if s.nativeDesktopAgentControlled(tunnel.deviceID) {
		return false
	}
	reg := s.identityRegistry()
	reg.mu.Lock()
	defer reg.mu.Unlock()
	if client == nil || tunnel.deviceID != client.ID || s.loadIdentityLocked(reg) != nil {
		return false
	}
	if !client.usesRDevViewer() && (client.NativeDesktop == nil || !client.NativeDesktop.Supported) {
		return false
	}
	record, ok := reg.records[client.DeviceIdentity]
	if !ok || record.Revoked || record.ClientID != client.ID || !constantTimeEqual(record.ProofHash, hashIdentityProof(proof)) {
		return false
	}
	s.mu.RLock()
	defer s.mu.RUnlock()
	if s.clients[client.ID] != client {
		return false
	}
	s.nativeDesktopMu.Lock()
	old := s.nativeDesktopTunnels[tunnel.deviceID]
	s.nativeDesktopTunnels[tunnel.deviceID] = tunnel
	s.nativeDesktopMu.Unlock()
	if old != nil {
		old.close()
	}
	log.Printf("native desktop tunnel registered: device=%s transport=%s", tunnel.deviceID, tunnel.nativeTransport())
	return true
}

func (t *gpuDesktopTunnel) nativeTransport() string {
	if t == nil {
		return ""
	}
	if t.stream != nil {
		return "quic"
	}
	return "ws"
}

func (s *Server) unregisterNativeDesktopTunnel(tunnel *gpuDesktopTunnel) {
	s.nativeDesktopMu.Lock()
	removed := s.nativeDesktopTunnels[tunnel.deviceID] == tunnel
	if removed {
		delete(s.nativeDesktopTunnels, tunnel.deviceID)
	}
	s.nativeDesktopMu.Unlock()
	if removed {
		log.Printf("native desktop tunnel unregistered: device=%s", tunnel.deviceID)
	}
}

func (s *Server) nativeDesktopTunnel(deviceID string) *gpuDesktopTunnel {
	s.nativeDesktopMu.RLock()
	tunnel := s.nativeDesktopTunnels[deviceID]
	s.nativeDesktopMu.RUnlock()
	return tunnel
}

func (s *Server) closeNativeDesktopTunnelForClient(deviceID string) {
	s.nativeDesktopMu.RLock()
	tunnel := s.nativeDesktopTunnels[deviceID]
	s.nativeDesktopMu.RUnlock()
	if tunnel != nil {
		tunnel.close()
	}
}

func nativeDesktopDeviceFromPath(path string) (string, bool) {
	rest := strings.TrimPrefix(path, nativeDesktopProxyPrefix)
	rest = strings.TrimPrefix(rest, "/")
	if rest == "" {
		return "", false
	}
	deviceID, _, _ := strings.Cut(rest, "/")
	deviceID = strings.TrimSpace(deviceID)
	return deviceID, deviceID != ""
}

func nativeDesktopPathPrefix(deviceID string) string {
	return nativeDesktopProxyPrefix + "/" + deviceID + "/"
}

// The scoped cookie authorizes subsequent requests without sending the
// device password to viewer scripts, the native host or other devices.
var nativePasswordKey = func() [32]byte {
	var key [32]byte
	rand.Read(key[:])
	return key
}()

const nativePasswordCookie = "rdev_nx_device"

func nativePasswordGrant(client *ClientConn) string {
	mac := hmac.New(sha256.New, nativePasswordKey[:])
	mac.Write([]byte(client.ID))
	mac.Write([]byte{0})
	mac.Write([]byte(client.Password))
	return hex.EncodeToString(mac.Sum(nil))
}

func serveNativeViewer(w http.ResponseWriter, r *http.Request, client *ClientConn) {
	prefix := nativeDesktopPathPrefix(client.ID)
	name := strings.TrimPrefix(r.URL.Path, prefix)
	if r.URL.Path == strings.TrimSuffix(prefix, "/") || name == "" || strings.HasPrefix(name, "display/") {
		name = "index.html"
	}
	if r.Method != http.MethodGet && r.Method != http.MethodHead {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	data, err := nxweb.Assets.ReadFile(name)
	if err != nil {
		http.NotFound(w, r)
		return
	}
	w.Header().Set("Cache-Control", "private, no-cache")
	w.Header().Set("Referrer-Policy", "no-referrer")
	if name == "index.html" {
		data = injectNativeDesktopBase(data, prefix)
		if client.usesRDevViewer() {
			data = bytes.Replace(data, []byte("<head>"), []byte("<head><script>window.__trRdev=true</script>"), 1)
		}
	}
	http.ServeContent(w, r, name, time.Time{}, bytes.NewReader(data))
}

// HandleNativeDesktopProxy serves the viewer locally and forwards the NX API
// through the authenticated device tunnel.
func (s *Server) HandleNativeDesktopProxy(w http.ResponseWriter, r *http.Request) {
	if !s.requireAuth(w, r) {
		return
	}
	if strings.EqualFold(r.Header.Get("Upgrade"), "websocket") && !requireOrigin(w, r) {
		return
	}
	deviceID, ok := nativeDesktopDeviceFromPath(r.URL.Path)
	if !ok {
		http.Error(w, "device is required", http.StatusBadRequest)
		return
	}
	client := s.clientByID(deviceID)
	if client == nil {
		http.Error(w, "device is not connected", http.StatusNotFound)
		return
	}
	if !client.usesRDevViewer() && (client.NativeDesktop == nil || !client.NativeDesktop.Supported) {
		http.Error(w, "native desktop is unavailable on this device", http.StatusConflict)
		return
	}
	passwordCookie, _ := r.Cookie(nativePasswordCookie)
	if client.Password != "" && !s.deviceAuthBypassed(r) &&
		(passwordCookie == nil || !constantTimeEqual(passwordCookie.Value, nativePasswordGrant(client))) {
		limitKey := deviceAuthLimitKey(requestClientIP(r), deviceID)
		if s.authLimiter.wait(limitKey) > 0 {
			http.Error(w, "too many authentication attempts", http.StatusTooManyRequests)
			return
		}
		if !constantTimeEqual(passwordFingerprint(r.URL.Query().Get("password")), passwordFingerprint(client.Password)) {
			s.authLimiter.fail(limitKey)
			http.Error(w, "wrong device password", http.StatusUnauthorized)
			return
		}
		s.authLimiter.success(limitKey)
		http.SetCookie(w, &http.Cookie{
			Name: nativePasswordCookie, Value: nativePasswordGrant(client),
			Path: nativeDesktopPathPrefix(deviceID), HttpOnly: true, SameSite: http.SameSiteStrictMode,
			Secure: r.TLS != nil || strings.EqualFold(r.Header.Get("X-Forwarded-Proto"), "https"),
		})
	}

	// A viewer navigation carries ?token= once. Keep it in a path-scoped
	// HttpOnly cookie so the native viewer's relative API calls stay authorized.
	if token := r.URL.Query().Get("token"); token != "" && s.authOK(r) {
		http.SetCookie(w, &http.Cookie{
			Name:     nativeDesktopAuthCookie,
			Value:    token,
			Path:     nativeDesktopPathPrefix(deviceID),
			HttpOnly: true,
			SameSite: http.SameSiteLaxMode,
			Secure:   r.TLS != nil || strings.EqualFold(r.Header.Get("X-Forwarded-Proto"), "https"),
		})
	}
	path := strings.TrimPrefix(r.URL.Path, nativeDesktopPathPrefix(deviceID))
	if path == "api/wake" || strings.HasPrefix(path, "api/wake/") {
		http.NotFound(w, r)
		return
	}
	if !strings.HasPrefix(path, "api/") && !strings.EqualFold(r.Header.Get("Upgrade"), "websocket") {
		serveNativeViewer(w, r, client)
		return
	}
	if client.usesRDevViewer() {
		switch {
		case path == "api/status" && r.Method == http.MethodGet:
			w.Header().Set("Cache-Control", "private, no-store")
			w.Header().Set("Content-Type", "application/json")
			_ = json.NewEncoder(w).Encode(client.Desktop)
		case path == "api/desktop" && strings.EqualFold(r.Header.Get("Upgrade"), "websocket"):
			s.serveDesktopWS(w, r, deviceID, client)
		default:
			http.NotFound(w, r)
		}
		return
	}
	if r.URL.Query().Has("token") || r.URL.Query().Has("password") {
		upstream := r.Clone(r.Context())
		query := upstream.URL.Query()
		query.Del("token")
		query.Del("password")
		upstream.URL.RawQuery = query.Encode()
		r = upstream
	}

	tunnel := s.nativeDesktopTunnel(deviceID)
	if tunnel == nil {
		// Registration and the separate tunnel socket arrive a few milliseconds
		// apart. Let an immediate click on the fresh device land instead of 502.
		deadline := time.Now().Add(2 * time.Second)
		for tunnel == nil && time.Now().Before(deadline) {
			time.Sleep(25 * time.Millisecond)
			tunnel = s.nativeDesktopTunnel(deviceID)
		}
	}
	if tunnel == nil {
		http.Error(w, "native desktop transport is not connected", http.StatusBadGateway)
		return
	}
	if strings.EqualFold(r.Header.Get("Upgrade"), "websocket") {
		s.proxyNativeDesktopWebSocket(w, r, tunnel, deviceID)
		return
	}
	proxyNativeDesktopHTTP(w, r, tunnel, deviceID)
}

func buildNativeDesktopRawRequest(r *http.Request, deviceID string, websocketUpgrade bool) ([]byte, string, error) {
	targetPath := strings.TrimPrefix(r.URL.Path, nativeDesktopProxyPrefix+"/"+deviceID)
	if targetPath == "" {
		targetPath = "/"
	}
	if !strings.HasPrefix(targetPath, "/") {
		targetPath = "/" + targetPath
	}
	if r.URL.RawQuery != "" {
		targetPath += "?" + r.URL.RawQuery
	}

	var out bytes.Buffer
	fmt.Fprintf(&out, "%s %s HTTP/1.1\r\n", r.Method, targetPath)
	out.WriteString("Host: 127.0.0.1\r\n")
	for key, values := range r.Header {
		if strings.EqualFold(key, "Host") ||
			strings.EqualFold(key, "X-Forwarded-For") ||
			strings.EqualFold(key, "X-TailRemote-Local") ||
			strings.EqualFold(key, "X-RDev-Token") ||
			strings.EqualFold(key, "Authorization") {
			continue
		}
		if strings.EqualFold(key, "Cookie") {
			for _, value := range values {
				if cookie := stripNativeDesktopAuthCookie(value); cookie != "" {
					fmt.Fprintf(&out, "Cookie: %s\r\n", cookie)
				}
			}
			continue
		}
		if !websocketUpgrade && strings.EqualFold(key, "Accept-Encoding") {
			continue
		}
		if strings.EqualFold(key, "Connection") {
			continue
		}
		for _, value := range values {
			fmt.Fprintf(&out, "%s: %s\r\n", key, value)
		}
	}
	if websocketUpgrade {
		out.WriteString("Connection: Upgrade\r\n")
	} else {
		out.WriteString("Connection: close\r\n")
	}
	out.WriteString("\r\n")
	if r.Body != nil {
		body, err := io.ReadAll(io.LimitReader(r.Body, gpuDesktopRequestBodyLimit+1))
		if err != nil {
			return nil, "", err
		}
		if len(body) > gpuDesktopRequestBodyLimit {
			return nil, "", fmt.Errorf("%w (limit %d bytes)", errGPUDesktopRequestTooLarge, gpuDesktopRequestBodyLimit)
		}
		_, _ = out.Write(body)
	}
	return out.Bytes(), targetPath, nil
}

func stripNativeDesktopAuthCookie(header string) string {
	parts := strings.Split(header, ";")
	kept := parts[:0]
	for _, part := range parts {
		name, _, _ := strings.Cut(strings.TrimSpace(part), "=")
		if name == nativeDesktopAuthCookie || name == nativePasswordCookie {
			continue
		}
		if strings.TrimSpace(part) != "" {
			kept = append(kept, strings.TrimSpace(part))
		}
	}
	return strings.Join(kept, "; ")
}

func nativeDesktopStreamReader(stream *gpuDesktopStream, tunnel *gpuDesktopTunnel) *gpuDesktopStreamReader {
	return &gpuDesktopStreamReader{stream: stream, tunnel: tunnel, idle: gpuDesktopTunnelReadWait}
}

func proxyNativeDesktopHTTP(w http.ResponseWriter, r *http.Request, tunnel *gpuDesktopTunnel, deviceID string) {
	stream, err := tunnel.openStream()
	if err != nil {
		http.Error(w, err.Error(), http.StatusBadGateway)
		return
	}
	defer tunnel.sendClose(stream.id)

	rawReq, targetPath, err := buildNativeDesktopRawRequest(r, deviceID, false)
	if err != nil {
		if errors.Is(err, errGPUDesktopRequestTooLarge) {
			http.Error(w, err.Error(), http.StatusRequestEntityTooLarge)
			return
		}
		http.Error(w, err.Error(), http.StatusBadRequest)
		return
	}
	if !tunnel.sendData(stream.id, rawReq) {
		http.Error(w, "native desktop tunnel send failed", http.StatusBadGateway)
		return
	}

	reader := nativeDesktopStreamReader(stream, tunnel)
	resp, err := http.ReadResponse(bufio.NewReaderSize(reader, gpuDesktopResponseHeaderSize), r)
	if err != nil {
		writeGPUDesktopProxyError(w, err, "response headers")
		return
	}
	defer resp.Body.Close()

	for key, values := range resp.Header {
		if strings.EqualFold(key, "Content-Length") ||
			strings.EqualFold(key, "Transfer-Encoding") ||
			strings.EqualFold(key, "Connection") {
			continue
		}
		for _, value := range values {
			w.Header().Add(key, value)
		}
	}
	w.WriteHeader(resp.StatusCode)
	if _, err := io.Copy(w, resp.Body); err != nil {
		if r.Context().Err() == nil {
			log.Printf("native desktop response truncated: device=%s path=%s err=%v", deviceID, targetPath, err)
		}
		panic(http.ErrAbortHandler)
	}
}

// nativeDesktopRootAttrRE matches root-relative URLs in HTML attributes. The
// upstream TailRemote viewer build uses absolute paths (/style.css, /app.js),
// which escape the /native-desktop/<device>/ mount unless rewritten.
var nativeDesktopRootAttrRE = regexp.MustCompile(`(?i)\b(href|src|action|poster)(\s*=\s*["'])(/[^"']*)`)

func prefixNativeDesktopRootURLs(body []byte, prefix string) []byte {
	base := strings.TrimSuffix(prefix, "/")
	if base == "" {
		return body
	}
	matches := nativeDesktopRootAttrRE.FindAllSubmatchIndex(body, -1)
	if len(matches) == 0 {
		return body
	}
	out := make([]byte, 0, len(body)+len(matches)*len(base))
	last := 0
	for _, m := range matches {
		urlStart, urlEnd := m[6], m[7]
		raw := body[urlStart:urlEnd]
		out = append(out, body[last:urlStart]...)
		if bytes.HasPrefix(raw, []byte("//")) || bytes.Equal(raw, []byte(base)) || bytes.HasPrefix(raw, []byte(base+"/")) {
			out = append(out, raw...)
		} else {
			out = append(out, base...)
			out = append(out, raw...)
		}
		last = urlEnd
	}
	out = append(out, body[last:]...)
	return out
}

func injectNativeDesktopBase(body []byte, prefix string) []byte {
	marker := []byte("<head>")
	idx := bytes.Index(body, marker)
	if idx < 0 {
		return body
	}
	body = prefixNativeDesktopRootURLs(body, prefix)
	// Recompute the head position in case an attribute before </head> changed
	// length (the head marker itself precedes those attributes and stays put).
	baseHref := html.EscapeString(prefix)
	prefixJSON, _ := json.Marshal(prefix)
	baseJSON, _ := json.Marshal(strings.TrimSuffix(prefix, "/"))
	// The shim runs before the viewer's inline scripts and modules. It keeps
	// root-absolute fetch/XHR/history URLs scoped to the RDev device mount so
	// bundled viewers built for a standalone tailnet host keep working.
	shim := fmt.Sprintf(`<head><base href="%s"><script>window.__trBasePath=%s;(function(){var b=%s,p=b+"/";function mp(u){if(typeof u!=="string")return u;if(u.slice(0,2)==="//")return u;var o=location.origin;if(u.indexOf(o+"/")===0)u=u.slice(o.length);if(u.charAt(0)!=="/"||u===b||u.indexOf(p)===0||u.indexOf("/native-desktop/")===0)return u;return b+u}var f=window.fetch;if(f)window.fetch=function(i,o){if(typeof i==="string")i=mp(i);else if(typeof URL!=="undefined"&&i instanceof URL){var v=mp(i.href);if(v!==i.href)i=v}return f.call(this,i,o)};var x=XMLHttpRequest.prototype.open;XMLHttpRequest.prototype.open=function(method,url){if(arguments.length>1)arguments[1]=mp(url);return x.apply(this,arguments)};var ps=history.pushState,rs=history.replaceState;history.pushState=function(s,t,u){return ps.call(this,s,t,mp(u))};history.replaceState=function(s,t,u){return rs.call(this,s,t,mp(u))};})();</script>`, baseHref, prefixJSON, baseJSON)
	injected := shim
	out := make([]byte, 0, len(body)+len(injected))
	out = append(out, body[:idx]...)
	out = append(out, injected...)
	out = append(out, body[idx+len(marker):]...)
	return out
}

func (s *Server) proxyNativeDesktopWebSocket(w http.ResponseWriter, r *http.Request, tunnel *gpuDesktopTunnel, deviceID string) {
	stream, err := tunnel.openStream()
	if err != nil {
		http.Error(w, err.Error(), http.StatusBadGateway)
		return
	}
	defer tunnel.sendClose(stream.id)

	rawReq, _, err := buildNativeDesktopRawRequest(r, deviceID, true)
	if err != nil {
		http.Error(w, err.Error(), http.StatusBadRequest)
		return
	}
	hijacker, ok := w.(http.Hijacker)
	if !ok {
		http.Error(w, "websocket hijack unsupported", http.StatusInternalServerError)
		return
	}
	clientConn, clientBuf, err := hijacker.Hijack()
	if err != nil {
		return
	}
	defer clientConn.Close()

	if !tunnel.sendData(stream.id, rawReq) {
		return
	}
	go func() {
		defer tunnel.sendClose(stream.id)
		_, _ = io.Copy(tunnelWriter{tunnel: tunnel, streamID: stream.id}, clientBuf.Reader)
	}()
	for {
		data, ok := <-stream.data
		if !ok {
			return
		}
		stream.release(data)
		if err := writeGPUDesktopBrowser(clientConn, data); err != nil {
			log.Printf("native desktop browser write failed: device=%s stream=%d bytes=%d err=%v", deviceID, stream.id, len(data), err)
			return
		}
	}
}

type tunnelWriter struct {
	tunnel   *gpuDesktopTunnel
	streamID uint64
}

func (w tunnelWriter) Write(p []byte) (int, error) {
	if !w.tunnel.sendData(w.streamID, p) {
		return 0, io.ErrClosedPipe
	}
	return len(p), nil
}
