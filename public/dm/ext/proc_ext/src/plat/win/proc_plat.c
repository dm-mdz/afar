/**
 ******************************************************************************
 * @file    proc_plat.c
 * @brief   DM 高级子进程扩展 Win32 平台实现（CREATE_NO_WINDOW、句柄白名单、JobObject 整树强杀）。
 ******************************************************************************
 */

#if defined(_WIN32)

#define DM_LOG_MOD "proc_plat"
#include "win_common.h"
#include <dm/proc_ext.h>
#include <dm.h>
#include <dm/log.h>
#include <dm/mem.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <stdio.h>
#include <string.h>
#include <wchar.h>

/* ============================ 常量与内部结构 ============================ */

#define DM__WIN_NS_PER_MS 1000000ull
#define DM__WIN_FILETIME_EPOCH_DIFF 116444736000000000ull
#define DM__WIN_POLL_SLICE_MS 10u
#define DM__WIN_MAX_KILL_DEPTH 8u

typedef struct dm__win_proc
{
  HANDLE hProc;
  HANDLE hJob;
  HANDLE hOutRead;
  dm__win_tx_st stTx;
  DWORD dwPid;
  bool_t bExited;
} dm__win_proc_st;

typedef struct dm__win_drain_ctx
{
  char *pcOut;
  size_t uSaveCap;
  size_t uOutLen;
  bool_t bTruncated;
} dm__win_drain_ctx_st;

/* ============================ 通用 Win32 辅助 ============================ */

static uint64 dm__win_now_ms(void)
{
  return dm_hrtime() / DM__WIN_NS_PER_MS;
}

/* ============================ 进程拉起（白名单隔离 + Job） ============================ */

typedef struct dm__win_pipes
{
  HANDLE hInRead;
  HANDLE hInWrite;
  HANDLE hOutRead;
  HANDLE hOutWrite;
  HANDLE hErrWrite;
} dm__win_pipes_st;

static void dm__win_pipes_close_all(dm_io dm__win_pipes_st *pstP)
{
  if ((NULL != pstP->hErrWrite) && (pstP->hErrWrite != pstP->hOutWrite))
  {
    dm__win_close_handle(&pstP->hErrWrite);
  }
  pstP->hErrWrite = NULL;
  dm__win_close_handle(&pstP->hInRead);
  dm__win_close_handle(&pstP->hInWrite);
  dm__win_close_handle(&pstP->hOutRead);
  dm__win_close_handle(&pstP->hOutWrite);
  return;
}

static int dm__win_pipes_setup(dm_in const dm_proc_opt_st *pstOpt, dm_in bool_t bWithStdin,
                               dm_out dm__win_pipes_st *pstP, dm_out HANDLE ahAllow[3],
                               dm_out DWORD *pdwAllowCnt)
{
  SECURITY_ATTRIBUTES stSa;
  DWORD dwCnt = 0u;

  memset(pstP, 0, sizeof(*pstP));
  memset(&stSa, 0, sizeof(stSa));
  stSa.nLength = (DWORD)sizeof(stSa);
  stSa.bInheritHandle = FALSE;

  if (DM_TRUE == bWithStdin)
  {
    if (DM_OK != dm__win_create_overlapped_pipe(&pstP->hInRead, &pstP->hInWrite))
    {
      return DM_IO;
    }
  }
  else
  {
    pstP->hInRead = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &stSa,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (INVALID_HANDLE_VALUE == pstP->hInRead)
    {
      pstP->hInRead = NULL;
      return DM_IO;
    }
  }
  if (0 == CreatePipe(&pstP->hOutRead, &pstP->hOutWrite, &stSa, 0u))
  {
    dm__win_pipes_close_all(pstP);
    return DM_IO;
  }
  if (DM_TRUE == pstOpt->bMergeStderr)
  {
    pstP->hErrWrite = pstP->hOutWrite;
  }
  else
  {
    pstP->hErrWrite = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &stSa,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (INVALID_HANDLE_VALUE == pstP->hErrWrite)
    {
      pstP->hErrWrite = NULL;
      dm__win_pipes_close_all(pstP);
      return DM_IO;
    }
  }

  (void)SetHandleInformation(pstP->hInRead, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
  (void)SetHandleInformation(pstP->hOutWrite, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
  ahAllow[dwCnt++] = pstP->hInRead;
  ahAllow[dwCnt++] = pstP->hOutWrite;
  if (pstP->hErrWrite != pstP->hOutWrite)
  {
    (void)SetHandleInformation(pstP->hErrWrite, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    ahAllow[dwCnt++] = pstP->hErrWrite;
  }
  *pdwAllowCnt = dwCnt;
  return DM_OK;
}

static int dm__win_create_proc_in_job(dm_in const wchar_t *pwExe, dm_io wchar_t *pwCmd,
                                      dm_in wchar_t *pwEnv, dm_in const wchar_t *pwCwd,
                                      dm_in DWORD dwFlags, dm_in const dm__win_pipes_st *pstP,
                                      dm_in HANDLE ahAllow[3], dm_in DWORD dwAllowCnt,
                                      dm_out dm__win_proc_st *pstOut)
{
  SIZE_T uAttrSize = 0u;
  LPPROC_THREAD_ATTRIBUTE_LIST pAttr = NULL;
  STARTUPINFOEXW stSi;
  PROCESS_INFORMATION stPi;
  HANDLE hJob = NULL;
  int iRc = DM_FAILD;

  memset(&stSi, 0, sizeof(stSi));
  memset(&stPi, 0, sizeof(stPi));
  (void)InitializeProcThreadAttributeList(NULL, 1u, 0u, &uAttrSize);
  pAttr = (LPPROC_THREAD_ATTRIBUTE_LIST)dm_malloc_tag((size_t)uAttrSize, DM_MEM_TAG_PROC_EXT);
  if (NULL == pAttr)
  {
    return DM_ALLOC;
  }
  if (0 == InitializeProcThreadAttributeList(pAttr, 1u, 0u, &uAttrSize))
  {
    dm_free_tag(pAttr);
    return DM_IO;
  }
  if (0 == UpdateProcThreadAttribute(pAttr, 0u, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, ahAllow,
                                     (SIZE_T)(dwAllowCnt * sizeof(HANDLE)), NULL, NULL))
  {
    DeleteProcThreadAttributeList(pAttr);
    dm_free_tag(pAttr);
    return DM_IO;
  }

  stSi.StartupInfo.cb = (DWORD)sizeof(stSi);
  stSi.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  stSi.StartupInfo.hStdInput = pstP->hInRead;
  stSi.StartupInfo.hStdOutput = pstP->hOutWrite;
  stSi.StartupInfo.hStdError = pstP->hErrWrite;
  stSi.lpAttributeList = pAttr;

  hJob = dm__win_create_job();
  if (NULL == hJob)
  {
    DeleteProcThreadAttributeList(pAttr);
    dm_free_tag(pAttr);
    return DM_IO;
  }

  if (0 == CreateProcessW(pwExe, pwCmd, NULL, NULL, TRUE, dwFlags, pwEnv, pwCwd, &stSi.StartupInfo,
                          &stPi))
  {
    DWORD dwErr = GetLastError();
    DeleteProcThreadAttributeList(pAttr);
    dm_free_tag(pAttr);
    dm__win_close_handle(&hJob);
    return dm__win_map_err(dwErr);
  }
  DeleteProcThreadAttributeList(pAttr);
  dm_free_tag(pAttr);

  if (0 == AssignProcessToJobObject(hJob, stPi.hProcess))
  {
    (void)TerminateProcess(stPi.hProcess, DM__WIN_KILL_EXIT_CODE);
    (void)CloseHandle(stPi.hThread);
    (void)CloseHandle(stPi.hProcess);
    dm__win_close_handle(&hJob);
    iRc = DM_IO;
    return iRc;
  }
  (void)ResumeThread(stPi.hThread);
  (void)CloseHandle(stPi.hThread);

  pstOut->hProc = stPi.hProcess;
  pstOut->hJob = hJob;
  pstOut->dwPid = stPi.dwProcessId;
  pstOut->bExited = DM_FALSE;
  return DM_OK;
}

static int dm__win_spawn_common(dm_in const dm_proc_opt_st *pstOpt, dm_in bool_t bWithStdin,
                                dm_out dm__win_proc_st *pstOut)
{
  dm__win_pipes_st stPipes;
  HANDLE ahAllow[3];
  DWORD dwAllowCnt = 0u;
  wchar_t *pwExe = NULL;
  wchar_t *pwCmd = NULL;
  wchar_t *pwCwd = NULL;
  wchar_t *pwEnv = NULL;
  size_t uEnvBytes = 0u;
  DWORD dwFlags = EXTENDED_STARTUPINFO_PRESENT | CREATE_NEW_PROCESS_GROUP | CREATE_SUSPENDED;
  int iRc = DM_FAILD;

  memset(pstOut, 0, sizeof(*pstOut));
  memset(&stPipes, 0, sizeof(stPipes));

  pwExe = dm__win_utf8_to_wide(pstOpt->pcExe, DM_MEM_TAG_PROC_EXT);
  if (NULL == pwExe)
  {
    return DM_INVALID;
  }
  pwCmd = dm__win_build_cmdline(pwExe, pstOpt->ppcArgs, DM_MEM_TAG_PROC_EXT);
  if (NULL == pwCmd)
  {
    iRc = DM_ALLOC;
    goto cleanup;
  }
  if ((NULL != pstOpt->pcCwd) && ('\0' != pstOpt->pcCwd[0]))
  {
    pwCwd = dm__win_utf8_to_wide(pstOpt->pcCwd, DM_MEM_TAG_PROC_EXT);
    if (NULL == pwCwd)
    {
      iRc = DM_INVALID;
      goto cleanup;
    }
  }
  pwEnv = dm__win_build_env_block(pstOpt->ppcEnv, DM_FALSE, DM_MEM_TAG_PROC_EXT, &uEnvBytes);
  if (NULL == pwEnv)
  {
    iRc = DM_ALLOC;
    goto cleanup;
  }
  dwFlags |= CREATE_UNICODE_ENVIRONMENT;
  if (DM_TRUE == pstOpt->bHideWindow)
  {
    dwFlags |= CREATE_NO_WINDOW;
  }

  iRc = dm__win_pipes_setup(pstOpt, bWithStdin, &stPipes, ahAllow, &dwAllowCnt);
  if (DM_OK != iRc)
  {
    goto cleanup;
  }
  pstOut->stTx.iMemTag = DM_MEM_TAG_PROC_EXT;
  if (DM_TRUE == bWithStdin)
  {
    pstOut->stTx.hWriteEv = CreateEventW(NULL, TRUE, TRUE, NULL);
    if (NULL == pstOut->stTx.hWriteEv)
    {
      iRc = DM_IO;
      goto cleanup;
    }
  }
  iRc = dm__win_create_proc_in_job(pwExe, pwCmd, pwEnv, pwCwd, dwFlags, &stPipes, ahAllow,
                                   dwAllowCnt, pstOut);
  if (DM_OK != iRc)
  {
    dm__win_close_handle(&pstOut->stTx.hWriteEv);
    goto cleanup;
  }
  pstOut->stTx.hInWrite = stPipes.hInWrite;
  pstOut->hOutRead = stPipes.hOutRead;
  stPipes.hInWrite = NULL;
  stPipes.hOutRead = NULL;
  iRc = DM_OK;

cleanup:
  if (NULL != pwEnv)
  {
    dm_mem_zeroize(pwEnv, uEnvBytes);
    dm_free_tag(pwEnv);
  }
  if (NULL != pwCwd)
  {
    dm_free_tag(pwCwd);
  }
  if (NULL != pwCmd)
  {
    dm_free_tag(pwCmd);
  }
  if (NULL != pwExe)
  {
    dm_free_tag(pwExe);
  }
  dm__win_pipes_close_all(&stPipes);
  return iRc;
}

/* ============================ 进程探测与整树强杀 ============================ */

bool_t dm__plat_proc_is_alive(dm_in int iPid)
{
  HANDLE hProc = NULL;
  DWORD dwExit = 0u;

  if (iPid <= 0)
  {
    return DM_FALSE;
  }
  hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)iPid);
  if (NULL == hProc)
  {
    return (ERROR_ACCESS_DENIED == GetLastError()) ? DM_TRUE : DM_FALSE;
  }
  if (0 == GetExitCodeProcess(hProc, &dwExit))
  {
    (void)CloseHandle(hProc);
    return DM_FALSE;
  }
  (void)CloseHandle(hProc);
  return (STILL_ACTIVE == dwExit) ? DM_TRUE : DM_FALSE;
}

int dm__plat_proc_start_ms(dm_in int iPid, dm_out uint64 *pu64StartMsOut)
{
  HANDLE hProc = NULL;
  FILETIME stCreate;
  FILETIME stExit;
  FILETIME stKernel;
  FILETIME stUser;
  ULARGE_INTEGER uli;

  hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)iPid);
  if (NULL == hProc)
  {
    DWORD dwErr = GetLastError();
    return (ERROR_ACCESS_DENIED == dwErr) ? DM_PERM : DM_NOT_FOUND;
  }
  if (0 == GetProcessTimes(hProc, &stCreate, &stExit, &stKernel, &stUser))
  {
    (void)CloseHandle(hProc);
    return DM_IO;
  }
  (void)CloseHandle(hProc);
  uli.LowPart = stCreate.dwLowDateTime;
  uli.HighPart = stCreate.dwHighDateTime;
  if (uli.QuadPart <= DM__WIN_FILETIME_EPOCH_DIFF)
  {
    *pu64StartMsOut = 1u;
    return DM_OK;
  }
  *pu64StartMsOut = (uint64)((uli.QuadPart - DM__WIN_FILETIME_EPOCH_DIFF) / 10000ull);
  if (0u == *pu64StartMsOut)
  {
    *pu64StartMsOut = 1u;
  }
  return DM_OK;
}

static void dm__win_kill_children(dm_in DWORD dwParentPid, dm_in uint32 u32Depth)
{
  HANDLE hSnap = INVALID_HANDLE_VALUE;
  PROCESSENTRY32W stPe;

  if (u32Depth >= DM__WIN_MAX_KILL_DEPTH)
  {
    return;
  }
  hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0u);
  if (INVALID_HANDLE_VALUE == hSnap)
  {
    return;
  }
  memset(&stPe, 0, sizeof(stPe));
  stPe.dwSize = (DWORD)sizeof(stPe);
  if (0 != Process32FirstW(hSnap, &stPe))
  {
    do
    {
      if ((stPe.th32ParentProcessID == dwParentPid) &&
          (stPe.th32ProcessID != GetCurrentProcessId()))
      {
        HANDLE hChild = NULL;
        dm__win_kill_children(stPe.th32ProcessID, u32Depth + 1u);
        hChild = OpenProcess(PROCESS_TERMINATE, FALSE, stPe.th32ProcessID);
        if (NULL != hChild)
        {
          (void)TerminateProcess(hChild, DM__WIN_KILL_EXIT_CODE);
          (void)CloseHandle(hChild);
        }
      }
    } while (0 != Process32NextW(hSnap, &stPe));
  }
  (void)CloseHandle(hSnap);
  return;
}

int dm__plat_proc_kill_tree(dm_in int iPid)
{
  DWORD dwPid = (DWORD)iPid;
  HANDLE hProc = NULL;

  if ((iPid <= 0) || (dwPid == GetCurrentProcessId()))
  {
    return DM_INVALID;
  }
  dm__win_kill_children(dwPid, 0u);
  hProc = OpenProcess(PROCESS_TERMINATE, FALSE, dwPid);
  if (NULL == hProc)
  {
    DWORD dwErr = GetLastError();
    return (ERROR_ACCESS_DENIED == dwErr) ? DM_PERM : DM_NOT_FOUND;
  }
  (void)TerminateProcess(hProc, DM__WIN_KILL_EXIT_CODE);
  (void)CloseHandle(hProc);
  return DM_OK;
}

/* ============================ 短命令与异步接口 ============================ */

static bool_t dm__win_drain_pipe(dm_in HANDLE hRead, dm_io dm__win_drain_ctx_st *pstCtx,
                                 dm_out bool_t *pbGotBytes)
{
  uint8 au8Buf[DM_PROC_READ_CHUNK_BYTES];

  *pbGotBytes = DM_FALSE;
  for (;;)
  {
    DWORD dwAvail = 0u;
    DWORD dwGot = 0u;

    if (0 == PeekNamedPipe(hRead, NULL, 0u, NULL, &dwAvail, NULL))
    {
      return DM_TRUE; /* 写端已关闭 */
    }
    if (0u == dwAvail)
    {
      return DM_FALSE;
    }
    if (dwAvail > (DWORD)sizeof(au8Buf))
    {
      dwAvail = (DWORD)sizeof(au8Buf);
    }
    if ((0 == ReadFile(hRead, au8Buf, dwAvail, &dwGot, NULL)) || (0u == dwGot))
    {
      return DM_TRUE;
    }
    *pbGotBytes = DM_TRUE;
    if ((NULL != pstCtx->pcOut) && (pstCtx->uOutLen < pstCtx->uSaveCap))
    {
      size_t uAvail = pstCtx->uSaveCap - pstCtx->uOutLen;
      size_t uCopy = ((size_t)dwGot < uAvail) ? (size_t)dwGot : uAvail;
      memcpy(pstCtx->pcOut + pstCtx->uOutLen, au8Buf, uCopy);
      pstCtx->uOutLen += uCopy;
      if ((size_t)dwGot > uCopy)
      {
        pstCtx->bTruncated = DM_TRUE;
      }
    }
    else
    {
      pstCtx->bTruncated = DM_TRUE;
    }
  }
}

static void dm__win_kill_job_and_wait(dm_in HANDLE hJob, dm_in HANDLE hProc, dm_out int *piExitCode)
{
  (void)TerminateJobObject(hJob, DM__WIN_KILL_EXIT_CODE);
  (void)WaitForSingleObject(hProc, 500u);
  *piExitCode = (int)DM__WIN_KILL_EXIT_CODE;
  return;
}

int dm__plat_proc_run_isolated(dm_in const dm_proc_opt_st *pstOpt, dm_out char *pcOut,
                               dm_in size_t uCap, dm_out size_t *puOutLen,
                               dm_out dm_proc_res_st *pstRes)
{
  dm__win_proc_st stProc;
  dm__win_drain_ctx_st stDrain;
  uint64 u64StartMs = 0u;
  uint64 u64LastOutMs = 0u;
  int iRc = DM_FAILD;
  int iRetRc = DM_OK;

  memset(&stDrain, 0, sizeof(stDrain));
  stDrain.pcOut = pcOut;
  stDrain.uSaveCap =
      (uCap < (size_t)pstOpt->u32MaxOutBytes) ? uCap : (size_t)pstOpt->u32MaxOutBytes;

  iRc = dm__win_spawn_common(pstOpt, DM_FALSE, &stProc);
  if (DM_OK != iRc)
  {
    return iRc;
  }

  u64StartMs = dm__win_now_ms();
  u64LastOutMs = u64StartMs;

  for (;;)
  {
    bool_t bGot = DM_FALSE;
    bool_t bEof = dm__win_drain_pipe(stProc.hOutRead, &stDrain, &bGot);
    DWORD dwWait = 0u;
    uint64 u64Now = 0u;

    if (DM_TRUE == bGot)
    {
      u64LastOutMs = dm__win_now_ms();
    }
    if (DM_TRUE == dm_proc_cancel_is_set(pstOpt->pstCancel))
    {
      dm__win_kill_job_and_wait(stProc.hJob, stProc.hProc, &pstRes->iExitCode);
      pstRes->bCancelled = DM_TRUE;
      iRetRc = DM_CANCELLED;
      break;
    }

    dwWait = WaitForSingleObject(stProc.hProc, (DM_TRUE == bGot) ? 0u : DM__WIN_POLL_SLICE_MS);
    if (WAIT_OBJECT_0 == dwWait)
    {
      DWORD dwExit = 0u;
      (void)GetExitCodeProcess(stProc.hProc, &dwExit);
      pstRes->iExitCode = (int)dwExit;
      if (DM_FALSE == bEof)
      {
        bEof = dm__win_drain_pipe(stProc.hOutRead, &stDrain, &bGot);
      }
      if (DM_FALSE == bEof)
      {
        (void)TerminateJobObject(stProc.hJob, DM__WIN_KILL_EXIT_CODE);
        pstRes->bGrandchildReaped = DM_TRUE;
      }
      break;
    }

    if (DM_TRUE == dm_proc_cancel_is_set(pstOpt->pstCancel))
    {
      dm__win_kill_job_and_wait(stProc.hJob, stProc.hProc, &pstRes->iExitCode);
      pstRes->bCancelled = DM_TRUE;
      iRetRc = DM_CANCELLED;
      break;
    }

    u64Now = dm__win_now_ms();
    if ((pstOpt->u32SilenceMs > 0u) && ((u64Now - u64LastOutMs) >= (uint64)pstOpt->u32SilenceMs))
    {
      dm__win_kill_job_and_wait(stProc.hJob, stProc.hProc, &pstRes->iExitCode);
      pstRes->bSilenceKilled = DM_TRUE;
      break;
    }
    if ((u64Now - u64StartMs) >= (uint64)pstOpt->u32TimeoutMs)
    {
      dm__win_kill_job_and_wait(stProc.hJob, stProc.hProc, &pstRes->iExitCode);
      pstRes->bTimedOut = DM_TRUE;
      break;
    }
  }

  dm__win_close_handle(&stProc.hOutRead);
  dm__win_close_handle(&stProc.hJob);
  dm__win_close_handle(&stProc.hProc);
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

int dm__plat_proc_spawn(dm_in const dm_proc_opt_st *pstOpt, dm_out void **ppvHandle,
                        dm_out int *piPidOut)
{
  dm__win_proc_st *pstH = NULL;
  int iRc = DM_FAILD;

  pstH = (dm__win_proc_st *)dm_calloc_tag(1u, sizeof(dm__win_proc_st), DM_MEM_TAG_PROC_EXT);
  if (NULL == pstH)
  {
    return DM_ALLOC;
  }
  iRc = dm__win_spawn_common(pstOpt, DM_TRUE, pstH);
  if (DM_OK != iRc)
  {
    dm_free_tag(pstH);
    return iRc;
  }
  *ppvHandle = pstH;
  *piPidOut = (int)pstH->dwPid;
  return DM_OK;
}

int dm__plat_proc_read(dm_io void *pvHandle, dm_out uint8 *pu8Buf, dm_in uint32 u32Cap,
                       dm_out uint32 *pu32ReadOut, dm_out bool_t *pbEofOut)
{
  dm__win_proc_st *pstH = (dm__win_proc_st *)pvHandle;

  return dm__win_pipe_read((NULL != pstH) ? pstH->hOutRead : NULL, pu8Buf, u32Cap, pu32ReadOut,
                           pbEofOut);
}

int dm__plat_proc_write(dm_io void *pvHandle, dm_in const uint8 *pu8Data, dm_in uint32 u32Len,
                        dm_out uint32 *pu32WrittenOut)
{
  dm__win_proc_st *pstH = (dm__win_proc_st *)pvHandle;

  return dm__win_tx_write((NULL != pstH) ? &pstH->stTx : NULL, pu8Data, u32Len, pu32WrittenOut);
}

int dm__plat_proc_try_wait(dm_io void *pvHandle, dm_out bool_t *pbExitedOut,
                           dm_out int *piExitCodeOut, dm_out int *piSigOut)
{
  dm__win_proc_st *pstH = (dm__win_proc_st *)pvHandle;

  if (NULL == pstH)
  {
    *pbExitedOut = DM_FALSE;
    *piExitCodeOut = 0;
    *piSigOut = 0;
    return DM_INVALID;
  }
  return dm__win_try_wait(pstH->hProc, &pstH->bExited, pbExitedOut, piExitCodeOut, piSigOut);
}

int dm__plat_proc_term(dm_io void *pvHandle)
{
  dm__win_proc_st *pstH = (dm__win_proc_st *)pvHandle;

  if (NULL == pstH)
  {
    return DM_INVALID;
  }
  if (DM_FALSE == pstH->bExited)
  {
    (void)GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, pstH->dwPid);
  }
  return DM_OK;
}

int dm__plat_proc_kill(dm_io void *pvHandle)
{
  dm__win_proc_st *pstH = (dm__win_proc_st *)pvHandle;

  if (NULL == pstH)
  {
    return DM_INVALID;
  }
  if ((DM_FALSE == pstH->bExited) && (NULL != pstH->hJob))
  {
    (void)TerminateJobObject(pstH->hJob, DM__WIN_KILL_EXIT_CODE);
  }
  return DM_OK;
}

void dm__plat_proc_close(dm_io void *pvHandle)
{
  dm__win_proc_st *pstH = (dm__win_proc_st *)pvHandle;

  if (NULL == pstH)
  {
    return;
  }
  dm__win_tx_cancel_and_free(&pstH->stTx);
  if (NULL != pstH->hJob)
  {
    (void)TerminateJobObject(pstH->hJob, DM__WIN_KILL_EXIT_CODE);
  }
  if ((DM_FALSE == pstH->bExited) && (NULL != pstH->hProc))
  {
    (void)WaitForSingleObject(pstH->hProc, 1000u);
    pstH->bExited = DM_TRUE;
  }
  dm__win_close_handle(&pstH->hOutRead);
  dm__win_close_handle(&pstH->hJob);
  dm__win_close_handle(&pstH->hProc);
  dm_free_tag(pstH);
  return;
}

#else

typedef enum dm__win_proc_stub
{
  DM__WIN_PROC_STUB_UNUSED = 0
} dm__win_proc_stub_et;

#endif /* _WIN32 */
