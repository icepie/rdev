#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TAILRTC_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
CONFIG_FILE="$TAILRTC_DIR/third_party/mbedtls_tailrtc_config.h"
APPLE_ALT_DIR="$TAILRTC_DIR/third_party/apple_alt"

MBEDTLS_VERSION="3.6.4"
MBEDTLS_TARBALL="mbedtls-${MBEDTLS_VERSION}.tar.bz2"
MBEDTLS_URL="https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-${MBEDTLS_VERSION}/${MBEDTLS_TARBALL}"
MBEDTLS_SHA256="ec35b18a6c593cf98c3e30db8b98ff93e8940a8c4e690e66b41dfc011d678110"

DEPS_DIR="${TAILRTC_DEPS_DIR:-$TAILRTC_DIR/.deps}"
CACHE_DIR="$DEPS_DIR/cache"
SRC_PARENT="$DEPS_DIR/src"
SRC_DIR="$SRC_PARENT/mbedtls-${MBEDTLS_VERSION}"
BUILD_DIR="$DEPS_DIR/build-mbedtls-${MBEDTLS_VERSION}"
BUILD_SRV_DIR="$DEPS_DIR/build-mbedtls-srv-${MBEDTLS_VERSION}"
INSTALL_DIR="${TAILRTC_MBEDTLS_PREFIX:-$DEPS_DIR/mbedtls-min}"
STAMP_FILE="$INSTALL_DIR/.tailrtc-mbedtls-stamp"

OSX_DEPLOYMENT_TARGET="${MACOSX_DEPLOYMENT_TARGET:-13.0}"
TARGET_ARCH="${ARCH:-$(uname -m)}"

sha256_file() {
    if command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$1" | awk '{print $1}'
    elif command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    else
        echo "Error: neither shasum nor sha256sum found in PATH." >&2
        exit 1
    fi
}

if [[ ! -f "$CONFIG_FILE" ]]; then
    echo "Error: missing Mbed TLS config at $CONFIG_FILE" >&2
    exit 1
fi

CONFIG_HASH="$(sha256_file "$CONFIG_FILE")"
ALT_HASH="none"
if [[ "$(uname -s)" == "Darwin" && -d "$APPLE_ALT_DIR" ]]; then
    ALT_HASH=""
    for alt_h in "$APPLE_ALT_DIR"/*.h; do
        [[ -f "$alt_h" ]] || continue
        ALT_HASH+="$(basename "$alt_h"):$(sha256_file "$alt_h"),"
    done
fi
SCRIPT_HASH="$(sha256_file "$SCRIPT_DIR/build_mbedtls_min.sh")"
ARCH_ID="$(uname -s)-${TARGET_ARCH}-macos${OSX_DEPLOYMENT_TARGET}"
EXPECTED_STAMP="${MBEDTLS_VERSION}:${MBEDTLS_SHA256}:${CONFIG_HASH}:${ALT_HASH}:${SCRIPT_HASH}:${ARCH_ID}"

if [[ -f "$INSTALL_DIR/lib/libmbedtls.a" && \
      -f "$INSTALL_DIR/lib/libmbedtls_srv.a" && \
      -f "$INSTALL_DIR/lib/libmbedx509.a" && \
      -f "$INSTALL_DIR/lib/libmbedcrypto.a" && \
      -f "$INSTALL_DIR/include/mbedtls/build_info.h" && \
      -f "$STAMP_FILE" && \
      "$(cat "$STAMP_FILE")" == "$EXPECTED_STAMP" ]]; then
    echo "Minimal Mbed TLS ${MBEDTLS_VERSION} is already up to date at $INSTALL_DIR"
    exit 0
fi

if ! command -v cmake >/dev/null 2>&1; then
    echo "Error: cmake is required to build minimal Mbed TLS." >&2
    exit 1
fi

mkdir -p "$CACHE_DIR" "$SRC_PARENT"

TARBALL_PATH="$CACHE_DIR/$MBEDTLS_TARBALL"
if [[ -f "$TARBALL_PATH" ]]; then
    ACTUAL_SHA="$(sha256_file "$TARBALL_PATH")"
    if [[ "$ACTUAL_SHA" != "$MBEDTLS_SHA256" ]]; then
        echo "Cached tarball checksum mismatch; re-downloading..." >&2
        rm -f "$TARBALL_PATH"
    fi
fi

if [[ ! -f "$TARBALL_PATH" ]]; then
    echo "Downloading Mbed TLS ${MBEDTLS_VERSION}..."
    TMP_TARBALL="${TARBALL_PATH}.tmp.$$"
    curl -fsSL --retry 3 --retry-delay 2 -o "$TMP_TARBALL" "$MBEDTLS_URL"
    ACTUAL_SHA="$(sha256_file "$TMP_TARBALL")"
    if [[ "$ACTUAL_SHA" != "$MBEDTLS_SHA256" ]]; then
        rm -f "$TMP_TARBALL"
        echo "Error: SHA-256 mismatch for $MBEDTLS_TARBALL (expected $MBEDTLS_SHA256, got $ACTUAL_SHA)" >&2
        exit 1
    fi
    mv "$TMP_TARBALL" "$TARBALL_PATH"
fi

rm -rf "$SRC_DIR" "$BUILD_DIR" "$BUILD_SRV_DIR"
tar -xjf "$TARBALL_PATH" -C "$SRC_PARENT"

# Replace the default config header so installed headers match the compiled static libraries
# without requiring consumers (CMakeLists.txt / Package.swift) to pass -DMBEDTLS_CONFIG_FILE.
cp "$CONFIG_FILE" "$SRC_DIR/include/mbedtls/mbedtls_config.h"
if [[ "$(uname -s)" == "Darwin" && -d "$APPLE_ALT_DIR" ]]; then
    cp "$APPLE_ALT_DIR"/*.h "$SRC_DIR/include/mbedtls/"
fi

OPT_FLAG="-Os"
if "${CC:-cc}" -Oz -x c -c /dev/null -o /dev/null >/dev/null 2>&1; then
    OPT_FLAG="-Oz"
fi
C_FLAGS="${OPT_FLAG} -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -fvisibility=hidden -DNDEBUG"
EXTRA_CMAKE_ARGS=()
if [[ "$(uname -s)" == "Darwin" ]]; then
    C_FLAGS+=" -flto=thin"
    EXTRA_CMAKE_ARGS+=(-DCMAKE_OSX_DEPLOYMENT_TARGET="$OSX_DEPLOYMENT_TARGET" -DCMAKE_OSX_ARCHITECTURES="$TARGET_ARCH")
elif [[ "$(uname -s)" == "Linux" ]]; then
    C_FLAGS+=" -fno-exceptions -fomit-frame-pointer -fno-ident -fmerge-all-constants"
fi
CMAKE_ARGS=(
    -S "$SRC_DIR"
    -B "$BUILD_DIR"
    -DCMAKE_BUILD_TYPE=MinSizeRel
    -DCMAKE_INSTALL_PREFIX="$INSTALL_DIR"
    -DCMAKE_C_FLAGS="$C_FLAGS"
    -DMBEDTLS_CONFIG_FILE="$CONFIG_FILE"
    -DENABLE_TESTING=OFF
    -DENABLE_PROGRAMS=OFF
    -DUSE_STATIC_MBEDTLS_LIBRARY=ON
    -DUSE_SHARED_MBEDTLS_LIBRARY=OFF
    -DMBEDTLS_FATAL_WARNINGS=OFF
    "${EXTRA_CMAKE_ARGS[@]}"
)

echo "Configuring minimal Mbed TLS ${MBEDTLS_VERSION}..."
cmake "${CMAKE_ARGS[@]}"

JOBS="$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)"
echo "Building minimal Mbed TLS ${MBEDTLS_VERSION} (${JOBS} jobs)..."
cmake --build "$BUILD_DIR" --parallel "$JOBS"

rm -rf "$INSTALL_DIR"
cmake --install "$BUILD_DIR"

# Build DTLS-server-only libmbedtls_srv.a (omits MBEDTLS_SSL_CLI_C for release Host binary)
C_FLAGS_SRV="$C_FLAGS -DTAILRTC_DTLS_SERVER_ONLY=1"
CMAKE_ARGS_SRV=(
    -S "$SRC_DIR"
    -B "$BUILD_SRV_DIR"
    -DCMAKE_BUILD_TYPE=MinSizeRel
    -DCMAKE_INSTALL_PREFIX="$INSTALL_DIR"
    -DCMAKE_C_FLAGS="$C_FLAGS_SRV"
    -DMBEDTLS_CONFIG_FILE="$CONFIG_FILE"
    -DENABLE_TESTING=OFF
    -DENABLE_PROGRAMS=OFF
    -DUSE_STATIC_MBEDTLS_LIBRARY=ON
    -DUSE_SHARED_MBEDTLS_LIBRARY=OFF
    -DMBEDTLS_FATAL_WARNINGS=OFF
    "${EXTRA_CMAKE_ARGS[@]}"
)
echo "Configuring DTLS-server-only Mbed TLS ${MBEDTLS_VERSION}..."
cmake "${CMAKE_ARGS_SRV[@]}"
echo "Building DTLS-server-only libmbedtls_srv.a (${JOBS} jobs)..."
cmake --build "$BUILD_SRV_DIR" --target mbedtls --parallel "$JOBS"
cp "$BUILD_SRV_DIR/library/libmbedtls.a" "$INSTALL_DIR/lib/libmbedtls_srv.a"

# Ensure the installed mbedtls_config.h and ALT headers match our minimal config
cp "$CONFIG_FILE" "$INSTALL_DIR/include/mbedtls/mbedtls_config.h"
if [[ "$(uname -s)" == "Darwin" && -d "$APPLE_ALT_DIR" ]]; then
    cp "$APPLE_ALT_DIR"/*.h "$INSTALL_DIR/include/mbedtls/"
fi

printf '%s\n' "$EXPECTED_STAMP" > "$STAMP_FILE"
rm -rf "$BUILD_DIR" "$BUILD_SRV_DIR"

echo "Installed minimal Mbed TLS ${MBEDTLS_VERSION} to $INSTALL_DIR:"
ls -lh "$INSTALL_DIR/lib/libmbed"*.a
