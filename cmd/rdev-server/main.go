package main

import (
	"context"
	"crypto/rand"
	"fmt"
	"log"
	"net"
	"net/http"
	"os"
	"os/signal"
	"path/filepath"
	"strings"
	"syscall"
	"time"

	"rdev/internal/agent"
	"rdev/internal/protocol"
	"rdev/internal/server"
	"rdev/internal/updater"
)

var version = "dev"

func main() {
	var (
		httpAddr             = ":8080"
		tcpAddr              = ":8081"
		kcpAddr              = ":8082"
		airhandQUICAddr      = ":4433"
		sshAddr              = ":2222"
		dataDir              = ""
		geoIPDB              = ""
		releaseDir           = ""
		adminToken           = ""
		maxSessions          = 0
		maxForwards          = 0
		batchConcurrency     = 0
		vncAddr              = ""
		proxyAddr            = ""
		browserEnabled       = parseBoolDefault(os.Getenv("RDEV_BROWSER_ENABLED"), false)
		webRTCEnabled        = parseBoolDefault(os.Getenv("RDEV_WEBRTC"), false)
		webRTCICEServersJSON = ""
		webRTCICEServersSet  = false
		publicServer         = ""
		tunnelBase           = ""
		autoUpdate           = true
		updateInterval       = time.Minute
		agentBaseURL         = "https://api.openai.com/v1"
		agentAPIKey          = ""
		agentModel           = "gpt-4o-mini"
		agentMaxTurns        = agent.DefaultMaxTurns
		agentConfigPath      = ""
		agentSessionTTL      = 720 * time.Hour
	)

	for i := 1; i < len(os.Args); i++ {
		switch os.Args[i] {
		case "--http", "-h":
			if i+1 < len(os.Args) {
				httpAddr = os.Args[i+1]
				i++
			}
		case "--tcp":
			if i+1 < len(os.Args) {
				tcpAddr = os.Args[i+1]
				i++
			}
		case "--kcp", "--udp":
			if i+1 < len(os.Args) {
				kcpAddr = os.Args[i+1]
				i++
			}
		case "--airhand-quic":
			if i+1 < len(os.Args) {
				airhandQUICAddr = os.Args[i+1]
				i++
			}
		case "--ssh", "-s":
			if i+1 < len(os.Args) {
				sshAddr = os.Args[i+1]
				i++
			}
		case "--data", "-d":
			if i+1 < len(os.Args) {
				dataDir = os.Args[i+1]
				i++
			}
		case "--geoip-db":
			if i+1 < len(os.Args) {
				geoIPDB = os.Args[i+1]
				i++
			}
		case "--release-dir":
			if i+1 < len(os.Args) {
				releaseDir = os.Args[i+1]
				i++
			}
		case "--admin-token", "-t":
			if i+1 < len(os.Args) {
				adminToken = os.Args[i+1]
				i++
			}
		case "--max-sessions":
			if i+1 < len(os.Args) {
				fmt.Sscanf(os.Args[i+1], "%d", &maxSessions)
				i++
			}
		case "--max-forwards":
			if i+1 < len(os.Args) {
				fmt.Sscanf(os.Args[i+1], "%d", &maxForwards)
				i++
			}
		case "--batch-concurrency":
			if i+1 < len(os.Args) {
				fmt.Sscanf(os.Args[i+1], "%d", &batchConcurrency)
				i++
			}
		case "--vnc":
			if i+1 < len(os.Args) {
				vncAddr = os.Args[i+1]
				i++
			}
		case "--browser":
			browserEnabled = true
		case "--webrtc":
			webRTCEnabled = true
		case "--webrtc-ice-servers":
			if i+1 >= len(os.Args) {
				log.Fatal("--webrtc-ice-servers requires a JSON array")
			}
			webRTCICEServersJSON, webRTCICEServersSet = os.Args[i+1], true
			i++
		case "--proxy":
			if i+1 < len(os.Args) {
				proxyAddr = os.Args[i+1]
				i++
			}
		case "--public-server":
			if i+1 < len(os.Args) {
				publicServer = os.Args[i+1]
				i++
			}
		case "--tunnel-base":
			if i+1 < len(os.Args) {
				tunnelBase = os.Args[i+1]
				i++
			}
		case "--no-auto-update":
			autoUpdate = false
		case "--auto-update":
			if i+1 < len(os.Args) {
				autoUpdate = parseBoolDefault(os.Args[i+1], true)
				i++
			}
		case "--update-interval":
			if i+1 < len(os.Args) {
				if d, err := time.ParseDuration(os.Args[i+1]); err == nil && d > 0 {
					updateInterval = d
				}
				i++
			}
		case "--agent-base-url":
			if i+1 < len(os.Args) {
				agentBaseURL = os.Args[i+1]
				i++
			}
		case "--agent-api-key":
			if i+1 < len(os.Args) {
				agentAPIKey = os.Args[i+1]
				i++
			}
		case "--agent-model":
			if i+1 < len(os.Args) {
				agentModel = os.Args[i+1]
				i++
			}
		case "--agent-max-turns":
			if i+1 < len(os.Args) {
				fmt.Sscanf(os.Args[i+1], "%d", &agentMaxTurns)
				i++
			}
		case "--agent-config":
			if i+1 < len(os.Args) {
				agentConfigPath = os.Args[i+1]
				i++
			}
		case "--agent-session-ttl":
			if i+1 < len(os.Args) {
				if d, err := time.ParseDuration(os.Args[i+1]); err == nil && d >= 0 {
					agentSessionTTL = d
				}
				i++
			}
		case "--version", "-v":
			fmt.Println(version)
			os.Exit(0)
		case "--help":
			fmt.Print(`Usage: rdev-server [options]

Options:
  --http, -h  HTTP/WS listen address (default :8080)
  --tcp       TCP client listen address for control and GPU tunnel (default :8081)
  --kcp       KCP/UDP client listen address for control and GPU tunnel (default :8082)
  --ssh, -s   SSH listen address (default :2222)
  --data, -d  Data directory for host key & authorized_keys (default ~/.rdev)
  --geoip-db  Custom GeoIP MMDB path (MaxMind/IPinfo/DB-IP; default: <data>/geoip.mmdb or built-in DB; env RDEV_GEOIP_DB)
  --release-dir  Serve client release assets from <dir>/<tag>/<asset> locally,
             disabling all GitHub/mirror downloads (latest = highest tag dir)
  --admin-token, -t  Token for Web UI APIs, terminal, batch, upload (default: random, printed at startup; env RDEV_ADMIN_TOKEN)
  --max-sessions     Max concurrent sessions per device (default 256)
  --max-forwards     Max concurrent TCP forwards per device (default 1024)
  --batch-concurrency Max concurrent batch operations (default GOMAXPROCS*8)
  --vnc             VNC/RFB listen address with username=deviceId auth (optional)
  --browser         Enable server Chrome browser UI and CDP endpoints (default off; env RDEV_BROWSER_ENABLED)
  --webrtc          Enable browser-device desktop, file and terminal WebRTC (default off; env RDEV_WEBRTC)
  --webrtc-ice-servers JSON ICE servers array (default public STUN; [] for host-only; env RDEV_WEBRTC_ICE_SERVERS)
  --proxy           HTTP/SOCKS5 proxy listen address; username=deviceId[@password] selects the exit device (optional; env RDEV_PROXY_ADDR)
  --tunnel-base     Public ws(s):// base URL advertised to devices for tcp-tunnel dial-backs when the HTTP endpoint is behind a reverse proxy, e.g. wss://r.example.com (optional; env RDEV_TUNNEL_BASE)
  --public-server   Explicit comma-separated client endpoint list for runners;
             avoids deriving addresses from the HTTP Host (env RDEV_PUBLIC_SERVER)
  --no-auto-update Disable built-in GitHub release auto-update
  --auto-update    Enable/disable auto-update explicitly (true/false)
  --update-interval Auto-update polling interval (default 1m)
  --agent-base-url OpenAI-compatible LLM API base URL (default https://api.openai.com/v1; env RDEV_AGENT_BASE_URL)
  --agent-api-key  LLM API key for the web agent; empty disables it (env RDEV_AGENT_API_KEY)
  --agent-model    LLM model for the web agent (default gpt-4o-mini; env RDEV_AGENT_MODEL)
  --agent-max-turns Max agent tool-call turns per chat (default 0: unlimited; env RDEV_AGENT_MAX_TURNS)
  --agent-config   Path to multi-provider model config JSON (env RDEV_AGENT_CONFIG; overrides --agent-base-url/--agent-api-key/--agent-model)
  --agent-session-ttl Agent chat history retention (default 720h; env RDEV_AGENT_SESSION_TTL; 0 disables persistence)
  --version, -v    Print version and exit

Features:
  - SSH shell/exec/sftp/scp access to connected devices
  - Public key (authorized_keys) and password authentication
  - Local port forwarding (-L) and remote port forwarding (-R)
  - Web terminal, batch commands, file distribution
  - Optional VNC/RFB bridge with VeNCrypt username/password device selection
  - Optional HTTP/SOCKS5 proxy port routing traffic through selected devices
  - Web LLM agent with shell/file tools running on devices (requires --agent-api-key)

Examples:
  rdev-server
  rdev-server --data /etc/rdev
`)
			os.Exit(0)
		}
	}

	if adminToken == "" {
		adminToken = os.Getenv("RDEV_ADMIN_TOKEN")
	}
	if adminToken == "" {
		// Security: never run with an empty admin token — Web APIs, terminal,
		// batch, upload and browser WebSockets would be unauthenticated.
		// Generate a random token for this run and print it prominently.
		adminToken = randomAdminToken(24)
		printGeneratedTokenBanner(adminToken)
	}
	if env := os.Getenv("RDEV_AUTO_UPDATE"); env != "" {
		autoUpdate = parseBoolDefault(env, autoUpdate)
	}
	if env := os.Getenv("RDEV_TCP_ADDR"); env != "" {
		tcpAddr = env
	}
	if env := os.Getenv("RDEV_KCP_ADDR"); env != "" {
		kcpAddr = env
	}
	if env, ok := os.LookupEnv("RDEV_AIRHAND_QUIC_ADDR"); ok {
		airhandQUICAddr = env
	}
	if env := os.Getenv("RDEV_PROXY_ADDR"); env != "" {
		proxyAddr = env
	}
	if env := os.Getenv("RDEV_TUNNEL_BASE"); env != "" {
		tunnelBase = env
	}
	if env := os.Getenv("RDEV_PUBLIC_SERVER"); env != "" {
		publicServer = env
	}
	if geoIPDB == "" {
		geoIPDB = os.Getenv("RDEV_GEOIP_DB")
	}
	if env := os.Getenv("RDEV_UPDATE_INTERVAL"); env != "" {
		if d, err := time.ParseDuration(env); err == nil && d > 0 {
			updateInterval = d
		}
	}
	if env := os.Getenv("RDEV_AGENT_BASE_URL"); env != "" {
		agentBaseURL = env
	}
	if env := os.Getenv("RDEV_AGENT_API_KEY"); env != "" {
		agentAPIKey = env
	}
	if env := os.Getenv("RDEV_AGENT_MODEL"); env != "" {
		agentModel = env
	}
	if env := os.Getenv("RDEV_AGENT_MAX_TURNS"); env != "" {
		fmt.Sscanf(env, "%d", &agentMaxTurns)
	}
	if env := os.Getenv("RDEV_AGENT_CONFIG"); env != "" {
		agentConfigPath = env
	}
	if env := os.Getenv("RDEV_AGENT_SESSION_TTL"); env != "" {
		if d, err := time.ParseDuration(env); err == nil && d >= 0 {
			agentSessionTTL = d
		}
	}

	if env, ok := os.LookupEnv("RDEV_WEBRTC_ICE_SERVERS"); ok {
		webRTCICEServersJSON, webRTCICEServersSet = env, true
	}
	var webRTCICEServers []protocol.IceServer
	if webRTCICEServersSet {
		var err error
		webRTCICEServers, err = server.ParseWebRTCICEServers(webRTCICEServersJSON)
		if err != nil {
			log.Fatalf("WebRTC ICE servers configuration error: %v", err)
		}
	}
	if dataDir == "" {
		home, _ := os.UserHomeDir()
		dataDir = filepath.Join(home, ".rdev")
	}
	os.MkdirAll(dataDir, 0700)

	hostKeyPath := filepath.Join(dataDir, "host_key")
	authorizedKeysPath := filepath.Join(dataDir, "authorized_keys")

	if _, err := os.Stat(authorizedKeysPath); os.IsNotExist(err) {
		os.WriteFile(authorizedKeysPath, []byte(
			"# RDev authorized_keys\n"+
				"# Add your SSH public keys here for passwordless access\n"+
				"# e.g.: ssh-ed25519 AAAA... user@host\n"), 0600)
		log.Printf("created %s — add your SSH public keys there for passwordless access", authorizedKeysPath)
	}

	// Detect outbound IP early for connection hints
	outboundIP := detectOutboundIP()
	httpPort := portFromAddr(httpAddr)
	tcpPort := portFromAddr(tcpAddr)
	kcpPort := portFromAddr(kcpAddr)
	sshPort := portFromAddr(sshAddr)

	srv := server.NewServer()
	defer srv.StopAgentMaintenance()
	srv.BrowserEnabled = browserEnabled
	srv.WebRTCEnabled = webRTCEnabled
	if webRTCICEServersSet {
		srv.WebRTCICEServers = webRTCICEServers
	}
	srv.ReleaseVersion = version
	srv.SSHPort = sshPort
	srv.HTTPHost = outboundIP + ":" + httpPort
	srv.PublicServer = publicServer
	srv.TunnelBase = tunnelBase
	srv.TCPPort = tcpPort
	srv.KCPPort = kcpPort
	srv.AdminToken = adminToken
	srv.AgentBaseURL = agentBaseURL
	srv.AgentAPIKey = agentAPIKey
	srv.AgentModel = agentModel
	srv.AgentMaxTurns = agentMaxTurns
	srv.DataDir = dataDir
	srv.GeoIPPath = geoIPDB
	srv.InitGeoIP()
	srv.AgentSessionTTL = agentSessionTTL
	if releaseDir != "" {
		if info, err := os.Stat(releaseDir); err != nil || !info.IsDir() {
			log.Printf("warning: --release-dir %s is not a directory; release downloads will 404", releaseDir)
		} else {
			log.Printf("serving release assets from %s (GitHub downloads disabled)", releaseDir)
		}
		srv.ReleaseDir = releaseDir
	}
	// Multi-provider agent config: an explicit config file wins; otherwise
	// synthesize a single "default" provider from the single-model flags.
	if agentConfigPath != "" {
		agentCfg, err := server.LoadAgentConfig(agentConfigPath)
		if err != nil {
			log.Fatalf("agent config error: %v", err)
		}
		srv.Agent = agentCfg
	} else if agentAPIKey != "" {
		srv.Agent = &server.AgentConfig{
			Providers: []server.AgentProvider{{
				ID:      "default",
				Name:    "Default",
				BaseURL: agentBaseURL,
				APIKey:  agentAPIKey,
				Models:  []server.AgentModelConfig{{ID: agentModel, Name: agentModel}},
			}},
		}
	}
	if maxSessions > 0 {
		srv.MaxSessions = maxSessions
	}
	if maxForwards > 0 {
		srv.MaxForwards = maxForwards
	}
	if batchConcurrency > 0 {
		srv.BatchConcurrency = batchConcurrency
	}
	if vncAddr != "" {
		srv.VNCAddr = vncAddr
	}
	if proxyAddr != "" {
		srv.ProxyAddr = proxyAddr
	}
	if err := srv.StartScheduler(); err != nil {
		log.Fatalf("scheduled tasks initialization error: %v", err)
	}
	defer srv.StopScheduler()

	sshServer, err := server.NewSSHServer(srv, sshAddr, hostKeyPath, authorizedKeysPath)
	if err != nil {
		log.Fatalf("SSH server init error: %v", err)
	}
	sshServer.WatchAuthorizedKeys(authorizedKeysPath)

	if vncAddr != "" {
		vncListener, err := server.StartVNCServer(srv, vncAddr)
		if err != nil {
			log.Fatalf("VNC server init error: %v", err)
		}
		defer vncListener.Close()
	}

	if proxyAddr != "" {
		proxyListener, err := server.StartProxyServer(srv, proxyAddr)
		if err != nil {
			log.Fatalf("proxy server init error: %v", err)
		}
		defer proxyListener.Close()
	}

	mux := http.NewServeMux()
	mux.HandleFunc("/healthz", srv.HandleLiveness)
	mux.HandleFunc("/readyz", srv.HandleReadiness)
	mux.HandleFunc("/api/health", srv.HandleHealth)
	mux.HandleFunc("/metrics", srv.HandleMetrics)
	mux.HandleFunc("/api/identity", srv.HandleIdentityAPI)
	mux.HandleFunc("/api/identity/rename", srv.HandleIdentityAPI)
	mux.HandleFunc("/api/identity/revoke", srv.HandleIdentityAPI)
	defer srv.CloseBrowsers()
	mux.HandleFunc("/browser", srv.StaticPageHandler("app.html"))
	mux.HandleFunc("/api/browser", srv.HandleBrowserAPI)
	mux.HandleFunc("/api/browser/view/", srv.HandleBrowserView)
	mux.HandleFunc("/tasks", srv.StaticPageHandler("app.html"))
	mux.HandleFunc("/tasks/", srv.StaticPageHandler("app.html"))
	mux.HandleFunc("/api/schedules", srv.HandleSchedules)
	mux.HandleFunc("/ws", srv.HandleWS)
	mux.HandleFunc("/tcp-tunnel", srv.HandleTCPTunnel)
	mux.HandleFunc("/terminal", splitPageAndWebSocket(srv.StaticPageHandler("app.html"), srv.HandleTerminalWS))
	mux.HandleFunc("/desktop", srv.HandleDesktopWS)
	mux.HandleFunc("/desktop/rtc", srv.HandleDesktopRTCWS)
	mux.HandleFunc("/api/desktop/rtc", srv.HandleDesktopRTCAPI)
	mux.HandleFunc("/gpu-desktop-tunnel", srv.HandleGPUDesktopTunnel)
	mux.HandleFunc("/gpu-desktop/", srv.HandleGPUDesktopProxy)
	mux.HandleFunc("/native-desktop-tunnel", srv.HandleNativeDesktopTunnel)
	mux.HandleFunc("/native-desktop/", srv.HandleNativeDesktopProxy)
	mux.HandleFunc("/airhand-tunnel", srv.HandleAirhandTunnel)
	mux.HandleFunc("/airhand-desktop/", srv.HandleAirhandDesktopWS)
	mux.HandleFunc("/session", srv.HandleSessionAttachWS)
	mux.HandleFunc("/batch", splitPageAndWebSocket(srv.StaticPageHandler("app.html"), srv.HandleBatchWS))
	mux.HandleFunc("/api/media/", srv.HandleMedia)
	mux.HandleFunc("/files", splitPageAndWebSocket(srv.StaticPageHandler("app.html"), srv.HandleFilesWS))
	mux.HandleFunc("/agent", splitPageAndWebSocket(srv.StaticPageHandler("app.html"), srv.HandleAgentWS))
	mux.HandleFunc("/agent/", srv.StaticPageHandler("app.html"))
	mux.HandleFunc("/sessions", srv.StaticPageHandler("app.html"))
	mux.HandleFunc("/remote-desktop", srv.StaticPageHandler("app.html"))
	mux.HandleFunc("/monitor", srv.StaticPageHandler("app.html"))
	mux.HandleFunc("/api/clients", srv.HandleAPI)
	mux.HandleFunc("/api/clients/events", srv.HandleDeviceEvents)
	mux.HandleFunc("/api/clients/region", srv.HandleClientRegionAPI)
	mux.HandleFunc("/api/clients/update", srv.HandleClientUpdate)
	mux.HandleFunc("/api/telemetry", srv.HandleDeviceTelemetry)
	mux.HandleFunc("/api/telemetry/stream", srv.HandleDeviceTelemetryStream)
	mux.HandleFunc("/api/telemetry/inspect", srv.HandleDeviceInspect)
	mux.HandleFunc("/api/sessions", srv.HandleSessionsAPI)
	mux.HandleFunc("/api/devices", srv.HandleTerminalAPI)
	// Security: batch device listing requires the admin token like every
	// other API endpoint (batch actions additionally check device passwords).
	mux.HandleFunc("/api/batch/devices", srv.RequireAuth(srv.HandleBatchDevicesAPI))
	mux.HandleFunc("/api/config", srv.HandleConfigAPI)
	mux.HandleFunc("/api/release/latest", srv.HandleReleaseLatestAPI)
	mux.HandleFunc("/api/client-downloads", srv.HandleClientDownloadsAPI)
	mux.HandleFunc("/api/vnc/settings", srv.HandleVNCSettingsAPI)
	mux.HandleFunc("/api/upload", srv.HandleFileUpload)
	mux.HandleFunc("/download-release", srv.HandleReleaseDownload)
	mux.HandleFunc("/download-release-proxy", srv.HandleReleaseDownloadProxy)
	mux.HandleFunc("/{$}", srv.StaticPageHandler("app.html"))
	mux.Handle("/", srv.StaticHandler())

	go func() {
		if err := sshServer.ListenAndServe(); err != nil {
			log.Fatalf("SSH server error: %v", err)
		}
	}()
	if strings.TrimSpace(tcpAddr) != "" {
		tcpListener, err := srv.ServeTCP(tcpAddr)
		if err != nil {
			log.Fatalf("TCP client listen error: %v", err)
		}
		defer tcpListener.Close()
		log.Printf("TCP client server listening on %s", tcpAddr)
	}
	if strings.TrimSpace(kcpAddr) != "" {
		kcpListener, err := srv.ServeKCP(kcpAddr)
		if err != nil {
			log.Fatalf("KCP client listen error: %v", err)
		}
		defer kcpListener.Close()
		log.Printf("KCP client server listening on %s", kcpAddr)
	}
	airhandCtx, cancelAirhand := context.WithCancel(context.Background())
	defer cancelAirhand()
	if strings.TrimSpace(airhandQUICAddr) != "" {
		certDir := filepath.Join(dataDir, "airhand-quic")
		go func() {
			if err := srv.ServeAirhandQUIC(airhandCtx, airhandQUICAddr, certDir); err != nil {
				log.Printf("Airhand QUIC server error: %v", err)
			}
		}()
	}

	fmt.Println()
	fmt.Println("  ╔════════════════════════════════════════════════╗")
	fmt.Println("  ║          RDev Remote Debug Server              ║")
	fmt.Println("  ╠════════════════════════════════════════════════╣")
	fmt.Printf("  ║  Web:    http://%s:%s                  ║\n", outboundIP, httpPort)
	if tcpAddr != "" {
		fmt.Printf("  ║  TCP:    %s:%s                       ║\n", outboundIP, tcpPort)
	}
	if kcpAddr != "" {
		fmt.Printf("  ║  KCP:    %s:%s                       ║\n", outboundIP, kcpPort)
	}
	fmt.Printf("  ║  SSH:    %s:%s                       ║\n", outboundIP, sshPort)
	fmt.Printf("  ║  Data:   %-37s║\n", dataDir)
	if adminToken != "" {
		fmt.Println("  ║  WebAuth: enabled                              ║")
	}
	if vncAddr != "" {
		fmt.Printf("  ║  VNC:    %-37s║\n", vncAddr)
	}
	fmt.Println("  ╚════════════════════════════════════════════════╝")

	// Start HTTP listener before printing info, so we know it's bound
	httpListener, err := net.Listen("tcp", httpAddr)
	if err != nil {
		log.Fatalf("HTTP listen error: %v", err)
	}

	// Print connection examples — server is ready now
	fmt.Println()
	fmt.Println("  ── Connection ──────────────────────────────────")
	if tcpAddr != "" {
		fmt.Printf("  Client:   ./rdev-client -s tcp://%s:%s -i <device-id>\n", outboundIP, tcpPort)
	}
	if kcpAddr != "" {
		fmt.Printf("  KCP:      ./rdev-client -s kcp://%s:%s -i <device-id>\n", outboundIP, kcpPort)
	}
	fmt.Printf("  WS:       ./rdev-client -s ws://%s:%s -i <device-id>\n", outboundIP, httpPort)
	fmt.Printf("  Multi:    ./rdev-client -s tcp://%s:%s,kcp://%s:%s,ws://%s:%s -i <device-id>\n", outboundIP, tcpPort, outboundIP, kcpPort, outboundIP, httpPort)
	fmt.Printf("  SSH:      ssh <device-id>@%s -p %s\n", outboundIP, sshPort)
	fmt.Printf("  Dashboard: http://%s:%s\n", outboundIP, httpPort)
	if vncAddr != "" {
		fmt.Printf("  VNC:      vncviewer %s  (username=device-id)\n", vncAddr)
	}
	fmt.Println("  ────────────────────────────────────────────────")
	fmt.Println()
	fmt.Printf("  Host key:     %s\n", hostKeyPath)
	fmt.Printf("  Auth keys:    %s\n", authorizedKeysPath)
	fmt.Println()

	updater.Start(context.Background(), updater.Config{App: "server", Version: version, Enabled: autoUpdate, Interval: updateInterval})

	log.Printf("HTTP server listening on %s", httpAddr)
	// Bound idle/partial-header connections without limiting streaming bodies,
	// SSE responses, or upgraded WebSocket sessions.
	httpServer := &http.Server{
		Handler:           mux,
		ReadHeaderTimeout: 5 * time.Second,
		IdleTimeout:       60 * time.Second,
	}
	shutdown, stopSignals := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stopSignals()
	shutdownDone := make(chan struct{})
	go func() {
		defer close(shutdownDone)
		<-shutdown.Done()
		ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
		defer cancel()
		if httpServer.Shutdown(ctx) != nil {
			_ = httpServer.Close()
		}
	}()
	if err := httpServer.Serve(httpListener); err != nil && err != http.ErrServerClosed {
		log.Printf("HTTP server error: %v", err)
	}
	if shutdown.Err() != nil {
		<-shutdownDone
	}
}

func splitPageAndWebSocket(page http.HandlerFunc, websocket http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		if strings.EqualFold(r.Header.Get("Upgrade"), "websocket") {
			websocket(w, r)
			return
		}
		page(w, r)
	}
}

// randomAdminToken returns an n-character random token from a URL-safe alphabet.
func randomAdminToken(n int) string {
	const alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789"
	raw := make([]byte, n)
	if _, err := rand.Read(raw); err != nil {
		log.Fatalf("failed to generate admin token: %v", err)
	}
	token := make([]byte, n)
	for i, b := range raw {
		token[i] = alphabet[int(b)%len(alphabet)]
	}
	return string(token)
}

// printGeneratedTokenBanner warns loudly on stderr that a random admin token
// was generated and explains how to set a persistent one.
func printGeneratedTokenBanner(token string) {
	fmt.Fprintln(os.Stderr)
	fmt.Fprintln(os.Stderr, "  ┌──────────────────────────────────────────────────────────────────────┐")
	fmt.Fprintln(os.Stderr, "  │  WARNING: No admin token configured — a random one was generated.    │")
	fmt.Fprintln(os.Stderr, "  │  It protects the Web UI, terminal, batch and upload APIs.            │")
	fmt.Fprintln(os.Stderr, "  └──────────────────────────────────────────────────────────────────────┘")
	fmt.Fprintf(os.Stderr, "    Admin token: %s\n", token)
	fmt.Fprintln(os.Stderr, "    (regenerated on every restart; set a persistent token with")
	fmt.Fprintln(os.Stderr, "     --admin-token <token> or the RDEV_ADMIN_TOKEN environment variable)")
	fmt.Fprintln(os.Stderr)
}

func parseBoolDefault(value string, fallback bool) bool {
	switch strings.ToLower(strings.TrimSpace(value)) {
	case "1", "true", "yes", "y", "on", "enable", "enabled":
		return true
	case "0", "false", "no", "n", "off", "disable", "disabled":
		return false
	default:
		return fallback
	}
}

// detectOutboundIP returns the preferred outbound IP (local network).
func detectOutboundIP() string {
	conn, err := net.DialTimeout("udp", "8.8.8.8:53", 1*time.Second)
	if err == nil {
		defer conn.Close()
		if addr, ok := conn.LocalAddr().(*net.UDPAddr); ok {
			return addr.IP.String()
		}
	}
	return "0.0.0.0"
}

// portFromAddr extracts port from ":8080" or "0.0.0.0:8080".
func portFromAddr(addr string) string {
	if strings.HasPrefix(addr, ":") {
		return addr[1:]
	}
	_, port, err := net.SplitHostPort(addr)
	if err != nil {
		return addr
	}
	return port
}
