/**
 ******************************************************************************
 * @file    pty.h
 * @brief   DM 跨平台交互式伪终端 PTY（Win32 ConPTY / macOS & Linux openpty）。
 *          所有 API 仅在 dm_default_loop() 主循环线程调用。
 ******************************************************************************
 */
#ifndef DM_PTY_H
#define DM_PTY_H

#include <dm/proc_ext.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define DM_PTY_DEFAULT_COLS 120u
#define DM_PTY_DEFAULT_ROWS 32u
#define DM_PTY_COLS_MIN 20u
#define DM_PTY_COLS_MAX 500u
#define DM_PTY_ROWS_MIN 5u
#define DM_PTY_ROWS_MAX 200u

typedef struct dm_pty dm_pty_st;

typedef struct dm_pty_opt
{
  const char *pcShell;        /* Shell 绝对路径；NULL=按系统起登录 Shell */
  const char *const *ppcArgs; /* 参数数组，NULL 结尾；pcShell==NULL 时自动补登录参数 */
  const char *const *ppcEnv;  /* 环境变量表，NULL 结尾；自动补 TERM=xterm-256color */
  const char *pcCwd;          /* 初始工作目录（UTF-8，可 NULL） */
  uint16 u16Cols;             /* 0 = 默认 120 */
  uint16 u16Rows;             /* 0 = 默认 32 */
} dm_pty_opt_st;

/* 打开交互式伪终端并挂接主循环异步读（失败自动关闭所有中间句柄） */
int dm_pty_open(dm_in const dm_pty_opt_st *pstOpt, dm_in dm_proc_out_cb pfOut,
                dm_in dm_proc_exit_cb pfExit, dm_io void *pvUser, dm_out dm_pty_st **ppstOut);

/* 向伪终端写入用户输入字节（支持控制字符如 0x03 Ctrl+C） */
int dm_pty_write(dm_io dm_pty_st *pstPty, dm_in const void *pvData, dm_in uint32 u32Len);

/* 动态调整伪终端窗口大小（Win32 ResizePseudoConsole / POSIX ioctl TIOCSWINSZ） */
int dm_pty_resize(dm_io dm_pty_st *pstPty, dm_in uint16 u16Cols, dm_in uint16 u16Rows);

/* 获取 PTY 宿主 Shell PID */
int dm_pty_pid(dm_in const dm_pty_st *pstPty);

/* 关闭伪终端并强杀残留子进程树，释放全部句柄与内存 */
int dm_pty_close(dm_io dm_pty_st *pstPty);

#ifdef __cplusplus
}
#endif

#endif /* DM_PTY_H */
