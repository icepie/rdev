package server

import (
	"encoding/binary"
	"log"
	"net/http"
	"strings"
	"time"

	"github.com/lxzan/gws"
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
	if client.NativeDesktop == nil || !client.NativeDesktop.Supported {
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
