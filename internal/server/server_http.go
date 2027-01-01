package server

import (
	"encoding/json"
	"io/fs"
	"net/http"
	"sort"
	"strings"
	"time"

	"rdev/internal/protocol"
	"rdev/internal/server/agentconfig"
	"rdev/internal/server/staticassets"
)

// Registration metadata is immutable after publication. Snapshot only pointers
// under the registry lock; session counters and telemetry own their own locks.
func (s *Server) snapshotClients() []*ClientConn {
	s.mu.RLock()
	clients := make([]*ClientConn, 0, len(s.clients))
	for _, c := range s.clients {
		clients = append(clients, c)
	}
	s.mu.RUnlock()
	return clients
}

func (s *Server) sortedClients() []*ClientConn {
	clients := s.snapshotClients()
	sort.Slice(clients, func(i, j int) bool { return clients[i].ID < clients[j].ID })
	return clients
}

type deviceInfo struct {
	ID                string                              `json:"id"`
	DisplayName       string                              `json:"displayName"`
	RequestedID       string                              `json:"requestedId,omitempty"`
	DeviceIdentity    string                              `json:"deviceIdentity,omitempty"`
	ConnectedAt       string                              `json:"connectedAt"`
	Version           string                              `json:"version,omitempty"`
	OS                string                              `json:"os,omitempty"`
	OSName            string                              `json:"osName,omitempty"`
	OSID              string                              `json:"osId,omitempty"`
	HasPassword       bool                                `json:"hasPassword"`
	FileOperations    []string                            `json:"fileOperations,omitempty"`
	Desktop           *protocol.DesktopCapabilities       `json:"desktop,omitempty"`
	NativeDesktop     *protocol.NativeDesktopCapabilities `json:"nativeDesktop,omitempty"`
	NativeIOTransport string                              `json:"nativeIOTransport,omitempty"`
	NativeTransport   string                              `json:"nativeTransport,omitempty"`
	GPUDesktop        bool                                `json:"gpuDesktop,omitempty"`
	AirhandDesktop    bool                                `json:"airhandDesktop,omitempty"`
	AirhandTransport  string                              `json:"airhandTransport,omitempty"`
	CanSelfUpdate     bool                                `json:"canSelfUpdate,omitempty"`
	CanSwitchFlavor   bool                                `json:"canSwitchFlavor,omitempty"`
	ClientFlavor      string                              `json:"clientFlavor,omitempty"`
	AvailableFlavors  []string                            `json:"availableFlavors,omitempty"`
	Region            *DeviceRegion                       `json:"region,omitempty"`
	Metrics           *protocol.MetricsSummary            `json:"metrics,omitempty"`
}

func nativeClientVersion(c *ClientConn) string {
	if c == nil {
		return ""
	}
	return displayClientVersion(c.Version)
}

func displayClientVersion(version string) string {
	if strings.HasPrefix(version, "tailremote/") {
		return "nx/" + strings.TrimPrefix(version, "tailremote/")
	}
	return version
}

func clientFlavor(c *ClientConn) string {
	if c == nil {
		return ""
	}
	v := strings.ToLower(strings.TrimSpace(c.Version))
	switch {
	case strings.HasPrefix(v, "go/"):
		return "go"
	case strings.HasPrefix(v, "rs/"), strings.HasPrefix(v, "rust/"):
		return "rust"
	case strings.HasPrefix(v, "nx/"), strings.HasPrefix(v, "tailremote/"):
		return "nx"
	case strings.HasPrefix(v, "android/"):
		return "android"
	}
	if summary := c.telemetrySummary(); summary != nil {
		switch strings.ToLower(strings.TrimSpace(summary.ClientFlavor)) {
		case "go":
			return "go"
		case "rust", "rs":
			return "rust"
		case "nx", "native":
			return "nx"
		case "android":
			return "android"
		}
	}
	if clientOS(c) == "android" {
		return "android"
	}
	return "go"
}

func normalizeClientArch(raw string) string {
	switch strings.ToLower(strings.TrimSpace(raw)) {
	case "amd64", "x86_64", "x64":
		return "amd64"
	case "arm64", "aarch64":
		return "arm64"
	case "386", "x86", "i386", "i686":
		return "386"
	case "arm", "armv7", "armv7l":
		return "armv7"
	default:
		return strings.ToLower(strings.TrimSpace(raw))
	}
}

func availableClientFlavors(c *ClientConn) []string {
	osName := clientOS(c)
	if osName == "" || osName == "android" {
		return nil
	}
	arch := ""
	if summary := c.telemetrySummary(); summary != nil {
		arch = normalizeClientArch(summary.Arch)
	}
	_, osID := c.telemetryOSInfo()
	switch osName {
	case "linux":
		switch strings.ToLower(strings.TrimSpace(osID)) {
		case "openwrt", "alpine":
			return []string{"go"}
		}
		switch arch {
		case "amd64":
			return []string{"go", "rust", "nx"}
		case "arm64":
			return []string{"go", "rust"}
		case "":
			return []string{"go", "rust"}
		default:
			return []string{"go"}
		}
	case "darwin":
		switch arch {
		case "arm64":
			return []string{"go", "rust", "nx"}
		case "amd64", "":
			return []string{"go", "rust"}
		default:
			return []string{"go"}
		}
	case "windows":
		switch arch {
		case "amd64":
			return []string{"go", "rust", "nx"}
		case "arm64", "":
			return []string{"go", "rust"}
		default:
			return []string{"go"}
		}
	default:
		return nil
	}
}

func (s *Server) describeDevice(c *ClientConn) deviceInfo {
	native := cloneNativeDesktopCapabilities(c.NativeDesktop)

	osName, osID := c.telemetryOSInfo()
	return deviceInfo{
		ID:                c.ID,
		DisplayName:       clientDisplayName(c),
		RequestedID:       c.RequestedID,
		DeviceIdentity:    c.DeviceIdentity,
		ConnectedAt:       c.ConnectedAt.Format(time.RFC3339),
		Version:           nativeClientVersion(c),
		OS:                clientOS(c),
		OSName:            osName,
		OSID:              osID,
		HasPassword:       c.Password != "",
		Desktop:           cloneDesktopCapabilities(c.Desktop),
		NativeDesktop:     native,
		NativeTransport:   s.nativeDesktopTunnel(c.ID).nativeTransport(),
		NativeIOTransport: c.nativeIOTransport(),
		FileOperations:    c.FileOperations,
		GPUDesktop:        s.clientGPUDesktopAvailable(c),
		AirhandDesktop:    s.clientAirhandAvailable(c),
		AirhandTransport:  s.clientAirhandTransport(c.ID),
		CanSelfUpdate:     c.CanSelfUpdate,
		CanSwitchFlavor:   c.CanSwitchFlavor,
		ClientFlavor:      clientFlavor(c),
		AvailableFlavors:  availableClientFlavors(c),
		Region:            s.resolveClientRegion(c),
		Metrics:           c.telemetrySummary(),
	}
}

// HandleAPI returns the list of connected clients as JSON
func (s *Server) HandleAPI(w http.ResponseWriter, r *http.Request) {
	if !s.requireAuth(w, r) {
		return
	}

	type clientInfo struct {
		deviceInfo
		InstanceID string `json:"instanceId,omitempty"`
		Sessions   int    `json:"sessions"`
		Forwards   int    `json:"forwards"`
		Password   string `json:"password,omitempty"`
	}

	/* ?passwords=1 includes each device's access password: the endpoint is
	 * admin-token protected, and the dashboard's copy-connection action uses
	 * it to substitute real credentials for the <password> placeholders. */
	includePasswords := r.URL.Query().Get("passwords") == "1"
	liveTelemetry := r.URL.Query().Get("live") == "1"

	snapshot := s.sortedClients()
	clients := make([]clientInfo, 0, len(snapshot))
	for _, c := range snapshot {
		info := clientInfo{deviceInfo: s.describeDevice(c), InstanceID: c.InstanceID}
		c.mu.Lock()
		info.Sessions, info.Forwards = len(c.Sessions), len(c.Forwards)
		c.mu.Unlock()
		if includePasswords {
			info.Password = c.Password
		}
		clients = append(clients, info)
	}
	if liveTelemetry {
		s.touchDashboardTelemetry(snapshot)
	}

	w.Header().Set("Content-Type", "application/json")
	json.NewEncoder(w).Encode(clients)
}

// HandleConfigAPI returns server configuration for the web UI.
// When AdminToken is configured, unauthenticated requests only receive the
// auth state needed to render the login screen (no internal IP/port/provider
// fingerprinting).
func (s *Server) HandleConfigAPI(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	if s.AdminToken != "" && !s.authOK(r) {
		json.NewEncoder(w).Encode(map[string]string{
			"authRequired":       "true",
			"deviceAuthBypassed": "false",
		})
		return
	}
	json.NewEncoder(w).Encode(map[string]string{
		"sshPort":            s.SSHPort,
		"httpHost":           s.HTTPHost,
		"tcpPort":            s.TCPPort,
		"kcpPort":            s.KCPPort,
		"proxyAddr":          s.ProxyAddr,
		"authRequired":       map[bool]string{true: "true", false: "false"}[s.AdminToken != ""],
		"deviceAuthBypassed": map[bool]string{true: "true", false: "false"}[s.deviceAuthBypassed(r)],
		"browserEnabled":     map[bool]string{true: "true", false: "false"}[s.BrowserEnabled],
		"agentEnabled":       map[bool]string{true: "true", false: "false"}[s.Agent != nil && s.Agent.Enabled()],
		"agentModel":         agentconfig.DefaultModelID(s.Agent),
		"agentProviders":     agentconfig.ProviderIDs(s.Agent),
	})
}

// HandleReleaseLatestAPI resolves an optional exact asset to a published release.
func (s *Server) HandleReleaseLatestAPI(w http.ResponseWriter, r *http.Request) {
	if r.URL.Query().Has("asset") {
		asset, _, ok := releaseDownloadParams(r)
		if !ok {
			http.Error(w, "bad asset", http.StatusBadRequest)
			return
		}
		tag, err := s.latestReleaseAssetTag(r.Context(), asset)
		if err != nil {
			writeReleaseResolutionError(w, err)
			return
		}
		w.Header().Set("Content-Type", "application/json")
		_ = json.NewEncoder(w).Encode(map[string]interface{}{"tag": tag, "asset": asset, "fresh": true})
		return
	}
	tag, fresh := s.latestReleaseTag(r.Context())
	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(map[string]interface{}{
		"tag":   tag,
		"fresh": fresh,
	})
}

// HandleTerminalAPI returns available devices for the terminal page
func (s *Server) HandleTerminalAPI(w http.ResponseWriter, r *http.Request) {
	if !s.requireAuth(w, r) {
		return
	}
	snapshot := s.sortedClients()
	devices := make([]deviceInfo, 0, len(snapshot))
	for _, c := range snapshot {
		devices = append(devices, s.describeDevice(c))
	}

	w.Header().Set("Content-Type", "application/json")
	json.NewEncoder(w).Encode(devices)
}

// StaticHandler returns an http.Handler for the embedded web UI
func (s *Server) StaticHandler() http.Handler {
	sub, err := fs.Sub(templateFS, "static")
	if err != nil {
		return http.NotFoundHandler()
	}
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/run.sh" || r.URL.Path == "/run.ps1" {
			s.serveRunner(w, r, sub)
			return
		}
		staticassets.Serve(w, r, sub, strings.TrimPrefix(r.URL.Path, "/"))
	})
}

// StaticPageHandler serves a named embedded UI page without exposing the .html suffix.
func (s *Server) StaticPageHandler(name string) http.HandlerFunc {
	sub, err := fs.Sub(templateFS, "static")
	if err != nil {
		return http.NotFound
	}
	return func(w http.ResponseWriter, r *http.Request) {
		staticassets.Serve(w, r, sub, name)
	}
}
