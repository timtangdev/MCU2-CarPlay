cmake_minimum_required(VERSION 3.18)
project(tesla_carplay VERSION 0.9.4 LANGUAGES C CXX)
set(CARPLAY_VERSION_SUFFIX "-rc.1") # "" for a release; the tag is v<version><suffix>

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# No paths of the building computer in the binaries
add_compile_options(-ffile-prefix-map=${CMAKE_SOURCE_DIR}/=)

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)

pkg_check_modules(ALSA REQUIRED alsa)
pkg_check_modules(OPUS REQUIRED opus)
pkg_check_modules(AVCODEC REQUIRED libavcodec)
pkg_check_modules(AVUTIL REQUIRED libavutil)
pkg_check_modules(SWRESAMPLE REQUIRED libswresample)
pkg_check_modules(LIBVA REQUIRED libva libva-drm)
pkg_check_modules(X11 REQUIRED x11 xext)
pkg_check_modules(EGL REQUIRED egl)
pkg_check_modules(GLESV2 REQUIRED glesv2)
pkg_check_modules(FREETYPE REQUIRED freetype2)

# --- Vendored lwIP 2.2.0 (userspace IPv6-only, NO_SYS=1) ---
set(LWIP_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/lwip)
set(LWIP_SRCS
    ${LWIP_DIR}/src/core/init.c
    ${LWIP_DIR}/src/core/def.c
    ${LWIP_DIR}/src/core/inet_chksum.c
    ${LWIP_DIR}/src/core/ip.c
    ${LWIP_DIR}/src/core/mem.c
    ${LWIP_DIR}/src/core/memp.c
    ${LWIP_DIR}/src/core/netif.c
    ${LWIP_DIR}/src/core/pbuf.c
    ${LWIP_DIR}/src/core/raw.c
    ${LWIP_DIR}/src/core/stats.c
    ${LWIP_DIR}/src/core/sys.c
    ${LWIP_DIR}/src/core/tcp.c
    ${LWIP_DIR}/src/core/tcp_in.c
    ${LWIP_DIR}/src/core/tcp_out.c
    ${LWIP_DIR}/src/core/timeouts.c
    ${LWIP_DIR}/src/core/udp.c
    ${LWIP_DIR}/src/core/ipv6/ethip6.c
    ${LWIP_DIR}/src/core/ipv6/icmp6.c
    ${LWIP_DIR}/src/core/ipv6/inet6.c
    ${LWIP_DIR}/src/core/ipv6/ip6.c
    ${LWIP_DIR}/src/core/ipv6/ip6_addr.c
    ${LWIP_DIR}/src/core/ipv6/ip6_frag.c
    ${LWIP_DIR}/src/core/ipv6/mld6.c
    ${LWIP_DIR}/src/core/ipv6/nd6.c
    ${LWIP_DIR}/src/netif/ethernet.c
)

add_library(lwip_static STATIC ${LWIP_SRCS})
target_include_directories(lwip_static PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/net
    ${LWIP_DIR}/src/include
)
target_compile_options(lwip_static PRIVATE -O2 -Wall -Wno-unused-parameter -Wno-sign-compare)

# --- Images embedded as byte arrays ---
function(embed_image FILE HEADER ARRAY)
    set(SRC ${CMAKE_CURRENT_SOURCE_DIR}/assets/${FILE})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${SRC})
    file(READ ${SRC} HEX HEX)
    string(REGEX REPLACE "(..)" "0x\\1," BYTES "${HEX}")
    file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/${HEADER} CONTENT
"#pragma once
#include <cstdint>
static const uint8_t @ARRAY@[] = {@BYTES@};
" @ONLY)
endfunction()
embed_image(icon_settings.png oem_icon.h kOemIconPng)
embed_image(cover_placeholder.jpg cover_placeholder.h kCoverPlaceholderJpg)

# --- Core protocol library (shared by carplayd and test_protocol) ---
add_library(carplay_core STATIC
    src/common/log.cpp
    src/common/exec.cpp
    src/common/bplist.cpp
    src/common/plist_xml.cpp
    src/common/tlv8.cpp
    src/usb/ncm_codec.c
    src/usb/usb_host.cpp
    src/usb/qt_mirror_client.cpp
    src/net/lwip_stack.cpp
    src/net/net_stack.cpp
    src/net/posix_stack.cpp
    src/apple/usbmux_tcp.cpp
    src/apple/mfi_auth.cpp
    src/apple/lockdown.cpp
    src/apple/iap2_link.cpp
    src/apple/iap2_session.cpp
    src/apple/qt_mirror_protocol.cpp
    src/airplay/hap_crypto.cpp
    src/airplay/rtsp.cpp
    src/airplay/hid.cpp
    src/airplay/ntp_clock.cpp
    src/airplay/screen_stream.cpp
    src/airplay/audio_stream.cpp
    src/airplay/iap_tunnel.cpp
    src/airplay/airplay_session.cpp
    src/app/session_hub.cpp
    src/audio/audio_mixer.cpp
    src/audio/aac_decoder.cpp
    src/config/settings.cpp
    src/config/phone_book.cpp
    src/tesla/cover_store.cpp
    src/tesla/factory_bluetooth.cpp
    src/tesla/media_card.cpp
    src/tesla/media_panel.cpp
    src/tesla/reverse_watch.cpp
    src/tesla/vehicle_state.cpp
)
target_include_directories(carplay_core PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated ${AVCODEC_INCLUDE_DIRS})
target_include_directories(carplay_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${OPUS_INCLUDE_DIRS}
)
target_link_libraries(carplay_core PUBLIC
    lwip_static
    OpenSSL::SSL
    OpenSSL::Crypto
    ${OPUS_LIBRARIES}
    ${AVCODEC_LIBRARIES}
    ${AVUTIL_LIBRARIES}
    Threads::Threads
)
target_compile_options(carplay_core PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)

# --- Waiting page + settings drawer (state, layout, software drawing; no GL/X11) ---
add_library(carplay_ui STATIC
    src/ui/canvas.cpp
    src/ui/app_ui.cpp
    src/input/touch_router.cpp
)
target_include_directories(carplay_ui PRIVATE ${FREETYPE_INCLUDE_DIRS})
target_link_libraries(carplay_ui PUBLIC carplay_core ${FREETYPE_LIBRARIES})
target_compile_definitions(carplay_ui PRIVATE CARPLAY_VERSION="${PROJECT_VERSION}${CARPLAY_VERSION_SUFFIX}")
target_compile_options(carplay_ui PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)

# --- Main carplayd executable ---
add_executable(carplayd
    src/app/phone_link.cpp
    src/video/vaapi_decoder.cpp
    src/video/egl_renderer.cpp
    src/video/gl_program.cpp
    src/ui/ui_compositor.cpp
    src/input/touch_input.cpp
    src/audio/audio_engine.cpp
    src/main.cpp
)
target_include_directories(carplayd PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_BINARY_DIR}/generated
    ${ALSA_INCLUDE_DIRS}
    ${OPUS_INCLUDE_DIRS}
    ${AVCODEC_INCLUDE_DIRS}
    ${AVUTIL_INCLUDE_DIRS}
    ${SWRESAMPLE_INCLUDE_DIRS}
    ${LIBVA_INCLUDE_DIRS}
    ${X11_INCLUDE_DIRS}
    ${EGL_INCLUDE_DIRS}
    ${GLESV2_INCLUDE_DIRS}
)
target_link_libraries(carplayd PRIVATE
    carplay_ui
    carplay_wireless
    carplay_core
    ${ALSA_LIBRARIES}
    ${OPUS_LIBRARIES}
    ${AVCODEC_LIBRARIES}
    ${AVUTIL_LIBRARIES}
    ${SWRESAMPLE_LIBRARIES}
    ${LIBVA_LIBRARIES}
    ${X11_LIBRARIES}
    ${EGL_LIBRARIES}
    ${GLESV2_LIBRARIES}
    Threads::Threads
    m
)
target_compile_definitions(carplayd PRIVATE CARPLAY_VERSION="${PROJECT_VERSION}${CARPLAY_VERSION_SUFFIX}")
target_compile_options(carplayd PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)

# --- Ultra-lightweight native X11 placeholder for WebApp.tesla.carplay ---
add_executable(carplay-shell
    src/shell/carplay_shell.cpp
)
target_include_directories(carplay-shell PRIVATE
    ${X11_INCLUDE_DIRS}
)
target_link_libraries(carplay-shell PRIVATE
    X11
)
target_compile_options(carplay-shell PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)

# --- Wireless CarPlay library (BSA RFCOMM + wpa_supplicant P2P-GO + DHCP/mDNS + Wireless iAP2) ---
add_library(carplay_wireless STATIC
    src/wireless/bluetooth_service.cpp
    src/wireless/lost_key.cpp
    src/wireless/bsa_client.cpp
    src/wireless/wifi_ap.cpp
    src/wireless/hotspot.cpp
    src/wireless/mini_dhcp_mdns.cpp
    src/wireless/iap2_wireless.cpp
    src/app/wireless_link.cpp
)
target_link_libraries(carplay_wireless PUBLIC
    carplay_core
    ${CMAKE_DL_LIBS}
    Threads::Threads
)
target_compile_options(carplay_wireless PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)

# --- Standalone 5s CLI probe for Apple USB QuickTime Valeria mirroring ---
add_executable(qt-mirror-probe
    src/tools/qt_mirror_probe.cpp
)
target_link_libraries(qt-mirror-probe PRIVATE carplay_core)
target_compile_options(qt-mirror-probe PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)

# --- Offline unit tests (ctest) ---
add_executable(test_qt_mirror
    tests/test_qt_mirror.cpp
)
target_link_libraries(test_qt_mirror PRIVATE carplay_core)
target_compile_options(test_qt_mirror PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)

add_executable(test_protocol
    tests/test_protocol.cpp
)
target_link_libraries(test_protocol PRIVATE carplay_core)
target_compile_options(test_protocol PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)

add_executable(test_ui
    tests/test_ui.cpp
)
target_link_libraries(test_ui PRIVATE carplay_ui)
target_compile_options(test_ui PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)

add_executable(test_media
    tests/test_media.cpp
)
target_link_libraries(test_media PRIVATE carplay_core)
target_compile_options(test_media PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)

add_executable(test_mic
    tests/test_mic.cpp
)
target_include_directories(test_mic PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(test_mic PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)

add_executable(test_wireless
    tests/test_wireless.cpp
)
target_link_libraries(test_wireless PRIVATE carplay_wireless)
target_compile_options(test_wireless PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)

add_executable(test_links
    tests/test_links.cpp
)
target_link_libraries(test_links PRIVATE carplay_wireless)
target_compile_options(test_links PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
# Plays the car's libbsa.so there
add_library(fake_bsa SHARED tests/fake_bsa.cpp)
set_target_properties(fake_bsa PROPERTIES OUTPUT_NAME bsa LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/fake)
target_include_directories(fake_bsa PRIVATE src)
target_link_libraries(fake_bsa PRIVATE Threads::Threads)
target_compile_definitions(test_links PRIVATE FAKE_BSA="$<TARGET_FILE:fake_bsa>")
add_dependencies(test_links fake_bsa)

enable_testing()
foreach(t protocol ui media mic wireless links qt_mirror)
    add_test(NAME ${t} COMMAND test_${t})
endforeach()
