# ============================================================================
# dm —— 顶层构建入口
#
#   源码根 : public/          (本目录)
#   构建根 : build/           (配置时创建,由 python build.py clean 删除)
#
# 生成的目录结构:
#   build/bin    —— 可执行文件 + 运行时动态库(dm.dll / uv.dll / …)
#   build/lib    —— 静态库 + 导入库(dm_static、uv_a、…)
#   build/test   —— 模块化测试可执行文件,每个测试模块一个文件夹
#   build/log    —— 配置 / 编译 / 测试日志(由封装脚本写入)
#
# 第三方 libuv 原位、未修改地接入(public/core/libuv)。
# 它提供 `uv`(共享)与 `uv_a`(静态)两个目标;作为子项目时其自带测试自动跳过。
# ============================================================================

cmake_minimum_required(VERSION 3.16)

# 导出 build/compile_commands.json(覆盖本工程全部目标)。编辑器/IDE(VSCode
# C/C++、CLion 等)据此自动解析每个源文件的头文件路径与编译参数;配置后自动
# 重新生成,项目复制到其他电脑也无需手工配置。
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# VERSION 需与 core/dm/include/dm/version.h 中的 DM_VERSION_* 宏保持一致,
# 这是 dm 库自身的版本,与内置的 libuv 版本相互独立。
project(dm
  VERSION 3.5.1
  DESCRIPTION "dm - core library demo project"
  LANGUAGES C)

# 为单配置生成器(Ninja、Makefiles)设置一个合理的默认构建类型。
# 默认 Debug(断言启用、带调试符号表),与 build.py 的缺省一致;
# 需要发布构建时用 `release` 命令或在命令行传 -DCMAKE_BUILD_TYPE=Release。
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE "Debug" CACHE STRING "Build type" FORCE)
endif()

# ----------------------------------------------------------------------------
# 选项
# ----------------------------------------------------------------------------
option(DM_BUILD_MAIN  "构建 src/ 中的演示应用" ON)
option(DM_BUILD_TESTS "构建 test/ 中的模块化测试套件" ON)
option(DM_BUILD_PLUG  "构建插件侧交付件 plug/dm_plug(+可选 cmddm)" ON)
# cmddm 默认关闭:需要时由最外层构建脚本传入 dmcmd 标志(注入 -DDM_BUILD_CMDDM=ON),
# 或直接 cmake -DDM_BUILD_CMDDM=ON。见 build.py 的 dmcmd 用法。
option(DM_BUILD_CMDDM "构建 dm 侧调试命令行主机 plug/cmddm" OFF)
# 核心协议与运行期模块裁剪开关（全默认 ON，按需关闭以极简缩体；link.c 消息分发核心永久保留）
option(DM_ENABLE_PROTO_TCP "Enable built-in TCP(1) transport plugin" ON)
option(DM_ENABLE_PROTO_UDP "Enable built-in UDP(2) transport plugin" ON)
option(DM_ENABLE_PROTO_IPC "Enable built-in IPC(3) transport plugin" ON)
option(DM_ENABLE_TLS       "Enable built-in TLS(5) transport plugin via mbedTLS" ON)
option(DM_ENABLE_MOD       "Enable dynamic module hot-reload assembler (dm_mod)" ON)
option(DM_ENABLE_SYS_SCENE "Enable built-in system scenario (ECHO/STAT/MEM/LOG/SHUTDOWN/MOD)" ON)
option(DM_ENABLE_GATHER    "Enable generic N:1 gather service (dm_gather)" ON)
option(DM_ENABLE_FS_TOOLS  "Enable standalone infra tools (flock / sha256 / fs_util)" ON)

# 可选重扩展开关（全默认 OFF，位于同级 public/ext/，核心默认零引入）
option(DM_EXT_HTTP   "Build public/ext/proto_http (HTTP/WS/SSE via llhttp)" OFF)
option(DM_EXT_SQLITE "Build public/ext/db_sqlite (SQLite WAL + single writer thread)" OFF)
option(DM_EXT_JSON   "Build public/ext/json (yyjson + SLUB + sensitive zeroing)" OFF)
option(DM_EXT_CRYPTO "Build public/ext/crypto (monocypher + mbedcrypto AES-GCM/HKDF)" OFF)
option(DM_EXT_PROC   "Build public/ext/proc_ext (isolated process tree + PTY)" OFF)
set(DM_EXT_CORE_TARGET "dm_static" CACHE STRING "Core DM target linked by public/ext/* (dm_static or dm)")

# ----------------------------------------------------------------------------
# 输出布局(供下列所有目标共用)
# ----------------------------------------------------------------------------
set(DM_OUTPUT_BIN  "${CMAKE_BINARY_DIR}/bin")
set(DM_OUTPUT_LIB  "${CMAKE_BINARY_DIR}/lib")
set(DM_OUTPUT_TEST "${CMAKE_BINARY_DIR}/test")

# 运行时产物(可执行文件 + 动态库)-> bin;链接期产物 -> lib。
# 这是开源项目的惯用布局,让 DLL 与其可执行文件同目录,运行时无需配置 PATH。
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${DM_OUTPUT_BIN}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${DM_OUTPUT_LIB}")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${DM_OUTPUT_LIB}")
set(CMAKE_PDB_OUTPUT_DIRECTORY     "${DM_OUTPUT_BIN}")

# ----------------------------------------------------------------------------
# 自有目标编译器强告警与跨项目可移植防呆辅助函数(绝不用于第三方 libuv 与 dm-uvtest)
# ----------------------------------------------------------------------------
function(dm_enable_strict_warnings target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /WX /utf-8 /wd4200)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
      target_compile_options(${target} PRIVATE /experimental:c11atomics)
    endif()
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
    if(UNIX AND NOT APPLE)
      target_compile_definitions(${target} PRIVATE _GNU_SOURCE)
    endif()
  endif()
endfunction()

# ----------------------------------------------------------------------------
# 第三方依赖
# ----------------------------------------------------------------------------
# libuv —— 内置、未修改,位于其原始位置（开启 PIC 供共享库 dm_plug_full 私有静态链接）。
add_subdirectory(core/libuv)
if(TARGET uv_a)
  set_target_properties(uv_a PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

# mbedTLS 3.6.8 LTS —— 内置、未修改,位于其原始位置(由 DM_ENABLE_TLS 或 DM_EXT_CRYPTO 门控)。
# 关闭上游测试/程序/致命告警防污染 CTest 与构建,开启 PIC 供共享库 dm/dm_plug_full/dm_ext_crypto
# 私有静态链接,并以 SYSTEM 头隔离防止 mbedTLS 头文件触发自有目标 -Werror。
if(DM_ENABLE_TLS OR DM_EXT_CRYPTO)
  set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
  set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
  set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
  set(MBEDTLS_USER_CONFIG_FILE "mbedtls_user_config.h" CACHE FILEPATH "" FORCE)
  if(UNIX)
    set(LINK_WITH_PTHREAD ON CACHE BOOL "" FORCE)
  endif()
  set(_dm_saved_pic "${CMAKE_POSITION_INDEPENDENT_CODE}")
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  add_subdirectory(core/mbedtls)
  set(CMAKE_POSITION_INDEPENDENT_CODE "${_dm_saved_pic}")
  foreach(_mb_tgt mbedcrypto mbedx509 mbedtls everest p256m)
    if(TARGET ${_mb_tgt})
      target_include_directories(${_mb_tgt} SYSTEM PUBLIC
        "${PROJECT_SOURCE_DIR}/core/mbedtls/include"
        "${PROJECT_SOURCE_DIR}/core")
      if(MSVC)
        target_compile_options(${_mb_tgt} PRIVATE /utf-8)
      endif()
    endif()
  endforeach()
  if(WIN32 AND TARGET mbedcrypto)
    add_library(dm_mbedtls_win_lock STATIC
      "${PROJECT_SOURCE_DIR}/core/mbedtls_win_lock.c")
    set_target_properties(dm_mbedtls_win_lock PROPERTIES
      C_STANDARD 11
      C_STANDARD_REQUIRED ON
      POSITION_INDEPENDENT_CODE ON)
    target_include_directories(dm_mbedtls_win_lock SYSTEM PRIVATE
      "${PROJECT_SOURCE_DIR}/core/mbedtls/include"
      "${PROJECT_SOURCE_DIR}/core")
    target_compile_definitions(dm_mbedtls_win_lock PRIVATE
      MBEDTLS_USER_CONFIG_FILE="${MBEDTLS_USER_CONFIG_FILE}")
    dm_enable_strict_warnings(dm_mbedtls_win_lock)
    if(MSVC)
      if(CMAKE_SIZEOF_VOID_P EQUAL 4)
        target_link_options(dm_mbedtls_win_lock INTERFACE "/INCLUDE:_g_pfDmTlsWinCrtInit")
      else()
        target_link_options(dm_mbedtls_win_lock INTERFACE "/INCLUDE:g_pfDmTlsWinCrtInit")
      endif()
    elseif(MINGW)
      if(CMAKE_SIZEOF_VOID_P EQUAL 4)
        target_link_options(dm_mbedtls_win_lock INTERFACE "-Wl,-u,_dm__tls_win_lock_ensure")
      else()
        target_link_options(dm_mbedtls_win_lock INTERFACE "-Wl,-u,dm__tls_win_lock_ensure")
      endif()
    endif()
    target_link_libraries(mbedcrypto PUBLIC dm_mbedtls_win_lock)
  endif()
endif()

# ----------------------------------------------------------------------------
# libuv 头文件路径目标。
#
# dm 的公共头文件(core/dm/include/dm.h)包含 <uv.h>,因此 libuv 头文件路径是
# 每个 dm 消费方都需要的 usage requirement。这里用一个 INTERFACE 目标暴露它,
# 并由下面的 dm 库 PUBLIC 链接,使 `dm` / `dm_static` 的消费方自动获得,
# 无需手动配置 include 路径。
#
# 任何需要原始 libuv 头文件(不含库链接)的消费方也可以直接链接它。
# ----------------------------------------------------------------------------
add_library(dm_libuv_headers INTERFACE)
target_include_directories(dm_libuv_headers INTERFACE
  "${PROJECT_SOURCE_DIR}/core/libuv/include")
add_library(dm::libuv ALIAS dm_libuv_headers)

# ----------------------------------------------------------------------------
# 项目库:dm(共享 + 静态)
# ----------------------------------------------------------------------------
add_subdirectory(core/dm)

# ----------------------------------------------------------------------------
# 同级可选扩展(public/ext/, 默认全 OFF, 仅在启用任一 DM_EXT_* 开关时引入)
# ----------------------------------------------------------------------------
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ext/CMakeLists.txt" AND
   (DM_EXT_HTTP OR DM_EXT_SQLITE OR DM_EXT_JSON OR DM_EXT_CRYPTO OR DM_EXT_PROC))
  add_subdirectory(ext)
endif()

# ----------------------------------------------------------------------------
# 插件侧交付件(dm_plug 插件库 + 可选 cmddm 调试主机)
# ----------------------------------------------------------------------------
if(DM_BUILD_PLUG)
  add_subdirectory(plug)
endif()

# ----------------------------------------------------------------------------
# 演示应用
# ----------------------------------------------------------------------------
if(DM_BUILD_MAIN)
  add_subdirectory(../src src)
endif()

# ----------------------------------------------------------------------------
# 模块化测试
# ----------------------------------------------------------------------------
if(DM_BUILD_TESTS)
  enable_testing()
  add_subdirectory(../test test)
endif()
