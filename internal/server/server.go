package server

import (
	"crypto/subtle"
	"embed"
	"log"
	"net"
	"net/http"
	"net/url"
	"regexp"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"rdev/internal/geoip"
	"rdev/internal/protocol"
	"rdev/internal/server/agentconfig"
	"rdev/internal/server/agentutil"
	"rdev/internal/server/ratelimit"

	"github.com/lxzan/gws"
	gossh "golang.org/x/crypto/ssh"
)

//go:embed static
var templateFS embed.FS

const sessionHistoryLimit = 1024 * 1024

// Type aliases preserve the public server API for cmd/rdev-server and tests.
type (
	AgentModelConfig = agentconfig.ModelConfig
	AgentProvider    = agentconfig.Provider
	AgentConfig      = agentconfig.Config
)

var (
	LoadAgentConfig = agentconfig.Load

	requireOrigin      = ratelimit.RequireOrigin
	requestClientIP    = ratelimit.RequestClientIP
	remoteAddrIP       = ratelimit.RemoteAddrIP
	deviceAuthLimitKey = ratelimit.DeviceAuthLimitKey
	newAuthRateLimiter = ratelimit.NewAuthLimiter
)

const enrollBurstPerIP = ratelimit.EnrollBurstPerIP

// clientIDPattern whitelists device IDs: the ID is reused as SSH username, URL
// query parameter, log identifier and map key across the server, so restrict it
// to a safe printable set with a bounded length.
var clientIDPattern = regexp.MustCompile(`^[A-Za-z0-9._-]{1,64}$`)

func validClientID(id string) bool {
	return clientIDPattern.MatchString(id)
}

const (
	wsWriteWait      = 10 * time.Second
	wsReadWait       = 75 * time.Second
	wsPingPeriod     = 25 * time.Second
	releaseLatestTTL = 5 * time.Minute

	releaseDownloadProbeBytes   = 64 * 1024
	releaseDownloadProbeTimeout = 4 * time.Second
	releaseDownloadChoiceTTL    = 10 * time.Minute
)

var releaseDownloadMirrors = []string{
	"gh.idayer.com",
	"gh.ddlc.top",
	"gh-proxy.com",
	"ghfast.top",
	"ghproxy.net",
	"ghproxy.cc",
	"gh-proxy.net",
	"ghproxy.cfd",
	"github.moeyy.xyz",
	"hub.gitmirror.com",
	"ghproxy.1888866.xyz",
	"ghproxy.sakuramoe.dev",
}

type releaseDownloadChoice struct {
	url       string
	expiresAt time.Time
}

var (
	releaseDownloadChoiceMu sync.Mutex
	releaseDownloadChoices  = make(map[string]releaseDownloadChoice)
)

// ClientConn represents a connected client device
type ClientConn struct {
	nativeIO                atomic.Pointer[nativeIO]
	supportsNativeIO        bool
	supportsNativeTelemetry bool
	ID                      string
	DisplayName             string
	RequestedID             string
	InstanceID              string
	DeviceIdentity          string
	ReconnectProof          string
	Version                 string
	OS                      string
	RemoteIP                string
	Geo                     *geoip.Info
	Conn                    *gws.Conn
	Transport               DeviceTransport
	ConnectedAt             time.Time
	Password                string
	Sessions                map[string]*ProxySession
	Forwards                map[string]*ProxyForward
	FileOperations          []string
	FileRTC                 bool
	TerminalRTC             bool
	Desktop                 *protocol.DesktopCapabilities
	NativeDesktop           *protocol.NativeDesktopCapabilities
	ConfinedDownloads       bool
	CanSelfUpdate           bool
	CanSwitchFlavor         bool
	Telemetry               *deviceTelemetry
	writeMu                 sync.Mutex
	mu                      sync.Mutex
}

// clientOS reports a canonical GOOS name, falling back to desktop metadata
// for clients that predate the clientOS registration field.
func clientOS(c *ClientConn) string {
	if c == nil {
		return ""
	}
	osName := strings.TrimSpace(c.OS)
	if osName == "" && c.Desktop != nil {
		osName = strings.TrimSpace(c.Desktop.Platform)
	}
	switch osName = strings.ToLower(osName); osName {
	case "macos", "mac", "osx", "mac os x":
		return "darwin"
	case "win32", "win64", "win":
		return "windows"
	default:
		return osName
	}
}

func clientDisplayName(c *ClientConn) string {
	if name := strings.TrimSpace(c.DisplayName); name != "" {
		return name
	}
	return c.ID
}

type rejectLogEntry struct {
	lastLogged time.Time
	suppressed int
}

const (
	rejectLogWindow     = 5 * time.Minute
	maxRejectLogEntries = 512
)

func (s *Server) logRejectedRegistration(transport, remoteIP, clientID, version, identity string, authErr error) {
	if authErr == nil {
		return
	}
	key := transport + "\x00" + remoteIP + "\x00" + clientID + "\x00" + version + "\x00" + identity + "\x00" + authErr.Error()
	now := time.Now()
	s.rejectLogMu.Lock()
	if s.rejectLog == nil {
		s.rejectLog = make(map[string]*rejectLogEntry)
	}
	entry, ok := s.rejectLog[key]
	if ok && now.Sub(entry.lastLogged) < rejectLogWindow {
		entry.suppressed++
		s.rejectLogMu.Unlock()
		return
	}
	suppressed := 0
	if ok {
		suppressed = entry.suppressed
		entry.lastLogged = now
		entry.suppressed = 0
	} else {
		if len(s.rejectLog) >= maxRejectLogEntries {
			for k, v := range s.rejectLog {
				if now.Sub(v.lastLogged) >= rejectLogWindow {
					delete(s.rejectLog, k)
				}
			}
			if len(s.rejectLog) >= maxRejectLogEntries {
				s.rejectLog = make(map[string]*rejectLogEntry)
			}
		}
		s.rejectLog[key] = &rejectLogEntry{lastLogged: now}
	}
	s.rejectLogMu.Unlock()

	if suppressed > 0 {
		log.Printf("rejected registration transport=%s remote=%s clientId=%q version=%q identity=%q: %v (suppressed %d repeats)", transport, remoteIP, clientID, version, identity, authErr, suppressed)
		return
	}
	log.Printf("rejected registration transport=%s remote=%s clientId=%q version=%q identity=%q: %v", transport, remoteIP, clientID, version, identity, authErr)
}

// Server manages WebSocket clients and SSH proxy
type Server struct {
	health                  serverHealth
	schedulerMu             sync.Mutex
	scheduler               *Scheduler
	automationMu            sync.Mutex
	desktopOwners           map[string]desktopAutomationLease
	BrowserEnabled          bool                 // explicit opt-in for server-hosted Chrome
	WebRTCEnabled           bool                 // explicit opt-in for browser-device desktop WebRTC
	WebRTCICEServers        []protocol.IceServer // nil uses legacy STUN; empty explicitly uses host candidates only
	NativeDesktopICE        NativeDesktopICEConfig
	browserMu               sync.Mutex
	browsers                map[string]*browserSession
	clients                 map[string]*ClientConn
	deviceWatchers          map[chan struct{}]struct{}
	mu                      sync.RWMutex
	sessions                map[string]*ProxySession
	sessMu                  sync.RWMutex
	forwards                map[string]*ProxyForward
	fwdMu                   sync.RWMutex
	revForwards             map[string]*ReverseForward
	revMu                   sync.RWMutex
	fileResults             map[string]chan *protocol.Message
	fileRequests            map[string]*fileRequestRoute
	fileTasks               map[string]*fileTaskRoute
	mediaMu                 sync.Mutex
	mediaGrants             map[string]mediaGrant
	mediaSlots              chan struct{}
	telemetryInspectMu      sync.Mutex
	telemetryInspectWaiters map[string]telemetryInspectWaiter
	clientUpdateMu          sync.Mutex
	clientUpdateWaiters     map[string]clientUpdateWaiter
	fileMu                  sync.RWMutex
	agentFileReqs           map[string]chan *protocol.Message
	agentFileTasks          map[string]*agentFileTask
	agentFileMu             sync.Mutex
	desktops                map[string]*desktopRoute
	desktopMu               sync.RWMutex
	gpuDesktopMu            sync.RWMutex
	gpuDesktopTunnels       map[string]*gpuDesktopTunnel
	nativeDesktopMu         sync.RWMutex
	nativeDesktopTunnels    map[string]*gpuDesktopTunnel
	airhandMu               sync.RWMutex
	airhandQUIC             map[string]*airhandQUICPeer
	airhandWS               map[string]*airhandWSPeer
	airhandQUICRunning      bool
	airhandQUICAddr         string
	airhandQUICFingerprint  string
	proxyTunnelsMu          sync.Mutex
	proxyTunnels            map[string]*proxyTunnelPending
	releaseLatestMu         sync.Mutex
	releaseLatestTag        string
	releaseLatestAt         time.Time
	releaseLatestAssets     map[string]releaseAssetTag
	upgrader                *gws.Upgrader
	authLimiter             *ratelimit.AuthLimiter   // per-(IP, device) password brute-force throttle
	adminLimiter            *ratelimit.AuthLimiter   // per-IP admin token brute-force throttle
	enrollLimiter           *ratelimit.EnrollLimiter // per-IP new device identity creation throttle
	rejectLogMu             sync.Mutex
	rejectLog               map[string]*rejectLogEntry
	pendingStreamSlots      chan struct{} // bounds concurrent unregistered TCP/KCP handshakes
	uploadSlots             chan struct{} // bounds concurrent 100MB /api/upload bodies
	agentStoreOnce          sync.Once
	agentStoreMu            sync.RWMutex
	agentStoreInst          *agentSessionStore
	agentFileMutations      agentutil.FileMutations
	agentSessionsMu         sync.Mutex
	agentSessions           map[string]*agentSessionEntry // per-device agent state, owned by the server
	agentEvictOnce          sync.Once
	agentMaintenance        agentMaintenance
	agentWG                 sync.WaitGroup // server-owned agent goroutines (turns/probes)

	// Public config (set by main) for API/UI
	SSHPort          string // e.g. "2222"
	HTTPHost         string // e.g. "192.168.1.100:8080"
	PublicServer     string // explicit client endpoint list; avoids deriving from HTTP Host
	TunnelBase       string // optional ws(s):// base advertised for tcp-tunnel dial-backs
	TCPPort          string
	KCPPort          string
	AdminToken       string // optional token for web APIs and browser WebSockets
	ProxyAddr        string // optional HTTP/SOCKS5 proxy listen address
	MaxSessions      int    // maximum concurrent sessions per device
	MaxForwards      int    // maximum concurrent forwards per device
	BatchConcurrency int    // maximum concurrent batch operations
	ReleaseVersion   string // server release version, injected by main

	// LLM agent (browser /agent endpoint). Agent is the multi-provider model
	// configuration; nil or no provider with an API key disables the agent.
	// The AgentBaseURL/AgentAPIKey/AgentModel fields are the single-model
	// flag values main uses to synthesize Agent.
	Agent         *AgentConfig
	AgentBaseURL  string // OpenAI-compatible endpoint root
	AgentAPIKey   string
	AgentModel    string
	AgentMaxTurns int

	// Agent session persistence: JSONL history per device under
	// DataDir/agent/sessions. AgentSessionTTL <= 0 disables persistence and
	// the TTL cleanup entirely.
	DataDir         string
	GeoIPPath       string
	geoResolver     *geoip.Resolver
	geoOnce         sync.Once
	regions         *deviceRegionStore
	regionsOnce     sync.Once
	AgentSessionTTL time.Duration
	identity        *identityRegistry
	identityOnce    sync.Once

	// ReleaseDir, when set, makes release downloads fully local: assets are
	// served from <ReleaseDir>/<tag>/<asset> and no GitHub/mirror URL is ever
	// contacted or handed out. Empty keeps the GitHub proxy/redirect flow
	// (with the DataDir disk cache in front of it).
	ReleaseDir string
}

// NewServer creates a new Server
func NewServer() *Server {
	s := &Server{
		health:               serverHealth{startedAt: time.Now()},
		clients:              make(map[string]*ClientConn),
		identity:             &identityRegistry{records: make(map[string]identityRecord)},
		sessions:             make(map[string]*ProxySession),
		forwards:             make(map[string]*ProxyForward),
		revForwards:          make(map[string]*ReverseForward),
		fileResults:          make(map[string]chan *protocol.Message),
		fileRequests:         make(map[string]*fileRequestRoute),
		fileTasks:            make(map[string]*fileTaskRoute),
		agentFileReqs:        make(map[string]chan *protocol.Message),
		agentFileTasks:       make(map[string]*agentFileTask),
		desktops:             make(map[string]*desktopRoute),
		gpuDesktopTunnels:    make(map[string]*gpuDesktopTunnel),
		nativeDesktopTunnels: make(map[string]*gpuDesktopTunnel),
		airhandQUIC:          make(map[string]*airhandQUICPeer),
		airhandWS:            make(map[string]*airhandWSPeer),
		proxyTunnels:         make(map[string]*proxyTunnelPending),
		MaxSessions:          256,
		WebRTCICEServers:     []protocol.IceServer{{URLs: []string{"stun:stun.l.google.com:19302"}}},
		MaxForwards:          1024,
		BatchConcurrency:     runtime.GOMAXPROCS(0) * 8,
		authLimiter:          ratelimit.NewAuthLimiter(),
		adminLimiter:         ratelimit.NewAuthLimiter(),
		enrollLimiter:        ratelimit.NewEnrollLimiter(),
		pendingStreamSlots:   make(chan struct{}, 128),
		uploadSlots:          make(chan struct{}, 8),
	}
	s.upgrader = gws.NewUpgrader(&wsHandler{srv: s}, &gws.ServerOption{
		ReadMaxPayloadSize: 16 * 1024 * 1024,
		ParallelGolimit:    runtime.GOMAXPROCS(0),
		PermessageDeflate: gws.PermessageDeflate{
			Enabled:               true,
			ServerContextTakeover: true,
			ClientContextTakeover: true,
			// gws defaults to 12 with takeover, but OkHttp cannot negotiate
			// client_max_window_bits. 15 accepts its standard 32 KiB window.
			ClientMaxWindowBits: 15,
			Threshold:           256,
		},
	})
	return s
}

func (h *wsHandler) handleRegister(socket *gws.Conn, msg *protocol.Message) {
	if id, _ := socket.Session().Load("clientID"); id != nil {
		_ = socket.WriteClose(1008, []byte("connection already registered"))
		return
	}
	if msg.ClientID == "" {
		socket.WriteClose(1000, nil)
		return
	}

	clientID := strings.TrimSpace(msg.ClientID)
	if !validClientID(clientID) {
		// Security: reject unsafe/oversized IDs instead of letting them flow
		// into SSH usernames, URLs and logs.
		log.Printf("rejected registration with invalid client ID %q", clientID)
		socket.WriteClose(1000, nil)
		return
	}
	identity := strings.TrimSpace(msg.DeviceIdentity)
	remoteIP, _ := socket.Session().Load("remoteIP")
	remoteIPStr, _ := remoteIP.(string)
	assignedID, proof, _, authErr := h.srv.authenticateRegistrationFrom(remoteIPStr, identity, clientID, msg.ReconnectProof)
	if authErr != nil {
		h.srv.logRejectedRegistration("ws", remoteIPStr, clientID, msg.ClientVersion, identity, authErr)
		socket.WriteClose(1008, []byte("identity authentication failed"))
		return
	}
	clientID = assignedID
	instanceID := strings.TrimSpace(msg.InstanceID)
	client := &ClientConn{
		ID:                      clientID,
		DisplayName:             strings.TrimSpace(msg.DisplayName),
		RequestedID:             clientID,
		InstanceID:              instanceID,
		DeviceIdentity:          identity,
		ReconnectProof:          msg.ReconnectProof,
		Version:                 msg.ClientVersion,
		OS:                      msg.ClientOS,
		RemoteIP:                remoteIPStr,
		Geo:                     h.srv.lookupClientGeo(remoteIPStr),
		Conn:                    socket,
		Transport:               &wsDeviceTransport{conn: socket},
		ConnectedAt:             time.Now(),
		Password:                msg.Password,
		Desktop:                 cloneDesktopCapabilities(msg.DesktopCapabilities),
		NativeDesktop:           cloneNativeDesktopCapabilities(msg.NativeDesktop),
		supportsNativeIO:        msg.NativeIO && strings.HasPrefix(msg.ClientVersion, "nx/"),
		supportsNativeTelemetry: msg.NativeTelemetry && msg.NativeIO && strings.HasPrefix(msg.ClientVersion, "nx/"),
		FileOperations:          append([]string(nil), msg.FileOperations...),
		FileRTC:                 msg.FileRTC,
		TerminalRTC:             msg.TerminalRTC,
		ConfinedDownloads:       msg.ConfinedDownloads,
		CanSelfUpdate:           msg.CanSelfUpdate,
		CanSwitchFlavor:         msg.CanSwitchFlavor,
		Sessions:                make(map[string]*ProxySession),
		Forwards:                make(map[string]*ProxyForward),
	}
	if name := h.srv.registeredDisplayName(identity); name != "" {
		client.DisplayName = name
	}

	old, assignedID, duplicate := h.srv.registerClient(client)
	if assignedID == "" {
		h.srv.failRegistration(client)
		return
	}
	socket.Session().Store("clientID", assignedID)

	if old != nil && old.Transport != client.Transport {
		log.Printf("client reconnected: requested=%s assigned=%s", clientID, assignedID)
		closeClientResources(h.srv, old)
		if old.Transport != nil {
			_ = old.Transport.Close("connection replaced")
		}
	} else if duplicate {
		log.Printf("client duplicate ID assigned: requested=%s assigned=%s", clientID, assignedID)
	} else {
		log.Printf("client registered: %s", assignedID)
	}
	reqBaseVal, _ := socket.Session().Load("httpBase")
	reqBase, _ := reqBaseVal.(string)
	updateURL, serverOnly := h.srv.serverUpdateTarget(reqBase)
	client.Send(&protocol.Message{
		NativeQUICFingerprint: h.srv.nativeQUICFingerprint(client),
		NativeIO:              client.supportsNativeIO,
		NativeTelemetry:       client.supportsNativeTelemetry,
		Type:                  protocol.MsgRegister,
		ClientID:              assignedID,
		InstanceID:            instanceID,
		DeviceIdentity:        identity,
		ReconnectProof:        proof,
		SSHPort:               h.srv.SSHPort,
		HTTPHost:              h.srv.HTTPHost,
		TunnelBase:            h.srv.TunnelBase,
		UpdateServerURL:       updateURL,
		ServerUpdateOnly:      serverOnly,
	})
	go h.srv.clientPingLoop(client)
}

func httpBaseFromEndpoint(raw string) string {
	raw = strings.TrimSpace(raw)
	if raw == "" {
		return ""
	}
	switch {
	case strings.HasPrefix(raw, "wss://"):
		raw = "https://" + strings.TrimPrefix(raw, "wss://")
	case strings.HasPrefix(raw, "ws://"):
		raw = "http://" + strings.TrimPrefix(raw, "ws://")
	case strings.HasPrefix(raw, "https://"), strings.HasPrefix(raw, "http://"):
	default:
		return ""
	}
	u, err := url.Parse(raw)
	if err != nil || u.Host == "" {
		return ""
	}
	return u.Scheme + "://" + u.Host
}

func httpBaseFromServerList(list string) string {
	var httpFallback string
	for _, part := range strings.Split(list, ",") {
		base := httpBaseFromEndpoint(part)
		if base == "" {
			continue
		}
		if strings.HasPrefix(base, "https://") {
			return base
		}
		if httpFallback == "" {
			httpFallback = base
		}
	}
	return httpFallback
}

// serverUpdateTarget returns the public HTTP base URL advertised to clients
// when local server-hosted updates (--release-dir) are enabled.
func (s *Server) serverUpdateTarget(reqBase ...string) (string, bool) {
	if s == nil || strings.TrimSpace(s.ReleaseDir) == "" {
		return "", false
	}
	if base := httpBaseFromEndpoint(s.TunnelBase); base != "" {
		return base, true
	}
	if base := httpBaseFromServerList(s.PublicServer); base != "" {
		return base, true
	}
	if len(reqBase) > 0 {
		if base := httpBaseFromEndpoint(reqBase[0]); base != "" {
			return base, true
		}
	}
	if host := strings.TrimSpace(s.HTTPHost); host != "" {
		if base := httpBaseFromEndpoint(host); base != "" {
			return base, true
		}
		return "http://" + host, true
	}
	return "", true
}

func cloneDesktopCapabilities(caps *protocol.DesktopCapabilities) *protocol.DesktopCapabilities {
	if caps == nil {
		return nil
	}
	clone := *caps
	if caps.Backends != nil {
		clone.Backends = append([]string(nil), caps.Backends...)
	}
	if caps.InputBackends != nil {
		clone.InputBackends = append([]string(nil), caps.InputBackends...)
	}
	if caps.InputOptions != nil {
		clone.InputOptions = append([]protocol.DesktopInputBackend(nil), caps.InputOptions...)
		for i := range clone.InputOptions {
			clone.InputOptions[i].Kinds = append([]string(nil), caps.InputOptions[i].Kinds...)
			clone.InputOptions[i].Requires = append([]string(nil), caps.InputOptions[i].Requires...)
		}
	}
	if caps.VideoCodecs != nil {
		clone.VideoCodecs = append([]string(nil), caps.VideoCodecs...)
	}
	if caps.EncoderBackends != nil {
		clone.EncoderBackends = append([]string(nil), caps.EncoderBackends...)
	}
	if caps.Sources != nil {
		clone.Sources = append([]protocol.DesktopSource(nil), caps.Sources...)
	}
	return &clone
}

func cloneNativeDesktopCapabilities(caps *protocol.NativeDesktopCapabilities) *protocol.NativeDesktopCapabilities {
	if caps == nil {
		return nil
	}
	clone := *caps
	return &clone
}

func (s *Server) clientGPUDesktopAvailable(client *ClientConn) bool {
	if client == nil {
		return false
	}
	if s.gpuDesktopTunnel(client.ID) != nil {
		return true
	}
	return desktopCapabilitiesIncludeGPUTunnel(client.Desktop)
}

func desktopCapabilitiesIncludeGPUTunnel(caps *protocol.DesktopCapabilities) bool {
	if caps == nil || !caps.Supported {
		return false
	}
	for _, backend := range caps.Backends {
		switch strings.ToLower(strings.TrimSpace(backend)) {
		case "gpu-desktop-tunnel", "rdev-desktop", "pipewire":
			return true
		}
	}
	return false
}

func (s *Server) registerClient(client *ClientConn) (*ClientConn, string, bool) {
	reg := s.identityRegistry()
	reg.mu.Lock()
	defer reg.mu.Unlock()
	if err := s.loadIdentityLocked(reg); err != nil {
		return nil, "", true
	}
	record, ok := reg.records[client.DeviceIdentity]
	if !ok || record.Revoked || record.ClientID == "" || subtle.ConstantTimeCompare([]byte(record.ProofHash), []byte(hashIdentityProof(client.ReconnectProof))) != 1 {
		return nil, "", true
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	requestedID := record.ClientID
	client.RequestedID = requestedID
	if old := s.clients[requestedID]; old == nil {
		client.ID = requestedID
		s.clients[requestedID] = client
		s.notifyDeviceWatchersLocked()
		return nil, requestedID, false
	} else if old.DeviceIdentity == client.DeviceIdentity {
		client.ID = requestedID
		s.clients[requestedID] = client
		s.notifyDeviceWatchersLocked()
		return old, requestedID, false
	}
	return nil, "", true
}

func (s *Server) failRegistration(client *ClientConn) {
	if client != nil && client.Transport != nil {
		_ = client.Transport.Close("identity registration rejected")
	}
}

func (s *Server) unregisterClient(id string, conn *gws.Conn) (*ClientConn, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	client, ok := s.clients[id]
	if !ok || client.Conn != conn {
		return nil, false
	}
	delete(s.clients, id)
	s.notifyDeviceWatchersLocked()
	return client, true
}

func (s *Server) unregisterClientTransport(id string, transport DeviceTransport) (*ClientConn, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	client, ok := s.clients[id]
	if !ok || client.Transport != transport {
		return nil, false
	}
	delete(s.clients, id)
	s.notifyDeviceWatchersLocked()
	return client, true
}

func (s *Server) clientPingLoop(client *ClientConn) {
	ticker := time.NewTicker(wsPingPeriod)
	defer ticker.Stop()
	for range ticker.C {
		if current := s.clientByID(client.ID); current != client {
			return
		}
		if err := client.SendPing(); err != nil {
			if client.Transport != nil {
				_ = client.Transport.Close("ping failed")
			}
			return
		}
	}
}

func (s *Server) desktopRouteOwnedBy(sessionID, clientID string) bool {
	if sessionID == "" || clientID == "" {
		return false
	}
	s.desktopMu.RLock()
	route := s.desktops[sessionID]
	owned := route != nil && route.clientID == clientID
	s.desktopMu.RUnlock()
	return owned
}

func (s *Server) handleClientBinary(client *ClientConn, raw []byte) {
	typ, id, payload, err := protocol.DecodeBinFrame(raw)
	if err != nil {
		return
	}
	if route := s.getFileTask(id); route != nil && (route.client != client || route.rtc) {
		return
	}
	if s.handleFileManagerBinary(raw) {
		return
	}
	data := append([]byte(nil), payload...)
	switch typ {
	case protocol.BinData:
		if sess := s.getSession(id); sess != nil && sess.ClientID == client.ID && len(data) > 0 {
			s.pushSessionOutput(sess, client, data, false)
		}
	case protocol.BinStderr:
		if sess := s.getSession(id); sess != nil && sess.ClientID == client.ID && len(data) > 0 {
			s.pushSessionOutput(sess, client, data, true)
		}
	case protocol.BinTCPData:
		if fwd := s.getForward(id); fwd != nil && fwd.ClientID == client.ID && len(data) > 0 {
			if !sendBytes(fwd.WriteCh, data, "tcp forward") {
				if fwd.CloseSSH != nil {
					fwd.CloseSSH()
				}
				fwd.SignalClose()
			}
		}
	case protocol.BinDesktopFrame:
		if s.desktopRouteOwnedBy(id, client.ID) {
			s.handleDesktopFrame(id, data)
		}
	}
}

// pushSessionOutput forwards device output without blocking the shared device
// read loop. A full queue cannot be repaired by waiting or dropping bytes, so
// the session is reclaimed and the device told to stop.
func (s *Server) pushSessionOutput(sess *ProxySession, client *ClientConn, data []byte, stderr bool) {
	queued, open := sess.PushOutput(data, stderr)
	if !open {
		return
	}
	if !queued {
		s.abortSession(sess, client, stderr)
		return
	}
	if stderr {
		sess.BroadcastStderr(data)
	} else {
		sess.BroadcastOutput(data)
	}
}

// abortSession reclaims a session whose output the browser stopped consuming.
// The explicit close is what the terminal pump turns into an exit message; no
// byte of the stream is dropped silently while the session keeps running.
func (s *Server) abortSession(sess *ProxySession, client *ClientConn, stderr bool) {
	stream := "stdout"
	if stderr {
		stream = "stderr"
	}
	log.Printf("session output backpressure: session=%s device=%s stream=%s; closing session", sess.ID, sess.ClientID, stream)
	sess.SignalClose()
	sess.CloseOutput()
	sess.NotifyObserversClose()
	if client != nil && client.Transport != nil {
		_ = client.Send(&protocol.Message{Type: protocol.MsgClose, SessionID: sess.ID})
	}
	s.removeSession(sess.ID)
	if client != nil {
		client.mu.Lock()
		delete(client.Sessions, sess.ID)
		client.mu.Unlock()
	}
	if sess.CloseSSH != nil {
		sess.CloseSSH()
	}
}

// HandleWS handles a WebSocket connection from a client device
func (s *Server) HandleWS(w http.ResponseWriter, r *http.Request) {
	socket, err := s.upgrader.Upgrade(w, r)
	if err != nil {
		log.Printf("ws upgrade error: %v", err)
		return
	}
	socket.Session().Store("remoteIP", requestClientIP(r))
	if httpBase := deriveRequestHTTPBase(r); httpBase != "" {
		socket.Session().Store("httpBase", httpBase)
	}
	socket.ReadLoop()
}

func (s *Server) handleClientMessage(client *ClientConn, msg *protocol.Message) {
	switch msg.Type {
	case protocol.MsgExitCode:
		sess := s.getSession(msg.SessionID)
		if sess != nil && sess.ClientID == client.ID && (sess.terminal == nil || sess.terminal.client == client) {
			sess.SetExitCode(msg.ExitCode)
		}

	case protocol.MsgClose:
		sess := s.getSession(msg.SessionID)
		if sess != nil && sess.ClientID == client.ID && (sess.terminal == nil || sess.terminal.client == client) {
			sess.SignalClose()
		}

	// TCP forwarding control
	case protocol.MsgTCPOpen:
		// Connection succeeded on client device
		fwd := s.getForward(msg.ForwardID)
		if fwd != nil && fwd.ClientID == client.ID {
			fwd.SignalOpen()
		}

	case protocol.MsgTCPFail:
		fwd := s.getForward(msg.ForwardID)
		if fwd != nil && fwd.ClientID == client.ID {
			fwd.SignalFail(msg.Error)
			if fwd.CloseSSH != nil {
				fwd.CloseSSH()
			}
			s.removeForward(msg.ForwardID)
		}

	case protocol.MsgTCPClose:
		fwd := s.getForward(msg.ForwardID)
		if fwd != nil && fwd.ClientID == client.ID {
			fwd.SignalClose()
		}

	case protocol.MsgTCPListenOK:
		fwd := s.getReverseForward(msg.ListenID)
		if fwd != nil && fwd.ClientID == client.ID {
			if msg.Error != "" {
				fwd.SignalFail(msg.Error)
			} else {
				fwd.SignalOpen(uint32(msg.Port))
			}
		}

	case protocol.MsgTCPAccept:
		fwd := s.getReverseForward(msg.ListenID)
		if fwd != nil && fwd.ClientID == client.ID {
			go s.openReverseForwardChannel(fwd, client, msg)
		}

	// File distribution
	case protocol.MsgFileResult:
		s.handleFileResult(msg)
	case protocol.MsgFileListResult, protocol.MsgFileUploadReady, protocol.MsgFileDownloadStart, protocol.MsgFileTransferEnd, protocol.MsgFileTransferError,
		"file_create_result", "file_stat_result", "file_mkdir_result", "file_delete_result", "file_rename_result", "file_copy_result":
		if route := s.getFileTask(msg.TaskID); route != nil && route.client != client {
			return
		}
		s.handleFileManagerMessage(msg, client.ID)
	case protocol.MsgFileRTCSignal:
		s.handleFileRTCSignal(client, msg)
	case protocol.MsgDesktopReady, protocol.MsgDesktopClose, protocol.MsgDesktopClipboard, protocol.MsgDesktopCuaResult:
		if s.desktopRouteOwnedBy(msg.SessionID, client.ID) {
			s.handleDesktopMessage(msg)
		}
	case protocol.MsgDesktopRTCSignal:
		s.handleDesktopRTCSignal(client, msg)
	case protocol.MsgTerminalRTCSignal:
		s.handleTerminalRTCSignal(client, msg)
	case protocol.MsgHostProfile:
		s.handleHostProfile(client, msg)
	case protocol.MsgHostMetrics:
		s.handleHostMetrics(client, msg)
	case protocol.MsgHostInspectResult:
		s.handleHostInspectResult(client, msg)
	case protocol.MsgClientUpdateResult:
		s.handleClientUpdateResult(client, msg)
	}
}

// GetClient returns a connected client by ID
func (s *Server) GetClient(clientID string) (*ClientConn, bool) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	c, ok := s.clients[clientID]
	return c, ok
}

// ConnectedDeviceCount returns the number of connected device clients.
func (s *Server) ConnectedDeviceCount() int {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return len(s.clients)
}

// Session management
// RegisterSession atomically reserves a session slot for a device.
func (s *Server) RegisterSession(sess *ProxySession, client *ClientConn) bool {
	client.mu.Lock()
	defer client.mu.Unlock()
	if s.MaxSessions > 0 && len(client.Sessions) >= s.MaxSessions {
		return false
	}
	s.sessMu.Lock()
	s.sessions[sess.ID] = sess
	s.sessMu.Unlock()
	client.Sessions[sess.ID] = sess
	return true
}

func (s *Server) getSession(id string) *ProxySession {
	s.sessMu.RLock()
	defer s.sessMu.RUnlock()
	return s.sessions[id]
}

func (s *Server) removeSession(id string) {
	s.sessMu.Lock()
	delete(s.sessions, id)
	s.sessMu.Unlock()
}

// Forward management
// RegisterForward atomically reserves a forward slot for a device.
func (s *Server) RegisterForward(fwd *ProxyForward, client *ClientConn) bool {
	client.mu.Lock()
	defer client.mu.Unlock()
	if s.MaxForwards > 0 && len(client.Forwards) >= s.MaxForwards {
		return false
	}
	s.fwdMu.Lock()
	s.forwards[fwd.ID] = fwd
	s.fwdMu.Unlock()
	client.Forwards[fwd.ID] = fwd
	return true
}

func (s *Server) getForward(id string) *ProxyForward {
	s.fwdMu.RLock()
	defer s.fwdMu.RUnlock()
	return s.forwards[id]
}

func (s *Server) removeForward(id string) {
	s.fwdMu.Lock()
	delete(s.forwards, id)
	s.fwdMu.Unlock()
}

func (s *Server) RegisterReverseForward(fwd *ReverseForward) {
	s.revMu.Lock()
	s.revForwards[fwd.ID] = fwd
	s.revMu.Unlock()
}

func (s *Server) getReverseForward(id string) *ReverseForward {
	s.revMu.RLock()
	defer s.revMu.RUnlock()
	return s.revForwards[id]
}

func (s *Server) removeReverseForward(id string) {
	s.revMu.Lock()
	delete(s.revForwards, id)
	s.revMu.Unlock()
}

func (s *Server) openReverseForwardChannel(rev *ReverseForward, client *ClientConn, msg *protocol.Message) {
	if rev.SSHConn == nil {
		return
	}
	originHost, originPort := splitHostPort(msg.SourceAddr)
	payload := gossh.Marshal(&remoteForwardChannelData{
		DestAddr:   rev.BindAddr,
		DestPort:   rev.BindPort,
		OriginAddr: originHost,
		OriginPort: uint32(originPort),
	})
	ch, reqs, err := rev.SSHConn.OpenChannel("forwarded-tcpip", payload)
	if err != nil {
		log.Printf("ssh fwd -R(device): open channel failed: %v", err)
		client.Send(&protocol.Message{Type: protocol.MsgTCPClose, ForwardID: msg.ForwardID})
		return
	}
	go gossh.DiscardRequests(reqs)

	proxy := &ProxyForward{
		ID:       msg.ForwardID,
		ClientID: rev.ClientID,
		WriteCh:  make(chan []byte, 16384),
		CloseCh:  make(chan struct{}, 1),
		OpenCh:   make(chan struct{}),
		Done:     make(chan struct{}),
		CloseSSH: func() { ch.Close() },
	}
	proxy.SignalOpen()
	if !s.RegisterForward(proxy, client) {
		ch.Close()
		client.Send(&protocol.Message{Type: protocol.MsgTCPClose, ForwardID: msg.ForwardID})
		return
	}
	client.Send(&protocol.Message{Type: protocol.MsgTCPOpen, ForwardID: msg.ForwardID})
	defer func() {
		s.removeForward(msg.ForwardID)
		client.mu.Lock()
		delete(client.Forwards, msg.ForwardID)
		client.mu.Unlock()
	}()

	var once sync.Once
	cleanup := func() { once.Do(func() { close(proxy.Done) }) }

	go func() {
		buf := make([]byte, 32*1024)
		for {
			n, err := ch.Read(buf)
			if n > 0 {
				client.SendBinary(protocol.BinTCPData, msg.ForwardID, buf[:n])
			}
			if err != nil {
				client.Send(&protocol.Message{Type: protocol.MsgTCPClose, ForwardID: msg.ForwardID})
				cleanup()
				return
			}
		}
	}()

	go func() {
		for data := range proxy.WriteCh {
			if _, err := ch.Write(data); err != nil {
				cleanup()
				return
			}
		}
		ch.Close()
		cleanup()
	}()

	go func() {
		<-proxy.CloseCh
		proxy.CloseOutput()
	}()

	<-proxy.Done
}

func splitHostPort(addr string) (string, int) {
	host, portText, err := net.SplitHostPort(addr)
	if err != nil {
		return addr, 0
	}
	port, _ := strconv.Atoi(portText)
	return host, port
}

// File distribution
func (s *Server) RegisterFileResult(id string, ch chan *protocol.Message) {
	s.fileMu.Lock()
	s.fileResults[id] = ch
	s.fileMu.Unlock()
}

func (s *Server) unregisterFileResult(id string) {
	s.fileMu.Lock()
	delete(s.fileResults, id)
	s.fileMu.Unlock()
}

func (s *Server) handleFileResult(msg *protocol.Message) {
	s.fileMu.RLock()
	ch, ok := s.fileResults[msg.SessionID]
	s.fileMu.RUnlock()
	if ok {
		select {
		case ch <- msg:
		default:
		}
	}
}

func extractAuthToken(r *http.Request) string {
	token := r.Header.Get("X-RDev-Token")
	if token == "" {
		token = r.URL.Query().Get("token")
	}
	if token == "" {
		auth := r.Header.Get("Authorization")
		if strings.HasPrefix(auth, "Bearer ") {
			token = strings.TrimPrefix(auth, "Bearer ")
		}
	}
	if token == "" {
		if cookie, err := r.Cookie(nativeDesktopAuthCookie); err == nil {
			token = cookie.Value
		}
	}
	return token
}

func (s *Server) authOK(r *http.Request) bool {
	if s.AdminToken == "" {
		return true
	}
	token := extractAuthToken(r)
	if token == "" {
		return false
	}
	// Constant-time compare: do not leak token prefix via timing.
	return constantTimeEqual(token, s.AdminToken)
}

func (s *Server) requireAuth(w http.ResponseWriter, r *http.Request) bool {
	if s.AdminToken == "" {
		return true
	}
	token := extractAuthToken(r)
	ip := requestClientIP(r)
	if token != "" && s.adminLimiter != nil {
		if wait := s.adminLimiter.Wait(ip); wait > 0 {
			secs := int(wait.Seconds()) + 1
			w.Header().Set("Retry-After", strconv.Itoa(secs))
			http.Error(w, "too many authentication attempts", http.StatusTooManyRequests)
			return false
		}
	}
	if token != "" && constantTimeEqual(token, s.AdminToken) {
		if s.adminLimiter != nil {
			s.adminLimiter.Success(ip)
		}
		return true
	}
	if token != "" && s.adminLimiter != nil {
		s.adminLimiter.Fail(ip)
	}
	http.Error(w, "unauthorized", http.StatusUnauthorized)
	return false
}

// deviceAuthBypassed reports whether the request carries a valid admin token;
// admins skip per-device password checks in the browser endpoints.
func (s *Server) deviceAuthBypassed(r *http.Request) bool {
	return s.AdminToken != "" && s.authOK(r)
}

// RequireAuth wraps h with admin-token authentication. Used by main to protect
// routes whose handlers cannot call requireAuth themselves.
func (s *Server) RequireAuth(h http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		if !s.requireAuth(w, r) {
			return
		}
		h(w, r)
	}
}
