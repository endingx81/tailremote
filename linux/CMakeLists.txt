cmake_minimum_required(VERSION 3.20)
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

# Reuse shared pure-C11 TailRTC with system OpenSSL 3
set(TAILRTC_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(TAILRTC_CRYPTO_BACKEND "openssl" CACHE STRING "" FORCE)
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
  src/tr_tailscale.c
  src/transfer/tr_transfer.c
  src/transfer/tr_transfer_clipboard.c
  ${TR_WOL_SOURCES}
  src/host/tr_host.c
  src/host/tr_host_http.c
  src/host/tr_tailscale_proxy_peer.c
  src/host/tr_host_status.c
  src/host/tr_host_media.c
  src/host/tr_host_offer.c
  src/host/tr_host_sessions.c
  src/host/tr_host_transfer.c
  src/host/tr_update.c
  src/capture/tr_capture_hypr.c
  src/capture/tr_capture_displays.c
  src/capture/tr_capture_wayland.c
  src/capture/tr_capture_wayland_dmabuf.c
  src/capture/tr_portal_session.c
  src/capture/tr_portal_monitor.c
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

add_executable(tailremote ${TR_LINUX_SOURCES})
target_include_directories(tailremote PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${TR_SHARED_DIR}"
  "${CMAKE_CURRENT_BINARY_DIR}"
)
if(NOT DEFINED TAILREMOTE_VERSION)
  set(TAILREMOTE_VERSION "2.0.0")
endif()
target_compile_definitions(tailremote PRIVATE
  TAILREMOTE_VERSION="${TAILREMOTE_VERSION}"
  TAILREMOTE_HAS_VAAPI=1
  _GNU_SOURCE
)
target_compile_options(tailremote PRIVATE
  -Wall -Wextra -Werror
  $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  $<$<CONFIG:Release>:${TR_RELEASE_OPT_FLAG} -ffunction-sections -fdata-sections -fvisibility=hidden -fno-exceptions -fno-unwind-tables -fno-asynchronous-unwind-tables -fomit-frame-pointer -fno-ident -fmerge-all-constants>
  $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
)
set_source_files_properties(src/encoder/tr_sw_csc.c PROPERTIES
  COMPILE_OPTIONS "$<$<CONFIG:Release>:-Os>"
)
set_source_files_properties(${TR_WL_GENERATED_SRCS} PROPERTIES COMPILE_OPTIONS "-Wno-unused-parameter")

target_link_options(tailremote PRIVATE
  $<$<CONFIG:Release>:-Wl,--gc-sections -Wl,--as-needed -Wl,--build-id=none>
  $<$<AND:$<CONFIG:Release>,$<BOOL:${TR_HAVE_LD_PACK_REL}>>:-Wl,-z,pack-relative-relocs>
  $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
)
target_link_libraries(tailremote PRIVATE
  tailrtc
  tailopus
  tailhttp
  PkgConfig::WAYLAND_CLIENT
  dl
  pthread
  m
)
if(PIPEWIRE_FOUND)
  target_compile_definitions(tailremote PRIVATE TAILREMOTE_HAS_PIPEWIRE=1)
  target_link_libraries(tailremote PRIVATE PkgConfig::PIPEWIRE)
endif()
if(SYSTEMD_FOUND)
  target_compile_definitions(tailremote PRIVATE TAILREMOTE_HAS_SDBUS=1)
  target_link_libraries(tailremote PRIVATE PkgConfig::SYSTEMD)
endif()
if(TR_HAS_FRACTIONAL_SCALE)
  target_compile_definitions(tailremote PRIVATE TAILREMOTE_HAS_FRACTIONAL_SCALE=1)
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(test_transfer_pacer tests/test_transfer_pacer.c)
  add_test(NAME test_transfer_pacer COMMAND test_transfer_pacer)

  add_executable(test_capture_fit tests/test_capture_fit.c)
  target_compile_definitions(test_capture_fit PRIVATE _GNU_SOURCE)
  target_compile_options(test_capture_fit PRIVATE -Wall -Wextra -Werror)
  add_test(NAME test_capture_fit COMMAND test_capture_fit)

  add_executable(test_input_keymap tests/test_input_keymap.c)
  target_include_directories(test_input_keymap PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
  )
  target_compile_options(test_input_keymap PRIVATE -Wall -Wextra -Werror)
  add_test(NAME test_input_keymap COMMAND test_input_keymap)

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

  add_executable(test_vdisp_lifecycle
    tests/test_vdisp_lifecycle.c
    src/capture/tr_capture_displays.c
    src/util/tr_hypr.c
    src/tr_json.c
    src/tr_proc.c
    src/util/tr_proc_spawn.c
    "${CMAKE_CURRENT_BINARY_DIR}/xdg-output-unstable-v1-protocol.c"
    "${CMAKE_CURRENT_BINARY_DIR}/xdg-output-unstable-v1-client-protocol.h"
  )
  target_include_directories(test_vdisp_lifecycle PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_BINARY_DIR}"
  )
  target_compile_definitions(test_vdisp_lifecycle PRIVATE _GNU_SOURCE)
  target_compile_options(test_vdisp_lifecycle PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(test_vdisp_lifecycle PRIVATE PkgConfig::WAYLAND_CLIENT pthread m)
  add_test(NAME test_vdisp_lifecycle COMMAND test_vdisp_lifecycle)

  if(WAYLAND_SERVER_FOUND)
    set(_xdg_out_srv_hdr "${CMAKE_CURRENT_BINARY_DIR}/xdg-output-unstable-v1-server-protocol.h")
    add_custom_command(
      OUTPUT "${_xdg_out_srv_hdr}"
      COMMAND ${WAYLAND_SCANNER} server-header
        "${WAYLAND_PROTOCOLS_DIR}/unstable/xdg-output/xdg-output-unstable-v1.xml"
        "${_xdg_out_srv_hdr}"
      DEPENDS "${WAYLAND_PROTOCOLS_DIR}/unstable/xdg-output/xdg-output-unstable-v1.xml"
      COMMENT "Generating xdg-output-unstable-v1-server-protocol.h"
    )
    add_executable(test_wl_displays
      tests/test_wl_displays.c
      src/capture/tr_capture_displays.c
      src/util/tr_hypr.c
      src/tr_json.c
      src/tr_proc.c
      src/util/tr_proc_spawn.c
      "${CMAKE_CURRENT_BINARY_DIR}/xdg-output-unstable-v1-protocol.c"
      "${CMAKE_CURRENT_BINARY_DIR}/xdg-output-unstable-v1-client-protocol.h"
      "${_xdg_out_srv_hdr}"
    )
    target_include_directories(test_wl_displays PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/include"
      "${CMAKE_CURRENT_SOURCE_DIR}/src"
      "${CMAKE_CURRENT_BINARY_DIR}"
    )
    target_compile_definitions(test_wl_displays PRIVATE _GNU_SOURCE)
    target_compile_options(test_wl_displays PRIVATE
      -Wall -Wextra -Werror
      $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
    )
    target_link_libraries(test_wl_displays PRIVATE
      PkgConfig::WAYLAND_CLIENT
      PkgConfig::WAYLAND_SERVER
      pthread
      m
    )
    add_test(NAME test_wl_displays COMMAND test_wl_displays)

    set(_sc_srv_hdr "${CMAKE_CURRENT_BINARY_DIR}/wlr-screencopy-unstable-v1-server-protocol.h")
    add_custom_command(
      OUTPUT "${_sc_srv_hdr}"
      COMMAND ${WAYLAND_SCANNER} server-header
        "${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-screencopy-unstable-v1.xml"
        "${_sc_srv_hdr}"
      DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-screencopy-unstable-v1.xml"
      COMMENT "Generating wlr-screencopy-unstable-v1-server-protocol.h"
    )
    add_executable(test_wl_capture_hotplug
      tests/test_wl_capture_hotplug.c
      src/capture/tr_capture_wayland.c
      src/capture/tr_capture_wayland_dmabuf.c
      src/capture/tr_capture_displays.c
      src/util/tr_hypr.c
      src/tr_json.c
      src/tr_proc.c
      src/util/tr_proc_spawn.c
      "${CMAKE_CURRENT_BINARY_DIR}/wlr-screencopy-unstable-v1-protocol.c"
      "${CMAKE_CURRENT_BINARY_DIR}/wlr-screencopy-unstable-v1-client-protocol.h"
      "${CMAKE_CURRENT_BINARY_DIR}/linux-dmabuf-unstable-v1-protocol.c"
      "${CMAKE_CURRENT_BINARY_DIR}/linux-dmabuf-unstable-v1-client-protocol.h"
      "${CMAKE_CURRENT_BINARY_DIR}/idle-inhibit-unstable-v1-protocol.c"
      "${CMAKE_CURRENT_BINARY_DIR}/idle-inhibit-unstable-v1-client-protocol.h"
      "${CMAKE_CURRENT_BINARY_DIR}/xdg-output-unstable-v1-protocol.c"
      "${CMAKE_CURRENT_BINARY_DIR}/xdg-output-unstable-v1-client-protocol.h"
      "${_sc_srv_hdr}"
    )
    target_include_directories(test_wl_capture_hotplug PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/include"
      "${CMAKE_CURRENT_SOURCE_DIR}/src"
      "${CMAKE_CURRENT_BINARY_DIR}"
    )
    target_compile_definitions(test_wl_capture_hotplug PRIVATE _GNU_SOURCE)
    target_compile_options(test_wl_capture_hotplug PRIVATE
      -Wall -Wextra -Werror
      $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
    )
    target_link_libraries(test_wl_capture_hotplug PRIVATE
      PkgConfig::WAYLAND_CLIENT
      PkgConfig::WAYLAND_SERVER
      dl
      pthread
      m
    )
    add_test(NAME test_wl_capture_hotplug COMMAND test_wl_capture_hotplug)

    set(_vptr_srv_hdr "${CMAKE_CURRENT_BINARY_DIR}/wlr-virtual-pointer-unstable-v1-server-protocol.h")
    add_custom_command(
      OUTPUT "${_vptr_srv_hdr}"
      COMMAND ${WAYLAND_SCANNER} server-header
        "${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-virtual-pointer-unstable-v1.xml"
        "${_vptr_srv_hdr}"
      DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-virtual-pointer-unstable-v1.xml"
      COMMENT "Generating wlr-virtual-pointer-unstable-v1-server-protocol.h"
    )
    add_executable(test_wl_input_output
      tests/test_wl_input_output.c
      src/capture/tr_capture_displays.c
      src/tr_input_wayland.c
      src/tr_input_keyboard.c
      src/input/tr_input_outputs.c
      src/input/tr_input_portal.c
      src/input/tr_input_xkb.c
      src/input/tr_input_hypr.c
      src/util/tr_hypr.c
      src/tr_json.c
      src/tr_proc.c
      src/util/tr_proc_spawn.c
      "${CMAKE_CURRENT_BINARY_DIR}/xdg-output-unstable-v1-protocol.c"
      "${CMAKE_CURRENT_BINARY_DIR}/xdg-output-unstable-v1-client-protocol.h"
      "${CMAKE_CURRENT_BINARY_DIR}/wlr-virtual-pointer-unstable-v1-protocol.c"
      "${CMAKE_CURRENT_BINARY_DIR}/wlr-virtual-pointer-unstable-v1-client-protocol.h"
      "${CMAKE_CURRENT_BINARY_DIR}/virtual-keyboard-unstable-v1-protocol.c"
      "${CMAKE_CURRENT_BINARY_DIR}/virtual-keyboard-unstable-v1-client-protocol.h"
      "${CMAKE_CURRENT_BINARY_DIR}/idle-inhibit-unstable-v1-protocol.c"
      "${CMAKE_CURRENT_BINARY_DIR}/idle-inhibit-unstable-v1-client-protocol.h"
      "${_xdg_out_srv_hdr}"
      "${_vptr_srv_hdr}"
    )
    target_include_directories(test_wl_input_output PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/include"
      "${CMAKE_CURRENT_SOURCE_DIR}/src"
      "${CMAKE_CURRENT_BINARY_DIR}"
    )
    target_compile_definitions(test_wl_input_output PRIVATE _GNU_SOURCE)
    target_compile_options(test_wl_input_output PRIVATE
      -Wall -Wextra -Werror
      $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
    )
    target_link_libraries(test_wl_input_output PRIVATE
      PkgConfig::WAYLAND_CLIENT
      PkgConfig::WAYLAND_SERVER
      dl
      pthread
      m
    )
    add_test(NAME test_wl_input_output COMMAND test_wl_input_output)

    set(_xdg_shell_srv_hdr "${CMAKE_CURRENT_BINARY_DIR}/xdg-shell-server-protocol.h")
    add_custom_command(
      OUTPUT "${_xdg_shell_srv_hdr}"
      COMMAND ${WAYLAND_SCANNER} server-header
        "${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml"
        "${_xdg_shell_srv_hdr}"
      DEPENDS "${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml"
      COMMENT "Generating xdg-shell-server-protocol.h"
    )
    set(_xdg_deco_srv_hdr "${CMAKE_CURRENT_BINARY_DIR}/xdg-decoration-unstable-v1-server-protocol.h")
    add_custom_command(
      OUTPUT "${_xdg_deco_srv_hdr}"
      COMMAND ${WAYLAND_SCANNER} server-header
        "${WAYLAND_PROTOCOLS_DIR}/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml"
        "${_xdg_deco_srv_hdr}"
      DEPENDS "${WAYLAND_PROTOCOLS_DIR}/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml"
      COMMENT "Generating xdg-decoration-unstable-v1-server-protocol.h"
    )
    set(_panel_csd_extra_srcs "")
    if(TR_HAS_FRACTIONAL_SCALE)
      set(_frac_srv_hdr "${CMAKE_CURRENT_BINARY_DIR}/fractional-scale-v1-server-protocol.h")
      add_custom_command(
        OUTPUT "${_frac_srv_hdr}"
        COMMAND ${WAYLAND_SCANNER} server-header
          "${TR_WL_FRACTIONAL_XML}"
          "${_frac_srv_hdr}"
        DEPENDS "${TR_WL_FRACTIONAL_XML}"
        COMMENT "Generating fractional-scale-v1-server-protocol.h"
      )
      set(_vp_srv_hdr "${CMAKE_CURRENT_BINARY_DIR}/viewporter-server-protocol.h")
      add_custom_command(
        OUTPUT "${_vp_srv_hdr}"
        COMMAND ${WAYLAND_SCANNER} server-header
          "${TR_WL_VIEWPORTER_XML}"
          "${_vp_srv_hdr}"
        DEPENDS "${TR_WL_VIEWPORTER_XML}"
        COMMENT "Generating viewporter-server-protocol.h"
      )
      list(APPEND _panel_csd_extra_srcs
        "${CMAKE_CURRENT_BINARY_DIR}/fractional-scale-v1-protocol.c"
        "${CMAKE_CURRENT_BINARY_DIR}/fractional-scale-v1-client-protocol.h"
        "${CMAKE_CURRENT_BINARY_DIR}/viewporter-protocol.c"
        "${CMAKE_CURRENT_BINARY_DIR}/viewporter-client-protocol.h"
        "${_frac_srv_hdr}"
        "${_vp_srv_hdr}"
      )
    endif()
    add_executable(test_wl_panel_csd
      tests/test_wl_panel_csd.c
      src/panel/tr_panel_wayland.c
      src/panel/tr_panel_events.c
      src/panel/tr_panel_actions.c
      src/panel/tr_panel_browser.c
      src/panel/tr_panel_peer_actions.c
      src/panel/tr_panel_peers.c
      src/panel/tr_panel_theme.c
      src/panel/tr_panel_runtime.c
      src/panel/tr_panel_state.c
      src/panel/tr_panel_layout.c
      src/panel/tr_panel_draw.c
      src/panel/tr_panel_render.c
      src/panel/tr_panel_update_sheet.c
      src/capture/tr_capture_displays.c
      src/host/tr_update.c
      src/tr_omarchy.c
      src/tr_settings.c
      src/tr_tailscale.c
      src/tr_json.c
      src/tr_proc.c
      src/util/tr_proc_spawn.c
      src/util/tr_curl.c
      src/util/tr_hypr.c
      ${TR_WOL_SOURCES}
      "${TR_SHARED_DIR}/MiniQr.c"
      "${CMAKE_CURRENT_BINARY_DIR}/xdg-shell-protocol.c"
      "${CMAKE_CURRENT_BINARY_DIR}/xdg-shell-client-protocol.h"
      "${CMAKE_CURRENT_BINARY_DIR}/xdg-decoration-unstable-v1-protocol.c"
      "${CMAKE_CURRENT_BINARY_DIR}/xdg-decoration-unstable-v1-client-protocol.h"
      "${CMAKE_CURRENT_BINARY_DIR}/xdg-output-unstable-v1-protocol.c"
      "${CMAKE_CURRENT_BINARY_DIR}/xdg-output-unstable-v1-client-protocol.h"
      "${_xdg_shell_srv_hdr}"
      "${_xdg_deco_srv_hdr}"
      ${_panel_csd_extra_srcs}
    )
    target_include_directories(test_wl_panel_csd PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/include"
      "${CMAKE_CURRENT_SOURCE_DIR}/src"
      "${TR_SHARED_DIR}"
      "${CMAKE_CURRENT_BINARY_DIR}"
    )
    target_compile_definitions(test_wl_panel_csd PRIVATE
      TAILREMOTE_VERSION="${TAILREMOTE_VERSION}"
      _GNU_SOURCE
    )
    target_compile_options(test_wl_panel_csd PRIVATE
      -Wall -Wextra -Werror
      $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
    )
    target_link_libraries(test_wl_panel_csd PRIVATE
      PkgConfig::WAYLAND_CLIENT
      PkgConfig::WAYLAND_SERVER
      dl
      pthread
      m
    )
    if(SYSTEMD_FOUND)
      target_compile_definitions(test_wl_panel_csd PRIVATE TAILREMOTE_HAS_SDBUS=1)
      target_link_libraries(test_wl_panel_csd PRIVATE PkgConfig::SYSTEMD)
    endif()
    if(TR_HAS_FRACTIONAL_SCALE)
      target_compile_definitions(test_wl_panel_csd PRIVATE TAILREMOTE_HAS_FRACTIONAL_SCALE=1)
    endif()
    add_test(NAME test_wl_panel_csd COMMAND test_wl_panel_csd)
  endif()

  add_executable(test_update_check
    tests/test_update_check.c
    src/host/tr_update.c
    src/panel/tr_panel_layout.c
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
  add_test(NAME test_update_check COMMAND test_update_check $<TARGET_FILE:tailremote>)

  add_executable(test_panel_browser
    tests/test_panel_browser.c
    src/panel/tr_panel_browser.c
  )
  target_include_directories(test_panel_browser PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_panel_browser PRIVATE _GNU_SOURCE)
  target_compile_options(test_panel_browser PRIVATE -Wall -Wextra -Werror)
  add_test(NAME test_panel_browser COMMAND test_panel_browser)

  add_executable(test_systemd_autostart
    tests/test_systemd_autostart.c
    src/panel/tr_panel_state.c
    src/capture/tr_capture_displays.c
    src/tr_tailscale.c
    src/tr_settings.c
    src/tr_json.c
    src/tr_proc.c
    src/util/tr_proc_spawn.c
    src/util/tr_hypr.c
    "${TR_SHARED_DIR}/MiniQr.c"
    "${CMAKE_CURRENT_BINARY_DIR}/xdg-output-unstable-v1-protocol.c"
    "${CMAKE_CURRENT_BINARY_DIR}/xdg-output-unstable-v1-client-protocol.h"
  )
  target_include_directories(test_systemd_autostart PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${TR_SHARED_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}"
  )
  target_compile_definitions(test_systemd_autostart PRIVATE
    _GNU_SOURCE
    TAILREMOTE_VERSION="${TAILREMOTE_VERSION}"
    TAILREMOTE_SERVICE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/packaging/tailremote-host.service"
  )
  target_compile_options(test_systemd_autostart PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(test_systemd_autostart PRIVATE
    PkgConfig::WAYLAND_CLIENT
    pthread
    m
  )
  add_test(NAME test_systemd_autostart COMMAND test_systemd_autostart)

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
    src/encoder/tr_encoder.c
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
    src/capture/tr_portal_monitor.c
    src/capture/tr_portal_dbus_input.c
    src/capture/tr_capture_pipewire.c
    src/capture/tr_capture_pipewire_cursor.c
    src/input/tr_input_portal.c
    src/input/tr_input_xkb.c
    src/tr_settings.c
    src/tr_json.c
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
    target_compile_definitions(test_portal_pipewire PRIVATE TAILREMOTE_HAS_PIPEWIRE=1)
    target_link_libraries(test_portal_pipewire PRIVATE PkgConfig::PIPEWIRE)
  endif()
  if(SYSTEMD_FOUND)
    target_compile_definitions(test_portal_pipewire PRIVATE TAILREMOTE_HAS_SDBUS=1)
    target_link_libraries(test_portal_pipewire PRIVATE PkgConfig::SYSTEMD)
  endif()
  add_test(NAME test_portal_pipewire COMMAND test_portal_pipewire)

  add_executable(test_diag
    tests/test_diag.c
    src/util/tr_diag.c
  )
  target_include_directories(test_diag PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_diag PRIVATE _GNU_SOURCE)
  target_compile_options(test_diag PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  if(SYSTEMD_FOUND)
    target_compile_definitions(test_diag PRIVATE TAILREMOTE_HAS_SDBUS=1)
    target_link_libraries(test_diag PRIVATE PkgConfig::SYSTEMD)
  endif()
  add_test(NAME test_diag COMMAND test_diag)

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
