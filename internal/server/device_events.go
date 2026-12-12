package server

import (
	"io"
	"net/http"
	"time"
)

// Changes are invalidations rather than credentials or duplicate snapshots.
// A slow subscriber has at most one pending event and never blocks devices.
// Caller holds s.mu, which also owns registration and subscription lifetimes.
func (s *Server) notifyDeviceWatchersLocked() {
	for ch := range s.deviceWatchers {
		select {
		case ch <- struct{}{}:
		default:
		}
	}
}

func (s *Server) subscribeDeviceEvents() (<-chan struct{}, func()) {
	ch := make(chan struct{}, 1)
	s.mu.Lock()
	if s.deviceWatchers == nil {
		s.deviceWatchers = make(map[chan struct{}]struct{})
	}
	s.deviceWatchers[ch] = struct{}{}
	ch <- struct{}{} // Every reconnect refreshes the authoritative snapshot.
	s.mu.Unlock()
	return ch, func() {
		s.mu.Lock()
		delete(s.deviceWatchers, ch)
		s.mu.Unlock()
	}
}

func (s *Server) HandleDeviceEvents(w http.ResponseWriter, r *http.Request) {
	if !s.requireAuth(w, r) || !requireOrigin(w, r) {
		return
	}
	if r.Method != http.MethodGet {
		w.WriteHeader(http.StatusMethodNotAllowed)
		return
	}
	if _, ok := w.(http.Flusher); !ok {
		http.Error(w, "streaming unavailable", http.StatusInternalServerError)
		return
	}
	events, unsubscribe := s.subscribeDeviceEvents()
	defer unsubscribe()
	w.Header().Set("Content-Type", "text/event-stream")
	w.Header().Set("Cache-Control", "no-cache")
	w.Header().Set("X-Accel-Buffering", "no")
	controller := http.NewResponseController(w)
	// Existing presence subscribers never activate device telemetry.
	var live <-chan time.Time
	var stream dashboardStream
	if r.URL.Query().Get("live") == "1" {
		stream = make(dashboardStream)
		ticker := time.NewTicker(telemetryLiveIntervalMs * time.Millisecond)
		defer ticker.Stop()
		live = ticker.C
	}
	heartbeat := time.NewTicker(20 * time.Second)
	defer heartbeat.Stop()
	for {
		var payload, metrics []byte
		select {
		case <-r.Context().Done():
			return
		case <-events:
			// Registration, replacement or metadata change: fetch a fresh
			// snapshot and discard references to departed devices.
			clear(stream)
			payload = []byte("event: devices\ndata: {}\n\n")
		case <-live:
			batch, err := stream.batch(s)
			if err != nil {
				return
			}
			metrics = batch
		case <-heartbeat.C:
			payload = []byte(": keepalive\n\n")
		}
		_ = controller.SetWriteDeadline(time.Now().Add(10 * time.Second))
		if metrics != nil {
			if _, err := io.WriteString(w, "event: metrics\ndata: "); err != nil {
				return
			}
			if _, err := w.Write(metrics); err != nil {
				return
			}
			payload = []byte("\n\n")
		}
		if _, err := w.Write(payload); err != nil {
			return
		}
		if err := controller.Flush(); err != nil {
			return
		}
		_ = controller.SetWriteDeadline(time.Time{})
	}
}
