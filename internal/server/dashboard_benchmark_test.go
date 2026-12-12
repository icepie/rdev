package server

import (
	"fmt"
	"net/http/httptest"
	"testing"
	"time"

	"rdev/internal/protocol"
)

// Exercise the same device mix for snapshots and the all-devices-changing case.
func dashboardFixture(tb testing.TB, n int) *Server {
	s := NewServer()
	tb.Cleanup(func() {
		for _, c := range s.clients {
			sub := &c.telemetryState().subscription
			sub.mu.Lock()
			if sub.timer != nil {
				sub.timer.Stop()
			}
			sub.mu.Unlock()
		}
	})
	for i := range n {
		id := fmt.Sprintf("device-%05d", i)
		c := &ClientConn{
			ID: id, RequestedID: id, DisplayName: fmt.Sprintf("Office workstation %d", i),
			ConnectedAt: time.Unix(1700000000, 0).UTC(), Version: "v0.2.168", OS: "linux",
			FileOperations: []string{"rename", "delete"}, CanSelfUpdate: true,
			Desktop:   &protocol.DesktopCapabilities{Supported: true, Input: true},
			Transport: &recordTransport{},
		}
		s.clients[id] = c
		s.handleHostProfile(c, &protocol.Message{HostProfile: &protocol.HostProfile{OSName: "Ubuntu 24.04", OSID: "ubuntu", ClientFlavor: "go", Arch: "amd64"}})
		s.handleHostMetrics(c, &protocol.Message{HostMetrics: &protocol.HostMetrics{
			TS: 1700000000000, UptimeSec: 12345, CPU: float64(i % 100), MemPct: 44.5, DiskPct: 53.5, NetRxBps: 12400, NetTxBps: 3200,
		}})
	}
	return s
}

func BenchmarkDashboardSnapshot(b *testing.B) {
	for _, n := range []int{100, 1000, 5000} {
		b.Run(fmt.Sprint(n), func(b *testing.B) {
			s := dashboardFixture(b, n)
			r := httptest.NewRequest("GET", "/api/clients", nil)
			b.ReportAllocs()
			for b.Loop() {
				w := httptest.NewRecorder()
				s.HandleAPI(w, r)
				b.ReportMetric(float64(w.Body.Len()), "bytes/snapshot")
			}
		})
	}
}

func BenchmarkTelemetryState(b *testing.B) {
	b.ReportAllocs()
	for b.Loop() {
		c := &ClientConn{}
		c.telemetryState()
	}
}

// Reset the stream cursor to simulate an update from every device.
// Serialization, session counters and renewal are included, sample ingestion is not.
func BenchmarkDashboardBatch(b *testing.B) {
	for _, n := range []int{100, 1000, 5000} {
		b.Run(fmt.Sprint(n), func(b *testing.B) {
			s := dashboardFixture(b, n)
			stream := make(dashboardStream)
			b.ReportAllocs()
			for b.Loop() {
				clear(stream)
				data, err := stream.batch(s)
				if err != nil {
					b.Fatal(err)
				}
				b.ReportMetric(float64(len(data)), "bytes/batch")
			}
		})
	}
}

// Heartbeats still scan clients and renew leases when no sample has changed.
func BenchmarkDashboardIdle(b *testing.B) {
	for _, n := range []int{100, 1000, 5000} {
		b.Run(fmt.Sprint(n), func(b *testing.B) {
			s := dashboardFixture(b, n)
			stream := make(dashboardStream)
			if _, err := stream.batch(s); err != nil {
				b.Fatal(err)
			}
			b.ReportAllocs()
			for b.Loop() {
				data, err := stream.batch(s)
				if err != nil {
					b.Fatal(err)
				}
				b.ReportMetric(float64(len(data)), "bytes/batch")
			}
		})
	}
}
