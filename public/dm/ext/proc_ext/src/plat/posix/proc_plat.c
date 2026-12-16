/**
 ******************************************************************************
 * @file    proc_plat.c
 * @brief   DM 高级子进程扩展 POSIX 平台实现（macOS / Linux：独立进程组、FD 隔离与整树强杀）。
 ******************************************************************************
 */

#define DM_LOG_MOD "proc_plat"
#include "posix_common.h"
#include <dm/proc_ext.h>
#include <dm.h>
#include <dm/log.h>
#include <dm/mem.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <libproc.h>
#include <sys/proc.h>
#endif

/* ============================ 常量与内部结构 ============================ */

#define DM__POSIX_NS_PER_MS 1000000ull
#define DM__POSIX_POLL_SLICE_MS 20u
#define DM__POSIX_MAX_KILL_DEPTH 8u
#define DM__POSIX_CHILD_PID_CAP 128

typedef struct dm__posix_proc
{
  pid_t tPid;        /* 子进程 PID（同时是进程组 ID） */
  int iInFd;         /* 父进程持有的 stdin 写端（-1 表示无） */
  int iOutFd;        /* 父进程持有的 stdout 读端（-1 表示已关） */
  bool_t bExited;    /* 是否已完成 waitpid 回收 */
  bool_t bPgidAlive; /* 进程组内是否仍有存活子孙（POSIX 保证组存活期 PGID 不被复用） */
} dm__posix_proc_st;

typedef struct dm__posix_drain_ctx
{
  char *pcOut;
  size_t uSaveCap;
  size_t uOutLen;
  bool_t bTruncated;
} dm__posix_drain_ctx_st;

/* ============================ 通用 POSIX 辅助 ============================ */

static uint64 dm__posix_now_ms(void)
{
  return dm_hrtime() / DM__POSIX_NS_PER_MS;
}

static char **dm__posix_build_argv(dm_in const char *pcExe, dm_in const char *const *ppcArgs)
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
  ppcArgv = (char **)dm_calloc_tag(uCount + 1u, sizeof(char *), DM_MEM_TAG_PROC_EXT);
  if (NULL == ppcArgv)
  {
    return NULL;
  }
  ppcArgv[0] = (char *)(uintptr_t)pcExe;
  if (NULL != ppcArgs)
  {
    for (uIdx = 0u; NULL != ppcArgs[uIdx]; uIdx++)
    {
      ppcArgv[uIdx + 1u] = (char *)(uintptr_t)ppcArgs[uIdx];
    }
  }
  ppcArgv[uCount] = NULL;
  return ppcArgv;
}

/* ============================ 进程探测与整树强杀 ============================ */

bool_t dm__plat_proc_is_alive(dm_in int iPid)
{
  if (iPid <= 0)
  {
    return DM_FALSE;
  }
#if defined(__APPLE__)
  {
    struct proc_bsdinfo stBsd;
    int iRet = 0;

    memset(&stBsd, 0, sizeof(stBsd));
    iRet = proc_pidinfo(iPid, PROC_PIDTBSDINFO, 0u, &stBsd, (int)sizeof(stBsd));
    if (iRet > 0)
    {
      return (SZOMB == stBsd.pbi_status) ? DM_FALSE : DM_TRUE;
    }
    if ((0 == kill((pid_t)iPid, 0)) || (EPERM == errno))
    {
      return DM_TRUE;
    }
    return DM_FALSE;
  }
#elif defined(__linux__)
  {
    char acPath[64];
    char acBuf[512];
    int iFd = -1;
    ssize_t lRead = 0;
    const char *pcRparen = NULL;

    (void)snprintf(acPath, sizeof(acPath), "/proc/%d/stat", iPid);
    iFd = open(acPath, O_RDONLY | O_CLOEXEC);
    if (iFd < 0)
    {
      if ((ENOENT == errno) || (ESRCH == errno))
      {
        return DM_FALSE;
      }
      return ((0 == kill((pid_t)iPid, 0)) || (EPERM == errno)) ? DM_TRUE : DM_FALSE;
    }
    lRead = read(iFd, acBuf, sizeof(acBuf) - 1u);
    (void)close(iFd);
    if (lRead <= 0)
    {
      return DM_FALSE;
    }
    acBuf[lRead] = '\0';
    pcRparen = strrchr(acBuf, ')');
    if ((NULL != pcRparen) && (' ' == pcRparen[1]))
    {
      char cState = pcRparen[2];
      if (('Z' == cState) || ('X' == cState))
      {
        return DM_FALSE;
      }
    }
    return DM_TRUE;
  }
#else
  return ((0 == kill((pid_t)iPid, 0)) || (EPERM == errno)) ? DM_TRUE : DM_FALSE;
#endif
}

#if defined(__linux__)
static uint64 dm__linux_boot_time_sec(void)
{
  FILE *pstFp = fopen("/proc/stat", "r");
  char acLine[256];
  uint64 u64Boot = 0u;

  if (NULL == pstFp)
  {
    return 0u;
  }
  while (NULL != fgets(acLine, (int)sizeof(acLine), pstFp))
  {
    if (0 == strncmp(acLine, "btime ", 6u))
    {
      u64Boot = (uint64)strtoull(acLine + 6, NULL, 10);
      break;
    }
  }
  (void)fclose(pstFp);
  return u64Boot;
}
#endif

int dm__plat_proc_start_ms(dm_in int iPid, dm_out uint64 *pu64StartMsOut)
{
#if defined(__APPLE__)
  struct proc_bsdinfo stBsd;
  int iRet = 0;
  uint64 u64Ms = 0u;

  memset(&stBsd, 0, sizeof(stBsd));
  iRet = proc_pidinfo(iPid, PROC_PIDTBSDINFO, 0u, &stBsd, (int)sizeof(stBsd));
  if (iRet <= 0)
  {
    if (EPERM == errno)
    {
      return DM_PERM;
    }
    return DM_NOT_FOUND;
  }
  if (SZOMB == stBsd.pbi_status)
  {
    return DM_NOT_FOUND;
  }
  u64Ms = ((uint64)stBsd.pbi_start_tvsec * 1000ull) + ((uint64)stBsd.pbi_start_tvusec / 1000ull);
  *pu64StartMsOut = (0u == u64Ms) ? 1u : u64Ms;
  return DM_OK;
#elif defined(__linux__)
  char acPath[64];
  char acBuf[1024];
  int iFd = -1;
  ssize_t lRead = 0;
  const char *pcCur = NULL;
  uint32 u32Field = 0u;
  uint64 u64Ticks = 0u;
  long lClkTck = sysconf(_SC_CLK_TCK);
  uint64 u64BootSec = 0u;
  uint64 u64Ms = 0u;

  (void)snprintf(acPath, sizeof(acPath), "/proc/%d/stat", iPid);
  iFd = open(acPath, O_RDONLY | O_CLOEXEC);
  if (iFd < 0)
  {
    return (EACCES == errno) ? DM_PERM : DM_NOT_FOUND;
  }
  lRead = read(iFd, acBuf, sizeof(acBuf) - 1u);
  (void)close(iFd);
  if (lRead <= 0)
  {
    return DM_NOT_FOUND;
  }
  acBuf[lRead] = '\0';
  pcCur = strrchr(acBuf, ')');
  if ((NULL == pcCur) || (' ' != pcCur[1]))
  {
    return DM_IO;
  }
  if (('Z' == pcCur[2]) || ('X' == pcCur[2]))
  {
    return DM_NOT_FOUND;
  }
  pcCur += 2;
  /* 字段 3 是状态字符，starttime 是第 22 字段，需跳过 19 个空白分隔字段 */
  for (u32Field = 3u; u32Field < 22u; u32Field++)
  {
    pcCur = strchr(pcCur, ' ');
    if (NULL == pcCur)
    {
      return DM_IO;
    }
    while (' ' == *pcCur)
    {
      pcCur++;
    }
  }
  u64Ticks = (uint64)strtoull(pcCur, NULL, 10);
  if (lClkTck <= 0)
  {
    lClkTck = 100;
  }
  u64BootSec = dm__linux_boot_time_sec();
  u64Ms = (u64BootSec * 1000ull) + ((u64Ticks * 1000ull) / (uint64)lClkTck);
  *pu64StartMsOut = (0u == u64Ms) ? 1u : u64Ms;
  return DM_OK;
#else
  (void)iPid;
  (void)pu64StartMsOut;
  return DM_UNSUPPORTED;
#endif
}

#if defined(__APPLE__)
static void dm__posix_kill_descendants(dm_in pid_t tPid, dm_in uint32 u32Depth)
{
  pid_t atChildren[DM__POSIX_CHILD_PID_CAP];
  int iBytes = 0;
  int iCount = 0;
  int iIdx = 0;

  if ((u32Depth >= DM__POSIX_MAX_KILL_DEPTH) || (tPid <= 0))
  {
    return;
  }
  iBytes = proc_listchildpids(tPid, atChildren, (int)sizeof(atChildren));
  if (iBytes <= 0)
  {
    return;
  }
  iCount = iBytes / (int)sizeof(pid_t);
  for (iIdx = 0; iIdx < iCount; iIdx++)
  {
    if ((atChildren[iIdx] > 1) && (atChildren[iIdx] != getpid()))
    {
      dm__posix_kill_descendants(atChildren[iIdx], u32Depth + 1u);
      (void)kill(atChildren[iIdx], SIGKILL);
    }
  }
  return;
}
#endif

int dm__plat_proc_kill_tree(dm_in int iPid)
{
  pid_t tPid = (pid_t)iPid;
  pid_t tPgid = -1;
  pid_t tSelfPgid = getpgrp();
  int iGroupRc = -1;
  int iSelfRc = -1;

  if ((tPid <= 1) || (tPid == getpid()))
  {
    return DM_INVALID;
  }
#if defined(__APPLE__)
  dm__posix_kill_descendants(tPid, 0u);
#endif
  tPgid = getpgid(tPid);
  if ((tPgid > 1) && (tPgid != tSelfPgid))
  {
    iGroupRc = kill(-tPgid, SIGKILL);
  }
  iSelfRc = kill(tPid, SIGKILL);
  if ((0 != iGroupRc) && (0 != iSelfRc))
  {
    if (ESRCH == errno)
    {
      return DM_NOT_FOUND;
    }
    return DM_PERM;
  }
  return DM_OK;
}

/* ============================ fork / exec 核心 ============================ */

typedef struct dm__posix_spawn_fds
{
  int iInRead;
  int iOutWrite;
  int iErrWrite;
  bool_t bMergeStderr;
} dm__posix_spawn_fds_st;

static void dm__posix_bind_std_fd(dm_in int iSrcFd, dm_in int iTargetFd, dm_in int iNullFlags)
{
  if (iSrcFd >= 0)
  {
    (void)dup2(iSrcFd, iTargetFd);
    dm__posix_clear_cloexec(iTargetFd);
    return;
  }
  {
    int iDevNull = open("/dev/null", iNullFlags);
    if (iDevNull >= 0)
    {
      if (iDevNull != iTargetFd)
      {
        (void)dup2(iDevNull, iTargetFd);
        (void)close(iDevNull);
      }
      dm__posix_clear_cloexec(iTargetFd);
    }
  }
  return;
}

static void dm__posix_child_exec(dm_in const dm_proc_opt_st *pstOpt, dm_in char *const *ppcArgv,
                                 dm_in char *const *ppcEnv,
                                 dm_in const dm__posix_spawn_fds_st *pstFds)
{
  dm__posix_spawn_fds_st stLocal = *pstFds;
  int iErr = 0;

  if (setsid() < 0)
  {
    (void)setpgid(0, 0);
  }

  /* 重定向 0/1/2 前先把所有 <= 2 的源描述符迁至 >= 3，避免互相覆盖及 dup2(x,x) 残留 CLOEXEC */
  dm__posix_lift_fd(&stLocal.iInRead);
  dm__posix_lift_fd(&stLocal.iOutWrite);
  dm__posix_lift_fd(&stLocal.iErrWrite);

  dm__posix_bind_std_fd(stLocal.iInRead, STDIN_FILENO, O_RDWR);
  dm__posix_bind_std_fd(stLocal.iOutWrite, STDOUT_FILENO, O_WRONLY);
  dm__posix_bind_std_fd((DM_TRUE == stLocal.bMergeStderr) ? stLocal.iOutWrite : -1, STDERR_FILENO,
                        O_WRONLY);

  dm__posix_close_extra_fds(stLocal.iErrWrite);

  if ((NULL != pstOpt->pcCwd) && ('\0' != pstOpt->pcCwd[0]))
  {
    if (0 != chdir(pstOpt->pcCwd))
    {
      iErr = errno;
      if (write(stLocal.iErrWrite, &iErr, sizeof(iErr)) < 0)
      {
        _exit(127);
      }
      _exit(127);
    }
  }

  (void)execve(pstOpt->pcExe, ppcArgv, ppcEnv);
  iErr = errno;
  if (write(stLocal.iErrWrite, &iErr, sizeof(iErr)) < 0)
  {
    _exit(127);
  }
  _exit(127);
}

static int dm__posix_fork_common(dm_in const dm_proc_opt_st *pstOpt, dm_in bool_t bWithStdin,
                                 dm_out pid_t *ptPidOut, dm_out int *piInWriteOut,
                                 dm_out int *piOutReadOut)
{
  int aiInPipe[2] = {-1, -1};
  int aiOutPipe[2] = {-1, -1};
  int aiErrPipe[2] = {-1, -1};
  dm__posix_env_st stEnv;
  char **ppcArgv = NULL;
  pid_t tPid = -1;
  int iRc = DM_FAILD;

  memset(&stEnv, 0, sizeof(stEnv));
  *ptPidOut = -1;
  if (NULL != piInWriteOut)
  {
    *piInWriteOut = -1;
  }
  *piOutReadOut = -1;

  ppcArgv = dm__posix_build_argv(pstOpt->pcExe, pstOpt->ppcArgs);
  if (NULL == ppcArgv)
  {
    return DM_ALLOC;
  }
  iRc = dm__posix_build_env(pstOpt->ppcEnv, DM_FALSE, DM_MEM_TAG_PROC_EXT, &stEnv);
  if (DM_OK != iRc)
  {
    goto cleanup;
  }
  if ((DM_TRUE == bWithStdin) && (DM_OK != dm__posix_pipe_cloexec(aiInPipe)))
  {
    iRc = DM_IO;
    goto cleanup;
  }
  if ((DM_OK != dm__posix_pipe_cloexec(aiOutPipe)) || (DM_OK != dm__posix_pipe_cloexec(aiErrPipe)))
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
    dm__posix_spawn_fds_st stFds;
    stFds.iInRead = aiInPipe[0];
    stFds.iOutWrite = aiOutPipe[1];
    stFds.iErrWrite = aiErrPipe[1];
    stFds.bMergeStderr = pstOpt->bMergeStderr;
    dm__posix_child_exec(pstOpt, ppcArgv, stEnv.ppcEnv, &stFds);
  }

  dm__posix_close_fd(&aiInPipe[0]);
  dm__posix_close_fd(&aiOutPipe[1]);
  dm__posix_close_fd(&aiErrPipe[1]);

  iRc = dm__posix_read_errpipe(aiErrPipe[0]);
  dm__posix_close_fd(&aiErrPipe[0]);
  if (DM_OK != iRc)
  {
    dm__posix_wait_blocking(tPid, NULL, NULL);
    goto cleanup;
  }

  if ((DM_OK != dm__posix_set_nonblock(aiOutPipe[0])) ||
      ((DM_TRUE == bWithStdin) && (DM_OK != dm__posix_set_nonblock(aiInPipe[1]))))
  {
    (void)dm__plat_proc_kill_tree((int)tPid);
    dm__posix_wait_blocking(tPid, NULL, NULL);
    iRc = DM_IO;
    goto cleanup;
  }

  *ptPidOut = tPid;
  *piOutReadOut = aiOutPipe[0];
  aiOutPipe[0] = -1;
  if (NULL != piInWriteOut)
  {
    *piInWriteOut = aiInPipe[1];
    aiInPipe[1] = -1;
  }
  iRc = DM_OK;

cleanup:
  dm__posix_close_fd(&aiInPipe[0]);
  dm__posix_close_fd(&aiInPipe[1]);
  dm__posix_close_fd(&aiOutPipe[0]);
  dm__posix_close_fd(&aiOutPipe[1]);
  dm__posix_close_fd(&aiErrPipe[0]);
  dm__posix_close_fd(&aiErrPipe[1]);
  dm__posix_free_env(&stEnv);
  if (NULL != ppcArgv)
  {
    dm_free_tag((void *)ppcArgv);
  }
  return iRc;
}

/* ============================ 短命令隔离执行 ============================ */

static bool_t dm__posix_drain_fd(dm_in int iFd, dm_io dm__posix_drain_ctx_st *pstCtx,
                                 dm_out bool_t *pbGotBytes)
{
  uint8 au8Chunk[DM_PROC_READ_CHUNK_BYTES];

  *pbGotBytes = DM_FALSE;
  for (;;)
  {
    ssize_t lN = read(iFd, au8Chunk, sizeof(au8Chunk));
    if (lN > 0)
    {
      size_t uRead = (size_t)lN;
      *pbGotBytes = DM_TRUE;
      if ((NULL != pstCtx->pcOut) && (pstCtx->uOutLen < pstCtx->uSaveCap))
      {
        size_t uAvail = pstCtx->uSaveCap - pstCtx->uOutLen;
        size_t uCopy = (uRead < uAvail) ? uRead : uAvail;
        memcpy(pstCtx->pcOut + pstCtx->uOutLen, au8Chunk, uCopy);
        pstCtx->uOutLen += uCopy;
        if (uRead > uCopy)
        {
          pstCtx->bTruncated = DM_TRUE;
        }
      }
      else
      {
        pstCtx->bTruncated = DM_TRUE;
      }
      continue;
    }
    if (0 == lN)
    {
      return DM_TRUE; /* EOF */
    }
    if (EINTR == errno)
    {
      continue;
    }
    if ((EAGAIN == errno) || (EWOULDBLOCK == errno))
    {
      return DM_FALSE;
    }
    return DM_TRUE;
  }
}

static int dm__posix_calc_poll_ms(dm_in uint64 u64Now, dm_in uint64 u64StartMs,
                                  dm_in uint64 u64LastOutMs, dm_in uint32 u32TimeoutMs,
                                  dm_in uint32 u32SilenceMs)
{
  uint64 u64Rem = DM__POSIX_POLL_SLICE_MS;
  uint64 u64Elapsed = u64Now - u64StartMs;

  if (u64Elapsed >= (uint64)u32TimeoutMs)
  {
    return 0;
  }
  if (((uint64)u32TimeoutMs - u64Elapsed) < u64Rem)
  {
    u64Rem = (uint64)u32TimeoutMs - u64Elapsed;
  }
  if (u32SilenceMs > 0u)
  {
    uint64 u64Idle = u64Now - u64LastOutMs;
    if (u64Idle >= (uint64)u32SilenceMs)
    {
      return 0;
    }
    if (((uint64)u32SilenceMs - u64Idle) < u64Rem)
    {
      u64Rem = (uint64)u32SilenceMs - u64Idle;
    }
  }
  return (u64Rem == 0u) ? 1 : (int)u64Rem;
}

static void dm__posix_kill_and_reap(dm_in pid_t tPid, dm_out int *piExitCode)
{
  (void)dm__plat_proc_kill_tree((int)tPid);
  dm__posix_wait_blocking(tPid, piExitCode, NULL);
  dm__posix_wait_pgid_gone(tPid);
  return;
}

int dm__plat_proc_run_isolated(dm_in const dm_proc_opt_st *pstOpt, dm_out char *pcOut,
                               dm_in size_t uCap, dm_out size_t *puOutLen,
                               dm_out dm_proc_res_st *pstRes)
{
  pid_t tPid = -1;
  int iOutFd = -1;
  int iRc = DM_FAILD;
  int iRetRc = DM_OK;
  uint64 u64StartMs = 0u;
  uint64 u64LastOutMs = 0u;
  dm__posix_drain_ctx_st stDrain;

  memset(&stDrain, 0, sizeof(stDrain));
  stDrain.pcOut = pcOut;
  stDrain.uSaveCap =
      (uCap < (size_t)pstOpt->u32MaxOutBytes) ? uCap : (size_t)pstOpt->u32MaxOutBytes;

  iRc = dm__posix_fork_common(pstOpt, DM_FALSE, &tPid, NULL, &iOutFd);
  if (DM_OK != iRc)
  {
    return iRc;
  }

  u64StartMs = dm__posix_now_ms();
  u64LastOutMs = u64StartMs;

  for (;;)
  {
    struct pollfd stPfd;
    uint64 u64Now = dm__posix_now_ms();
    int iPollMs = dm__posix_calc_poll_ms(u64Now, u64StartMs, u64LastOutMs, pstOpt->u32TimeoutMs,
                                         pstOpt->u32SilenceMs);
    bool_t bGot = DM_FALSE;
    bool_t bEof = DM_FALSE;

    if (DM_TRUE == dm_proc_cancel_is_set(pstOpt->pstCancel))
    {
      dm__posix_kill_and_reap(tPid, &pstRes->iExitCode);
      pstRes->bCancelled = DM_TRUE;
      iRetRc = DM_CANCELLED;
      break;
    }

    stPfd.fd = iOutFd;
    stPfd.events = POLLIN | POLLHUP;
    stPfd.revents = 0;
    if (iPollMs > 0)
    {
      int iPr = poll(&stPfd, 1u, iPollMs);
      if ((iPr < 0) && (EINTR == errno))
      {
        continue;
      }
    }

    bEof = dm__posix_drain_fd(iOutFd, &stDrain, &bGot);
    if (DM_TRUE == bGot)
    {
      u64LastOutMs = dm__posix_now_ms();
    }

    if (DM_TRUE == dm_proc_cancel_is_set(pstOpt->pstCancel))
    {
      dm__posix_kill_and_reap(tPid, &pstRes->iExitCode);
      pstRes->bCancelled = DM_TRUE;
      iRetRc = DM_CANCELLED;
      break;
    }

    {
      siginfo_t stSi;
      memset(&stSi, 0, sizeof(stSi));
      if ((0 == waitid(P_PID, (id_t)tPid, &stSi, WEXITED | WNOHANG | WNOWAIT)) &&
          (stSi.si_pid == tPid))
      {
        /* 此时用 WNOWAIT 锁住根进程 PID 未回收，确保清场孙进程时绝不会发生 PID 复用误杀 */
        if (DM_FALSE == bEof)
        {
          bEof = dm__posix_drain_fd(iOutFd, &stDrain, &bGot);
        }
        if ((DM_FALSE == bEof) && (tPid > 1))
        {
          (void)kill(-tPid, SIGKILL);
          pstRes->bGrandchildReaped = DM_TRUE;
        }
        dm__posix_wait_blocking(tPid, &pstRes->iExitCode, NULL);
        if (DM_TRUE == pstRes->bGrandchildReaped)
        {
          dm__posix_wait_pgid_gone(tPid);
        }
        break;
      }
    }

    u64Now = dm__posix_now_ms();
    if ((pstOpt->u32SilenceMs > 0u) && ((u64Now - u64LastOutMs) >= (uint64)pstOpt->u32SilenceMs))
    {
      dm__posix_kill_and_reap(tPid, &pstRes->iExitCode);
      pstRes->bSilenceKilled = DM_TRUE;
      break;
    }
    if ((u64Now - u64StartMs) >= (uint64)pstOpt->u32TimeoutMs)
    {
      dm__posix_kill_and_reap(tPid, &pstRes->iExitCode);
      pstRes->bTimedOut = DM_TRUE;
      break;
    }
  }

  dm__posix_close_fd(&iOutFd);
  pstRes->bTruncated = stDrain.bTruncated;
  if (NULL != puOutLen)
  {
    *puOutLen = stDrain.uOutLen;
  }
  if ((NULL != pcOut) && (stDrain.uOutLen < uCap))
  {
    pcOut[stDrain.uOutLen] = '\0';
  }
  return iRetRc;
}

/* ============================ 异步进程平台接口 ============================ */

int dm__plat_proc_spawn(dm_in const dm_proc_opt_st *pstOpt, dm_out void **ppvHandle,
                        dm_out int *piPidOut)
{
  dm__posix_proc_st *pstH = NULL;
  pid_t tPid = -1;
  int iInFd = -1;
  int iOutFd = -1;
  int iRc = DM_FAILD;

  pstH = (dm__posix_proc_st *)dm_calloc_tag(1u, sizeof(dm__posix_proc_st), DM_MEM_TAG_PROC_EXT);
  if (NULL == pstH)
  {
    return DM_ALLOC;
  }

  iRc = dm__posix_fork_common(pstOpt, DM_TRUE, &tPid, &iInFd, &iOutFd);
  if (DM_OK != iRc)
  {
    dm_free_tag(pstH);
    return iRc;
  }

  pstH->tPid = tPid;
  pstH->iInFd = iInFd;
  pstH->iOutFd = iOutFd;
  pstH->bExited = DM_FALSE;
  pstH->bPgidAlive = (tPid > 1) ? DM_TRUE : DM_FALSE;

  *ppvHandle = pstH;
  *piPidOut = (int)tPid;
  return DM_OK;
}

int dm__plat_proc_read(dm_io void *pvHandle, dm_out uint8 *pu8Buf, dm_in uint32 u32Cap,
                       dm_out uint32 *pu32ReadOut, dm_out bool_t *pbEofOut)
{
  dm__posix_proc_st *pstH = (dm__posix_proc_st *)pvHandle;

  return dm__posix_fd_read((NULL != pstH) ? pstH->iOutFd : -1, pu8Buf, u32Cap, pu32ReadOut,
                           pbEofOut);
}

int dm__plat_proc_write(dm_io void *pvHandle, dm_in const uint8 *pu8Data, dm_in uint32 u32Len,
                        dm_out uint32 *pu32WrittenOut)
{
  dm__posix_proc_st *pstH = (dm__posix_proc_st *)pvHandle;

  return dm__posix_fd_write((NULL != pstH) ? pstH->iInFd : -1, pu8Data, u32Len, pu32WrittenOut);
}

int dm__plat_proc_try_wait(dm_io void *pvHandle, dm_out bool_t *pbExitedOut,
                           dm_out int *piExitCodeOut, dm_out int *piSigOut)
{
  dm__posix_proc_st *pstH = (dm__posix_proc_st *)pvHandle;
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
    if ((pstH->tPid <= 1) || (0 != kill(-pstH->tPid, 0)))
    {
      pstH->bPgidAlive = DM_FALSE;
    }
    *pbExitedOut = DM_TRUE;
    dm__posix_parse_wait_status(iStatus, piExitCodeOut, piSigOut);
    return DM_OK;
  }
  if ((tRet < 0) && (ECHILD == errno))
  {
    pstH->bExited = DM_TRUE;
    if ((pstH->tPid <= 1) || (0 != kill(-pstH->tPid, 0)))
    {
      pstH->bPgidAlive = DM_FALSE;
    }
    *pbExitedOut = DM_TRUE;
    return DM_OK;
  }
  return DM_OK;
}

int dm__plat_proc_term(dm_io void *pvHandle)
{
  dm__posix_proc_st *pstH = (dm__posix_proc_st *)pvHandle;

  if ((NULL == pstH) || (pstH->tPid <= 1))
  {
    return DM_INVALID;
  }
  if (DM_TRUE == pstH->bExited)
  {
    return DM_OK;
  }
  (void)kill(-pstH->tPid, SIGTERM);
  (void)kill(pstH->tPid, SIGTERM);
  return DM_OK;
}

int dm__plat_proc_kill(dm_io void *pvHandle)
{
  dm__posix_proc_st *pstH = (dm__posix_proc_st *)pvHandle;

  if ((NULL == pstH) || (pstH->tPid <= 1))
  {
    return DM_INVALID;
  }
  if (DM_FALSE == pstH->bExited)
  {
    (void)dm__plat_proc_kill_tree((int)pstH->tPid);
    return DM_OK;
  }
  if (DM_TRUE == pstH->bPgidAlive)
  {
    (void)kill(-pstH->tPid, SIGKILL);
    dm__posix_wait_pgid_gone(pstH->tPid);
    pstH->bPgidAlive = DM_FALSE;
  }
  return DM_OK;
}

void dm__plat_proc_close(dm_io void *pvHandle)
{
  dm__posix_proc_st *pstH = (dm__posix_proc_st *)pvHandle;

  if (NULL == pstH)
  {
    return;
  }
  /* 仅当首领尚未回收或进程组仍有存活子孙时清场；组空后置 bPgidAlive=DM_FALSE 严禁再发 kill */
  if ((DM_FALSE == pstH->bExited) && (pstH->tPid > 1))
  {
    (void)dm__plat_proc_kill_tree((int)pstH->tPid);
    dm__posix_wait_blocking(pstH->tPid, NULL, NULL);
    pstH->bExited = DM_TRUE;
    dm__posix_wait_pgid_gone(pstH->tPid);
    pstH->bPgidAlive = DM_FALSE;
  }
  else if ((DM_TRUE == pstH->bPgidAlive) && (pstH->tPid > 1))
  {
    (void)kill(-pstH->tPid, SIGKILL);
    dm__posix_wait_pgid_gone(pstH->tPid);
    pstH->bPgidAlive = DM_FALSE;
  }
  dm__posix_close_fd(&pstH->iInFd);
  dm__posix_close_fd(&pstH->iOutFd);
  dm_free_tag(pstH);
  return;
}
