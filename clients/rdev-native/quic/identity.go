package main

/*
#include <stdlib.h>
#include <string.h>
*/
import "C"

import (
	"strings"
	"unsafe"

	"rdev/internal/deviceidentity"
)

//export nx_identity
func nx_identity(server, requested, legacy, identity, proof *C.char) *C.char {
	endpoint := C.GoString(server)
	id := strings.TrimSpace(C.GoString(requested))
	if id == "" {
		var err error
		id, err = deviceidentity.NativeDefaultID(endpoint, C.GoString(legacy))
		if err != nil {
			return nil
		}
	}
	saved, _, err := deviceidentity.Load(endpoint, id)
	if err != nil {
		return nil
	}
	copy(unsafe.Slice((*byte)(unsafe.Pointer(identity)), 65), saved.DeviceIdentity+"\x00")
	copy(unsafe.Slice((*byte)(unsafe.Pointer(proof)), 65), saved.ReconnectProof+"\x00")
	return C.CString(id)
}
