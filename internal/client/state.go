package client

import (
	"strings"
	"time"
)

// ConnectionState describes the observable lifecycle of a Client.
type ConnectionState string

const (
	StateDisconnected ConnectionState = "disconnected"
	StateConnecting   ConnectionState = "connecting"
	StateConnected    ConnectionState = "connected"
	StateReconnecting ConnectionState = "reconnecting"
	StateReplaced     ConnectionState = "replaced"
)

// RuntimeSnapshot captures a thread-safe view of the client's current status.
type RuntimeSnapshot struct {
	State          ConnectionState
	ServerURL      string
	ActiveEndpoint string
	TransportKind  string
	ClientID       string
	DisplayName    string
	SSHPort        string
	HTTPHost       string
	LastError      string
	NextRetryAt    time.Time
	ConnectedAt    time.Time
	Sessions       int
	Forwards       int
	Desktops       int
	FileTransfers  int
	HasPassword    bool
}

// Snapshot returns a point-in-time view of the client's connection and active
// channel metrics.
func (c *Client) Snapshot() RuntimeSnapshot {
	c.mu.Lock()
	snap := RuntimeSnapshot{
		State:          c.state,
		ServerURL:      c.serverURL,
		ActiveEndpoint: c.activeEndpoint,
		TransportKind:  c.activeTransport,
		ClientID:       c.clientID,
		DisplayName:    c.displayName,
		SSHPort:        c.sshPort,
		HTTPHost:       c.httpHost,
		LastError:      c.lastErr,
		NextRetryAt:    c.nextRetryAt,
		ConnectedAt:    c.connectedAt,
		Sessions:       len(c.sessions),
		Forwards:       len(c.forwards) + len(c.listeners),
		Desktops:       len(c.desktopSessions),
		FileTransfers:  len(c.fileStreams) + len(c.downloads) + len(c.fileRTC),
		HasPassword:    c.password != "",
	}
	if snap.State == "" {
		snap.State = StateDisconnected
	}
	if snap.ClientID == "" {
		snap.ClientID = c.requestedID
	}
	c.mu.Unlock()
	return snap
}

func (c *Client) emitState(state ConnectionState, lastErr string, nextRetry time.Time) {
	c.mu.Lock()
	c.state = state
	c.lastErr = strings.TrimSpace(lastErr)
	c.nextRetryAt = nextRetry
	if state == StateConnected {
		c.connectedAt = time.Now()
	} else if state == StateDisconnected || state == StateReplaced {
		c.connectedAt = time.Time{}
	}
	cb := c.OnStateChange
	c.mu.Unlock()
	if cb != nil {
		cb(c.Snapshot())
	}
}
