package server

import (
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/hex"
	"net/http"
	"strings"
	"time"
)

const (
	nativeDesktopProxyPrefix = "/native-desktop"
	nativeDesktopAuthCookie  = "rdev_native_auth"
)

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

// HandleNativeDesktopProxy serves the viewer locally and forwards the NX API
// through the authenticated device tunnel.
func (s *Server) HandleNativeDesktopProxy(w http.ResponseWriter, r *http.Request) {
	if !s.requireAuth(w, r) {
		return
	}
	if (strings.EqualFold(r.Header.Get("Upgrade"), "websocket") ||
		(r.Method != http.MethodGet && r.Method != http.MethodHead)) && !requireOrigin(w, r) {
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
	if client.NativeDesktop == nil || !client.NativeDesktop.Supported {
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
	if path == "api/webrtc-config" && r.Method == http.MethodGet {
		s.serveNativeDesktopICE(w, deviceID)
		return
	}
	if path == "api/wake" || strings.HasPrefix(path, "api/wake/") {
		http.NotFound(w, r)
		return
	}
	if !strings.HasPrefix(path, "api/") && !strings.EqualFold(r.Header.Get("Upgrade"), "websocket") {
		serveNativeViewer(w, r, client)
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
