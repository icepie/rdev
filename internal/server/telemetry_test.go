package server

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"rdev/internal/protocol"
)

func TestMetricsRingBufferWrap(t *testing.T) {
	ring := newMetricsRing(3)
	for i := int64(1); i <= 5; i++ {
		ring.push(protocol.HostMetrics{TS: i * 1000, CPU: float64(i * 10)})
	}
	snap := ring.snapshot()
	if len(snap) != 3 {
		t.Fatalf("len(snap) = %d, want 3", len(snap))
	}
	if snap[0].TS != 3000 || snap[1].TS != 4000 || snap[2].TS != 5000 {
		t.Fatalf("unexpected ring order: %+v", snap)
	}
}

func TestDeviceTelemetrySnapshotAndAPI(t *testing.T) {
	srv := NewServer()
	client := &ClientConn{
		ID:          "dev-mon-1",
		DisplayName: "Prod Box",
		OS:          "linux",
		Version:     "v0.2.158",
		ConnectedAt: time.Now(),
		Sessions:    make(map[string]*ProxySession),
		Forwards:    make(map[string]*ProxyForward),
	}
	srv.mu.Lock()
	srv.clients[client.ID] = client
	srv.mu.Unlock()

	srv.handleHostProfile(client, &protocol.Message{
		Type: protocol.MsgHostProfile,
		HostProfile: &protocol.HostProfile{
			Hostname:     "prod-01",
			ClientFlavor: "go",
			OS:           "linux",
			OSName:       "Ubuntu 24.04.1 LTS",
			Kernel:       "6.8.0",
			Arch:         "amd64",
			CPUModel:     "AMD EPYC 7763",
			CPUCores:     8,
			CPUThreads:   16,
			MemoryTotal:  32 * 1024 * 1024 * 1024,
		},
	})
	srv.handleHostMetrics(client, &protocol.Message{
		Type: protocol.MsgHostMetrics,
		HostMetrics: &protocol.HostMetrics{
			TS:        1_700_000_000_000,
			UptimeSec: 3600,
			CPU:       42.5,
			MemTotal:  32 * 1024 * 1024 * 1024,
			MemUsed:   16 * 1024 * 1024 * 1024,
			MemPct:    50.0,
			DiskTotal: 100 * 1024 * 1024 * 1024,
			DiskUsed:  60 * 1024 * 1024 * 1024,
			DiskPct:   60.0,
			NetRxBps:  102400,
			NetTxBps:  51200,
		},
	})

	// 1. /api/clients includes compact metrics summary
	rec := httptest.NewRecorder()
	srv.HandleAPI(rec, httptest.NewRequest(http.MethodGet, "/api/clients", nil))
	if rec.Code != http.StatusOK {
		t.Fatalf("/api/clients status = %d", rec.Code)
	}
	var list []struct {
		ID      string                   `json:"id"`
		Metrics *protocol.MetricsSummary `json:"metrics"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &list); err != nil {
		t.Fatalf("decode /api/clients: %v", err)
	}
	if len(list) != 1 || list[0].Metrics == nil || list[0].Metrics.CPU != 42.5 || list[0].Metrics.OSName != "Ubuntu 24.04.1 LTS" {
		t.Fatalf("unexpected /api/clients summary: %+v", list)
	}

	// 2. /api/telemetry?device=dev-mon-1 returns profile + latest + history
	rec2 := httptest.NewRecorder()
	srv.HandleDeviceTelemetry(rec2, httptest.NewRequest(http.MethodGet, "/api/telemetry?device=dev-mon-1", nil))
	if rec2.Code != http.StatusOK {
		t.Fatalf("/api/telemetry status = %d", rec2.Code)
	}
	var snap struct {
		Online  bool                   `json:"online"`
		Profile *protocol.HostProfile  `json:"profile"`
		Latest  *protocol.HostMetrics  `json:"latest"`
		History []protocol.HostMetrics `json:"history"`
	}
	if err := json.Unmarshal(rec2.Body.Bytes(), &snap); err != nil {
		t.Fatalf("decode /api/telemetry: %v", err)
	}
	if !snap.Online || snap.Profile == nil || snap.Profile.CPUModel != "AMD EPYC 7763" || snap.Latest == nil || len(snap.History) != 1 {
		t.Fatalf("unexpected /api/telemetry payload: %+v", snap)
	}

	// 3. /metrics exports Prometheus device gauges
	rec3 := httptest.NewRecorder()
	srv.HandleMetrics(rec3, httptest.NewRequest(http.MethodGet, "/metrics", nil))
	body := rec3.Body.String()
	if !strings.Contains(body, `rdev_device_cpu_percent{device="dev-mon-1"} 42.50`) {
		t.Fatalf("missing device cpu gauge in /metrics:\n%s", body)
	}
	if !strings.Contains(body, `rdev_device_memory_percent{device="dev-mon-1"} 50.00`) {
		t.Fatalf("missing device memory gauge in /metrics:\n%s", body)
	}
}
