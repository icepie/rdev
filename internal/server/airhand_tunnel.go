package server

import (
	"context"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"encoding/pem"
	"errors"
	"fmt"
	"io"
	"log"
	"math/big"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/lxzan/gws"
	"github.com/quic-go/quic-go"
	"rdev/internal/transport"
)

const (
	AirhandALPN = "rdev-airhand-v1"

	// Airhand 9-byte session stream header: [session_id u64 LE][lane u8]
	airhandHeaderLen      = 9
	airhandLaneControl    = 0
	airhandLaneBulk       = 1
	airhandLaneVideoStart = 2
	airhandMaxVideoLanes  = 4 // lanes 2..5

	// Airhand 9-byte datagram header: [session_id u64 LE][kind u8]
	airhandDatagramAudio   = 0
	airhandDatagramControl = 1

	// Fallback WS mux frame types: [1B type][8B session_id u64 LE][payload]
	airhandWSOpen         = 1
	airhandWSControlText  = 2
	airhandWSMediaBinary  = 3
	airhandWSClose        = 4
	airhandWSDatagramCtrl = 5
	airhandWSDatagramAud  = 6

	airhandMaxSignalBytes  = 64 * 1024
	airhandMaxControlBytes = 2 * 1024 * 1024
	airhandMaxVideoBytes   = 8 * 1024 * 1024
	airhandMaxQueueBytes   = 16 * 1024 * 1024

	airhandDesktopProxyPrefix = "/airhand-desktop"
	airhandWriteWait          = 15 * time.Second
	airhandReadWait           = 75 * time.Second
	airhandPingPeriod         = 25 * time.Second
)

// AirhandQUICStatus reports live runtime state of the independent UDP QUIC listener.
type AirhandQUICStatus struct {
	Running          bool   `json:"running"`
	Address          string `json:"address"`
	Fingerprint      string `json:"fingerprint"`
	ConnectedDevices int    `json:"connectedDevices"`
}

type airhandMsg struct {
	opcode gws.Opcode // gws.OpcodeText or gws.OpcodeBinary
	data   []byte
}

type airhandBrowserStream struct {
	id       uint64
	msgs     chan airhandMsg
	mu       sync.Mutex
	buffered int
	closed   chan struct{}
	once     sync.Once

	ctrlMu     sync.Mutex
	ctrlStream *quic.SendStream
}

func newAirhandBrowserStream(id uint64) *airhandBrowserStream {
	return &airhandBrowserStream{
		id:     id,
		msgs:   make(chan airhandMsg, 192),
		closed: make(chan struct{}),
	}
}

func (s *airhandBrowserStream) enqueue(opcode gws.Opcode, payload []byte) bool {
	s.mu.Lock()
	select {
	case <-s.closed:
		s.mu.Unlock()
		return false
	default:
	}
	if s.buffered+len(payload) > airhandMaxQueueBytes && opcode == gws.OpcodeBinary {
		var keptText []airhandMsg
		for s.buffered+len(payload) > airhandMaxQueueBytes {
			select {
			case old := <-s.msgs:
				s.buffered -= len(old.data)
				if old.opcode == gws.OpcodeText {
					keptText = append(keptText, old)
				}
			default:
				goto restored
			}
		}
	restored:
		for _, tm := range keptText {
			select {
			case s.msgs <- tm:
				s.buffered += len(tm.data)
			default:
			}
		}
	}
	cp := append([]byte(nil), payload...)
	s.buffered += len(cp)
	select {
	case s.msgs <- airhandMsg{opcode: opcode, data: cp}:
		s.mu.Unlock()
		return true
	case <-s.closed:
		s.buffered -= len(cp)
		s.mu.Unlock()
		return false
	default:
		if opcode == gws.OpcodeBinary {
			select {
			case old := <-s.msgs:
				s.buffered -= len(old.data)
			default:
			}
			select {
			case s.msgs <- airhandMsg{opcode: opcode, data: cp}:
				s.mu.Unlock()
				return true
			default:
			}
		}
		s.buffered -= len(cp)
		s.mu.Unlock()
		return false
	}
}

func (s *airhandBrowserStream) close() {
	s.once.Do(func() {
		close(s.closed)
		s.ctrlMu.Lock()
		if s.ctrlStream != nil {
			_ = s.ctrlStream.Close()
			s.ctrlStream = nil
		}
		s.ctrlMu.Unlock()
		s.mu.Lock()
		close(s.msgs)
		s.mu.Unlock()
	})
}

type airhandPeer interface {
	TransportName() string
	Codecs() []string
	AudioSupported() bool
	OpenSession(ctx context.Context) (*airhandBrowserStream, error)
	SendControl(stream *airhandBrowserStream, text []byte) error
	SendDatagram(stream *airhandBrowserStream, kind byte, payload []byte) error
	CloseSession(streamID uint64)
	Close()
}

// ---------- QUIC UDP Peer ----------

type airhandQUICPeer struct {
	deviceID string
	conn     *quic.Conn
	sig      *quic.Stream
	sigMu    sync.Mutex
	codecs   []string
	audio    bool

	mu      sync.RWMutex
	streams map[uint64]*airhandBrowserStream
	nextID  atomic.Uint64
	closed  chan struct{}
	once    sync.Once
}

func newAirhandQUICPeer(deviceID string, conn *quic.Conn, sig *quic.Stream, codecs []string, audio bool) *airhandQUICPeer {
	if len(codecs) == 0 {
		codecs = []string{"h264"}
	}
	return &airhandQUICPeer{
		deviceID: deviceID,
		conn:     conn,
		sig:      sig,
		codecs:   codecs,
		audio:    audio,
		streams:  make(map[uint64]*airhandBrowserStream),
		closed:   make(chan struct{}),
	}
}

func (p *airhandQUICPeer) TransportName() string { return "quic" }
func (p *airhandQUICPeer) Codecs() []string      { return append([]string(nil), p.codecs...) }
func (p *airhandQUICPeer) AudioSupported() bool  { return p.audio }

func (p *airhandQUICPeer) writeSignal(msg any) error {
	raw, err := json.Marshal(msg)
	if err != nil {
		return err
	}
	p.sigMu.Lock()
	defer p.sigMu.Unlock()
	return airhandWriteLenPrefixed(p.sig, raw)
}

func (p *airhandQUICPeer) OpenSession(ctx context.Context) (*airhandBrowserStream, error) {
	sid := p.nextID.Add(1)
	st := newAirhandBrowserStream(sid)
	p.mu.Lock()
	select {
	case <-p.closed:
		p.mu.Unlock()
		return nil, errors.New("airhand quic peer closed")
	default:
		p.streams[sid] = st
	}
	p.mu.Unlock()

	if err := p.writeSignal(map[string]any{
		"type":      "open",
		"sessionId": sid,
	}); err != nil {
		p.CloseSession(sid)
		return nil, err
	}

	uni, err := p.conn.OpenUniStreamSync(ctx)
	if err != nil {
		p.CloseSession(sid)
		return nil, fmt.Errorf("open quic control uni stream: %w", err)
	}
	var hdr [airhandHeaderLen]byte
	binary.LittleEndian.PutUint64(hdr[:8], sid)
	hdr[8] = airhandLaneControl
	if _, err := uni.Write(hdr[:]); err != nil {
		_ = uni.Close()
		p.CloseSession(sid)
		return nil, fmt.Errorf("write quic control header: %w", err)
	}
	st.ctrlMu.Lock()
	st.ctrlStream = uni
	st.ctrlMu.Unlock()
	return st, nil
}

func (p *airhandQUICPeer) SendControl(st *airhandBrowserStream, text []byte) error {
	st.ctrlMu.Lock()
	defer st.ctrlMu.Unlock()
	if st.ctrlStream == nil {
		return errors.New("quic control stream closed")
	}
	return airhandWriteLenPrefixed(st.ctrlStream, text)
}

func (p *airhandQUICPeer) SendDatagram(st *airhandBrowserStream, kind byte, payload []byte) error {
	buf := make([]byte, airhandHeaderLen+len(payload))
	binary.LittleEndian.PutUint64(buf[:8], st.id)
	buf[8] = kind
	copy(buf[airhandHeaderLen:], payload)
	return p.conn.SendDatagram(buf)
}

func (p *airhandQUICPeer) CloseSession(sid uint64) {
	p.mu.Lock()
	st := p.streams[sid]
	delete(p.streams, sid)
	p.mu.Unlock()
	if st != nil {
		st.close()
	}
	_ = p.writeSignal(map[string]any{
		"type":      "close",
		"sessionId": sid,
	})
}

func (p *airhandQUICPeer) getStream(sid uint64) *airhandBrowserStream {
	p.mu.RLock()
	st := p.streams[sid]
	p.mu.RUnlock()
	return st
}

func (p *airhandQUICPeer) Close() {
	p.once.Do(func() {
		close(p.closed)
		p.mu.Lock()
		for sid, st := range p.streams {
			st.close()
			delete(p.streams, sid)
		}
		p.mu.Unlock()
		_ = p.conn.CloseWithError(0, "closed")
	})
}

func (p *airhandQUICPeer) serveLoops(ctx context.Context) {
	defer p.Close()

	go func() {
		for {
			uni, err := p.conn.AcceptUniStream(ctx)
			if err != nil {
				p.Close()
				return
			}
			go p.handleUniStream(uni)
		}
	}()

	go func() {
		for {
			dgram, err := p.conn.ReceiveDatagram(ctx)
			if err != nil {
				p.Close()
				return
			}
			if len(dgram) <= airhandHeaderLen {
				continue
			}
			sid := binary.LittleEndian.Uint64(dgram[:8])
			kind := dgram[8]
			st := p.getStream(sid)
			if st == nil {
				continue
			}
			payload := dgram[airhandHeaderLen:]
			switch kind {
			case airhandDatagramAudio, airhandDatagramControl:
				st.enqueue(gws.OpcodeBinary, payload)
			}
		}
	}()

	for {
		raw, err := airhandReadLenPrefixed(p.sig, airhandMaxSignalBytes)
		if err != nil {
			return
		}
		var sig struct {
			Type      string `json:"type"`
			SessionID uint64 `json:"sessionId"`
		}
		if json.Unmarshal(raw, &sig) == nil && sig.Type == "close" && sig.SessionID > 0 {
			p.mu.Lock()
			st := p.streams[sig.SessionID]
			delete(p.streams, sig.SessionID)
			p.mu.Unlock()
			if st != nil {
				st.close()
			}
		}
	}
}

func (p *airhandQUICPeer) handleUniStream(uni *quic.ReceiveStream) {
	var hdr [airhandHeaderLen]byte
	if _, err := io.ReadFull(uni, hdr[:]); err != nil {
		return
	}
	sid := binary.LittleEndian.Uint64(hdr[:8])
	lane := hdr[8]
	st := p.getStream(sid)
	if st == nil {
		return
	}

	switch {
	case lane == airhandLaneControl:
		for {
			payload, err := airhandReadLenPrefixed(uni, airhandMaxControlBytes)
			if err != nil {
				return
			}
			if !st.enqueue(gws.OpcodeText, payload) {
				return
			}
		}
	case lane == airhandLaneBulk:
		for {
			payload, err := airhandReadLenPrefixed(uni, airhandMaxControlBytes)
			if err != nil {
				return
			}
			opcode := gws.OpcodeBinary
			if len(payload) > 0 && payload[0] == '{' {
				opcode = gws.OpcodeText
			}
			if !st.enqueue(opcode, payload) {
				return
			}
		}
	case lane >= airhandLaneVideoStart && lane < airhandLaneVideoStart+airhandMaxVideoLanes:
		for {
			payload, err := airhandReadLenPrefixed(uni, airhandMaxVideoBytes)
			if err != nil {
				return
			}
			if !st.enqueue(gws.OpcodeBinary, payload) {
				return
			}
		}
	}
}

// ---------- Fallback WebSocket Airhand Peer (gws) ----------

type airhandWSPeer struct {
	deviceID string
	conn     *gws.Conn
	codecs   []string
	audio    bool
	sendCh   chan []byte

	mu      sync.RWMutex
	streams map[uint64]*airhandBrowserStream
	nextID  atomic.Uint64
	closed  chan struct{}
	once    sync.Once
}

func newAirhandWSPeer(deviceID string, conn *gws.Conn, codecs []string, audio bool) *airhandWSPeer {
	if len(codecs) == 0 {
		codecs = []string{"h264"}
	}
	return &airhandWSPeer{
		deviceID: deviceID,
		conn:     conn,
		codecs:   codecs,
		audio:    audio,
		sendCh:   make(chan []byte, 256),
		streams:  make(map[uint64]*airhandBrowserStream),
		closed:   make(chan struct{}),
	}
}

func (p *airhandWSPeer) TransportName() string { return "ws" }
func (p *airhandWSPeer) Codecs() []string      { return append([]string(nil), p.codecs...) }
func (p *airhandWSPeer) AudioSupported() bool  { return p.audio }

func (p *airhandWSPeer) sendFrame(frameType byte, sid uint64, payload []byte) error {
	buf := make([]byte, 9+len(payload))
	buf[0] = frameType
	binary.LittleEndian.PutUint64(buf[1:9], sid)
	copy(buf[9:], payload)
	select {
	case p.sendCh <- buf:
		return nil
	case <-p.closed:
		return errors.New("airhand ws peer closed")
	default:
		return errors.New("airhand ws peer send queue full")
	}
}

func (p *airhandWSPeer) OpenSession(_ context.Context) (*airhandBrowserStream, error) {
	sid := p.nextID.Add(1)
	st := newAirhandBrowserStream(sid)
	p.mu.Lock()
	select {
	case <-p.closed:
		p.mu.Unlock()
		return nil, errors.New("airhand ws peer closed")
	default:
		p.streams[sid] = st
	}
	p.mu.Unlock()
	if err := p.sendFrame(airhandWSOpen, sid, nil); err != nil {
		p.CloseSession(sid)
		return nil, err
	}
	return st, nil
}

func (p *airhandWSPeer) SendControl(st *airhandBrowserStream, text []byte) error {
	return p.sendFrame(airhandWSControlText, st.id, text)
}

func (p *airhandWSPeer) SendDatagram(st *airhandBrowserStream, kind byte, payload []byte) error {
	ft := byte(airhandWSDatagramCtrl)
	if kind == airhandDatagramAudio {
		ft = airhandWSDatagramAud
	}
	return p.sendFrame(ft, st.id, payload)
}

func (p *airhandWSPeer) CloseSession(sid uint64) {
	p.mu.Lock()
	st := p.streams[sid]
	delete(p.streams, sid)
	p.mu.Unlock()
	if st != nil {
		st.close()
	}
	_ = p.sendFrame(airhandWSClose, sid, nil)
}

func (p *airhandWSPeer) Close() {
	p.once.Do(func() {
		close(p.closed)
		p.mu.Lock()
		for sid, st := range p.streams {
			st.close()
			delete(p.streams, sid)
		}
		p.mu.Unlock()
		if p.conn != nil {
			_ = p.conn.WriteClose(1000, nil)
		}
	})
}

func (p *airhandWSPeer) writeLoop() {
	ticker := time.NewTicker(airhandPingPeriod)
	defer ticker.Stop()
	for {
		select {
		case <-p.closed:
			return
		case raw := <-p.sendCh:
			_ = p.conn.SetWriteDeadline(time.Now().Add(airhandWriteWait))
			if err := p.conn.WriteMessage(gws.OpcodeBinary, raw); err != nil {
				p.Close()
				return
			}
		case <-ticker.C:
			_ = p.conn.SetWriteDeadline(time.Now().Add(airhandWriteWait))
			if err := p.conn.WritePing(nil); err != nil {
				p.Close()
				return
			}
		}
	}
}

func (p *airhandWSPeer) handleBinaryFrame(data []byte) {
	if len(data) < 9 {
		return
	}
	ft := data[0]
	sid := binary.LittleEndian.Uint64(data[1:9])
	payload := data[9:]
	p.mu.RLock()
	st := p.streams[sid]
	p.mu.RUnlock()
	if st == nil {
		return
	}
	switch ft {
	case airhandWSControlText:
		st.enqueue(gws.OpcodeText, payload)
	case airhandWSMediaBinary, airhandWSDatagramCtrl, airhandWSDatagramAud:
		st.enqueue(gws.OpcodeBinary, payload)
	case airhandWSClose:
		p.mu.Lock()
		delete(p.streams, sid)
		p.mu.Unlock()
		st.close()
	}
}

// ---------- Server Integration ----------

func selectAirhandTransport(preferred string, hasQUIC, hasWS bool) string {
	switch strings.ToLower(strings.TrimSpace(preferred)) {
	case "quic":
		if hasQUIC {
			return "quic"
		}
		if hasWS {
			return "ws"
		}
	case "ws", "wss":
		if hasWS {
			return "ws"
		}
		if hasQUIC {
			return "quic"
		}
	default:
		if hasQUIC {
			return "quic"
		}
		if hasWS {
			return "ws"
		}
	}
	return ""
}

func (s *Server) clientAirhandAvailable(client *ClientConn) bool {
	if client == nil {
		return false
	}
	s.airhandMu.RLock()
	ok := s.airhandQUIC[client.ID] != nil || s.airhandWS[client.ID] != nil
	s.airhandMu.RUnlock()
	return ok
}

func (s *Server) clientAirhandTransport(deviceID string) string {
	s.airhandMu.RLock()
	defer s.airhandMu.RUnlock()
	return selectAirhandTransport("auto", s.airhandQUIC[deviceID] != nil, s.airhandWS[deviceID] != nil)
}

func (s *Server) getAirhandPeer(deviceID, preferred string) airhandPeer {
	s.airhandMu.RLock()
	defer s.airhandMu.RUnlock()
	q := s.airhandQUIC[deviceID]
	w := s.airhandWS[deviceID]
	switch selectAirhandTransport(preferred, q != nil, w != nil) {
	case "quic":
		return q
	case "ws":
		return w
	}
	return nil
}

func (s *Server) AirhandQUICStatus() AirhandQUICStatus {
	s.airhandMu.RLock()
	defer s.airhandMu.RUnlock()
	return AirhandQUICStatus{
		Running:          s.airhandQUICRunning,
		Address:          s.airhandQUICAddr,
		Fingerprint:      s.airhandQUICFingerprint,
		ConnectedDevices: len(s.airhandQUIC),
	}
}

func (s *Server) closeAirhandTunnelsForClient(deviceID string) {
	s.airhandMu.Lock()
	q := s.airhandQUIC[deviceID]
	if q != nil {
		delete(s.airhandQUIC, deviceID)
	}
	w := s.airhandWS[deviceID]
	if w != nil {
		delete(s.airhandWS, deviceID)
	}
	s.airhandMu.Unlock()
	if q != nil {
		q.Close()
	}
	if w != nil {
		w.Close()
	}
}

func (s *Server) notifyAirhandChange() {
	s.mu.Lock()
	s.notifyDeviceWatchersLocked()
	s.mu.Unlock()
}

func (s *Server) authenticateAirhandDevice(deviceID, identity, proof string) (*ClientConn, bool) {
	deviceID = strings.TrimSpace(deviceID)
	identity = strings.TrimSpace(identity)
	proof = strings.TrimSpace(proof)
	if deviceID == "" {
		return nil, false
	}
	client := s.clientByID(deviceID)
	if client == nil {
		return nil, false
	}
	if identity != client.DeviceIdentity || !s.validateReconnectProof(identity, proof) {
		return nil, false
	}
	return client, true
}

// ServeAirhandQUIC runs the independent UDP QUIC listener for Airhand hosts.
func (s *Server) ServeAirhandQUIC(ctx context.Context, addr, certDir string) error {
	tlsCfg, fp, err := loadOrCreateAirhandQUICTLSConfig(certDir)
	if err != nil {
		return fmt.Errorf("init airhand quic tls: %w", err)
	}
	quicCfg := &quic.Config{
		EnableDatagrams:       true,
		KeepAlivePeriod:       15 * time.Second,
		MaxIdleTimeout:        60 * time.Second,
		MaxIncomingUniStreams: 512,
		MaxIncomingStreams:    64,
	}
	ln, err := quic.ListenAddr(addr, tlsCfg, quicCfg)
	if err != nil {
		return fmt.Errorf("listen airhand quic %s: %w", addr, err)
	}
	defer func() {
		_ = ln.Close()
		s.airhandMu.Lock()
		s.airhandQUICRunning = false
		s.airhandMu.Unlock()
	}()

	actualAddr := ln.Addr().String()
	s.airhandMu.Lock()
	s.airhandQUICRunning = true
	s.airhandQUICAddr = actualAddr
	s.airhandQUICFingerprint = fp
	s.airhandMu.Unlock()

	log.Printf("Airhand QUIC server listening on %s (udp)", actualAddr)

	go func() {
		<-ctx.Done()
		_ = ln.Close()
	}()

	for {
		conn, err := ln.Accept(ctx)
		if err != nil {
			if ctx.Err() != nil {
				return nil
			}
			log.Printf("airhand quic accept error: %v", err)
			continue
		}
		if conn.ConnectionState().TLS.NegotiatedProtocol == transport.NativeQUICALPN {
			go s.handleNativeQUICConn(ctx, conn)
		} else {
			go s.handleAirhandQUICConn(ctx, conn)
		}
	}
}

func (s *Server) handleAirhandQUICConn(ctx context.Context, conn *quic.Conn) {
	authCtx, cancel := context.WithTimeout(ctx, 12*time.Second)
	sig, err := conn.AcceptStream(authCtx)
	cancel()
	if err != nil {
		_ = conn.CloseWithError(1, "missing signaling stream")
		return
	}
	_ = sig.SetReadDeadline(time.Now().Add(10 * time.Second))
	raw, err := airhandReadLenPrefixed(sig, airhandMaxSignalBytes)
	_ = sig.SetReadDeadline(time.Time{})
	if err != nil {
		_ = conn.CloseWithError(2, "invalid auth frame")
		return
	}
	var authReq struct {
		Type           string   `json:"type"`
		DeviceID       string   `json:"deviceId"`
		DeviceIdentity string   `json:"deviceIdentity"`
		ReconnectProof string   `json:"reconnectProof"`
		Codecs         []string `json:"codecs"`
		Audio          bool     `json:"audio"`
		Version        string   `json:"version"`
	}
	if err := json.Unmarshal(raw, &authReq); err != nil || authReq.Type != "auth" {
		_ = airhandWriteLenPrefixed(sig, []byte(`{"type":"auth_err","error":"invalid auth payload"}`))
		_ = conn.CloseWithError(3, "invalid auth payload")
		return
	}
	client, ok := s.authenticateAirhandDevice(authReq.DeviceID, authReq.DeviceIdentity, authReq.ReconnectProof)
	if !ok {
		_ = airhandWriteLenPrefixed(sig, []byte(`{"type":"auth_err","error":"unauthorized"}`))
		_ = conn.CloseWithError(4, "unauthorized")
		return
	}
	ackRaw, _ := json.Marshal(map[string]any{
		"type":     "auth_ok",
		"deviceId": client.ID,
	})
	if err := airhandWriteLenPrefixed(sig, ackRaw); err != nil {
		_ = conn.CloseWithError(5, "write auth ack failed")
		return
	}

	peer := newAirhandQUICPeer(client.ID, conn, sig, authReq.Codecs, authReq.Audio)
	s.airhandMu.Lock()
	old := s.airhandQUIC[client.ID]
	s.airhandQUIC[client.ID] = peer
	s.airhandMu.Unlock()
	if old != nil {
		old.Close()
	}
	s.notifyAirhandChange()

	log.Printf("airhand quic host connected: device=%s remote=%s codecs=%v audio=%v", client.ID, conn.RemoteAddr(), authReq.Codecs, authReq.Audio)
	peer.serveLoops(ctx)

	s.airhandMu.Lock()
	removed := s.airhandQUIC[client.ID] == peer
	if removed {
		delete(s.airhandQUIC, client.ID)
	}
	s.airhandMu.Unlock()
	if removed {
		s.notifyAirhandChange()
	}
	log.Printf("airhand quic host disconnected: device=%s", client.ID)
}

// HandleAirhandTunnel accepts fallback WebSocket Airhand tunnels from devices when UDP 4433 is unreachable.
type airhandAgentWSHandler struct {
	gws.BuiltinEventHandler
	srv      *Server
	deviceID string
	codecs   []string
	audio    bool
	peer     *airhandWSPeer
}

func (s *Server) HandleAirhandTunnel(w http.ResponseWriter, r *http.Request) {
	deviceID := strings.TrimSpace(r.URL.Query().Get("device"))
	if deviceID == "" {
		deviceID = strings.TrimSpace(r.URL.Query().Get("deviceId"))
	}
	identity := strings.TrimSpace(r.URL.Query().Get("deviceIdentity"))
	proof := strings.TrimSpace(r.URL.Query().Get("reconnectProof"))
	client, ok := s.authenticateAirhandDevice(deviceID, identity, proof)
	if !ok {
		http.Error(w, "invalid device reconnect proof", http.StatusUnauthorized)
		return
	}

	codecs := []string{"h264"}
	if rawCodecs := strings.TrimSpace(r.URL.Query().Get("codecs")); rawCodecs != "" {
		var parsed []string
		for _, item := range strings.Split(rawCodecs, ",") {
			if v := strings.TrimSpace(item); v != "" {
				parsed = append(parsed, v)
			}
		}
		if len(parsed) > 0 {
			codecs = parsed
		}
	}
	rawAudio := strings.TrimSpace(r.URL.Query().Get("audio"))
	audio := strings.EqualFold(rawAudio, "true") || rawAudio == "1"

	handler := &airhandAgentWSHandler{
		srv:      s,
		deviceID: client.ID,
		codecs:   codecs,
		audio:    audio,
	}
	upgrader := gws.NewUpgrader(handler, &gws.ServerOption{
		ReadMaxPayloadSize: airhandMaxVideoBytes + 64,
		CheckUtf8Enabled:   false,
	})
	socket, err := upgrader.Upgrade(w, r)
	if err != nil {
		return
	}
	socket.ReadLoop()
}

func (h *airhandAgentWSHandler) OnOpen(socket *gws.Conn) {
	_ = socket.SetReadDeadline(time.Now().Add(airhandReadWait))
	peer := newAirhandWSPeer(h.deviceID, socket, h.codecs, h.audio)
	h.peer = peer

	h.srv.airhandMu.Lock()
	old := h.srv.airhandWS[h.deviceID]
	h.srv.airhandWS[h.deviceID] = peer
	h.srv.airhandMu.Unlock()
	if old != nil {
		old.Close()
	}
	h.srv.notifyAirhandChange()
	log.Printf("airhand ws fallback host connected: device=%s codecs=%v audio=%v", h.deviceID, h.codecs, h.audio)
	go peer.writeLoop()
}

func (h *airhandAgentWSHandler) OnMessage(socket *gws.Conn, message *gws.Message) {
	defer message.Close()
	_ = socket.SetReadDeadline(time.Now().Add(airhandReadWait))
	if h.peer == nil || message.Opcode != gws.OpcodeBinary {
		return
	}
	h.peer.handleBinaryFrame(message.Bytes())
}

func (h *airhandAgentWSHandler) OnPong(socket *gws.Conn, _ []byte) {
	_ = socket.SetReadDeadline(time.Now().Add(airhandReadWait))
}

func (h *airhandAgentWSHandler) OnPing(socket *gws.Conn, payload []byte) {
	_ = socket.SetReadDeadline(time.Now().Add(airhandReadWait))
	_ = socket.WritePong(payload)
}

func (h *airhandAgentWSHandler) OnClose(_ *gws.Conn, _ error) {
	if h.peer == nil {
		return
	}
	h.peer.Close()
	h.srv.airhandMu.Lock()
	removed := h.srv.airhandWS[h.deviceID] == h.peer
	if removed {
		delete(h.srv.airhandWS, h.deviceID)
	}
	h.srv.airhandMu.Unlock()
	if removed {
		h.srv.notifyAirhandChange()
	}
	log.Printf("airhand ws fallback host disconnected: device=%s", h.deviceID)
}

// ---------- Browser Airhand Desktop WebSocket Bridge ----------

type airhandBrowserWSHandler struct {
	gws.BuiltinEventHandler
	peer    airhandPeer
	stream  *airhandBrowserStream
	writeMu sync.Mutex
}

func airhandDeviceFromPath(path string) (string, bool) {
	path = strings.TrimPrefix(path, airhandDesktopProxyPrefix)
	path = strings.TrimPrefix(path, "/")
	if path == "" {
		return "", false
	}
	deviceID, _, _ := strings.Cut(path, "/")
	deviceID = strings.TrimSpace(deviceID)
	return deviceID, deviceID != ""
}

// HandleAirhandDesktopWS bridges an authenticated browser WebSocket to the device's Airhand peer.
func (s *Server) HandleAirhandDesktopWS(w http.ResponseWriter, r *http.Request) {
	if !s.requireAuth(w, r) {
		return
	}
	if strings.EqualFold(r.Header.Get("Upgrade"), "websocket") && !requireOrigin(w, r) {
		return
	}
	deviceID, ok := airhandDeviceFromPath(r.URL.Path)
	if !ok {
		deviceID = strings.TrimSpace(r.URL.Query().Get("device"))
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
	if client.Password != "" && !s.deviceAuthBypassed(r) {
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
	}

	transportPref := strings.TrimSpace(r.URL.Query().Get("transport"))
	peer := s.getAirhandPeer(deviceID, transportPref)
	if peer == nil {
		http.Error(w, "airhand desktop transport is not connected", http.StatusBadGateway)
		return
	}

	openCtx, cancel := context.WithTimeout(r.Context(), 10*time.Second)
	st, err := peer.OpenSession(openCtx)
	cancel()
	if err != nil {
		http.Error(w, "failed to open airhand session: "+err.Error(), http.StatusBadGateway)
		return
	}

	handler := &airhandBrowserWSHandler{
		peer:   peer,
		stream: st,
	}
	upgrader := gws.NewUpgrader(handler, &gws.ServerOption{
		ReadMaxPayloadSize: airhandMaxControlBytes,
		CheckUtf8Enabled:   false,
	})
	socket, err := upgrader.Upgrade(w, r)
	if err != nil {
		peer.CloseSession(st.id)
		return
	}
	socket.ReadLoop()
}

func (h *airhandBrowserWSHandler) writeMessage(socket *gws.Conn, opcode gws.Opcode, data []byte) error {
	h.writeMu.Lock()
	defer h.writeMu.Unlock()
	_ = socket.SetWriteDeadline(time.Now().Add(airhandWriteWait))
	return socket.WriteMessage(opcode, data)
}

func (h *airhandBrowserWSHandler) OnOpen(socket *gws.Conn) {
	_ = socket.SetReadDeadline(time.Now().Add(airhandReadWait))
	initPayload, _ := json.Marshal(map[string]any{
		"type":      "transport",
		"mode":      h.peer.TransportName(),
		"codecs":    h.peer.Codecs(),
		"audio":     h.peer.AudioSupported(),
		"sessionId": h.stream.id,
	})
	if err := h.writeMessage(socket, gws.OpcodeText, initPayload); err != nil {
		h.peer.CloseSession(h.stream.id)
		_ = socket.WriteClose(1011, nil)
		return
	}

	go func() {
		for msg := range h.stream.msgs {
			h.stream.mu.Lock()
			h.stream.buffered -= len(msg.data)
			if h.stream.buffered < 0 {
				h.stream.buffered = 0
			}
			h.stream.mu.Unlock()
			if err := h.writeMessage(socket, msg.opcode, msg.data); err != nil {
				h.peer.CloseSession(h.stream.id)
				_ = socket.WriteClose(1000, nil)
				return
			}
		}
		_ = socket.WriteClose(1000, nil)
	}()
}

func (h *airhandBrowserWSHandler) OnMessage(socket *gws.Conn, message *gws.Message) {
	defer message.Close()
	_ = socket.SetReadDeadline(time.Now().Add(airhandReadWait))
	data := message.Bytes()
	switch message.Opcode {
	case gws.OpcodeText:
		if err := h.peer.SendControl(h.stream, data); err != nil {
			h.peer.CloseSession(h.stream.id)
			_ = socket.WriteClose(1011, nil)
		}
	case gws.OpcodeBinary:
		if len(data) == 0 {
			return
		}
		_ = h.peer.SendDatagram(h.stream, airhandDatagramControl, data)
	}
}

func (h *airhandBrowserWSHandler) OnPing(socket *gws.Conn, payload []byte) {
	_ = socket.SetReadDeadline(time.Now().Add(airhandReadWait))
	h.writeMu.Lock()
	_ = socket.WritePong(payload)
	h.writeMu.Unlock()
}

func (h *airhandBrowserWSHandler) OnPong(socket *gws.Conn, _ []byte) {
	_ = socket.SetReadDeadline(time.Now().Add(airhandReadWait))
}

func (h *airhandBrowserWSHandler) OnClose(_ *gws.Conn, _ error) {
	h.peer.CloseSession(h.stream.id)
}

// ---------- Wire & TLS Helpers ----------

func airhandWriteLenPrefixed(w io.Writer, payload []byte) error {
	var hdr [4]byte
	binary.LittleEndian.PutUint32(hdr[:], uint32(len(payload)))
	if _, err := w.Write(hdr[:]); err != nil {
		return err
	}
	if len(payload) == 0 {
		return nil
	}
	_, err := w.Write(payload)
	return err
}

func airhandReadLenPrefixed(r io.Reader, maxLen int) ([]byte, error) {
	var hdr [4]byte
	if _, err := io.ReadFull(r, hdr[:]); err != nil {
		return nil, err
	}
	n := int(binary.LittleEndian.Uint32(hdr[:]))
	if n < 0 || n > maxLen {
		return nil, fmt.Errorf("frame too large: %d > %d", n, maxLen)
	}
	if n == 0 {
		return nil, nil
	}
	buf := make([]byte, n)
	if _, err := io.ReadFull(r, buf); err != nil {
		return nil, err
	}
	return buf, nil
}

func loadOrCreateAirhandQUICTLSConfig(certDir string) (*tls.Config, string, error) {
	var certPEM, keyPEM []byte
	var certPath, keyPath string
	if strings.TrimSpace(certDir) != "" {
		if err := os.MkdirAll(certDir, 0o700); err == nil {
			certPath = filepath.Join(certDir, "cert.pem")
			keyPath = filepath.Join(certDir, "key.pem")
			cBytes, cErr := os.ReadFile(certPath)
			kBytes, kErr := os.ReadFile(keyPath)
			if cErr == nil && kErr == nil {
				certPEM = cBytes
				keyPEM = kBytes
			}
		}
	}

	if len(certPEM) == 0 || len(keyPEM) == 0 {
		priv, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
		if err != nil {
			return nil, "", err
		}
		serial, _ := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 128))
		tmpl := x509.Certificate{
			SerialNumber: serial,
			Subject: pkix.Name{
				CommonName:   "RDev Airhand QUIC",
				Organization: []string{"RDev"},
			},
			NotBefore:             time.Now().Add(-time.Hour),
			NotAfter:              time.Now().Add(10 * 365 * 24 * time.Hour),
			KeyUsage:              x509.KeyUsageKeyEncipherment | x509.KeyUsageDigitalSignature,
			ExtKeyUsage:           []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
			BasicConstraintsValid: true,
			DNSNames:              []string{"localhost", "rdev"},
			IPAddresses:           []net.IP{net.ParseIP("127.0.0.1"), net.ParseIP("::1")},
		}
		der, err := x509.CreateCertificate(rand.Reader, &tmpl, &tmpl, &priv.PublicKey, priv)
		if err != nil {
			return nil, "", err
		}
		keyDER, err := x509.MarshalECPrivateKey(priv)
		if err != nil {
			return nil, "", err
		}
		certPEM = pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: der})
		keyPEM = pem.EncodeToMemory(&pem.Block{Type: "EC PRIVATE KEY", Bytes: keyDER})
		if certPath != "" && keyPath != "" {
			_ = os.WriteFile(certPath, certPEM, 0o600)
			_ = os.WriteFile(keyPath, keyPEM, 0o600)
		}
	}

	tlsCert, err := tls.X509KeyPair(certPEM, keyPEM)
	if err != nil {
		return nil, "", err
	}
	var fp string
	if len(tlsCert.Certificate) > 0 {
		sum := sha256.Sum256(tlsCert.Certificate[0])
		fp = hex.EncodeToString(sum[:])
	}
	return &tls.Config{
		Certificates: []tls.Certificate{tlsCert},
		NextProtos:   []string{AirhandALPN, transport.NativeQUICALPN},
		MinVersion:   tls.VersionTLS13,
	}, fp, nil
}
