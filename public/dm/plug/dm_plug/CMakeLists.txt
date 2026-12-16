# ============================================================================
# dm_plug —— 外部应用双方案插件客户端库（严禁链接 libdm）：
#
#   方案 A（纯 libc，给自带网络栈/事件循环的宿主）：
#     dm_plug              共享库 : libdm_plug.so/.dylib / dm_plug.dll
#     dm_plug_static       静态库 : libdm_plug.a / libdm_plug.lib
#
#   方案 B（复用 libuv + mbedTLS，开箱即用 TCP/UDP/IPC/TLS + 双线程模式）：
#     dm_plug_full         共享库 : libdm_plug_full.so/.dylib / dm_plug_full.dll
#     dm_plug_full_static  静态库 : libdm_plug_full.a / libdm_plug_full.lib
# ============================================================================

set(plug_sources "${CMAKE_CURRENT_SOURCE_DIR}/src/plug.c")
set(plug_client_sources "${CMAKE_CURRENT_SOURCE_DIR}/src/plug_client.c")
set(plug_include_dir "${CMAKE_CURRENT_SOURCE_DIR}/include")
set(plug_dm_include_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../core/dm/include")

# ---- 方案 A：共享库（仅 libc） --------------------------------------------
add_library(dm_plug SHARED ${plug_sources})
target_compile_definitions(dm_plug PRIVATE DM_BUILDING_SHARED)
target_include_directories(dm_plug PUBLIC
  $<BUILD_INTERFACE:${plug_include_dir}>
  $<BUILD_INTERFACE:${plug_dm_include_dir}>
  $<INSTALL_INTERFACE:include>)
set_target_properties(dm_plug PROPERTIES
  C_STANDARD 11
  C_STANDARD_REQUIRED ON
  VERSION   ${PROJECT_VERSION}
  SOVERSION ${PROJECT_VERSION_MAJOR}
  WINDOWS_EXPORT_ALL_SYMBOLS TRUE)
dm_enable_strict_warnings(dm_plug)

# ---- 方案 A：静态库（仅 libc） --------------------------------------------
add_library(dm_plug_static STATIC ${plug_sources})
target_include_directories(dm_plug_static PUBLIC
  $<BUILD_INTERFACE:${plug_include_dir}>
  $<BUILD_INTERFACE:${plug_dm_include_dir}>
  $<INSTALL_INTERFACE:include>)
set_target_properties(dm_plug_static PROPERTIES
  C_STANDARD 11
  C_STANDARD_REQUIRED ON
  POSITION_INDEPENDENT_CODE ON
  OUTPUT_NAME "dm_plug")
if(WIN32)
  set_target_properties(dm_plug_static PROPERTIES PREFIX "lib")
endif()
dm_enable_strict_warnings(dm_plug_static)

# ---- 方案 B：共享库（dm_plug + libuv + 可选 mbedTLS，0 libdm 依赖） --------
add_library(dm_plug_full SHARED ${plug_client_sources})
target_compile_definitions(dm_plug_full PRIVATE DM_BUILDING_SHARED)
target_include_directories(dm_plug_full PUBLIC
  $<BUILD_INTERFACE:${plug_include_dir}>
  $<BUILD_INTERFACE:${plug_dm_include_dir}>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(dm_plug_full PUBLIC dm_plug_static)
target_link_libraries(dm_plug_full PRIVATE uv_a)
if(DM_ENABLE_TLS)
  target_link_libraries(dm_plug_full PRIVATE mbedtls mbedx509 mbedcrypto)
  target_compile_definitions(dm_plug_full PRIVATE DM_ENABLE_TLS=1)
endif()
set_target_properties(dm_plug_full PROPERTIES
  C_STANDARD 11
  C_STANDARD_REQUIRED ON
  VERSION   ${PROJECT_VERSION}
  SOVERSION ${PROJECT_VERSION_MAJOR}
  WINDOWS_EXPORT_ALL_SYMBOLS TRUE)
dm_enable_strict_warnings(dm_plug_full)

# ---- 方案 B：静态库（dm_plug + libuv + 可选 mbedTLS，0 libdm 依赖） --------
add_library(dm_plug_full_static STATIC ${plug_client_sources})
target_include_directories(dm_plug_full_static PUBLIC
  $<BUILD_INTERFACE:${plug_include_dir}>
  $<BUILD_INTERFACE:${plug_dm_include_dir}>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(dm_plug_full_static PUBLIC dm_plug_static)
target_link_libraries(dm_plug_full_static PRIVATE uv_a)
if(DM_ENABLE_TLS)
  target_link_libraries(dm_plug_full_static PRIVATE mbedtls mbedx509 mbedcrypto)
  target_compile_definitions(dm_plug_full_static PRIVATE DM_ENABLE_TLS=1)
endif()
set_target_properties(dm_plug_full_static PROPERTIES
  C_STANDARD 11
  C_STANDARD_REQUIRED ON
  OUTPUT_NAME "dm_plug_full")
if(WIN32)
  set_target_properties(dm_plug_full_static PROPERTIES PREFIX "lib")
endif()
dm_enable_strict_warnings(dm_plug_full_static)
