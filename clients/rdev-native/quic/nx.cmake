# All native targets use the same RDev release identifier and QUIC wire format.
get_filename_component(NX_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
if(NOT RDEV_VERSION AND DEFINED ENV{RDEV_VERSION})
  set(RDEV_VERSION "$ENV{RDEV_VERSION}")
endif()
if(NOT RDEV_VERSION)
  execute_process(COMMAND git describe --tags --match "v[0-9]*" --abbrev=0
    WORKING_DIRECTORY "${NX_ROOT}" OUTPUT_VARIABLE RDEV_VERSION
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
endif()
if(NOT RDEV_VERSION)
  set(RDEV_VERSION "dev")
endif()
string(REGEX REPLACE "^v" "" RDEV_VERSION "${RDEV_VERSION}")

function(nx_link_quic target)
  find_program(NX_GO go REQUIRED)
  set(archive "${CMAKE_CURRENT_BINARY_DIR}/nxquic.a")
  file(GLOB telemetry_sources CONFIGURE_DEPENDS "${NX_ROOT}/internal/telemetry/*.go")
  set(go_env CGO_ENABLED=1 "CC=${CMAKE_C_COMPILER}")
  if(WIN32)
    list(APPEND go_env GOOS=windows GOARCH=amd64)
    file(GLOB desktop_sources CONFIGURE_DEPENDS "${NX_ROOT}/internal/client/desktop*.go")
    list(APPEND desktop_sources "${NX_ROOT}/clients/rdev-native/quic/desktop_windows.go")
  endif()
  add_custom_command(OUTPUT "${archive}" "${CMAKE_CURRENT_BINARY_DIR}/nxquic.h"
    COMMAND "${CMAKE_COMMAND}" -E env ${go_env} "${NX_GO}" build
      -trimpath -buildmode=c-archive -o "${archive}" ./clients/rdev-native/quic
    DEPENDS "${NX_ROOT}/internal/deviceidentity/identity.go"
      "${NX_ROOT}/clients/rdev-native/quic/identity.go"
      "${NX_ROOT}/clients/rdev-native/quic/io.go"
      "${NX_ROOT}/clients/rdev-native/quic/telemetry.go"
      ${telemetry_sources}
      "${NX_ROOT}/internal/protocol/telemetry.go"
      ${desktop_sources} "${NX_ROOT}/clients/rdev-native/quic/bridge.go"
      "${NX_ROOT}/internal/transport/nxio.go" "${NX_ROOT}/internal/protocol/protocol.go"
      "${NX_ROOT}/internal/transport/nxquic.go" "${NX_ROOT}/internal/transport/framing.go"
      "${NX_ROOT}/go.mod" "${NX_ROOT}/go.sum"
    WORKING_DIRECTORY "${NX_ROOT}" VERBATIM)
  add_custom_target(nxquic DEPENDS "${archive}" "${CMAKE_CURRENT_BINARY_DIR}/nxquic.h")
  add_dependencies(${target} nxquic)
  target_include_directories(${target} PRIVATE "${NX_ROOT}/clients/rdev-native/quic")
  target_link_libraries(${target} PRIVATE "${archive}")
  if(WIN32)
    target_link_libraries(${target} PRIVATE winmm ntdll userenv)
  endif()
endfunction()
