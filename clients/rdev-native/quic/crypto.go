package main

/*
#include <stddef.h>
#include <stdint.h>
*/
import "C"

import (
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"hash"
	"sync"
	"sync/atomic"
	"unsafe"
)

var sha256Handles sync.Map
var nextSHA256ID atomic.Uint64

//export nx_random_bytes
func nx_random_bytes(out unsafe.Pointer, size C.size_t) C.int {
	if size == 0 {
		return 1
	}
	if out == nil {
		return 0
	}
	if _, err := rand.Read(unsafe.Slice((*byte)(out), int(size))); err != nil {
		return 0
	}
	return 1
}

//export nx_sha256_open
func nx_sha256_open() C.uint64_t {
	id := C.uint64_t(nextSHA256ID.Add(1))
	sha256Handles.Store(id, sha256.New())
	return id
}

//export nx_sha256_update
func nx_sha256_update(id C.uint64_t, data unsafe.Pointer, size C.size_t) {
	if size == 0 || data == nil {
		return
	}
	if value, ok := sha256Handles.Load(id); ok {
		_, _ = value.(hash.Hash).Write(unsafe.Slice((*byte)(data), int(size)))
	}
}

//export nx_sha256_final
func nx_sha256_final(id C.uint64_t, digest unsafe.Pointer) C.int {
	value, ok := sha256Handles.LoadAndDelete(id)
	if !ok {
		return 0
	}
	if digest == nil {
		return 1
	}
	copy(unsafe.Slice((*byte)(digest), sha256.Size), value.(hash.Hash).Sum(nil))
	return 1
}

//export nx_ed25519_verify
func nx_ed25519_verify(pub unsafe.Pointer, pubLen C.size_t, data unsafe.Pointer, dataLen C.size_t, sig unsafe.Pointer, sigLen C.size_t) C.int {
	if pub == nil || sig == nil || int(pubLen) != ed25519.PublicKeySize || int(sigLen) != ed25519.SignatureSize {
		return 0
	}
	var msg []byte
	if data != nil && dataLen > 0 {
		msg = unsafe.Slice((*byte)(data), int(dataLen))
	}
	if ed25519.Verify(
		unsafe.Slice((*byte)(pub), ed25519.PublicKeySize),
		msg,
		unsafe.Slice((*byte)(sig), ed25519.SignatureSize),
	) {
		return 1
	}
	return 0
}
