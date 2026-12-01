package go264

import (
	"github.com/oops1/go.264/internal/hwaccel"
	"github.com/oops1/go.264/internal/hwaccel/nvenc"
)

// Register before Media Foundation so NVIDIA uses the native low-latency path;
// machines without a usable NVIDIA driver continue probing Media Foundation.
func registerNativeWindowsEncoder() {
	hwaccel.Register(nvenc.Backend())
}
