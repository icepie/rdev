// Package main exports the same NX QUIC transport to C, C++ and Swift.
package main

/*
#include <stdlib.h>
#include <stdint.h>
*/
import "C"

import (
	"sync"
	"sync/atomic"
	"time"
	"unsafe"

	"rdev/internal/transport"
)

type tunnel struct {
	q        *transport.NativeQUIC
	received chan []byte
	done     chan struct{}
}

var tunnels sync.Map
var nextID atomic.Uint64

//export nx_quic_open
func nx_quic_open(server, fingerprint, device, identity, proof *C.char) C.uint64_t {
	q, err := transport.DialNativeQUIC(C.GoString(server), C.GoString(fingerprint), transport.NativeQUICAuth{
		DeviceID: C.GoString(device), Identity: C.GoString(identity), Proof: C.GoString(proof),
	})
	if err != nil {
		return 0
	}
	id := C.uint64_t(nextID.Add(1))
	t := &tunnel{q: q, received: make(chan []byte), done: make(chan struct{})}
	tunnels.Store(id, t)
	go func() {
		defer close(t.received)
		for {
			payload, err := q.Read()
			if err != nil {
				return
			}
			if len(payload) == 0 {
				continue
			}
			select {
			case t.received <- payload:
			case <-t.done:
				return
			}
		}
	}()
	return id
}

//export nx_quic_write
func nx_quic_write(id C.uint64_t, data unsafe.Pointer, size C.size_t) C.int {
	value, ok := tunnels.Load(id)
	if !ok || size > transport.MaxFramePayload {
		return -1
	}
	if value.(*tunnel).q.Write(unsafe.Slice((*byte)(data), int(size))) != nil {
		return -1
	}
	return 0
}

//export nx_quic_read
func nx_quic_read(id C.uint64_t, data *unsafe.Pointer) C.int {
	*data = nil
	value, ok := tunnels.Load(id)
	if !ok {
		return -1
	}
	select {
	case payload, ok := <-value.(*tunnel).received:
		if !ok {
			return -1
		}
		*data = C.CBytes(payload)
		return C.int(len(payload))
	case <-time.After(500 * time.Millisecond):
		return 0
	}
}

//export nx_quic_close
func nx_quic_close(id C.uint64_t) {
	if value, ok := tunnels.LoadAndDelete(id); ok {
		t := value.(*tunnel)
		close(t.done)
		t.q.Close()
	}
}

func main() {}
