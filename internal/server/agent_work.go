package server

import (
	"sync"
	"time"
)

// Agent workgroup: server-wide accounting for asynchronous agent turns and
// jobs. Kept apart from the WebSocket layer, which is only one producer.

func (s *Server) goAgent(fn func()) {
	s.agentWG.Add(1)
	go func() {
		defer s.agentWG.Done()
		fn()
	}()
}

// waitAgentWork is intentionally small and safe for tests; production callers
// may use it while draining the server.
func (s *Server) waitAgentWork() { s.agentWG.Wait() }

// Housekeeping outlives individual turns, so draining agentWG must never
// wait for an hourly ticker. Serialize startup and shutdown even on first use.
type agentMaintenance struct {
	mu      sync.Mutex
	done    chan struct{}
	stopped bool
	wg      sync.WaitGroup
}

func (m *agentMaintenance) hourly(immediate bool, fn func()) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.stopped {
		return
	}
	if m.done == nil {
		m.done = make(chan struct{})
	}
	m.wg.Go(func() {
		if immediate {
			fn()
		}
		ticker := time.NewTicker(time.Hour)
		defer ticker.Stop()
		for {
			select {
			case <-m.done:
				return
			case <-ticker.C:
				fn()
			}
		}
	})
}

// StopAgentMaintenance stops and joins the history and idle-session sweepers.
func (s *Server) StopAgentMaintenance() {
	m := &s.agentMaintenance
	m.mu.Lock()
	if !m.stopped && m.done != nil {
		close(m.done)
	}
	m.stopped = true
	m.mu.Unlock()
	m.wg.Wait()
}
