#!/bin/bash
# Build a slim macOS WebRTC.xcframework (arm64) for TailRemote from official WebRTC M158 source.
# Strips unused software video codecs (AV1/VP8/VP9/OpenH264), Metal/OpenGL renderers,
# camera capturers, and default codec factories while keeping VideoToolbox H.264/H.265,
# Opus audio, ICE/DTLS/SRTP/SCTP DataChannel, and BWE intact.
#
# Usage:
#   ./scripts/webrtc/build-macos.sh
#   WEBRTC_WORK_DIR=/path/to/cache ARCH=arm64 ./scripts/webrtc/build-macos.sh

set -euo pipefail

WEBRTC_REVISION="${WEBRTC_REVISION:-fb1c41a93d92d4188f068f437d80ef2c4b50c3a9}"
WEBRTC_MILESTONE="${WEBRTC_MILESTONE:-M158}"
ARCH="${ARCH:-arm64}"
WORK_DIR="${WEBRTC_WORK_DIR:-$HOME/.cache/tailremote-webrtc}"
OUT_DIR="${WEBRTC_OUT_DIR:-$WORK_DIR/out}"
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"

mkdir -p "$WORK_DIR"

# 1. Ensure depot_tools
if [[ ! -d "$WORK_DIR/depot_tools" ]]; then
  git clone --depth=1 https://chromium.googlesource.com/chromium/tools/depot_tools.git "$WORK_DIR/depot_tools"
fi
export PATH="$WORK_DIR/depot_tools:$PATH"
ensure_bootstrap

# 2. Ensure shallow macOS-only WebRTC checkout at pinned revision
if [[ ! -d "$WORK_DIR/src/.git" ]]; then
  cat > "$WORK_DIR/.gclient" <<EOF
solutions = [
  {
    "name": "src",
    "url": "https://webrtc.googlesource.com/src.git@${WEBRTC_REVISION}",
    "deps_file": "DEPS",
    "managed": False,
    "custom_deps": {},
    "custom_vars": {},
  },
]
target_os = ["mac"]
EOF
fi
(cd "$WORK_DIR" && gclient sync --no-history --shallow --revision "src@${WEBRTC_REVISION}")

SRC_DIR="$WORK_DIR/src"
cd "$SRC_DIR"

# 3. Apply minimal reversible slim patches (always restored on EXIT):
#    - sdk/BUILD.gn: strip unused ObjC codec/renderer/capturer deps from mac_framework_objc,
#      drop builtin_audio_processing_builder + builtin audio codec factories from
#      peerconnectionfactory_base_objc, and depend only on audio_encoder_opus.
#    - RTCPeerConnectionFactory.mm & RTCPeerConnectionFactoryBuilder+DefaultComponents.mm:
#      use Opus-only encoder/decoder factories (stripping G.711/G.722/L16/MultiOpus),
#      and omit BuiltinAudioProcessingBuilder (paired with rtc_exclude_audio_processing_module=true).
PATCHED_FILES=(
  "sdk/BUILD.gn"
  "sdk/objc/api/peerconnection/RTCPeerConnectionFactory.mm"
  "sdk/objc/api/peerconnection/RTCPeerConnectionFactoryBuilder+DefaultComponents.mm"
)
restore_patched_files() {
  git -C "$SRC_DIR" checkout -- "${PATCHED_FILES[@]}" 2>/dev/null || true
}
trap restore_patched_files EXIT
restore_patched_files

python3 - <<'PY'
from pathlib import Path

# 3a. Patch sdk/BUILD.gn
p = Path("sdk/BUILD.gn")
text = p.read_text(encoding="utf-8")

# Slim mac_framework_objc
marker = 'apple_framework_bundle_with_umbrella_header("mac_framework_objc") {'
start = text.index(marker)
end = text.index("\n      }\n", start) + len("\n      }\n")
block = text[start:end]

drop_lines = {
    '"objc/api/video_codec/RTCVideoDecoderAV1.h",',
    '"objc/api/video_codec/RTCVideoDecoderVP8.h",',
    '"objc/api/video_codec/RTCVideoDecoderVP9.h",',
    '"objc/api/video_codec/RTCVideoEncoderAV1.h",',
    '"objc/api/video_codec/RTCVideoEncoderVP8.h",',
    '"objc/api/video_codec/RTCVideoEncoderVP9.h",',
    '"objc/components/capturer/RTCCameraVideoCapturer.h",',
    '"objc/components/capturer/RTCFileVideoCapturer.h",',
    '"objc/components/renderer/metal/RTCMTLNSVideoView.h",',
    '"objc/components/renderer/opengl/RTCVideoViewShading.h",',
    '"objc/components/video_codec/RTCDefaultVideoDecoderFactory.h",',
    '"objc/components/video_codec/RTCDefaultVideoEncoderFactory.h",',
    '":default_codec_factory_objc",',
    '":metal_objc",',
    '":videocapture_objc",',
    '"OpenGL.framework",',
}

new_lines = [line for line in block.splitlines(keepends=True) if line.strip() not in drop_lines]
new_block = "".join(new_lines)
assert new_block != block, "Expected to strip unused targets from mac_framework_objc"
text = text[:start] + new_block + text[end:]

# Slim peerconnectionfactory_base_objc deps (drop APM builder & builtin audio codec factories, keep Opus encoder only)
pcf_marker = 'rtc_library("peerconnectionfactory_base_objc") {'
pcf_start = text.index(pcf_marker)
pcf_end = text.index("\n    }\n", pcf_start) + len("\n    }\n")
pcf_block = text[pcf_start:pcf_end]

pcf_new_lines = []
replaced_encoder = False
dropped_apm = False
dropped_decoder = False
for line in pcf_block.splitlines(keepends=True):
    s = line.strip()
    if s == '"../api/audio:builtin_audio_processing_builder",':
        dropped_apm = True
        continue
    if s == '"../api/audio_codecs:builtin_audio_decoder_factory",':
        indent = line[: len(line) - len(line.lstrip())]
        pcf_new_lines.append(f'{indent}"../api/audio_codecs/opus:audio_decoder_opus",\n')
        dropped_decoder = True
        continue
    if s == '"../api/audio_codecs:builtin_audio_encoder_factory",':
        indent = line[: len(line) - len(line.lstrip())]
        pcf_new_lines.append(f'{indent}"../api/audio_codecs/opus:audio_encoder_opus",\n')
        replaced_encoder = True
        continue
    pcf_new_lines.append(line)

assert dropped_apm and dropped_decoder and replaced_encoder, (
    f"Expected peerconnectionfactory_base_objc deps patch to match: "
    f"apm={dropped_apm}, dec={dropped_decoder}, enc={replaced_encoder}"
)
text = text[:pcf_start] + "".join(pcf_new_lines) + text[pcf_end:]
p.write_text(text, encoding="utf-8")
print("Patched sdk/BUILD.gn (mac_framework_objc + peerconnectionfactory_base_objc slimmed)")

# 3b. Patch RTCPeerConnectionFactory.mm
pcf_mm = Path("sdk/objc/api/peerconnection/RTCPeerConnectionFactory.mm")
mm_text = pcf_mm.read_text(encoding="utf-8")
replacements_pcf = [
    ('#include "api/audio/builtin_audio_processing_builder.h"\n', ""),
    (
        '#include "api/audio_codecs/builtin_audio_decoder_factory.h"\n'
        '#include "api/audio_codecs/builtin_audio_encoder_factory.h"\n',
        '#include "api/audio_codecs/audio_decoder_factory_template.h"\n'
        '#include "api/audio_codecs/audio_encoder_factory_template.h"\n'
        '#include "api/audio_codecs/opus/audio_decoder_opus.h"\n'
        '#include "api/audio_codecs/opus/audio_encoder_opus.h"\n',
    ),
    (
        "webrtc::CreateBuiltinAudioEncoderFactory()",
        "webrtc::CreateAudioEncoderFactory<webrtc::AudioEncoderOpus>()",
    ),
    (
        "webrtc::CreateBuiltinAudioDecoderFactory()",
        "webrtc::CreateAudioDecoderFactory<webrtc::AudioDecoderOpus>()",
    ),
]
for old, new in replacements_pcf:
    assert old in mm_text, f"Expected to find {old!r} in RTCPeerConnectionFactory.mm"
    mm_text = mm_text.replace(old, new)
pcf_mm.write_text(mm_text, encoding="utf-8")
print("Patched RTCPeerConnectionFactory.mm (Opus-only encoder/decoder, no APM builder)")

# 3c. Patch RTCPeerConnectionFactoryBuilder+DefaultComponents.mm
builder_mm = Path("sdk/objc/api/peerconnection/RTCPeerConnectionFactoryBuilder+DefaultComponents.mm")
b_text = builder_mm.read_text(encoding="utf-8")
replacements_builder = [
    (
        '#include "api/audio_codecs/builtin_audio_decoder_factory.h"\n'
        '#include "api/audio_codecs/builtin_audio_encoder_factory.h"\n',
        '#include "api/audio_codecs/audio_decoder_factory_template.h"\n'
        '#include "api/audio_codecs/audio_encoder_factory_template.h"\n'
        '#include "api/audio_codecs/opus/audio_decoder_opus.h"\n'
        '#include "api/audio_codecs/opus/audio_encoder_opus.h"\n',
    ),
    (
        "webrtc::CreateBuiltinAudioEncoderFactory()",
        "webrtc::CreateAudioEncoderFactory<webrtc::AudioEncoderOpus>()",
    ),
    (
        "webrtc::CreateBuiltinAudioDecoderFactory()",
        "webrtc::CreateAudioDecoderFactory<webrtc::AudioDecoderOpus>()",
    ),
]
for old, new in replacements_builder:
    assert old in b_text, f"Expected to find {old!r} in RTCPeerConnectionFactoryBuilder+DefaultComponents.mm"
    b_text = b_text.replace(old, new)
builder_mm.write_text(b_text, encoding="utf-8")
print("Patched RTCPeerConnectionFactoryBuilder+DefaultComponents.mm (Opus-only encoder/decoder)")
PY

# 4. Configure GN args for minimal release binary size
GEN_DIR="$OUT_DIR/macos-${ARCH}"
rm -rf "$GEN_DIR"

GN_ARGS=(
  'target_os="mac"'
  "target_cpu=\"${ARCH}\""
  'is_debug=false'
  'is_component_build=false'
  'symbol_level=0'
  'enable_stripping=true'
  'enable_dsyms=false'
  'optimize_for_size=true'
  'use_thin_lto=true'
  'use_lld=true'
  'rtc_enable_objc_symbol_export=true'
  'rtc_include_tests=false'
  'rtc_build_examples=false'
  'rtc_build_tools=false'
  'rtc_use_h265=true'
  'rtc_use_h264=false'
  'rtc_build_libvpx=false'
  'rtc_libvpx_build_vp9=false'
  'rtc_include_dav1d_in_internal_decoder_factory=false'
  'rtc_include_opus=true'
  'rtc_build_opus=true'
  'rtc_include_builtin_audio_codecs=false'
  'rtc_exclude_audio_processing_module=true'
  'rtc_enable_protobuf=false'
)

gn gen "$GEN_DIR" --args="${GN_ARGS[*]}"
ninja -C "$GEN_DIR" mac_framework_objc

# 5. Strip unused headers/modules? Keep Headers/Modules inside XCFramework for SwiftPM compilation;
#    TailRemote's macos/build.sh already strips them from the final .app bundle.
FRAMEWORK="$GEN_DIR/WebRTC.framework"
# Fix nested PrivacyInfo.xcprivacy layout bug if present
if [[ -f "$FRAMEWORK/Versions/A/Versions/A/Resources/PrivacyInfo.xcprivacy" ]]; then
  mv "$FRAMEWORK/Versions/A/Versions/A/Resources/PrivacyInfo.xcprivacy" "$FRAMEWORK/Versions/A/Resources/"
  rm -rf "$FRAMEWORK/Versions/A/Versions"
fi
# Ensure all generated public headers are present in Versions/A/Headers
if [[ -d "$GEN_DIR/gen/sdk/WebRTC.framework/Headers" ]]; then
  rsync -a --include='*.h' --exclude='*' "$GEN_DIR/gen/sdk/WebRTC.framework/Headers/" "$FRAMEWORK/Versions/A/Headers/"
fi

# Strip local/debug symbols from the framework binary
strip -x "$FRAMEWORK/Versions/A/WebRTC"

# 6. Package as XCFramework + zip with SHA-256
XCFRAMEWORK="$OUT_DIR/WebRTC.xcframework"
ZIP_PATH="$OUT_DIR/WebRTC-${WEBRTC_MILESTONE}-slim-macos-${ARCH}.xcframework.zip"
rm -rf "$XCFRAMEWORK" "$ZIP_PATH"
xcodebuild -create-xcframework -framework "$FRAMEWORK" -output "$XCFRAMEWORK"
(cd "$OUT_DIR" && ditto -c -k --sequesterRsrc --keepParent "WebRTC.xcframework" "$ZIP_PATH")

# Restore clean WebRTC checkout files
restore_patched_files

echo "=== Slim WebRTC Build Complete ==="
ls -lh "$FRAMEWORK/Versions/A/WebRTC"
ls -lh "$ZIP_PATH"
shasum -a 256 "$ZIP_PATH"
