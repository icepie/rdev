# rdev-client-nx (Windows adapter)

Windows RDev adapter implemented on top of TailRemote's Windows tree.

Implemented:

- RDev device registration, identity persistence and reconnect.
- `/native-desktop-tunnel` reverse tunnel to TailRemote's local HTTP host.
- Terminal sessions via ConPTY on Windows (Wine falls back to a pipe-backed PTY because Wine's `CreatePseudoConsole` is a stub).
- File manager: list, mkdir, create, delete/recursive delete, rename, resumable upload with SHA-256 verification, ranged download.

## Build with MinGW

```bash
cmake -S clients/rdev-native/windows/rdev_nx -B /tmp/rdev-nx-win-build -G Ninja \
  -DCMAKE_SYSTEM_NAME=Windows \
  -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++ \
  -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/rdev-nx-win-build -j 4
```

## Run under Wine

```bash
wine /tmp/rdev-nx-win-build/rdev-client-nx.exe \
  --server ws://127.0.0.1:8080 \
  --id native-win \
  --local-addr 127.0.0.1:7442 \
  --local-key "$TAILREMOTE_LOCAL_KEY"
```

The Windows build is CLI-only. GUI, panel, installer and GUI packaging sources have been removed.
The adapter connects to an existing local TailRemote HTTP host for the native desktop tunnel.
