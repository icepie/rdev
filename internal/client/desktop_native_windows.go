package client

import (
	"net"
	"sync"

	"rdev/internal/protocol"
)

// NativeDesktop exposes only the desktop subsystem to the Windows NX adapter.
// The adapter owns registration, authentication and the control socket.
type NativeDesktop struct {
	client *Client
	mu     sync.RWMutex
	send   func([]byte, bool) bool
}

func NewNativeDesktop(send func([]byte, bool) bool) *NativeDesktop {
	d := &NativeDesktop{send: send}
	d.client = &Client{transport: d, desktopSessions: make(map[string]*desktopSession)}
	return d
}

func NativeDesktopCapabilities() *protocol.DesktopCapabilities {
	return desktopCapabilities()
}

func (d *NativeDesktop) Handle(data []byte) {
	msg, err := protocol.Decode(data)
	if err != nil {
		return
	}
	switch msg.Type {
	case protocol.MsgDesktopStart, protocol.MsgDesktopSnapshot, protocol.MsgDesktopInput,
		protocol.MsgDesktopCua, protocol.MsgDesktopClipboard, protocol.MsgDesktopClose, protocol.MsgDesktopRTCSignal:
		d.client.handleMessage(msg)
	}
}

func (d *NativeDesktop) write(data []byte, binary bool) error {
	d.mu.RLock()
	defer d.mu.RUnlock()
	if d.send == nil || !d.send(data, binary) {
		return net.ErrClosed
	}
	return nil
}

func (d *NativeDesktop) WriteJSON(data []byte) error   { return d.write(data, false) }
func (d *NativeDesktop) WriteBinary(data []byte) error { return d.write(data, true) }
func (d *NativeDesktop) WritePing([]byte) error        { return nil }
func (d *NativeDesktop) Close(string) error {
	d.mu.Lock()
	d.send = nil
	d.mu.Unlock()
	d.client.mu.Lock()
	uploads, sessions := d.client.teardownState()
	d.client.mu.Unlock()
	d.client.finishTeardown(uploads, sessions)
	return nil
}
