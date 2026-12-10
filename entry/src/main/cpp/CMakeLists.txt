# FlowCast native build - AirPlay receiver for HarmonyOS.
# GPLv3: the protocol core is UxPlay (https://github.com/FDH2/UxPlay).
cmake_minimum_required(VERSION 3.5.0)
project(flowcast)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)

set(UX ${CMAKE_CURRENT_SOURCE_DIR}/uxplay-lib)
get_filename_component(FLOWCAST_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
# Accept the previous -D option in existing builds. An explicit new path takes precedence.
if(NOT DEFINED FLOWCAST_DEPS_DIR)
    if(DEFINED HARMONYCAST_DEPS_DIR)
        set(FLOWCAST_DEPS_DIR "${HARMONYCAST_DEPS_DIR}")
    else()
        set(FLOWCAST_DEPS_DIR "${FLOWCAST_ROOT}/.deps")
    endif()
endif()
set(OSSL "${FLOWCAST_DEPS_DIR}/openssl-aarch64")
set(PLIST ${CMAKE_CURRENT_SOURCE_DIR}/libplist)

# UxPlay expects these on a POSIX target. HarmonyOS is musl based, so the Linux
# branch is the closest match; NOHOLD lets a new client take over a stale one.
# libplist 2.2+ changed plist_get_data_val to return void; UxPlay adapts via this switch.
add_compile_definitions(
    STANDALONE TARGET_POSIX _LINUX NOHOLD PLIST_230
    _GNU_SOURCE _REENTRANT _FILE_OFFSET_BITS=64
    OPENSSL_API_COMPAT=0x10101000L
)

include_directories(
    ${UX}
    ${UX}/playfair
    ${UX}/fairplay_v2
    ${UX}/llhttp
    ${OSSL}/include
    ${PLIST}/include
    ${PLIST}/src
)

# Explicit list (not GLOB) so changed/added sources always trigger a rebuild.
set(UX_CORE_SOURCES
    ${UX}/byteutils.c
    ${UX}/compat.c
    ${UX}/crypto.c
    ${UX}/fairplay_playfair.c
    ${UX}/http_request.c
    ${UX}/http_response.c
    ${UX}/httpd.c
    ${UX}/logger.c
    ${UX}/mirror_buffer.c
    ${UX}/utils.c
    ${UX}/netutils.c
    ${UX}/airplay_video.c
    ${UX}/pairing.c
    ${UX}/srp.c
    ${UX}/raop.c
    ${UX}/raop_buffer.c
    ${UX}/raop_rtp.c
    ${UX}/raop_rtp_mirror.c
    ${UX}/raop_ntp.c
    ${UX}/playfair/playfair.c
    ${UX}/playfair/hand_garble.c
    ${UX}/playfair/modified_md5.c
    ${UX}/playfair/omg_hax.c
    ${UX}/playfair/sap_hash.c
    ${UX}/fairplay_v2/fairplay_v2.c
    ${UX}/llhttp/api.c
    ${UX}/llhttp/http.c
    ${UX}/llhttp/llhttp.c
)

# libplist: the AirPlay /info reply and HLS media paths are plist based. Vendored
# as plain C sources (no autoconf) with a hand-written config.h.
add_library(plist STATIC
    ${PLIST}/src/plist.c
    ${PLIST}/src/bplist.c
    ${PLIST}/src/xplist.c
    ${PLIST}/src/jplist.c
    ${PLIST}/src/base64.c
    ${PLIST}/src/bytearray.c
    ${PLIST}/src/hashtable.c
    ${PLIST}/src/ptrarray.c
    ${PLIST}/src/time64.c
    ${PLIST}/src/jsmn.c
    ${PLIST}/src/common.c
    ${PLIST}/src/node.c
    ${PLIST}/src/node_list.c
)
target_compile_definitions(plist PRIVATE HAVE_CONFIG_H)
set_target_properties(plist PROPERTIES C_STANDARD 11)

# FDK-AAC 2.0.3 decoder-only subset, under the Fraunhofer licence.
# Combined-distribution compatibility and patent permissions require review; see THIRD_PARTY_NOTICES.md.
# HarmonyOS ships no AAC-ELD profile (OH_AACProfile has only LC/HE/HE_V2), but AirPlay
# mirroring audio arrives as ct=8 AAC-ELD, so we decode it ourselves.
set(FDK "${FLOWCAST_DEPS_DIR}/sources/fdk-aac-2.0.3")
if(NOT EXISTS "${OSSL}/lib/libcrypto.a" OR NOT EXISTS "${FDK}/libAACdec/include/aacdecoder_lib.h")
    message(FATAL_ERROR "Dependencies missing. Run: python3 tools/prepare_deps.py")
endif()
file(GLOB FDK_SOURCES
    ${FDK}/libAACdec/src/*.cpp
    ${FDK}/libArithCoding/src/*.cpp
    ${FDK}/libDRCdec/src/*.cpp
    ${FDK}/libFDK/src/*.cpp
    ${FDK}/libMpegTPDec/src/*.cpp
    ${FDK}/libPCMutils/src/*.cpp
    ${FDK}/libSACdec/src/*.cpp
    ${FDK}/libSBRdec/src/*.cpp
    ${FDK}/libSYS/src/*.cpp
)
add_library(fdk_aac_dec STATIC ${FDK_SOURCES})
target_include_directories(fdk_aac_dec PUBLIC
    ${FDK}/libAACdec/include
    ${FDK}/libSYS/include
    ${FDK}/libAACdec/src
    ${FDK}/libArithCoding/include
    ${FDK}/libDRCdec/include
    ${FDK}/libSBRdec/include
    ${FDK}/libMpegTPDec/include
    ${FDK}/libFDK/include
    ${FDK}/libPCMutils/include
    ${FDK}/libSACdec/include
    ${FDK}/libSACdec/src
)
target_compile_options(fdk_aac_dec PRIVATE -fno-exceptions -fno-rtti -w -O2)
set_target_properties(fdk_aac_dec PROPERTIES CXX_STANDARD 11)

add_library(entry SHARED
    ${UX_CORE_SOURCES}
    ${CMAKE_CURRENT_SOURCE_DIR}/dnssd_ohos.c
    ${CMAKE_CURRENT_SOURCE_DIR}/host_ohos.c
    ${CMAKE_CURRENT_SOURCE_DIR}/video_decoder.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/alac_decoder.c
    ${CMAKE_CURRENT_SOURCE_DIR}/aac_eld_decoder.c
    ${CMAKE_CURRENT_SOURCE_DIR}/audio_renderer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/media_snapshot.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/direct_video.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/slideshow.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/direct_media.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/cast_server.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/airplay_events.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/napi_glue.cpp
)

target_link_libraries(entry PUBLIC
    plist
    fdk_aac_dec
    ${OSSL}/lib/libssl.a
    ${OSSL}/lib/libcrypto.a
    libace_napi.z.so
    libhilog_ndk.z.so
    libnative_media_core.so
    libnative_media_codecbase.so
    libnative_media_vdec.so
    libnative_media_acodec.so
    libohaudio.so
    libnative_window.so
    libc++.a
    libc++abi.a
    z
    m
)
