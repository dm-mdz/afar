# ============================================================================
# dm —— 项目库,同时生成两种形态:
#
#   dm         共享库 : dm.dll / libdm.so    (链接 libuv 共享库 `uv`)
#   dm_static  静态库 : libdm.a / libdm.lib  (链接 libuv 静态库  `uv_a`)
#
# 公共头文件位于 include/ 并对外暴露。源码用递归 GLOB 收集 src/ 下所有子目录
# (adapter/infra/service/link 分层),新增文件无需改本文件。
# ============================================================================

file(GLOB_RECURSE dm_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c")
if(NOT DM_ENABLE_PROTO_TCP)
  list(FILTER dm_sources EXCLUDE REGEX "/src/link/proto/tcp\\.c$")
endif()
if(NOT DM_ENABLE_PROTO_UDP)
  list(FILTER dm_sources EXCLUDE REGEX "/src/link/proto/udp\\.c$")
endif()
if(NOT DM_ENABLE_PROTO_IPC)
  list(FILTER dm_sources EXCLUDE REGEX "/src/link/proto/ipc\\.c$")
endif()
if(NOT DM_ENABLE_TLS)
  list(FILTER dm_sources EXCLUDE REGEX "/src/link/proto/tls\\.c$")
endif()
if(NOT DM_ENABLE_MOD)
  list(FILTER dm_sources EXCLUDE REGEX "/src/mod\\.c$")
endif()
if(NOT DM_ENABLE_SYS_SCENE)
  list(FILTER dm_sources EXCLUDE REGEX "/src/scenario/sys_scene\\.c$")
endif()
if(NOT DM_ENABLE_GATHER)
  list(FILTER dm_sources EXCLUDE REGEX "/src/service/gather\\.c$")
endif()
if(NOT DM_ENABLE_FS_TOOLS)
  list(FILTER dm_sources EXCLUDE REGEX "/src/infra/(flock|sha256|fs_util)\\.c$")
endif()
set(dm_include_dir "${CMAKE_CURRENT_SOURCE_DIR}/include")

function(dm__apply_core_options tgt)
  if(DM_ENABLE_PROTO_TCP)
    target_compile_definitions(${tgt} PRIVATE DM_ENABLE_PROTO_TCP=1)
  endif()
  if(DM_ENABLE_PROTO_UDP)
    target_compile_definitions(${tgt} PRIVATE DM_ENABLE_PROTO_UDP=1)
  endif()
  if(DM_ENABLE_PROTO_IPC)
    target_compile_definitions(${tgt} PRIVATE DM_ENABLE_PROTO_IPC=1)
    if(WIN32)
      target_link_libraries(${tgt} PRIVATE advapi32)
    endif()
  endif()
  if(DM_ENABLE_TLS)
    target_link_libraries(${tgt} PRIVATE mbedtls mbedx509 mbedcrypto)
    target_compile_definitions(${tgt} PRIVATE DM_ENABLE_TLS=1)
  endif()
  if(DM_ENABLE_MOD)
    target_compile_definitions(${tgt} PRIVATE DM_ENABLE_MOD=1)
  endif()
  if(DM_ENABLE_SYS_SCENE)
    target_compile_definitions(${tgt} PRIVATE DM_ENABLE_SYS_SCENE=1)
  endif()
  if(DM_ENABLE_GATHER)
    target_compile_definitions(${tgt} PRIVATE DM_ENABLE_GATHER=1)
  endif()
  if(DM_ENABLE_FS_TOOLS)
    target_compile_definitions(${tgt} PRIVATE DM_ENABLE_FS_TOOLS=1)
    if(WIN32)
      target_link_libraries(${tgt} PRIVATE advapi32)
    endif()
  endif()
  if(WIN32)
    target_link_libraries(${tgt} PRIVATE shell32)
  endif()
endfunction()

# ---- 共享库 ---------------------------------------------------------------
add_library(dm SHARED ${dm_sources})
target_compile_definitions(dm
  PRIVATE DM_BUILDING_SHARED)
target_include_directories(dm PUBLIC
  $<BUILD_INTERFACE:${dm_include_dir}>
  $<INSTALL_INTERFACE:include>)
# uv:私有链接依赖。dm::libuv:PUBLIC usage requirement——因为公共头文件 dm.h
# 内部包含 <uv.h>,消费方即使不直接链接 uv,也必须拿到 libuv 的头文件路径。
target_link_libraries(dm PRIVATE uv)
target_link_libraries(dm PUBLIC dm::libuv)
dm__apply_core_options(dm)
set_target_properties(dm PROPERTIES
  C_STANDARD 11
  C_STANDARD_REQUIRED ON
  VERSION   ${PROJECT_VERSION}
  SOVERSION ${PROJECT_VERSION_MAJOR})
# Windows 下自动导出全部符号。libuv 的 319 个直通函数由生成器的 DM_API
# (__declspec(dllexport))装饰,而手写公共头(link.h/tlv.h/frame.h 等)
# 刻意不带可见性宏 —— 那会让"零依赖头"被迫包含 adapter.h。加本属性后
# 链接器按 .def/--export-all-symbols 导出全部,手写头保持干净。
# (仅在 Windows 生效:Linux/macOS 的共享库默认导出全部符号。)
set_target_properties(dm PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS TRUE)
dm_enable_strict_warnings(dm)

# ---- 静态库 ---------------------------------------------------------------
add_library(dm_static STATIC ${dm_sources}
  include/dm/list.h
  include/dm/tlv.h
  include/dm/mem.h
  include/dm/flock.h
  include/dm/sha256.h
  include/dm/fs_util.h
  include/dm/diag.h
  include/dm/rbtree.h)
target_include_directories(dm_static PUBLIC
  $<BUILD_INTERFACE:${dm_include_dir}>
  $<INSTALL_INTERFACE:include>)
# 与 `dm` 同理:uv_a 为私有链接依赖,dm::libuv 为 PUBLIC usage requirement,
# 把 libuv 的头文件路径传给消费方。
target_link_libraries(dm_static PRIVATE uv_a)
target_link_libraries(dm_static PUBLIC dm::libuv)
dm__apply_core_options(dm_static)
set_target_properties(dm_static PROPERTIES
  C_STANDARD 11
  C_STANDARD_REQUIRED ON
  OUTPUT_NAME "dm")
# 避免在 MSVC 下与共享库的导入库同名(dm.lib 对 dm.lib):静态库加 lib 前缀,
# 与 libuv 的做法一致。
if(WIN32)
  set_target_properties(dm_static PROPERTIES PREFIX "lib")
endif()
dm_enable_strict_warnings(dm_static)
