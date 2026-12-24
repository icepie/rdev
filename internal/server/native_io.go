package server

import (
	"io"
	"net"
	"sync"
	"time"

	"github.com/quic-go/quic-go"
	"rdev/internal/protocol"
	"rdev/internal/transport"
)

// The control connection owns this link. Desktop leases can replace the
// desktop tunnel without interrupting a shell or a resumable transfer.
type nativeIO struct {
	server  *Server
	client  *ClientConn
	conn    *quic.Conn
	control *transport.NXStream
	mu      sync.Mutex
	streams map[string]*transport.NXStream
}

func (c *ClientConn) nativeIOTransport() string {
	if c.nativeIO.Load() != nil {
		return "quic"
	}
	if c.supportsNativeIO {
		return "ws"
	}
	return ""
}

func (s *Server) serveNativeIO(client *ClientConn, proof string, conn *quic.Conn, control *quic.Stream) {
	if !client.supportsNativeIO || !s.validateReconnectProof(client.DeviceIdentity, proof) {
		return
	}
	link := &nativeIO{server: s, client: client, conn: conn, control: &transport.NXStream{Stream: control}, streams: make(map[string]*transport.NXStream)}
	if transport.WriteFrame(control, transport.KindJSON, []byte(`{"ok":true}`)) != nil {
		return
	}
	_ = control.SetDeadline(time.Time{})
	s.mu.RLock()
	if s.clients[client.ID] != client {
		s.mu.RUnlock()
		return
	}
	previous := client.nativeIO.Swap(link)
	s.mu.RUnlock()
	if previous != nil {
		previous.conn.CloseWithError(0, "replaced")
	}
	defer client.nativeIO.CompareAndSwap(link, nil)

	// The authenticated stream stays open for the lifetime of the link. The
	// client also opens short streams for host telemetry samples.
	go func() {
		var b [1]byte
		_, _ = io.ReadFull(control, b[:])
		conn.CloseWithError(0, "control stream closed")
	}()
	for {
		stream, err := conn.AcceptStream(conn.Context())
		if err != nil {
			return
		}
		go link.receiveTelemetry(stream)
	}
}

func (link *nativeIO) receiveTelemetry(stream *quic.Stream) {
	defer stream.Close()
	defer stream.CancelRead(0)
	if !link.client.supportsNativeTelemetry {
		return
	}
	_ = stream.SetReadDeadline(time.Now().Add(10 * time.Second))
	frame, err := transport.ReadFrame(stream)
	if err != nil || frame.Kind != transport.KindJSON {
		return
	}
	msg, err := protocol.Decode(frame.Payload)
	if err != nil || !transport.NXTelemetrySample(msg.Type) || link.client.nativeIO.Load() != link || link.server.clientByID(link.client.ID) != link.client {
		return
	}
	link.server.handleClientMessage(link.client, msg)
}

func (link *nativeIO) send(msg *protocol.Message, data []byte) (bool, error) {
	if link.client.supportsNativeTelemetry && transport.NXTelemetryCommand(msg.Type) {
		if err := link.control.WriteFrame(transport.KindJSON, data); err != nil {
			link.conn.CloseWithError(0, "telemetry command interrupted")
			return false, nil
		}
		return true, nil
	}
	route := transport.NXRequest(msg)
	if route.Key == "" {
		key := transport.NXRequestKey(msg)
		if key == "" {
			return false, nil
		}
		link.mu.Lock()
		st := link.streams[key]
		link.mu.Unlock()
		if st == nil {
			return false, nil
		}
		if !st.Route.Request(msg) {
			return true, net.ErrClosed
		}
		err := st.WriteFrame(transport.KindJSON, data)
		if err != nil || msg.Type == protocol.MsgClose || msg.Type == protocol.MsgFileTransferCancel {
			link.finish(st, err != nil)
		}
		return true, err
	}
	link.mu.Lock()
	if link.streams[route.Key] != nil {
		link.mu.Unlock()
		return true, net.ErrClosed
	}
	stream, err := link.conn.OpenStream()
	if err != nil {
		link.mu.Unlock()
		// No request bytes were sent. A full stream window can safely use WS.
		return false, nil
	}
	st := &transport.NXStream{Stream: stream, Route: route}
	link.streams[route.Key] = st
	link.mu.Unlock()
	if err := st.WriteFrame(transport.KindJSON, data); err != nil {
		link.finish(st, true)
		return true, err
	}
	go link.read(st)
	return true, nil
}

func (link *nativeIO) sendBinary(typ byte, id string, data []byte) (bool, error) {
	key := transport.NXBinaryKey(typ, id)
	if key == "" {
		return false, nil
	}
	link.mu.Lock()
	st := link.streams[key]
	link.mu.Unlock()
	if st == nil {
		return false, nil
	}
	if !st.Route.Binary(data, false) {
		return true, net.ErrClosed
	}
	err := st.WriteFrame(transport.KindBinary, data)
	if err != nil || typ == protocol.BinFileTransferCancel {
		link.finish(st, err != nil)
	}
	return true, err
}

func (link *nativeIO) finish(st *transport.NXStream, failed bool) {
	r := st.Route
	link.mu.Lock()
	if link.streams[r.Key] != st {
		link.mu.Unlock()
		return
	}
	delete(link.streams, r.Key)
	link.mu.Unlock()
	if !failed {
		_ = st.Close()
		st.CancelRead(0)
		return
	}
	st.Abort()
	if link.server.clientByID(link.client.ID) != link.client {
		return
	}
	msg := &protocol.Message{Error: "NX QUIC stream interrupted"}
	switch r.Start {
	case protocol.MsgNewSession:
		msg.Type, msg.SessionID = protocol.MsgClose, r.ID
	case protocol.MsgFileDownloadStart, protocol.MsgFileUploadStart:
		msg.Type, msg.TaskID = protocol.MsgFileTransferError, r.ID
	default:
		msg.Type, msg.RequestID = r.Result, r.ID
	}
	link.server.handleClientMessage(link.client, msg)
}

func (link *nativeIO) read(st *transport.NXStream) {
	defer link.finish(st, true)
	for {
		f, err := transport.ReadFrame(st)
		if err != nil || link.server.clientByID(link.client.ID) != link.client {
			return
		}
		switch f.Kind {
		case transport.KindBinary:
			if !st.Route.Binary(f.Payload, true) {
				return
			}
			link.server.handleClientBinary(link.client, f.Payload)
		case transport.KindJSON:
			msg, err := protocol.Decode(f.Payload)
			if err != nil {
				return
			}
			valid, final := st.Route.Response(msg)
			if !valid {
				return
			}
			if final {
				link.finish(st, false)
			}
			link.server.handleClientMessage(link.client, msg)
			if final {
				return
			}
		default:
			return
		}
	}
}
