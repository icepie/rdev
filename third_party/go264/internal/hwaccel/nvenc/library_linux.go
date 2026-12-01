//go:build linux && (amd64 || arm64)

package nvenc

import "github.com/ebitengine/purego"

const (
	cudaLibraryName   = "libcuda.so.1"
	encodeLibraryName = "libnvidia-encode.so.1"
)

func openDriverLibrary(name string) (uintptr, error) {
	return purego.Dlopen(name, purego.RTLD_NOW|purego.RTLD_GLOBAL)
}
