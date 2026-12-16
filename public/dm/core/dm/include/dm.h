/**
 ******************************************************************************
 * @file    dm.h
 * @author  MDZ
 * @version 0.1.0
 * @brief   dm 全局使用接口，适配 libuv（自动生成桥接见 dm/adapter.h）。
 ******************************************************************************
 */
#ifndef DM_H
#define DM_H

/*
 * 应用代码只需包含 <dm.h>、使用 dm_* 名字,从不直接接触 libuv。
 * libuv 作为独立、未修改的内置依赖(public/core/libuv)存在。
 * 整个适配层都放在自动生成的头文件 dm/adapter.h(及其实现 src/adapter/adapter.c)中,
 * 因此升级 libuv 只需要重新运行 tools/gen_dm_adapters.js。
 *
 * dm 自身版本(dm_version / dm_version_string)定义在 dm/version.h,与内置的
 * libuv 版本相互独立;libuv 版本通过 dm_uv_version / dm_uv_version_string 获取。
 */

#include <dm/version.h>
#include <dm/adapter.h>
#include <dm/errno.h>
#include <dm/type.h>

#include <stdio.h>  /* DMASSERT 用 fprintf(stderr, ...) */
#include <stdlib.h> /* DMASSERT 用 abort */

#ifdef __cplusplus
extern "C"
{
#endif

/* NULL:C++ 下为 0(可隐式转任意指针),C 下为 (void*)0,保证两语言均可使用 */
#ifndef NULL
#ifdef __cplusplus
#define NULL 0
#else
#define NULL ((void *)0)
#endif
#endif

/* DMFW_ASSERT:1=启用、0=关闭(默认启用,可用 -DDMFW_ASSERT=0 覆盖)。
 * 注意:必须是宏(0/1),不能用枚举常量——预处理器的 #if 不认枚举。 */
#ifndef DMFW_ASSERT
#define DMFW_ASSERT 1
#endif

/*
 * DMASSERT:断言。
 *  - Debug 构建(未定义 NDEBUG,CMake 的 Debug 类型)默认启用;
 *  - Release 构建(CMake 自动定义 NDEBUG)默认禁用,断言代码不编译、不占符号;
 *  - 也可用 -DDMFW_ASSERT=0 强制禁用。
 * do-while 包装可安全用于 if/else;printf/abort 见上方 stdio/stdlib 引入。
 */
#if defined(NDEBUG) || (DMFW_ASSERT == 0)
#define DMASSERT(cond) ((void)0)
#else
#define DMASSERT(cond)                                                                             \
  do                                                                                               \
  {                                                                                                \
    if (!(cond))                                                                                   \
    {                                                                                              \
      fprintf(stderr, "DM scenario assertion failed: %s, file %s, line %d\n", #cond, __FILE__,     \
              __LINE__);                                                                           \
      abort();                                                                                     \
    }                                                                                              \
  } while (0)
#endif

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

/* clang-format off */
/* 保持与 libuv/uvtest task.h 完全一致的空白 token，避免 -Wmacro-redefined 告警 */
#define container_of(ptr, type, member) \
  ((type *) ((char *) (ptr) - offsetof(type, member)))
/* clang-format on */

/* ===================================================================== */
/* 错误码 —— 与 libuv 相同的划分:数值在 dm/errno.h,清单/枚举/查询在主头  */
/* 文件(本文件)。标准错误码(DM_E2BIG = UV_E2BIG …)复用 libuv。          */
/* ===================================================================== */

/* 成功(与 libuv 一致:0 表示成功) */
#define DM_SUCCESS 0

/*
 * dm 错误码映射宏,参考 libuv 的 UV_ERRNO_MAP。
 * 每行一条 XX(code, "说明");枚举与字符串查询都由它生成,新增错误码只需加一行。
 * 同步修改errno.h 中 DM__xxx 宏定义,保证数值不冲突。
 */
#define DM_ERRNO_MAP(XX)                                                                           \
  XX(FAILD, "failed")                                                                              \
  XX(INVALID, "invalid argument")                                                                  \
  XX(ALLOC, "memory allocation failed")                                                            \
  XX(NOT_FOUND, "not found")                                                                       \
  XX(EXISTS, "already exists")                                                                     \
  XX(BUSY, "resource busy")                                                                        \
  XX(IO, "i/o error")                                                                              \
  XX(TIMEOUT, "operation timed out")                                                               \
  XX(PERM, "permission denied")                                                                    \
  XX(RANGE, "value out of range")                                                                  \
  XX(OVERFLOW, "buffer overflow or truncated data")                                                \
  XX(LINK_ERR_ARG, "link invalid argument")                                                        \
  XX(LINK_ERR_STATE, "link invalid state")                                                         \
  XX(LINK_ERR_NO_BEFORE, "link before not registered")                                             \
  XX(LINK_ERR_NOT_FOUND, "link not found")                                                         \
  XX(LINK_ERR_REREGIST, "link re-registered")                                                      \
  XX(LINK_ERR_WIRE, "link wire protocol error")                                                    \
  XX(UNSUPPORTED, "operation not supported")                                                       \
  XX(LINK_ERR_PROTO_FULL, "link protocol table full")                                              \
  XX(LINK_ERR_PROTO_UNREG, "link protocol not registered")                                         \
  XX(LINK_ERR_TLS, "link tls error")                                                               \
  XX(MOD_ERR_LOAD, "module load failed")                                                           \
  XX(MOD_ERR_ABI, "module abi mismatch")                                                           \
  XX(MOD_ERR_INIT, "module init failed")                                                           \
  XX(MOD_ERR_BUSY, "module busy or draining")                                                      \
  XX(MOD_ERR_NOT_FOUND, "module not found")                                                        \
  XX(CANCELLED, "operation cancelled")

/* 枚举:由 DM_ERRNO_MAP 生成(第二条参数 _ 在枚举中忽略) */
typedef enum
{
#define XX(code, _) DM_##code = DM__##code,
  DM_ERRNO_MAP(XX)
#undef XX
} dm_errno_et;

/*
 * 错误码 -> 说明字符串(统一入口)。
 *  - dm 自有错误码:查 DM_ERRNO_MAP 生成的 switch;
 *  - 标准 libuv 错误码(如 DM_E2BIG = UV_E2BIG):转交接口层 dm_strerror
 *    (adapter.h 中 dm_strerror 封装 uv_strerror,应用不直接接触 libuv)。
 * 应用层打印错误字符串一律用本函数,不要直接用 dm_strerror。
 */
static inline const char *dm_errno_str(dm_in int err)
{
  switch (err)
  {
  case DM_SUCCESS:
    return "success";
#define XX(code, msg)                                                                              \
  case DM_##code:                                                                                  \
    return msg;
    DM_ERRNO_MAP(XX)
#undef XX
  default:
    if ((err <= DM_ERR_EXT_BASE) && (err >= DM_ERR_EXT_MIN))
    {
      return "extension error";
    }
    return dm_strerror(err);
  }
}
/* ==========================================================================
 * dm —— link 声明位置
 * ========================================================================== */
/* 处理器(注册表条目:按 LINKID 统一索引 before/work/after) */
typedef int (*dm_link_before_cb)(void *pvArg);
typedef void (*dm_link_work_cb)(void *pvArg);
typedef void (*dm_link_after_cb)(void *pvArg, int iStatus);

typedef struct dm_link_handler
{
  uint uiLinkID;
  dm_link_before_cb pfBefore;
  dm_link_work_cb pfWork;
  dm_link_after_cb pfAfter;
} dm_link_handler_st;

/* ===================================================================== */
/* dm —— 自有 API(不属于 libuv 适配部分)                                 */
/* ===================================================================== */

/* dm 库版本号,打包成整数(major<<16 | minor<<8 | patch)。 */
DM_API unsigned int dm_version(void);

/* dm 库版本字符串,例如 "3.5.0"。 */
DM_API const char *dm_version_string(void);

/* dm 库版本号(与 dm_version 相同的打包整数)。 */
DM_API unsigned int dm_version_hex(void);

/* 打印一条 hello 横幅(内部委托给 libuv),成功返回 0。 */
DM_API int dm_hello(void);

/*
 * 本体交付件入口:起默认 loop -> dm_link_init -> dm_run -> 收尾。
 * 由应用侧 main() 直接转调,应用自己不持有 loop 与 link。
 */
DM_API int dm_main(dm_in int argc, dm_in char **argv);

/**
 * @brief 获取跨平台 UTF-8 编码的命令行参数副本（消除 Windows ANSI argv 中文乱码）。
 *        - Windows：忽略 ANSI ppcArgv，调用 GetCommandLineW + CommandLineToArgvW 并按
 *          CP_UTF8 + WC_ERR_INVALID_CHARS 转换全部实参；
 *        - POSIX（macOS / Linux）：按字节深拷贝 ppcArgv[0..iArgc-1]，保证三端所有权完全一致。
 *        输出数组长度为 (*piOutArgc + 1)，末尾保证置 NULL；全部内存经 DM SLUB
 *        （DM_MEM_TAG_INFRA_OS）分配，调用方必须成对调用 dm_os_argv_free(*piOutArgc, *pppcOutArgv)
 *        释放。线程约束：可在任意线程调用（纯栈 + SLUB 线程安全），推荐在 main() 入口调用一次。
 * @return DM_SUCCESS 成功；DM_INVALID 参数非法或含非法 UTF-16 代理项；DM_ALLOC 内存不足；
 *         DM_IO 获取 Windows 命令行失败。
 */
DM_API int dm_os_argv_utf8(dm_in int iArgc, dm_in char **ppcArgv, dm_out int *piOutArgc,
                           dm_out char ***pppcOutArgv);

/**
 * @brief 释放 dm_os_argv_utf8() 分配的参数数组及全部字符串（ppcArgv == NULL 时安全空操作）。
 */
DM_API void dm_os_argv_free(dm_in int iArgc, dm_io char **ppcArgv);

/*
 * uv_loop_configure 是 libuv 唯一变参函数,C 无法前向 `...`,
 * 生成器跳过它,在 dm.c 手工适配(读取变参后按选项分发)。
 */
DM_API int dm_loop_configure(dm_io dm_loop_st *loop, dm_in dm_loop_option_et option, ...);

typedef void *(*dm_malloc_func)(size_t size);
typedef void *(*dm_realloc_func)(void *ptr, size_t size);
typedef void *(*dm_calloc_func)(size_t count, size_t size);
typedef void (*dm_free_func)(void *ptr);

/* 替换无标签 dm_malloc/calloc/realloc/free 与 libuv 的分配器。
 * 注意:仅影响无标签组与 libuv,dm_*_tag 始终走内置 SLUB;跨组须配对释放。 */
DM_API int dm_replace_allocator(dm_in dm_malloc_func malloc_func,
                                dm_in dm_realloc_func realloc_func,
                                dm_in dm_calloc_func calloc_func, dm_in dm_free_func free_func);

/* 内存分配/释放默认走内置极简 SLUB 分配器(可通过 dm_replace_allocator 替换)。
 * 须与 dm_free 配对释放;若使用 dm_*_tag 则配对 dm_free_tag(默认 SLUB 模式下因共头仅具容错)。 */
DM_API void *dm_malloc(dm_in size_t size);
DM_API void *dm_calloc(dm_in size_t count, dm_in size_t size);
DM_API void *dm_realloc(dm_io void *ptr, dm_in size_t size);
DM_API void *dm_reallocf(dm_io void *ptr, dm_in size_t size);
DM_API void dm_free(dm_io void *ptr);

/* 获取监听地址和端口 */
DM_API struct sockaddr_in *dm_get_listen_addr4(void);
DM_API struct sockaddr_in6 *dm_get_listen_addr6(void);
DM_API int dm_get_listen_port(void);

/* 设置监听端口(缺省 37373)。必须在 dm_link_init() 之前调用 ——
 * link_proto 在 init 时取一次地址,之后再改就晚了。进程自己选端口时用它。 */
DM_API void dm_set_listen_port(dm_in uint16 u16Port);

/* 绑定当前线程为 DM 主事件循环线程（TSan 安全原子状态机，dm_main() 自动调用，支持单测重设） */
DM_API void dm_set_loop_thread(void);

/* 标记当前是否处于初始化阶段（DM_TRUE=允许启动期一次性同步操作，DM_FALSE=运行期禁用阻塞调用） */
DM_API void dm_set_init_phase(dm_in bool_t bInInit);

/* 查询当前调用线程是否为已绑定的主事件循环线程（未绑定时返回 DM_FALSE） */
DM_API bool_t dm_in_loop(void);

/* 查询当前是否处于初始化阶段（供外部模块做启动期/运行期契约校验） */
DM_API bool_t dm_in_init(void);

/* ==========================================================================
 * 业务内存标签 ID(固定 ID,供 dm_malloc_tag / DM_MEM_ALLOC_TAG 使用)。
 * 说明:
 *   - ID 固定且不重复;轻量标签统计按 ID 用定长数组 + 原子计数,无锁。
 *   - 分段:0~99 libuv 整体;100~199 link 层;200~499 各层预留。
 *   - 新增标签:先在对应预留区补 #define,再在 mem.c 的名称表 g_apcTagName
 *     同步加一行名称。
 * ========================================================================== */

/* ---- libuv 整体(0~99) ---- */
#define DM_MEM_TAG_UV_LOOP 0   /* 事件循环 */
#define DM_MEM_TAG_UV_TIMER 1  /* 定时器 */
#define DM_MEM_TAG_UV_ASYNC 2  /* 跨线程唤醒 */
#define DM_MEM_TAG_UV_TCP 3    /* TCP */
#define DM_MEM_TAG_UV_PIPE 4   /* 管道 */
#define DM_MEM_TAG_UV_FS 5     /* 文件系统 */
#define DM_MEM_TAG_UV_WORK 6   /* 线程池 work */
#define DM_MEM_TAG_UV_DNS 7    /* 域名解析 */
#define DM_MEM_TAG_UV_SIGNAL 8 /* 信号 */
#define DM_MEM_TAG_UV_OTHER 9  /* libuv 其他 / 兜底 */

/* ---- link 层(100~199) ---- */
#define DM_MEM_TAG_LINK_CALLBACK 100 /* 回调函数 */
#define DM_MEM_TAG_LINK_CONN 101     /* 连接 */
#define DM_MEM_TAG_LINK_SESSION 102  /* 会话 */
#define DM_MEM_TAG_LINK_FRAME 103    /* 帧/消息 */
#define DM_MEM_TAG_LINK_TX 104       /* 发送缓冲 */
#define DM_MEM_TAG_LINK_RX 105       /* 接收缓冲 */

/* ---- 预留区(200~499):按层预留在注释处,后续按需补 #define ---- */
/* 预留:200~299  infra 基础层 */
#define DM_MEM_TAG_INFRA_HASH 200  /* 哈希表(桶与节点) */
#define DM_MEM_TAG_INFRA_FLOCK 201 /* 跨进程文件锁句柄 dm_flock */
#define DM_MEM_TAG_INFRA_OS 202    /* 跨平台 OS 辅助（如 UTF-8 命令行参数副本） */
/* 预留:300~399  service 层(DM 通用服务层,按需分配 tag) */
#define DM_MEM_TAG_SERVICE_GATHER 300 /* 通用 N:1 汇聚服务 dm_gather */
#define DM_MEM_TAG_MOD 301            /* 动态业务模块热加载管理 dm_mod */
#define DM_MEM_TAG_SCENARIO 400       /* 场景层业务(应用侧任务体/上下文) */

/* 标签槽总数(定长数组容量,须大于所有已用 ID) */
#define DM_MEM_TAG_COUNT 500

/* 带业务标签的分配接口(按模块统计泄漏)。注意:tag 分配的块必须用
 * dm_free_tag 释放(计数一致);dm_realloc_tag 保留原块标签。 */
DM_API void *dm_malloc_tag(dm_in size_t size, dm_in int tag);
DM_API void *dm_calloc_tag(dm_in size_t count, dm_in size_t size, dm_in int tag);
DM_API void *dm_realloc_tag(dm_io void *ptr, dm_in size_t size);
DM_API void dm_free_tag(dm_io void *ptr);

#ifdef __cplusplus
}
#endif

#endif /* DM_H */
