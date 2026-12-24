# rdev-client-nx (macOS CLI adapter)

Swift CLI adapter for the macOS native host.

Implemented:

- RDev registration, identity persistence and reconnect over `URLSessionWebSocketTask`.
- POSIX PTY terminal (`forkpty`/`execv`) with resize, input, output and exit reporting.
- File manager: list, create, mkdir, delete, rename, resumable upload with SHA-256 verification and ranged download.
- `/native-desktop-tunnel` reverse tunnel to a local TailRemote HTTP host (local Host/Origin/key header rewrite).

Build on macOS:

```bash
swiftc -O -swift-version 5 RdevNx.swift -o rdev-client-nx
```

Run:

```bash
RDEV_PASSWORD='<password>' ./rdev-client-nx \
  --server wss://rdev.example.com \
  --id my-mac \
  --local-addr 127.0.0.1:7442 \
  --local-key "$TAILREMOTE_LOCAL_KEY"
```

`--insecure-tls` exists for isolated testing only.
