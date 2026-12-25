cmake_minimum_required(VERSION 3.20)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(rdev_client_nx_host LANGUAGES C CXX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
add_compile_options(/utf-8)

set(TAILRTC_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(TAILRTC_DTLS_SERVER_ONLY ON CACHE BOOL "" FORCE)
add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../../../tailrtc" "${CMAKE_CURRENT_BINARY_DIR}/tailrtc")

add_library(rdev_nx_host_media STATIC
  ../media/SehGuard.c
  ../media/WgcTrayBridge.cpp
  ../media/Desktop.cpp
  ../media/DesktopCapture.cpp
  ../media/DesktopColor.cpp
  ../media/DesktopGdi.cpp
  ../media/Encoder.cpp
  ../media/EncoderFrame.cpp
  ../media/EncoderSelection.cpp
)
target_include_directories(rdev_nx_host_media PUBLIC ../ ..)
target_compile_definitions(rdev_nx_host_media PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
target_link_libraries(rdev_nx_host_media PUBLIC advapi32 d3d11 d3dcompiler dxgi shcore windowsapp mfplat mfuuid ole32 oleaut32 winmm)

add_library(rdev_nx_host_rtc STATIC
  ../json/Json.cpp
  ../rtc/Input.cpp
  ../rtc/RtcMedia.cpp
  ../rtc/Session.cpp
  ../rtc/Loopback.cpp
  "${CMAKE_CURRENT_LIST_DIR}/../../../shared/TailOpus.c"
)
target_include_directories(rdev_nx_host_rtc PUBLIC ../.. PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../../shared")
target_compile_definitions(rdev_nx_host_rtc PUBLIC _WIN32_WINNT=0x0A00)
target_link_libraries(rdev_nx_host_rtc PUBLIC rdev_nx_host_media tailrtc ws2_32 iphlpapi ole32 oleaut32 crypt32 bcrypt advapi32 shell32 user32 gdi32 shlwapi uuid mf mfplat mfuuid d3dcompiler dwmapi winmm wtsapi32)

add_library(rdev_nx_host STATIC
  ../DisplayModes.cpp
  ../Host.cpp
  ../HostAuth.cpp
  ../HostRoutes.cpp
  ../HostSessionRoutes.cpp
  ../TailHTTP.cpp
  ../Tailnet.cpp
  ../SettingsStore.cpp
  ../Service.cpp
  ../HttpClient.cpp
  ../Preferences.cpp
  ../Peer.cpp
  ../DirectNetwork.cpp
  ../Firewall.cpp
  ../I18n.cpp
  ../VirtualDisplay.cpp
  ../VirtualDisplayPackage.cpp
  ../WakeOnLAN.cpp
  ../mdns/DirectMdns.cpp
  ../transfer/Transfer.cpp
  ../transfer/TransferClipboard.cpp
  ../transfer/TransferClipboardBridge.cpp
  ../transfer/DropTargetProbe.cpp
  ../updater/Updater.cpp
  ../updater/UpdaterApply.cpp
  ../NoEhStubs.cpp
)
target_include_directories(rdev_nx_host PUBLIC ../ ../json ../../shared)
target_compile_definitions(rdev_nx_host PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _WIN32_WINNT=0x0A00)
target_link_libraries(rdev_nx_host PUBLIC rdev_nx_host_rtc rdev_nx_host_media winhttp wtsapi32 wintrust version setupapi cfgmgr32 newdev windowscodecs powrprof iphlpapi shlwapi shell32 ole32 oleaut32 advapi32 userenv bcrypt crypt32 uuid)

add_executable(rdev-client-nx-host nx_host_main.cpp)
target_link_libraries(rdev-client-nx-host PRIVATE rdev_nx_host)
target_compile_definitions(rdev-client-nx-host PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _WIN32_WINNT=0x0A00)

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/Web")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/Web/index.html" "<!doctype html><title>NX host</title>")
