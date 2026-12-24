package main

/*
#include <stdint.h>
#include <stddef.h>
typedef void (*nx_io_receiver)(void *, const void *, size_t, int);
static inline void deliver_io(nx_io_receiver receive, void *ctx, const void *data, size_t size, int binary) {
    receive(ctx, data, size, binary);
}
*/
import "C"

import (
	"sync"
	"time"
	"unsafe"

	"rdev/internal/protocol"
	"rdev/internal/transport"
)

type ioLink struct {
	receive   func([]byte, bool)
	telemetry bool
	mu        sync.Mutex
	streams   map[string]*transport.NXStream
	conn      *transport.NativeQUIC
	stop      chan struct{}
	done      chan struct{}
}

var ioLinks sync.Map

//export nx_io_start
func nx_io_start(server, fingerprint, device, identity, proof *C.char, telemetry C.int, ctx unsafe.Pointer, receive C.nx_io_receiver) C.uint64_t {
	if fingerprint == nil || *fingerprint == 0 {
		return 0
	}
	id := C.uint64_t(nextID.Add(1))
	link := &ioLink{
		streams:   make(map[string]*transport.NXStream),
		telemetry: telemetry != 0,
		stop:      make(chan struct{}), done: make(chan struct{}),
		receive: func(data []byte, binary bool) {
			var kind C.int
			n := len(data)
			if binary {
				kind = 1
			} else {
				data = append(data, 0)
			}
			C.deliver_io(receive, ctx, unsafe.Pointer(&data[0]), C.size_t(n), kind)
		},
	}
	ioLinks.Store(id, link)
	auth := transport.NativeQUICAuth{IO: true, DeviceID: C.GoString(device), Identity: C.GoString(identity), Proof: C.GoString(proof)}
	go link.run(C.GoString(server), C.GoString(fingerprint), auth)
	return id
}

func (link *ioLink) run(server, fingerprint string, auth transport.NativeQUICAuth) {
	defer close(link.done)
	delay := time.Second
	for {
		q, err := transport.DialNativeQUIC(server, fingerprint, auth)
		if err == nil {
			delay = time.Second
			link.serve(q)
		}
		select {
		case <-link.stop:
			return
		case <-time.After(delay):
			delay = min(delay*2, 30*time.Second)
		}
	}
}

func (link *ioLink) serve(q *transport.NativeQUIC) {
	defer q.Close()
	link.mu.Lock()
	select {
	case <-link.stop:
		link.mu.Unlock()
		return
	default:
		link.conn = q
	}
	link.mu.Unlock()
	var workers sync.WaitGroup
	if link.telemetry {
		workers.Go(func() {
			defer q.Close()
			for {
				frame, err := q.ReadControl()
				if err != nil || frame.Kind != transport.KindJSON {
					return
				}
				msg, err := protocol.Decode(frame.Payload)
				if err != nil || !transport.NXTelemetryCommand(msg.Type) {
					return
				}
				link.receive(frame.Payload, false)
			}
		})
	}
	for {
		stream, err := q.AcceptStream()
		if err != nil {
			break
		}
		workers.Add(1)
		go func() {
			defer workers.Done()
			link.read(&transport.NXStream{Stream: stream})
		}()
	}
	workers.Wait()
	link.mu.Lock()
	link.conn = nil
	link.mu.Unlock()
}

func (link *ioLink) read(st *transport.NXStream) {
	_ = st.SetReadDeadline(time.Now().Add(10 * time.Second))
	f, err := transport.ReadFrame(st)
	if err != nil || f.Kind != transport.KindJSON {
		st.Abort()
		return
	}
	msg, err := protocol.Decode(f.Payload)
	if err != nil {
		st.Abort()
		return
	}

	st.Route = transport.NXRequest(msg)
	key := st.Route.Key
	link.mu.Lock()
	if key == "" || link.streams[key] != nil {
		link.mu.Unlock()
		st.Abort()
		return
	}
	link.streams[key] = st
	link.mu.Unlock()
	_ = st.SetReadDeadline(time.Time{})
	defer link.cleanup(st)
	link.receive(f.Payload, false)
	for {
		f, err = transport.ReadFrame(st)
		if err != nil {
			return
		}
		switch f.Kind {
		case transport.KindJSON:
			msg, err = protocol.Decode(f.Payload)
			if err != nil || !st.Route.Request(msg) {
				return
			}
			link.receive(f.Payload, false)
			if msg.Type == protocol.MsgClose || msg.Type == protocol.MsgFileTransferCancel {
				link.remove(st)
				_ = st.Close()
				st.CancelRead(0)
				return
			}
		case transport.KindBinary:
			if !st.Route.Binary(f.Payload, false) {
				return
			}
			link.receive(f.Payload, true)
			if f.Payload[0] == protocol.BinFileTransferCancel {
				link.remove(st)
				_ = st.Close()
				st.CancelRead(0)
				return
			}
		default:
			return
		}
	}
}

func (link *ioLink) cleanup(st *transport.NXStream) {
	r := st.Route
	link.mu.Lock()
	active := link.streams[r.Key] == st
	link.mu.Unlock()
	if !active {
		return
	}
	st.Abort()
	// Stop local work on reset or connection loss, even without a close frame.
	var msg protocol.Message
	switch r.Start {
	case protocol.MsgNewSession:
		msg.Type, msg.SessionID = protocol.MsgClose, r.ID
	case protocol.MsgFileUploadStart:
		msg.Type, msg.TaskID = protocol.MsgFileTransferCancel, r.ID
	}
	if msg.Type != "" {
		data, _ := protocol.Encode(&msg)
		link.receive(data, false)
	}
	link.remove(st)
}

func (link *ioLink) remove(st *transport.NXStream) {
	link.mu.Lock()
	if link.streams[st.Route.Key] == st {
		delete(link.streams, st.Route.Key)
	}
	link.mu.Unlock()
}

//export nx_io_write
func nx_io_write(id C.uint64_t, data unsafe.Pointer, size C.size_t, binary C.int) C.int {
	value, ok := ioLinks.Load(id)
	if !ok || size == 0 || size > transport.MaxFramePayload {
		return -1
	}
	return value.(*ioLink).write(unsafe.Slice((*byte)(data), int(size)), binary != 0)
}

func (link *ioLink) write(data []byte, binary bool) C.int {
	var key string
	var msg *protocol.Message
	kind := transport.KindJSON
	if binary {
		kind = transport.KindBinary
		typ, id, _, err := protocol.DecodeBinFrame(data)
		if err != nil {
			return 0
		}
		key = transport.NXBinaryKey(typ, id)
	} else {
		var err error
		msg, err = protocol.Decode(data)
		if err != nil {
			return 0
		}
		if link.telemetry && transport.NXTelemetrySample(msg.Type) {
			return link.sendOneWay(data)
		}
		key = transport.NXResponseKey(msg)
	}
	if key == "" {
		return 0
	}
	link.mu.Lock()
	st := link.streams[key]
	link.mu.Unlock()
	if st == nil {
		return 0
	}
	var valid, final bool
	if binary {
		valid = st.Route.Binary(data, true)
	} else {
		valid, final = st.Route.Response(msg)
	}
	if !valid || st.WriteFrame(kind, data) != nil {
		st.Abort()
		return -1
	}
	if final {
		link.remove(st)
		_ = st.Close()
		st.CancelRead(0)
	}
	return 1
}

func (link *ioLink) sendOneWay(data []byte) C.int {
	link.mu.Lock()
	conn := link.conn
	link.mu.Unlock()
	if conn == nil {
		return 0
	}
	stream, err := conn.OpenStream()
	if err != nil {
		return 0
	}
	st := &transport.NXStream{Stream: stream}
	if err := st.WriteFrame(transport.KindJSON, data); err != nil {
		st.Abort()
		return 0
	}
	st.CancelRead(0)
	if err := st.Close(); err != nil {
		return 0
	}
	return 1
}

//export nx_io_stop
func nx_io_stop(id C.uint64_t) {
	value, ok := ioLinks.Load(id)
	if !ok {
		return
	}
	link := value.(*ioLink)
	close(link.stop)
	link.mu.Lock()
	if link.conn != nil {
		link.conn.Close()
	}
	link.mu.Unlock()
	<-link.done
	ioLinks.Delete(id)
}
