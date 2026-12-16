/**
 ******************************************************************************
 * @file    proc_ext.h
 * @brief   DM 跨平台高级子进程扩展（无黑窗、句柄白名单隔离、整树强杀与启动时间戳核对）。
 *          - dm_proc_run_isolated() 仅允许在后台线程池调用，严禁阻塞主循环；
 *          - dm_proc_spawn/write/stop/free 仅在 dm_default_loop() 主循环线程调用。
 ******************************************************************************
 */
#ifndef DM_PROC_EXT_H
#define DM_PROC_EXT_H

#include <dm/errno.h>
#include <dm/type.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define DM_PROC_DEFAULT_TIMEOUT_MS 10000u            /* 短命令默认超时 10s */
#define DM_PROC_DEFAULT_MAX_OUT (4u * 1024u * 1024u) /* 默认输出捕获上限 4MB */
#define DM_PROC_READ_CHUNK_BYTES 1024u               /* 单次管道读块 1024B */

/* 跨线程无锁取消令牌（零 _Atomic 泄露，C11/C++20 通用；严禁外部裸读写，
 * 通过 dm_proc_cancel_set / dm_proc_cancel_reset / dm_proc_cancel_is_set 访问） */
typedef struct dm_proc_cancel
{
  uint32 u32Flag; /* 0=未取消，非0=已取消（内部原子 Release/Acquire 读写） */
} dm_proc_cancel_st;

#define DM_PROC_CANCEL_INIT {0u}

/* 触发取消令牌（全线程安全，原子 Release 写 1） */
void dm_proc_cancel_set(dm_io dm_proc_cancel_st *pstCancel);

/* 复位取消令牌以便复用（全线程安全，原子 Release 写 0） */
void dm_proc_cancel_reset(dm_io dm_proc_cancel_st *pstCancel);

/* 查询取消令牌状态（全线程安全，原子 Acquire 读；NULL 返回 DM_FALSE） */
bool_t dm_proc_cancel_is_set(dm_in const dm_proc_cancel_st *pstCancel);

/* 子进程启动配置（全字段只读借用，函数返回后调用方可立即释放） */
typedef struct dm_proc_opt
{
  const char *pcExe;          /* 程序绝对路径（UTF-8，必填） */
  const char *const *ppcArgs; /* 参数数组，NULL 结尾（不含 argv[0]，可 NULL） */
  const char *const *ppcEnv;  /* 显式环境变量表 "K=V"，NULL 结尾；NULL=使用脱敏最小环境 */
  const char *pcCwd;          /* 工作目录（UTF-8，NULL=继承当前工作目录） */
  uint32 u32TimeoutMs;        /* 0 = 默认 10000ms（仅 dm_proc_run_isolated 生效） */
  uint32 u32SilenceMs;        /* 无输出静默强杀毫秒，0 = 不启用 */
  uint32 u32MaxOutBytes;      /* 输出捕获上限，0 = 默认 4MB（超限继续排空防阻塞） */
  bool_t bHideWindow;         /* Win32: CREATE_NO_WINDOW，禁止弹出黑色控制台窗口 */
  bool_t bMergeStderr;        /* DM_TRUE=把 stderr 合并到 stdout 同一管道 */
  const dm_proc_cancel_st
      *pstCancel; /* 可选跨线程原子取消令牌（NULL=不启用，仅 run_isolated 生效） */
} dm_proc_opt_st;

/* 一次性短命令同步隔离执行结果 */
typedef struct dm_proc_res
{
  int iExitCode;            /* 进程退出码（被信号终止时为 128 + sig） */
  bool_t bTimedOut;         /* 是否因超过 u32TimeoutMs 被整树强杀 */
  bool_t bSilenceKilled;    /* 是否因无输出超过 u32SilenceMs 被整树强杀 */
  bool_t bGrandchildReaped; /* 主进程退了但孙进程占着管道，已被 0 延迟强杀 */
  bool_t bTruncated;        /* 输出是否超过 uCap / u32MaxOutBytes 而截断 */
  bool_t bCancelled;        /* 是否因 pstCancel 触发而被整树强杀（同时函数返回 DM_CANCELLED） */
} dm_proc_res_st;

typedef struct dm_proc dm_proc_st;

/* 子进程输出回调（主循环线程触发，pu8Data 仅在回调内有效） */
typedef void (*dm_proc_out_cb)(dm_in const uint8 *pu8Data, dm_in uint32 u32Len, dm_io void *pvUser);

/* 子进程退出回调（主循环线程触发，每个进程实例最多回调一次） */
typedef void (*dm_proc_exit_cb)(dm_in int iExitCode, dm_in int iSig, dm_io void *pvUser);

/* 一次性短命令同步隔离执行（仅限线程池调用；主线程调用直接返 DM_PERM） */
int dm_proc_run_isolated(dm_in const dm_proc_opt_st *pstOpt, dm_out char *pcOut, dm_in size_t uCap,
                         dm_out size_t *puOutLen, dm_out dm_proc_res_st *pstRes);

/* 常驻/受控长进程异步拉起（主线程调用，自动套 Win32 JobObject / POSIX 独立进程组） */
int dm_proc_spawn(dm_in const dm_proc_opt_st *pstOpt, dm_in dm_proc_out_cb pfOut,
                  dm_in dm_proc_exit_cb pfExit, dm_io void *pvUser, dm_out dm_proc_st **ppstOut);

/* 向异步子进程 stdin 写入数据（受背压上限控制，队列满返 DM_BUSY） */
int dm_proc_write(dm_io dm_proc_st *pstProc, dm_in const void *pvData, dm_in uint32 u32Len);

/* 获取异步子进程当前系统 PID（无效或已退返回 0） */
int dm_proc_pid(dm_in const dm_proc_st *pstProc);

/* 探测系统 PID 当前是否存活（不含僵尸态） */
bool_t dm_proc_is_alive(dm_in int iPid);

/* 查询系统 PID 的进程创建时间（毫秒级锚点，防 PID 复用误杀核对） */
int dm_proc_start_ms(dm_in int iPid, dm_out uint64 *pu64StartMsOut);

/* 先优雅停机（SIGTERM / Ctrl+Break），超时 u32GraceMs 仍未退则整树强杀 */
int dm_proc_stop(dm_io dm_proc_st *pstProc, dm_in uint32 u32GraceMs);

/* 按系统 PID 直接强杀整个进程树（Win32 Job/Toolhelp 枚举 / POSIX killpg SIGKILL） */
int dm_proc_kill_tree(dm_in int iPid);

/* 释放进程对象（若尚未退出将同步触发整树强杀） */
void dm_proc_free(dm_io dm_proc_st *pstProc);

#ifdef __cplusplus
}
#endif

#endif /* DM_PROC_EXT_H */
