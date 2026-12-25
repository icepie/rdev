cmake_minimum_required(VERSION 3.20)
project(rdev_client_nx_windows LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_executable(rdev-client-nx
  rdev_nx.cpp
  ../host/json/Json.cpp
  ../third_party/ed25519/verify.c
  ../third_party/ed25519/ge.c
  ../third_party/ed25519/sc.c
  ../third_party/ed25519/fe.c
  ../third_party/ed25519/sha512.c
)
include(../../quic/nx.cmake)
nx_link_quic(rdev-client-nx)
target_compile_definitions(rdev-client-nx PRIVATE TAILREMOTE_VERSION="${RDEV_VERSION}")
target_include_directories(rdev-client-nx PRIVATE ../host/json ../third_party/ed25519)
target_compile_definitions(rdev-client-nx PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _WIN32_WINNT=0x0A00)
target_link_libraries(rdev-client-nx PRIVATE winhttp ws2_32 bcrypt iphlpapi psapi advapi32)
target_link_options(rdev-client-nx PRIVATE -static -static-libgcc -static-libstdc++)

if(MSVC)
  add_subdirectory(../host/nx_host nx-host)
  add_dependencies(rdev-client-nx rdev-client-nx-host)
  target_compile_definitions(rdev-client-nx PRIVATE RDEV_NX_BUNDLED_TAILRTC_HOST=1)
endif()
