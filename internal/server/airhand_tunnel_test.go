package server

import (
	"context"
	"crypto/tls"
	"encoding/binary"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"github.com/lxzan/gws"
	"github.com/quic-go/quic-go"
)

func TestAirhandTransportSelection(t *testing.T) {
	if got := selectAirhandTransport("auto", true, true); got != "quic" {
		t.Fatalf("expected quic, got %q", got)
	}
	if got := selectAirhandTransport("auto", false, true); got != "ws" {
		t.Fatalf("expected ws, got %q", got)
	}
	if got := selectAirhandTransport("ws", true, true); got != "ws" {
		t.Fatalf("expected ws when preferred, got %q", got)
	}
	if got := selectAirhandTransport("quic", false, true); got != "ws" {
		t.Fatalf("expected ws fallback, got %q", got)
	}
	if got := selectAirhandTransport("auto", false, false); got != "" {
		t.Fatalf("expected empty, got %q", got)
	}
}

func TestAirhandQUICHandshakeAndBrowserBridge(t *testing.T) {
	srv := NewServer()
	srv.AdminToken = "test-admin"
	identity := strings.Repeat("a", 64)
	proof := strings.Repeat("b", 64)
	assignedID, _, _, err := srv.authenticateRegistrationFrom("127.0.0.1", identity, "dev-airhand", proof)
	if err != nil {
		t.Fatalf("authenticateRegistrationFrom: %v", err)
	}
	client := &ClientConn{
		ID:             assignedID,
		DeviceIdentity: identity,
		ReconnectProof: proof,
		ConnectedAt:    time.Now(),
	}
	srv.mu.Lock()
	srv.clients[client.ID] = client
	srv.mu.Unlock()

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	certDir := t.TempDir()
	go func() {
		_ = srv.ServeAirhandQUIC(ctx, "127.0.0.1:0", certDir)
	}()

	var quicAddr string
	for range 50 {
		st := srv.AirhandQUICStatus()
		if st.Running && st.Address != "" {
			quicAddr = st.Address
			break
		}
		time.Sleep(20 * time.Millisecond)
	}
	if quicAddr == "" {
		t.Fatal("Airhand QUIC server did not start")
	}

	qConn, err := quic.DialAddr(ctx, quicAddr, &tls.Config{
		InsecureSkipVerify: true,
		NextProtos:         []string{AirhandALPN},
	}, &quic.Config{EnableDatagrams: true})
	if err != nil {
		t.Fatalf("quic.DialAddr: %v", err)
	}
	defer qConn.CloseWithError(0, "done")

	sig, err := qConn.OpenStreamSync(ctx)
	if err != nil {
		t.Fatalf("OpenStreamSync: %v", err)
	}
	authPayload, _ := json.Marshal(map[string]any{
		"type":           "auth",
		"deviceId":       client.ID,
		"deviceIdentity": identity,
		"reconnectProof": proof,
		"codecs":         []string{"h264"},
		"audio":          true,
	})
	if err := airhandWriteLenPrefixed(sig, authPayload); err != nil {
		t.Fatalf("write auth: %v", err)
	}
	ackRaw, err := airhandReadLenPrefixed(sig, airhandMaxSignalBytes)
	if err != nil {
		t.Fatalf("read auth ack: %v", err)
	}
	var ack map[string]any
	if err := json.Unmarshal(ackRaw, &ack); err != nil || ack["type"] != "auth_ok" {
		t.Fatalf("unexpected auth ack: %s", string(ackRaw))
	}

	// Wait for server registration
	for range 50 {
		if srv.clientAirhandAvailable(client) {
			break
		}
		time.Sleep(20 * time.Millisecond)
	}
	if !srv.clientAirhandAvailable(client) || srv.clientAirhandTransport(client.ID) != "quic" {
		t.Fatalf("expected quic transport available, got avail=%v transport=%q",
			srv.clientAirhandAvailable(client), srv.clientAirhandTransport(client.ID))
	}

	// Mock host responder for session open
	go func() {
		raw, err := airhandReadLenPrefixed(sig, airhandMaxSignalBytes)
		if err != nil {
			return
		}
		var openMsg struct {
			Type      string `json:"type"`
			SessionID uint64 `json:"sessionId"`
		}
		if json.Unmarshal(raw, &openMsg) != nil || openMsg.Type != "open" {
			return
		}
		uni, err := qConn.OpenUniStreamSync(ctx)
		if err != nil {
			return
		}
		var hdr [airhandHeaderLen]byte
		binary.LittleEndian.PutUint64(hdr[:8], openMsg.SessionID)
		hdr[8] = airhandLaneControl
		_, _ = uni.Write(hdr[:])
		_ = airhandWriteLenPrefixed(uni, []byte(`{"type":"hello","codec":"h264"}`))
	}()

	ts := httptest.NewServer(http.HandlerFunc(srv.HandleAirhandDesktopWS))
	defer ts.Close()

	wsURL := "ws" + strings.TrimPrefix(ts.URL, "http") + "/airhand-desktop/" + client.ID + "/ws?token=test-admin"
	gotTransport := make(chan string, 1)
	gotHello := make(chan string, 1)
	cli, _, err := gws.NewClient(&testAirhandBrowserClient{
		onText: func(s string) {
			if strings.Contains(s, `"type":"transport"`) {
				select {
				case gotTransport <- s:
				default:
				}
			} else if strings.Contains(s, `"type":"hello"`) {
				select {
				case gotHello <- s:
				default:
				}
			}
		},
	}, &gws.ClientOption{
		Addr: wsURL,
	})
	if err != nil {
		t.Fatalf("gws.NewClient: %v", err)
	}
	go cli.ReadLoop()
	defer cli.WriteClose(1000, nil)

	select {
	case msg := <-gotTransport:
		if !strings.Contains(msg, `"mode":"quic"`) {
			t.Fatalf("expected quic mode, got %s", msg)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("timed out waiting for transport message")
	}

	select {
	case msg := <-gotHello:
		if !strings.Contains(msg, `"codec":"h264"`) {
			t.Fatalf("expected h264 hello, got %s", msg)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("timed out waiting for hello message")
	}
}

type testAirhandBrowserClient struct {
	gws.BuiltinEventHandler
	onText func(string)
}

func (c *testAirhandBrowserClient) OnMessage(_ *gws.Conn, msg *gws.Message) {
	defer msg.Close()
	if msg.Opcode == gws.OpcodeText && c.onText != nil {
		c.onText(string(msg.Bytes()))
	}
}
