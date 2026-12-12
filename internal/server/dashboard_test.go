package server

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"testing/synctest"
	"time"

	"rdev/internal/geoip"
	"rdev/internal/protocol"
)

func putRegion(t *testing.T, s *Server, payload string, want int) {
	t.Helper()
	w := httptest.NewRecorder()
	s.HandleClientRegionAPI(w, httptest.NewRequest("PUT", "/api/clients/region", strings.NewReader(payload)))
	if w.Code != want {
		t.Fatalf("PUT status %d, want %d: %s", w.Code, want, w.Body.String())
	}
}

func TestRegionFailureAndRecovery(t *testing.T) {
	s := NewServer()
	s.DataDir = t.TempDir()
	c := &ClientConn{ID: "box", Geo: &geoip.Info{CountryCode: "JP", City: "Tokyo", CityZh: "东京"}}
	s.clients[c.ID] = c
	path := s.regionStorePath()
	const note = `{"deviceId":"box","label":"lab"}`
	const manual = `{"deviceId":"box","countryCode":"DE","label":"lab"}`
	const corrupt = `{"overrides":[`
	if err := os.WriteFile(path, []byte(corrupt), 0600); err != nil {
		t.Fatal(err)
	}
	putRegion(t, s, note, 500)
	if b, err := os.ReadFile(path); err != nil || string(b) != corrupt {
		t.Fatalf("corrupt file overwritten: %q %v", b, err)
	}
	if err := os.WriteFile(path, []byte(`{"overrides":[]}`), 0600); err != nil {
		t.Fatal(err)
	}
	putRegion(t, s, manual, 200)
	if r := s.resolveClientRegion(c); r.CountryCode != "DE" || r.City != "" || r.CityZh != "" {
		t.Fatalf("old city retained: %+v", r)
	}
	putRegion(t, s, note, 200)
	if r := s.resolveClientRegion(c); r.Source != "geoip" || r.CountryCode != "JP" || r.City != "Tokyo" || r.Label != "lab" {
		t.Fatalf("note pinned country: %+v", r)
	}
	changes, cancel := s.subscribeDeviceEvents()
	defer cancel()
	<-changes
	// Make rename fail even when the test process has elevated privileges.
	saved := filepath.Join(s.DataDir, "saved")
	if err := os.Rename(path, saved); err != nil {
		t.Fatal(err)
	}
	if err := os.Mkdir(path, 0700); err != nil {
		t.Fatal(err)
	}
	putRegion(t, s, manual, 500)
	putRegion(t, s, `{"deviceId":"box","clear":true}`, 500)
	if r := s.resolveClientRegion(c); r.Source != "geoip" || r.Label != "lab" || len(changes) != 0 {
		t.Fatalf("failed edit published: %+v", r)
	}
	if err := os.Remove(path); err != nil {
		t.Fatal(err)
	}
	if err := os.Rename(saved, path); err != nil {
		t.Fatal(err)
	}
	committed, err := s.saveRegionOverride(deviceRegionOverride{Key: "id:box", CountryCode: "DE"}, "", false, func(string) error { return errors.New("sync failed") })
	restarted := NewServer()
	restarted.DataDir = s.DataDir
	if !committed || err == nil || s.resolveClientRegion(c).CountryCode != "DE" || restarted.resolveClientRegion(c).CountryCode != "DE" {
		t.Fatalf("rename and memory diverged after directory sync error: committed=%v err=%v", committed, err)
	}
}

func TestRegionConcurrentWrites(t *testing.T) {
	s := NewServer()
	s.DataDir = t.TempDir()
	var wg sync.WaitGroup
	for _, id := range []string{"one", "two", "three", "four"} {
		wg.Go(func() {
			_, err := s.saveRegionOverride(deviceRegionOverride{Key: "id:" + id, CountryCode: "JP"}, "", false, syncScheduleDirectory)
			if err != nil {
				t.Error(err)
			}
			_ = s.resolveClientRegion(&ClientConn{ID: id})
		})
	}
	wg.Wait()
	loaded, err := readRegionOverrides(s.regionStorePath())
	if err != nil || len(loaded) != 4 {
		t.Fatalf("lost overrides: %v %v", loaded, err)
	}
}

type stalledDashboardWriter struct {
	*httptest.ResponseRecorder
	entered, resume chan struct{}
}

func (w *stalledDashboardWriter) Write(b []byte) (int, error) {
	close(w.entered)
	<-w.resume
	return w.ResponseRecorder.Write(b)
}

func TestDeviceListReleasesRegistryBeforeWrite(t *testing.T) {
	s := dashboardFixture(t, 1)
	for _, h := range []http.HandlerFunc{s.HandleAPI, s.HandleTerminalAPI} {
		w := &stalledDashboardWriter{httptest.NewRecorder(), make(chan struct{}), make(chan struct{})}
		done := make(chan struct{})
		go func() { defer close(done); h(w, httptest.NewRequest("GET", "/", nil)) }()
		<-w.entered
		unlocked := s.mu.TryLock()
		if unlocked {
			s.mu.Unlock()
		}
		close(w.resume)
		<-done
		if !unlocked {
			t.Fatal("HTTP write held registry lock")
		}
	}
}

func TestTelemetryLeaseTransitions(t *testing.T) {
	synctest.Test(t, func(t *testing.T) {
		tr := &recordTransport{}
		c := &ClientConn{ID: "box", Transport: tr}
		s := NewServer()
		renew := func() { s.touchDashboardTelemetry([]*ClientConn{c}) }
		renew()
		synctest.Wait()
		time.Sleep(5 * time.Second)
		renew()
		sub := &c.telemetryState().subscription
		time.Sleep(2 * time.Second)
		// Simulate a callback already waiting for the lock during renewal.
		sub.mu.Lock()
		sub.reconcileLocked(c, time.Now())
		sub.mu.Unlock()
		_, leave1 := s.subscribeDeviceTelemetry(c)
		synctest.Wait()
		_, leave2 := s.subscribeDeviceTelemetry(c)
		leave1()
		leave1()
		leave2()
		time.Sleep(2 * time.Second)
		_, leave3 := s.subscribeDeviceTelemetry(c)
		time.Sleep(3 * time.Second)
		renew()
		leave3()
		time.Sleep(4 * time.Second)
		synctest.Wait()
		time.Sleep(3 * time.Second)
		synctest.Wait()
		tr.mu.Lock()
		defer tr.mu.Unlock()
		want := []telemetryMode{telemetrySummary, telemetryDetail, telemetrySummary, telemetryIdle}
		if len(tr.json) != len(want) {
			t.Fatalf("unexpected transitions: %s", tr.json)
		}
		for i, b := range tr.json {
			var m protocol.Message
			if err := json.Unmarshal(b, &m); err != nil {
				t.Fatal(err)
			}
			if m.Type != protocol.MsgMetricsSubscribe || m.MetricsDetail != (want[i] == telemetryDetail) || (m.MetricsIntervalMs == 0) != (want[i] == telemetryIdle) {
				t.Fatalf("transition %d: %s", i, b)
			}
		}
	})
}

func TestDashboardBatchChangesAndSnapshotBudget(t *testing.T) {
	s := dashboardFixture(t, 1000)
	stream := make(dashboardStream)
	w := httptest.NewRecorder()
	s.HandleAPI(w, httptest.NewRequest("GET", "/api/clients", nil))
	data, err := stream.batch(s)
	if err != nil || (len(data)+24)*100 > w.Body.Len()*40 {
		t.Fatalf("batch=%d, snapshot=%d, err=%v", len(data), w.Body.Len(), err)
	}
	data, err = stream.batch(s)
	if err != nil || string(data) != "[]" {
		t.Fatalf("unchanged batch %d bytes, err=%v", len(data), err)
	}
	c := s.clients["device-00042"]
	c.mu.Lock()
	c.Sessions = map[string]*ProxySession{"session": {}}
	c.mu.Unlock()
	s.handleHostMetrics(c, &protocol.Message{HostMetrics: &protocol.HostMetrics{TS: 123, CPU: 77}})
	data, err = stream.batch(s)
	var changes []dashboardUpdate
	if err != nil || json.Unmarshal(data, &changes) != nil || len(changes) != 1 || changes[0].Sessions != 1 || changes[0].Metrics.CPU != 77 || changes[0].ID != c.ID {
		t.Fatalf("wrong delta: %s %v", data, err)
	}
}

func TestDashboardLiveStream(t *testing.T) {
	s := dashboardFixture(t, 1)
	c := s.clients["device-00000"]
	c.Password = "never-share"
	server := httptest.NewServer(http.HandlerFunc(s.HandleDeviceEvents))
	defer server.Close()
	ctx, cancel := context.WithTimeout(t.Context(), 6*time.Second)
	defer cancel()
	req, _ := http.NewRequestWithContext(ctx, "GET", server.URL+"?live=1", nil)
	response, err := http.DefaultClient.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	defer response.Body.Close()
	reader := bufio.NewReader(response.Body)
	for _, prefix := range []string{"event: devices", "data: {}", "\n", "event: metrics", "data: ["} {
		line, err := reader.ReadString('\n')
		if err != nil || !strings.HasPrefix(line, prefix) || strings.Contains(line, "never-share") {
			t.Fatalf("unexpected event line %q %v", line, err)
		}
	}
	cancel()
}

func TestAgentMaintenanceShutdown(t *testing.T) {
	s := NewServer()
	started := make(chan struct{})
	s.agentMaintenance.hourly(true, func() { close(started) })
	<-started
	s.StopAgentMaintenance()
	s.StopAgentMaintenance()
	s.agentMaintenance.hourly(true, func() { t.Error("restarted after shutdown") })
	s.StopAgentMaintenance()
}

type stalledMetricsTransport struct {
	recordTransport
	entered, resume chan struct{}
	once            sync.Once
}

func (tr *stalledMetricsTransport) WriteJSON(data []byte) error {
	tr.once.Do(func() { close(tr.entered); <-tr.resume })
	return tr.recordTransport.WriteJSON(data)
}

func TestDashboardSlowDeviceDoesNotStallRenewal(t *testing.T) {
	synctest.Test(t, func(t *testing.T) {
		s := dashboardFixture(t, 2)
		tr := &stalledMetricsTransport{entered: make(chan struct{}), resume: make(chan struct{})}
		c := s.clients["device-00001"]
		c.Transport = tr
		stream := make(dashboardStream)
		if _, err := stream.batch(s); err != nil {
			t.Fatal(err)
		}
		<-tr.entered
		for range 4 {
			time.Sleep(2 * time.Second)
			if _, err := stream.batch(s); err != nil {
				t.Fatal(err)
			}
		}
		_, leave := s.subscribeDeviceTelemetry(c)
		close(tr.resume)
		synctest.Wait()
		leave()
		time.Sleep(7 * time.Second)
		synctest.Wait()
		tr.mu.Lock()
		defer tr.mu.Unlock()
		if len(tr.json) != 4 {
			t.Fatalf("want summary, detail, summary, idle, got %s", tr.json)
		}
	})
}

func TestTelemetryHistoryCompatibility(t *testing.T) {
	s := NewServer()
	c := &ClientConn{}
	battery := 65.0
	m := protocol.HostMetrics{TS: 1, CPU: 55, CPUPerCore: []uint8{1, 2}, CPUBreakdown: []float64{1},
		LoadAvg: [3]float64{1, 2, 3}, HasLoadAvg: true, MemTotal: 123, MemUsed: 34, MemBuffCache: 5,
		DiskReadBps: 42, NetRxBps: 54, Temperatures: map[string]float64{"cpu": 64}, BatteryPct: &battery,
		GPUs: []protocol.HostGPUMetric{{ID: "a", UsagePct: 32}}}
	s.handleHostMetrics(c, &protocol.Message{HostMetrics: &m})
	state := c.telemetryState()
	if state.history.items[0] != state.liveHistory.items[0] {
		t.Fatal("history and live points not shared")
	}
	want := m
	want.CPUBreakdown = nil
	want.CPUPerCore = nil
	compare, _ := json.Marshal(want)
	got, _ := json.Marshal(state.liveHistory.items[0])
	if string(got) != string(compare) || len(state.latest.CPUPerCore) != 2 {
		t.Fatalf("history changed: %s vs %s", got, compare)
	}
}
