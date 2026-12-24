#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SOURCE_DIR="$(cd "${SCRIPT_DIR}/../../.." && pwd)"
BINARY=""
VERSION=""
ARCH=""
OUT_DIR="."

usage() {
    cat <<'EOF'
Usage: build-deb.sh --binary <path> --version <ver> [--arch <amd64|arm64>] [--out-dir <dir>] [--source-dir <dir>]
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --binary)
            BINARY="${2:-}"
            shift 2
            ;;
        --version)
            VERSION="${2:-}"
            shift 2
            ;;
        --arch)
            ARCH="${2:-}"
            shift 2
            ;;
        --out-dir)
            OUT_DIR="${2:-}"
            shift 2
            ;;
        --source-dir)
            SOURCE_DIR="${2:-}"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "Error: unknown argument: $1" >&2
            usage >&2
            exit 1
            ;;
    esac
done

if [[ -z "$BINARY" || ! -f "$BINARY" ]]; then
    echo "Error: --binary must point to an existing file." >&2
    exit 1
fi

VERSION="${VERSION#v}"
if [[ -z "$VERSION" || ! "$VERSION" =~ ^[0-9][A-Za-z0-9.+:~-]*$ ]]; then
    echo "Error: --version must be a valid Debian version (got '${VERSION}')." >&2
    exit 1
fi

if [[ -z "$ARCH" ]]; then
    if command -v dpkg >/dev/null 2>&1; then
        ARCH="$(dpkg --print-architecture)"
    else
        case "$(uname -m)" in
            x86_64|amd64) ARCH="amd64" ;;
            aarch64|arm64) ARCH="arm64" ;;
            *)
                echo "Error: unsupported host architecture: $(uname -m)" >&2
                exit 1
                ;;
        esac
    fi
fi

if [[ "$ARCH" != "amd64" && "$ARCH" != "arm64" ]]; then
    echo "Error: --arch must be 'amd64' or 'arm64' (got '${ARCH}')." >&2
    exit 1
fi

if ! command -v dpkg-deb >/dev/null 2>&1; then
    echo "Error: dpkg-deb is required." >&2
    exit 1
fi

if command -v ldd >/dev/null 2>&1; then
    LDD_OUT="$(ldd "$BINARY" 2>&1 || true)"
    if printf '%s\n' "$LDD_OUT" | grep -qiE 'libgtk|libgdk|libQt[0-9]|libwebkit'; then
        echo "Error: unexpected GUI toolkit dependency in ${BINARY}:" >&2
        printf '%s\n' "$LDD_OUT" >&2
        exit 1
    fi
fi

WORK_DIR="$(mktemp -d)"
STAGE_DIR="${WORK_DIR}/pkg"
SHLIB_DIR="${WORK_DIR}/shlib"
trap 'rm -rf "$WORK_DIR"' EXIT
mkdir -p "$STAGE_DIR" "$SHLIB_DIR"

install -Dm755 "$BINARY" "${STAGE_DIR}/usr/bin/tailremote"
if command -v strip >/dev/null 2>&1; then
    strip --strip-all -R .comment -R .note.gnu.gold-version -R .note.ABI-tag \
        "${STAGE_DIR}/usr/bin/tailremote"
fi

install -Dm644 "${SOURCE_DIR}/linux/packaging/tailremote-host.service" \
    "${STAGE_DIR}/usr/lib/systemd/user/tailremote-host.service"
install -Dm755 "${SOURCE_DIR}/linux/packaging/waybar-tailremote.sh" \
    "${STAGE_DIR}/usr/share/tailremote/waybar-tailremote.sh"
install -Dm644 "${SOURCE_DIR}/linux/packaging/tailremote.desktop" \
    "${STAGE_DIR}/usr/share/applications/tailremote.desktop"

install -dm755 "${STAGE_DIR}/usr/share/tailremote/web"
cp -a "${SOURCE_DIR}/web/." "${STAGE_DIR}/usr/share/tailremote/web/"
python3 "${SOURCE_DIR}/scripts/minify-web.py" "${STAGE_DIR}/usr/share/tailremote/web"

install -dm755 "${STAGE_DIR}/usr/share/icons/hicolor/scalable/apps"
ln -s /usr/share/tailremote/web/icon.svg \
    "${STAGE_DIR}/usr/share/icons/hicolor/scalable/apps/tailremote.svg"

install -dm755 "${STAGE_DIR}/usr/share/doc/tailremote"
cat > "${STAGE_DIR}/usr/share/doc/tailremote/copyright" <<'EOF'
Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/
Upstream-Name: tailremote
Source: https://github.com/LewisOrton/tailremote

Files: *
Copyright: 2025-2026 Lewis Orton
License: AGPL-3.0-only
 This program is free software: you can redistribute it and/or modify
 it under the terms of the GNU Affero General Public License version 3
 as published by the Free Software Foundation.
 .
 See https://www.gnu.org/licenses/agpl-3.0.en.html for the full license text.
EOF
chmod 0644 "${STAGE_DIR}/usr/share/doc/tailremote/copyright"

INSTALLED_SIZE="$(du -sk "${STAGE_DIR}" | awk '{print $1}')"

DLOPEN_DEPENDS="curl, libcurl4t64 | libcurl4, libwayland-cursor0, libxkbcommon0, libcairo2, libpango-1.0-0, libpangocairo-1.0-0"
SHLIBS_DEPENDS=""
if command -v dpkg-shlibdeps >/dev/null 2>&1; then
    mkdir -p "${SHLIB_DIR}/debian"
    cat > "${SHLIB_DIR}/debian/control" <<EOF
Source: tailremote

Package: tailremote
Architecture: ${ARCH}
EOF
    SHLIBS_OUT="$(cd "$SHLIB_DIR" && dpkg-shlibdeps -O "${STAGE_DIR}/usr/bin/tailremote" 2>/dev/null || true)"
    SHLIBS_DEPENDS="$(printf '%s\n' "$SHLIBS_OUT" | sed -n 's/^shlibs:Depends=//p' | head -n 1)"
fi

if [[ -n "$SHLIBS_DEPENDS" ]]; then
    DEPENDS="${SHLIBS_DEPENDS}, ${DLOPEN_DEPENDS}"
else
    DEPENDS="libc6, libssl3t64 | libssl3, libwayland-client0, libpipewire-0.3-0t64 | libpipewire-0.3-0, libsystemd0, libei1, libx11-6, libxext6, libxtst6, libxrandr2, libxfixes3, libxdamage1, ${DLOPEN_DEPENDS}"
fi

if [[ "$ARCH" == "amd64" ]]; then
    RECOMMENDS="libva2, libva-drm2, mesa-va-drivers, intel-media-va-driver, libx264-164 | libx264-163 | libopenh264-7, xdg-desktop-portal, wl-clipboard"
else
    RECOMMENDS="libva2, libva-drm2, mesa-va-drivers, libx264-164 | libx264-163 | libopenh264-7, xdg-desktop-portal, wl-clipboard"
fi

install -dm755 "${STAGE_DIR}/DEBIAN"
cat > "${STAGE_DIR}/DEBIAN/control" <<EOF
Package: tailremote
Version: ${VERSION}
Section: net
Priority: optional
Architecture: ${ARCH}
Maintainer: Lewis Orton <hello@lewiso.com>
Homepage: https://tailremote.com
Installed-Size: ${INSTALLED_SIZE}
Depends: ${DEPENDS}
Recommends: ${RECOMMENDS}
Suggests: tailscale, libnotify-bin
Description: Native Wayland remote desktop host over Tailscale
 Pure-C11 remote desktop host for Wayland (GNOME, KDE, Hyprland, Sway, Omarchy)
 with hardware-accelerated video encoding and WebRTC streaming.
EOF
chmod 0644 "${STAGE_DIR}/DEBIAN/control"

cat > "${STAGE_DIR}/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e

if [ "$1" = "configure" ]; then
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database -q /usr/share/applications || true
    fi
    if command -v gtk-update-icon-cache >/dev/null 2>&1; then
        gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
    fi
fi
EOF
chmod 0755 "${STAGE_DIR}/DEBIAN/postinst"

cat > "${STAGE_DIR}/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -e

if [ "$1" = "remove" ] || [ "$1" = "purge" ]; then
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database -q /usr/share/applications || true
    fi
    if command -v gtk-update-icon-cache >/dev/null 2>&1; then
        gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
    fi
fi
EOF
chmod 0755 "${STAGE_DIR}/DEBIAN/postrm"

mkdir -p "$OUT_DIR"
DEB_PATH="${OUT_DIR}/tailremote_${VERSION}_${ARCH}.deb"
dpkg-deb --build --root-owner-group -Zxz -z9 -Sextreme "$STAGE_DIR" "$DEB_PATH"

DEB_BYTES="$(wc -c < "$DEB_PATH" | tr -d ' ')"
echo "Built ${DEB_PATH} (${DEB_BYTES} bytes)"
