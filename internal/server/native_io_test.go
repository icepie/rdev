package server

import (
	"context"
	"net"
	"strings"
	"testing"

	"rdev/internal/protocol"
	"rdev/internal/transport"
)

func TestNativeIOTelemetryQUIC(t *testing.T) {
	s := NewServer()
	identity, proof := strings.Repeat("a", 64), strings.Repeat("b", 64)
	id, _, _, err := s.authenticateRegistration(identity, "nx-telemetry-test", proof)
	if err != nil {
		t.Fatal(err)
	}
	client := &ClientConn{
		ID: id, DeviceIdentity: identity, ReconnectProof: proof,
		supportsNativeIO: true, supportsNativeTelemetry: true,
	}
	s.mu.Lock()
	s.clients[client.ID] = client
	s.mu.Unlock()
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	go func() { _ = s.ServeAirhandQUIC(ctx, "127.0.0.1:0", t.TempDir()) }()
	waitFor(t, "QUIC listener", func() bool { return s.AirhandQUICStatus().Running })
	_, port, err := net.SplitHostPort(s.AirhandQUICStatus().Address)
	if err != nil {
		t.Fatal(err)
	}
	t.Setenv("RDEV_NX_QUIC_HOST", "127.0.0.1")
	t.Setenv("RDEV_NX_QUIC_PORT", port)
	q, err := transport.DialNativeQUIC("wss://nx.example.invalid", s.nativeQUICFingerprint(client), transport.NativeQUICAuth{
		IO: true, DeviceID: client.ID, Identity: identity, Proof: proof,
	})
	if err != nil {
		t.Fatal(err)
	}
	defer q.Close()
	waitFor(t, "native IO link", func() bool { return client.nativeIO.Load() != nil })

	profile := &protocol.Message{Type: protocol.MsgHostProfile, HostProfile: &protocol.HostProfile{
		CPUModel: "NX QUIC test CPU", MemoryTotal: 123456,
	}}
	stream, err := q.OpenStream()
	if err != nil {
		t.Fatal(err)
	}
	encoded, _ := protocol.Encode(profile)
	if err := transport.WriteFrame(stream, transport.KindJSON, encoded); err != nil {
		t.Fatal(err)
	}
	if err := stream.Close(); err != nil {
		t.Fatal(err)
	}
	waitFor(t, "host profile over QUIC", func() bool {
		state := client.telemetryState()
		state.mu.Lock()
		defer state.mu.Unlock()
		return state.profile != nil && state.profile.CPUModel == "NX QUIC test CPU"
	})

	if err := client.Send(&protocol.Message{Type: protocol.MsgMetricsSubscribe, MetricsDetail: true, MetricsIntervalMs: 2000}); err != nil {
		t.Fatal(err)
	}
	frame, err := q.ReadControl()
	if err != nil || frame.Kind != transport.KindJSON {
		t.Fatalf("telemetry command frame: %v %v", frame.Kind, err)
	}
	msg, err := protocol.Decode(frame.Payload)
	if err != nil || msg.Type != protocol.MsgMetricsSubscribe || !msg.MetricsDetail || msg.MetricsIntervalMs != 2000 {
		t.Fatalf("telemetry command: %+v %v", msg, err)
	}
}
