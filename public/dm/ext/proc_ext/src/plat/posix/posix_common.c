/**
 ******************************************************************************
 * @file    posix_common.c
 * @brief   proc_ext POSIX 平台层共用辅助实现（FD/管道/环境白名单/非阻塞 IO/waitpid）。
 ******************************************************************************
 */

#define DM_LOG_MOD "proc_posix"
#include "posix_common.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <crt_externs.h>
#elif defined(__linux__)
extern char **environ;
#endif

#define DM__POSIX_MAX_CLOSE_FD 4096
#define DM__POSIX_KILL_WAIT_LOOPS 50u
#define DM__POSIX_KILL_WAIT_US 2000u
#define DM__POSIX_DEFAULT_TERM "TERM=xterm-256color"

void dm__posix_close_fd(dm_io int *piFd)
{
  if ((NULL != piFd) && (*piFd >= 0))
  {
    (void)close(*piFd);
    *piFd = -1;
  }
  return;
}

int dm__posix_set_cloexec(dm_in int iFd)
{
  int iFlags = fcntl(iFd, F_GETFD, 0);

  if (iFlags < 0)
  {
    return DM_IO;
  }
  if (fcntl(iFd, F_SETFD, (int)((unsigned int)iFlags | (unsigned int)FD_CLOEXEC)) < 0)
  {
    return DM_IO;
  }
  return DM_OK;
}

int dm__posix_set_nonblock(dm_in int iFd)
{
  int iFlags = fcntl(iFd, F_GETFL, 0);

  if (iFlags < 0)
  {
    return DM_IO;
  }
  if (fcntl(iFd, F_SETFL, (int)((unsigned int)iFlags | (unsigned int)O_NONBLOCK)) < 0)
  {
    return DM_IO;
  }
  return DM_OK;
}

int dm__posix_pipe_cloexec(dm_out int aiFds[2])
{
  aiFds[0] = -1;
  aiFds[1] = -1;
#if defined(__linux__)
  if (0 != pipe2(aiFds, O_CLOEXEC))
  {
    return DM_IO;
  }
  return DM_OK;
#else
  if (0 != pipe(aiFds))
  {
    return DM_IO;
  }
  if ((DM_OK != dm__posix_set_cloexec(aiFds[0])) || (DM_OK != dm__posix_set_cloexec(aiFds[1])))
  {
    dm__posix_close_fd(&aiFds[0]);
    dm__posix_close_fd(&aiFds[1]);
    return DM_IO;
  }
  return DM_OK;
#endif
}

int dm__posix_map_errno(dm_in int iSysErr)
{
  if ((ENOENT == iSysErr) || (ENOTDIR == iSysErr))
  {
    return DM_NOT_FOUND;
  }
  if ((EACCES == iSysErr) || (EPERM == iSysErr))
  {
    return DM_PERM;
  }
  if (ENOMEM == iSysErr)
  {
    return DM_ALLOC;
  }
  return DM_IO;
}

void dm__posix_close_extra_fds(dm_in int iKeepFd)
{
  struct rlimit stLim;
  int iMaxFd = DM__POSIX_MAX_CLOSE_FD;
  int iFd = 3;

  memset(&stLim, 0, sizeof(stLim));
  if (0 == getrlimit(RLIMIT_NOFILE, &stLim))
  {
    if ((stLim.rlim_cur != RLIM_INFINITY) && (stLim.rlim_cur < (rlim_t)iMaxFd) &&
        (stLim.rlim_cur > 3u))
    {
      iMaxFd = (int)stLim.rlim_cur;
    }
  }
  for (iFd = 3; iFd < iMaxFd; iFd++)
  {
    if (iFd != iKeepFd)
    {
      (void)close(iFd);
    }
  }
  return;
}

void dm__posix_lift_fd(dm_io int *piFd)
{
  int iDup = -1;

  if ((NULL == piFd) || (*piFd < 0) || (*piFd > STDERR_FILENO))
  {
    return;
  }
  iDup = fcntl(*piFd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
  if (iDup >= 0)
  {
    (void)close(*piFd);
    *piFd = iDup;
  }
  return;
}

void dm__posix_clear_cloexec(dm_in int iFd)
{
  int iFlags = fcntl(iFd, F_GETFD, 0);

  if (iFlags >= 0)
  {
    (void)fcntl(iFd, F_SETFD, (int)((unsigned int)iFlags & (~(unsigned int)FD_CLOEXEC)));
  }
  return;
}

static char **dm__posix_host_environ(void)
{
#if defined(__APPLE__)
  char ***pppcEnv = _NSGetEnviron();
  return (NULL != pppcEnv) ? *pppcEnv : NULL;
#else
  return environ;
#endif
}

static bool_t dm__posix_env_key_safe(dm_in const char *pcEntry)
{
  static const char *const s_apcAllow[] = {
      "PATH=",   "HOME=",     "USER=",   "LOGNAME=", "SHELL=", "LANG=",
      "LC_ALL=", "LC_CTYPE=", "TMPDIR=", "TERM=",    "TZ=",    "SSH_AUTH_SOCK=",
  };
  size_t uIdx = 0u;

  for (uIdx = 0u; uIdx < ARRAY_SIZE(s_apcAllow); uIdx++)
  {
    size_t uKeyLen = strlen(s_apcAllow[uIdx]);
    if (0 == strncmp(pcEntry, s_apcAllow[uIdx], uKeyLen))
    {
      return DM_TRUE;
    }
  }
  return DM_FALSE;
}

void dm__posix_free_env(dm_io dm__posix_env_st *pstEnv)
{
  if (NULL == pstEnv)
  {
    return;
  }
  if (NULL != pstEnv->pcBlob)
  {
    if (DM_TRUE == pstEnv->bSens)
    {
      dm_mem_zeroize(pstEnv->pcBlob, pstEnv->uBlobLen);
    }
    dm_free_tag(pstEnv->pcBlob);
    pstEnv->pcBlob = NULL;
  }
  if (NULL != pstEnv->ppcEnv)
  {
    dm_free_tag((void *)pstEnv->ppcEnv);
    pstEnv->ppcEnv = NULL;
  }
  pstEnv->uBlobLen = 0u;
  return;
}

int dm__posix_build_env(dm_in const char *const *ppcInEnv, dm_in bool_t bEnsureTerm,
                        dm_in int iMemTag, dm_out dm__posix_env_st *pstOut)
{
  const char *const *ppcSrc = ppcInEnv;
  bool_t bFilter = DM_FALSE;
  bool_t bHasTerm = DM_FALSE;
  size_t uCount = 0u;
  size_t uBytes = 0u;
  size_t uIdx = 0u;
  size_t uPos = 0u;
  size_t uOutIdx = 0u;

  memset(pstOut, 0, sizeof(*pstOut));
  if (NULL == ppcSrc)
  {
    ppcSrc = (const char *const *)dm__posix_host_environ();
    bFilter = DM_TRUE;
  }
  else
  {
    pstOut->bSens = DM_TRUE;
  }

  if (NULL != ppcSrc)
  {
    for (uIdx = 0u; NULL != ppcSrc[uIdx]; uIdx++)
    {
      if ((DM_TRUE == bFilter) && (DM_FALSE == dm__posix_env_key_safe(ppcSrc[uIdx])))
      {
        continue;
      }
      if (0 == strncmp(ppcSrc[uIdx], "TERM=", 5u))
      {
        bHasTerm = DM_TRUE;
      }
      uCount++;
      uBytes += strlen(ppcSrc[uIdx]) + 1u;
    }
  }
  if ((DM_TRUE == bEnsureTerm) && (DM_FALSE == bHasTerm))
  {
    uCount++;
    uBytes += sizeof(DM__POSIX_DEFAULT_TERM);
  }

  pstOut->ppcEnv = (char **)dm_calloc_tag(uCount + 1u, sizeof(char *), iMemTag);
  if (NULL == pstOut->ppcEnv)
  {
    return DM_ALLOC;
  }
  if (uBytes > 0u)
  {
    pstOut->pcBlob = (char *)dm_malloc_tag(uBytes, iMemTag);
    if (NULL == pstOut->pcBlob)
    {
      dm__posix_free_env(pstOut);
      return DM_ALLOC;
    }
    pstOut->uBlobLen = uBytes;
  }

  if ((NULL != ppcSrc) && (NULL != pstOut->pcBlob))
  {
    for (uIdx = 0u; NULL != ppcSrc[uIdx]; uIdx++)
    {
      size_t uLen = 0u;
      if ((DM_TRUE == bFilter) && (DM_FALSE == dm__posix_env_key_safe(ppcSrc[uIdx])))
      {
        continue;
      }
      uLen = strlen(ppcSrc[uIdx]) + 1u;
      memcpy(pstOut->pcBlob + uPos, ppcSrc[uIdx], uLen);
      pstOut->ppcEnv[uOutIdx] = pstOut->pcBlob + uPos;
      uPos += uLen;
      uOutIdx++;
    }
  }
  if ((DM_TRUE == bEnsureTerm) && (DM_FALSE == bHasTerm) && (NULL != pstOut->pcBlob))
  {
    memcpy(pstOut->pcBlob + uPos, DM__POSIX_DEFAULT_TERM, sizeof(DM__POSIX_DEFAULT_TERM));
    pstOut->ppcEnv[uOutIdx] = pstOut->pcBlob + uPos;
    uOutIdx++;
  }
  pstOut->ppcEnv[uOutIdx] = NULL;
  return DM_OK;
}

int dm__posix_read_errpipe(dm_in int iErrReadFd)
{
  int iChildErr = 0;
  ssize_t lGot = 0;

  do
  {
    lGot = read(iErrReadFd, &iChildErr, sizeof(iChildErr));
  } while ((lGot < 0) && (EINTR == errno));

  if (lGot == (ssize_t)sizeof(iChildErr))
  {
    return dm__posix_map_errno(iChildErr);
  }
  return DM_OK;
}

void dm__posix_parse_wait_status(dm_in int iStatus, dm_out int *piExitCode, dm_out int *piSig)
{
  if (WIFEXITED(iStatus))
  {
    if (NULL != piExitCode)
    {
      *piExitCode = WEXITSTATUS(iStatus);
    }
    if (NULL != piSig)
    {
      *piSig = 0;
    }
    return;
  }
  if (WIFSIGNALED(iStatus))
  {
    int iTermSig = WTERMSIG(iStatus);
    if (NULL != piExitCode)
    {
      *piExitCode = 128 + iTermSig;
    }
    if (NULL != piSig)
    {
      *piSig = iTermSig;
    }
    return;
  }
  if (NULL != piExitCode)
  {
    *piExitCode = -1;
  }
  if (NULL != piSig)
  {
    *piSig = 0;
  }
  return;
}

void dm__posix_wait_blocking(dm_in pid_t tPid, dm_out int *piExitCode, dm_out int *piSig)
{
  int iStatus = 0;
  pid_t tRet = 0;

  do
  {
    tRet = waitpid(tPid, &iStatus, 0);
  } while ((tRet < 0) && (EINTR == errno));

  if ((tRet == tPid) && ((NULL != piExitCode) || (NULL != piSig)))
  {
    dm__posix_parse_wait_status(iStatus, piExitCode, piSig);
  }
  return;
}

void dm__posix_wait_pgid_gone(dm_in pid_t tPid)
{
  uint32 u32Idx = 0u;

  if (tPid <= 1)
  {
    return;
  }
  for (u32Idx = 0u; u32Idx < DM__POSIX_KILL_WAIT_LOOPS; u32Idx++)
  {
    if ((kill(-tPid, 0) < 0) && (ESRCH == errno))
    {
      break;
    }
    (void)usleep(DM__POSIX_KILL_WAIT_US);
  }
  return;
}

int dm__posix_fd_read(dm_in int iFd, dm_out uint8 *pu8Buf, dm_in uint32 u32Cap,
                      dm_out uint32 *pu32ReadOut, dm_out bool_t *pbEofOut)
{
  ssize_t lN = 0;

  *pu32ReadOut = 0u;
  *pbEofOut = DM_FALSE;
  if (iFd < 0)
  {
    *pbEofOut = DM_TRUE;
    return DM_OK;
  }

  do
  {
    lN = read(iFd, pu8Buf, (size_t)u32Cap);
  } while ((lN < 0) && (EINTR == errno));

  if (lN > 0)
  {
    *pu32ReadOut = (uint32)lN;
    return DM_OK;
  }
  if (0 == lN)
  {
    *pbEofOut = DM_TRUE;
    return DM_OK;
  }
  if ((EAGAIN == errno) || (EWOULDBLOCK == errno))
  {
    return DM_OK;
  }
  *pbEofOut = DM_TRUE;
  return DM_IO;
}

int dm__posix_fd_write(dm_in int iFd, dm_in const uint8 *pu8Data, dm_in uint32 u32Len,
                       dm_out uint32 *pu32WrittenOut)
{
  ssize_t lN = 0;

  *pu32WrittenOut = 0u;
  if (iFd < 0)
  {
    return DM_IO;
  }

  do
  {
    lN = write(iFd, pu8Data, (size_t)u32Len);
  } while ((lN < 0) && (EINTR == errno));

  if (lN >= 0)
  {
    *pu32WrittenOut = (uint32)lN;
    return DM_OK;
  }
  if ((EAGAIN == errno) || (EWOULDBLOCK == errno))
  {
    return DM_OK;
  }
  return DM_IO;
}

void dm__plat_cancel_set(dm_io dm_proc_cancel_st *pstCancel)
{
  __atomic_store_n(&pstCancel->u32Flag, 1u, __ATOMIC_RELEASE);
  return;
}

void dm__plat_cancel_reset(dm_io dm_proc_cancel_st *pstCancel)
{
  __atomic_store_n(&pstCancel->u32Flag, 0u, __ATOMIC_RELEASE);
  return;
}

bool_t dm__plat_cancel_is_set(dm_in const dm_proc_cancel_st *pstCancel)
{
  return (0u != __atomic_load_n(&pstCancel->u32Flag, __ATOMIC_ACQUIRE)) ? DM_TRUE : DM_FALSE;
}
