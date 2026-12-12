package server

import (
	"encoding/json"

	"rdev/internal/protocol"
)

// Summary pointers are immutable until replaced by a new sample/profile.
// The stream retains one such pointer per device, never a connection or a
// credential. Zero counters are omitted on the wire and reset by the UI.
type dashboardUpdate struct {
	ID       string                   `json:"id"`
	Sessions int                      `json:"sessions,omitempty"`
	Forwards int                      `json:"forwards,omitempty"`
	Metrics  *protocol.MetricsSummary `json:"metrics"`
}

type dashboardStream map[string]dashboardUpdate

func (stream dashboardStream) batch(s *Server) ([]byte, error) {
	clients := s.snapshotClients()
	var changed []dashboardUpdate
	for _, c := range clients {
		t := c.telemetryState()
		t.subscription.renew(c)
		c.mu.Lock()
		item := dashboardUpdate{ID: c.ID, Sessions: len(c.Sessions), Forwards: len(c.Forwards)}
		c.mu.Unlock()
		t.mu.Lock()
		item.Metrics = t.summary
		t.mu.Unlock()
		if stream[c.ID] != item {
			if changed == nil {
				changed = make([]dashboardUpdate, 0, len(clients))
			}
			stream[c.ID] = item
			changed = append(changed, item)
		}
	}
	// Empty batches are heartbeats, including on older devices without metrics.
	if len(changed) == 0 {
		return []byte("[]"), nil
	}
	return json.Marshal(changed)
}
