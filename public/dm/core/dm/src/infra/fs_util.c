/**
 ******************************************************************************
 * @file    fs_util.c
 * @author  MDZ
 * @version 0.1.0
 * @brief   dm 跨平台文件系统高层安全原语实现（基于 Layer 1 dm_fs_* 适配层，
 *          Windows 下为 0600/0700 私有模式提供当前用户 owner-only 受保护 SDDL DACL）。
 ******************************************************************************
 */

#include <dm/fs_util.h>
#include <dm.h>

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <sddl.h>
#include <wchar.h>
#include <windows.h>

#define DM__FS_WIN_SDDL_MAX 256u
#define DM__FS_WIN_TOK_BUF_BYTES 512u
#endif

#define DM__FS_PATH_MAX 1024u
#define DM__FS_MAX_DEPTH 64u
#define DM__FS_READ_DEFAULT_MAX ((size_t)64u * 1024u * 1024u)
#define DM__FS_READ_CHUNK 16384u
#define DM__FS_APPEND_STACK_MAX 4096u
#define DM__FS_DEFAULT_DIR_MODE 0755
#define DM__FS_DEFAULT_FILE_MODE 0644
#define DM__FS_RENAME_RETRIES 10u
#define DM__FS_RENAME_RETRY_MS 10u

static int dm__fs_map_err(dm_in int iFsRc)
{
  if ((DM_ENOENT == iFsRc) || (DM_ENOTDIR == iFsRc))
  {
    return DM_NOT_FOUND;
  }
  if (DM_EEXIST == iFsRc)
  {
    return DM_EXISTS;
  }
  if ((DM_EACCES == iFsRc) || (DM_EPERM == iFsRc))
  {
    return DM_PERM;
  }
  if (DM_ENAMETOOLONG == iFsRc)
  {
    return DM_OVERFLOW;
  }
  if (DM_EINVAL == iFsRc)
  {
    return DM_INVALID;
  }
  if (DM_EBUSY == iFsRc)
  {
    return DM_BUSY;
  }
  return DM_IO;
}

static bool_t dm__fs_is_sep(dm_in char cCh)
{
  return (('/' == cCh) || ('\\' == cCh)) ? DM_TRUE : DM_FALSE;
}

#if defined(_WIN32)
static bool_t dm__fs_is_private_mode(dm_in int iMode)
{
  return ((iMode > 0) && (0 == (iMode & 0077))) ? DM_TRUE : DM_FALSE;
}

static int dm__fs_win_utf8_to_wide(dm_in const char *pcUtf8, dm_out wchar_t *pwcOut,
                                   dm_in size_t uCap)
{
  int iNeed = 0;

  if ((NULL == pcUtf8) || (NULL == pwcOut) || (0u == uCap))
  {
    return DM_INVALID;
  }
  iNeed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pcUtf8, -1, pwcOut, (int)uCap);
  if (iNeed <= 0)
  {
    return (ERROR_INSUFFICIENT_BUFFER == GetLastError()) ? DM_OVERFLOW : DM_INVALID;
  }
  return DM_OK;
}

static int dm__fs_win_build_private_sd(dm_in bool_t bDir, dm_out PSECURITY_DESCRIPTOR *ppSdOut)
{
  union
  {
    TOKEN_USER stUser;
    uint8 au8Raw[DM__FS_WIN_TOK_BUF_BYTES];
  } uTokBuf;
  HANDLE hTok = NULL;
  DWORD dwNeed = 0u;
  BOOL bOk = FALSE;
  LPWSTR pwcSid = NULL;
  wchar_t awcSddl[DM__FS_WIN_SDDL_MAX];
  const wchar_t *pwcFmt = (DM_TRUE == bDir) ? L"D:P(A;OICI;GA;;;%ls)" : L"D:P(A;;GA;;;%ls)";
  int iNeed = 0;

  *ppSdOut = NULL;
  memset(&uTokBuf, 0, sizeof(uTokBuf));
  if (0 == OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hTok))
  {
    return DM_PERM;
  }
  bOk =
      GetTokenInformation(hTok, TokenUser, uTokBuf.au8Raw, (DWORD)sizeof(uTokBuf.au8Raw), &dwNeed);
  (void)CloseHandle(hTok);
  if ((0 == bOk) || (NULL == uTokBuf.stUser.User.Sid))
  {
    return DM_PERM;
  }
  if ((0 == ConvertSidToStringSidW(uTokBuf.stUser.User.Sid, &pwcSid)) || (NULL == pwcSid))
  {
    return DM_PERM;
  }
  iNeed = swprintf(awcSddl, DM__FS_WIN_SDDL_MAX, pwcFmt, pwcSid);
  (void)LocalFree(pwcSid);
  if ((iNeed <= 0) || ((size_t)iNeed >= DM__FS_WIN_SDDL_MAX))
  {
    return DM_PERM;
  }
  if (0 ==
      ConvertStringSecurityDescriptorToSecurityDescriptorW(awcSddl, SDDL_REVISION_1, ppSdOut, NULL))
  {
    *ppSdOut = NULL;
    return DM_PERM;
  }
  return DM_OK;
}

static int dm__fs_win_apply_private_sd(dm_in const char *pcPath, dm_in bool_t bDir)
{
  wchar_t awcPath[DM__FS_PATH_MAX];
  PSECURITY_DESCRIPTOR pSd = NULL;
  int iRc = DM_OK;
  BOOL bSet = FALSE;
  DWORD dwErr = ERROR_SUCCESS;

  iRc = dm__fs_win_utf8_to_wide(pcPath, awcPath, DM__FS_PATH_MAX);
  if (DM_OK != iRc)
  {
    return iRc;
  }
  iRc = dm__fs_win_build_private_sd(bDir, &pSd);
  if (DM_OK != iRc)
  {
    return iRc;
  }
  bSet = SetFileSecurityW(awcPath, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                          pSd);
  dwErr = (0 == bSet) ? GetLastError() : ERROR_SUCCESS;
  (void)LocalFree(pSd);
  if (0 != bSet)
  {
    return DM_OK;
  }
  if ((ERROR_INVALID_FUNCTION == dwErr) || (ERROR_NOT_SUPPORTED == dwErr))
  {
    return DM_OK;
  }
  return (ERROR_ACCESS_DENIED == dwErr) ? DM_PERM : DM_IO;
}
#endif /* _WIN32 */

static int dm__fs_mkdir_one(dm_in const char *pcDir, dm_in int iMode, dm_out bool_t *pbCreated)
{
  dm_fs_st stReq;
  int iRc = 0;

  if (NULL != pbCreated)
  {
    *pbCreated = DM_FALSE;
  }
  memset(&stReq, 0, sizeof(stReq));
  iRc = dm_fs_mkdir(NULL, &stReq, pcDir, iMode, NULL);
  dm_fs_req_cleanup(&stReq);
  if (0 == iRc)
  {
    if (NULL != pbCreated)
    {
      *pbCreated = DM_TRUE;
    }
    return DM_OK;
  }

  /* 目录已存在返回 DM_OK；若存在同名普通文件则返回 DM_EXISTS（Win ERROR_ACCESS_DENIED 映射为
   * DM_EPERM） */
  if ((DM_EEXIST == iRc) || (DM_EISDIR == iRc) || (DM_EACCES == iRc) || (DM_EPERM == iRc))
  {
    int iStatRc = 0;
    uint32 u32Mode = 0u;
    memset(&stReq, 0, sizeof(stReq));
    iStatRc = dm_fs_stat(NULL, &stReq, pcDir, NULL);
    u32Mode = (0 == iStatRc) ? (uint32)(stReq.statbuf.st_mode & S_IFMT) : 0u;
    dm_fs_req_cleanup(&stReq);
    if (0 == iStatRc)
    {
      return (S_IFDIR == u32Mode) ? DM_OK : DM_EXISTS;
    }
  }
  return dm__fs_map_err(iRc);
}

int dm_fs_mkdir_p(dm_in const char *pcDir, dm_in int iMode)
{
  char acBuf[DM__FS_PATH_MAX];
  size_t uLen = 0u;
  size_t uStart = 1u;
  size_t uIdx = 0u;
  int iEffMode = (iMode > 0) ? iMode : DM__FS_DEFAULT_DIR_MODE;
  bool_t bCreated = DM_FALSE;
  int iLeafRc = DM_OK;

  if ((NULL == pcDir) || ('\0' == pcDir[0]))
  {
    return DM_INVALID;
  }
  uLen = strlen(pcDir);
  if (uLen >= sizeof(acBuf))
  {
    return DM_OVERFLOW;
  }
  memcpy(acBuf, pcDir, uLen + 1u);

  /* 剥除末尾冗余分隔符（保留单根 "/" 或盘符根 "X:/"） */
  while ((uLen > 1u) && (DM_TRUE == dm__fs_is_sep(acBuf[uLen - 1u])))
  {
    if ((3u == uLen) && (':' == acBuf[1]))
    {
      break;
    }
    acBuf[--uLen] = '\0';
  }

  /* 跳过 Windows 盘符根（如 "C:/" 或 "C:\\"） */
  if ((uLen >= 2u) && isalpha((unsigned char)acBuf[0]) && (':' == acBuf[1]))
  {
    if ((2u == uLen) || ((3u == uLen) && (DM_TRUE == dm__fs_is_sep(acBuf[2]))))
    {
      return DM_OK;
    }
    uStart = 3u;
  }
  else if ((1u == uLen) && (DM_TRUE == dm__fs_is_sep(acBuf[0])))
  {
    return DM_OK;
  }

  for (uIdx = uStart; uIdx < uLen; uIdx++)
  {
    if (DM_TRUE == dm__fs_is_sep(acBuf[uIdx]))
    {
      char cSaved = acBuf[uIdx];
      int iRc = DM_OK;
      acBuf[uIdx] = '\0';
      iRc = dm__fs_mkdir_one(acBuf, iEffMode, &bCreated);
#if defined(_WIN32)
      if ((DM_OK == iRc) && (DM_TRUE == bCreated) && (DM_TRUE == dm__fs_is_private_mode(iMode)))
      {
        iRc = dm__fs_win_apply_private_sd(acBuf, DM_TRUE);
      }
#else
      (void)bCreated;
#endif
      acBuf[uIdx] = cSaved;
      if (DM_OK != iRc)
      {
        return iRc;
      }
    }
  }
  iLeafRc = dm__fs_mkdir_one(acBuf, iEffMode, &bCreated);
  if (DM_OK != iLeafRc)
  {
    return iLeafRc;
  }
#if defined(_WIN32)
  if (DM_TRUE == dm__fs_is_private_mode(iMode))
  {
    return dm__fs_win_apply_private_sd(acBuf, DM_TRUE);
  }
#else
  (void)bCreated;
#endif
  return DM_OK;
}

static bool_t dm__fs_is_dangerous_path(dm_in const char *pcPath)
{
  char acNorm[DM__FS_PATH_MAX];
  size_t uLen = 0u;
  size_t uPos = 0u;
  size_t uLastStart = 0u;
  size_t uLastLen = 0u;
  uint32 u32SegCount = 0u;
  bool_t bIsUnc = DM_FALSE;

  if ((NULL == pcPath) || ('\0' == pcPath[0]))
  {
    return DM_TRUE;
  }
  uLen = strlen(pcPath);
  if (uLen >= sizeof(acNorm))
  {
    return DM_FALSE; /* 交由外层返回 DM_OVERFLOW */
  }
  memcpy(acNorm, pcPath, uLen + 1u);

  if ((uLen >= 2u) && (DM_TRUE == dm__fs_is_sep(acNorm[0])) &&
      (DM_TRUE == dm__fs_is_sep(acNorm[1])))
  {
    bIsUnc = DM_TRUE;
  }

  while ((uLen > 0u) && (DM_TRUE == dm__fs_is_sep(acNorm[uLen - 1u])))
  {
    acNorm[--uLen] = '\0';
  }
  if (0u == uLen)
  {
    return DM_TRUE; /* "/"、"\\" 等纯根目录 */
  }
  if ((2u == uLen) && isalpha((unsigned char)acNorm[0]) && (':' == acNorm[1]))
  {
    return DM_TRUE; /* "C:"、"C:/"、"C:\\" 盘符根 */
  }

  /* 逐段扫描：禁止任何 ".." 段、禁止末段为 "."、禁止 UNC 根 \\server\share */
  while (uPos < uLen)
  {
    size_t uSegStart = 0u;
    size_t uSegLen = 0u;

    while ((uPos < uLen) && (DM_TRUE == dm__fs_is_sep(acNorm[uPos])))
    {
      uPos++;
    }
    if (uPos >= uLen)
    {
      break;
    }
    uSegStart = uPos;
    while ((uPos < uLen) && (DM_FALSE == dm__fs_is_sep(acNorm[uPos])))
    {
      uPos++;
    }
    uSegLen = uPos - uSegStart;
    if ((2u == uSegLen) && ('.' == acNorm[uSegStart]) && ('.' == acNorm[uSegStart + 1u]))
    {
      return DM_TRUE;
    }
    uLastStart = uSegStart;
    uLastLen = uSegLen;
    u32SegCount++;
  }

  if ((0u == u32SegCount) || ((DM_TRUE == bIsUnc) && (u32SegCount <= 2u)))
  {
    return DM_TRUE;
  }
  if ((1u == uLastLen) && ('.' == acNorm[uLastStart]))
  {
    return DM_TRUE; /* POSIX.1 rm 红线：禁止末段为 "."（如 "/."、"C:/."、"sub/."） */
  }
  return DM_FALSE;
}

static int dm__fs_unlink_quiet(dm_in const char *pcPath)
{
  dm_fs_st stReq;
  int iRc = 0;

  memset(&stReq, 0, sizeof(stReq));
  iRc = dm_fs_unlink(NULL, &stReq, pcPath, NULL);
  dm_fs_req_cleanup(&stReq);
  if ((0 == iRc) || (DM_ENOENT == iRc))
  {
    return DM_OK;
  }
  return dm__fs_map_err(iRc);
}

static int dm__fs_rm_rf_depth(dm_in const char *pcPath, dm_in uint32 u32Depth)
{
  dm_fs_st stReq;
  dm_dirent_st stEnt;
  uint32 u32Type = 0u;
  int iRc = 0;

  if (u32Depth > DM__FS_MAX_DEPTH)
  {
    return DM_RANGE;
  }

  /* 强制 lstat：符号链接只删链接本身，绝不穿透进入外部目录 */
  memset(&stReq, 0, sizeof(stReq));
  iRc = dm_fs_lstat(NULL, &stReq, pcPath, NULL);
  if (DM_ENOENT == iRc)
  {
    dm_fs_req_cleanup(&stReq);
    return DM_OK;
  }
  if (0 != iRc)
  {
    dm_fs_req_cleanup(&stReq);
    return dm__fs_map_err(iRc);
  }
  u32Type = (uint32)(stReq.statbuf.st_mode & S_IFMT);
  dm_fs_req_cleanup(&stReq);

  if ((S_IFLNK == u32Type) || (S_IFDIR != u32Type))
  {
    return dm__fs_unlink_quiet(pcPath);
  }

  memset(&stReq, 0, sizeof(stReq));
  iRc = dm_fs_scandir(NULL, &stReq, pcPath, 0, NULL);
  if (iRc < 0)
  {
    dm_fs_req_cleanup(&stReq);
    return (DM_ENOENT == iRc) ? DM_OK : dm__fs_map_err(iRc);
  }

  iRc = DM_OK;
  while (DM_EOF != dm_fs_scandir_next(&stReq, &stEnt))
  {
    char acChild[DM__FS_PATH_MAX];
    int iNeed = snprintf(acChild, sizeof(acChild), "%s/%s", pcPath, stEnt.name);
    if ((iNeed <= 0) || ((size_t)iNeed >= sizeof(acChild)))
    {
      iRc = DM_OVERFLOW;
      break;
    }
    if ((DM_DIRENT_DIR == stEnt.type) || (DM_DIRENT_UNKNOWN == stEnt.type))
    {
      iRc = dm__fs_rm_rf_depth(acChild, u32Depth + 1u);
    }
    else
    {
      iRc = dm__fs_unlink_quiet(acChild);
    }
    if (DM_OK != iRc)
    {
      break;
    }
  }
  dm_fs_req_cleanup(&stReq);
  if (DM_OK != iRc)
  {
    return iRc;
  }

  memset(&stReq, 0, sizeof(stReq));
  iRc = dm_fs_rmdir(NULL, &stReq, pcPath, NULL);
  dm_fs_req_cleanup(&stReq);
  if ((0 == iRc) || (DM_ENOENT == iRc))
  {
    return DM_OK;
  }
  return dm__fs_map_err(iRc);
}

int dm_fs_rm_rf(dm_in const char *pcPath)
{
  char acClean[DM__FS_PATH_MAX];
  size_t uLen = 0u;

  if (DM_TRUE == dm__fs_is_dangerous_path(pcPath))
  {
    return DM_INVALID;
  }
  uLen = strlen(pcPath);
  if (uLen >= sizeof(acClean))
  {
    return DM_OVERFLOW;
  }
  /* 剥除尾部 '/' 与 '\'，防 POSIX lstat("link/") 解引用穿透符号链接进入外部目录 */
  memcpy(acClean, pcPath, uLen + 1u);
  while ((uLen > 0u) && (DM_TRUE == dm__fs_is_sep(acClean[uLen - 1u])))
  {
    acClean[--uLen] = '\0';
  }
  if (0u == uLen)
  {
    return DM_INVALID;
  }
  return dm__fs_rm_rf_depth(acClean, 0u);
}

static int dm__fs_read_grow(dm_io char **ppBuf, dm_io size_t *puCap, dm_in size_t uNeed,
                            dm_in size_t uLimit)
{
  size_t uNext = 0u;
  char *pcNew = NULL;

  if (uNeed > uLimit)
  {
    return DM_RANGE;
  }
  if (*puCap > (uLimit / 2u))
  {
    uNext = uLimit;
  }
  else
  {
    uNext = (*puCap > 0u) ? (*puCap * 2u) : DM__FS_READ_CHUNK;
  }
  if (uNext < uNeed)
  {
    uNext = uNeed;
  }
  if (uNext > uLimit)
  {
    uNext = uLimit;
  }
  pcNew = (char *)dm_realloc(*ppBuf, uNext + 1u);
  if (NULL == pcNew)
  {
    return DM_ALLOC;
  }
  *ppBuf = pcNew;
  *puCap = uNext;
  return DM_OK;
}

int dm_fs_read_file(dm_in const char *pcPath, dm_in size_t uMaxBytes, dm_out char **ppData,
                    dm_out size_t *puLen)
{
  size_t uLimit = (0u == uMaxBytes) ? DM__FS_READ_DEFAULT_MAX : uMaxBytes;
  char acTmp[DM__FS_READ_CHUNK];
  dm_fs_st stReq;
  dm_file iFd = -1;
  char *pcBuf = NULL;
  size_t uCap = 0u;
  size_t uTotal = 0u;
  int iRc = DM_OK;
  int iOpenRc = 0;

  if (uLimit >= SIZE_MAX)
  {
    uLimit = SIZE_MAX - 1u; /* 为末尾 '\0' 保留 1 字节，防 uCap + 1u 回绕 */
  }
  if (NULL != ppData)
  {
    *ppData = NULL;
  }
  if (NULL != puLen)
  {
    *puLen = 0u;
  }
  if ((NULL == pcPath) || ('\0' == pcPath[0]) || (NULL == ppData) || (NULL == puLen))
  {
    return DM_INVALID;
  }
  if (strlen(pcPath) >= DM__FS_PATH_MAX)
  {
    return DM_OVERFLOW;
  }

  memset(&stReq, 0, sizeof(stReq));
  iOpenRc = dm_fs_open(NULL, &stReq, pcPath, O_RDONLY, 0, NULL);
  dm_fs_req_cleanup(&stReq);
  if (iOpenRc < 0)
  {
    return dm__fs_map_err(iOpenRc);
  }
  iFd = (dm_file)iOpenRc;

  memset(&stReq, 0, sizeof(stReq));
  iRc = dm_fs_fstat(NULL, &stReq, iFd, NULL);
  if (0 != iRc)
  {
    dm_fs_req_cleanup(&stReq);
    iRc = dm__fs_map_err(iRc);
    goto cleanup;
  }
  if (S_IFDIR == (stReq.statbuf.st_mode & S_IFMT))
  {
    dm_fs_req_cleanup(&stReq);
    iRc = DM_INVALID;
    goto cleanup;
  }
  if (stReq.statbuf.st_size > (uint64)uLimit)
  {
    dm_fs_req_cleanup(&stReq);
    iRc = DM_RANGE;
    goto cleanup;
  }
  uCap = (size_t)stReq.statbuf.st_size;
  dm_fs_req_cleanup(&stReq);

  pcBuf = (char *)dm_malloc(uCap + 1u);
  if (NULL == pcBuf)
  {
    iRc = DM_ALLOC;
    goto cleanup;
  }

  acTmp[0] = '\0';
  for (;;)
  {
    dm_buf_st stBuf;
    int iReadRc = 0;

    if (uTotal < uCap)
    {
      size_t uWant = uCap - uTotal;
      if (uWant > DM__FS_READ_CHUNK)
      {
        uWant = DM__FS_READ_CHUNK;
      }
      stBuf = dm_buf_init(pcBuf + uTotal, (unsigned int)uWant);
    }
    else
    {
      stBuf = dm_buf_init(acTmp, (unsigned int)sizeof(acTmp));
    }

    memset(&stReq, 0, sizeof(stReq));
    iReadRc = dm_fs_read(NULL, &stReq, iFd, &stBuf, 1u, -1, NULL);
    dm_fs_req_cleanup(&stReq);
    if (iReadRc < 0)
    {
      iRc = dm__fs_map_err(iReadRc);
      goto cleanup;
    }
    if (0 == iReadRc)
    {
      break;
    }
    if ((size_t)iReadRc > (uLimit - uTotal))
    {
      iRc = DM_RANGE;
      goto cleanup;
    }
    if (stBuf.base == acTmp)
    {
      iRc = dm__fs_read_grow(&pcBuf, &uCap, uTotal + (size_t)iReadRc, uLimit);
      if (DM_OK != iRc)
      {
        goto cleanup;
      }
      memcpy(pcBuf + uTotal, acTmp, (size_t)iReadRc);
    }
    uTotal += (size_t)iReadRc;
  }

  pcBuf[uTotal] = '\0';
  *ppData = pcBuf;
  *puLen = uTotal;
  pcBuf = NULL;
  iRc = DM_OK;

cleanup:
  if (NULL != pcBuf)
  {
    dm_free(pcBuf);
  }
  if (iFd >= 0)
  {
    memset(&stReq, 0, sizeof(stReq));
    (void)dm_fs_close(NULL, &stReq, iFd, NULL);
    dm_fs_req_cleanup(&stReq);
  }
  return iRc;
}

static int dm__fs_build_tmp_path(dm_in const char *pcPath, dm_out char *pcTmp, dm_in size_t uCap)
{
  static const char s_acHex[] = "0123456789abcdef";
  const char *pcSlash = strrchr(pcPath, '/');
  const char *pcBack = strrchr(pcPath, '\\');
  const char *pcSep = NULL;
  const char *pcBase = pcPath;
  size_t uDirLen = 0u;
  uint8 au8Rand[8];
  char acRandHex[17];
  dm_random_st stRand;
  size_t uIdx = 0u;
  int iNeed = 0;

  if ((NULL != pcSlash) && (NULL != pcBack))
  {
    pcSep = (pcBack > pcSlash) ? pcBack : pcSlash;
  }
  else
  {
    pcSep = (NULL != pcBack) ? pcBack : pcSlash;
  }
  if (NULL != pcSep)
  {
    uDirLen = (size_t)(pcSep - pcPath);
    pcBase = pcSep + 1;
  }
  if ('\0' == pcBase[0])
  {
    return DM_INVALID;
  }

  memset(&stRand, 0, sizeof(stRand));
  if (0 != dm_random(NULL, &stRand, au8Rand, sizeof(au8Rand), 0u, NULL))
  {
    uint64 u64Now = dm_hrtime();
    memcpy(au8Rand, &u64Now, sizeof(au8Rand));
  }
  for (uIdx = 0u; uIdx < sizeof(au8Rand); uIdx++)
  {
    uint32 u32Byte = (uint32)au8Rand[uIdx];
    acRandHex[uIdx * 2u] = s_acHex[(u32Byte >> 4u) & 0x0Fu];
    acRandHex[(uIdx * 2u) + 1u] = s_acHex[u32Byte & 0x0Fu];
  }
  acRandHex[16] = '\0';

  if (NULL != pcSep)
  {
    iNeed = snprintf(pcTmp, uCap, "%.*s%c.%s.%d.%s.dm-tmp", (int)uDirLen, pcPath, *pcSep, pcBase,
                     (int)dm_os_getpid(), acRandHex);
  }
  else
  {
    iNeed = snprintf(pcTmp, uCap, ".%s.%d.%s.dm-tmp", pcBase, (int)dm_os_getpid(), acRandHex);
  }
  if ((iNeed <= 0) || ((size_t)iNeed >= uCap))
  {
    return DM_OVERFLOW;
  }
  return DM_OK;
}

static int dm__fs_write_all(dm_in dm_file iFd, dm_in const uint8 *pu8Data, dm_in size_t uLen)
{
  size_t uOff = 0u;

  while (uOff < uLen)
  {
    size_t uStep = uLen - uOff;
    dm_buf_st stBuf;
    dm_fs_st stReq;
    int iWrRc = 0;

    if (uStep > (size_t)0x40000000u)
    {
      uStep = (size_t)0x40000000u;
    }
    stBuf = dm_buf_init((char *)(uintptr_t)(pu8Data + uOff), (unsigned int)uStep);
    memset(&stReq, 0, sizeof(stReq));
    iWrRc = dm_fs_write(NULL, &stReq, iFd, &stBuf, 1u, -1, NULL);
    dm_fs_req_cleanup(&stReq);
    if (iWrRc <= 0)
    {
      return (iWrRc < 0) ? dm__fs_map_err(iWrRc) : DM_IO;
    }
    uOff += (size_t)iWrRc;
  }
  return DM_OK;
}

int dm_fs_write_atomic(dm_in const char *pcPath, dm_in const void *pData, dm_in size_t uLen,
                       dm_in int iMode)
{
  char acTmp[DM__FS_PATH_MAX];
  dm_fs_st stReq;
  dm_file iFd = -1;
  int iEffMode = (iMode > 0) ? iMode : DM__FS_DEFAULT_FILE_MODE;
  int iCreated = 0;
  int iRc = DM_OK;
  uint32 uTry = 0u;

  if ((NULL == pcPath) || ('\0' == pcPath[0]) || ((uLen > 0u) && (NULL == pData)))
  {
    return DM_INVALID;
  }
  if (strlen(pcPath) >= DM__FS_PATH_MAX)
  {
    return DM_OVERFLOW;
  }

  iRc = dm__fs_build_tmp_path(pcPath, acTmp, sizeof(acTmp));
  if (DM_OK != iRc)
  {
    return iRc;
  }

  memset(&stReq, 0, sizeof(stReq));
  iRc = dm_fs_open(NULL, &stReq, acTmp, O_WRONLY | O_CREAT | O_EXCL, iEffMode, NULL);
  dm_fs_req_cleanup(&stReq);
  if (iRc < 0)
  {
    return dm__fs_map_err(iRc);
  }
  iFd = (dm_file)iRc;
  iCreated = 1;

#if defined(_WIN32)
  if (DM_TRUE == dm__fs_is_private_mode(iMode))
  {
    iRc = dm__fs_win_apply_private_sd(acTmp, DM_FALSE);
    if (DM_OK != iRc)
    {
      goto cleanup;
    }
  }
#endif

  iRc = dm__fs_write_all(iFd, (const uint8 *)pData, uLen);
  if (DM_OK != iRc)
  {
    goto cleanup;
  }

  memset(&stReq, 0, sizeof(stReq));
  iRc = dm_fs_fsync(NULL, &stReq, iFd, NULL);
  dm_fs_req_cleanup(&stReq);
  if (0 != iRc)
  {
    iRc = dm__fs_map_err(iRc);
    goto cleanup;
  }

  if (iMode > 0)
  {
    memset(&stReq, 0, sizeof(stReq));
    (void)dm_fs_fchmod(NULL, &stReq, iFd, iMode, NULL);
    dm_fs_req_cleanup(&stReq);
  }

  memset(&stReq, 0, sizeof(stReq));
  iRc = dm_fs_close(NULL, &stReq, iFd, NULL);
  dm_fs_req_cleanup(&stReq);
  iFd = -1;
  if (0 != iRc)
  {
    iRc = dm__fs_map_err(iRc);
    goto cleanup;
  }

  /* Windows 下 libuv rename 原生覆盖替换，ERROR_ACCESS_DENIED 映射为 DM_EPERM，遇瞬时共享冲突重试
   */
  for (uTry = 0u; uTry <= DM__FS_RENAME_RETRIES; uTry++)
  {
    int iRenRc = 0;
    bool_t bRetryable = DM_FALSE;

    memset(&stReq, 0, sizeof(stReq));
    iRenRc = dm_fs_rename(NULL, &stReq, acTmp, pcPath, NULL);
    dm_fs_req_cleanup(&stReq);
    if (0 == iRenRc)
    {
      return DM_OK;
    }
    bRetryable = ((DM_EACCES == iRenRc) || (DM_EPERM == iRenRc) || (DM_EBUSY == iRenRc)) ? DM_TRUE
                                                                                         : DM_FALSE;
    if ((DM_FALSE == bRetryable) || (uTry == DM__FS_RENAME_RETRIES))
    {
      iRc = dm__fs_map_err(iRenRc);
      goto cleanup;
    }
    dm_sleep(DM__FS_RENAME_RETRY_MS);
  }

cleanup:
  if (iFd >= 0)
  {
    memset(&stReq, 0, sizeof(stReq));
    (void)dm_fs_close(NULL, &stReq, iFd, NULL);
    dm_fs_req_cleanup(&stReq);
  }
  if (0 != iCreated)
  {
    (void)dm__fs_unlink_quiet(acTmp);
  }
  return iRc;
}

static int dm__fs_write_vecs(dm_in dm_file iFd, dm_io dm_buf_st *pstBufs, dm_in unsigned int uCount)
{
  unsigned int uCur = 0u;

  while (uCur < uCount)
  {
    dm_fs_st stReq;
    int iWrRc = 0;
    size_t uDone = 0u;

    memset(&stReq, 0, sizeof(stReq));
    iWrRc = dm_fs_write(NULL, &stReq, iFd, pstBufs + uCur, uCount - uCur, -1, NULL);
    dm_fs_req_cleanup(&stReq);
    if (iWrRc <= 0)
    {
      return (iWrRc < 0) ? dm__fs_map_err(iWrRc) : DM_IO;
    }
    uDone = (size_t)iWrRc;
    while ((uCur < uCount) && (uDone >= (size_t)pstBufs[uCur].len))
    {
      uDone -= (size_t)pstBufs[uCur].len;
      uCur++;
    }
    if ((uCur < uCount) && (uDone > 0u))
    {
      pstBufs[uCur].base += uDone;
      pstBufs[uCur].len -= (unsigned int)uDone;
    }
  }
  return DM_OK;
}

static int dm__fs_append_payload(dm_in dm_file iFd, dm_in int iNeedLeadNl, dm_in const char *pcLine,
                                 dm_in size_t uLen)
{
  char cNl = '\n';

  /* 常规行拼入 4KB 栈缓冲单次 write 落盘；超长行走 3 段向量 dm_fs_write 单次系统调用 */
  if (uLen <= (DM__FS_APPEND_STACK_MAX - 2u))
  {
    uint8 au8Stack[DM__FS_APPEND_STACK_MAX];
    size_t uOff = 0u;

    if (0 != iNeedLeadNl)
    {
      au8Stack[uOff++] = (uint8)'\n';
    }
    if (uLen > 0u)
    {
      memcpy(au8Stack + uOff, pcLine, uLen);
      uOff += uLen;
    }
    au8Stack[uOff++] = (uint8)'\n';
    return dm__fs_write_all(iFd, au8Stack, uOff);
  }

  if (uLen <= (size_t)0x40000000u)
  {
    dm_buf_st astBufs[3];
    unsigned int uVecs = 0u;

    if (0 != iNeedLeadNl)
    {
      astBufs[uVecs++] = dm_buf_init(&cNl, 1u);
    }
    astBufs[uVecs++] = dm_buf_init((char *)(uintptr_t)pcLine, (unsigned int)uLen);
    astBufs[uVecs++] = dm_buf_init(&cNl, 1u);
    return dm__fs_write_vecs(iFd, astBufs, uVecs);
  }

  if (0 != iNeedLeadNl)
  {
    int iRc = dm__fs_write_all(iFd, (const uint8 *)&cNl, 1u);
    if (DM_OK != iRc)
    {
      return iRc;
    }
  }
  {
    int iRc = dm__fs_write_all(iFd, (const uint8 *)pcLine, uLen);
    if (DM_OK != iRc)
    {
      return iRc;
    }
  }
  return dm__fs_write_all(iFd, (const uint8 *)&cNl, 1u);
}

int dm_fs_append_line(dm_in const char *pcPath, dm_in const char *pcLine, dm_in size_t uLen)
{
  dm_fs_st stReq;
  dm_file iFd = -1;
  size_t uIdx = 0u;
  int iNeedLeadNl = 0;
  int iRc = DM_OK;

  if ((NULL == pcPath) || ('\0' == pcPath[0]) || ((uLen > 0u) && (NULL == pcLine)))
  {
    return DM_INVALID;
  }
  if (strlen(pcPath) >= DM__FS_PATH_MAX)
  {
    return DM_OVERFLOW;
  }
  for (uIdx = 0u; uIdx < uLen; uIdx++)
  {
    if (('\n' == pcLine[uIdx]) || ('\r' == pcLine[uIdx]))
    {
      return DM_INVALID;
    }
  }

  memset(&stReq, 0, sizeof(stReq));
  iRc =
      dm_fs_open(NULL, &stReq, pcPath, O_RDWR | O_CREAT | O_APPEND, DM__FS_DEFAULT_FILE_MODE, NULL);
  dm_fs_req_cleanup(&stReq);
  if (iRc < 0)
  {
    return dm__fs_map_err(iRc);
  }
  iFd = (dm_file)iRc;

  /* 探测断电半行残留：文件非空且末字节非 '\n' 时先补写 '\n' 隔离坏行 */
  memset(&stReq, 0, sizeof(stReq));
  iRc = dm_fs_fstat(NULL, &stReq, iFd, NULL);
  if (0 != iRc)
  {
    dm_fs_req_cleanup(&stReq);
    iRc = dm__fs_map_err(iRc);
    goto cleanup;
  }
  if (stReq.statbuf.st_size > 0u)
  {
    char cLast = '\n';
    int64 i64LastOff = (int64)(stReq.statbuf.st_size - 1u);
    dm_buf_st stTail = dm_buf_init(&cLast, 1u);
    int iReadRc = 0;

    dm_fs_req_cleanup(&stReq);
    memset(&stReq, 0, sizeof(stReq));
    iReadRc = dm_fs_read(NULL, &stReq, iFd, &stTail, 1u, i64LastOff, NULL);
    dm_fs_req_cleanup(&stReq);
    if (iReadRc < 0)
    {
      iRc = dm__fs_map_err(iReadRc);
      goto cleanup;
    }
    if ((1 == iReadRc) && ('\n' != cLast))
    {
      iNeedLeadNl = 1;
    }
  }
  else
  {
    dm_fs_req_cleanup(&stReq);
  }

  iRc = dm__fs_append_payload(iFd, iNeedLeadNl, pcLine, uLen);
  if (DM_OK != iRc)
  {
    goto cleanup;
  }

  memset(&stReq, 0, sizeof(stReq));
  iRc = dm_fs_fsync(NULL, &stReq, iFd, NULL);
  dm_fs_req_cleanup(&stReq);
  iRc = (0 == iRc) ? DM_OK : dm__fs_map_err(iRc);

cleanup:
  if (iFd >= 0)
  {
    memset(&stReq, 0, sizeof(stReq));
    (void)dm_fs_close(NULL, &stReq, iFd, NULL);
    dm_fs_req_cleanup(&stReq);
  }
  return iRc;
}
