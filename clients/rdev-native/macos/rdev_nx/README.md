# NX on macOS

Build the RDev adapter on macOS with the Go version from `go.mod` and Xcode command-line tools. The adapter uses the Go archive for QUIC, device identity and monitoring. Run from the repository root.

```bash
build_dir="$(mktemp -d)"
version="$(git describe --tags --match 'v[0-9]*' --abbrev=0)"
printf 'let VERSION = "%s"\n' "${version#v}" > "$build_dir/Version.swift"
cp clients/rdev-native/macos/rdev_nx/RdevNx.swift "$build_dir/main.swift"
go build -trimpath -buildmode=c-archive -o "$build_dir/nxquic.a" ./clients/rdev-native/quic
swiftc -O -swift-version 5 -D RDEV_RELEASE -import-objc-header clients/rdev-native/quic/nx.h \
  "$build_dir/main.swift" "$build_dir/Version.swift" "$build_dir/nxquic.a" \
  -o "$build_dir/rdev-client-nx"
```

Build the native desktop host with `clients/rdev-native/macos/build.sh`. Start the resulting host executable directly in the signed-in user's graphical session with `--rdev-host` and grant it Screen Recording and Accessibility permission. Start the adapter from the extracted directory with the RDev endpoint and device password. If the local host requires a key, set `NX_LOCAL_KEY` to the host's key.

```bash
"$build_dir/rdev-client-nx" --server wss://rdev.example.com
# In another terminal, start the host executable built by build.sh.
./.build/nx-host --rdev-host
```

Use `RDEV_PASSWORD` for the RDev device password and `--local-addr` to override the default local host address `127.0.0.1:17581`. Open the desktop from the RDev dashboard. [Integration specification](../../RDEV_INTEGRATION.md)
