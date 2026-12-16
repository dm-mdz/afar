/**
 ******************************************************************************
 * @file    os_argv.c
 * @brief   跨平台 UTF-8 命令行参数副本获取与释放（Windows 宽字符转换，POSIX 深拷贝）。
 *
 * 管什么：在 Windows 下经 GetCommandLineW + CommandLineToArgvW + WideCharToMultiByte
 *         输出严格 UTF-8 命令行参数副本，在 POSIX 下执行等价深拷贝，统一经 SLUB
 *         （DM_MEM_TAG_INFRA_OS）分配与释放。
 * 不管什么：不修改控制台代码页或 stdio 模式，无全局副作用。
 * 线程约束：全线程安全（纯栈状态 + SLUB 线程安全分配）。
 ******************************************************************************
 */

#include <dm.h>

#include <string.h> /* strlen / memcpy */

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h> /* CommandLineToArgvW */
#endif

#if defined(_WIN32)
static int dm__os_argv_wide_to_utf8(dm_in const wchar_t *pwArg, dm_out char **ppcOut)
{
  const wchar_t *pwSrc = (NULL != pwArg) ? pwArg : L"";
  int iNeed = 0;
  int iWritten = 0;
  char *pcBuf = NULL;

  *ppcOut = NULL;
  iNeed = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, pwSrc, -1, NULL, 0, NULL, NULL);
  if (iNeed <= 0)
  {
    return (ERROR_NO_UNICODE_TRANSLATION == GetLastError()) ? DM_INVALID : DM_IO;
  }

  pcBuf = (char *)dm_malloc_tag((size_t)iNeed, DM_MEM_TAG_INFRA_OS);
  if (NULL == pcBuf)
  {
    return DM_ALLOC;
  }

  iWritten =
      WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, pwSrc, -1, pcBuf, iNeed, NULL, NULL);
  if (iWritten <= 0)
  {
    int iErr = (ERROR_NO_UNICODE_TRANSLATION == GetLastError()) ? DM_INVALID : DM_IO;
    dm_free_tag(pcBuf);
    return iErr;
  }
  *ppcOut = pcBuf;
  return DM_SUCCESS;
}
#else
static int dm__os_argv_dup_cstr(dm_in const char *pcSrc, dm_out char **ppcOut)
{
  const char *pcSafe = (NULL != pcSrc) ? pcSrc : "";
  size_t uLen = strlen(pcSafe);
  char *pcBuf = NULL;

  *ppcOut = NULL;
  pcBuf = (char *)dm_malloc_tag(uLen + 1u, DM_MEM_TAG_INFRA_OS);
  if (NULL == pcBuf)
  {
    return DM_ALLOC;
  }
  memcpy(pcBuf, pcSafe, uLen + 1u);
  *ppcOut = pcBuf;
  return DM_SUCCESS;
}
#endif

int dm_os_argv_utf8(dm_in int iArgc, dm_in char **ppcArgv, dm_out int *piOutArgc,
                    dm_out char ***pppcOutArgv)
{
  char **ppcOut = NULL;
  int iIdx = 0;

  if ((NULL == piOutArgc) || (NULL == pppcOutArgv))
  {
    return DM_INVALID;
  }
  *piOutArgc = 0;
  *pppcOutArgv = NULL;

#if defined(_WIN32)
  {
    LPWSTR pwCmd = NULL;
    LPWSTR *ppwArgv = NULL;
    int iWideArgc = 0;

    (void)iArgc;
    (void)ppcArgv;
    pwCmd = GetCommandLineW();
    if (NULL == pwCmd)
    {
      return DM_IO;
    }
    ppwArgv = CommandLineToArgvW(pwCmd, &iWideArgc);
    if ((NULL == ppwArgv) || (iWideArgc < 0))
    {
      if (NULL != ppwArgv)
      {
        (void)LocalFree((HLOCAL)ppwArgv);
      }
      return DM_IO;
    }
    ppcOut = (char **)dm_calloc_tag((size_t)iWideArgc + 1u, sizeof(char *), DM_MEM_TAG_INFRA_OS);
    if (NULL == ppcOut)
    {
      (void)LocalFree((HLOCAL)ppwArgv);
      return DM_ALLOC;
    }
    for (iIdx = 0; iIdx < iWideArgc; iIdx++)
    {
      int iRc = dm__os_argv_wide_to_utf8(ppwArgv[iIdx], &ppcOut[iIdx]);
      if (DM_SUCCESS != iRc)
      {
        dm_os_argv_free(iIdx, ppcOut);
        (void)LocalFree((HLOCAL)ppwArgv);
        return iRc;
      }
    }
    (void)LocalFree((HLOCAL)ppwArgv);
    *piOutArgc = iWideArgc;
    *pppcOutArgv = ppcOut;
    return DM_SUCCESS;
  }
#else
  if ((iArgc < 0) || ((iArgc > 0) && (NULL == ppcArgv)))
  {
    return DM_INVALID;
  }
  ppcOut = (char **)dm_calloc_tag((size_t)iArgc + 1u, sizeof(char *), DM_MEM_TAG_INFRA_OS);
  if (NULL == ppcOut)
  {
    return DM_ALLOC;
  }
  for (iIdx = 0; iIdx < iArgc; iIdx++)
  {
    int iRc = dm__os_argv_dup_cstr(ppcArgv[iIdx], &ppcOut[iIdx]);
    if (DM_SUCCESS != iRc)
    {
      dm_os_argv_free(iIdx, ppcOut);
      return iRc;
    }
  }
  *piOutArgc = iArgc;
  *pppcOutArgv = ppcOut;
  return DM_SUCCESS;
#endif
}

void dm_os_argv_free(dm_in int iArgc, dm_io char **ppcArgv)
{
  int iIdx = 0;

  if (NULL == ppcArgv)
  {
    return;
  }
  for (iIdx = 0; iIdx < iArgc; iIdx++)
  {
    dm_free_tag(ppcArgv[iIdx]);
    ppcArgv[iIdx] = NULL;
  }
  dm_free_tag((void *)ppcArgv);
  return;
}
