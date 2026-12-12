package server

import (
	"sync"
	"time"

	"rdev/internal/protocol"
)

type telemetryMode uint8

const (
	telemetryIdle telemetryMode = iota
	telemetrySummary
	telemetryDetail
)

// Keep writes ordered without holding the sample or client registry locks.
// A timer only asks for a re-evaluation. Even a callback that was already
// running at renewal time sees the current deadlines, never the old lease.
type telemetrySubscription struct {
	mu                        sync.Mutex
	mode, desired             telemetryMode
	sending                   bool
	viewers                   int
	summaryUntil, detailUntil time.Time
	timer                     *time.Timer
}

func (sub *telemetrySubscription) renew(c *ClientConn) {
	sub.mu.Lock()
	defer sub.mu.Unlock()
	now := time.Now()
	sub.summaryUntil = now.Add(telemetryDashboardLease)
	sub.reconcileLocked(c, now)
}

func (sub *telemetrySubscription) changeViewers(c *ClientConn, delta int) {
	sub.mu.Lock()
	defer sub.mu.Unlock()
	now := time.Now()
	sub.viewers += delta
	if sub.viewers == 0 {
		sub.detailUntil = now.Add(telemetryUnsubscribeGrace)
	}
	sub.reconcileLocked(c, now)
}

func (sub *telemetrySubscription) reconcileLocked(c *ClientConn, now time.Time) {
	want := telemetryIdle
	var until time.Time
	switch {
	case sub.viewers > 0:
		want = telemetryDetail
	case now.Before(sub.detailUntil):
		want, until = telemetryDetail, sub.detailUntil
	case now.Before(sub.summaryUntil):
		want, until = telemetrySummary, sub.summaryUntil
	}
	if !until.IsZero() {
		delay := until.Sub(now)
		if sub.timer == nil {
			sub.timer = time.AfterFunc(delay, func() {
				sub.mu.Lock()
				defer sub.mu.Unlock()
				sub.reconcileLocked(c, time.Now())
			})
		} else {
			sub.timer.Reset(delay)
		}
	} else if sub.timer != nil {
		sub.timer.Stop()
		sub.timer = nil
	}
	sub.desired = want
	if want != sub.mode && !sub.sending {
		sub.sending = true
		go sub.sendChanges(c)
	}
}

// At most one sender per device, only while a mode changes. A slow transport
// cannot hold up a dashboard batch or queue an unbounded number of renewals.
func (sub *telemetrySubscription) sendChanges(c *ClientConn) {
	sub.mu.Lock()
	defer sub.mu.Unlock()
	defer func() { sub.sending = false }()
	for sub.desired != sub.mode {
		want := sub.desired
		msg := &protocol.Message{Type: protocol.MsgMetricsSubscribe, MetricsDetail: want == telemetryDetail}
		if want != telemetryIdle {
			msg.MetricsIntervalMs = telemetryLiveIntervalMs
		}
		sub.mu.Unlock()
		err := c.Send(msg)
		sub.mu.Lock()
		if err != nil {
			// A subsequent renewal or transition will retry.
			if sub.desired == want {
				return
			}
			continue
		}
		sub.mode = want
	}
}
