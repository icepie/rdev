//go:build windows && amd64

package nvenc

import (
	"fmt"
	"syscall"
	"unsafe"
)

const (
	cudaLibraryName   = "nvcuda.dll"
	encodeLibraryName = "nvEncodeAPI64.dll"

	// LOAD_LIBRARY_SEARCH_SYSTEM32 prevents DLL search from consulting the
	// working directory or application directory. Both NVIDIA DLLs are system
	// driver components and should be resolved only from System32.
	loadLibrarySearchSystem32 = 0x00000800
)

var (
	kernel32       = syscall.NewLazyDLL("kernel32.dll")
	loadLibraryExW = kernel32.NewProc("LoadLibraryExW")
)

func openDriverLibrary(name string) (uintptr, error) {
	path, err := syscall.UTF16PtrFromString(name)
	if err != nil {
		return 0, err
	}
	h, _, callErr := loadLibraryExW.Call(uintptr(unsafe.Pointer(path)), 0, loadLibrarySearchSystem32)
	if h == 0 {
		if callErr != syscall.Errno(0) {
			return 0, fmt.Errorf("LoadLibraryExW(%q): %w", name, callErr)
		}
		return 0, fmt.Errorf("LoadLibraryExW(%q) failed", name)
	}
	return h, nil
}
