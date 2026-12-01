package client

import (
	"context"
	"time"

	"rdev/internal/protocol"
	"rdev/internal/telemetry"
)

const (
	telemetryIdleInterval    = 15 * time.Second
	telemetryMinLiveInterval = 1 * time.Second
	telemetryMaxLiveInterval = 60 * time.Second
)

type telemetrySubscription struct {
	intervalMs int
	detail     bool
}

func (c *Client) ensureTelemetryCollector() *telemetry.Collector {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.telemetryCollector == nil {
		c.telemetryCollector = telemetry.NewCollector()
	}
	return c.telemetryCollector
}

// startTelemetryLoop begins periodic host telemetry reporting for the current
// server connection and stops cleanly on teardown or reconnect.
func (c *Client) startTelemetryLoop() {
	collector := c.ensureTelemetryCollector()

	c.mu.Lock()
	if c.telemetryStop != nil {
		close(c.telemetryStop)
	}
	stop := make(chan struct{})
	subCh := make(chan telemetrySubscription, 4)
	c.telemetryStop = stop
	c.telemetrySubCh = subCh
	c.mu.Unlock()

	go func() {
		// Send static/slow-changing host profile immediately upon registration.
		if profile := collector.Profile(); profile != nil {
			_ = c.send(&protocol.Message{
				Type:        protocol.MsgHostProfile,
				HostProfile: profile,
			})
		}

		// Brief warmup so the initial CPU/disk/network delta is meaningful
		// without making the dashboard wait a full 15s idle interval.
		warmup := time.NewTimer(1200 * time.Millisecond)
		defer warmup.Stop()

		interval := telemetryIdleInterval
		intervalKey := telemetry.DefaultIntervalKey
		detail := false
		ticker := time.NewTicker(interval)
		defer ticker.Stop()

		sendSample := func(key int, wantDetail bool) {
			if sample := collector.Collect(key, wantDetail); sample != nil {
				_ = c.send(&protocol.Message{
					Type:        protocol.MsgHostMetrics,
					HostMetrics: sample,
				})
			}
		}

		for {
			select {
			case <-stop:
				return
			case <-warmup.C:
				sendSample(intervalKey, detail)
			case sub := <-subCh:
				if sub.intervalMs <= 0 {
					interval = telemetryIdleInterval
					intervalKey = telemetry.DefaultIntervalKey
					detail = false
					ticker.Reset(interval)
				} else {
					d := time.Duration(sub.intervalMs) * time.Millisecond
					if d < telemetryMinLiveInterval {
						d = telemetryMinLiveInterval
					} else if d > telemetryMaxLiveInterval {
						d = telemetryMaxLiveInterval
					}
					interval = d
					intervalKey = int(d / time.Millisecond)
					detail = sub.detail
					ticker.Reset(interval)
					// Push an immediate detailed sample so the monitor UI renders instantly.
					sendSample(intervalKey, detail)
				}
			case <-ticker.C:
				sendSample(intervalKey, detail)
			}
		}
	}()
}

func (c *Client) stopTelemetryLoopLocked() {
	if c.telemetryStop != nil {
		close(c.telemetryStop)
		c.telemetryStop = nil
	}
	c.telemetrySubCh = nil
}

func (c *Client) handleMetricsSubscribe(msg *protocol.Message) {
	c.mu.Lock()
	ch := c.telemetrySubCh
	c.mu.Unlock()
	if ch == nil {
		return
	}
	sub := telemetrySubscription{
		intervalMs: msg.MetricsIntervalMs,
		detail:     msg.MetricsDetail,
	}
	select {
	case ch <- sub:
	default:
		// Replace queued update with latest subscription intent.
		select {
		case <-ch:
		default:
		}
		select {
		case ch <- sub:
		default:
		}
	}
}

func (c *Client) handleHostInspect(msg *protocol.Message) {
	collector := c.ensureTelemetryCollector()
	res := &protocol.HostInspectResult{Action: msg.InspectAction}
	switch msg.InspectAction {
	case "profile":
		res.Profile = collector.Profile()
		if res.Profile != nil {
			_ = c.send(&protocol.Message{
				Type:        protocol.MsgHostProfile,
				HostProfile: res.Profile,
			})
		}
	case "processes":
		list := collector.CollectProcesses(context.Background(), 300)
		res.Processes = list.Processes
		res.Icons = list.Icons
		res.TotalCount = list.TotalCount
		res.Restricted = list.Restricted
	case "process_detail":
		detail, icons, err := collector.ProcessDetail(context.Background(), msg.InspectPID)
		if err != nil {
			res.Error = err.Error()
		} else {
			res.ProcessDetail = detail
			res.Icons = icons
		}
	default:
		res.Error = "unsupported inspect action: " + msg.InspectAction
	}
	_ = c.send(&protocol.Message{
		Type:          protocol.MsgHostInspectResult,
		RequestID:     msg.RequestID,
		InspectResult: res,
	})
}
