# RDev go.264 local fork

Base: github.com/icepie/go.264 v1.14.3-rdev.1 (module path github.com/oops1/go.264).
Upstream license is preserved in LICENSE. The main module replaces go.264 with
this directory so Windows builds do not depend on an unpublished remote patch.

## Windows amd64 NVENC

- Reuse the existing Linux NVENC implementation on Windows amd64; shared files
  are renamed from *_linux.go to *_native.go with explicit build constraints.
- Resolve nvcuda.dll and nvEncodeAPI64.dll only from Windows System32 using
  LoadLibraryExW(LOAD_LIBRARY_SEARCH_SYSTEM32). No CUDA SDK, cgo, or FFmpeg is
  needed at build/runtime; an NVIDIA driver with NVENC support is required.
- Adapt preset-query GUID by-value arguments to the Windows x64 ABI (indirect
  16-byte aggregate arguments), retaining Linux ABI handling.
- Prefer native NVENC on Windows amd64, then probe Media Foundation, then CPU.
  Other Windows architectures keep the existing Media Foundation/CPU paths.
- Native backend name is `nvenc`; the RDev desktop protocol already labels this
  as hardware acceleration.

## Verification

From the RDev root on a machine with a supported GPU:

```powershell
$env:RDEV_TEST_HARDWARE_H264 = '1'
go test -v ./internal/client -run TestWindowsHardwareH264 -count=1
```

This opt-in test fails (rather than skips) if no hardware encoder opens. It
requires SPS/PPS/IDR output and CPU-decoding of 24 submitted frames at 640x480,
1280x720 and 1920x1080. Dependency NVENC tests are under internal/hwaccel/nvenc.

The native path avoids Media Foundation activation failures such as 0xc00d715f
(GRL version requirements) without changing Windows protection settings. This
is not a GRL repair and does not fix the AMD Media Foundation backend.

Capture, scaling and RGBA/I420/NV12 conversion remain CPU/readback based; this
patch adds hardware video encoding, not a GPU zero-copy desktop pipeline.
