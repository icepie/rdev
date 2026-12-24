package main

/*
#include <stdlib.h>
#include <stdint.h>
typedef int (*desktop_writer)(void *, const void *, size_t, int);
static inline int write_desktop(desktop_writer write, void *ctx, const void *data, size_t len, int binary) {
    return write(ctx, data, len, binary);
}
*/
import "C"

import (
	"encoding/json"
	"runtime/cgo"
	"unsafe"

	"rdev/internal/client"
)

//export nx_desktop_capabilities
func nx_desktop_capabilities() *C.char {
	data, _ := json.Marshal(client.NativeDesktopCapabilities())
	return C.CString(string(data))
}

//export nx_desktop_open
func nx_desktop_open(ctx unsafe.Pointer, write C.desktop_writer) C.uintptr_t {
	d := client.NewNativeDesktop(func(data []byte, binary bool) bool {
		var kind C.int
		if binary {
			kind = 1
		}
		return C.write_desktop(write, ctx, unsafe.Pointer(&data[0]), C.size_t(len(data)), kind) != 0
	})
	return C.uintptr_t(cgo.NewHandle(d))
}

//export nx_desktop_handle
func nx_desktop_handle(id C.uintptr_t, data unsafe.Pointer, size C.size_t) {
	cgo.Handle(id).Value().(*client.NativeDesktop).Handle(C.GoBytes(data, C.int(size)))
}

//export nx_desktop_close
func nx_desktop_close(id C.uintptr_t) {
	h := cgo.Handle(id)
	h.Value().(*client.NativeDesktop).Close("control disconnected")
	h.Delete()
}
