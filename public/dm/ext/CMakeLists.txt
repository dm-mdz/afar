# ============================================================================
# DM public/ext/ —— 同级可选重扩展集合（全默认 OFF，核心默认零引入）
#
#   DM_EXT_HTTP   -> dm_ext_http   (HTTP/1.1 + WebSocket + SSE, vendored llhttp)
#   DM_EXT_SQLITE -> dm_ext_sqlite (SQLite WAL + 单写线程 + 迁移, vendored sqlite3)
#   DM_EXT_JSON   -> dm_ext_json   (JSON AST + RFC 6901 + 敏感擦零, vendored yyjson)
#   DM_EXT_CRYPTO -> dm_ext_crypto (CSPRNG + HKDF + AES-GCM + Ed25519/X25519)
#   DM_EXT_PROC   -> dm_ext_proc   (隔离进程树执行 + 跨平台 PTY / ConPTY)
#
# 所有 dm_ext_* 均为 PIC 静态库，PUBLIC 链接 ${DM_EXT_CORE_TARGET}（默认 dm_static，
# 动态模块宿主可覆盖为 dm 以共享唯一路由表与 SLUB），第三方依赖全部 PRIVATE + SYSTEM 隔离。
# ============================================================================

if(NOT TARGET "${DM_EXT_CORE_TARGET}")
  message(FATAL_ERROR "DM_EXT_CORE_TARGET='${DM_EXT_CORE_TARGET}' is not a valid CMake target")
endif()

# ----------------------------------------------------------------------------
# 1. proto_http (dm_ext_http)
# ----------------------------------------------------------------------------
if(DM_EXT_HTTP AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/llhttp/src/llhttp.c")
  add_library(dm_llhttp STATIC
    third_party/llhttp/src/llhttp.c
    third_party/llhttp/src/api.c
    third_party/llhttp/src/http.c)
  set_target_properties(dm_llhttp PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON)
  target_include_directories(dm_llhttp SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/llhttp/include")

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/proto_http/src/http.c")
    add_library(dm_ext_http STATIC
      proto_http/src/http.c
      proto_http/src/ws.c)
    set_target_properties(dm_ext_http PROPERTIES
      C_STANDARD 11
      C_STANDARD_REQUIRED ON
      POSITION_INDEPENDENT_CODE ON)
    dm_enable_strict_warnings(dm_ext_http)
    target_include_directories(dm_ext_http PUBLIC
      "${CMAKE_CURRENT_SOURCE_DIR}/proto_http/include")
    target_include_directories(dm_ext_http PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/proto_http/src")
    target_link_libraries(dm_ext_http
      PUBLIC  ${DM_EXT_CORE_TARGET}
      PRIVATE dm_llhttp)
    add_library(dm::ext_http ALIAS dm_ext_http)
  endif()
endif()

# ----------------------------------------------------------------------------
# 2. db_sqlite (dm_ext_sqlite)
# ----------------------------------------------------------------------------
if(DM_EXT_SQLITE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sqlite3/sqlite3.c")
  add_library(dm_sqlite3 STATIC
    third_party/sqlite3/sqlite3.c)
  set_target_properties(dm_sqlite3 PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON)
  target_include_directories(dm_sqlite3 SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sqlite3")
  target_compile_definitions(dm_sqlite3 PRIVATE
    SQLITE_THREADSAFE=2
    SQLITE_ENABLE_FTS5=1
    SQLITE_DQS=0
    SQLITE_DEFAULT_FOREIGN_KEYS=1
    SQLITE_TEMP_STORE=2
    SQLITE_OMIT_LOAD_EXTENSION=1)
  if(UNIX AND NOT APPLE)
    target_link_libraries(dm_sqlite3 PRIVATE pthread dl m)
  elseif(UNIX)
    target_link_libraries(dm_sqlite3 PRIVATE pthread)
  endif()

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/db_sqlite/src/db.c")
    add_library(dm_ext_sqlite STATIC
      db_sqlite/src/db.c
      db_sqlite/src/db_migrate.c)
    set_target_properties(dm_ext_sqlite PROPERTIES
      C_STANDARD 11
      C_STANDARD_REQUIRED ON
      POSITION_INDEPENDENT_CODE ON)
    dm_enable_strict_warnings(dm_ext_sqlite)
    target_include_directories(dm_ext_sqlite PUBLIC
      "${CMAKE_CURRENT_SOURCE_DIR}/db_sqlite/include")
    target_include_directories(dm_ext_sqlite PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/db_sqlite/src")
    target_link_libraries(dm_ext_sqlite
      PUBLIC  ${DM_EXT_CORE_TARGET}
      PRIVATE dm_sqlite3)
    add_library(dm::ext_sqlite ALIAS dm_ext_sqlite)
  endif()
endif()

# ----------------------------------------------------------------------------
# 3. json (dm_ext_json)
# ----------------------------------------------------------------------------
if(DM_EXT_JSON AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/yyjson/src/yyjson.c")
  add_library(dm_yyjson STATIC
    third_party/yyjson/src/yyjson.c)
  set_target_properties(dm_yyjson PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON)
  target_include_directories(dm_yyjson SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/yyjson/src")

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/json/src/dm_json.c")
    add_library(dm_ext_json STATIC
      json/src/dm_json.c)
    set_target_properties(dm_ext_json PROPERTIES
      C_STANDARD 11
      C_STANDARD_REQUIRED ON
      POSITION_INDEPENDENT_CODE ON)
    dm_enable_strict_warnings(dm_ext_json)
    target_include_directories(dm_ext_json PUBLIC
      "${CMAKE_CURRENT_SOURCE_DIR}/json/include")
    target_link_libraries(dm_ext_json
      PUBLIC  ${DM_EXT_CORE_TARGET}
      PRIVATE dm_yyjson)
    add_library(dm::ext_json ALIAS dm_ext_json)
  endif()
endif()

# ----------------------------------------------------------------------------
# 4. crypto (dm_ext_crypto)
# ----------------------------------------------------------------------------
if(DM_EXT_CRYPTO AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/monocypher/monocypher.c")
  add_library(dm_monocypher STATIC
    third_party/monocypher/monocypher.c
    third_party/monocypher/monocypher-ed25519.c)
  set_target_properties(dm_monocypher PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON)
  target_include_directories(dm_monocypher SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/monocypher")

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/crypto/src/crypto.c")
    set(_dm_ext_crypto_sources crypto/src/crypto.c)
    if(WIN32)
      list(APPEND _dm_ext_crypto_sources crypto/src/plat/win/rand_plat.c)
    else()
      list(APPEND _dm_ext_crypto_sources crypto/src/plat/posix/rand_plat.c)
    endif()
    add_library(dm_ext_crypto STATIC ${_dm_ext_crypto_sources})
    set_target_properties(dm_ext_crypto PROPERTIES
      C_STANDARD 11
      C_STANDARD_REQUIRED ON
      POSITION_INDEPENDENT_CODE ON)
    dm_enable_strict_warnings(dm_ext_crypto)
    target_include_directories(dm_ext_crypto PUBLIC
      "${CMAKE_CURRENT_SOURCE_DIR}/crypto/include")
    target_link_libraries(dm_ext_crypto
      PUBLIC  ${DM_EXT_CORE_TARGET}
      PRIVATE dm_monocypher mbedcrypto)
    if(WIN32)
      target_link_libraries(dm_ext_crypto PRIVATE bcrypt)
    endif()
    add_library(dm::ext_crypto ALIAS dm_ext_crypto)
  endif()
endif()

# ----------------------------------------------------------------------------
# 5. proc_ext (dm_ext_proc)
# ----------------------------------------------------------------------------
if(DM_EXT_PROC AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/proc_ext/src/proc_ext.c")
  set(_dm_ext_proc_sources proc_ext/src/proc_ext.c)
  if(WIN32)
    list(APPEND _dm_ext_proc_sources
      proc_ext/src/plat/win/win_common.c
      proc_ext/src/plat/win/proc_plat.c
      proc_ext/src/plat/win/pty_plat.c)
  else()
    list(APPEND _dm_ext_proc_sources
      proc_ext/src/plat/posix/posix_common.c
      proc_ext/src/plat/posix/proc_plat.c
      proc_ext/src/plat/posix/pty_plat.c)
  endif()
  add_library(dm_ext_proc STATIC ${_dm_ext_proc_sources})
  set_target_properties(dm_ext_proc PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON)
  dm_enable_strict_warnings(dm_ext_proc)
  target_include_directories(dm_ext_proc PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/proc_ext/include")
  target_include_directories(dm_ext_proc PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/proc_ext/src")
  target_link_libraries(dm_ext_proc
    PUBLIC ${DM_EXT_CORE_TARGET})
  if(UNIX AND NOT APPLE)
    target_link_libraries(dm_ext_proc PRIVATE util)
  endif()
  add_library(dm::ext_proc ALIAS dm_ext_proc)
endif()
