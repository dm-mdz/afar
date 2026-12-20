cmake_minimum_required(VERSION 3.20)
project(Afar_C LANGUAGES C)
if(APPLE)
  enable_language(OBJC)
endif()

option(AF_BUILD_TESTS "Build unit and integration tests" ON)
option(AF_ASAN "Enable AddressSanitizer + UBSan" OFF)
option(AF_TSAN "Enable ThreadSanitizer" OFF)
option(AF_AQUA "Build macOS Aqua desktop tests" OFF)
option(AF_STRESS "Build L3 stress test" OFF)
option(AF_WAVE0_ONLY "Wave 0 bootstrap: build DM + af_rt + af_json + test_af_rt only" OFF)
option(AF_ENABLE_CONTROLLER "Build desktop controller (libaf_client + afar-viewer)" ON)
option(AF_HEADLESS_HOST "Linux headless host-only build without GTK4/WebKitGTK" OFF)
if(UNIX AND NOT APPLE AND AF_HEADLESS_HOST AND AF_ENABLE_CONTROLLER)
  message(STATUS "AF_HEADLESS_HOST=ON: disabling AF_ENABLE_CONTROLLER")
  set(AF_ENABLE_CONTROLLER OFF CACHE BOOL "Build desktop controller (libaf_client + afar-viewer)" FORCE)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(AF_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(AF_DM_DIR "${AF_ROOT}/public/dm")
set(AF_THIRD_DIR "${AF_ROOT}/public/third")
set(AF_PROTO_DIR "${AF_ROOT}/public/proto/af_direct_proto")

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

if(NOT MSVC)
  set(AF_PREFIX_MAP "-ffile-prefix-map=${AF_ROOT}=/afar")
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${AF_PREFIX_MAP}")
  if(APPLE)
    set(CMAKE_OBJC_FLAGS "${CMAKE_OBJC_FLAGS} ${AF_PREFIX_MAP}")
  endif()
  if(AF_ASAN AND AF_TSAN)
    message(FATAL_ERROR "AF_ASAN and AF_TSAN are mutually exclusive")
  endif()
  if(AF_ASAN)
    set(AF_SAN_FLAGS "-fsanitize=address,undefined -fno-omit-frame-pointer")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${AF_SAN_FLAGS}")
    if(APPLE)
      set(CMAKE_OBJC_FLAGS "${CMAKE_OBJC_FLAGS} ${AF_SAN_FLAGS}")
    endif()
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} ${AF_SAN_FLAGS}")
  elseif(AF_TSAN)
    set(AF_SAN_FLAGS "-fsanitize=thread -fno-omit-frame-pointer")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${AF_SAN_FLAGS}")
    if(APPLE)
      set(CMAKE_OBJC_FLAGS "${CMAKE_OBJC_FLAGS} ${AF_SAN_FLAGS}")
    endif()
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} ${AF_SAN_FLAGS}")
  endif()
endif()

if(MSVC)
  set(AF_FIRST_PARTY_FLAGS
      /std:c11 /experimental:c11atomics /utf-8 /W4 /WX /wd4200
      /external:anglebrackets
      "/external:I${AF_DM_DIR}/core/dm/include"
      "/external:I${AF_DM_DIR}/core/libuv/include"
      "/external:I${AF_DM_DIR}/core/mbedtls/include"
      "/external:I${AF_DM_DIR}/ext/crypto/include"
      "/external:I${AF_DM_DIR}/ext/third_party/llhttp/include"
      "/external:I${AF_DM_DIR}/ext/third_party/yyjson/src"
      "/external:I${AF_DM_DIR}/plug/dm_plug/include"
      "/external:I${AF_THIRD_DIR}/opus/include"
      /external:W0
      /D_CRT_SECURE_NO_WARNINGS /DWIN32_LEAN_AND_MEAN /DNOMINMAX /DCOBJMACROS)
  set(AF_THIRD_FLAGS /utf-8 /W0 /D_CRT_SECURE_NO_WARNINGS)
else()
  set(AF_FIRST_PARTY_FLAGS
      $<$<COMPILE_LANGUAGE:C>:-std=c11>
      $<$<COMPILE_LANGUAGE:OBJC>:-fobjc-arc>
      -Wall -Wextra -Werror)
  set(AF_THIRD_FLAGS -std=c11)
  if(UNIX AND NOT APPLE)
    list(APPEND AF_FIRST_PARTY_FLAGS -D_GNU_SOURCE $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>)
  endif()
endif()

# ----------------------------------------------------------------------------
# 1. DM v3.5.1 core + crypto + dm_plug + vendored llhttp / yyjson
# ----------------------------------------------------------------------------
set(DM_BUILD_MAIN        OFF CACHE BOOL "" FORCE)
set(DM_BUILD_TESTS       OFF CACHE BOOL "" FORCE)
set(DM_BUILD_PLUG        ON  CACHE BOOL "" FORCE)
set(DM_BUILD_CMDDM       OFF CACHE BOOL "" FORCE)
set(DM_ENABLE_PROTO_TCP  OFF CACHE BOOL "" FORCE)
set(DM_ENABLE_PROTO_UDP  OFF CACHE BOOL "" FORCE)
set(DM_ENABLE_PROTO_IPC  ON  CACHE BOOL "" FORCE)
set(DM_ENABLE_TLS        OFF CACHE BOOL "" FORCE)
set(DM_ENABLE_MOD        OFF CACHE BOOL "" FORCE)
set(DM_ENABLE_SYS_SCENE  OFF CACHE BOOL "" FORCE)
set(DM_ENABLE_GATHER     OFF CACHE BOOL "" FORCE)
set(DM_ENABLE_FS_TOOLS   ON  CACHE BOOL "" FORCE)
set(DM_EXT_HTTP          OFF CACHE BOOL "" FORCE)
set(DM_EXT_SQLITE        OFF CACHE BOOL "" FORCE)
set(DM_EXT_JSON          OFF CACHE BOOL "" FORCE)
set(DM_EXT_CRYPTO        ON  CACHE BOOL "" FORCE)
set(DM_EXT_PROC          OFF CACHE BOOL "" FORCE)
set(DM_EXT_CORE_TARGET   "dm_static" CACHE STRING "" FORCE)
set(LIBUV_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(LIBUV_BUILD_BENCH    OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING        OFF CACHE BOOL "" FORCE)

add_subdirectory("${AF_DM_DIR}" "${CMAKE_BINARY_DIR}/dm" EXCLUDE_FROM_ALL)

# Keep Linux mbedTLS at -O2 in Debug builds to avoid slow crypto unit tests
if(UNIX AND NOT APPLE)
  foreach(_mb_tgt mbedcrypto mbedx509 mbedtls everest p256m)
    if(TARGET ${_mb_tgt})
      target_compile_options(${_mb_tgt} PRIVATE -O2)
    endif()
  endforeach()
endif()

add_library(af_llhttp STATIC
  "${AF_DM_DIR}/ext/third_party/llhttp/src/llhttp.c"
  "${AF_DM_DIR}/ext/third_party/llhttp/src/api.c"
  "${AF_DM_DIR}/ext/third_party/llhttp/src/http.c"
)
target_include_directories(af_llhttp SYSTEM PUBLIC "${AF_DM_DIR}/ext/third_party/llhttp/include")
target_compile_options(af_llhttp PRIVATE ${AF_THIRD_FLAGS})

add_library(af_yyjson STATIC
  "${AF_DM_DIR}/ext/third_party/yyjson/src/yyjson.c"
)
target_include_directories(af_yyjson SYSTEM PUBLIC "${AF_DM_DIR}/ext/third_party/yyjson/src")
target_compile_options(af_yyjson PRIVATE ${AF_THIRD_FLAGS})

set(AF_DM_LIBS dm_static dm_ext_crypto mbedtls mbedx509 mbedcrypto af_llhttp af_yyjson uv_a)
if(UNIX AND NOT APPLE)
  list(APPEND AF_DM_LIBS m dl pthread)
endif()

# ----------------------------------------------------------------------------
# 2. Wave 0 core runtime: af_rt_lib (af_rt + af_json) & test_af_rt
# ----------------------------------------------------------------------------
add_library(af_rt_lib STATIC
  src/base/af_rt_mod.c
  src/base/af_rt_queue.c
  src/base/af_rt_pool.c
  src/base/af_rt_ipc.c
  src/base/af_json.c
)
if(WIN32)
  target_sources(af_rt_lib PRIVATE src/plat/win/af_rt_win.c)
else()
  target_sources(af_rt_lib PRIVATE src/plat/af_rt_posix.c)
endif()
target_include_directories(af_rt_lib PUBLIC "${AF_ROOT}/src")
target_compile_options(af_rt_lib PRIVATE ${AF_FIRST_PARTY_FLAGS})
target_link_libraries(af_rt_lib PUBLIC dm_plug_full_static ${AF_DM_LIBS})
if(WIN32)
  target_link_libraries(af_rt_lib PUBLIC advapi32 ws2_32 iphlpapi)
endif()

if(AF_BUILD_TESTS AND EXISTS "${AF_ROOT}/test")
  enable_testing()

  function(af_add_unit_test name src)
    add_executable(${name} ${src})
    target_include_directories(${name} PRIVATE "${AF_ROOT}/src" "${AF_ROOT}/test")
    target_compile_options(${name} PRIVATE ${AF_FIRST_PARTY_FLAGS})
    target_link_libraries(${name} PRIVATE ${ARGN})
    add_test(NAME ${name} COMMAND ${name} WORKING_DIRECTORY "${AF_ROOT}")
  endfunction()

  af_add_unit_test(test_af_rt test/unit/test_af_rt.c af_rt_lib)
endif()

# ----------------------------------------------------------------------------
# 3. Full Afar_C libraries, executable, and tests (enabled when AF_WAVE0_ONLY=OFF)
# ----------------------------------------------------------------------------
if(NOT AF_WAVE0_ONLY)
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

  add_library(af_direct_proto STATIC
    "${AF_PROTO_DIR}/af_direct_proto.c"
    "${AF_PROTO_DIR}/af_vid_udp.c"
    "${AF_PROTO_DIR}/af_aud_udp.c"
  )
  target_include_directories(af_direct_proto PUBLIC "${AF_PROTO_DIR}")
  target_compile_options(af_direct_proto PRIVATE ${AF_FIRST_PARTY_FLAGS})

  # ---- Platform layer (macOS / Windows / Linux) ----
  if(APPLE)
    add_library(af_plat STATIC
      src/plat/af_mac_touch_fsm.c
      src/plat/af_mac_touch_geom.c
      src/plat/mac/af_plat_audio.m
      src/plat/mac/af_plat_audio_up.m
      src/plat/mac/af_plat_bt.m
      src/plat/mac/af_plat_clip.m
      src/plat/mac/af_plat_disp.m
      src/plat/mac/af_plat_disp_override.m
      src/plat/mac/af_plat_env_mac.m
      src/plat/mac/af_plat_inject.m
      src/plat/mac/af_plat_inject_kbd.m
      src/plat/mac/af_plat_os.m
      src/plat/mac/af_plat_stream.m
      src/plat/mac/af_plat_stream_vt.m
      src/plat/mac/af_plat_stream_idle.m
      src/plat/mac/af_plat_touch.m
      src/plat/mac/af_plat_touch_probe.m
      src/plat/mac/af_plat_usb.m
      src/plat/mac/private/af_priv_sidecar.m
      src/plat/mac/private/af_priv_vd.m
    )
    target_include_directories(af_plat PRIVATE "${AF_ROOT}/src")
    target_compile_options(af_plat PRIVATE ${AF_FIRST_PARTY_FLAGS})
    target_link_libraries(af_plat PUBLIC af_direct_proto af_rt_lib ${AF_DM_LIBS}
      "-framework Cocoa" "-framework CoreGraphics" "-framework CoreFoundation"
      "-framework IOKit" "-framework IOBluetooth" "-framework CoreBluetooth"
      "-framework OpenDirectory" "-framework Security" "-framework WebKit"
      "-framework UserNotifications" "-framework ScreenCaptureKit" "-framework VideoToolbox"
      "-framework CoreMedia" "-framework CoreVideo" "-framework AudioToolbox"
      "-framework CoreAudio" "-framework ApplicationServices" "-framework ImageIO"
      "-framework Carbon"
    )
  elseif(WIN32)
    set(AF_WIN_SYS_LIBS
      ws2_32 iphlpapi userenv psapi bcrypt advapi32 shell32 user32 gdi32 cfgmgr32
      ole32 oleaut32 uuid d3d11 dxgi mfplat mfuuid mfreadwrite evr
      dnsapi wtsapi32 avrt shlwapi winmm runtimeobject mmdevapi propsys
    )
    add_library(af_plat STATIC
      src/plat/af_mac_touch_fsm.c
      src/plat/af_mac_touch_geom.c
      src/plat/win/af_win_os.c
      src/plat/win/af_win_svc.c
      src/plat/win/af_win_svc_cmd.c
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
      "${AF_ROOT}/src" "${AF_ROOT}/src/plat/win" "${AF_ROOT}/driver/win/AfarVDD"
    )
    target_compile_options(af_plat PRIVATE ${AF_FIRST_PARTY_FLAGS})
    target_link_libraries(af_plat PUBLIC af_direct_proto af_rt_lib ${AF_DM_LIBS} ${AF_WIN_SYS_LIBS})
  else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(AF_LIN_PLAT REQUIRED IMPORTED_TARGET
      gio-2.0 gio-unix-2.0 libpipewire-0.3 libva libva-drm libdrm
      avahi-client libei-1.0 xkbcommon egl
    )
    add_library(af_plat STATIC
      src/plat/af_mac_touch_fsm.c
      src/plat/af_mac_touch_geom.c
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
    target_include_directories(af_plat PRIVATE "${AF_ROOT}/src" "${AF_ROOT}/src/plat/linux")
    target_compile_options(af_plat PRIVATE ${AF_FIRST_PARTY_FLAGS})
    target_link_libraries(af_plat PUBLIC af_direct_proto af_rt_lib ${AF_DM_LIBS}
      PkgConfig::AF_LIN_PLAT m dl pthread
    )
  endif()

  # ---- L1 base, L2 services, L3 business, and platform shell ----
  add_library(af_base STATIC
    src/af_store.c
    src/base/af_https_srv.c
    src/base/af_https_conn.c
  )
  target_include_directories(af_base PUBLIC "${AF_ROOT}/src")
  target_compile_options(af_base PRIVATE ${AF_FIRST_PARTY_FLAGS})
  target_link_libraries(af_base PUBLIC af_rt_lib ${AF_DM_LIBS})

  add_library(af_auth STATIC
    src/auth/af_auth_cert.c src/auth/af_auth_store.c src/auth/af_auth_pair.c
    src/auth/af_auth_unlock.c src/auth/af_auth_mod.c
  )
  target_include_directories(af_auth PRIVATE "${AF_ROOT}/src")
  target_compile_options(af_auth PRIVATE ${AF_FIRST_PARTY_FLAGS})
  target_link_libraries(af_auth PUBLIC af_base af_plat ${AF_DM_LIBS})

  add_library(af_env STATIC src/env/af_env_mod.c)
  target_include_directories(af_env PRIVATE "${AF_ROOT}/src")
  target_compile_options(af_env PRIVATE ${AF_FIRST_PARTY_FLAGS})
  target_link_libraries(af_env PUBLIC af_base af_plat ${AF_DM_LIBS})

  add_library(af_display STATIC
    src/display/af_display_algo.c src/display/af_display_vd.c src/display/af_display_phys.c
    src/display/af_display_layout.c src/display/af_display_mode.c src/display/af_display_geometry.c
    src/display/af_display_jobs.c src/display/af_display_direct.c src/display/af_display_mod.c
  )
  target_include_directories(af_display PRIVATE "${AF_ROOT}/src")
  target_compile_options(af_display PRIVATE ${AF_FIRST_PARTY_FLAGS})
  target_link_libraries(af_display PUBLIC af_base af_plat ${AF_DM_LIBS})

  add_library(af_sidecar STATIC src/sidecar/af_sidecar_mod.c)
  target_include_directories(af_sidecar PRIVATE "${AF_ROOT}/src")
  target_compile_options(af_sidecar PRIVATE ${AF_FIRST_PARTY_FLAGS})
  target_link_libraries(af_sidecar PUBLIC af_base af_plat ${AF_DM_LIBS})

  add_library(af_power STATIC src/power/af_power_mod.c)
  target_include_directories(af_power PRIVATE "${AF_ROOT}/src")
  target_compile_options(af_power PRIVATE ${AF_FIRST_PARTY_FLAGS})
  target_link_libraries(af_power PUBLIC af_base af_plat ${AF_DM_LIBS})

  add_library(af_kbd STATIC
    src/kbd/af_kbd_flow.c src/kbd/af_kbd_filter.c src/kbd/af_kbd_mod.c
  )
  target_include_directories(af_kbd PRIVATE "${AF_ROOT}/src")
  target_compile_options(af_kbd PRIVATE ${AF_FIRST_PARTY_FLAGS})
  target_link_libraries(af_kbd PUBLIC af_auth af_base af_plat ${AF_DM_LIBS})

  add_library(af_stream STATIC
    src/stream/af_stream_mod.c src/stream/af_stream_tx.c src/stream/af_stream_br.c
  )
  target_include_directories(af_stream PRIVATE "${AF_ROOT}/src")
  target_compile_options(af_stream PRIVATE ${AF_FIRST_PARTY_FLAGS})
  target_link_libraries(af_stream PUBLIC af_direct_proto af_base af_plat ${AF_DM_LIBS})

  add_library(af_input STATIC
    src/input/af_input_mod.c src/input/af_input_udp.c src/input/af_input_inject.c
  )
  target_include_directories(af_input PRIVATE "${AF_ROOT}/src")
  target_compile_options(af_input PRIVATE ${AF_FIRST_PARTY_FLAGS})
  target_link_libraries(af_input PUBLIC af_direct_proto af_base af_plat ${AF_DM_LIBS})

  add_library(af_audio STATIC
    src/audio/af_audio_mod.c src/audio/af_audio_tx.c src/audio/af_audio_rx.c
  )
  target_include_directories(af_audio PRIVATE "${AF_ROOT}/src")
  target_compile_options(af_audio PRIVATE ${AF_FIRST_PARTY_FLAGS})
  target_link_libraries(af_audio PUBLIC af_direct_proto af_base af_plat opus ${AF_DM_LIBS})

  add_library(af_session STATIC
    src/session/af_session_front.c src/session/af_session_http.c src/session/af_session_mod.c
    src/session/af_session_direct.c src/session/af_session_direct_aux.c
    src/session/af_session_disp.c src/session/af_session_clip.c
  )
  target_include_directories(af_session PRIVATE "${AF_ROOT}/src")
  target_compile_options(af_session PRIVATE ${AF_FIRST_PARTY_FLAGS})
  target_link_libraries(af_session PUBLIC
    af_auth af_env af_display af_sidecar af_power af_kbd af_stream af_input af_audio
    af_base af_plat af_direct_proto opus
  )

  add_library(af_setup STATIC src/setup/af_setup_scripts.c src/setup/af_setup_mod.c)
  target_include_directories(af_setup PRIVATE "${AF_ROOT}/src")
  target_compile_options(af_setup PRIVATE ${AF_FIRST_PARTY_FLAGS})
  target_link_libraries(af_setup PUBLIC af_auth af_env af_sidecar af_base af_plat ${AF_DM_LIBS})

  add_library(af_app_ext STATIC src/af_cli.c src/af_migrate.c)
  target_include_directories(af_app_ext PRIVATE "${AF_ROOT}/src" "${AF_ROOT}/shell")
  target_compile_options(af_app_ext PRIVATE ${AF_FIRST_PARTY_FLAGS})
  target_link_libraries(af_app_ext PUBLIC af_power af_base af_plat dm_plug_full_static ${AF_DM_LIBS})

  if(APPLE)
    add_library(af_shell STATIC
      shell/mac/af_shell_app.m shell/mac/af_shell_arrange.m shell/mac/af_shell_display.m
      shell/mac/af_shell_menu.m shell/mac/af_shell_win.m
    )
    target_include_directories(af_shell PRIVATE "${AF_ROOT}/src" "${AF_ROOT}/shell")
    target_compile_options(af_shell PRIVATE ${AF_FIRST_PARTY_FLAGS})
    target_link_libraries(af_shell PUBLIC af_base af_plat dm_plug_full_static ${AF_DM_LIBS})
  elseif(WIN32)
    add_library(af_shell STATIC
      shell/win/af_win_app.c shell/win/af_win_tray.c shell/win/af_win_wnd.c
      shell/win/af_win_wnd_model.c shell/win/af_win_wnd_gfx.c shell/win/af_win_wnd_draw.c
    )
    target_include_directories(af_shell PRIVATE "${AF_ROOT}/src" "${AF_ROOT}/shell")
    target_compile_options(af_shell PRIVATE ${AF_FIRST_PARTY_FLAGS})
    target_link_libraries(af_shell PUBLIC af_base af_plat dm_plug_full_static ${AF_DM_LIBS} gdiplus dwmapi)
  else()
    if(AF_HEADLESS_HOST)
      if(NOT EXISTS "${AF_ROOT}/shell/linux/af_lin_headless.c")
        message(FATAL_ERROR "AF_HEADLESS_HOST=ON requires shell/linux/af_lin_headless.c")
      endif()
      pkg_check_modules(AF_LIN_SHELL REQUIRED IMPORTED_TARGET gio-2.0 gio-unix-2.0)
      add_library(af_shell STATIC shell/linux/af_lin_headless.c)
    else()
      pkg_check_modules(AF_LIN_SHELL REQUIRED IMPORTED_TARGET gtk4 webkitgtk-6.0 gio-2.0 gio-unix-2.0)
      add_library(af_shell STATIC
        shell/linux/af_lin_app.c shell/linux/af_lin_tray.c
        shell/linux/af_lin_win.c shell/linux/af_lin_arrange.c
      )
    endif()
    target_include_directories(af_shell PRIVATE "${AF_ROOT}/src" "${AF_ROOT}/shell" "${AF_ROOT}/shell/linux")
    target_compile_options(af_shell PRIVATE ${AF_FIRST_PARTY_FLAGS})
    target_link_libraries(af_shell PUBLIC af_base af_plat dm_plug_full_static ${AF_DM_LIBS} PkgConfig::AF_LIN_SHELL)
  endif()

  # ---- Host Agent executable ----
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
    af_base af_plat af_direct_proto opus dm_plug_full_static ${AF_DM_LIBS}
  )

  # ---- Desktop Controller: libaf_client + afar-viewer (W1-W4 pre-registered) ----
  if(AF_ENABLE_CONTROLLER)
    if(EXISTS "${AF_ROOT}/src/client/af_client_store.c")
      add_library(af_client STATIC
        src/client/af_client_store.c
        src/client/af_client_http.c
        src/client/af_client_pair.c
        src/client/af_client_cards.c
        src/client/af_client_cards_probe.c
        src/client/af_client_direct.c
        src/client/af_client_switch.c
        src/client/af_client_vid_rx.c
        src/client/af_client_aud.c
        src/client/af_client_in_tx.c
      )
      target_include_directories(af_client PUBLIC "${AF_ROOT}/src")
      target_compile_options(af_client PRIVATE ${AF_FIRST_PARTY_FLAGS})
      if(AF_BUILD_TESTS)
        target_compile_definitions(af_client PUBLIC AF_CLIENT_TEST_HOOKS=1)
      endif()
      target_link_libraries(af_client PUBLIC af_direct_proto opus af_rt_lib ${AF_DM_LIBS})
      if(WIN32)
        target_link_libraries(af_client PUBLIC ws2_32 iphlpapi)
      endif()
    endif()

    if(TARGET af_client)
      if(WIN32 AND EXISTS "${AF_ROOT}/viewer/win/af_vw_win_app.c")
        add_library(af_viewer_plat STATIC
          viewer/win/af_vw_win_app.c
          viewer/win/af_vw_win_wv2.c
          viewer/win/af_vw_win_gfx.c
          viewer/win/af_vw_win_gfx_d3d.c
          viewer/win/af_vw_win_gfx_mft.c
          viewer/win/af_vw_win_gfx_hud.c
          viewer/win/af_vw_win_input.c
          viewer/win/af_vw_win_media.c
        )
        target_include_directories(af_viewer_plat PUBLIC "${AF_ROOT}/viewer" "${AF_ROOT}/viewer/win")
        target_compile_options(af_viewer_plat PRIVATE ${AF_FIRST_PARTY_FLAGS})
        target_link_libraries(af_viewer_plat PUBLIC af_client
          d3d11 dxgi mfplat mfuuid evr avrt mmdevapi propsys dnsapi advapi32
          user32 gdi32 shell32 ole32 oleaut32 uuid dcomp dwmapi ws2_32 comctl32
        )
      elseif(APPLE AND EXISTS "${AF_ROOT}/viewer/mac/af_vw_mac_app.m")
        add_library(af_viewer_plat STATIC
          viewer/mac/af_vw_mac_app.m
          viewer/mac/af_vw_mac_gfx.m
          viewer/mac/af_vw_mac_input.m
          viewer/mac/af_vw_mac_media.m
        )
        target_include_directories(af_viewer_plat PUBLIC "${AF_ROOT}/viewer" "${AF_ROOT}/viewer/mac")
        target_compile_options(af_viewer_plat PRIVATE ${AF_FIRST_PARTY_FLAGS})
        target_link_libraries(af_viewer_plat PUBLIC af_client
          "-framework Cocoa" "-framework WebKit" "-framework VideoToolbox" "-framework Metal"
          "-framework QuartzCore" "-framework CoreMedia" "-framework CoreVideo"
          "-framework AudioToolbox" "-framework CoreAudio" "-framework Security"
          "-framework IOKit" "-framework ApplicationServices" "-framework LocalAuthentication"
          "-framework AVFoundation"
        )
      elseif(UNIX AND NOT APPLE AND EXISTS "${AF_ROOT}/viewer/linux/af_vw_lin_app.c")
        pkg_check_modules(AF_LIN_VIEWER REQUIRED IMPORTED_TARGET
          gtk4 webkitgtk-6.0 libva libva-drm libdrm egl libpipewire-0.3
          avahi-client libsecret-1 xkbcommon wayland-client
        )
        add_library(af_viewer_plat STATIC
          viewer/linux/af_vw_lin_app.c
          viewer/linux/af_vw_lin_gfx.c
          viewer/linux/af_vw_lin_gfx_dec.c
          viewer/linux/af_vw_lin_input.c
          viewer/linux/af_vw_lin_media.c
        )
        target_include_directories(af_viewer_plat PUBLIC "${AF_ROOT}/viewer" "${AF_ROOT}/viewer/linux")
        target_compile_options(af_viewer_plat PRIVATE ${AF_FIRST_PARTY_FLAGS})
        target_link_libraries(af_viewer_plat PUBLIC af_client PkgConfig::AF_LIN_VIEWER m dl pthread)
      endif()

      if(TARGET af_viewer_plat AND EXISTS "${AF_ROOT}/viewer/main_viewer.c")
        set(AF_VIEWER_SRC viewer/main_viewer.c)
        if(WIN32 AND EXISTS "${AF_ROOT}/viewer/win/afar-viewer.manifest")
          list(APPEND AF_VIEWER_SRC viewer/win/afar-viewer.manifest)
        endif()
        if(WIN32 AND EXISTS "${AF_ROOT}/viewer/win/afar-viewer.rc")
          list(APPEND AF_VIEWER_SRC viewer/win/afar-viewer.rc)
        endif()
        add_executable(afar-viewer ${AF_VIEWER_SRC})
        target_include_directories(afar-viewer PRIVATE "${AF_ROOT}/src" "${AF_ROOT}/viewer")
        target_compile_options(afar-viewer PRIVATE ${AF_FIRST_PARTY_FLAGS})
        target_link_libraries(afar-viewer PRIVATE af_viewer_plat af_client af_direct_proto opus af_rt_lib ${AF_DM_LIBS})
        if(WIN32)
          if(MSVC)
            target_link_options(afar-viewer PRIVATE "/SUBSYSTEM:WINDOWS" "/ENTRY:mainCRTStartup")
          else()
            target_link_options(afar-viewer PRIVATE "-mwindows")
          endif()
          set(_af_wv2_dll "")
          if(DEFINED ENV{AF_WEBVIEW2_LOADER} AND NOT "$ENV{AF_WEBVIEW2_LOADER}" STREQUAL "")
            if(EXISTS "$ENV{AF_WEBVIEW2_LOADER}/WebView2Loader.dll")
              set(_af_wv2_dll "$ENV{AF_WEBVIEW2_LOADER}/WebView2Loader.dll")
            elseif(EXISTS "$ENV{AF_WEBVIEW2_LOADER}")
              set(_af_wv2_dll "$ENV{AF_WEBVIEW2_LOADER}")
            endif()
          endif()
          if(NOT _af_wv2_dll)
            set(_af_wv2_arch "win-x64")
            if(CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|arm64|aarch64")
              set(_af_wv2_arch "win-arm64")
            endif()
            set(_af_wv2_cands
              "C:/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/Common7/IDE/CommonExtensions/Microsoft/Markdown/runtimes/${_af_wv2_arch}/native/WebView2Loader.dll"
              "C:/Program Files/Microsoft Visual Studio/2022/Community/Common7/IDE/CommonExtensions/Microsoft/Markdown/runtimes/${_af_wv2_arch}/native/WebView2Loader.dll"
              "C:/Program Files/Microsoft Visual Studio/2022/Professional/Common7/IDE/CommonExtensions/Microsoft/Markdown/runtimes/${_af_wv2_arch}/native/WebView2Loader.dll"
              "C:/Program Files/Microsoft Visual Studio/2022/Enterprise/Common7/IDE/CommonExtensions/Microsoft/Markdown/runtimes/${_af_wv2_arch}/native/WebView2Loader.dll"
              "C:/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/Common7/IDE/CommonExtensions/Microsoft/Web/WebView2/runtimes/${_af_wv2_arch}/native/WebView2Loader.dll"
            )
            foreach(_af_cand IN LISTS _af_wv2_cands)
              if(EXISTS "${_af_cand}")
                set(_af_wv2_dll "${_af_cand}")
                break()
              endif()
            endforeach()
          endif()
          if(NOT _af_wv2_dll AND DEFINED ENV{USERPROFILE})
            file(TO_CMAKE_PATH "$ENV{USERPROFILE}" _af_user_home)
            file(GLOB _af_nuget_wv2
              "${_af_user_home}/.nuget/packages/microsoft.web.webview2/*/runtimes/${_af_wv2_arch}/native/WebView2Loader.dll"
              "${_af_user_home}/.nuget/packages/microsoft.web.webview2/*/build/native/x64/WebView2Loader.dll"
            )
            if(_af_nuget_wv2)
              list(SORT _af_nuget_wv2 ORDER DESCENDING)
              list(GET _af_nuget_wv2 0 _af_wv2_dll)
            endif()
          endif()
          if(_af_wv2_dll)
            message(STATUS "afar-viewer: auto-copy WebView2Loader.dll from ${_af_wv2_dll}")
            add_custom_command(TARGET afar-viewer POST_BUILD
              COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${_af_wv2_dll}"
                "$<TARGET_FILE_DIR:afar-viewer>/WebView2Loader.dll"
              COMMENT "Copying WebView2Loader.dll alongside afar-viewer.exe"
            )
          else()
            message(STATUS "afar-viewer: WebView2Loader.dll not found automatically (set AF_WEBVIEW2_LOADER to enable auto-copy)")
          endif()
        endif()
      endif()
    endif()
  endif()


  # ---- Full CTest registration matrix ----
  if(AF_BUILD_TESTS AND EXISTS "${AF_ROOT}/test")
    af_add_unit_test(test_direct_proto test/unit/test_direct_proto.c af_direct_proto mbedtls mbedx509 mbedcrypto)
    af_add_unit_test(test_aud_proto test/unit/test_aud_proto.c af_direct_proto opus ${AF_DM_LIBS})
    af_add_unit_test(test_https test/unit/test_https.c af_base ${AF_DM_LIBS})
    if(WIN32)
      target_link_libraries(test_https PRIVATE ws2_32)
    endif()
    af_add_unit_test(test_auth test/unit/test_auth.c af_auth af_base af_plat dm_plug_full_static ${AF_DM_LIBS})
    af_add_unit_test(test_unlock_status test/unit/test_unlock_status.c
      af_session af_auth af_env af_display af_sidecar af_power af_kbd af_stream af_input af_audio
      af_base af_plat af_direct_proto opus ${AF_DM_LIBS}
    )
    af_add_unit_test(test_stream test/unit/test_stream.c af_stream af_base af_plat af_direct_proto ${AF_DM_LIBS})
    af_add_unit_test(test_input test/unit/test_input.c af_input af_base af_plat af_direct_proto ${AF_DM_LIBS})
    af_add_unit_test(test_audio_svc test/unit/test_audio_svc.c af_audio af_base af_plat af_direct_proto opus ${AF_DM_LIBS})
    af_add_unit_test(test_disp_sc_pwr test/unit/test_disp_sc_pwr.c af_display af_sidecar af_power af_base af_plat af_direct_proto ${AF_DM_LIBS})
    af_add_unit_test(test_display_layout test/unit/test_display_layout.c af_display af_base af_plat af_direct_proto ${AF_DM_LIBS})
    af_add_unit_test(test_env test/unit/test_env.c af_env af_base af_plat af_direct_proto ${AF_DM_LIBS})
    af_add_unit_test(test_usb_direct test/unit/test_usb_direct.c af_plat ${AF_DM_LIBS})

    if(AF_ENABLE_CONTROLLER AND TARGET af_client)
      foreach(_af_cli_test test_client_core test_client_proto test_client_cards test_client_fuzz test_client_w2_parity)
        if(EXISTS "${AF_ROOT}/test/unit/${_af_cli_test}.c")
          af_add_unit_test(${_af_cli_test} "test/unit/${_af_cli_test}.c"
            af_client af_direct_proto opus af_rt_lib ${AF_DM_LIBS}
          )
          target_include_directories(${_af_cli_test} PRIVATE "${AF_ROOT}/src/client" "${AF_ROOT}/viewer")
        endif()
      endforeach()
      if(TARGET test_client_w2_parity)
        target_link_libraries(test_client_w2_parity PRIVATE af_input af_base af_plat)
      endif()
      if(WIN32 AND TARGET af_viewer_plat AND EXISTS "${AF_ROOT}/test/win/test_win_viewer.c")
        af_add_unit_test(test_win_viewer test/win/test_win_viewer.c af_viewer_plat af_client af_direct_proto opus af_rt_lib ${AF_DM_LIBS})
        target_include_directories(test_win_viewer PRIVATE "${AF_ROOT}/viewer" "${AF_ROOT}/viewer/win")
      endif()
      if(APPLE AND TARGET af_viewer_plat AND EXISTS "${AF_ROOT}/test/mac/test_mac_viewer.m")
        af_add_unit_test(test_mac_viewer test/mac/test_mac_viewer.m af_viewer_plat af_client af_direct_proto opus af_rt_lib ${AF_DM_LIBS})
        target_include_directories(test_mac_viewer PRIVATE "${AF_ROOT}/viewer" "${AF_ROOT}/viewer/mac")
      endif()
      if(UNIX AND NOT APPLE AND TARGET af_viewer_plat AND EXISTS "${AF_ROOT}/test/linux/test_lin_viewer.c")
        af_add_unit_test(test_lin_viewer test/linux/test_lin_viewer.c af_viewer_plat af_client af_direct_proto opus af_rt_lib ${AF_DM_LIBS})
        target_include_directories(test_lin_viewer PRIVATE "${AF_ROOT}/viewer" "${AF_ROOT}/viewer/linux")
      endif()
    endif()

    if(APPLE)
      af_add_unit_test(test_mac_stream test/mac/test_mac_stream.m af_plat ${AF_DM_LIBS})
      af_add_unit_test(test_mac_inject test/mac/test_mac_inject.m af_plat ${AF_DM_LIBS})
      af_add_unit_test(test_kbd test/unit/test_kbd.c af_kbd af_base af_plat af_direct_proto ${AF_DM_LIBS})
      af_add_unit_test(test_life test/unit/test_life.c af_shell af_base af_plat af_direct_proto ${AF_DM_LIBS})
      target_include_directories(test_life PRIVATE "${AF_ROOT}/shell")
      af_add_unit_test(test_all8_bld03 test/integration/test_all8_bld03.c
        af_app_ext af_session af_setup af_stream af_input af_audio af_kbd af_display af_sidecar
        af_power af_env af_auth af_base af_plat af_direct_proto opus dm_plug_full_static ${AF_DM_LIBS}
      )
      target_include_directories(test_all8_bld03 PRIVATE "${AF_ROOT}/shell")
      af_add_unit_test(test_direct_e2e test/integration/test_direct_e2e.c
        af_app_ext af_session af_setup af_stream af_input af_audio af_kbd af_display af_sidecar
        af_power af_env af_auth af_base af_plat af_direct_proto opus dm_plug_full_static ${AF_DM_LIBS}
      )
      af_add_unit_test(test_session test/integration/test_session.c
        af_session af_stream af_input af_audio af_kbd af_display af_sidecar af_power af_env
        af_auth af_base af_plat af_direct_proto opus dm_plug_full_static ${AF_DM_LIBS}
      )
      af_add_unit_test(test_setup_cli_mig test/integration/test_setup_cli_mig.c
        af_app_ext af_setup af_auth af_env af_sidecar af_power af_base af_plat af_direct_proto
        dm_plug_full_static ${AF_DM_LIBS}
      )
      target_include_directories(test_setup_cli_mig PRIVATE "${AF_ROOT}/shell")


      if(AF_AQUA)
        af_add_unit_test(test_aqua_shell test/aqua/test_aqua_shell.c
          af_shell af_app_ext af_setup af_auth af_env af_sidecar af_power af_base af_plat
          af_direct_proto dm_plug_full_static ${AF_DM_LIBS}
        )
        target_include_directories(test_aqua_shell PRIVATE "${AF_ROOT}/shell")
        target_compile_definitions(test_aqua_shell PRIVATE AF_AQUA_TEST=1)
        af_add_unit_test(test_aqua_v6_media test/aqua/test_aqua_v6_media.c
          af_stream af_input af_auth af_base af_plat af_direct_proto ${AF_DM_LIBS}
        )
        target_compile_definitions(test_aqua_v6_media PRIVATE AF_AQUA_TEST=1)
      endif()
    endif()

    if(WIN32 AND EXISTS "${AF_ROOT}/test/win/test_win_stream.c")
      af_add_unit_test(test_win_stream test/win/test_win_stream.c af_plat af_direct_proto ${AF_DM_LIBS})
    endif()
    if(WIN32 AND EXISTS "${AF_ROOT}/test/win/test_win_inject.c")
      af_add_unit_test(test_win_inject test/win/test_win_inject.c af_plat af_direct_proto ${AF_DM_LIBS})
    endif()
    if(WIN32 AND EXISTS "${AF_ROOT}/test/win/test_win_audio.c")
      af_add_unit_test(test_win_audio test/win/test_win_audio.c af_plat af_direct_proto ${AF_DM_LIBS})
      target_include_directories(test_win_audio PRIVATE "${AF_ROOT}/src/plat/win")
    endif()
    if(WIN32 AND EXISTS "${AF_ROOT}/test/win/test_win_os.c")
      af_add_unit_test(test_win_os test/win/test_win_os.c af_base af_plat ${AF_DM_LIBS})
    endif()
    if(WIN32 AND EXISTS "${AF_ROOT}/test/win/test_win_svc.c")
      af_add_unit_test(test_win_svc test/win/test_win_svc.c af_plat af_direct_proto ${AF_DM_LIBS})
    endif()
    if(WIN32 AND EXISTS "${AF_ROOT}/test/win/test_win_vdd.c")
      af_add_unit_test(test_win_vdd test/win/test_win_vdd.c af_display af_base af_plat af_direct_proto ${AF_DM_LIBS})
      target_include_directories(test_win_vdd PRIVATE "${AF_ROOT}/src/plat/win" "${AF_ROOT}/driver/win/AfarVDD")
    endif()
    if(WIN32 AND EXISTS "${AF_ROOT}/test/win/test_win_ui.c")
      af_add_unit_test(test_win_ui test/win/test_win_ui.c af_shell af_base af_plat dm_plug_full_static ${AF_DM_LIBS})
      target_include_directories(test_win_ui PRIVATE "${AF_ROOT}/shell" "${AF_ROOT}/shell/win")
    endif()

    if(UNIX AND NOT APPLE AND EXISTS "${AF_ROOT}/test/linux/test_lin_os.c")
      af_add_unit_test(test_lin_os test/linux/test_lin_os.c af_base af_plat ${AF_DM_LIBS})
      target_include_directories(test_lin_os PRIVATE "${AF_ROOT}/src/plat/linux")
    endif()
    if(UNIX AND NOT APPLE AND EXISTS "${AF_ROOT}/test/linux/test_lin_disp_inject.c")
      af_add_unit_test(test_lin_disp_inject test/linux/test_lin_disp_inject.c af_display af_input af_base af_plat af_direct_proto ${AF_DM_LIBS})
      target_include_directories(test_lin_disp_inject PRIVATE "${AF_ROOT}/src/plat/linux")
    endif()
    if(UNIX AND NOT APPLE AND EXISTS "${AF_ROOT}/test/linux/test_lin_stream.c")
      af_add_unit_test(test_lin_stream test/linux/test_lin_stream.c af_stream af_base af_plat af_direct_proto ${AF_DM_LIBS})
      target_include_directories(test_lin_stream PRIVATE "${AF_ROOT}/src/plat/linux")
    endif()
    if(UNIX AND NOT APPLE AND EXISTS "${AF_ROOT}/test/linux/test_lin_audio_ui.c")
      af_add_unit_test(test_lin_audio_ui test/linux/test_lin_audio_ui.c af_shell af_audio af_base af_plat af_direct_proto opus dm_plug_full_static ${AF_DM_LIBS})
      target_include_directories(test_lin_audio_ui PRIVATE "${AF_ROOT}/src/plat/linux" "${AF_ROOT}/shell" "${AF_ROOT}/shell/linux")
    endif()
  endif()
endif()
