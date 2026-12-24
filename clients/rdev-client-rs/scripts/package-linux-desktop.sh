#!/usr/bin/env bash
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
CRATE_DIR="$ROOT/clients/rdev-client-rs"
DISTRO=${1:-${RDEV_GPU_LINUX_DISTRO:-linux}}
TARGET=${RDEV_GPU_TARGET:-x86_64-unknown-linux-gnu}
ARCH=${RDEV_GPU_ARCH:-$(uname -m)}
ASSET=${RDEV_GPU_ASSET:-rdev-client-rs-${DISTRO}-${ARCH}}
DIST_DIR=${RDEV_GPU_DIST:-$CRATE_DIR/dist/$ASSET}
FEATURES=${RDEV_GPU_FEATURES:-embedded-rdev-desktop}
RUST_TOOLCHAIN=${RDEV_GPU_RUST_TOOLCHAIN:-stable}
PROXY=${RDEV_GPU_PROXY:-${HTTPS_PROXY:-${https_proxy:-}}}
APT_MIRROR=${RDEV_GPU_APT_MIRROR:-}
CARGO_REGISTRY=${RDEV_GPU_CARGO_REGISTRY:-}
RUSTUP_DIST_SERVER=${RDEV_GPU_RUSTUP_DIST_SERVER:-}
RUSTUP_UPDATE_ROOT=${RDEV_GPU_RUSTUP_UPDATE_ROOT:-}
export CARGO_HOME=${CARGO_HOME:-$HOME/.cargo}
export RUSTUP_HOME=${RUSTUP_HOME:-$HOME/.rustup}
export PATH="$CARGO_HOME/bin:$PATH"
case "$DISTRO" in
  centos7|centos8)
    export RDEV_DISABLE_ASM=${RDEV_DISABLE_ASM:-y}
    # GCC < 9 lacks _mm_loadu_si64 used by opusic-sys AVX2 SIMD code.
    cat > /tmp/rdev_gcc8_mm_shim.h <<'EOF'
#if !defined(__ASSEMBLER__) && defined(OPUS_BUILD) && defined(__GNUC__) && !defined(__clang__) && __GNUC__ < 9 && (defined(__x86_64__) || defined(__i386__))
#define _mm_loadu_si64(p) _mm_loadl_epi64((const __m128i *)(p))
#endif
EOF
    export CFLAGS="${CFLAGS:+$CFLAGS }-include /tmp/rdev_gcc8_mm_shim.h"
    ;;
esac

apply_proxy() {
  [ -n "$PROXY" ] || return 0
  export http_proxy="$PROXY"
  export https_proxy="$PROXY"
  export all_proxy="$PROXY"
  export HTTP_PROXY="$PROXY"
  export HTTPS_PROXY="$PROXY"
  export ALL_PROXY="$PROXY"
  export CARGO_HTTP_PROXY="$PROXY"
  export GIT_CONFIG_COUNT=1
  export GIT_CONFIG_KEY_0=http.proxy
  export GIT_CONFIG_VALUE_0="$PROXY"
  echo "Using build proxy: $PROXY" >&2
}

install_debian_deps() {
  export DEBIAN_FRONTEND=noninteractive
  if [ -n "$APT_MIRROR" ] && [ -d /etc/apt ]; then
    . /etc/os-release
    codename=${VERSION_CODENAME:-}
    if [ -n "$codename" ] && [ "${ID:-}" = "ubuntu" ]; then
      cat > /etc/apt/sources.list <<EOF
deb $APT_MIRROR $codename main restricted universe multiverse
deb $APT_MIRROR $codename-updates main restricted universe multiverse
deb $APT_MIRROR $codename-backports main restricted universe multiverse
deb $APT_MIRROR $codename-security main restricted universe multiverse
EOF
    fi
  fi
  pipewire_deps=""
  case ",$FEATURES," in
    *embedded-rdev-desktop-wayland*|*rdev-desktop/pipewire*|*,pipewire,*)
      pipewire_deps="libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev gstreamer1.0-pipewire gstreamer1.0-plugins-base gstreamer1.0-plugins-good pipewire xdg-desktop-portal"
      ;;
  esac
  apt-get update
  # Mirror pools occasionally lag their own indexes (404 on a freshly published
  # candidate). Retry once without upgrades so stale-but-installed build deps
  # don't wedge the whole build; genuinely missing packages still hard-fail.
  apt-get install -y --no-install-recommends \
    ca-certificates curl git build-essential pkg-config nasm yasm python3 make \
    autoconf automake libtool \
    libx11-dev libx11-xcb-dev libxext-dev libxrandr-dev libxfixes-dev libxcomposite-dev libxi-dev libxtst-dev libxv-dev libxkbcommon-dev \
    libxcb1-dev libxcb-dri3-dev libdrm-dev libepoxy-dev libdbus-1-dev \
    $pipewire_deps \
    || apt-get install -y --no-install-recommends --no-upgrade \
    ca-certificates curl git build-essential pkg-config nasm yasm python3 make \
    autoconf automake libtool \
    libx11-dev libx11-xcb-dev libxext-dev libxrandr-dev libxfixes-dev libxcomposite-dev libxi-dev libxtst-dev libxv-dev libxkbcommon-dev \
    libxcb1-dev libxcb-dri3-dev libdrm-dev libepoxy-dev libdbus-1-dev \
    $pipewire_deps
  rm -rf /var/lib/apt/lists/*
}

install_rhel_deps() {
  asm_deps="nasm yasm"
  if [ "${RDEV_DISABLE_ASM:-n}" = "y" ]; then
    asm_deps=""
  else
    case "$(uname -m)" in
      aarch64|arm64) asm_deps="" ;;
    esac
  fi
  if [ -f /etc/centos-release ] && grep -q ' 7\.' /etc/centos-release; then
    sed -i 's|^mirrorlist=|#mirrorlist=|g; s|^#baseurl=http://mirror.centos.org/centos/$releasever|baseurl=http://vault.centos.org/7.9.2009|g' /etc/yum.repos.d/CentOS-*.repo || true
    yum install -y centos-release-scl epel-release || true
    rm -f /etc/yum.repos.d/CentOS-SCLo-*.repo
    cat > /etc/yum.repos.d/CentOS-SCLo-sclo.repo <<'EOF'
[centos-sclo-sclo]
name=CentOS-7 - SCLo sclo
baseurl=https://vault.centos.org/7.9.2009/sclo/$basearch/sclo/
gpgcheck=1
enabled=1
gpgkey=file:///etc/pki/rpm-gpg/RPM-GPG-KEY-CentOS-SIG-SCLo
EOF
    cat > /etc/yum.repos.d/CentOS-SCLo-rh.repo <<'EOF'
[centos-sclo-rh]
name=CentOS-7 - SCLo rh
baseurl=https://vault.centos.org/7.9.2009/sclo/$basearch/rh/
gpgcheck=1
enabled=1
gpgkey=file:///etc/pki/rpm-gpg/RPM-GPG-KEY-CentOS-SIG-SCLo
EOF
    yum install -y devtoolset-10-gcc devtoolset-10-gcc-c++ devtoolset-10-binutils || true
  else
    yum install -y epel-release || true
  fi
  yum install -y \
    ca-certificates curl git make pkgconfig python3 \
    autoconf automake libtool \
    gcc gcc-c++ clang \
    $asm_deps \
    libX11-devel libxcb-devel libXext-devel libXrandr-devel libXfixes-devel libXcomposite-devel libXi-devel libXtst-devel libXv-devel \
    libdrm-devel libepoxy-devel dbus-devel
  yum clean all || true
}

install_alpine_deps() {
  apk add --no-cache \
    bash ca-certificates curl git build-base pkgconf nasm yasm python3 make \
    autoconf automake libtool \
    libx11-dev libxcb-dev libxext-dev libxrandr-dev libxfixes-dev libxcomposite-dev libxi-dev libxtst-dev libxv-dev \
    libdrm-dev libepoxy-dev dbus-dev
}

install_arch_deps() {
  pacman -Syu --noconfirm --needed \
    base-devel ca-certificates curl git pkgconf nasm yasm python make \
    autoconf automake libtool \
    libx11 libxext libxrandr libxfixes libxcomposite libxi libxtst libxv \
    libdrm libepoxy dbus
}

install_deps() {
  if command -v apt-get >/dev/null 2>&1; then
    install_debian_deps
  elif command -v yum >/dev/null 2>&1; then
    install_rhel_deps
  elif command -v dnf >/dev/null 2>&1; then
    dnf install -y epel-release || true
    asm_deps="nasm yasm"
    if [ "${RDEV_DISABLE_ASM:-n}" = "y" ]; then
      asm_deps=""
    else
      case "$(uname -m)" in
        aarch64|arm64) asm_deps="" ;;
      esac
    fi
    dnf install -y \
      ca-certificates curl git make pkgconf-pkg-config python3 \
      autoconf automake libtool \
      gcc gcc-c++ clang \
      $asm_deps \
      libX11-devel libxcb-devel libXext-devel libXrandr-devel libXfixes-devel libXcomposite-devel libXi-devel libXtst-devel libXv-devel \
      libdrm-devel libepoxy-devel dbus-devel
    dnf clean all || true
  elif command -v apk >/dev/null 2>&1; then
    install_alpine_deps
  elif command -v pacman >/dev/null 2>&1; then
    install_arch_deps
  else
    echo "unsupported package manager" >&2
    exit 1
  fi
}

configure_cargo_mirror() {
  [ -n "$CARGO_REGISTRY" ] || return 0
  mkdir -p "${CARGO_HOME:-$HOME/.cargo}"
  cat > "${CARGO_HOME:-$HOME/.cargo}/config.toml" <<EOF
[source.crates-io]
replace-with = "rdev-mirror"

[source.rdev-mirror]
registry = "$CARGO_REGISTRY"
EOF
}

ensure_rust() {
  [ -n "$RUSTUP_DIST_SERVER" ] && export RUSTUP_DIST_SERVER
  [ -n "$RUSTUP_UPDATE_ROOT" ] && export RUSTUP_UPDATE_ROOT
  if command -v cargo >/dev/null 2>&1 && command -v rustc >/dev/null 2>&1; then
    rustup target add "$TARGET" >/dev/null 2>&1 || true
    configure_cargo_mirror
    return
  fi
  curl -fSL --retry 5 --retry-delay 5 https://sh.rustup.rs -o /tmp/rustup-init.sh
  sh /tmp/rustup-init.sh -y --profile minimal --default-toolchain "$RUST_TOOLCHAIN" --target "$TARGET"
  # shellcheck source=/dev/null
  . "${CARGO_HOME:-$HOME/.cargo}/env"
  configure_cargo_mirror
}

activate_legacy_toolchain() {
  set +u
  if [ -f /opt/rh/devtoolset-10/enable ]; then
    # shellcheck source=/dev/null
    . /opt/rh/devtoolset-10/enable
  elif [ -f /opt/rh/devtoolset-9/enable ]; then
    # shellcheck source=/dev/null
    . /opt/rh/devtoolset-9/enable
  fi
  set -u
}

apply_proxy

if [ "${RDEV_GPU_INSTALL_DEPS:-auto}" != "n" ]; then
  if [ "$(id -u)" -eq 0 ]; then
    install_deps
  else
    echo "Skipping system dependency installation because the current user is not root." >&2
    echo "Install X11/DRM/DBus/pkg-config/nasm/yasm build dependencies first, or run in the CI container matrix." >&2
  fi
fi
if [ "$(id -u)" -eq 0 ] && ! pkg-config --exists libpulse opus 2>/dev/null; then
  if command -v apt-get >/dev/null 2>&1; then
    export DEBIAN_FRONTEND=noninteractive
    apt-get update
    apt-get install -y --no-install-recommends libpulse-dev libopus-dev cmake \
      || apt-get install -y --no-install-recommends --no-upgrade libpulse-dev libopus-dev cmake
    rm -rf /var/lib/apt/lists/*
  elif command -v dnf >/dev/null 2>&1; then
    dnf install -y pulseaudio-libs-devel opus-devel cmake
    dnf clean all || true
  elif command -v yum >/dev/null 2>&1; then
    yum install -y pulseaudio-libs-devel opus-devel cmake3 \
      || yum install -y pulseaudio-libs-devel opus-devel cmake
    if command -v cmake3 >/dev/null 2>&1; then
      ln -sf "$(command -v cmake3)" /usr/local/bin/cmake
      export CMAKE="$(command -v cmake3)"
    fi
    yum clean all || true
  elif command -v apk >/dev/null 2>&1; then
    apk add --no-cache pulseaudio-dev opus-dev cmake
  elif command -v pacman >/dev/null 2>&1; then
    pacman -Syu --noconfirm --needed libpulse opus cmake
  fi
fi
ensure_rust
activate_legacy_toolchain

build_suffix=$(printf '%s-%s-%s' "$DISTRO" "$ARCH" "$TARGET" | tr -c 'A-Za-z0-9_.-' '_')
export CARGO_TARGET_DIR=${CARGO_TARGET_DIR:-$CRATE_DIR/target/linux-package-$build_suffix}
export RDEV_DESKTOP_DIST_SUFFIX=${RDEV_DESKTOP_DIST_SUFFIX:-$build_suffix}

git config --global --add safe.directory '*' >/dev/null 2>&1 || true

export CARGO_NET_RETRY=${CARGO_NET_RETRY:-5}
export ENABLE_VAAPI=${ENABLE_VAAPI:-n}
export ENABLE_NVENC=${ENABLE_NVENC:-n}
export ENABLE_VULKAN_VIDEO=${ENABLE_VULKAN_VIDEO:-n}
export TMPDIR=${TMPDIR:-/tmp}

rm -rf "$DIST_DIR"
mkdir -p "$DIST_DIR"

EXTRA_CARGO_ARGS=()
case "$DISTRO" in
  centos7*)
    # CentOS 7 ships glibc 2.17 without memfd_create required by cpui_render.
    EXTRA_CARGO_ARGS+=(--no-default-features)
    ;;
esac

cargo build \
  --release \
  --manifest-path "$CRATE_DIR/Cargo.toml" \
  "${EXTRA_CARGO_ARGS[@]}" \
  --features "$FEATURES" \
  --target "$TARGET"

cp "$CARGO_TARGET_DIR/$TARGET/release/rdev-client-rs" "$DIST_DIR/rdev-client-rs"
chmod +x "$DIST_DIR/rdev-client-rs"
"$DIST_DIR/rdev-client-rs" --version > "$DIST_DIR/VERSION.txt"
{
  echo "asset=$ASSET"
  echo "target=$TARGET"
  echo "distro=$DISTRO"
  echo "arch=$ARCH"
  echo "features=$FEATURES"
  echo "cargo_target_dir=$CARGO_TARGET_DIR"
  echo "native_dist_suffix=$RDEV_DESKTOP_DIST_SUFFIX"
  echo "enable_vaapi=$ENABLE_VAAPI"
  echo "enable_nvenc=$ENABLE_NVENC"
  if command -v ldd >/dev/null 2>&1; then
    echo
    echo "ldd:"
    ldd "$DIST_DIR/rdev-client-rs" || true
  fi
} > "$DIST_DIR/BUILD_INFO.txt"

echo "$DIST_DIR"
