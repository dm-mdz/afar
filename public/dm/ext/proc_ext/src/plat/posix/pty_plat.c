/**
 ******************************************************************************
 * @file    pty_plat.c
 * @brief   DM 跨平台交互式伪终端 PTY 的 POSIX 平台实现（macOS / Linux openpty + TIOCSWINSZ）。
 ******************************************************************************
 */

#define DM_LOG_MOD "pty_plat"
#include "posix_common.h"
#include <dm/pty.h>
#include <dm.h>
#include <dm/log.h>
#include <dm/mem.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <util.h>
#elif defined(__linux__)
#include <pty.h>
#endif

/* ============================ 常量与内部结构 ============================ */

typedef struct dm__posix_pty
{
  pid_t tPid;     /* PTY 会话首领（Shell PID & PGID） */
  int iMasterFd;  /* PTY master 非阻塞文件描述符 */
  bool_t bExited; /* 是否已完成 waitpid 回收 */
} dm__posix_pty_st;

/* ============================ POSIX PTY 辅助 ============================ */

static const char *dm__pty_pick_shell(dm_in const char *pcOptShell)
{
  static const char *const s_apcAllowed[] = {
      "/bin/zsh",
      "/bin/bash",
      "/usr/bin/zsh",
      "/usr/bin/bash",
      "/usr/local/bin/zsh",
      "/usr/local/bin/bash",
      "/opt/homebrew/bin/zsh",
      "/opt/homebrew/bin/bash",
      "/bin/sh",
  };
  const char *pcEnvShell = NULL;
  size_t uIdx = 0u;

  if ((NULL != pcOptShell) && ('\0' != pcOptShell[0]))
  {
    return pcOptShell;
  }
  pcEnvShell = getenv("SHELL");
  if (NULL != pcEnvShell)
  {
    for (uIdx = 0u; uIdx < ARRAY_SIZE(s_apcAllowed); uIdx++)
    {
      if ((0 == strcmp(pcEnvShell, s_apcAllowed[uIdx])) && (0 == access(s_apcAllowed[uIdx], X_OK)))
      {
        return s_apcAllowed[uIdx];
      }
    }
  }
  for (uIdx = 0u; uIdx < ARRAY_SIZE(s_apcAllowed); uIdx++)
  {
    if (0 == access(s_apcAllowed[uIdx], X_OK))
    {
      return s_apcAllowed[uIdx];
    }
  }
  return "/bin/sh";
}

static bool_t dm__pty_shell_supports_login(dm_in const char *pcShell)
{
  const char *pcBase = strrchr(pcShell, '/');
  const char *pcName = (NULL != pcBase) ? (pcBase + 1) : pcShell;

  if ((0 == strcmp(pcName, "zsh")) || (0 == strcmp(pcName, "bash")))
  {
    return DM_TRUE;
  }
  return DM_FALSE;
}

static char **dm__pty_build_argv(dm_in const char *pcShell, dm_in bool_t bAutoLogin,
                                 dm_in const char *const *ppcArgs)
{
  size_t uCount = 1u;
  size_t uIdx = 0u;
  char **ppcArgv = NULL;

  if (NULL != ppcArgs)
  {
    while (NULL != ppcArgs[uIdx])
    {
      uCount++;
      uIdx++;
    }
  }
  else if ((DM_TRUE == bAutoLogin) && (DM_TRUE == dm__pty_shell_supports_login(pcShell)))
  {
    uCount = 2u;
  }

  ppcArgv = (char **)dm_calloc_tag(uCount + 1u, sizeof(char *), DM_MEM_TAG_PTY);
  if (NULL == ppcArgv)
  {
    return NULL;
  }
  ppcArgv[0] = (char *)(uintptr_t)pcShell;
  if (NULL != ppcArgs)
  {
    for (uIdx = 0u; NULL != ppcArgs[uIdx]; uIdx++)
    {
      ppcArgv[uIdx + 1u] = (char *)(uintptr_t)ppcArgs[uIdx];
    }
  }
  else if (2u == uCount)
  {
    ppcArgv[1] = (char *)(uintptr_t)"-l";
  }
  ppcArgv[uCount] = NULL;
  return ppcArgv;
}

static void dm__pty_child_exec(dm_in int iSlaveFd, dm_in int iErrWriteFd, dm_in const char *pcShell,
                               dm_in const char *pcCwd, dm_in char *const *ppcArgv,
                               dm_in char *const *ppcEnv)
{
  int iLocalSlave = iSlaveFd;
  int iLocalErr = iErrWriteFd;
  int iErr = 0;

  (void)setsid();
  if (iLocalSlave < 0)
  {
    _exit(127);
  }
  /* 重定向 0/1/2 前先将 <= 2 的源描述符迁至 >= 3，防冲突与 dup2(x,x) 残留 CLOEXEC */
  dm__posix_lift_fd(&iLocalSlave);
  dm__posix_lift_fd(&iLocalErr);
  if (iLocalSlave < 0)
  {
    _exit(127);
  }

  (void)ioctl(iLocalSlave, TIOCSCTTY, 0);
  (void)dup2(iLocalSlave, STDIN_FILENO);
  (void)dup2(iLocalSlave, STDOUT_FILENO);
  (void)dup2(iLocalSlave, STDERR_FILENO);
  dm__posix_clear_cloexec(STDIN_FILENO);
  dm__posix_clear_cloexec(STDOUT_FILENO);
  dm__posix_clear_cloexec(STDERR_FILENO);

  dm__posix_close_extra_fds(iLocalErr);

  if ((NULL != pcCwd) && ('\0' != pcCwd[0]))
  {
    if (0 != chdir(pcCwd))
    {
      iErr = errno;
      if (write(iLocalErr, &iErr, sizeof(iErr)) < 0)
      {
        _exit(127);
      }
      _exit(127);
    }
  }

  (void)execve(pcShell, ppcArgv, ppcEnv);
  iErr = errno;
  if (write(iLocalErr, &iErr, sizeof(iErr)) < 0)
  {
    _exit(127);
  }
  _exit(127);
}

int dm__plat_pty_open(dm_in const dm_pty_opt_st *pstOpt, dm_in uint16 u16Cols, dm_in uint16 u16Rows,
                      dm_out void **ppvHandle, dm_out int *piPidOut)
{
  struct winsize stWs;
  int iMaster = -1;
  int iSlave = -1;
  int aiErrPipe[2] = {-1, -1};
  const char *pcShell = NULL;
  bool_t bAutoLogin = DM_FALSE;
  char **ppcArgv = NULL;
  dm__posix_env_st stEnv;
  dm__posix_pty_st *pstH = NULL;
  pid_t tPid = -1;
  int iChildErr = 0;
  ssize_t lGot = 0;
  int iRc = DM_FAILD;

  memset(&stWs, 0, sizeof(stWs));
  memset(&stEnv, 0, sizeof(stEnv));
  *ppvHandle = NULL;
  *piPidOut = 0;

  bAutoLogin = ((NULL == pstOpt->pcShell) || ('\0' == pstOpt->pcShell[0])) ? DM_TRUE : DM_FALSE;
  pcShell = dm__pty_pick_shell(pstOpt->pcShell);

  ppcArgv = dm__pty_build_argv(pcShell, bAutoLogin, pstOpt->ppcArgs);
  if (NULL == ppcArgv)
  {
    return DM_ALLOC;
  }
  iRc = dm__posix_build_env(pstOpt->ppcEnv, DM_TRUE, DM_MEM_TAG_PTY, &stEnv);
  if (DM_OK != iRc)
  {
    goto cleanup;
  }
  pstH = (dm__posix_pty_st *)dm_calloc_tag(1u, sizeof(dm__posix_pty_st), DM_MEM_TAG_PTY);
  if (NULL == pstH)
  {
    iRc = DM_ALLOC;
    goto cleanup;
  }
  if (DM_OK != dm__posix_pipe_cloexec(aiErrPipe))
  {
    iRc = DM_IO;
    goto cleanup;
  }

  stWs.ws_col = u16Cols;
  stWs.ws_row = u16Rows;
  if (0 != openpty(&iMaster, &iSlave, NULL, NULL, &stWs))
  {
    iRc = DM_IO;
    goto cleanup;
  }
  if ((DM_OK != dm__posix_set_cloexec(iMaster)) || (DM_OK != dm__posix_set_cloexec(iSlave)))
  {
    iRc = DM_IO;
    goto cleanup;
  }

  tPid = fork();
  if (tPid < 0)
  {
    iRc = DM_IO;
    goto cleanup;
  }
  if (0 == tPid)
  {
    (void)close(iMaster);
    (void)close(aiErrPipe[0]);
    dm__pty_child_exec(iSlave, aiErrPipe[1], pcShell, pstOpt->pcCwd, ppcArgv, stEnv.ppcEnv);
  }

  dm__posix_close_fd(&iSlave);
  dm__posix_close_fd(&aiErrPipe[1]);

  do
  {
    lGot = read(aiErrPipe[0], &iChildErr, sizeof(iChildErr));
  } while ((lGot < 0) && (EINTR == errno));
  dm__posix_close_fd(&aiErrPipe[0]);

  if (lGot == (ssize_t)sizeof(iChildErr))
  {
    dm__posix_wait_blocking(tPid, NULL, NULL);
    iRc = dm__posix_map_errno(iChildErr);
    goto cleanup;
  }

  if (DM_OK != dm__posix_set_nonblock(iMaster))
  {
    if (tPid > 1)
    {
      (void)kill(-tPid, SIGKILL);
      (void)kill(tPid, SIGKILL);
    }
    dm__posix_wait_blocking(tPid, NULL, NULL);
    iRc = DM_IO;
    goto cleanup;
  }

  pstH->tPid = tPid;
  pstH->iMasterFd = iMaster;
  pstH->bExited = DM_FALSE;
  iMaster = -1;
  *ppvHandle = pstH;
  *piPidOut = (int)tPid;
  pstH = NULL;
  iRc = DM_OK;

cleanup:
  dm__posix_close_fd(&iMaster);
  dm__posix_close_fd(&iSlave);
  dm__posix_close_fd(&aiErrPipe[0]);
  dm__posix_close_fd(&aiErrPipe[1]);
  dm__posix_free_env(&stEnv);
  if (NULL != ppcArgv)
  {
    dm_free_tag((void *)ppcArgv);
  }
  if (NULL != pstH)
  {
    dm_free_tag(pstH);
  }
  return iRc;
}

int dm__plat_pty_read(dm_io void *pvHandle, dm_out uint8 *pu8Buf, dm_in uint32 u32Cap,
                      dm_out uint32 *pu32ReadOut, dm_out bool_t *pbEofOut)
{
  dm__posix_pty_st *pstH = (dm__posix_pty_st *)pvHandle;
  int iRc = dm__posix_fd_read((NULL != pstH) ? pstH->iMasterFd : -1, pu8Buf, u32Cap, pu32ReadOut,
                              pbEofOut);

  /* Linux/macOS 在 slave 关闭时可能返回 EIO 表示 EOF */
  if ((DM_IO == iRc) && (EIO == errno))
  {
    return DM_OK;
  }
  return iRc;
}

int dm__plat_pty_write(dm_io void *pvHandle, dm_in const uint8 *pu8Data, dm_in uint32 u32Len,
                       dm_out uint32 *pu32WrittenOut)
{
  dm__posix_pty_st *pstH = (dm__posix_pty_st *)pvHandle;

  return dm__posix_fd_write((NULL != pstH) ? pstH->iMasterFd : -1, pu8Data, u32Len, pu32WrittenOut);
}

int dm__plat_pty_resize(dm_io void *pvHandle, dm_in uint16 u16Cols, dm_in uint16 u16Rows)
{
  dm__posix_pty_st *pstH = (dm__posix_pty_st *)pvHandle;
  struct winsize stWs;

  if ((NULL == pstH) || (pstH->iMasterFd < 0))
  {
    return DM_IO;
  }
  memset(&stWs, 0, sizeof(stWs));
  stWs.ws_col = u16Cols;
  stWs.ws_row = u16Rows;
  if (0 != ioctl(pstH->iMasterFd, TIOCSWINSZ, &stWs))
  {
    return DM_IO;
  }
  if ((DM_FALSE == pstH->bExited) && (pstH->tPid > 1))
  {
    (void)kill(-pstH->tPid, SIGWINCH);
  }
  return DM_OK;
}

int dm__plat_pty_try_wait(dm_io void *pvHandle, dm_out bool_t *pbExitedOut,
                          dm_out int *piExitCodeOut, dm_out int *piSigOut)
{
  dm__posix_pty_st *pstH = (dm__posix_pty_st *)pvHandle;
  int iStatus = 0;
  pid_t tRet = 0;

  *pbExitedOut = DM_FALSE;
  *piExitCodeOut = 0;
  *piSigOut = 0;
  if (NULL == pstH)
  {
    return DM_INVALID;
  }
  if (DM_TRUE == pstH->bExited)
  {
    *pbExitedOut = DM_TRUE;
    return DM_OK;
  }

  do
  {
    tRet = waitpid(pstH->tPid, &iStatus, WNOHANG);
  } while ((tRet < 0) && (EINTR == errno));

  if (tRet == pstH->tPid)
  {
    pstH->bExited = DM_TRUE;
    *pbExitedOut = DM_TRUE;
    dm__posix_parse_wait_status(iStatus, piExitCodeOut, piSigOut);
    return DM_OK;
  }
  if ((tRet < 0) && (ECHILD == errno))
  {
    pstH->bExited = DM_TRUE;
    *pbExitedOut = DM_TRUE;
    return DM_OK;
  }
  return DM_OK;
}

void dm__plat_pty_close(dm_io void *pvHandle)
{
  dm__posix_pty_st *pstH = (dm__posix_pty_st *)pvHandle;
  if (NULL == pstH)
  {
    return;
  }
  /* 仅当尚未 waitpid 回收且 PID > 1 时按会话组强杀；已回收的旧 PID 严禁再发 kill 防复用误杀 */
  if ((DM_FALSE == pstH->bExited) && (pstH->tPid > 1))
  {
    (void)kill(-pstH->tPid, SIGKILL);
    (void)kill(pstH->tPid, SIGKILL);
    dm__posix_close_fd(&pstH->iMasterFd);
    dm__posix_wait_blocking(pstH->tPid, NULL, NULL);
    pstH->bExited = DM_TRUE;
    dm__posix_wait_pgid_gone(pstH->tPid);
  }
  else
  {
    dm__posix_close_fd(&pstH->iMasterFd);
  }
  dm_free_tag(pstH);
  return;
}
