# RDev Remote Desktop Design

This document covers the Go and Rust desktop paths. RDev NX uses the same dashboard entry point and a native viewer, media host and transport described in the [NX integration specification](../clients/rdev-native/RDEV_INTEGRATION.md).

This document describes a cross-platform remote desktop feature for RDev. It is intentionally separate from the existing SSH terminal/file/port-forwarding path so the current remote-debug flow stays stable while GUI streaming evolves.

## Current status

- Phase 1 capability discovery is implemented for browser/device APIs.
- Phase 2 screen streaming is implemented for Linux X11, Linux framebuffer (`fbdev` root/KMS-console fallback), Linux DRM/KMS linear-scanout fallback, Windows Win32/GDI, and macOS Quartz/CoreGraphics screenshot capture with the default `CGO_ENABLED=0` client build.
- Capture source selection now supports Auto, all screens, individual monitors, and visible windows on Windows GDI and Linux X11; Linux framebuffer exposes framebuffer screen sources; Linux DRM/KMS exposes active scanout screen/connector sources when available. Legacy `primary`/`virtual` source IDs are accepted only for compatibility and are not shown in the UI.
- Phase 3 input control is implemented for Windows Win32 mouse/keyboard, optional Windows Touch Injection when available, Linux X11/XTEST mouse/keyboard, optional Linux uinput mouse/keyboard/touch/pen, and macOS Quartz mouse/keyboard through no-cgo dynamic CoreGraphics calls. Wayland portal input and macOS touch/pen semantics remain planned and are not advertised as available in the default no-cgo build.
- The browser prefers H.264 when WebCodecs is available and falls back to JPEG frames over binary WebSocket frames (an MJPEG-style transport) when H.264 setup or decoding fails.
- The Go client remains `CGO_ENABLED=0` and advertises H.264 plus MJPEG. H.264 imports the BSD-2-Clause `github.com/oops1/go.264` API through the RDev-maintained `github.com/icepie/go.264` replacement. Standard Linux amd64/arm64 builds include runtime-loaded NVENC and VA-API, Windows includes Media Foundation, and every platform falls back to the CPU encoder. `go264_nohwaccel` remains available for static Linux compatibility builds. The former `rdev-client-cgo`/x264 flavor remains removed.
- Browser auto mode requests an adaptive resolution at 30 FPS and quality 75 by default. The relay preserves these settings through device authentication. Manual settings remain adjustable. The viewer shows the active encoder and labels hardware or software encoding when the stream provides sufficient evidence.
- Capability discovery is intentionally non-invasive: clients enumerate metadata and sources with lightweight OS APIs/ioctls, but they do not start capture, export PRIME buffers, mmap framebuffer memory, or inject input during registration. Expensive or stateful operations happen only after an authenticated `desktop_start` selects a source.
- Linux Wayland reports the native `wayland-portal` backend as planned and never shells out to `grim`/`slurp`; root/no-display sessions can fall back to `drm-kms` when active linear scanout metadata is visible, otherwise to `fbdev` when a readable, unblanked framebuffer is present.
- Go desktop viewers keep the latest position per pointer under backpressure, flush pending motion before buttons, keys and wheel events, normalize wheel deltas, and release held input on focus/session loss. Input is independent of video FPS. Windows uses `SendInput` physical scan codes and virtual-desktop coordinates; macOS Quartz preserves button drags, click counts, modifier sides and two-axis pixel scrolling.
- Capture and resize reuse RGBA buffers at stable geometry. Capture, encoding and sending share the frame interval.
- Optional browser-device WebRTC video transport is implemented for capable Go and Rust clients, behind a default-off server opt-in. Clipboard and human input retain the server relay for authorization and Agent arbitration. Tile diffing remains a future phase.

## Goals

- Provide browser-based remote screen viewing and optional keyboard/mouse control.
- Keep the default client build `CGO_ENABLED=0` and portable across Linux, macOS, and Windows.
- Prefer pure Go, WebAssembly, browser APIs, OS protocols, and direct syscalls.
- Avoid external helper processes on the default path; use them only as optional fallback or diagnostics.
- Allow platform-specific acceleration without making it mandatory for the base build.

## Non-goals

- Do not depend on X11/Wayland/macOS/Windows native libraries through cgo in the default client.
- Do not require external tools such as `ffmpeg`, `gstreamer`, `xwd`, `xdotool`, `grim`, `screencapture`, or PowerShell on the default path.
- Do not ship a kernel driver, virtual display driver, or privileged helper as part of the first version.
- Do not replace mature desktop protocols such as RDP, SPICE, or Sunshine/Moonlight for high-FPS gaming/graphics workloads.

## Proposed architecture

```
┌──────────────────┐       WebSocket/WebRTC       ┌──────────────────┐
│ Browser Viewer   │ ◄──────────────────────────► │ rdev-server      │
│ Canvas + WASM    │                              │ relay/auth/UI    │
└──────────────────┘                              └────────┬─────────┘
                                                           │
                                                           │ existing device tunnel
                                                           │
                                                   ┌───────▼──────────┐
                                                   │ rdev-client       │
                                                   │ capture + input   │
                                                   └──────────────────┘
```

The server should remain a relay and policy point. The device client owns screen capture and input injection because those operations require local desktop permissions.

## Protocol outline

Add a new logical channel family alongside terminal, file, and TCP forwarding:

- `desktop_start`: server asks a device to start a desktop session with source/FPS/quality/max-size and requested `format` (`h264` or `mjpeg`). Source IDs are structured as `screen:all`, `monitor:<id>`, `window:<id>`, or `fbdev:<path>`; `auto` chooses the best default.
- `desktop_ready`: device reports supported capture backends, input backends (`inputBackends`), detailed input options (`inputOptions` with `kinds`, `requires`, and `reason`), sources, dimensions, and the selected stream `format`. H.264 readiness includes the WebCodecs codec string and base64 AVCC decoder description.
- `desktop_frame`: device sends either encoded JPEG bytes or an H.264 access unit as `BinDesktopFrame` binary WebSocket frames. H.264 payloads begin with a one-byte keyframe flag followed by AVCC 4-byte-length-prefixed NAL units.
- `desktop_input`: browser sends normalized pointer and keyboard events through the server to the device, including `pointerType` (`mouse`, `touch`, `pen`), `pointerId`, `pressure`, and the selected `inputBackend`.
- `desktop_close`: either side closes the desktop session.

Use binary frames for high-volume data. Keep JSON text frames for metadata and control.

## Optional WebRTC transport

Enable with `rdev-server --webrtc` or `RDEV_WEBRTC=true`; the default is **off**. The authenticated `GET /api/desktop/rtc` returns `{"enabled":false}` or `{"enabled":true}`. Browsers query it before constructing a peer or signaling socket, and also require the device to advertise `desktop.rtc: true`. Missing support, failed capability requests, and old servers keep the normal WebSocket transport without ICE/STUN activity.

`/desktop/rtc` preserves admin-token, same-origin and device-password checks and rejects requests when disabled or when the device lacks RTC capability. Device signals are also discarded when disabled. Signaling uses `desktop_rtc_signal` with `sessionId`, `rtcType` and `rtcData`; video uses the ordered `rdev-desktop` DataChannel. The current ICE configuration uses Google's public STUN server and no TURN relay; networks that block direct connectivity fall back to the server relay.

The Rust RTC bridge opens a separate local GPU `/ws` session. On handoff the viewer requests `GetCapturableList` and then sends `Config`/video state to initialize that session and its decoder. The existing server WebSocket stays open with video paused, configured for the same source, so human input and clipboard retain server-side authorization and Agent takeover arbitration. Go desktop metadata, input and clipboard similarly stay on the server WebSocket while frame bytes can use RTC. The Agent desktop panel remains WebSocket-only.
The viewer maps the selected relay source name into the fresh RTC source list rather than assuming session-local indices match. Missing or ambiguous names close RTC and retain the relay. RTC's read-only input/clipboard capability messages never replace the relay's interactive capabilities.

Rust-to-browser GPU DataChannel messages use bounded `RDG1` envelopes: four magic bytes, one type byte (`0` binary / `1` UTF-8 text), big-endian u32 total length and u32 offset, followed by payload; the entire chunk is at most 16 KiB. Logical messages are at most 16 MiB and arrive sequentially without interleaving. The viewer rejects malformed, out-of-order or invalid UTF-8 messages and falls back if reassembly takes longer than 15 seconds. Browser-to-Rust messages remain small plain-text video/config commands; Go frame messages retain their existing unwrapped binary format.

If negotiation fails, streaming continues over the original relay. If an established GPU RTC channel fails, the viewer reconfigures and resumes video over that relay without immediately renegotiating; an explicit reconnect can try RTC again. Disconnect and device replacement close the peer and signaling session. No client or server desktop capture is started just by querying the capability API.

The Rust bridge applies bounded backpressure to its local video stream and cancels its sender with the session. The paused GPU relay retains its normal read timeout: write deadlines must not shorten it, otherwise direct video would lose its control/fallback connection after ten seconds.

## Encoding strategy

Recommended phases:

1. **MVP MJPEG/JPEG stream**: simple, debuggable, works with pure Go image encoders, and remains the universal fallback.
2. **Pure-Go H.264 stream**: the Go client converts RGBA capture frames to reusable I420 buffers, obtains SPS/PPS without consuming a picture, encodes Baseline Annex B with `go.264`, and sends every AVCC access unit to browser WebCodecs in arrival order. Periodic IDR frames repeat SPS/PPS for recovery; unchanged frames are still encoded so the prediction chain remains valid.
3. **Accelerated H.264 stream**: the Rust client owns its native FFmpeg/hardware encoder path for higher-frame-rate use.
4. **Tile diffing / dirty regions**: keep JPEG/PNG compatibility while avoiding full-frame uploads when only small regions change.
5. **WASM codec in browser**: decode optimized delta/tile streams in browser without server CPU cost.
6. **WebRTC optional path**: implemented as a default-off direct DataChannel for existing encoded streams; decode support is unchanged and the server WebSocket remains the fallback and human-control path.

The default Go H.264 path uses NVENC then VA-API on supported Linux hosts, Media Foundation on Windows, VideoToolbox on macOS amd64/arm64, and the processor otherwise. Hardware libraries, drivers, and Apple frameworks are opened in-process at run time; the client does not require FFmpeg, GStreamer, external encoder processes, or cgo. A hardware backend that fails while streaming is disabled for the life of the client process, then the browser reconnects to CPU H.264; a CPU failure falls back to MJPEG.

Linux hardware builds use the system dynamic loader and therefore glibc. `-tags go264_nohwaccel` removes NVENC/VA-API for musl, `scratch`, and fully static deployments. The macOS backend requires a real hardware VideoToolbox encoder and falls back to the maintained processor encoder when one is unavailable.

`github.com/icepie/go.264` is maintained as an import-compatible replacement for `github.com/oops1/go.264`. It accepts arbitrary I420 pictures, performs inter-frame motion estimation, exposes SPS/PPS before the first software-encoded picture, uses no-cgo hardware encoders on Linux, Windows, and macOS, emits standards-compatible IDR NAL units, and remains BSD-2-Clause licensed.

`github.com/Eyevinn/hi264` is not used as a desktop encoder. It intentionally
generates flat-color 16×16 or 8×8 test blocks and P_Skip frames rather than
encoding arbitrary pixel frames with motion estimation; that quality and bitrate
model is unsuitable for readable interactive desktop video.

### GPU client hardware encoder overrides

The embedded desktop encoder in `clients/rdev-client-rs/vendor/rdev-desktop` defaults to the driver-aware VAAPI rate control (`auto`, resolving to VBR/CBR) with a ~0.1 bit-per-pixel-per-frame bitrate, and falls back to CBR when a driver rejects the requested mode entirely. Runtime overrides:

| Variable | Default | Meaning |
| --- | --- | --- |
| `RDEV_VAAPI_RC` | `auto` | Rate control mode: `auto`, `cbr`, `vbr`, `icq`, `qvbr`, `cqp` (case-insensitive; FFmpeg renamed the constants in v8) |
| `RDEV_VAAPI_BIT_RATE` | `width * height * 6` | Target bitrate in bit/s for rate-based modes |
| `RDEV_VAAPI_QP` | unset | Constant QP when `RDEV_VAAPI_RC=cqp` |
| `RDEV_VAAPI_QUALITY` | unset | ICQ quality when `RDEV_VAAPI_RC=icq` |
| `WEYLUS_VAAPI_DEVICE` / `WEYLUS_DRM_DEVICE` | auto-probe | DRM render node override for the VAAPI device and DRM-PRIME input |

## Implemented capture backends

- **Windows Win32/GDI**: pure Go syscall backend, compatible with Windows 7 and newer. It supports all-screen, monitor, and visible-window capture. Input defaults to Win7-compatible mouse/keyboard APIs; Windows 8+ systems can additionally expose a Touch Injection backend at runtime.
  Touch Injection submits all active contacts in one frame and releases a contact at its last submitted position. If Windows denies injection, touch is disabled for the rest of that session without elevating privileges; select the `win32` backend for mouse/keyboard control.
- **Windows DXGI Desktop Duplication**: optional pure Go/syscall backend for Windows 8+ monitor sources (`dxgi:monitor:<adapter>:<output>`). It uses `dxgi.dll`/`d3d11.dll` at runtime and does not replace the Win7-compatible GDI path; unsupported systems or failures fall back to GDI by source choice rather than by default.
  A frame that the driver hands back unmappable (Map reports S_OK with a null pointer or row pitch 0) reuses the previous frame for up to ~3 seconds, then the capturer rebuilds its device and duplication once; if the rebuilt pipeline still fails, the session switches to the GDI monitor covering the same area instead of closing. A DXGI device removed/reset/access-lost is likewise rebuilt, never retried against the dead device.
  Floating-point DXGI monitor frames (`R16G16B16A16_FLOAT`, format 10) are converted from linear scRGB to opaque 8-bit sRGB for H.264 and MJPEG. SDR reference white and brighter values map to 255.
- **Linux X11**: pure Go X11 protocol backend using XGB. It supports root/all-screen, RANDR monitor sources, visible EWMH window sources, and XTEST input. Linux also exposes an optional `uinput` input backend when `/dev/uinput` is writable; it creates separate virtual keyboard, mouse, touch, and pen devices only when a desktop session explicitly selects it.
- **Linux framebuffer (`fbdev`)**: pure Go root/KMS-console fallback using `/dev/fb0` or `/dev/fb/0` with `FBIOGET_*` ioctls and read-only `mmap`. Registration only probes geometry/format and skips sysfs-blanked framebuffers; capture mmaps the framebuffer only after a desktop session explicitly selects it. It is view-only, requires framebuffer permissions/root, and works only when the kernel exposes a readable, unblanked framebuffer.
- **Linux DRM/KMS scanout**: pure Go/no-cgo probe and linear scanout mmap fallback using `/dev/dri/card*`, KMS resources, active CRTC framebuffer metadata, `GETFB2`, and PRIME dma-buf export. Registration opens DRM cards read-only and only reports connector/CRTC/framebuffer metadata; PRIME export and mmap are deferred until capture starts. It exposes `drm:<card>:screen:all` and `drm:<card>:connector:<id>` sources when active outputs are visible. This is view-only and best-effort: many accelerated GPU paths expose non-mappable or non-linear scanout buffers, so the backend reports a clear error instead of returning black frames. Full accelerated KMS capture needs an optional native EGL/GBM/DRM-PRIME path.
- **Linux Wayland**: no external helper process is used. The intended backend is native xdg-desktop-portal + PipeWire; until implemented, Wayland reports a clear unavailable reason unless `drm-kms` or `fbdev` fallback is available.
- **macOS Quartz/CoreGraphics**: default no-cgo builds use dynamically loaded ApplicationServices/CoreGraphics symbols via purego for basic screenshot capture. It requires Screen Recording permission and currently captures the main display source (`auto`/`screen:all`) as a conservative fallback before a higher-quality ScreenCaptureKit path is added. Mouse/keyboard input uses Quartz `CGEvent` and requires Accessibility permission; the Rust client posts ANSI keycodes directly through CoreGraphics so valid keycode `0` (`A`) is not discarded by the autopilot dependency. Touch/pen semantics are not advertised yet.

## Default dependency policy

The default desktop implementation should follow this priority order:

1. **Pure Go protocol/syscall backend**: direct Win32 syscalls, X11 protocol, D-Bus/PipeWire protocol, or browser-side WASM/WebCodecs.
2. **Pure Go software fallback**: JPEG/PNG/tile-diff encoding with `image/*` packages and no native dependency.
3. **Optional external-process fallback**: allowed only when explicitly enabled or when the user accepts degraded portability.
4. **Optional native/GPU or CGO software backend**: allowed only behind build tags or runtime capability detection and must not be required by the default binary.

The release target remains: `CGO_ENABLED=0`, no required external process, and graceful capability reporting when a desktop backend is unavailable.

## Platform backend matrix

| Platform | Screen capture default | Input control default | Notes |
| --- | --- | --- | --- |
| Windows | Pure Go Win32/GDI syscall first; enumerates all screens, monitors, visible windows, and optional DXGI monitor sources on Windows 8+ | `SendInput` scan-code keyboard plus absolute virtual-desktop mouse, wheel and buttons; optional Win8+ Touch Injection backend for `touch/pen`-typed events | Physical key locations are preserved where Windows scan codes are known. Coordinates cover monitors with negative virtual-desktop origins. GDI remains default and preserves Win7 compatibility. |
| Linux X11 | Pure Go X11 protocol first; enumerates all screens, RANDR monitors, EWMH client windows, DRM/KMS scanout sources, and fbdev fallback sources; XShm later | Pure Go XTest protocol for `mouse/keyboard`; optional Linux `uinput` backend creates separate virtual keyboard, mouse, touch, and pen devices when `/dev/uinput` is writable | X11/XTEST is standard for desktop sessions. DRM/KMS and fbdev capture fallbacks can be controlled only when a usable input backend such as `uinput` is available. |
| Linux Wayland | Capability detection first; pure Go portal/PipeWire backend later | Usually unavailable without compositor-approved portal or privileged input path | Hard because of Wayland security policy, not because of Go. Start as unsupported/limited unless portal backend exists. |
| macOS | No-cgo Quartz/CoreGraphics screenshot capture via dynamically loaded ApplicationServices symbols; ScreenCaptureKit later | Quartz `CGEvent` mouse/keyboard injection via no-cgo dynamic ApplicationServices calls | Requires Screen Recording for capture and Accessibility/Input Monitoring permissions for control. Preserves drags, double/triple clicks, modifier chords, smooth two-axis pixel scroll and displays left/above the main display. Touch/pen are not advertised. |

The MVP should probe backend availability at runtime and report capability flags in `desktop_ready` instead of hard failing. The first fully functional targets should be Windows and Linux X11; Wayland and macOS should start with honest capability reporting and limited support until native non-cgo backends are implemented.

## Package layout

Suggested Go packages:

- `internal/desktop`: common session, monitor, frame, cursor, and input types.
- `internal/desktop/capture`: backend interface and platform-specific implementations.
- `internal/desktop/input`: input interface and platform-specific implementations.
- `internal/server/desktop.go`: WebSocket relay between browser and device.
- `web/desktop.html`: browser viewer using Canvas, pointer lock, clipboard gates, and optional WASM decoder.

Build tags should keep platform code isolated:

- `capture_linux.go`
- `capture_darwin.go`
- `capture_windows.go`
- `capture_unsupported.go`
- `input_linux.go`
- `input_darwin.go`
- `input_windows.go`
- `input_unsupported.go`

## Security model

- Require the same device password/admin-token gates as Web Terminal before starting desktop sessions.
- Default to view-only; require an explicit UI confirmation to enable input control.
- Show a visible session indicator in the Web UI.
- Support per-device policy flags: `--desktop`, `--desktop-view-only`, `--desktop-input`.
- Never enable clipboard sync by default; make it opt-in per session.
- Log session start/stop, viewer identity, and input-control transitions.

## Implementation phases

### Phase 1: Capability discovery

- Add protocol messages and client-side backend probing.
- Expose `/api/devices` capability fields in Web UI.
- No screen streaming yet.

### Phase 2: View-only MVP

- Add `desktop.html` viewer.
- Implement Windows screenshot capture with pure Go Win32/GDI syscalls.
- Implement Linux X11 screenshot capture with a pure Go X11 backend.
- Encode PNG/JPEG frames and stream over existing WebSocket tunnel.
- Add adaptive FPS/quality controls.

### Phase 3: Input control

- Add normalized input event schema. Done for pointer move/down/up, wheel, key down, and key up.
- Implement Windows input injection with pure Go Win32 syscalls. Done with Win7-compatible mouse/keyboard APIs and optional Win8+ Touch Injection when available.
- Implement Linux X11 input injection with pure Go XTest protocol, plus optional Linux `uinput` backend for mouse/keyboard/touch/pen. Done when XTEST or writable `/dev/uinput` is available.
- Add permission/error reporting and UI safeguards. Browser control is disabled by default and enabled per session.
- Keep input disabled by default and require explicit opt-in. Done.

### Phase 4: Performance

- Add tile diffing and dirty-region updates.
- Add WASM decoder for custom frame packing.
- Use browser WebGL/WebGPU where useful for scaling and tile composition.
- Add optional WebRTC/WebCodecs path for low latency when browser support is available.

### Phase 5: Native and GPU acceleration

- Add Windows DXGI Desktop Duplication backend without cgo if practical.
- Research Windows MediaFoundation or hardware encoder access through pure Go syscalls.
- Add Linux XShm/XDamage acceleration for X11.
- Research Wayland portal/PipeWire capture through pure Go D-Bus/PipeWire protocol.
- Research macOS ScreenCaptureKit access through a non-cgo runtime bridge for higher-quality streaming beyond the current CoreGraphics screenshot fallback.
- Keep all GPU paths optional and behind capability detection.

## Why not pure WASM for capture?

Browser WASM cannot capture or control the remote device desktop by itself. WASM is useful in the browser for decoding frames, rendering, compression helpers, and possibly protocol logic. Actual capture/input must run on the remote device through OS APIs, OS protocols, direct syscalls, desktop portals, or optional native integrations.

## Recommended first patch

Start with Phase 1, then implement a view-only MVP for Windows and Linux X11 using pure Go/syscall backends. Keep Wayland and macOS as capability-detected limited targets until their non-cgo native paths are proven. This preserves the default `CGO_ENABLED=0` and no-required-external-process release model while still leaving room for optimized native/GPU backends later.
