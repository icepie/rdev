package transport

import (
	"context"
	"crypto/sha256"
	"crypto/tls"
	"encoding/hex"
	"encoding/json"
	"errors"
	"net"
	"net/url"
	"os"
	"strconv"
	"sync"
	"time"

	"github.com/quic-go/quic-go"
)

const NativeQUICALPN = "rdev-nx-v1"

type NativeQUICAuth struct {
	IO       bool   `json:"io,omitempty"`
	DeviceID string `json:"deviceId"`
	Identity string `json:"deviceIdentity"`
	Proof    string `json:"reconnectProof"`
}

type NativeQUIC struct {
	conn    *quic.Conn
	stream  *quic.Stream
	writeMu sync.Mutex
}

// The control WebSocket supplies the fingerprint of the RDev UDP listener.
// Never send the reconnect proof until the peer certificate matches it.
func DialNativeQUIC(server, fingerprint string, auth NativeQUICAuth) (*NativeQUIC, error) {
	u, err := url.Parse(server)
	if err != nil || u.Hostname() == "" {
		return nil, errors.New("invalid NX server URL")
	}
	secure := u.Scheme == "wss" || u.Scheme == "https"
	local := u.Hostname() == "localhost" || net.ParseIP(u.Hostname()).IsLoopback()
	if !secure && !local {
		return nil, errors.New("NX QUIC requires a secure control connection")
	}
	host := os.Getenv("RDEV_NX_QUIC_HOST")
	if host == "" {
		host = u.Hostname()
	}
	port := os.Getenv("RDEV_NX_QUIC_PORT")
	if port == "" {
		port = "4433"
	}
	if n, err := strconv.ParseUint(port, 10, 16); err != nil || n == 0 {
		return nil, errors.New("invalid NX QUIC port")
	}
	if len(fingerprint) != 64 {
		return nil, errors.New("no NX QUIC fingerprint")
	}
	tlsConfig := &tls.Config{
		NextProtos:         []string{NativeQUICALPN},
		MinVersion:         tls.VersionTLS13,
		InsecureSkipVerify: true, // Verified against the control channel pin below.
		VerifyConnection: func(state tls.ConnectionState) error {
			if len(state.PeerCertificates) != 0 {
				sum := sha256.Sum256(state.PeerCertificates[0].Raw)
				if hex.EncodeToString(sum[:]) == fingerprint {
					return nil
				}
			}
			return errors.New("NX QUIC certificate mismatch")
		},
	}
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	conn, err := quic.DialAddr(ctx, net.JoinHostPort(host, port), tlsConfig, &quic.Config{
		KeepAlivePeriod: 15 * time.Second, MaxIdleTimeout: 60 * time.Second,
	})
	if err != nil {
		return nil, err
	}
	stream, err := conn.OpenStreamSync(ctx)
	if err == nil {
		_ = stream.SetDeadline(time.Now().Add(3 * time.Second))
		payload, _ := json.Marshal(auth)
		err = WriteFrame(stream, KindJSON, payload)
	}
	if err == nil {
		var ack Frame
		ack, err = ReadFrameLimit(stream, 4096)
		if err == nil && (ack.Kind != KindJSON || string(ack.Payload) != `{"ok":true}`) {
			err = errors.New("NX QUIC authorization rejected")
		}
	}
	if err != nil {
		conn.CloseWithError(0, "handshake failed")
		return nil, err
	}
	_ = stream.SetDeadline(time.Time{})
	return &NativeQUIC{conn: conn, stream: stream}, nil
}

func (q *NativeQUIC) AcceptStream() (*quic.Stream, error) {
	return q.conn.AcceptStream(q.conn.Context())
}

func (q *NativeQUIC) ReadControl() (Frame, error) {
	return ReadFrame(q.stream)
}

func (q *NativeQUIC) OpenStream() (*quic.Stream, error) {
	return q.conn.OpenStream()
}

func (q *NativeQUIC) Close() {
	q.conn.CloseWithError(0, "tunnel closed")
}

func (q *NativeQUIC) write(kind byte, data []byte) error {
	q.writeMu.Lock()
	defer q.writeMu.Unlock()
	_ = q.stream.SetWriteDeadline(time.Now().Add(15 * time.Second))
	return WriteFrame(q.stream, kind, data)
}

func (q *NativeQUIC) Write(data []byte) error {
	return q.write(KindBinary, data)
}

func (q *NativeQUIC) Read() ([]byte, error) {
	for {
		frame, err := ReadFrame(q.stream)
		if err != nil {
			return nil, err
		}
		switch frame.Kind {
		case KindBinary:
			return frame.Payload, nil
		case KindPing:
			if err := q.write(KindPong, frame.Payload); err != nil {
				return nil, err
			}
		case KindClose:
			return nil, errors.New("NX QUIC closed")
		}
	}
}
