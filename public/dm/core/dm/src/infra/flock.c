/**
 ******************************************************************************
 * @file    flock.c
 * @author  MDZ
 * @version 0.1.0
 * @brief   dm 跨平台进程文件锁实现（POSIX flock + O_CLOEXEC / Windows LockFileEx）。
 ******************************************************************************
 */

#include <dm/flock.h>
#include <dm.h>
#include <dm/mem.h>

#include <errno.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#define DM__FLOCK_BACKOFF_INIT_MS 5u
#define DM__FLOCK_BACKOFF_MAX_MS 20u
#define DM__FLOCK_NS_PER_MS 1000000ull
#define DM__FLOCK_FILE_MODE 0600

struct dm_flock_s
{
#if defined(_WIN32)
  HANDLE hFile;
#else
  int iFd;
#endif
  dm_flock_mode_et eMode;
  bool_t bLocked;
};

static bool_t dm__flock_mode_valid(dm_in dm_flock_mode_et eMode)
{
  if ((DM_FLOCK_SHARED == eMode) || (DM_FLOCK_EXCLUSIVE == eMode))
  {
    return DM_TRUE;
  }
  return DM_FALSE;
}

#if defined(_WIN32)

static int dm__flock_map_win_err(dm_in DWORD dwErr)
{
  if ((ERROR_FILE_NOT_FOUND == dwErr) || (ERROR_PATH_NOT_FOUND == dwErr))
  {
    return DM_NOT_FOUND;
  }
  if (ERROR_ACCESS_DENIED == dwErr)
  {
    return DM_PERM;
  }
  if ((ERROR_LOCK_VIOLATION == dwErr) || (ERROR_SHARING_VIOLATION == dwErr))
  {
    return DM_BUSY;
  }
  if (ERROR_FILENAME_EXCED_RANGE == dwErr)
  {
    return DM_OVERFLOW;
  }
  return DM_IO;
}

static int dm__flock_os_open(dm_in const char *pcPath, dm_out dm_flock_t *pLock)
{
  int iNeed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pcPath, -1, NULL, 0);
  WCHAR *pwPath = NULL;
  HANDLE hFile = INVALID_HANDLE_VALUE;
  DWORD dwErr = 0u;

  if (iNeed <= 0)
  {
    return DM_INVALID;
  }
  pwPath = (WCHAR *)dm_malloc_tag((size_t)iNeed * sizeof(WCHAR), DM_MEM_TAG_INFRA_FLOCK);
  if (NULL == pwPath)
  {
    return DM_ALLOC;
  }
  if (0 == MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pcPath, -1, pwPath, iNeed))
  {
    dm_free_tag(pwPath);
    return DM_INVALID;
  }

  /* lpSecurityAttributes 为 NULL 时默认 bInheritHandle = FALSE，防止子进程继承锁句柄 */
  hFile = CreateFileW(pwPath, GENERIC_READ | GENERIC_WRITE,
                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_ALWAYS,
                      FILE_ATTRIBUTE_NORMAL, NULL);
  dwErr = GetLastError();
  dm_free_tag(pwPath);
  if (INVALID_HANDLE_VALUE == hFile)
  {
    return dm__flock_map_win_err(dwErr);
  }
  pLock->hFile = hFile;
  return DM_OK;
}

static int dm__flock_os_unlock(dm_io dm_flock_t *pLock)
{
  OVERLAPPED stOv;

  memset(&stOv, 0, sizeof(stOv));
  if (!UnlockFileEx(pLock->hFile, 0u, 1u, 0u, &stOv))
  {
    DWORD dwErr = GetLastError();
    if (ERROR_NOT_LOCKED != dwErr)
    {
      return dm__flock_map_win_err(dwErr);
    }
  }
  return DM_OK;
}

static int dm__flock_os_try_lock(dm_io dm_flock_t *pLock, dm_in dm_flock_mode_et eMode)
{
  OVERLAPPED stOv;
  DWORD dwFlags = LOCKFILE_FAIL_IMMEDIATELY;

  if (DM_TRUE == pLock->bLocked)
  {
    if (pLock->eMode == eMode)
    {
      return DM_OK;
    }
    if (DM_OK != dm__flock_os_unlock(pLock))
    {
      return DM_IO;
    }
    pLock->bLocked = DM_FALSE;
  }

  if (DM_FLOCK_EXCLUSIVE == eMode)
  {
    dwFlags |= LOCKFILE_EXCLUSIVE_LOCK;
  }
  memset(&stOv, 0, sizeof(stOv));
  if (!LockFileEx(pLock->hFile, dwFlags, 0u, 1u, 0u, &stOv))
  {
    return dm__flock_map_win_err(GetLastError());
  }
  pLock->bLocked = DM_TRUE;
  pLock->eMode = eMode;
  return DM_OK;
}

static int dm__flock_os_write_info(dm_io dm_flock_t *pLock, dm_in const char *pcInfo,
                                   dm_in size_t uLen)
{
  LARGE_INTEGER stZero;
  size_t uOff = 0u;

  stZero.QuadPart = 0;
  if (!SetFilePointerEx(pLock->hFile, stZero, NULL, FILE_BEGIN))
  {
    return dm__flock_map_win_err(GetLastError());
  }
  if (!SetEndOfFile(pLock->hFile))
  {
    return dm__flock_map_win_err(GetLastError());
  }
  while (uOff < uLen)
  {
    size_t uRem = uLen - uOff;
    DWORD dwChunk = (uRem > (size_t)0x40000000u) ? (DWORD)0x40000000u : (DWORD)uRem;
    DWORD dwWritten = 0u;

    if (!WriteFile(pLock->hFile, pcInfo + uOff, dwChunk, &dwWritten, NULL))
    {
      return dm__flock_map_win_err(GetLastError());
    }
    if (0u == dwWritten)
    {
      return DM_IO;
    }
    uOff += (size_t)dwWritten;
  }
  if (!FlushFileBuffers(pLock->hFile))
  {
    return dm__flock_map_win_err(GetLastError());
  }
  return DM_OK;
}

static void dm__flock_os_close(dm_io dm_flock_t *pLock)
{
  if (INVALID_HANDLE_VALUE != pLock->hFile)
  {
    (void)CloseHandle(pLock->hFile);
    pLock->hFile = INVALID_HANDLE_VALUE;
  }
  return;
}

#else /* POSIX (macOS / Linux) */

static int dm__flock_map_errno(dm_in int iErr)
{
  if ((ENOENT == iErr) || (ENOTDIR == iErr))
  {
    return DM_NOT_FOUND;
  }
  if ((EACCES == iErr) || (EPERM == iErr))
  {
    return DM_PERM;
  }
  if ((EWOULDBLOCK == iErr) || (EAGAIN == iErr))
  {
    return DM_BUSY;
  }
  if (ENAMETOOLONG == iErr)
  {
    return DM_OVERFLOW;
  }
  return DM_IO;
}

static int dm__flock_os_open(dm_in const char *pcPath, dm_out dm_flock_t *pLock)
{
  int iFd = -1;

  do
  {
    /* 强制 O_CLOEXEC 防 dm_spawn 子进程意外继承锁 FD 造成死锁 */
    iFd = open(pcPath, O_CREAT | O_RDWR | O_CLOEXEC, DM__FLOCK_FILE_MODE);
  } while ((-1 == iFd) && (EINTR == errno));

  if (-1 == iFd)
  {
    return dm__flock_map_errno(errno);
  }
  pLock->iFd = iFd;
  return DM_OK;
}

static int dm__flock_os_try_lock(dm_io dm_flock_t *pLock, dm_in dm_flock_mode_et eMode)
{
  unsigned int uOp =
      ((DM_FLOCK_EXCLUSIVE == eMode) ? (unsigned int)LOCK_EX : (unsigned int)LOCK_SH) |
      (unsigned int)LOCK_NB;
  int iRc = 0;

  do
  {
    iRc = flock(pLock->iFd, (int)uOp);
  } while ((-1 == iRc) && (EINTR == errno));

  if (0 != iRc)
  {
    return dm__flock_map_errno(errno);
  }
  pLock->bLocked = DM_TRUE;
  pLock->eMode = eMode;
  return DM_OK;
}

static int dm__flock_os_unlock(dm_io dm_flock_t *pLock)
{
  int iRc = 0;

  do
  {
    iRc = flock(pLock->iFd, LOCK_UN);
  } while ((-1 == iRc) && (EINTR == errno));

  if (0 != iRc)
  {
    return dm__flock_map_errno(errno);
  }
  return DM_OK;
}

static int dm__flock_os_write_info(dm_io dm_flock_t *pLock, dm_in const char *pcInfo,
                                   dm_in size_t uLen)
{
  size_t uOff = 0u;
  int iRc = 0;

  if ((off_t)-1 == lseek(pLock->iFd, 0, SEEK_SET))
  {
    return dm__flock_map_errno(errno);
  }
  do
  {
    iRc = ftruncate(pLock->iFd, 0);
  } while ((-1 == iRc) && (EINTR == errno));
  if (0 != iRc)
  {
    return dm__flock_map_errno(errno);
  }

  while (uOff < uLen)
  {
    ssize_t iWr = write(pLock->iFd, pcInfo + uOff, uLen - uOff);
    if (iWr < 0)
    {
      if (EINTR == errno)
      {
        continue;
      }
      return dm__flock_map_errno(errno);
    }
    if (0 == iWr)
    {
      return DM_IO;
    }
    uOff += (size_t)iWr;
  }

  do
  {
    iRc = fsync(pLock->iFd);
  } while ((-1 == iRc) && (EINTR == errno));
  if (0 != iRc)
  {
    return dm__flock_map_errno(errno);
  }
  return DM_OK;
}

static void dm__flock_os_close(dm_io dm_flock_t *pLock)
{
  if (pLock->iFd >= 0)
  {
    (void)close(pLock->iFd);
    pLock->iFd = -1;
  }
  return;
}

#endif /* _WIN32 */

int dm_flock_open(dm_in const char *pcPath, dm_out dm_flock_t **ppLock)
{
  dm_flock_t *pLock = NULL;
  int iRc = DM_OK;

  if ((NULL == pcPath) || ('\0' == pcPath[0]) || (NULL == ppLock))
  {
    return DM_INVALID;
  }
  *ppLock = NULL;

  pLock = (dm_flock_t *)dm_calloc_tag(1u, sizeof(struct dm_flock_s), DM_MEM_TAG_INFRA_FLOCK);
  if (NULL == pLock)
  {
    return DM_ALLOC;
  }
#if defined(_WIN32)
  pLock->hFile = INVALID_HANDLE_VALUE;
#else
  pLock->iFd = -1;
#endif
  pLock->eMode = DM_FLOCK_SHARED;
  pLock->bLocked = DM_FALSE;

  iRc = dm__flock_os_open(pcPath, pLock);
  if (DM_OK != iRc)
  {
    dm_free_tag(pLock);
    return iRc;
  }

  *ppLock = pLock;
  return DM_OK;
}

int dm_flock_try_lock(dm_io dm_flock_t *pLock, dm_in dm_flock_mode_et eMode)
{
  if ((NULL == pLock) || (!dm__flock_mode_valid(eMode)))
  {
    return DM_INVALID;
  }
  return dm__flock_os_try_lock(pLock, eMode);
}

int dm_flock_lock(dm_io dm_flock_t *pLock, dm_in dm_flock_mode_et eMode, dm_in uint32 uTimeoutMs)
{
  uint64 u64StartNs = 0u;
  uint64 u64LimitNs = 0u;
  uint32 u32BackoffMs = DM__FLOCK_BACKOFF_INIT_MS;
  int iRc = DM_OK;

  if ((NULL == pLock) || (!dm__flock_mode_valid(eMode)))
  {
    return DM_INVALID;
  }

  iRc = dm__flock_os_try_lock(pLock, eMode);
  if ((DM_BUSY != iRc) || (0u == uTimeoutMs))
  {
    return iRc;
  }

  u64StartNs = dm_hrtime();
  u64LimitNs = (uint64)uTimeoutMs * DM__FLOCK_NS_PER_MS;

  for (;;)
  {
    uint32 u32SleepMs = u32BackoffMs;
    if (UINT32_MAX != uTimeoutMs)
    {
      uint64 u64ElapsedNs = dm_hrtime() - u64StartNs;
      uint64 u64RemMs = 0u;
      if (u64ElapsedNs >= u64LimitNs)
      {
        return DM_TIMEOUT;
      }
      u64RemMs = (u64LimitNs - u64ElapsedNs + DM__FLOCK_NS_PER_MS - 1u) / DM__FLOCK_NS_PER_MS;
      if ((uint64)u32SleepMs > u64RemMs)
      {
        u32SleepMs = (u64RemMs > 0u) ? (uint32)u64RemMs : 1u;
      }
    }

    dm_sleep(u32SleepMs);
    iRc = dm__flock_os_try_lock(pLock, eMode);
    if (DM_BUSY != iRc)
    {
      return iRc;
    }
    if (u32BackoffMs < DM__FLOCK_BACKOFF_MAX_MS)
    {
      u32BackoffMs *= 2u;
      if (u32BackoffMs > DM__FLOCK_BACKOFF_MAX_MS)
      {
        u32BackoffMs = DM__FLOCK_BACKOFF_MAX_MS;
      }
    }
  }
}

int dm_flock_write_info(dm_io dm_flock_t *pLock, dm_in const char *pcInfo)
{
  size_t uLen = 0u;

  if ((NULL == pLock) || (NULL == pcInfo))
  {
    return DM_INVALID;
  }
  if ((DM_TRUE != pLock->bLocked) || (DM_FLOCK_EXCLUSIVE != pLock->eMode))
  {
    return DM_INVALID;
  }
  uLen = strlen(pcInfo);
  return dm__flock_os_write_info(pLock, pcInfo, uLen);
}

int dm_flock_unlock(dm_io dm_flock_t *pLock)
{
  int iRc = DM_OK;

  if (NULL == pLock)
  {
    return DM_INVALID;
  }
  if (DM_TRUE != pLock->bLocked)
  {
    return DM_OK;
  }
  iRc = dm__flock_os_unlock(pLock);
  if (DM_OK == iRc)
  {
    pLock->bLocked = DM_FALSE;
  }
  return iRc;
}

void dm_flock_close(dm_io dm_flock_t *pLock)
{
  if (NULL == pLock)
  {
    return;
  }
  if (DM_TRUE == pLock->bLocked)
  {
    (void)dm_flock_unlock(pLock);
  }
  /* 严禁 unlink 锁文件，防止并发进程锁到不同 inode 引发双写撕裂 */
  dm__flock_os_close(pLock);
  dm_free_tag(pLock);
  return;
}
