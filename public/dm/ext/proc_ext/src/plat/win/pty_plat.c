/**
 ******************************************************************************
 * @file    pty_plat.c
 * @brief   DM 跨平台交互式伪终端 PTY 的 Win32 ConPTY 平台实现（CreatePseudoConsole + JobObject）。
 ******************************************************************************
 */

#if defined(_WIN32)

#define DM_LOG_MOD "pty_plat"
#include "win_common.h"
#include <dm/pty.h>
#include <dm.h>
#include <dm/log.h>
#include <dm/mem.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stdio.h>
#include <string.h>
#include <wchar.h>

/* ============================ 常量与内部结构 ============================ */

#define DM__WIN_PTY_DEFAULT_SHELL L"powershell.exe"

typedef struct dm__win_pty
{
  HPCON hPc;
  HANDLE hProc;
  HANDLE hJob;
  HANDLE hOutRead;
  dm__win_tx_st stTx;
  DWORD dwPid;
  bool_t bExited;
} dm__win_pty_st;

/* ============================ 通用辅助 ============================ */

static wchar_t *dm__win_pty_build_cmdline(dm_in const dm_pty_opt_st *pstOpt)
{
  wchar_t *pwShell = NULL;
  wchar_t *pwCmd = NULL;

  if ((NULL != pstOpt->pcShell) && ('\0' != pstOpt->pcShell[0]))
  {
    pwShell = dm__win_utf8_to_wide(pstOpt->pcShell, DM_MEM_TAG_PTY);
    if (NULL == pwShell)
    {
      return NULL;
    }
    pwCmd = dm__win_build_cmdline(pwShell, pstOpt->ppcArgs, DM_MEM_TAG_PTY);
    dm_free_tag(pwShell);
    return pwCmd;
  }
  return dm__win_build_cmdline(DM__WIN_PTY_DEFAULT_SHELL, pstOpt->ppcArgs, DM_MEM_TAG_PTY);
}

static int dm__win_pty_launch(dm_io dm__win_pty_st *pstH, dm_in const dm_pty_opt_st *pstOpt,
                              dm_in wchar_t *pwCmd, dm_in wchar_t *pwCwd, dm_in wchar_t *pwEnv)
{
  SIZE_T uAttrSize = 0u;
  LPPROC_THREAD_ATTRIBUTE_LIST pAttr = NULL;
  STARTUPINFOEXW stSi;
  PROCESS_INFORMATION stPi;
  DWORD dwFlags = EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED;
  int iRc = DM_FAILD;

  (void)pstOpt;
  memset(&stSi, 0, sizeof(stSi));
  memset(&stPi, 0, sizeof(stPi));
  if (NULL != pwEnv)
  {
    dwFlags |= CREATE_UNICODE_ENVIRONMENT;
  }

  (void)InitializeProcThreadAttributeList(NULL, 1u, 0u, &uAttrSize);
  pAttr = (LPPROC_THREAD_ATTRIBUTE_LIST)dm_malloc_tag((size_t)uAttrSize, DM_MEM_TAG_PTY);
  if (NULL == pAttr)
  {
    return DM_ALLOC;
  }
  if (0 == InitializeProcThreadAttributeList(pAttr, 1u, 0u, &uAttrSize))
  {
    dm_free_tag(pAttr);
    return DM_IO;
  }
  if (0 == UpdateProcThreadAttribute(pAttr, 0u, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, pstH->hPc,
                                     sizeof(pstH->hPc), NULL, NULL))
  {
    DeleteProcThreadAttributeList(pAttr);
    dm_free_tag(pAttr);
    return DM_IO;
  }

  stSi.StartupInfo.cb = (DWORD)sizeof(stSi);
  /*
   * 必须显式设置 STARTF_USESTDHANDLES + NULL 三句柄，阻止 CreateProcessW 把
   * 宿主进程（如 Electron/SSH/无头守护）被重定向为 NUL/管道的 stdin 泄漏给 ConPTY 子进程，
   * 否则 powershell.exe / cmd.exe 启动即读到 EOF 并立刻 [code 0] 退出。
   */
  stSi.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  stSi.StartupInfo.hStdInput = NULL;
  stSi.StartupInfo.hStdOutput = NULL;
  stSi.StartupInfo.hStdError = NULL;
  stSi.lpAttributeList = pAttr;

  if (0 == CreateProcessW(NULL, pwCmd, NULL, NULL, FALSE, dwFlags, pwEnv, pwCwd, &stSi.StartupInfo,
                          &stPi))
  {
    DeleteProcThreadAttributeList(pAttr);
    dm_free_tag(pAttr);
    return DM_IO;
  }
  DeleteProcThreadAttributeList(pAttr);
  dm_free_tag(pAttr);

  pstH->hJob = dm__win_create_job();
  if ((NULL == pstH->hJob) || (0 == AssignProcessToJobObject(pstH->hJob, stPi.hProcess)))
  {
    (void)TerminateProcess(stPi.hProcess, DM__WIN_KILL_EXIT_CODE);
    (void)CloseHandle(stPi.hThread);
    (void)CloseHandle(stPi.hProcess);
    dm__win_close_handle(&pstH->hJob);
    iRc = DM_IO;
    return iRc;
  }
  (void)ResumeThread(stPi.hThread);
  (void)CloseHandle(stPi.hThread);
  pstH->hProc = stPi.hProcess;
  pstH->dwPid = stPi.dwProcessId;
  return DM_OK;
}

int dm__plat_pty_open(dm_in const dm_pty_opt_st *pstOpt, dm_in uint16 u16Cols, dm_in uint16 u16Rows,
                      dm_out void **ppvHandle, dm_out int *piPidOut)
{
  HANDLE hInRead = NULL;
  HANDLE hOutWrite = NULL;
  COORD stSize;
  wchar_t *pwCmd = NULL;
  wchar_t *pwCwd = NULL;
  wchar_t *pwEnv = NULL;
  size_t uEnvBytes = 0u;
  dm__win_pty_st *pstH = NULL;
  int iRc = DM_FAILD;

  *ppvHandle = NULL;
  *piPidOut = 0;

  pstH = (dm__win_pty_st *)dm_calloc_tag(1u, sizeof(dm__win_pty_st), DM_MEM_TAG_PTY);
  if (NULL == pstH)
  {
    return DM_ALLOC;
  }
  pwCmd = dm__win_pty_build_cmdline(pstOpt);
  if (NULL == pwCmd)
  {
    iRc = DM_ALLOC;
    goto cleanup;
  }
  if ((NULL != pstOpt->pcCwd) && ('\0' != pstOpt->pcCwd[0]))
  {
    pwCwd = dm__win_utf8_to_wide(pstOpt->pcCwd, DM_MEM_TAG_PTY);
    if (NULL == pwCwd)
    {
      iRc = DM_INVALID;
      goto cleanup;
    }
  }
  pwEnv = dm__win_build_env_block(pstOpt->ppcEnv, DM_TRUE, DM_MEM_TAG_PTY, &uEnvBytes);
  if (NULL == pwEnv)
  {
    iRc = DM_ALLOC;
    goto cleanup;
  }
  pstH->stTx.iMemTag = DM_MEM_TAG_PTY;
  pstH->stTx.hWriteEv = CreateEventW(NULL, TRUE, TRUE, NULL);
  if ((NULL == pstH->stTx.hWriteEv) ||
      (DM_OK != dm__win_create_overlapped_pipe(&hInRead, &pstH->stTx.hInWrite)) ||
      (0 == CreatePipe(&pstH->hOutRead, &hOutWrite, NULL, 0u)))
  {
    iRc = DM_IO;
    goto cleanup;
  }

  stSize.X = (SHORT)u16Cols;
  stSize.Y = (SHORT)u16Rows;
  if (FAILED(CreatePseudoConsole(stSize, hInRead, hOutWrite, 0u, &pstH->hPc)))
  {
    iRc = DM_IO;
    goto cleanup;
  }
  iRc = dm__win_pty_launch(pstH, pstOpt, pwCmd, pwCwd, pwEnv);
  if ((DM_OK != iRc) && ((NULL == pstOpt->pcShell) || ('\0' == pstOpt->pcShell[0])))
  {
    wchar_t awCmdFallback[] = L"cmd.exe";
    iRc = dm__win_pty_launch(pstH, pstOpt, awCmdFallback, pwCwd, pwEnv);
  }
  dm__win_close_handle(&hInRead);
  dm__win_close_handle(&hOutWrite);
  if (DM_OK != iRc)
  {
    goto cleanup;
  }

  *ppvHandle = pstH;
  *piPidOut = (int)pstH->dwPid;
  pstH = NULL;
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
  dm__win_close_handle(&hInRead);
  dm__win_close_handle(&hOutWrite);
  if (NULL != pstH)
  {
    if (NULL != pstH->hPc)
    {
      ClosePseudoConsole(pstH->hPc);
    }
    dm__win_close_handle(&pstH->stTx.hInWrite);
    dm__win_close_handle(&pstH->hOutRead);
    dm__win_close_handle(&pstH->stTx.hWriteEv);
    dm__win_close_handle(&pstH->hJob);
    dm__win_close_handle(&pstH->hProc);
    dm_free_tag(pstH);
  }
  return iRc;
}

int dm__plat_pty_read(dm_io void *pvHandle, dm_out uint8 *pu8Buf, dm_in uint32 u32Cap,
                      dm_out uint32 *pu32ReadOut, dm_out bool_t *pbEofOut)
{
  dm__win_pty_st *pstH = (dm__win_pty_st *)pvHandle;

  return dm__win_pipe_read((NULL != pstH) ? pstH->hOutRead : NULL, pu8Buf, u32Cap, pu32ReadOut,
                           pbEofOut);
}

int dm__plat_pty_write(dm_io void *pvHandle, dm_in const uint8 *pu8Data, dm_in uint32 u32Len,
                       dm_out uint32 *pu32WrittenOut)
{
  dm__win_pty_st *pstH = (dm__win_pty_st *)pvHandle;

  return dm__win_tx_write((NULL != pstH) ? &pstH->stTx : NULL, pu8Data, u32Len, pu32WrittenOut);
}

int dm__plat_pty_resize(dm_io void *pvHandle, dm_in uint16 u16Cols, dm_in uint16 u16Rows)
{
  dm__win_pty_st *pstH = (dm__win_pty_st *)pvHandle;
  COORD stSize;

  if ((NULL == pstH) || (NULL == pstH->hPc))
  {
    return DM_IO;
  }
  stSize.X = (SHORT)u16Cols;
  stSize.Y = (SHORT)u16Rows;
  if (FAILED(ResizePseudoConsole(pstH->hPc, stSize)))
  {
    return DM_IO;
  }
  return DM_OK;
}

int dm__plat_pty_try_wait(dm_io void *pvHandle, dm_out bool_t *pbExitedOut,
                          dm_out int *piExitCodeOut, dm_out int *piSigOut)
{
  dm__win_pty_st *pstH = (dm__win_pty_st *)pvHandle;

  if (NULL == pstH)
  {
    *pbExitedOut = DM_FALSE;
    *piExitCodeOut = 0;
    *piSigOut = 0;
    return DM_INVALID;
  }
  return dm__win_try_wait(pstH->hProc, &pstH->bExited, pbExitedOut, piExitCodeOut, piSigOut);
}

void dm__plat_pty_close(dm_io void *pvHandle)
{
  dm__win_pty_st *pstH = (dm__win_pty_st *)pvHandle;

  if (NULL == pstH)
  {
    return;
  }
  dm__win_tx_cancel_and_free(&pstH->stTx);
  /* Win10/11 ConPTY 铁律：必须先 ClosePseudoConsole 再关管道并等进程，严防 ConHost 死锁 */
  if (NULL != pstH->hPc)
  {
    ClosePseudoConsole(pstH->hPc);
    pstH->hPc = NULL;
  }
  if (NULL != pstH->hJob)
  {
    (void)TerminateJobObject(pstH->hJob, DM__WIN_KILL_EXIT_CODE);
  }
  dm__win_close_handle(&pstH->hOutRead);
  if ((DM_FALSE == pstH->bExited) && (NULL != pstH->hProc))
  {
    (void)WaitForSingleObject(pstH->hProc, 1000u);
    pstH->bExited = DM_TRUE;
  }
  dm__win_close_handle(&pstH->hJob);
  dm__win_close_handle(&pstH->hProc);
  dm_free_tag(pstH);
  return;
}

#else

typedef enum dm__win_pty_stub
{
  DM__WIN_PTY_STUB_UNUSED = 0
} dm__win_pty_stub_et;

#endif /* _WIN32 */
