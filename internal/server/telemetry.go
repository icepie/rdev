package server

import (
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"net/http"
	"strconv"
	"strings"
	"sync"
	"time"

	"rdev/internal/protocol"
)

const (
	telemetryHistoryCapacity     = 240 // ~1h at 15s cadence
	telemetryLiveHistoryCapacity = 120 // ~4m at 2s cadence
	telemetryHistoryMinSpacingMs = 10_000
	telemetryLiveIntervalMs      = 2000
	telemetryDashboardLease      = 6 * time.Second
	telemetryUnsubscribeGrace    = 3 * time.Second
	telemetryInspectTimeout      = 10 * time.Second
)

type telemetryEvent struct {
	kind    string // "profile" | "metrics"
	payload []byte
}

type metricsRing struct {
	items []protocol.HostMetrics
	cap   int
	head  int
	count int
}

func newMetricsRing(capacity int) *metricsRing {
	return &metricsRing{
		items: make([]protocol.HostMetrics, capacity),
		cap:   capacity,
	}
}

func (r *metricsRing) push(sample protocol.HostMetrics) {
	if r.cap <= 0 {
		return
	}
	if r.count < r.cap {
		r.items[(r.head+r.count)%r.cap] = sample
		r.count++
		return
	}
	r.items[r.head] = sample
	r.head = (r.head + 1) % r.cap
}

func (r *metricsRing) lastTS() int64 {
	if r.count == 0 {
		return 0
	}
	return r.items[(r.head+r.count-1)%r.cap].TS
}

func (r *metricsRing) snapshot() []protocol.HostMetrics {
	if r.count == 0 {
		return []protocol.HostMetrics{}
	}
	out := make([]protocol.HostMetrics, r.count)
	for i := range r.count {
		out[i] = r.items[(r.head+i)%r.cap]
	}
	return out
}

type deviceTelemetry struct {
	mu                sync.Mutex
	profile           *protocol.HostProfile
	latest            *protocol.HostMetrics
	history           *metricsRing
	liveHistory       *metricsRing
	watchers          map[chan telemetryEvent]struct{}
	unsubscribeTimer  *time.Timer
	liveSubscribed    bool
	summaryTimer      *time.Timer
	summarySubscribed bool
}

func newDeviceTelemetry() *deviceTelemetry {
	return &deviceTelemetry{
		history:     newMetricsRing(telemetryHistoryCapacity),
		liveHistory: newMetricsRing(telemetryLiveHistoryCapacity),
		watchers:    make(map[chan telemetryEvent]struct{}),
	}
}

func (c *ClientConn) telemetryState() *deviceTelemetry {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.Telemetry == nil {
		c.Telemetry = newDeviceTelemetry()
	}
	return c.Telemetry
}

func (c *ClientConn) telemetrySummary() *protocol.MetricsSummary {
	c.mu.Lock()
	t := c.Telemetry
	c.mu.Unlock()
	if t == nil {
		return nil
	}
	t.mu.Lock()
	defer t.mu.Unlock()
	return protocol.SummarizeMetrics(t.latest, t.profile)
}

// telemetryOSInfo returns the host's detected osName and osId from HostProfile
// even before the first live metrics sample arrives.
func (c *ClientConn) telemetryOSInfo() (string, string) {
	c.mu.Lock()
	t := c.Telemetry
	c.mu.Unlock()
	if t == nil {
		return "", ""
	}
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.profile == nil {
		return "", ""
	}
	return t.profile.OSName, t.profile.OSID
}

func (s *Server) handleHostProfile(client *ClientConn, msg *protocol.Message) {
	if client == nil || msg == nil || msg.HostProfile == nil {
		return
	}
	cp := *msg.HostProfile
	if cp.LocalIPs != nil {
		cp.LocalIPs = append([]string(nil), cp.LocalIPs...)
	}
	if cp.GPUs != nil {
		cp.GPUs = append([]protocol.HostGPUInfo(nil), cp.GPUs...)
	}
	t := client.telemetryState()
	payload, _ := json.Marshal(&cp)

	t.mu.Lock()
	t.profile = &cp
	t.broadcastLocked(telemetryEvent{kind: "profile", payload: payload})
	t.mu.Unlock()
}

func (s *Server) handleHostMetrics(client *ClientConn, msg *protocol.Message) {
	if client == nil || msg == nil || msg.HostMetrics == nil {
		return
	}
	sample := *msg.HostMetrics
	if sample.TS <= 0 {
		sample.TS = time.Now().UnixMilli()
	}
	// Compact copy for long-horizon ring buffer (drops heavy per-core/per-NIC arrays).
	compact := sample
	compact.CPUPerCore = nil
	compact.CPUBreakdown = nil
	compact.Disks = nil
	compact.NetIfaces = nil

	t := client.telemetryState()
	payload, _ := json.Marshal(&sample)

	t.mu.Lock()
	t.latest = &sample
	t.liveHistory.push(compact)
	if last := t.history.lastTS(); last == 0 || sample.TS-last >= telemetryHistoryMinSpacingMs {
		t.history.push(compact)
	}
	t.broadcastLocked(telemetryEvent{kind: "metrics", payload: payload})
	t.mu.Unlock()
}

func (t *deviceTelemetry) broadcastLocked(ev telemetryEvent) {
	for ch := range t.watchers {
		select {
		case ch <- ev:
		default:
			// Drop oldest queued sample for slow SSE subscribers.
			select {
			case <-ch:
			default:
			}
			select {
			case ch <- ev:
			default:
			}
		}
	}
}

type telemetryInspectWaiter struct {
	clientID string
	ch       chan *protocol.HostInspectResult
}

func (s *Server) handleHostInspectResult(client *ClientConn, msg *protocol.Message) {
	if client == nil || msg == nil || msg.RequestID == "" {
		return
	}
	s.telemetryInspectMu.Lock()
	waiter, ok := s.telemetryInspectWaiters[msg.RequestID]
	if ok && waiter.clientID == client.ID {
		delete(s.telemetryInspectWaiters, msg.RequestID)
	} else {
		ok = false
	}
	s.telemetryInspectMu.Unlock()
	if !ok || waiter.ch == nil {
		return
	}
	res := msg.InspectResult
	if res == nil {
		res = &protocol.HostInspectResult{Error: msg.Error}
	}
	select {
	case waiter.ch <- res:
	default:
	}
}

func (s *Server) subscribeDeviceTelemetry(client *ClientConn) (<-chan telemetryEvent, func()) {
	t := client.telemetryState()
	ch := make(chan telemetryEvent, 8)

	t.mu.Lock()
	if t.unsubscribeTimer != nil {
		t.unsubscribeTimer.Stop()
		t.unsubscribeTimer = nil
	}
	t.watchers[ch] = struct{}{}
	needEnable := !t.liveSubscribed
	if needEnable {
		t.liveSubscribed = true
	}
	t.mu.Unlock()

	if needEnable {
		_ = client.Send(&protocol.Message{
			Type:              protocol.MsgMetricsSubscribe,
			MetricsIntervalMs: telemetryLiveIntervalMs,
			MetricsDetail:     true,
		})
	}

	var once sync.Once
	return ch, func() {
		once.Do(func() {
			t.mu.Lock()
			delete(t.watchers, ch)
			if len(t.watchers) == 0 && t.liveSubscribed {
				if t.unsubscribeTimer != nil {
					t.unsubscribeTimer.Stop()
				}
				t.unsubscribeTimer = time.AfterFunc(telemetryUnsubscribeGrace, func() {
					t.mu.Lock()
					shouldDisable := len(t.watchers) == 0 && t.liveSubscribed
					keepSummary := t.summarySubscribed
					if shouldDisable {
						t.liveSubscribed = false
					}
					t.unsubscribeTimer = nil
					t.mu.Unlock()
					if shouldDisable {
						intervalMs := 0
						if keepSummary {
							intervalMs = telemetryLiveIntervalMs
						}
						_ = client.Send(&protocol.Message{
							Type:              protocol.MsgMetricsSubscribe,
							MetricsIntervalMs: intervalMs,
							MetricsDetail:     false,
						})
					}
				})
			}
			t.mu.Unlock()
		})
	}
}

// touchDashboardTelemetry keeps lightweight summary metrics (detail=false)
// streaming at 2s cadence while the homepage dashboard is actively polling,
// then automatically returns devices to idle cadence once polling stops.
func (s *Server) touchDashboardTelemetry(clients []*ClientConn) {
	for _, client := range clients {
		if client == nil {
			continue
		}
		t := client.telemetryState()
		t.mu.Lock()
		if t.summaryTimer != nil {
			t.summaryTimer.Stop()
		}
		needEnable := !t.summarySubscribed && !t.liveSubscribed
		t.summarySubscribed = true
		c := client
		t.summaryTimer = time.AfterFunc(telemetryDashboardLease, func() {
			t.mu.Lock()
			shouldDisable := t.summarySubscribed && !t.liveSubscribed
			t.summarySubscribed = false
			t.summaryTimer = nil
			t.mu.Unlock()
			if shouldDisable {
				_ = c.Send(&protocol.Message{
					Type:              protocol.MsgMetricsSubscribe,
					MetricsIntervalMs: 0,
					MetricsDetail:     false,
				})
			}
		})
		t.mu.Unlock()
		if needEnable {
			_ = client.Send(&protocol.Message{
				Type:              protocol.MsgMetricsSubscribe,
				MetricsIntervalMs: telemetryLiveIntervalMs,
				MetricsDetail:     false,
			})
		}
	}
}

// HandleDeviceTelemetry returns the latest host profile, live metrics, and
// in-memory ring-buffer history for a connected device.
func (s *Server) HandleDeviceTelemetry(w http.ResponseWriter, r *http.Request) {
	if !s.requireAuth(w, r) {
		return
	}
	if r.Method != http.MethodGet {
		w.Header().Set("Allow", http.MethodGet)
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	deviceID := strings.TrimSpace(r.URL.Query().Get("device"))
	if deviceID == "" {
		http.Error(w, "missing device parameter", http.StatusBadRequest)
		return
	}
	client, ok := s.GetClient(deviceID)
	if !ok {
		w.Header().Set("Content-Type", "application/json")
		w.WriteHeader(http.StatusNotFound)
		_ = json.NewEncoder(w).Encode(map[string]any{
			"device": deviceID,
			"online": false,
			"error":  "device offline",
		})
		return
	}

	t := client.telemetryState()
	t.mu.Lock()
	profile := t.profile
	latest := t.latest
	history := t.history.snapshot()
	liveHistory := t.liveHistory.snapshot()
	t.mu.Unlock()

	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	_ = json.NewEncoder(w).Encode(map[string]any{
		"device":      client.ID,
		"displayName": clientDisplayName(client),
		"online":      true,
		"os":          clientOS(client),
		"version":     client.Version,
		"connectedAt": client.ConnectedAt.Format(time.RFC3339),
		"region":      s.resolveClientRegion(client),
		"profile":     profile,
		"latest":      latest,
		"history":     history,
		"liveHistory": liveHistory,
	})
}

// HandleDeviceTelemetryStream streams live 2s HostMetrics / HostProfile SSE
// updates while the monitor UI is open, automatically reverting the client to
// its 15s idle cadence once all viewers close.
func (s *Server) HandleDeviceTelemetryStream(w http.ResponseWriter, r *http.Request) {
	if !s.requireAuth(w, r) || !requireOrigin(w, r) {
		return
	}
	if r.Method != http.MethodGet {
		w.Header().Set("Allow", http.MethodGet)
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	if _, ok := w.(http.Flusher); !ok {
		http.Error(w, "streaming unavailable", http.StatusInternalServerError)
		return
	}
	deviceID := strings.TrimSpace(r.URL.Query().Get("device"))
	if deviceID == "" {
		http.Error(w, "missing device parameter", http.StatusBadRequest)
		return
	}
	client, ok := s.GetClient(deviceID)
	if !ok {
		http.Error(w, "device offline", http.StatusNotFound)
		return
	}

	events, unsubscribe := s.subscribeDeviceTelemetry(client)
	defer unsubscribe()

	w.Header().Set("Content-Type", "text/event-stream")
	w.Header().Set("Cache-Control", "no-cache")
	w.Header().Set("X-Accel-Buffering", "no")

	controller := http.NewResponseController(w)
	heartbeat := time.NewTicker(20 * time.Second)
	defer heartbeat.Stop()

	// Send initial comment to flush headers immediately.
	_ = controller.SetWriteDeadline(time.Now().Add(10 * time.Second))
	if _, err := fmt.Fprint(w, ": connected\n\n"); err != nil {
		return
	}
	if err := controller.Flush(); err != nil {
		return
	}

	for {
		select {
		case <-r.Context().Done():
			return
		case ev := <-events:
			_ = controller.SetWriteDeadline(time.Now().Add(10 * time.Second))
			if _, err := fmt.Fprintf(w, "event: %s\ndata: %s\n\n", ev.kind, ev.payload); err != nil {
				return
			}
			if err := controller.Flush(); err != nil {
				return
			}
		case <-heartbeat.C:
			// Verify device is still connected; close stream if disconnected.
			if current, online := s.GetClient(deviceID); !online || current != client {
				_ = controller.SetWriteDeadline(time.Now().Add(5 * time.Second))
				_, _ = fmt.Fprint(w, "event: offline\ndata: {}\n\n")
				_ = controller.Flush()
				return
			}
			_ = controller.SetWriteDeadline(time.Now().Add(10 * time.Second))
			if _, err := fmt.Fprint(w, ": keepalive\n\n"); err != nil {
				return
			}
			if err := controller.Flush(); err != nil {
				return
			}
		}
	}
}

// HandleDeviceInspect triggers an on-demand host_inspect ("profile" or "processes")
// round-trip against the target device.
func (s *Server) HandleDeviceInspect(w http.ResponseWriter, r *http.Request) {
	if !s.requireAuth(w, r) || !requireOrigin(w, r) {
		return
	}
	if r.Method != http.MethodPost {
		w.Header().Set("Allow", http.MethodPost)
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}
	deviceID := strings.TrimSpace(r.URL.Query().Get("device"))
	if deviceID == "" {
		http.Error(w, "missing device parameter", http.StatusBadRequest)
		return
	}
	var body struct {
		Action string `json:"action"`
		PID    int32  `json:"pid,omitempty"`
	}
	if err := json.NewDecoder(http.MaxBytesReader(w, r.Body, 4096)).Decode(&body); err != nil {
		http.Error(w, "invalid request body", http.StatusBadRequest)
		return
	}
	action := strings.TrimSpace(body.Action)
	if action != "profile" && action != "processes" && action != "process_detail" {
		http.Error(w, "unsupported action", http.StatusBadRequest)
		return
	}
	if action == "process_detail" && body.PID <= 0 {
		http.Error(w, "invalid pid parameter", http.StatusBadRequest)
		return
	}
	client, ok := s.GetClient(deviceID)
	if !ok {
		http.Error(w, "device offline", http.StatusNotFound)
		return
	}

	reqID := newTelemetryRequestID()
	replyCh := make(chan *protocol.HostInspectResult, 1)

	s.telemetryInspectMu.Lock()
	if s.telemetryInspectWaiters == nil {
		s.telemetryInspectWaiters = make(map[string]telemetryInspectWaiter)
	}
	s.telemetryInspectWaiters[reqID] = telemetryInspectWaiter{clientID: client.ID, ch: replyCh}
	s.telemetryInspectMu.Unlock()

	defer func() {
		s.telemetryInspectMu.Lock()
		delete(s.telemetryInspectWaiters, reqID)
		s.telemetryInspectMu.Unlock()
	}()

	if err := client.Send(&protocol.Message{
		Type:          protocol.MsgHostInspect,
		RequestID:     reqID,
		InspectAction: action,
		InspectPID:    body.PID,
	}); err != nil {
		http.Error(w, "failed to reach device", http.StatusBadGateway)
		return
	}

	timer := time.NewTimer(telemetryInspectTimeout)
	defer timer.Stop()

	select {
	case res := <-replyCh:
		w.Header().Set("Content-Type", "application/json")
		w.Header().Set("Cache-Control", "no-store")
		_ = json.NewEncoder(w).Encode(res)
	case <-r.Context().Done():
		return
	case <-timer.C:
		w.Header().Set("Content-Type", "application/json")
		w.WriteHeader(http.StatusGatewayTimeout)
		_ = json.NewEncoder(w).Encode(map[string]any{
			"action": action,
			"error":  "device did not respond to inspect request (client may need an update)",
		})
	}
}

func newTelemetryRequestID() string {
	var b [8]byte
	if _, err := rand.Read(b[:]); err == nil {
		return "tel-" + hex.EncodeToString(b[:])
	}
	return "tel-" + strconv.FormatInt(time.Now().UnixNano(), 36)
}

func promLabelEscape(v string) string {
	v = strings.ReplaceAll(v, `\`, `\\`)
	v = strings.ReplaceAll(v, `"`, `\"`)
	v = strings.ReplaceAll(v, "\n", `\n`)
	return v
}

type devicePromSample struct {
	id      string
	summary *protocol.MetricsSummary
}

func (s *Server) collectDevicePromSamples() []devicePromSample {
	s.mu.RLock()
	clients := make([]*ClientConn, 0, len(s.clients))
	for _, c := range s.clients {
		clients = append(clients, c)
	}
	s.mu.RUnlock()

	out := make([]devicePromSample, 0, len(clients))
	for _, c := range clients {
		if sum := c.telemetrySummary(); sum != nil {
			out = append(out, devicePromSample{id: c.ID, summary: sum})
		}
	}
	return out
}
