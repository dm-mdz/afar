cmake_minimum_required(VERSION 3.20)
project(Afar_C LANGUAGES C)

option(AF_MEM_DEBUG "Enable libdm DM_MEM_DEBUG leak and guard tracking" OFF)
option(AF_BUILD_TESTS "Build cross-platform and Windows unit tests" ON)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(AF_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(AF_THIRD_DIR "${AF_ROOT}/public/third")
set(AF_DM_DIR "${AF_ROOT}/public/dm/libdm")
set(AF_DMC_DIR "${AF_ROOT}/public/dm/plug/dmc")
set(AF_PROTO_DIR "${AF_ROOT}/public/proto/af_direct_proto")

if(MSVC)
  set(AF_FIRST_PARTY_FLAGS
      /std:c11 /experimental:c11atomics /utf-8 /W4 /WX
      /external:anglebrackets
      "/external:I${AF_THIRD_DIR}/mbedtls/include"
      "/external:I${AF_THIRD_DIR}/libuv/include"
      "/external:I${AF_THIRD_DIR}/llhttp/include"
      "/external:I${AF_THIRD_DIR}/yyjson/src"
      "/external:I${AF_THIRD_DIR}/opus/include"
      "/external:I${AF_DM_DIR}/include"
      /external:W0
      /D_CRT_SECURE_NO_WARNINGS /DWIN32_LEAN_AND_MEAN /DNOMINMAX /DCOBJMACROS)
  set(AF_DM_FLAGS
      /std:c11 /experimental:c11atomics /utf-8 /W3 /wd4200 /wd4201 /wd4127
      /D_CRT_SECURE_NO_WARNINGS /Dmax_align_t=double)
  set(AF_THIRD_FLAGS /utf-8 /W0 /D_CRT_SECURE_NO_WARNINGS)
else()
  set(AF_FIRST_PARTY_FLAGS -std=c11 -Wall -Wextra -Werror)
  set(AF_DM_FLAGS -std=c11 -Wall -Wextra)
  set(AF_THIRD_FLAGS -std=c11)
  if(UNIX AND NOT APPLE)
    list(APPEND AF_FIRST_PARTY_FLAGS -D_GNU_SOURCE $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>)
    list(APPEND AF_DM_FLAGS -D_GNU_SOURCE)
  endif()
endif()

set(AF_DM_DEFS "")
if(AF_MEM_DEBUG)
  list(APPEND AF_DM_DEFS DM_MEM_DEBUG=1)
endif()

# ----------------------------------------------------------------------------
# 1. Third-party static libraries (zero upstream source edits, /WX disabled)
# ----------------------------------------------------------------------------
set(LIBUV_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LIBUV_BUILD_BENCH OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory("${AF_THIRD_DIR}/libuv" "${CMAKE_BINARY_DIR}/third/libuv" EXCLUDE_FROM_ALL)

set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
set(DISABLE_PACKAGE_CONFIG_AND_INSTALL ON CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(AF_SAVED_C_FLAGS "${CMAKE_C_FLAGS}")
if(MSVC)
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} /std:c11 /utf-8 /W0 /I\"${AF_THIRD_DIR}\" /DMBEDTLS_USER_CONFIG_FILE=\\\"mbedtls_user_config.h\\\"")
else()
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -I\"${AF_THIRD_DIR}\" -DMBEDTLS_USER_CONFIG_FILE=\\\"mbedtls_user_config.h\\\"")
endif()
add_subdirectory("${AF_THIRD_DIR}/mbedtls" "${CMAKE_BINARY_DIR}/third/mbedtls" EXCLUDE_FROM_ALL)
set(CMAKE_C_FLAGS "${AF_SAVED_C_FLAGS}")
foreach(_mb mbedcrypto mbedx509 mbedtls)
  if(TARGET ${_mb})
    target_include_directories(${_mb} PUBLIC "${AF_THIRD_DIR}")
    target_compile_definitions(${_mb} PUBLIC "MBEDTLS_USER_CONFIG_FILE=\"mbedtls_user_config.h\"")
    if(UNIX AND NOT APPLE)
      target_compile_options(${_mb} PRIVATE -O2)
    endif()
  endif()
endforeach()

add_library(af_llhttp STATIC
  "${AF_THIRD_DIR}/llhttp/src/llhttp.c"
  "${AF_THIRD_DIR}/llhttp/src/api.c"
  "${AF_THIRD_DIR}/llhttp/src/http.c"
)
target_include_directories(af_llhttp PUBLIC "${AF_THIRD_DIR}/llhttp/include")
target_compile_options(af_llhttp PRIVATE ${AF_THIRD_FLAGS})

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_DRED OFF CACHE BOOL "" FORCE)
set(OPUS_OSCE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
add_subdirectory("${AF_THIRD_DIR}/opus" "${CMAKE_BINARY_DIR}/third/opus" EXCLUDE_FROM_ALL)
if(TARGET opus)
  target_compile_options(opus PRIVATE ${AF_THIRD_FLAGS})
endif()

# ----------------------------------------------------------------------------
# 2. libdm v2.1.0 + dmc (VENDOR.txt 8-file zero-intrusion lock, /WX disabled)
# ----------------------------------------------------------------------------
file(GLOB_RECURSE AF_DM_INFRA_SRC "${AF_DM_DIR}/src/infra/*.c")
file(GLOB_RECURSE AF_DM_RUNTIME_SRC "${AF_DM_DIR}/src/runtime/*.c")
if(WIN32)
  set(AF_DM_OS_SRC
    "${AF_DM_DIR}/src/os/os_common.c"
    "${AF_DM_DIR}/src/os/os_info.c"
    "${AF_DM_DIR}/src/os/os_win.c"
  )
elseif(APPLE)
  set(AF_DM_OS_SRC
    "${AF_DM_DIR}/src/os/os_common.c"
    "${AF_DM_DIR}/src/os/os_info.c"
    "${AF_DM_DIR}/src/os/os_mac.c"
  )
else()
  set(AF_DM_OS_SRC
    "${AF_DM_DIR}/src/os/os_common.c"
    "${AF_DM_DIR}/src/os/os_info.c"
    "${AF_DM_DIR}/src/os/os_linux.c"
  )
endif()

add_library(libdm_core STATIC ${AF_DM_INFRA_SRC} ${AF_DM_RUNTIME_SRC} ${AF_DM_OS_SRC})
target_include_directories(libdm_core
  SYSTEM PUBLIC "${AF_DM_DIR}/include" "${AF_THIRD_DIR}/yyjson/src"
  PRIVATE "${AF_DM_DIR}/src" "${AF_THIRD_DIR}/libuv/include"
)
target_compile_options(libdm_core PRIVATE ${AF_DM_FLAGS})
target_compile_definitions(libdm_core PUBLIC ${AF_DM_DEFS})
target_link_libraries(libdm_core PUBLIC uv_a)

add_library(libdm_crypto STATIC
  "${AF_DM_DIR}/src/crypto/dm_crypto.c"
  "${AF_THIRD_DIR}/monocypher/monocypher.c"
  "${AF_THIRD_DIR}/monocypher/monocypher-ed25519.c"
)
target_include_directories(libdm_crypto
  PUBLIC "${AF_DM_DIR}/include"
  PRIVATE "${AF_DM_DIR}/src" "${AF_THIRD_DIR}/monocypher"
)
target_compile_options(libdm_crypto PRIVATE ${AF_DM_FLAGS})
target_compile_definitions(libdm_crypto PUBLIC ${AF_DM_DEFS})
target_link_libraries(libdm_crypto PUBLIC mbedtls mbedx509 mbedcrypto)

add_library(libdm_json STATIC
  "${AF_DM_DIR}/src/storage/json.c"
  "${AF_THIRD_DIR}/yyjson/src/yyjson.c"
)
target_include_directories(libdm_json
  PUBLIC "${AF_DM_DIR}/include" "${AF_THIRD_DIR}/yyjson/src"
  PRIVATE "${AF_DM_DIR}/src"
)
target_compile_options(libdm_json PRIVATE ${AF_DM_FLAGS})
target_compile_definitions(libdm_json PUBLIC ${AF_DM_DEFS})
target_link_libraries(libdm_json PUBLIC libdm_core)

file(GLOB_RECURSE AF_DM_NET_SRC
  "${AF_DM_DIR}/src/transport/*.c"
  "${AF_DM_DIR}/src/rpc/*.c"
)
add_library(libdm_net STATIC ${AF_DM_NET_SRC})
target_include_directories(libdm_net
  PUBLIC "${AF_DM_DIR}/include"
  PRIVATE "${AF_DM_DIR}/src" "${AF_THIRD_DIR}/llhttp/include" "${AF_THIRD_DIR}/libuv/include"
)
target_compile_options(libdm_net PRIVATE ${AF_DM_FLAGS})
target_compile_definitions(libdm_net PUBLIC ${AF_DM_DEFS})
target_link_libraries(libdm_net PUBLIC libdm_json libdm_core af_llhttp uv_a)

add_library(libdmc_proto STATIC
  "${AF_DMC_DIR}/src/dmc_proto.c"
  "${AF_DMC_DIR}/src/dmc_frame_sync.c"
)
target_include_directories(libdmc_proto PUBLIC "${AF_DMC_DIR}/include" "${AF_DM_DIR}/include")
target_compile_options(libdmc_proto PRIVATE ${AF_DM_FLAGS})
target_compile_definitions(libdmc_proto PUBLIC ${AF_DM_DEFS})

set(AF_DMC_CLIENT_SRC
  "${AF_DMC_DIR}/src/dmc_transport.c"
  "${AF_DMC_DIR}/src/dmc_transport_serial.c"
  "${AF_DMC_DIR}/src/dmc_client.c"
  "${AF_DMC_DIR}/src/dmc_client_rpc.c"
)
if(UNIX AND NOT APPLE)
  list(APPEND AF_DMC_CLIENT_SRC "${AF_DMC_DIR}/src/dmc_serial_linux_baud.c")
endif()
add_library(libdmc_client STATIC ${AF_DMC_CLIENT_SRC})
target_include_directories(libdmc_client
  PUBLIC "${AF_DMC_DIR}/include" "${AF_DM_DIR}/include" "${AF_THIRD_DIR}/yyjson/src"
)
target_compile_options(libdmc_client PRIVATE ${AF_DM_FLAGS})
target_compile_definitions(libdmc_client PUBLIC ${AF_DM_DEFS})
target_link_libraries(libdmc_client PUBLIC libdmc_proto libdm_json libdm_core)

set(AF_LIBDM_LIBS libdm_net libdm_json libdm_crypto libdm_core af_llhttp mbedtls mbedx509 mbedcrypto uv_a)
if(UNIX AND NOT APPLE)
  list(APPEND AF_LIBDM_LIBS m dl pthread)
endif()

# ----------------------------------------------------------------------------
# 3. Apache-2.0 standalone direct protocol library
# ----------------------------------------------------------------------------
add_library(af_direct_proto STATIC
  "${AF_PROTO_DIR}/af_direct_proto.c"
  "${AF_PROTO_DIR}/af_vid_udp.c"
  "${AF_PROTO_DIR}/af_aud_udp.c"
)
target_include_directories(af_direct_proto PUBLIC "${AF_PROTO_DIR}")
target_compile_options(af_direct_proto PRIVATE ${AF_FIRST_PARTY_FLAGS})

# ----------------------------------------------------------------------------
# 4. Windows L1 platform layer (src/plat/win/)
# ----------------------------------------------------------------------------
if(WIN32)
  set(AF_WIN_SYS_LIBS
    ws2_32 iphlpapi userenv psapi bcrypt advapi32 shell32 user32 gdi32 cfgmgr32
    ole32 oleaut32 uuid d3d11 dxgi mfplat mfuuid mfreadwrite evr
    dnsapi wtsapi32 avrt shlwapi winmm runtimeobject mmdevapi propsys
  )
  add_library(af_plat STATIC
    src/plat/af_mac_touch_fsm.c
    src/plat/win/af_win_os.c
    src/plat/win/af_win_svc.c
    src/plat/win/af_win_usb.c
    src/plat/win/af_win_mdns.c
    src/plat/win/af_win_env.c
    src/plat/win/af_win_disp.c
    src/plat/win/af_win_disp_ccd.c
    src/plat/win/af_win_vdd.c
    src/plat/win/af_win_cursor.c
    src/plat/win/af_win_stream.c
    src/plat/win/af_win_stream_pipe.c
    src/plat/win/af_win_stream_diag.c
    src/plat/win/af_win_cap_worker.c
    src/plat/win/af_win_wgc.c
    src/plat/win/af_win_ayuv.c
    src/plat/win/af_win_hevc_nalu.c
    src/plat/win/af_win_mf_hevc.c
    src/plat/win/af_win_inject.c
    src/plat/win/af_win_sec_inject.c
    src/plat/win/af_win_touch.c
    src/plat/win/af_win_audio.c
    src/plat/win/af_win_audio_conv.c
    src/plat/win/af_win_audio_up.c
    src/plat/win/af_win_clip.c
    src/plat/win/af_win_stubs.c
  )
  target_include_directories(af_plat PRIVATE
    "${AF_ROOT}/src"
    "${AF_ROOT}/src/plat/win"
    "${AF_ROOT}/driver/win/AfarVDD"
  )
  target_compile_options(af_plat PRIVATE ${AF_FIRST_PARTY_FLAGS})
  target_link_libraries(af_plat PUBLIC af_direct_proto ${AF_LIBDM_LIBS} ${AF_WIN_SYS_LIBS})
elseif(UNIX AND NOT APPLE)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(AF_LIN_PLAT REQUIRED IMPORTED_TARGET
    gio-2.0
    gio-unix-2.0
    libpipewire-0.3
    libva
    libva-drm
    libdrm
    avahi-client
    libei-1.0
    xkbcommon
    egl
  )
  add_library(af_plat STATIC
    src/plat/af_mac_touch_fsm.c
    src/plat/linux/af_lin_os.c
    src/plat/linux/af_lin_env.c
    src/plat/linux/af_lin_svc.c
    src/plat/linux/af_lin_mdns.c
    src/plat/linux/af_lin_usb.c
    src/plat/linux/af_lin_clip.c
    src/plat/linux/af_lin_stubs.c
    src/plat/linux/af_lin_portal.c
    src/plat/linux/af_lin_unlock.c
    src/plat/linux/af_lin_disp.c
    src/plat/linux/af_lin_disp_state.c
    src/plat/linux/af_lin_disp_layout.c
    src/plat/linux/af_lin_vd.c
    src/plat/linux/af_lin_inject.c
    src/plat/linux/af_lin_touch.c
    src/plat/linux/af_lin_pw_cap.c
    src/plat/linux/af_lin_hevc_nalu.c
    src/plat/linux/af_lin_enc.c
    src/plat/linux/af_lin_enc_nvenc.c
    src/plat/linux/af_lin_enc_vaapi.c
    src/plat/linux/af_lin_stream.c
    src/plat/linux/af_lin_audio.c
    src/plat/linux/af_lin_audio_up.c
  )
  target_include_directories(af_plat PRIVATE
    "${AF_ROOT}/src"
    "${AF_ROOT}/src/plat/linux"
  )
  target_compile_options(af_plat PRIVATE ${AF_FIRST_PARTY_FLAGS})
  target_link_libraries(af_plat PUBLIC af_direct_proto ${AF_LIBDM_LIBS} PkgConfig::AF_LIN_PLAT m dl pthread)
endif()

# ----------------------------------------------------------------------------
# 5. L1 base, L2 services, L3 business, and Windows shell
# ----------------------------------------------------------------------------
add_library(af_base STATIC
  src/af_store.c
  src/base/af_https_srv.c
  src/base/af_https_conn.c
)
target_include_directories(af_base PUBLIC "${AF_ROOT}/src")
target_compile_options(af_base PRIVATE ${AF_FIRST_PARTY_FLAGS})
target_link_libraries(af_base PUBLIC ${AF_LIBDM_LIBS})

add_library(af_auth STATIC
  src/auth/af_auth_cert.c
  src/auth/af_auth_store.c
  src/auth/af_auth_pair.c
  src/auth/af_auth_unlock.c
  src/auth/af_auth_mod.c
)
target_include_directories(af_auth PRIVATE "${AF_ROOT}/src")
target_compile_options(af_auth PRIVATE ${AF_FIRST_PARTY_FLAGS})
target_link_libraries(af_auth PUBLIC af_base af_plat ${AF_LIBDM_LIBS})

add_library(af_env STATIC src/env/af_env_mod.c)
target_include_directories(af_env PRIVATE "${AF_ROOT}/src")
target_compile_options(af_env PRIVATE ${AF_FIRST_PARTY_FLAGS})
target_link_libraries(af_env PUBLIC af_base af_plat ${AF_LIBDM_LIBS})

add_library(af_display STATIC
  src/display/af_display_algo.c
  src/display/af_display_vd.c
  src/display/af_display_phys.c
  src/display/af_display_layout.c
  src/display/af_display_mode.c
  src/display/af_display_geometry.c
  src/display/af_display_jobs.c
  src/display/af_display_direct.c
  src/display/af_display_mod.c
)
target_include_directories(af_display PRIVATE "${AF_ROOT}/src")
target_compile_options(af_display PRIVATE ${AF_FIRST_PARTY_FLAGS})
target_link_libraries(af_display PUBLIC af_base af_plat ${AF_LIBDM_LIBS})

add_library(af_sidecar STATIC src/sidecar/af_sidecar_mod.c)
target_include_directories(af_sidecar PRIVATE "${AF_ROOT}/src")
target_compile_options(af_sidecar PRIVATE ${AF_FIRST_PARTY_FLAGS})
target_link_libraries(af_sidecar PUBLIC af_base af_plat ${AF_LIBDM_LIBS})

add_library(af_power STATIC src/power/af_power_mod.c)
target_include_directories(af_power PRIVATE "${AF_ROOT}/src")
target_compile_options(af_power PRIVATE ${AF_FIRST_PARTY_FLAGS})
target_link_libraries(af_power PUBLIC af_base af_plat ${AF_LIBDM_LIBS})

add_library(af_kbd STATIC
  src/kbd/af_kbd_flow.c
  src/kbd/af_kbd_filter.c
  src/kbd/af_kbd_mod.c
)
target_include_directories(af_kbd PRIVATE "${AF_ROOT}/src")
target_compile_options(af_kbd PRIVATE ${AF_FIRST_PARTY_FLAGS})
target_link_libraries(af_kbd PUBLIC af_auth af_base af_plat ${AF_LIBDM_LIBS})

add_library(af_stream STATIC
  src/stream/af_stream_mod.c
  src/stream/af_stream_tx.c
  src/stream/af_stream_br.c
)
target_include_directories(af_stream PRIVATE "${AF_ROOT}/src")
target_compile_options(af_stream PRIVATE ${AF_FIRST_PARTY_FLAGS})
target_link_libraries(af_stream PUBLIC af_direct_proto af_base af_plat ${AF_LIBDM_LIBS})

add_library(af_input STATIC
  src/input/af_input_mod.c
  src/input/af_input_udp.c
  src/input/af_input_inject.c
)
target_include_directories(af_input PRIVATE "${AF_ROOT}/src")
target_compile_options(af_input PRIVATE ${AF_FIRST_PARTY_FLAGS})
target_link_libraries(af_input PUBLIC af_direct_proto af_base af_plat ${AF_LIBDM_LIBS})

add_library(af_audio STATIC
  src/audio/af_audio_mod.c
  src/audio/af_audio_tx.c
  src/audio/af_audio_rx.c
)
target_include_directories(af_audio PRIVATE "${AF_ROOT}/src")
target_compile_options(af_audio PRIVATE ${AF_FIRST_PARTY_FLAGS})
target_link_libraries(af_audio PUBLIC af_direct_proto af_base af_plat opus ${AF_LIBDM_LIBS})

add_library(af_session STATIC
  src/session/af_session_front.c
  src/session/af_session_http.c
  src/session/af_session_mod.c
  src/session/af_session_direct.c
  src/session/af_session_direct_aux.c
  src/session/af_session_disp.c
  src/session/af_session_clip.c
)
target_include_directories(af_session PRIVATE "${AF_ROOT}/src")
target_compile_options(af_session PRIVATE ${AF_FIRST_PARTY_FLAGS})
target_link_libraries(af_session PUBLIC
  af_auth af_env af_display af_sidecar af_power af_kbd af_stream af_input af_audio
  af_base af_plat af_direct_proto opus
)

add_library(af_setup STATIC
  src/setup/af_setup_scripts.c
  src/setup/af_setup_mod.c
)
target_include_directories(af_setup PRIVATE "${AF_ROOT}/src")
target_compile_options(af_setup PRIVATE ${AF_FIRST_PARTY_FLAGS})
target_link_libraries(af_setup PUBLIC af_auth af_env af_sidecar af_base af_plat ${AF_LIBDM_LIBS})

add_library(af_app_ext STATIC
  src/af_cli.c
  src/af_migrate.c
)
target_include_directories(af_app_ext PRIVATE "${AF_ROOT}/src" "${AF_ROOT}/shell")
target_compile_options(af_app_ext PRIVATE ${AF_FIRST_PARTY_FLAGS})
target_link_libraries(af_app_ext PUBLIC af_power af_base af_plat libdmc_client ${AF_LIBDM_LIBS})

if(WIN32)
  add_library(af_shell STATIC
    shell/win/af_win_app.c
    shell/win/af_win_tray.c
    shell/win/af_win_wnd.c
    shell/win/af_win_wnd_model.c
    shell/win/af_win_wnd_gfx.c
    shell/win/af_win_wnd_draw.c
  )
  target_include_directories(af_shell PRIVATE "${AF_ROOT}/src" "${AF_ROOT}/shell")
  target_compile_options(af_shell PRIVATE ${AF_FIRST_PARTY_FLAGS})
  target_link_libraries(af_shell PUBLIC af_base af_plat libdmc_client ${AF_LIBDM_LIBS} gdiplus dwmapi)
elseif(UNIX AND NOT APPLE)
  pkg_check_modules(AF_LIN_SHELL REQUIRED IMPORTED_TARGET
    gtk4
    webkitgtk-6.0
    gio-2.0
    gio-unix-2.0
  )
  add_library(af_shell STATIC
    shell/linux/af_lin_app.c
    shell/linux/af_lin_tray.c
    shell/linux/af_lin_win.c
    shell/linux/af_lin_arrange.c
  )
  target_include_directories(af_shell PRIVATE
    "${AF_ROOT}/src"
    "${AF_ROOT}/shell"
    "${AF_ROOT}/shell/linux"
  )
  target_compile_options(af_shell PRIVATE ${AF_FIRST_PARTY_FLAGS})
  target_link_libraries(af_shell PUBLIC af_base af_plat libdmc_client ${AF_LIBDM_LIBS} PkgConfig::AF_LIN_SHELL)
endif()

# ----------------------------------------------------------------------------
# 6. Host Agent executable: afar-agent.exe
# ----------------------------------------------------------------------------
set(AF_AGENT_SRC src/main.c)
if(WIN32 AND EXISTS "${AF_ROOT}/shell/win/afar.manifest")
  list(APPEND AF_AGENT_SRC shell/win/afar.manifest)
endif()
if(WIN32 AND EXISTS "${AF_ROOT}/shell/win/afar.rc")
  list(APPEND AF_AGENT_SRC shell/win/afar.rc)
endif()

add_executable(afar-agent ${AF_AGENT_SRC})
target_include_directories(afar-agent PRIVATE "${AF_ROOT}/src" "${AF_ROOT}/shell")
target_compile_options(afar-agent PRIVATE ${AF_FIRST_PARTY_FLAGS})
target_link_libraries(afar-agent PRIVATE
  af_app_ext af_shell af_session af_setup
  af_stream af_input af_audio af_kbd af_display af_sidecar af_power af_env af_auth
  af_base af_plat af_direct_proto opus libdmc_client ${AF_LIBDM_LIBS}
)

# ----------------------------------------------------------------------------
# 7. Cross-platform L1 unit tests (CTest)
# ----------------------------------------------------------------------------
if(AF_BUILD_TESTS AND EXISTS "${AF_ROOT}/test")
  enable_testing()

  function(af_add_unit_test name src)
    add_executable(${name} ${src})
    target_include_directories(${name} PRIVATE "${AF_ROOT}/src" "${AF_ROOT}/test")
    target_compile_options(${name} PRIVATE ${AF_FIRST_PARTY_FLAGS})
    target_link_libraries(${name} PRIVATE ${ARGN})
    add_test(NAME ${name} COMMAND ${name})
  endfunction()

  af_add_unit_test(test_direct_proto test/unit/test_direct_proto.c
    af_direct_proto mbedtls mbedx509 mbedcrypto
  )
  af_add_unit_test(test_aud_proto test/unit/test_aud_proto.c
    af_direct_proto opus ${AF_LIBDM_LIBS}
  )
  af_add_unit_test(test_https test/unit/test_https.c
    af_base ${AF_LIBDM_LIBS}
  )
  if(WIN32)
    target_link_libraries(test_https PRIVATE ws2_32)
  endif()
  af_add_unit_test(test_auth test/unit/test_auth.c
    af_auth af_base af_plat libdmc_client ${AF_LIBDM_LIBS}
  )
  af_add_unit_test(test_unlock_status test/unit/test_unlock_status.c
    af_session af_auth af_env af_display af_sidecar af_power af_kbd af_stream af_input af_audio
    af_base af_plat af_direct_proto opus ${AF_LIBDM_LIBS}
  )
  af_add_unit_test(test_stream test/unit/test_stream.c
    af_stream af_base af_plat af_direct_proto ${AF_LIBDM_LIBS}
  )
  af_add_unit_test(test_input test/unit/test_input.c
    af_input af_base af_plat af_direct_proto ${AF_LIBDM_LIBS}
  )
  af_add_unit_test(test_audio_svc test/unit/test_audio_svc.c
    af_audio af_base af_plat af_direct_proto opus ${AF_LIBDM_LIBS}
  )
  af_add_unit_test(test_disp_sc_pwr test/unit/test_disp_sc_pwr.c
    af_display af_sidecar af_power af_base af_plat af_direct_proto ${AF_LIBDM_LIBS}
  )
  af_add_unit_test(test_display_layout test/unit/test_display_layout.c
    af_display af_base af_plat af_direct_proto ${AF_LIBDM_LIBS}
  )
  af_add_unit_test(test_env test/unit/test_env.c
    af_env af_base af_plat af_direct_proto ${AF_LIBDM_LIBS}
  )
  af_add_unit_test(test_usb_direct test/unit/test_usb_direct.c
    af_plat ${AF_LIBDM_LIBS}
  )

  # Optional Windows W1/W2 dedicated test targets (auto-registered once present)
  if(WIN32 AND EXISTS "${AF_ROOT}/test/win/test_win_stream.c")
    af_add_unit_test(test_win_stream test/win/test_win_stream.c
      af_plat af_direct_proto ${AF_LIBDM_LIBS}
    )
  endif()
  if(WIN32 AND EXISTS "${AF_ROOT}/test/win/test_win_inject.c")
    af_add_unit_test(test_win_inject test/win/test_win_inject.c
      af_plat af_direct_proto ${AF_LIBDM_LIBS}
    )
  endif()
  if(WIN32 AND EXISTS "${AF_ROOT}/test/win/test_win_audio.c")
    af_add_unit_test(test_win_audio test/win/test_win_audio.c
      af_plat af_direct_proto ${AF_LIBDM_LIBS}
    )
    target_include_directories(test_win_audio PRIVATE "${AF_ROOT}/src/plat/win")
  endif()
  if(WIN32 AND EXISTS "${AF_ROOT}/test/win/test_win_os.c")
    af_add_unit_test(test_win_os test/win/test_win_os.c
      af_base af_plat ${AF_LIBDM_LIBS}
    )
  endif()
  if(WIN32 AND EXISTS "${AF_ROOT}/test/win/test_win_svc.c")
    af_add_unit_test(test_win_svc test/win/test_win_svc.c
      af_plat af_direct_proto ${AF_LIBDM_LIBS}
    )
  endif()
  if(WIN32 AND EXISTS "${AF_ROOT}/test/win/test_win_vdd.c")
    af_add_unit_test(test_win_vdd test/win/test_win_vdd.c
      af_display af_base af_plat af_direct_proto ${AF_LIBDM_LIBS}
    )
    target_include_directories(test_win_vdd PRIVATE
      "${AF_ROOT}/src/plat/win"
      "${AF_ROOT}/driver/win/AfarVDD"
    )
  endif()
  if(WIN32 AND EXISTS "${AF_ROOT}/test/win/test_win_ui.c")
    af_add_unit_test(test_win_ui test/win/test_win_ui.c
      af_shell af_base af_plat libdmc_client ${AF_LIBDM_LIBS}
    )
    target_include_directories(test_win_ui PRIVATE
      "${AF_ROOT}/shell"
      "${AF_ROOT}/shell/win"
    )
  endif()

  # Optional Linux W0/W1 dedicated test targets (auto-registered once present)
  if(UNIX AND NOT APPLE AND EXISTS "${AF_ROOT}/test/linux/test_lin_os.c")
    af_add_unit_test(test_lin_os test/linux/test_lin_os.c
      af_base af_plat ${AF_LIBDM_LIBS}
    )
    target_include_directories(test_lin_os PRIVATE "${AF_ROOT}/src/plat/linux")
  endif()
  if(UNIX AND NOT APPLE AND EXISTS "${AF_ROOT}/test/linux/test_lin_disp_inject.c")
    af_add_unit_test(test_lin_disp_inject test/linux/test_lin_disp_inject.c
      af_display af_input af_base af_plat af_direct_proto ${AF_LIBDM_LIBS}
    )
    target_include_directories(test_lin_disp_inject PRIVATE "${AF_ROOT}/src/plat/linux")
  endif()
  if(UNIX AND NOT APPLE AND EXISTS "${AF_ROOT}/test/linux/test_lin_stream.c")
    af_add_unit_test(test_lin_stream test/linux/test_lin_stream.c
      af_stream af_base af_plat af_direct_proto ${AF_LIBDM_LIBS}
    )
    target_include_directories(test_lin_stream PRIVATE "${AF_ROOT}/src/plat/linux")
  endif()
  if(UNIX AND NOT APPLE AND EXISTS "${AF_ROOT}/test/linux/test_lin_audio_ui.c")
    af_add_unit_test(test_lin_audio_ui test/linux/test_lin_audio_ui.c
      af_shell af_audio af_base af_plat af_direct_proto opus libdmc_client ${AF_LIBDM_LIBS}
    )
    target_include_directories(test_lin_audio_ui PRIVATE
      "${AF_ROOT}/src/plat/linux"
      "${AF_ROOT}/shell"
      "${AF_ROOT}/shell/linux"
    )
  endif()
endif()
