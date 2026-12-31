package server

import (
	"crypto/rand"
	"crypto/rsa"
	"crypto/x509"
	"encoding/hex"
	"encoding/pem"
	"fmt"
	"io"
	"log"
	"net"
	"os"
	"path/filepath"
	"strconv"
	"sync"
	"time"

	gossh "golang.org/x/crypto/ssh"

	"github.com/gliderlabs/ssh"
	"rdev/internal/protocol"
)

type sshAuthContextKeyType struct{}

var sshAuthContextKey = sshAuthContextKeyType{}

type sshAuthRecord struct {
	verified bool
	client   *ClientConn
}

func sshAuthenticatedClient(ctx ssh.Context, srv *Server) (*ClientConn, bool) {
	rec, _ := ctx.Value(sshAuthContextKey).(*sshAuthRecord)
	if rec == nil || !rec.verified || rec.client == nil {
		return nil, false
	}
	client, ok := srv.GetClient(ctx.User())
	if !ok || client != rec.client {
		return nil, false
	}
	return client, true
}

// SSHServer wraps the gliderlabs SSH server
type SSHServer struct {
	server          *ssh.Server
	srv             *Server
	hostKey         gossh.Signer
	authKeys        []gossh.PublicKey
	authKeysMu      sync.RWMutex
	authKeysLoaded  bool
	authKeysModTime time.Time
	authKeysSize    int64
	fwdHandler      *ForwardedTCPHandler // for -R port forwarding
}

// NewSSHServer creates a new SSH server
func NewSSHServer(srv *Server, addr, hostKeyPath, authorizedKeysPath string) (*SSHServer, error) {
	s := &SSHServer{srv: srv}

	signer, err := s.loadOrGenerateHostKey(hostKeyPath)
	if err != nil {
		return nil, fmt.Errorf("host key: %w", err)
	}
	s.hostKey = signer
	s.loadAuthorizedKeys(authorizedKeysPath)
	s.fwdHandler = &ForwardedTCPHandler{srv: srv}

	sshServer := &ssh.Server{
		Addr:                       addr,
		Handler:                    s.handleSession,
		PublicKeyHandler:           s.handlePublicKey,
		PasswordHandler:            s.handlePassword,
		KeyboardInteractiveHandler: s.handleKeyboardInteractive,
		BannerHandler: func(ctx ssh.Context) string {
			clientID := ctx.User()
			if _, ok := srv.GetClient(clientID); !ok {
				return fmt.Sprintf("\r\n⚠ Device '%s' is not connected.\r\n", clientID)
			}
			return ""
		},
		SubsystemHandlers: map[string]ssh.SubsystemHandler{
			"sftp": s.handleSession,
		},
		// Port forwarding
		ChannelHandlers: map[string]ssh.ChannelHandler{
			"session":      ssh.DefaultSessionHandler,
			"direct-tcpip": s.handleDirectTCPIP,
		},
		RequestHandlers: map[string]ssh.RequestHandler{
			"tcpip-forward":        s.fwdHandler.HandleSSHRequest,
			"cancel-tcpip-forward": s.fwdHandler.HandleSSHRequest,
		},
		// Allow port forwarding only for authenticated sessions bound to a connected device.
		LocalPortForwardingCallback: func(ctx ssh.Context, destAddr string, destPort uint32) bool {
			clientID := ctx.User()
			if _, ok := sshAuthenticatedClient(ctx, srv); !ok {
				log.Printf("ssh fwd -L: client %s not authenticated or not connected, denied", clientID)
				return false
			}
			log.Printf("ssh fwd -L: %s -> %s:%d allowed", clientID, destAddr, destPort)
			return true
		},
		ReversePortForwardingCallback: func(ctx ssh.Context, bindAddr string, bindPort uint32) bool {
			if _, ok := sshAuthenticatedClient(ctx, srv); !ok {
				log.Printf("ssh fwd -R: client %s not authenticated or not connected, denied", ctx.User())
				return false
			}
			log.Printf("ssh fwd -R: %s bind %s:%d allowed", ctx.User(), bindAddr, bindPort)
			return true
		},
	}

	sshServer.AddHostKey(signer)

	s.server = sshServer
	return s, nil
}

// ListenAndServe starts the SSH server
func (s *SSHServer) ListenAndServe() error {
	log.Printf("SSH server listening on %s", s.server.Addr)
	return s.server.ListenAndServe()
}

// --- Host key and auth ---

func (s *SSHServer) loadOrGenerateHostKey(path string) (gossh.Signer, error) {
	if path == "" {
		key, err := rsa.GenerateKey(rand.Reader, 2048)
		if err != nil {
			return nil, err
		}
		return gossh.NewSignerFromKey(key)
	}
	data, err := os.ReadFile(path)
	if err == nil {
		return gossh.ParsePrivateKey(data)
	}
	key, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		return nil, err
	}
	pemData := pem.EncodeToMemory(&pem.Block{Type: "RSA PRIVATE KEY", Bytes: x509.MarshalPKCS1PrivateKey(key)})
	if err := os.MkdirAll(filepath.Dir(path), 0700); err != nil {
		return nil, err
	}
	if err := os.WriteFile(path, pemData, 0600); err != nil {
		return nil, err
	}
	log.Printf("generated new host key: %s", path)
	return gossh.NewSignerFromKey(key)
}

func (s *SSHServer) loadAuthorizedKeys(path string) {
	if path == "" {
		return
	}
	info, err := os.Stat(path)
	if err != nil {
		if os.IsNotExist(err) {
			s.authKeysMu.Lock()
			hadKeys := len(s.authKeys) > 0
			s.authKeys = nil
			s.authKeysLoaded = true
			s.authKeysModTime = time.Time{}
			s.authKeysSize = -1
			s.authKeysMu.Unlock()
			if hadKeys {
				log.Printf("cleared authorized keys (%s removed)", path)
			}
			return
		}
		log.Printf("error reading authorized_keys: %v", err)
		return
	}
	s.authKeysMu.RLock()
	unchanged := s.authKeysLoaded && info.ModTime().Equal(s.authKeysModTime) && info.Size() == s.authKeysSize
	s.authKeysMu.RUnlock()
	if unchanged {
		return
	}
	data, err := os.ReadFile(path)
	if err != nil {
		if !os.IsNotExist(err) {
			log.Printf("error reading authorized_keys: %v", err)
		}
		return
	}
	var parsed []gossh.PublicKey
	for len(data) > 0 {
		pubKey, _, _, rest, err := gossh.ParseAuthorizedKey(data)
		if err != nil {
			break
		}
		parsed = append(parsed, pubKey)
		data = rest
	}
	s.authKeysMu.Lock()
	s.authKeys = parsed
	s.authKeysLoaded = true
	s.authKeysModTime = info.ModTime()
	s.authKeysSize = info.Size()
	s.authKeysMu.Unlock()
	log.Printf("loaded %d authorized keys from %s", len(parsed), path)
}

func (s *SSHServer) handlePublicKey(ctx ssh.Context, key ssh.PublicKey) bool {
	clientID := ctx.User()
	client, ok := s.srv.GetClient(clientID)
	if !ok {
		return false
	}
	s.authKeysMu.RLock()
	defer s.authKeysMu.RUnlock()
	for _, authKey := range s.authKeys {
		if ssh.KeysEqual(key, authKey) {
			ctx.SetValue(sshAuthContextKey, &sshAuthRecord{verified: true, client: client})
			log.Printf("ssh auth: %s authenticated via public key", clientID)
			return true
		}
	}
	// No authorized_keys match: allow if client has no password (open mode)
	if client.Password == "" {
		ctx.SetValue(sshAuthContextKey, &sshAuthRecord{verified: true, client: client})
		log.Printf("ssh auth: %s accepted (no auth required)", clientID)
		return true
	}
	return false
}

func (s *SSHServer) handlePassword(ctx ssh.Context, pass string) bool {
	clientID := ctx.User()
	client, ok := s.srv.GetClient(clientID)
	if !ok {
		return false
	}
	// Open mode: no password set, any password works
	if client.Password == "" {
		ctx.SetValue(sshAuthContextKey, &sshAuthRecord{verified: true, client: client})
		log.Printf("ssh auth: %s accepted (no auth required)", clientID)
		return true
	}
	// Brute-force throttle keyed per (source IP, deviceID): reject during cooldown without comparing.
	limitKey := deviceAuthLimitKey(remoteAddrIP(ctx.RemoteAddr()), clientID)
	if wait := s.srv.authLimiter.Wait(limitKey); wait > 0 {
		log.Printf("ssh auth: %s throttled, %s cooldown remaining", clientID, wait.Round(time.Millisecond))
		return false
	}
	// Constant-time compare: do not leak password prefix via timing.
	if constantTimeEqual(client.Password, pass) {
		s.srv.authLimiter.Success(limitKey)
		ctx.SetValue(sshAuthContextKey, &sshAuthRecord{verified: true, client: client})
		log.Printf("ssh auth: %s authenticated via password", clientID)
		return true
	}
	s.srv.authLimiter.Fail(limitKey)
	return false
}

func (s *SSHServer) handleKeyboardInteractive(ctx ssh.Context, challenger gossh.KeyboardInteractiveChallenge) bool {
	clientID := ctx.User()
	client, ok := s.srv.GetClient(clientID)
	if !ok {
		return false
	}
	// Open mode: no challenge, auto-accept
	if client.Password == "" {
		ctx.SetValue(sshAuthContextKey, &sshAuthRecord{verified: true, client: client})
		log.Printf("ssh auth: %s accepted via keyboard-interactive (no auth required)", clientID)
		return true
	}
	// Brute-force throttle keyed per (source IP, deviceID): reject during cooldown without comparing.
	limitKey := deviceAuthLimitKey(remoteAddrIP(ctx.RemoteAddr()), clientID)
	if wait := s.srv.authLimiter.Wait(limitKey); wait > 0 {
		log.Printf("ssh auth: %s throttled, %s cooldown remaining", clientID, wait.Round(time.Millisecond))
		return false
	}
	// Password-protected: challenge the user
	answers, err := challenger("RDev Authentication", "", []string{"Password: "}, []bool{false})
	if err != nil || len(answers) == 0 {
		return false
	}
	// Constant-time compare: do not leak password prefix via timing.
	if constantTimeEqual(client.Password, answers[0]) {
		s.srv.authLimiter.Success(limitKey)
		ctx.SetValue(sshAuthContextKey, &sshAuthRecord{verified: true, client: client})
		log.Printf("ssh auth: %s authenticated via keyboard-interactive", clientID)
		return true
	}
	s.srv.authLimiter.Fail(limitKey)
	return false
}

// --- Session handling (shell/exec/sftp) ---

func generateID() string {
	b := make([]byte, 16)
	rand.Read(b)
	return hex.EncodeToString(b)
}

func (s *SSHServer) handleSession(sess ssh.Session) {
	defer func() {
		if r := recover(); r != nil {
			log.Printf("PANIC in handleSession: %v", r)
			sess.Exit(1)
		}
	}()
	clientID := sess.User()
	client, ok := sshAuthenticatedClient(sess.Context(), s.srv)
	if !ok {
		fmt.Fprintf(sess, "rdev: client '%s' is not connected\n", clientID)
		sess.Exit(1)
		return
	}

	sessionID := generateID()
	subsystem := sess.Subsystem()
	ptyReq, winCh, isPty := sess.Pty()

	// Request PTY on the device only for interactive shell sessions
	wantPty := isPty && subsystem == ""

	command := sess.RawCommand()
	newSessionMsg := &protocol.Message{
		Type:      protocol.MsgNewSession,
		ClientID:  clientID,
		SessionID: sessionID,
		Subsystem: subsystem,
		Command:   command,
		Pty:       wantPty,
		Env:       sess.Environ(),
		Term:      ptyReq.Term,
		Rows:      ptyReq.Window.Height,
		Cols:      ptyReq.Window.Width,
		Modes:     ptyReq.Modes,
	}

	proxySess := &ProxySession{
		ID:       sessionID,
		ClientID: clientID,
		WriteCh:  make(chan []byte, 8192),
		StderrCh: make(chan []byte, 2048),
		CloseCh:  make(chan struct{}, 1),
		Done:     make(chan struct{}),
		exitDone: make(chan struct{}),
		CloseSSH: func() { sess.Close() },
		ExitSSH:  func(code int) { sess.Exit(code) },
	}
	proxySess.SetSessionMeta(wantPty, ptyReq.Term, command, subsystem, ptyReq.Window.Height, ptyReq.Window.Width)

	if !s.srv.RegisterSession(proxySess, client) {
		fmt.Fprintf(sess, "rdev: too many active sessions on device\n")
		sess.Exit(1)
		return
	}
	defer func() {
		s.srv.removeSession(sessionID)
		client.mu.Lock()
		delete(client.Sessions, sessionID)
		client.mu.Unlock()
	}()

	if err := client.Send(newSessionMsg); err != nil {
		fmt.Fprintf(sess, "rdev: failed to reach client\n")
		sess.Exit(1)
		return
	}

	var once sync.Once
	cleanup := func() { once.Do(func() { close(proxySess.Done) }) }

	// Window resize
	if isPty && winCh != nil {
		go func() {
			for win := range winCh {
				client.Send(&protocol.Message{
					Type:      protocol.MsgResize,
					SessionID: sessionID,
					Rows:      win.Height,
					Cols:      win.Width,
				})
			}
		}()
	}

	// SSH client stdin -> client device (binary frame)
	go func() {
		buf := make([]byte, 32*1024)
		for {
			n, err := sess.Read(buf)
			if n > 0 {
				client.SendBinary(protocol.BinData, sessionID, buf[:n])
			}
			if err != nil {
				if err == io.EOF {
					client.Send(&protocol.Message{Type: protocol.MsgStdinClose, SessionID: sessionID})
				} else {
					client.Send(&protocol.Message{Type: protocol.MsgClose, SessionID: sessionID})
					cleanup()
				}
				return
			}
		}
	}()

	var outputWg sync.WaitGroup
	// Client device stdout -> SSH client
	outputWg.Add(1)
	go func() {
		defer outputWg.Done()
		for data := range proxySess.WriteCh {
			if _, err := sess.Write(data); err != nil {
				cleanup()
				return
			}
		}
	}()

	// Client device stderr -> SSH client
	outputWg.Add(1)
	go func() {
		defer outputWg.Done()
		if stderr := sess.Stderr(); stderr != nil {
			for data := range proxySess.StderrCh {
				if _, err := stderr.Write(data); err != nil {
					return
				}
			}
		} else {
			for range proxySess.StderrCh {
			}
		}
	}()

	go func() {
		outputWg.Wait()
		sess.Exit(proxySess.WaitExitCode(500 * time.Millisecond))
		cleanup()
	}()

	// When client device says Close, drain channels and exit
	go func() {
		<-proxySess.CloseCh
		proxySess.NotifyObserversClose()
		proxySess.CloseOutput()
	}()

	<-proxySess.Done
	proxySess.SignalClose()
	proxySess.NotifyObserversClose() // ensure observers are notified on any exit path
	proxySess.CloseOutput()
}

// --- Port forwarding: -L (local/direct-tcpip) ---

func (s *SSHServer) handleDirectTCPIP(srv *ssh.Server, conn *gossh.ServerConn, newChan gossh.NewChannel, ctx ssh.Context) {
	clientID := ctx.User()
	client, ok := sshAuthenticatedClient(ctx, s.srv)
	if !ok {
		newChan.Reject(gossh.ConnectionFailed, "client not connected")
		return
	}

	d := localForwardChannelData{}
	if err := gossh.Unmarshal(newChan.ExtraData(), &d); err != nil {
		newChan.Reject(gossh.ConnectionFailed, "bad forward data")
		return
	}

	forwardID := generateID()
	dest := net.JoinHostPort(d.DestAddr, strconv.FormatUint(uint64(d.DestPort), 10))
	log.Printf("ssh fwd -L: %s -> %s (forwardID=%s)", clientID, dest, forwardID)

	fwd := &ProxyForward{
		ID:       forwardID,
		ClientID: clientID,
		WriteCh:  make(chan []byte, 16384),
		CloseCh:  make(chan struct{}, 1),
		OpenCh:   make(chan struct{}),
		Done:     make(chan struct{}),
	}
	if !s.srv.RegisterForward(fwd, client) {
		newChan.Reject(gossh.ResourceShortage, "too many active forwards")
		return
	}
	defer func() {
		s.srv.removeForward(forwardID)
		client.mu.Lock()
		delete(client.Forwards, forwardID)
		client.mu.Unlock()
	}()

	// Send connect request to client device before accepting the SSH channel,
	// so early SSH payload cannot outrun the device-side TCP connection.
	if err := client.Send(&protocol.Message{
		Type:      protocol.MsgTCPConnect,
		ClientID:  clientID,
		ForwardID: forwardID,
		Host:      d.DestAddr,
		Port:      int(d.DestPort),
	}); err != nil {
		newChan.Reject(gossh.ConnectionFailed, "failed to reach client device")
		return
	}

	select {
	case <-fwd.OpenCh:
		if msg := fwd.FailError(); msg != "" {
			newChan.Reject(gossh.ConnectionFailed, msg)
			return
		}
	case <-time.After(10 * time.Second):
		newChan.Reject(gossh.ConnectionFailed, "device TCP connect timeout")
		client.Send(&protocol.Message{Type: protocol.MsgTCPClose, ForwardID: forwardID})
		return
	case <-ctx.Done():
		client.Send(&protocol.Message{Type: protocol.MsgTCPClose, ForwardID: forwardID})
		return
	}

	ch, reqs, err := newChan.Accept()
	if err != nil {
		client.Send(&protocol.Message{Type: protocol.MsgTCPClose, ForwardID: forwardID})
		return
	}
	fwd.CloseSSH = func() { ch.Close() }
	go gossh.DiscardRequests(reqs)

	var once sync.Once
	cleanup := func() { once.Do(func() { close(fwd.Done) }) }

	// SSH channel -> client device (binary frame)
	go func() {
		buf := make([]byte, 32*1024)
		for {
			n, err := ch.Read(buf)
			if n > 0 {
				client.SendBinary(protocol.BinTCPData, forwardID, buf[:n])
			}
			if err != nil {
				client.Send(&protocol.Message{Type: protocol.MsgTCPClose, ForwardID: forwardID})
				cleanup()
				return
			}
		}
	}()

	// Client device -> SSH channel (data from remote target)
	go func() {
		for data := range fwd.WriteCh {
			if _, err := ch.Write(data); err != nil {
				cleanup()
				return
			}
		}
		ch.Close()
		cleanup()
	}()

	// When close signal received, close the write channel
	go func() {
		<-fwd.CloseCh
		fwd.CloseOutput()
	}()

	<-fwd.Done
}

// localForwardChannelData matches RFC4254 Section 7.2
type localForwardChannelData struct {
	DestAddr   string
	DestPort   uint32
	OriginAddr string
	OriginPort uint32
}

// WatchAuthorizedKeys periodically reloads the authorized_keys file
func (s *SSHServer) WatchAuthorizedKeys(path string) {
	if path == "" {
		return
	}
	go func() {
		ticker := time.NewTicker(30 * time.Second)
		defer ticker.Stop()
		for range ticker.C {
			s.loadAuthorizedKeys(path)
		}
	}()
}
