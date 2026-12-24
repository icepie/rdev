cmake_minimum_required(VERSION 3.16)
project(tailrtc C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(TAILRTC_CRYPTO_BACKEND "mbedtls" CACHE STRING "Crypto/DTLS backend: mbedtls or openssl")
option(TAILRTC_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(TAILRTC_BUILD_TESTS "Build TailRTC C unit tests" ON)
option(TAILRTC_DTLS_SERVER_ONLY "Build TailRTC with DTLS server role only (size optimization)" OFF)

if(TAILRTC_CRYPTO_BACKEND STREQUAL "openssl")
    find_package(OpenSSL 3.0 REQUIRED)
elseif(TAILRTC_CRYPTO_BACKEND STREQUAL "mbedtls")
    set(MBEDTLS_HINTS "")
    if(DEFINED ENV{TAILRTC_MBEDTLS_PREFIX} AND NOT "$ENV{TAILRTC_MBEDTLS_PREFIX}" STREQUAL "")
        list(APPEND MBEDTLS_HINTS "$ENV{TAILRTC_MBEDTLS_PREFIX}")
    endif()
    list(APPEND MBEDTLS_HINTS
        "${CMAKE_CURRENT_SOURCE_DIR}/.deps/mbedtls-min"
        /opt/homebrew/opt/mbedtls@3
        /usr/local/opt/mbedtls@3
        /opt/homebrew/opt/mbedtls
        /usr/local/opt/mbedtls
    )
    set(MBEDTLS_PREFIX "")
    foreach(_prefix IN LISTS MBEDTLS_HINTS)
        if(EXISTS "${_prefix}/include/mbedtls/build_info.h")
            file(STRINGS "${_prefix}/include/mbedtls/build_info.h" _mbed_ver REGEX "^#define[ \t]+MBEDTLS_VERSION_MAJOR[ \t]+3([^0-9]|$)")
            if(_mbed_ver)
                set(MBEDTLS_PREFIX "${_prefix}")
                break()
            endif()
        endif()
    endforeach()

    if(MBEDTLS_PREFIX)
        find_path(MBEDTLS_INCLUDE_DIR mbedtls/ssl.h PATHS "${MBEDTLS_PREFIX}/include" NO_DEFAULT_PATH)
        if(TAILRTC_DTLS_SERVER_ONLY)
            find_library(MBEDTLS_SRV_LIB mbedtls_srv PATHS "${MBEDTLS_PREFIX}/lib" NO_DEFAULT_PATH)
            if(MBEDTLS_SRV_LIB)
                set(MBEDTLS_SSL_LIB "${MBEDTLS_SRV_LIB}")
            else()
                find_library(MBEDTLS_LIB mbedtls PATHS "${MBEDTLS_PREFIX}/lib" NO_DEFAULT_PATH)
                set(MBEDTLS_SSL_LIB "${MBEDTLS_LIB}")
            endif()
        else()
            find_library(MBEDTLS_LIB mbedtls PATHS "${MBEDTLS_PREFIX}/lib" NO_DEFAULT_PATH)
            set(MBEDTLS_SSL_LIB "${MBEDTLS_LIB}")
        endif()
        find_library(MBEDX509_LIB mbedx509 PATHS "${MBEDTLS_PREFIX}/lib" NO_DEFAULT_PATH)
        find_library(MBEDCRYPTO_LIB mbedcrypto PATHS "${MBEDTLS_PREFIX}/lib" NO_DEFAULT_PATH)
    else()
        find_path(MBEDTLS_INCLUDE_DIR mbedtls/ssl.h
            HINTS /opt/homebrew/opt/mbedtls@3/include /usr/local/opt/mbedtls@3/include /opt/homebrew/opt/mbedtls/include /usr/local/include)
        find_library(MBEDTLS_LIB mbedtls HINTS /opt/homebrew/opt/mbedtls@3/lib /usr/local/opt/mbedtls@3/lib /opt/homebrew/opt/mbedtls/lib /usr/local/lib)
        set(MBEDTLS_SSL_LIB "${MBEDTLS_LIB}")
        find_library(MBEDX509_LIB mbedx509 HINTS /opt/homebrew/opt/mbedtls@3/lib /usr/local/opt/mbedtls@3/lib /opt/homebrew/opt/mbedtls/lib /usr/local/lib)
        find_library(MBEDCRYPTO_LIB mbedcrypto HINTS /opt/homebrew/opt/mbedtls@3/lib /usr/local/opt/mbedtls@3/lib /opt/homebrew/opt/mbedtls/lib /usr/local/lib)
    endif()
else()
    message(FATAL_ERROR "Unsupported TAILRTC_CRYPTO_BACKEND: ${TAILRTC_CRYPTO_BACKEND}")
endif()

if(TAILRTC_ENABLE_SANITIZERS)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

set(TAILRTC_SOURCES
    src/slab.c
    src/sdp.c
    src/sdp_answer.c
    src/ice_stun.c
    src/srtp_wrap.c
    src/rtp_rtcp.c
    src/bwe.c
    src/sctp.c
    src/sctp_data.c
    src/tailrtc.c
    src/tailrtc_crypto.c
    src/tailrtc_send.c
    src/tailrtc_transport.c
    src/tailrtc_media.c
)
if(TAILRTC_CRYPTO_BACKEND STREQUAL "openssl")
    list(APPEND TAILRTC_SOURCES src/dtls_openssl.c)
else()
    list(APPEND TAILRTC_SOURCES src/dtls.c)
    if(WIN32)
        list(APPEND TAILRTC_SOURCES src/cng_alt.c src/crypto/ecp_p256_alt.c)
    elseif(APPLE)
        list(APPEND TAILRTC_SOURCES src/apple_alt.c src/crypto/ecp_p256_alt.c)
    endif()
endif()

add_library(tailrtc STATIC ${TAILRTC_SOURCES})

target_include_directories(tailrtc
    PUBLIC include
    PRIVATE src
)
if(TAILRTC_CRYPTO_BACKEND STREQUAL "openssl")
    target_compile_definitions(tailrtc PUBLIC TAILRTC_CRYPTO_OPENSSL=1)
else()
    target_include_directories(tailrtc PRIVATE ${MBEDTLS_INCLUDE_DIR})
endif()
if(NOT MSVC)
    target_compile_options(tailrtc PRIVATE -Wall -Wextra -Werror)
else()
    target_compile_options(tailrtc PRIVATE /W3 /experimental:c11atomics)
    target_compile_definitions(tailrtc PRIVATE _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN NOMINMAX)
endif()
if(TAILRTC_DTLS_SERVER_ONLY)
    target_compile_definitions(tailrtc PRIVATE TAILRTC_DTLS_SERVER_ONLY=1)
endif()
if(UNIX AND NOT APPLE AND NOT TAILRTC_ENABLE_SANITIZERS)
    include(CheckCCompilerFlag)
    set(TAILRTC_RELEASE_OPT_FLAG "-Os")
    if((CMAKE_C_COMPILER_ID STREQUAL "GNU" AND CMAKE_C_COMPILER_VERSION VERSION_GREATER_EQUAL 12.0)
       OR CMAKE_C_COMPILER_ID MATCHES "Clang")
        check_c_compiler_flag("-Oz" TAILRTC_HAVE_C_OZ)
        if(TAILRTC_HAVE_C_OZ)
            set(TAILRTC_RELEASE_OPT_FLAG "-Oz")
        endif()
    endif()
    target_compile_options(tailrtc PRIVATE
        $<$<CONFIG:Release>:${TAILRTC_RELEASE_OPT_FLAG} -ffunction-sections -fdata-sections -fvisibility=hidden -fno-exceptions -fno-unwind-tables -fno-asynchronous-unwind-tables -fomit-frame-pointer -fno-ident -fmerge-all-constants>
        $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
    )
    target_link_options(tailrtc INTERFACE
        $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
    )
endif()
if(TAILRTC_CRYPTO_BACKEND STREQUAL "openssl")
    target_link_libraries(tailrtc PUBLIC OpenSSL::SSL OpenSSL::Crypto)
else()
    target_link_libraries(tailrtc PUBLIC ${MBEDTLS_SSL_LIB} ${MBEDX509_LIB} ${MBEDCRYPTO_LIB})
endif()

if(UNIX AND NOT APPLE)
    target_link_libraries(tailrtc PUBLIC pthread m)
elseif(APPLE)
    target_link_libraries(tailrtc PUBLIC pthread "-framework Security" "-framework CoreFoundation")
elseif(WIN32)
    target_link_libraries(tailrtc PUBLIC ws2_32 bcrypt)
endif()

if(TAILRTC_BUILD_TESTS)
    enable_testing()
    foreach(t test_sdp test_stun test_rtp_packetizer test_dtls_srtp test_bwe test_bwe_chaos test_sctp test_session test_session_dualstack)
        add_executable(${t} tests/${t}.c)
        if(t STREQUAL "test_session")
            target_sources(${t} PRIVATE tests/session/audio.c tests/session/negotiation.c)
            target_include_directories(${t} PRIVATE tests)
        endif()
        target_include_directories(${t} PRIVATE src)
        if(TAILRTC_CRYPTO_BACKEND STREQUAL "mbedtls")
            target_include_directories(${t} PRIVATE ${MBEDTLS_INCLUDE_DIR})
        endif()
        if(NOT MSVC)
            target_compile_options(${t} PRIVATE -Wall -Wextra -Werror)
        else()
            target_compile_options(${t} PRIVATE /W3 /experimental:c11atomics)
            target_compile_definitions(${t} PRIVATE _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN NOMINMAX)
        endif()
        target_link_libraries(${t} PRIVATE tailrtc)
        add_test(NAME ${t} COMMAND ${t})
    endforeach()
endif()
