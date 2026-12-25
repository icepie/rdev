# NX on Windows

The RDev adapter handles registration, file operations, Windows ConPTY and the QUIC paths. The desktop host captures the interactive session and exposes the local desktop API for the adapter. Both executables run directly from the extracted directory without installation.

## Build the adapter with MinGW

Run from the repository root with Go, CMake, Ninja and a MinGW C/C++ toolchain.

```bash
cmake -S clients/rdev-native/windows/rdev_nx -B build/nx-win -G Ninja \
  -DCMAKE_SYSTEM_NAME=Windows \
  -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc \
  -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++ \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build/nx-win --target rdev-client-nx
```

## Build and run the desktop host

From the repository root in a Visual Studio Developer PowerShell, with a Windows SDK and the TailRTC build dependencies, build the host separately.

```powershell
cmake -S clients/rdev-native/windows/host/nx_host -B build/nx-win-host -A x64
cmake --build build/nx-win-host --config Release --target rdev-client-nx-host
```

Run `rdev-client-nx-host.exe` in the signed-in user's desktop session, then start `rdev-client-nx.exe --server wss://rdev.example.com`. Use `RDEV_PASSWORD` for the RDev device password and `NX_LOCAL_KEY` for a configured local host key. The adapter uses `127.0.0.1:17581` by default and accepts a `--local-addr` override. Open the desktop from the RDev dashboard. [Integration specification](../../RDEV_INTEGRATION.md)
