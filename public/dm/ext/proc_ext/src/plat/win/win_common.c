/**
 ******************************************************************************
 * @file    win_common.c
 * @brief   proc_ext Win32 平台层共用辅助实现（UTF-16 转换、命令行引用、环境块、Job 与异步管道）。
 ******************************************************************************
 */

#if defined(_WIN32)

#define DM_LOG_MOD "proc_win"
#include "win_common.h"

#include <stdio.h>
#include <string.h>

static volatile LONG g_lWinPipeSeq = 0;

void dm__win_close_handle(dm_io HANDLE *phObj)
{
  if ((NULL != phObj) && (NULL != *phObj) && (INVALID_HANDLE_VALUE != *phObj))
  {
    (void)CloseHandle(*phObj);
    *phObj = NULL;
  }
  return;
}

int dm__win_map_err(dm_in DWORD dwErr)
{
  if ((ERROR_FILE_NOT_FOUND == dwErr) || (ERROR_PATH_NOT_FOUND == dwErr))
  {
    return DM_NOT_FOUND;
  }
  if ((ERROR_ACCESS_DENIED == dwErr) || (ERROR_PRIVILEGE_NOT_HELD == dwErr))
  {
    return DM_PERM;
  }
  if ((ERROR_NOT_ENOUGH_MEMORY == dwErr) || (ERROR_OUTOFMEMORY == dwErr))
  {
    return DM_ALLOC;
  }
  return DM_IO;
}

wchar_t *dm__win_utf8_to_wide(dm_in const char *pcUtf8, dm_in int iMemTag)
{
  int iNeed = 0;
  wchar_t *pwBuf = NULL;

  if (NULL == pcUtf8)
  {
    return NULL;
  }
  iNeed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pcUtf8, -1, NULL, 0);
  if (iNeed <= 0)
  {
    return NULL;
  }
  pwBuf = (wchar_t *)dm_malloc_tag((size_t)iNeed * sizeof(wchar_t), iMemTag);
  if (NULL == pwBuf)
  {
    return NULL;
  }
  if (0 == MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pcUtf8, -1, pwBuf, iNeed))
  {
    dm_free_tag(pwBuf);
    return NULL;
  }
  return pwBuf;
}

static bool_t dm__win_arg_needs_quote(dm_in const wchar_t *pwArg)
{
  size_t uIdx = 0u;

  if (L'\0' == pwArg[0])
  {
    return DM_TRUE;
  }
  for (uIdx = 0u; L'\0' != pwArg[uIdx]; uIdx++)
  {
    if ((L' ' == pwArg[uIdx]) || (L'\t' == pwArg[uIdx]) || (L'"' == pwArg[uIdx]))
    {
      return DM_TRUE;
    }
  }
  return DM_FALSE;
}

static void dm__win_emit_bs(dm_out wchar_t *pwDst, dm_io size_t *puOut, dm_in size_t uCount)
{
  size_t uK = 0u;

  for (uK = 0u; uK < uCount; uK++)
  {
    if (NULL != pwDst)
    {
      pwDst[*puOut] = L'\\';
    }
    (*puOut)++;
  }
  return;
}

static size_t dm__win_append_quoted(dm_out wchar_t *pwDst, dm_in const wchar_t *pwArg)
{
  size_t uOut = 0u;
  size_t uIdx = 0u;
  size_t uBs = 0u;

  if (DM_FALSE == dm__win_arg_needs_quote(pwArg))
  {
    while (L'\0' != pwArg[uIdx])
    {
      if (NULL != pwDst)
      {
        pwDst[uOut] = pwArg[uIdx];
      }
      uOut++;
      uIdx++;
    }
    return uOut;
  }

  if (NULL != pwDst)
  {
    pwDst[uOut] = L'"';
  }
  uOut++;
  for (uIdx = 0u; L'\0' != pwArg[uIdx]; uIdx++)
  {
    if (L'\\' == pwArg[uIdx])
    {
      uBs++;
      continue;
    }
    if (L'"' == pwArg[uIdx])
    {
      dm__win_emit_bs(pwDst, &uOut, (uBs * 2u) + 1u);
      uBs = 0u;
    }
    else
    {
      dm__win_emit_bs(pwDst, &uOut, uBs);
      uBs = 0u;
    }
    if (NULL != pwDst)
    {
      pwDst[uOut] = pwArg[uIdx];
    }
    uOut++;
  }
  dm__win_emit_bs(pwDst, &uOut, uBs * 2u);
  if (NULL != pwDst)
  {
    pwDst[uOut] = L'"';
  }
  uOut++;
  return uOut;
}

wchar_t *dm__win_build_cmdline(dm_in const wchar_t *pwExe, dm_in const char *const *ppcArgs,
                               dm_in int iMemTag)
{
  size_t uTotal = dm__win_append_quoted(NULL, pwExe) + 1u;
  size_t uIdx = 0u;
  size_t uPos = 0u;
  wchar_t *pwCmd = NULL;

  if (NULL != ppcArgs)
  {
    for (uIdx = 0u; NULL != ppcArgs[uIdx]; uIdx++)
    {
      wchar_t *pwArg = dm__win_utf8_to_wide(ppcArgs[uIdx], iMemTag);
      if (NULL == pwArg)
      {
        return NULL;
      }
      uTotal += 1u + dm__win_append_quoted(NULL, pwArg);
      dm_free_tag(pwArg);
    }
  }

  pwCmd = (wchar_t *)dm_calloc_tag(uTotal, sizeof(wchar_t), iMemTag);
  if (NULL == pwCmd)
  {
    return NULL;
  }
  uPos += dm__win_append_quoted(pwCmd + uPos, pwExe);
  if (NULL != ppcArgs)
  {
    for (uIdx = 0u; NULL != ppcArgs[uIdx]; uIdx++)
    {
      wchar_t *pwArg = dm__win_utf8_to_wide(ppcArgs[uIdx], iMemTag);
      if (NULL == pwArg)
      {
        dm_free_tag(pwCmd);
        return NULL;
      }
      pwCmd[uPos] = L' ';
      uPos++;
      uPos += dm__win_append_quoted(pwCmd + uPos, pwArg);
      dm_free_tag(pwArg);
    }
  }
  pwCmd[uPos] = L'\0';
  return pwCmd;
}

static wchar_t *dm__win_build_minimal_env(dm_in bool_t bEnsureTerm, dm_in int iMemTag,
                                          dm_out size_t *puBytesOut)
{
  static const wchar_t *const s_apwAllow[] = {
      L"PATH", L"SYSTEMROOT", L"COMSPEC", L"TEMP", L"TMP", L"USERPROFILE",
  };
  static const wchar_t s_awTerm[] = L"TERM=xterm-256color";
  size_t uChars = 1u + ((DM_TRUE == bEnsureTerm) ? ARRAY_SIZE(s_awTerm) : 0u);
  size_t uIdx = 0u;
  size_t uPos = 0u;
  wchar_t *pwBlock = NULL;

  *puBytesOut = 0u;
  for (uIdx = 0u; uIdx < ARRAY_SIZE(s_apwAllow); uIdx++)
  {
    DWORD dwNeed = GetEnvironmentVariableW(s_apwAllow[uIdx], NULL, 0u);
    if (dwNeed > 0u)
    {
      uChars += wcslen(s_apwAllow[uIdx]) + 1u + (size_t)dwNeed;
    }
  }
  if (1u == uChars)
  {
    uChars = 2u;
  }
  pwBlock = (wchar_t *)dm_calloc_tag(uChars, sizeof(wchar_t), iMemTag);
  if (NULL == pwBlock)
  {
    return NULL;
  }
  for (uIdx = 0u; uIdx < ARRAY_SIZE(s_apwAllow); uIdx++)
  {
    DWORD dwNeed = GetEnvironmentVariableW(s_apwAllow[uIdx], NULL, 0u);
    size_t uKeyLen = wcslen(s_apwAllow[uIdx]);
    if (0u == dwNeed)
    {
      continue;
    }
    if ((uPos + uKeyLen + 1u + (size_t)dwNeed) > uChars)
    {
      break;
    }
    memcpy(pwBlock + uPos, s_apwAllow[uIdx], uKeyLen * sizeof(wchar_t));
    uPos += uKeyLen;
    pwBlock[uPos++] = L'=';
    (void)GetEnvironmentVariableW(s_apwAllow[uIdx], pwBlock + uPos, dwNeed);
    uPos += (size_t)dwNeed;
  }
  if ((DM_TRUE == bEnsureTerm) && ((uPos + ARRAY_SIZE(s_awTerm)) < uChars))
  {
    memcpy(pwBlock + uPos, s_awTerm, sizeof(s_awTerm));
    uPos += ARRAY_SIZE(s_awTerm);
  }
  pwBlock[uPos] = L'\0';
  *puBytesOut = uChars * sizeof(wchar_t);
  return pwBlock;
}

wchar_t *dm__win_build_env_block(dm_in const char *const *ppcEnv, dm_in bool_t bEnsureTerm,
                                 dm_in int iMemTag, dm_out size_t *puBytesOut)
{
  static const wchar_t s_awTerm[] = L"TERM=xterm-256color";
  bool_t bHasTerm = DM_FALSE;
  size_t uChars = 1u;
  size_t uIdx = 0u;
  size_t uPos = 0u;
  wchar_t *pwBlock = NULL;

  *puBytesOut = 0u;
  if (NULL == ppcEnv)
  {
    return dm__win_build_minimal_env(bEnsureTerm, iMemTag, puBytesOut);
  }
  for (uIdx = 0u; NULL != ppcEnv[uIdx]; uIdx++)
  {
    int iNeed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, ppcEnv[uIdx], -1, NULL, 0);
    if (iNeed <= 0)
    {
      return NULL;
    }
    if (0 == strncmp(ppcEnv[uIdx], "TERM=", 5u))
    {
      bHasTerm = DM_TRUE;
    }
    uChars += (size_t)iNeed;
  }
  if ((DM_TRUE == bEnsureTerm) && (DM_FALSE == bHasTerm))
  {
    uChars += ARRAY_SIZE(s_awTerm);
  }
  if (1u == uChars)
  {
    uChars = 2u;
  }
  pwBlock = (wchar_t *)dm_calloc_tag(uChars, sizeof(wchar_t), iMemTag);
  if (NULL == pwBlock)
  {
    return NULL;
  }
  for (uIdx = 0u; NULL != ppcEnv[uIdx]; uIdx++)
  {
    int iWrote = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, ppcEnv[uIdx], -1,
                                     pwBlock + uPos, (int)(uChars - uPos));
    if (iWrote <= 0)
    {
      dm_mem_zeroize(pwBlock, uChars * sizeof(wchar_t));
      dm_free_tag(pwBlock);
      return NULL;
    }
    uPos += (size_t)iWrote;
  }
  if ((DM_TRUE == bEnsureTerm) && (DM_FALSE == bHasTerm))
  {
    memcpy(pwBlock + uPos, s_awTerm, sizeof(s_awTerm));
    uPos += ARRAY_SIZE(s_awTerm);
  }
  pwBlock[uPos] = L'\0';
  *puBytesOut = uChars * sizeof(wchar_t);
  return pwBlock;
}

HANDLE dm__win_create_job(void)
{
  HANDLE hJob = CreateJobObjectW(NULL, NULL);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION stInfo;

  if (NULL == hJob)
  {
    return NULL;
  }
  memset(&stInfo, 0, sizeof(stInfo));
  stInfo.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (0 == SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &stInfo,
                                   (DWORD)sizeof(stInfo)))
  {
    (void)CloseHandle(hJob);
    return NULL;
  }
  return hJob;
}

int dm__win_create_overlapped_pipe(dm_out HANDLE *phInRead, dm_out HANDLE *phInWrite)
{
  SECURITY_ATTRIBUTES stSa;
  wchar_t awName[96];
  LONG lSeq = InterlockedIncrement(&g_lWinPipeSeq);
  HANDLE hWrite = INVALID_HANDLE_VALUE;
  HANDLE hRead = INVALID_HANDLE_VALUE;

  memset(&stSa, 0, sizeof(stSa));
  stSa.nLength = (DWORD)sizeof(stSa);
  stSa.bInheritHandle = FALSE;
  *phInRead = NULL;
  *phInWrite = NULL;

  (void)swprintf(awName, ARRAY_SIZE(awName), L"\\\\.\\pipe\\dm_proc_ext_%lu_%ld",
                 (unsigned long)GetCurrentProcessId(), (long)lSeq);
  hWrite = CreateNamedPipeW(
      awName, PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
      PIPE_TYPE_BYTE | PIPE_WAIT, 1u, DM__WIN_PIPE_BUF_BYTES, DM__WIN_PIPE_BUF_BYTES, 0u, &stSa);
  if (INVALID_HANDLE_VALUE == hWrite)
  {
    return DM_IO;
  }
  hRead = CreateFileW(awName, GENERIC_READ, 0u, &stSa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (INVALID_HANDLE_VALUE == hRead)
  {
    (void)CloseHandle(hWrite);
    return DM_IO;
  }
  *phInRead = hRead;
  *phInWrite = hWrite;
  return DM_OK;
}

int dm__win_pipe_read(dm_in HANDLE hOutRead, dm_out uint8 *pu8Buf, dm_in uint32 u32Cap,
                      dm_out uint32 *pu32ReadOut, dm_out bool_t *pbEofOut)
{
  DWORD dwAvail = 0u;
  DWORD dwGot = 0u;

  *pu32ReadOut = 0u;
  *pbEofOut = DM_FALSE;
  if (NULL == hOutRead)
  {
    *pbEofOut = DM_TRUE;
    return DM_OK;
  }
  if (0 == PeekNamedPipe(hOutRead, NULL, 0u, NULL, &dwAvail, NULL))
  {
    *pbEofOut = DM_TRUE;
    return DM_OK;
  }
  if (0u == dwAvail)
  {
    return DM_OK;
  }
  if (dwAvail > (DWORD)u32Cap)
  {
    dwAvail = (DWORD)u32Cap;
  }
  if (0 == ReadFile(hOutRead, pu8Buf, dwAvail, &dwGot, NULL))
  {
    *pbEofOut = DM_TRUE;
    return DM_OK;
  }
  *pu32ReadOut = (uint32)dwGot;
  return DM_OK;
}

static int dm__win_tx_poll(dm_io dm__win_tx_st *pstTx, dm_out bool_t *pbBusyOut)
{
  DWORD dwDone = 0u;

  *pbBusyOut = DM_FALSE;
  if (DM_FALSE == pstTx->bWritePending)
  {
    return DM_OK;
  }
  if (0 != GetOverlappedResult(pstTx->hInWrite, &pstTx->stWriteOv, &dwDone, FALSE))
  {
    pstTx->bWritePending = DM_FALSE;
    if (NULL != pstTx->pu8TxFlight)
    {
      dm_free_tag(pstTx->pu8TxFlight);
      pstTx->pu8TxFlight = NULL;
    }
    return DM_OK;
  }
  if (ERROR_IO_INCOMPLETE == GetLastError())
  {
    *pbBusyOut = DM_TRUE;
    return DM_OK;
  }
  pstTx->bWritePending = DM_FALSE;
  if (NULL != pstTx->pu8TxFlight)
  {
    dm_free_tag(pstTx->pu8TxFlight);
    pstTx->pu8TxFlight = NULL;
  }
  return DM_IO;
}

int dm__win_tx_write(dm_io dm__win_tx_st *pstTx, dm_in const uint8 *pu8Data, dm_in uint32 u32Len,
                     dm_out uint32 *pu32WrittenOut)
{
  bool_t bBusy = DM_FALSE;
  uint32 u32Chunk = 0u;
  DWORD dwWritten = 0u;
  int iRc = DM_OK;

  *pu32WrittenOut = 0u;
  if ((NULL == pstTx) || (NULL == pstTx->hInWrite) || (NULL == pstTx->hWriteEv))
  {
    return DM_IO;
  }
  iRc = dm__win_tx_poll(pstTx, &bBusy);
  if (DM_OK != iRc)
  {
    return iRc;
  }
  if (DM_TRUE == bBusy)
  {
    return DM_OK;
  }

  u32Chunk = (u32Len > DM__WIN_PIPE_BUF_BYTES) ? DM__WIN_PIPE_BUF_BYTES : u32Len;
  pstTx->pu8TxFlight = (uint8 *)dm_malloc_tag((size_t)u32Chunk, pstTx->iMemTag);
  if (NULL == pstTx->pu8TxFlight)
  {
    return DM_ALLOC;
  }
  memcpy(pstTx->pu8TxFlight, pu8Data, (size_t)u32Chunk);
  memset(&pstTx->stWriteOv, 0, sizeof(pstTx->stWriteOv));
  (void)ResetEvent(pstTx->hWriteEv);
  pstTx->stWriteOv.hEvent = pstTx->hWriteEv;

  if (0 != WriteFile(pstTx->hInWrite, pstTx->pu8TxFlight, (DWORD)u32Chunk, &dwWritten,
                     &pstTx->stWriteOv))
  {
    dm_free_tag(pstTx->pu8TxFlight);
    pstTx->pu8TxFlight = NULL;
    *pu32WrittenOut = (uint32)dwWritten;
    return DM_OK;
  }
  if (ERROR_IO_PENDING == GetLastError())
  {
    pstTx->bWritePending = DM_TRUE;
    *pu32WrittenOut = u32Chunk;
    return DM_OK;
  }
  dm_free_tag(pstTx->pu8TxFlight);
  pstTx->pu8TxFlight = NULL;
  return DM_IO;
}

void dm__win_tx_cancel_and_free(dm_io dm__win_tx_st *pstTx)
{
  if (NULL == pstTx)
  {
    return;
  }
  if ((DM_TRUE == pstTx->bWritePending) && (NULL != pstTx->hInWrite))
  {
    DWORD dwDone = 0u;
    (void)CancelIoEx(pstTx->hInWrite, &pstTx->stWriteOv);
    (void)GetOverlappedResult(pstTx->hInWrite, &pstTx->stWriteOv, &dwDone, TRUE);
    pstTx->bWritePending = DM_FALSE;
  }
  if (NULL != pstTx->pu8TxFlight)
  {
    dm_free_tag(pstTx->pu8TxFlight);
    pstTx->pu8TxFlight = NULL;
  }
  dm__win_close_handle(&pstTx->hInWrite);
  dm__win_close_handle(&pstTx->hWriteEv);
  return;
}

int dm__win_try_wait(dm_in HANDLE hProc, dm_io bool_t *pbExited, dm_out bool_t *pbExitedOut,
                     dm_out int *piExitCodeOut, dm_out int *piSigOut)
{
  DWORD dwExit = 0u;

  *pbExitedOut = DM_FALSE;
  *piExitCodeOut = 0;
  *piSigOut = 0;
  if (DM_TRUE == *pbExited)
  {
    *pbExitedOut = DM_TRUE;
    return DM_OK;
  }
  if (WAIT_OBJECT_0 == WaitForSingleObject(hProc, 0u))
  {
    *pbExited = DM_TRUE;
    *pbExitedOut = DM_TRUE;
    if (0 != GetExitCodeProcess(hProc, &dwExit))
    {
      *piExitCodeOut = (int)dwExit;
    }
  }
  return DM_OK;
}

void dm__plat_cancel_set(dm_io dm_proc_cancel_st *pstCancel)
{
  (void)InterlockedExchange((volatile LONG *)(void *)&pstCancel->u32Flag, 1L);
  return;
}

void dm__plat_cancel_reset(dm_io dm_proc_cancel_st *pstCancel)
{
  (void)InterlockedExchange((volatile LONG *)(void *)&pstCancel->u32Flag, 0L);
  return;
}

bool_t dm__plat_cancel_is_set(dm_in const dm_proc_cancel_st *pstCancel)
{
  return (0L != InterlockedCompareExchange((volatile LONG *)(uintptr_t)&pstCancel->u32Flag, 0L, 0L))
             ? DM_TRUE
             : DM_FALSE;
}

#else

typedef enum dm__win_common_stub
{
  DM__WIN_COMMON_STUB_UNUSED = 0
} dm__win_common_stub_et;

#endif /* _WIN32 */
