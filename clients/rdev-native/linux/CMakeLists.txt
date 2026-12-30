cmake_minimum_required(VERSION 3.18)
project(TailRemoteLinux LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

include(CheckCCompilerFlag)
include(CheckLinkerFlag)

set(TR_RELEASE_OPT_FLAG "-Os")
if((CMAKE_C_COMPILER_ID STREQUAL "GNU" AND CMAKE_C_COMPILER_VERSION VERSION_GREATER_EQUAL 12.0)
   OR CMAKE_C_COMPILER_ID MATCHES "Clang")
  check_c_compiler_flag("-Oz" TR_HAVE_C_OZ)
  if(TR_HAVE_C_OZ)
    set(TR_RELEASE_OPT_FLAG "-Oz")
  endif()
endif()
check_linker_flag(C "-Wl,-z,pack-relative-relocs" TR_HAVE_LD_PACK_REL)

# Reuse shared pure-C11 TailRTC (system OpenSSL 3 by default, or static Mbed TLS for portable release binaries)
set(TAILRTC_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(TAILRTC_CRYPTO_BACKEND "openssl" CACHE STRING "Crypto/DTLS backend for TailRTC: openssl or mbedtls")
set(TAILRTC_DTLS_SERVER_ONLY ON CACHE BOOL "" FORCE)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../tailrtc" "${CMAKE_CURRENT_BINARY_DIR}/tailrtc")

find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(WAYLAND_SERVER QUIET IMPORTED_TARGET wayland-server)
pkg_check_modules(WAYLAND_PROTOCOLS REQUIRED wayland-protocols)
pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
pkg_check_modules(PIPEWIRE QUIET IMPORTED_TARGET libpipewire-0.3)
pkg_check_modules(SYSTEMD QUIET IMPORTED_TARGET libsystemd)
pkg_check_modules(LIBEI QUIET IMPORTED_TARGET libei-1.0>=1.1)
option(TAILREMOTE_ENABLE_X11 "Build the X11 desktop backend" ON)
if(TAILREMOTE_ENABLE_X11)
  pkg_check_modules(X11DEPS REQUIRED IMPORTED_TARGET x11 xext xtst xrandr xfixes xdamage)
endif()

set(TR_WL_GENERATED_HDRS "")
set(TR_WL_GENERATED_SRCS "")

function(tr_add_wayland_protocol XML_PATH NAME)
  set(_hdr "${CMAKE_CURRENT_BINARY_DIR}/${NAME}-client-protocol.h")
  set(_src "${CMAKE_CURRENT_BINARY_DIR}/${NAME}-protocol.c")
  add_custom_command(
    OUTPUT "${_hdr}"
    COMMAND ${WAYLAND_SCANNER} client-header "${XML_PATH}" "${_hdr}"
    DEPENDS "${XML_PATH}"
    COMMENT "Generating ${NAME}-client-protocol.h"
  )
  add_custom_command(
    OUTPUT "${_src}"
    COMMAND ${WAYLAND_SCANNER} private-code "${XML_PATH}" "${_src}"
    DEPENDS "${XML_PATH}"
    COMMENT "Generating ${NAME}-protocol.c"
  )
  list(APPEND TR_WL_GENERATED_HDRS "${_hdr}")
  list(APPEND TR_WL_GENERATED_SRCS "${_src}")
  set(TR_WL_GENERATED_HDRS "${TR_WL_GENERATED_HDRS}" PARENT_SCOPE)
  set(TR_WL_GENERATED_SRCS "${TR_WL_GENERATED_SRCS}" PARENT_SCOPE)
endfunction()

tr_add_wayland_protocol("${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-screencopy-unstable-v1.xml" "wlr-screencopy-unstable-v1")
tr_add_wayland_protocol("${WAYLAND_PROTOCOLS_DIR}/unstable/linux-dmabuf/linux-dmabuf-unstable-v1.xml" "linux-dmabuf-unstable-v1")
tr_add_wayland_protocol("${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-virtual-pointer-unstable-v1.xml" "wlr-virtual-pointer-unstable-v1")
tr_add_wayland_protocol("${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-layer-shell-unstable-v1.xml" "wlr-layer-shell-unstable-v1")
tr_add_wayland_protocol("${CMAKE_CURRENT_SOURCE_DIR}/protocols/virtual-keyboard-unstable-v1.xml" "virtual-keyboard-unstable-v1")
tr_add_wayland_protocol("${WAYLAND_PROTOCOLS_DIR}/unstable/idle-inhibit/idle-inhibit-unstable-v1.xml" "idle-inhibit-unstable-v1")
tr_add_wayland_protocol("${WAYLAND_PROTOCOLS_DIR}/unstable/xdg-output/xdg-output-unstable-v1.xml" "xdg-output-unstable-v1")
tr_add_wayland_protocol("${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml" "xdg-shell")
tr_add_wayland_protocol("${WAYLAND_PROTOCOLS_DIR}/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml" "xdg-decoration-unstable-v1")
set(TR_WL_FRACTIONAL_XML "${WAYLAND_PROTOCOLS_DIR}/staging/fractional-scale/fractional-scale-v1.xml")
set(TR_WL_VIEWPORTER_XML "${WAYLAND_PROTOCOLS_DIR}/stable/viewporter/viewporter.xml")
set(TR_HAS_FRACTIONAL_SCALE 0)
if(EXISTS "${TR_WL_FRACTIONAL_XML}" AND EXISTS "${TR_WL_VIEWPORTER_XML}")
  tr_add_wayland_protocol("${TR_WL_FRACTIONAL_XML}" "fractional-scale-v1")
  tr_add_wayland_protocol("${TR_WL_VIEWPORTER_XML}" "viewporter")
  set(TR_HAS_FRACTIONAL_SCALE 1)
endif()

set(TR_SHARED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../shared")

add_library(tailopus STATIC
  "${TR_SHARED_DIR}/TailOpus.c"
)
target_include_directories(tailopus PUBLIC
  "${TR_SHARED_DIR}"
)
target_compile_options(tailopus PRIVATE
  $<$<CONFIG:Release>:${TR_RELEASE_OPT_FLAG}>
  $<$<NOT:$<CONFIG:Release>>:-O2>
  -ffunction-sections -fdata-sections
  $<$<CONFIG:Release>:-fvisibility=hidden -fno-exceptions -fno-unwind-tables -fno-asynchronous-unwind-tables -fomit-frame-pointer -fno-ident -fmerge-all-constants>
  $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
)

add_library(tailhttp STATIC
  src/tailhttp/tailhttp.c
  src/tailhttp/tailhttp_request.c
  src/tailhttp/tailhttp_response.c
)
target_include_directories(tailhttp
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src"
  PRIVATE "${TR_SHARED_DIR}"
)
target_compile_definitions(tailhttp PRIVATE _GNU_SOURCE)
target_compile_options(tailhttp PRIVATE
  -Wall -Wextra -Werror
  $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  $<$<CONFIG:Release>:${TR_RELEASE_OPT_FLAG} -ffunction-sections -fdata-sections -fvisibility=hidden -fno-exceptions -fno-unwind-tables -fno-asynchronous-unwind-tables -fomit-frame-pointer -fno-ident -fmerge-all-constants>
  $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
)
target_link_options(tailhttp INTERFACE
  $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
)
target_link_libraries(tailhttp PRIVATE pthread)

set(TR_WOL_SOURCES
  src/wol/tr_wol.c
  src/wol/tr_wol_cache.c
  src/wol/tr_wol_relay.c
)

set(TR_LINUX_SOURCES
  src/tr_json.c
  src/tr_proc.c
  src/util/tr_proc_spawn.c
  src/util/tr_curl.c
  src/util/tr_diag.c
  src/util/tr_hypr.c
  src/tr_settings.c
  src/tr_rdev.c
  src/tr_tailscale.c
  src/transfer/tr_transfer.c
  src/transfer/tr_transfer_clipboard.c
  ${TR_WOL_SOURCES}
  src/mdns/tr_mdns.c
  src/host/tr_host.c
  src/host/tr_host_http.c
  src/host/tr_tailscale_proxy_peer.c
  src/host/tr_host_status.c
  src/host/tr_host_peers.c
  src/host/tr_host_media.c
  src/host/tr_host_offer.c
  src/host/tr_host_sessions.c
  src/host/tr_host_transfer.c
  src/host/tr_update.c
  src/capture/tr_capture_hypr.c
  src/capture/tr_capture_displays.c
  src/capture/tr_capture_sway.c
  src/capture/tr_capture_wayland.c
  src/capture/tr_capture_wayland_dmabuf.c
  src/capture/tr_portal_session.c
  src/capture/tr_portal_virtual.c
  src/capture/tr_portal_monitor.c
  src/capture/tr_portal_eis.c
  src/capture/tr_portal_dbus_input.c
  src/capture/tr_capture_pipewire.c
  src/capture/tr_capture_pipewire_cursor.c
  src/encoder/tr_encoder_nvenc.c
  src/encoder/tr_encoder_nvenc_probe.c
  src/encoder/tr_encoder_vaapi.c
  src/encoder/tr_vaapi_device.c
  src/encoder/tr_vaapi_upload.c
  src/encoder/tr_vaapi_bitstream.c
  src/encoder/tr_vaapi_buffers.c
  src/encoder/tr_sw_csc.c
  src/encoder/tr_encoder_sw.c
  src/encoder/tr_encoder.c
  src/tr_input_wayland.c
  src/tr_input_keyboard.c
  src/input/tr_input_outputs.c
  src/input/tr_input_portal.c
  src/input/tr_input_xkb.c
  src/input/tr_input_hypr.c
  src/tr_clipboard_wayland.c
  src/tr_wayland_dnd.c
  src/tr_wayland_dnd_protocol.c
  src/tr_drop_target_hypr.c
  src/tr_drop_target_geometry.c
  src/tr_audio_pipewire.c
  src/tr_omarchy.c
  src/panel/tr_panel_state.c
  src/panel/tr_panel_peers.c
  src/panel/tr_panel_theme.c
  src/panel/tr_panel_runtime.c
  src/panel/tr_panel_layout.c
  src/panel/tr_panel_draw.c
  src/panel/tr_panel_render.c
  src/panel/tr_panel_update_sheet.c
  src/panel/tr_panel_actions.c
  src/panel/tr_panel_browser.c
  src/panel/tr_panel_peer_actions.c
  src/panel/tr_panel_events.c
  src/panel/tr_panel_wayland.c
  "${TR_SHARED_DIR}/MiniQr.c"
  src/main.c
  ${TR_WL_GENERATED_SRCS}
  ${TR_WL_GENERATED_HDRS}
)

add_executable(rdev-client-nx ${TR_LINUX_SOURCES})
target_include_directories(rdev-client-nx PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${TR_SHARED_DIR}"
  "${CMAKE_CURRENT_BINARY_DIR}"
)
include(../quic/nx.cmake)
nx_link_quic(rdev-client-nx)
if(NOT DEFINED TAILREMOTE_VERSION)
  set(TAILREMOTE_VERSION "${RDEV_VERSION}")
endif()
target_compile_definitions(rdev-client-nx PRIVATE
  TAILREMOTE_VERSION="${TAILREMOTE_VERSION}"
  TAILREMOTE_HAS_VAAPI=1
  _GNU_SOURCE
)
target_compile_options(rdev-client-nx PRIVATE
  -Wall -Wextra -Werror
  $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  $<$<CONFIG:Release>:${TR_RELEASE_OPT_FLAG} -ffunction-sections -fdata-sections -fvisibility=hidden -fno-exceptions -fno-unwind-tables -fno-asynchronous-unwind-tables -fomit-frame-pointer -fno-ident -fmerge-all-constants>
  $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
)
set_source_files_properties(src/encoder/tr_sw_csc.c PROPERTIES
  COMPILE_OPTIONS "$<$<CONFIG:Release>:-Os>"
)
set_source_files_properties(${TR_WL_GENERATED_SRCS} PROPERTIES COMPILE_OPTIONS "-Wno-unused-parameter")

target_link_options(rdev-client-nx PRIVATE
  $<$<CONFIG:Release>:-Wl,--gc-sections -Wl,--as-needed -Wl,--build-id=none>
  $<$<AND:$<CONFIG:Release>,$<BOOL:${TR_HAVE_LD_PACK_REL}>>:-Wl,-z,pack-relative-relocs>
  $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
)
target_link_libraries(rdev-client-nx PRIVATE
  tailrtc
  tailopus
  tailhttp
  PkgConfig::WAYLAND_CLIENT
  dl
  pthread
  rt
  m
)
if(TAILREMOTE_ENABLE_X11)
  target_sources(rdev-client-nx PRIVATE
    src/x11/tr_x11.c
    src/x11/tr_x11_util.c
    src/x11/tr_clipboard_x11.c
    src/capture/tr_capture_x11.c
    src/input/tr_input_x11.c
  )
  target_compile_definitions(rdev-client-nx PRIVATE TAILREMOTE_HAS_X11=1)
  target_link_libraries(rdev-client-nx PRIVATE PkgConfig::X11DEPS)
endif()
if(PIPEWIRE_FOUND)
  target_sources(rdev-client-nx PRIVATE src/util/tr_pipewire_dl.c)
  target_compile_definitions(rdev-client-nx PRIVATE TAILREMOTE_HAS_PIPEWIRE=1)
  target_include_directories(rdev-client-nx SYSTEM PRIVATE ${PIPEWIRE_INCLUDE_DIRS})
  target_compile_options(rdev-client-nx PRIVATE ${PIPEWIRE_CFLAGS_OTHER})
  set_source_files_properties(
    src/capture/tr_capture_pipewire.c
    src/capture/tr_capture_pipewire_cursor.c
    src/tr_audio_pipewire.c
    PROPERTIES COMPILE_OPTIONS "-Wno-missing-field-initializers"
  )
endif()
if(SYSTEMD_FOUND)
  target_compile_definitions(rdev-client-nx PRIVATE TAILREMOTE_HAS_SDBUS=1)
  target_link_libraries(rdev-client-nx PRIVATE PkgConfig::SYSTEMD)
endif()
if(TR_HAS_FRACTIONAL_SCALE)
  target_compile_definitions(rdev-client-nx PRIVATE TAILREMOTE_HAS_FRACTIONAL_SCALE=1)
endif()

include(CTest)
if(BUILD_TESTING)
  if(TAILREMOTE_ENABLE_X11)
    add_executable(test_x11 tests/test_x11.c src/x11/tr_x11.c src/x11/tr_x11_util.c)
    target_include_directories(test_x11 PRIVATE include src)
    target_compile_definitions(test_x11 PRIVATE TAILREMOTE_HAS_X11=1)
    target_link_libraries(test_x11 PRIVATE PkgConfig::X11DEPS pthread m)
    add_test(NAME test_x11 COMMAND test_x11)
  endif()
  add_executable(test_input_xkb
    tests/test_input_xkb.c
    src/input/tr_input_xkb.c
    src/input/tr_input_hypr.c
    src/util/tr_hypr.c
    src/tr_proc.c
    src/tr_json.c
  )
  target_include_directories(test_input_xkb PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_input_xkb PRIVATE _GNU_SOURCE)
  target_compile_options(test_input_xkb PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(test_input_xkb PRIVATE dl)
  add_test(NAME test_input_xkb COMMAND test_input_xkb)

  add_executable(test_proc
    tests/test_proc.c
    src/tr_proc.c
    src/util/tr_proc_spawn.c
  )
  target_include_directories(test_proc PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_proc PRIVATE _GNU_SOURCE)
  target_compile_options(test_proc PRIVATE -Wall -Wextra -Werror)
  add_test(NAME test_proc COMMAND test_proc)

  add_executable(test_update_check
    tests/test_update_check.c
    src/host/tr_update.c
    src/tr_json.c
    src/tr_proc.c
    src/util/tr_proc_spawn.c
  )
  target_include_directories(test_update_check PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${TR_SHARED_DIR}"
  )
  target_compile_definitions(test_update_check PRIVATE _GNU_SOURCE)
  target_compile_options(test_update_check PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(test_update_check PRIVATE pthread m)
  add_test(NAME test_update_check COMMAND test_update_check $<TARGET_FILE:rdev-client-nx>)

  add_executable(test_wol
    tests/test_wol.c
    ${TR_WOL_SOURCES}
    src/util/tr_curl.c
    src/tr_settings.c
    src/tr_json.c
  )
  target_include_directories(test_wol PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_wol PRIVATE _GNU_SOURCE)
  target_compile_options(test_wol PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(test_wol PRIVATE dl pthread)
  add_test(NAME test_wol COMMAND test_wol)

  add_executable(test_local_auth
    tests/test_local_auth.c
    src/tr_settings.c
    src/tr_json.c
    src/tailhttp/tailhttp_request.c
  )
  target_include_directories(test_local_auth PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_local_auth PRIVATE _GNU_SOURCE)
  target_compile_options(test_local_auth PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  add_test(NAME test_local_auth COMMAND test_local_auth)

  add_executable(test_vaapi_hevc_geom
    tests/test_vaapi_hevc_geom.c
    src/encoder/tr_vaapi_buffers.c
    src/encoder/tr_vaapi_bitstream.c
  )
  target_include_directories(test_vaapi_hevc_geom PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_vaapi_hevc_geom PRIVATE _GNU_SOURCE)
  target_compile_options(test_vaapi_hevc_geom PRIVATE -Wall -Wextra -Werror)
  add_test(NAME test_vaapi_hevc_geom COMMAND test_vaapi_hevc_geom)

  add_executable(test_encoder_sw
    tests/test_encoder_sw.c
    src/encoder/tr_sw_csc.c
    src/encoder/tr_encoder_sw.c
  )
  target_include_directories(test_encoder_sw PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_encoder_sw PRIVATE _GNU_SOURCE TR_SW_TEST_HOOKS=1)
  target_compile_options(test_encoder_sw PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(test_encoder_sw PRIVATE dl)
  add_test(NAME test_encoder_sw COMMAND test_encoder_sw)

  add_executable(tailhttp_test_host
    tests/tailhttp_test_host.c
    src/tr_json.c
  )
  target_include_directories(tailhttp_test_host PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(tailhttp_test_host PRIVATE _GNU_SOURCE)
  target_compile_options(tailhttp_test_host PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(tailhttp_test_host PRIVATE
    tailhttp
    pthread
  )

  add_executable(test_tailhttp_guards
    tests/test_tailhttp_guards.c
    src/tr_json.c
  )
  target_include_directories(test_tailhttp_guards PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${TR_SHARED_DIR}"
  )
  target_compile_definitions(test_tailhttp_guards PRIVATE _GNU_SOURCE)
  target_compile_options(test_tailhttp_guards PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(test_tailhttp_guards PRIVATE
    tailhttp
    pthread
  )
  add_test(NAME test_tailhttp_guards COMMAND test_tailhttp_guards)

  add_executable(test_tailscale_proxy_peer
    tests/test_tailscale_proxy_peer.c
    src/host/tr_tailscale_proxy_peer.c
  )
  target_include_directories(test_tailscale_proxy_peer PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_tailscale_proxy_peer PRIVATE _GNU_SOURCE)
  target_compile_options(test_tailscale_proxy_peer PRIVATE -Wall -Wextra -Werror)
  add_test(NAME test_tailscale_proxy_peer COMMAND test_tailscale_proxy_peer)

  add_executable(test_tailscale
    tests/test_tailscale.c
    src/tr_tailscale.c
    src/tr_json.c
    src/tr_proc.c
    src/util/tr_proc_spawn.c
  )
  target_include_directories(test_tailscale PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_tailscale PRIVATE _GNU_SOURCE TR_TAILSCALE_TEST_HOOKS=1)
  target_compile_options(test_tailscale PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  add_test(NAME test_tailscale COMMAND test_tailscale)

  add_executable(test_serve_error_log
    tests/test_serve_error_log.c
  )
  target_include_directories(test_serve_error_log PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_serve_error_log PRIVATE _GNU_SOURCE)
  target_compile_options(test_serve_error_log PRIVATE -Wall -Wextra -Werror)
  add_test(NAME test_serve_error_log COMMAND test_serve_error_log)

  add_executable(test_transfer_sanitize
    tests/test_transfer_sanitize.c
    src/transfer/tr_transfer.c
  )
  target_include_directories(test_transfer_sanitize PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_transfer_sanitize PRIVATE _GNU_SOURCE)
  target_compile_options(test_transfer_sanitize PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(test_transfer_sanitize PRIVATE tailhttp pthread)
  add_test(NAME test_transfer_sanitize COMMAND test_transfer_sanitize)

  add_executable(test_portal_pipewire
    tests/test_portal_pipewire.c
    src/capture/tr_portal_session.c
    src/capture/tr_portal_virtual.c
    src/capture/tr_portal_monitor.c
    src/capture/tr_portal_eis.c
    src/capture/tr_portal_dbus_input.c
    src/capture/tr_capture_pipewire.c
    src/capture/tr_capture_pipewire_cursor.c
    src/input/tr_input_portal.c
    src/input/tr_input_xkb.c
    src/tr_settings.c
    src/tr_json.c
    src/tr_proc.c
    src/util/tr_proc_spawn.c
    "${CMAKE_CURRENT_BINARY_DIR}/xdg-output-unstable-v1-protocol.c"
    "${CMAKE_CURRENT_BINARY_DIR}/xdg-output-unstable-v1-client-protocol.h"
  )
  target_include_directories(test_portal_pipewire PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_BINARY_DIR}"
  )
  target_compile_definitions(test_portal_pipewire PRIVATE _GNU_SOURCE)
  target_compile_options(test_portal_pipewire PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(test_portal_pipewire PRIVATE
    PkgConfig::WAYLAND_CLIENT
    dl
    pthread
    m
  )
  if(PIPEWIRE_FOUND)
    target_sources(test_portal_pipewire PRIVATE src/util/tr_pipewire_dl.c)
    target_compile_definitions(test_portal_pipewire PRIVATE TAILREMOTE_HAS_PIPEWIRE=1)
    target_include_directories(test_portal_pipewire SYSTEM PRIVATE ${PIPEWIRE_INCLUDE_DIRS})
    target_compile_options(test_portal_pipewire PRIVATE ${PIPEWIRE_CFLAGS_OTHER})
  endif()
  if(SYSTEMD_FOUND)
    target_compile_definitions(test_portal_pipewire PRIVATE TAILREMOTE_HAS_SDBUS=1)
    target_link_libraries(test_portal_pipewire PRIVATE PkgConfig::SYSTEMD)
  endif()
  add_test(NAME test_portal_pipewire COMMAND test_portal_pipewire)

  add_executable(test_sway_displays
    tests/test_sway_displays.c
    src/capture/tr_capture_sway.c
    src/util/tr_hypr.c
    src/tr_proc.c
    src/util/tr_proc_spawn.c
    src/tr_json.c
  )
  target_include_directories(test_sway_displays PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_sway_displays PRIVATE _GNU_SOURCE)
  target_compile_options(test_sway_displays PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(test_sway_displays PRIVATE pthread)
  add_test(NAME test_sway_displays COMMAND test_sway_displays)

  add_executable(test_peers_auth
    tests/test_peers_auth.c
    src/host/tr_host_http.c
    src/host/tr_host_peers.c
    src/mdns/tr_mdns.c
    ${TR_WOL_SOURCES}
    src/util/tr_curl.c
    src/tr_tailscale.c
    src/tr_settings.c
    src/tr_json.c
    src/tr_proc.c
    src/util/tr_proc_spawn.c
  )
  target_include_directories(test_peers_auth PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/../tailrtc/include"
  )
  target_compile_definitions(test_peers_auth PRIVATE _GNU_SOURCE)
  target_compile_options(test_peers_auth PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(test_peers_auth PRIVATE tailhttp dl pthread)
  add_test(NAME test_peers_auth COMMAND test_peers_auth)

  add_executable(test_mdns
    tests/test_mdns.c
    src/mdns/tr_mdns.c
  )
  target_include_directories(test_mdns PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_mdns PRIVATE _GNU_SOURCE)
  target_compile_options(test_mdns PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(test_mdns PRIVATE pthread)
  add_test(NAME test_mdns COMMAND test_mdns)

  add_executable(test_host_media_wire
    tests/test_host_media_wire.c
    src/host/tr_host_media.c
  )
  target_include_directories(test_host_media_wire PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${TR_SHARED_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../tailrtc/include"
  )
  target_compile_definitions(test_host_media_wire PRIVATE _GNU_SOURCE)
  target_compile_options(test_host_media_wire PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(test_host_media_wire PRIVATE pthread m)
  add_test(NAME test_host_media_wire COMMAND test_host_media_wire)

  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    add_test(
      NAME test_tailhttp_contract
      COMMAND ${Python3_EXECUTABLE}
        "${CMAKE_CURRENT_SOURCE_DIR}/../tests/linux/test_tailhttp_contract.py"
        --host $<TARGET_FILE:tailhttp_test_host>
    )
  endif()
endif()

if(LIBEI_FOUND AND SYSTEMD_FOUND)
  foreach(target rdev-client-nx test_portal_pipewire)
    if(TARGET ${target})
      target_compile_definitions(${target} PRIVATE TAILREMOTE_HAS_LIBEI=1)
      target_link_libraries(${target} PRIVATE PkgConfig::LIBEI)
    endif()
  endforeach()
endif()
