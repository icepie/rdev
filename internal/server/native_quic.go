package server

import (
	"context"
	"encoding/json"
	"net"
	"time"

	"github.com/quic-go/quic-go"
	"rdev/internal/transport"
)

func (s *Server) nativeQUICFingerprint(client *ClientConn) string {
	if !client.supportsNativeIO && (client.NativeDesktop == nil || !client.NativeDesktop.Supported) {
		return ""
	}
	status := s.AirhandQUICStatus()
	if !status.Running {
		return ""
	}
	return status.Fingerprint
}

// The NX tunnel owns the connection. Closing it also interrupts pending reads
// when a device disconnects, a lease is acquired, or a newer tunnel replaces it.
type nativeQUICStream struct {
	*quic.Stream
	conn *quic.Conn
}

func (s nativeQUICStream) LocalAddr() net.Addr  { return s.conn.LocalAddr() }
func (s nativeQUICStream) RemoteAddr() net.Addr { return s.conn.RemoteAddr() }
func (s nativeQUICStream) Close() error         { return s.conn.CloseWithError(0, "tunnel closed") }

func (s *Server) handleNativeQUICConn(ctx context.Context, conn *quic.Conn) {
	defer conn.CloseWithError(0, "tunnel closed")
	authCtx, cancel := context.WithTimeout(ctx, 8*time.Second)
	defer cancel()
	stream, err := conn.AcceptStream(authCtx)
	if err != nil {
		return
	}
	_ = stream.SetDeadline(time.Now().Add(8 * time.Second))
	frame, err := transport.ReadFrameLimit(stream, 4096)
	if err != nil || frame.Kind != transport.KindJSON {
		return
	}
	var auth transport.NativeQUICAuth
	if json.Unmarshal(frame.Payload, &auth) != nil {
		return
	}
	client := s.clientByID(auth.DeviceID)
	if client == nil || client.DeviceIdentity != auth.Identity {
		return
	}
	if auth.IO {
		s.serveNativeIO(client, auth.Proof, conn, stream)
		return
	}
	tunnel := newGPUDesktopStreamTunnel(auth.DeviceID, nativeQUICStream{stream, conn})
	if !s.registerNativeDesktopTunnel(tunnel, client, auth.Proof) {
		return
	}
	defer s.unregisterNativeDesktopTunnel(tunnel)
	defer tunnel.close()
	if transport.WriteFrame(stream, transport.KindJSON, []byte(`{"ok":true}`)) != nil {
		return
	}
	tunnel.serveStream()
}
