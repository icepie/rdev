#!/bin/bash
set -eu
cd "$(dirname "$0")"

configuration=${CONFIGURATION:-release}
ui_test=${TAILREMOTE_UI_TEST:-0}
for arg in "$@"; do
    case "$arg" in
        --release) configuration=release ;;
        --debug) configuration=debug ;;
        --ui-test) ui_test=1 ;;
        *)
            echo "Unknown argument: $arg" >&2
            exit 2
            ;;
    esac
done
sdk_version=$(xcrun --show-sdk-version)
arch=${ARCH:-$(uname -m)}
build_flags=(
  -Xlinker -platform_version -Xlinker macos -Xlinker 13.0 -Xlinker "$sdk_version"
)
if [[ "$configuration" == "release" ]]; then
    export TAILRTC_DTLS_SERVER_ONLY=1
    build_flags+=(-Xswiftc -DTAILREMOTE_RELEASE_APP -Xswiftc -Osize -Xswiftc -whole-module-optimization -Xswiftc -Xfrontend -Xswiftc -enable-single-module-llvm-emission -Xswiftc -Xfrontend -Xswiftc -disable-reflection-metadata -Xswiftc -Xfrontend -Xswiftc -disable-async-frame-push-pop-metadata -Xswiftc -enforce-exclusivity=unchecked -Xcc -Oz -Xcc -flto=thin -Xcc -ffunction-sections -Xcc -fdata-sections -Xcc -fno-unwind-tables -Xcc -fno-asynchronous-unwind-tables -Xlinker -dead_strip -Xlinker -dead_strip_dylibs -Xlinker -no_exported_symbols -Xlinker -no_function_starts -Xlinker -no_compact_unwind -Xlinker -merge_zero_fill_sections)
    if [[ "$ui_test" == "1" ]]; then
        build_flags+=(-Xswiftc -DTAILREMOTE_UI_TEST)
    fi
    swift_frontend_help="$(swiftc -frontend -help-hidden 2>/dev/null || true)"
    for flag in \
        -internalize-at-link \
        -disable-concrete-type-metadata-mangled-name-accessors \
        -disable-reflection-names \
        -disable-generic-metadata-prespecialization \
        -experimental-hermetic-seal-at-link \
        -disable-preallocated-instantiation-caches \
        -disable-cond-fail-message-annotation \
        -mergeable-traps \
        -disable-async-frame-pointer-all; do
        if grep -Eq -- "(^|[[:space:]])${flag}([[:space:]]|$)" <<< "$swift_frontend_help"; then
            build_flags+=(-Xswiftc -Xfrontend -Xswiftc "$flag")
        fi
    done
    if grep -Eq -- '(^|[[:space:]])-sil-inline-caller-benefit-reduction-factor([[:space:]]|$)' <<< "$swift_frontend_help"; then
        build_flags+=(-Xswiftc -Xfrontend -Xswiftc -sil-inline-caller-benefit-reduction-factor -Xswiftc -Xfrontend -Xswiftc 4)
    fi
    swift_llvm_help="$(swiftc -frontend -Xllvm -help-hidden -parse-stdlib -c - </dev/null 2>&1 || true)"
    if grep -Eq -- '(^|[[:space:]])-{1,2}enable-machine-outliner=' <<< "$swift_llvm_help"; then
        build_flags+=(-Xswiftc -Xllvm -Xswiftc -enable-machine-outliner=never)
    fi
    ld_probe_dir=$(mktemp -d)
    if printf 'int main(void){return 0;}\n' > "$ld_probe_dir/p.c" \
        && xcrun clang -arch "$arch" -flto=thin -c "$ld_probe_dir/p.c" -o "$ld_probe_dir/p.o" 2>/dev/null; then
        if xcrun clang -arch "$arch" -mllvm -enable-machine-outliner=never -c "$ld_probe_dir/p.c" -o "$ld_probe_dir/p_c.o" 2>/dev/null; then
            build_flags+=(-Xcc -mllvm -Xcc -enable-machine-outliner=never)
        fi
        for ld_flag in -objc_relative_method_lists -no_eh_labels; do
            if xcrun clang -arch "$arch" -flto=thin -Wl,"$ld_flag" "$ld_probe_dir/p.o" -o "$ld_probe_dir/p" 2>/dev/null; then
                build_flags+=(-Xlinker "$ld_flag")
            fi
        done
        for mllvm_flag in -enable-machine-outliner=never -inline-threshold=5; do
            if xcrun clang -arch "$arch" -flto=thin -Wl,-mllvm,"$mllvm_flag" "$ld_probe_dir/p.o" -o "$ld_probe_dir/p" 2>/dev/null; then
                build_flags+=(-Xlinker -mllvm -Xlinker "$mllvm_flag")
            fi
        done
    fi
    rm -rf "$ld_probe_dir"
fi
export TAILREMOTE_SKIP_WEBRTC=1
swift build -c "$configuration" --arch "$arch" --product NX "${build_flags[@]}"
products=$(swift build -c "$configuration" --arch "$arch" --show-bin-path)
app="$PWD/.build/NX.app"

rm -rf "$app/Contents/Frameworks"
mkdir -p "$app/Contents/"{MacOS,Resources,Library/LaunchDaemons}
cp Packaging/Info.plist "$app/Contents/Info.plist"
rm -f "$app/Contents/Resources/Assets.car"
cp Packaging/NX.icns "$app/Contents/Resources/"
cp Packaging/cn.rdev.nx.daemon.plist "$app/Contents/Library/LaunchDaemons/"
cp "$products/NX" "$app/Contents/MacOS/"
# The NX flow is portable. Keep a directly executable host beside the bundle.
cp "$products/NX" "$PWD/.build/nx-host"
chmod +x "$PWD/.build/nx-host"
rsync -a --delete ../web/ "$app/Contents/Resources/Web/"

if [[ "$configuration" == "release" ]]; then
    # Served dynamically (180x180 PNG cached from NX.icns) by Server.swift.
    rm -f "$app/Contents/Resources/Web/icon-180.png"
    python3 ../scripts/minify-web.py "$app/Contents/Resources/Web"
    strip -N "$app/Contents/MacOS/NX"
fi

if [[ -n "${SIGN_IDENTITY:-}" ]]; then
    identity=$SIGN_IDENTITY
else
    identities=$(security find-identity -v -p codesigning)
    identity=""
    for installed in "$HOME/Applications/NX.app" "/Applications/NX.app"; do
        if [[ -d "$installed" ]]; then
            installed_auth=$(codesign -dvv "$installed" 2>&1 | awk -F= '/^Authority=/{print $2; exit}')
            if [[ -n "$installed_auth" ]] && grep -Fq "\"$installed_auth\"" <<< "$identities"; then
                identity=$installed_auth
                break
            fi
        fi
    done
    if [[ -z "$identity" ]]; then
        identity=$(awk -F'"' '/"Developer ID Application:/ {print $2; exit}' <<< "$identities")
    fi
    if [[ -z "$identity" ]]; then
        identity=$(awk -F'"' '/"Apple Development:/ {print $2; exit}' <<< "$identities")
    fi
    identity=${identity:--}
fi
sign_flags=(--force --sign "$identity")
if [[ "${HARDENED_RUNTIME:-0}" == "1" ]]; then
    sign_flags+=(--options runtime --timestamp)
elif [[ "$identity" == "Developer ID Application:"* ]]; then
    sign_flags+=(--options runtime --timestamp=none)
else
    sign_flags+=(--timestamp=none)
fi
codesign "${sign_flags[@]}" "$app"
codesign --verify --deep --strict "$app"
# Finder tracks the bundle's modification time when refreshing its icon.
touch "$app"
printf '%s\n' "$app"
