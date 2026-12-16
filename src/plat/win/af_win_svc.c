/**
 ******************************************************************************
 * @file    af_win_svc.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows LocalSystem SCM 系统服务（AfarService）、Session-N 托管与 UAC/锁屏支持（AF-018）。
 ******************************************************************************
 */

#include "af_win_int.h"

#include <shlobj.h>
#include <userenv.h>
#include <wtsapi32.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AF_WIN_SVC_NAME       L"AfarService"
#define AF_WIN_SVC_DISP_NAME  L"Afar Remote Display Service"
#define AF_WIN_SVC_DESC       L"Provides persistent remote display streaming and UAC/Lockscreen input support for Afar."
#define AF_WIN_SVC_REG_KEY    L"SOFTWARE\\Afar"
#define AF_WIN_SVC_REG_VAL    L"DataDir"
#define AF_WIN_SVC_NO_SESSION 0xFFFFFFFFu
#define AF_WIN_SVC_STABLE_MS  30000ULL

typedef enum af_win_svc_act { AF_WIN_SVC_ACT_NONE = 0, AF_WIN_SVC_ACT_INSTALL, AF_WIN_SVC_ACT_UNINSTALL,
  AF_WIN_SVC_ACT_START, AF_WIN_SVC_ACT_STOP, AF_WIN_SVC_ACT_STATUS, AF_WIN_SVC_ACT_RUN } af_win_svc_act_et;

typedef struct af_win_svc_child
{
  HANDLE hProcess;
  HANDLE hJob;
  HANDLE hStopEv;
  uint32 u32SessionId;
  DWORD dwPid;
  uint64 u64StartMs;
  bool_t bActive;
} af_win_svc_child_st;

typedef struct af_win_svc_ops
{
  uint32 (*pfGetActiveSession)(dm_io void *pvCtx);
  int (*pfQueryUserDataDir)(dm_in uint32 u32SessionId, dm_out char *pcOut, dm_in size_t uCap, dm_io void *pvCtx);
  int (*pfReadRegDataDir)(dm_out char *pcOut, dm_in size_t uCap, dm_io void *pvCtx);
  int (*pfWriteRegDataDir)(dm_in const char *pcDir, dm_io void *pvCtx);
  int (*pfGetProgramDataDir)(dm_out char *pcOut, dm_in size_t uCap, dm_io void *pvCtx);
  int (*pfSpawnChild)(dm_in uint32 u32SessionId, dm_in const char *pcDataDir, dm_out af_win_svc_child_st *pstChild, dm_io void *pvCtx);
  void (*pfStopChild)(dm_io af_win_svc_child_st *pstChild, dm_in uint32 u32WaitMs, dm_io void *pvCtx);
  int (*pfWaitEvents)(dm_in HANDLE hStopEv, dm_in HANDLE hWakeEv, dm_in HANDLE hChildProc, dm_in uint32 u32TimeoutMs, dm_io void *pvCtx);
  uint64 (*pfNowMs)(dm_io void *pvCtx);
  void *pvCtx;
} af_win_svc_ops_st;

static _Atomic uintptr_t g_uSvcStopEvent = 0u;
static af_win_svc_ops_st g_stSvcOps;
static SERVICE_STATUS_HANDLE g_hSvcStatus = NULL;
static SERVICE_STATUS g_stSvcStatus;
static SRWLOCK g_stSvcEvLock = SRWLOCK_INIT;
static HANDLE g_hSvcStopEv = NULL;
static HANDLE g_hSvcWakeEv = NULL;
static char g_acSvcRunDataDir[AF_PATH_MAX];

void af_win_svc_set_stop_event(dm_in uintptr_t uHandle) { atomic_store_explicit(&g_uSvcStopEvent, uHandle, memory_order_release); }
HANDLE af_win_svc_stop_event(void) { return (HANDLE)atomic_load_explicit(&g_uSvcStopEvent, memory_order_acquire); }

void af_win_svc_set_ops(dm_in const af_win_svc_ops_st *pstOps)
{
  if (NULL == pstOps) { memset(&g_stSvcOps, 0, sizeof(g_stSvcOps)); }
  else { g_stSvcOps = *pstOps; }
}

uint32 af_win_svc_backoff_ms(dm_in uint32 u32CrashCount)
{
  if (0u == u32CrashCount) { return 0u; }
  if (1u == u32CrashCount) { return 1000u; }
  if (2u == u32CrashCount) { return 2000u; }
  return 5000u;
}

/* ============================ CLI 解析、命令拼接与数据目录 ============================ */

int af_win_svc_parse_args(dm_in int argc, dm_in char **argv, dm_out int *piAction,
                          dm_out char *pcDataDir, dm_in size_t uCap)
{
  static const char *const apcActs[6] = {"install", "uninstall", "start", "stop", "status", "run"};
  int iAct = AF_WIN_SVC_ACT_NONE;
  int i = 0;

  if ((NULL == piAction) || (NULL == pcDataDir) || (0u == uCap)) { return DM_INVALID; }
  *piAction = AF_WIN_SVC_ACT_NONE;
  pcDataDir[0] = '\0';
  if ((argc < 1) || (NULL == argv) || (NULL == argv[0])) { return DM_INVALID; }
  for (i = 0; i < 6; i++)
  {
    if (0 == strcmp(argv[0], apcActs[i])) { iAct = i + 1; break; }
  }
  if (AF_WIN_SVC_ACT_NONE == iAct) { return DM_INVALID; }
  for (i = 1; i < argc; i++)
  {
    if (NULL == argv[i]) { return DM_INVALID; }
    if (0 == strcmp(argv[i], "--data-dir"))
    {
      if (((i + 1) >= argc) || (NULL == argv[i + 1]) || ('\0' == argv[i + 1][0])) { return DM_INVALID; }
      snprintf(pcDataDir, uCap, "%s", argv[++i]);
    }
    else if (0 == strncmp(argv[i], "--data-dir=", 11u))
    {
      if ('\0' == argv[i][11]) { return DM_INVALID; }
      snprintf(pcDataDir, uCap, "%s", argv[i] + 11u);
    }
    else { return DM_INVALID; }
  }
  *piAction = iAct;
  return DM_SUCCESS;
}

static void af__svc_sanitize_path(dm_in const char *pcIn, dm_out char *pcOut, dm_in size_t uCap)
{
  size_t uLen = 0u;
  if ((NULL == pcOut) || (0u == uCap)) { return; }
  if (NULL == pcIn) { pcOut[0] = '\0'; return; }
  snprintf(pcOut, uCap, "%s", pcIn);
  uLen = strlen(pcOut);
  while ((uLen > 1u) && (('\\' == pcOut[uLen - 1u]) || ('/' == pcOut[uLen - 1u])))
  {
    if ((3u == uLen) && (':' == pcOut[1])) { break; }
    pcOut[--uLen] = '\0';
  }
  if ((uLen > 0u) && ('\\' == pcOut[uLen - 1u]) && ((uLen + 1u) < uCap))
  {
    pcOut[uLen] = '\\';
    pcOut[uLen + 1u] = '\0';
  }
}

int af_win_svc_format_child_cmd(dm_in const char *pcExe, dm_in const char *pcDataDir,
                                dm_in uintptr_t uStopHandle, dm_out wchar_t *pwcOut, dm_in size_t uCap)
{
  char acExe[AF_PATH_MAX];
  char acDir[AF_PATH_MAX];
  char acCmd[2560];
  int iN = 0;

  if ((NULL == pcExe) || ('\0' == pcExe[0]) || (NULL == pcDataDir) || ('\0' == pcDataDir[0]) ||
      (NULL == pwcOut) || (0u == uCap))
  {
    return DM_INVALID;
  }
  af__svc_sanitize_path(pcExe, acExe, sizeof(acExe));
  af__svc_sanitize_path(pcDataDir, acDir, sizeof(acDir));
  iN = snprintf(acCmd, sizeof(acCmd),
                "\"%s\" run --service-child --data-dir \"%s\" --stop-event %llu",
                acExe, acDir, (unsigned long long)uStopHandle);
  if ((iN <= 0) || ((size_t)iN >= sizeof(acCmd))) { return AF_ERR_TOO_BIG; }
  return af_win_utf8_to_wide(acCmd, pwcOut, uCap);
}

static int af__svc_read_reg_dir_real(dm_out char *pcOut, dm_in size_t uCap)
{
  HKEY hKey = NULL;
  wchar_t awcVal[AF_PATH_MAX];
  DWORD dwType = 0u;
  DWORD dwBytes = (DWORD)(sizeof(awcVal) - sizeof(wchar_t));
  LONG lRc = 0;
  if ((NULL == pcOut) || (0u == uCap)) { return DM_INVALID; }
  pcOut[0] = '\0';
  if (ERROR_SUCCESS != RegOpenKeyExW(HKEY_LOCAL_MACHINE, AF_WIN_SVC_REG_KEY, 0u, KEY_READ, &hKey)) { return DM_NOT_FOUND; }
  memset(awcVal, 0, sizeof(awcVal));
  lRc = RegQueryValueExW(hKey, AF_WIN_SVC_REG_VAL, NULL, &dwType, (LPBYTE)awcVal, &dwBytes);
  (void)RegCloseKey(hKey);
  if ((ERROR_SUCCESS != lRc) || ((REG_SZ != dwType) && (REG_EXPAND_SZ != dwType)) || (L'\0' == awcVal[0])) { return DM_NOT_FOUND; }
  awcVal[AF_PATH_MAX - 1u] = L'\0';
  return af_win_wide_to_utf8(awcVal, pcOut, uCap);
}

static int af__svc_write_reg_dir_real(dm_in const char *pcDir)
{
  HKEY hKey = NULL;
  wchar_t awcVal[AF_PATH_MAX];
  DWORD dwBytes = 0u;
  LONG lRc = 0;
  if ((NULL == pcDir) || ('\0' == pcDir[0]) || (DM_SUCCESS != af_win_utf8_to_wide(pcDir, awcVal, AF_PATH_MAX))) { return DM_INVALID; }
  if (ERROR_SUCCESS != RegCreateKeyExW(HKEY_LOCAL_MACHINE, AF_WIN_SVC_REG_KEY, 0u, NULL, 0u, KEY_WRITE, NULL, &hKey, NULL)) { return DM_IO; }
  dwBytes = (DWORD)((wcslen(awcVal) + 1u) * sizeof(wchar_t));
  lRc = RegSetValueExW(hKey, AF_WIN_SVC_REG_VAL, 0u, REG_SZ, (const BYTE *)awcVal, dwBytes);
  (void)RegCloseKey(hKey);
  return (ERROR_SUCCESS == lRc) ? DM_SUCCESS : DM_IO;
}

static int af__svc_known_folder_afar(dm_in const KNOWNFOLDERID *pstId, dm_in HANDLE hTok, dm_out char *pcOut, dm_in size_t uCap)
{
  PWSTR pwcDir = NULL;
  char acBase[AF_PATH_MAX];
  int iRc = DM_NOT_FOUND;
  if (SUCCEEDED(SHGetKnownFolderPath(pstId, 0u, hTok, &pwcDir)) && (NULL != pwcDir))
  {
    if (DM_SUCCESS == af_win_wide_to_utf8(pwcDir, acBase, sizeof(acBase))) { snprintf(pcOut, uCap, "%s\\Afar", acBase); iRc = DM_SUCCESS; }
    CoTaskMemFree(pwcDir);
  }
  return iRc;
}

static int af__svc_query_user_dir_real(dm_in uint32 u32SessionId, dm_out char *pcOut, dm_in size_t uCap)
{
  HANDLE hTok = NULL;
  int iRc = DM_NOT_FOUND;
  if ((AF_WIN_SVC_NO_SESSION == u32SessionId) || (!WTSQueryUserToken(u32SessionId, &hTok)) || (NULL == hTok)) { return DM_NOT_FOUND; }
  iRc = af__svc_known_folder_afar(&FOLDERID_LocalAppData, hTok, pcOut, uCap);
  (void)CloseHandle(hTok);
  return iRc;
}

int af_win_svc_resolve_data_dir(dm_in const char *pcExplicit, dm_in uint32 u32SessionId,
                                dm_out char *pcOut, dm_in size_t uCap)
{
  int iRc = DM_NOT_FOUND;
  if ((NULL == pcOut) || (0u == uCap)) { return DM_INVALID; }
  pcOut[0] = '\0';
  if ((NULL != pcExplicit) && ('\0' != pcExplicit[0])) { snprintf(pcOut, uCap, "%s", pcExplicit); return DM_SUCCESS; }
  if (AF_WIN_SVC_NO_SESSION != u32SessionId)
  {
    iRc = (NULL != g_stSvcOps.pfQueryUserDataDir) ? g_stSvcOps.pfQueryUserDataDir(u32SessionId, pcOut, uCap, g_stSvcOps.pvCtx)
                                                  : af__svc_query_user_dir_real(u32SessionId, pcOut, uCap);
    if ((DM_SUCCESS == iRc) && ('\0' != pcOut[0]))
    {
      if (NULL != g_stSvcOps.pfWriteRegDataDir) { (void)g_stSvcOps.pfWriteRegDataDir(pcOut, g_stSvcOps.pvCtx); }
      else { (void)af__svc_write_reg_dir_real(pcOut); }
      return DM_SUCCESS;
    }
  }
  iRc = (NULL != g_stSvcOps.pfReadRegDataDir) ? g_stSvcOps.pfReadRegDataDir(pcOut, uCap, g_stSvcOps.pvCtx)
                                              : af__svc_read_reg_dir_real(pcOut, uCap);
  if ((DM_SUCCESS == iRc) && ('\0' != pcOut[0])) { return DM_SUCCESS; }
  if (NULL != g_stSvcOps.pfGetProgramDataDir) { return g_stSvcOps.pfGetProgramDataDir(pcOut, uCap, g_stSvcOps.pvCtx); }
  if (DM_SUCCESS == af__svc_known_folder_afar(&FOLDERID_ProgramData, NULL, pcOut, uCap)) { return DM_SUCCESS; }
  snprintf(pcOut, uCap, "C:\\ProgramData\\Afar");
  return DM_SUCCESS;
}

/* ============================ Session-N 子进程托管与监督状态机 ============================ */

static int af__svc_dup_session_token(dm_in uint32 u32SessionId, dm_out HANDLE *phTokOut)
{
  HANDLE hSelf = NULL;
  HANDLE hDup = NULL;
  DWORD dwSess = u32SessionId;
  *phTokOut = NULL;
  if (!OpenProcessToken(GetCurrentProcess(), MAXIMUM_ALLOWED, &hSelf) || (NULL == hSelf)) { return DM_IO; }
  if (!DuplicateTokenEx(hSelf, MAXIMUM_ALLOWED, NULL, SecurityIdentification, TokenPrimary, &hDup) || (NULL == hDup))
  { (void)CloseHandle(hSelf); return DM_IO; }
  (void)CloseHandle(hSelf);
  if (!SetTokenInformation(hDup, TokenSessionId, &dwSess, (DWORD)sizeof(dwSess))) { (void)CloseHandle(hDup); return DM_IO; }
  {
    DWORD dwUiAccess = 1u;
    (void)SetTokenInformation(hDup, TokenUIAccess, &dwUiAccess, (DWORD)sizeof(dwUiAccess));
  }
  *phTokOut = hDup;
  return DM_SUCCESS;
}

static int af__svc_spawn_child_real(dm_in uint32 u32SessionId, dm_in const char *pcDataDir,
                                    dm_out af_win_svc_child_st *pstChild)
{
  HANDLE hTok = NULL;
  HANDLE hStopEv = NULL;
  HANDLE hJob = NULL;
  LPVOID pvEnv = NULL;
  char acExe[AF_PATH_MAX];
  wchar_t awcCmd[2560];
  wchar_t awcDesk[] = L"winsta0\\default";
  SECURITY_ATTRIBUTES stEvSa = {(DWORD)sizeof(SECURITY_ATTRIBUTES), NULL, TRUE};
  STARTUPINFOW stSi;
  PROCESS_INFORMATION stPi;
  DWORD dwFlags = CREATE_NO_WINDOW | CREATE_SUSPENDED;
  BOOL bOk = FALSE;

  memset(pstChild, 0, sizeof(*pstChild));
  if ((DM_SUCCESS != af_plat_exe_path(acExe, sizeof(acExe))) || (DM_SUCCESS != af__svc_dup_session_token(u32SessionId, &hTok))) { return DM_IO; }
  hStopEv = CreateEventW(&stEvSa, TRUE, FALSE, NULL);
  if ((NULL == hStopEv) || (DM_SUCCESS != af_win_svc_format_child_cmd(acExe, pcDataDir, (uintptr_t)hStopEv, awcCmd, sizeof(awcCmd) / sizeof(awcCmd[0]))))
  {
    if (NULL != hStopEv) { (void)CloseHandle(hStopEv); }
    (void)CloseHandle(hTok);
    return DM_IO;
  }
  if (CreateEnvironmentBlock(&pvEnv, hTok, FALSE) && (NULL != pvEnv)) { dwFlags |= CREATE_UNICODE_ENVIRONMENT; }
  hJob = CreateJobObjectW(NULL, NULL);
  if (NULL != hJob)
  {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION stLim;
    memset(&stLim, 0, sizeof(stLim));
    stLim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    (void)SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &stLim, (DWORD)sizeof(stLim));
  }
  memset(&stSi, 0, sizeof(stSi));
  stSi.cb = (DWORD)sizeof(stSi);
  stSi.lpDesktop = awcDesk;
  memset(&stPi, 0, sizeof(stPi));
  bOk = CreateProcessAsUserW(hTok, NULL, awcCmd, NULL, NULL, TRUE, dwFlags, pvEnv, NULL, &stSi, &stPi);
  if (NULL != pvEnv) { (void)DestroyEnvironmentBlock(pvEnv); }
  (void)CloseHandle(hTok);
  if (!bOk) { if (NULL != hJob) { (void)CloseHandle(hJob); } (void)CloseHandle(hStopEv); return DM_IO; }
  if (NULL != hJob) { (void)AssignProcessToJobObject(hJob, stPi.hProcess); }
  (void)ResumeThread(stPi.hThread);
  (void)CloseHandle(stPi.hThread);
  pstChild->hProcess = stPi.hProcess;
  pstChild->hJob = hJob;
  pstChild->hStopEv = hStopEv;
  pstChild->u32SessionId = u32SessionId;
  pstChild->dwPid = stPi.dwProcessId;
  pstChild->u64StartMs = GetTickCount64();
  pstChild->bActive = DM_TRUE;
  return DM_SUCCESS;
}

static void af__svc_stop_child(dm_io af_win_svc_child_st *pstChild, dm_in uint32 u32WaitMs)
{
  if (NULL != g_stSvcOps.pfStopChild) { g_stSvcOps.pfStopChild(pstChild, u32WaitMs, g_stSvcOps.pvCtx); return; }
  if ((NULL == pstChild) || (!pstChild->bActive)) { return; }
  if (NULL != pstChild->hStopEv) { (void)SetEvent(pstChild->hStopEv); }
  if ((NULL != pstChild->hProcess) && (u32WaitMs > 0u) &&
      (WAIT_OBJECT_0 != WaitForSingleObject(pstChild->hProcess, u32WaitMs)))
  {
    (void)TerminateProcess(pstChild->hProcess, 1u);
    (void)WaitForSingleObject(pstChild->hProcess, 500u);
  }
  if (NULL != pstChild->hJob) { (void)CloseHandle(pstChild->hJob); }
  if (NULL != pstChild->hProcess) { (void)CloseHandle(pstChild->hProcess); }
  if (NULL != pstChild->hStopEv) { (void)CloseHandle(pstChild->hStopEv); }
  memset(pstChild, 0, sizeof(*pstChild));
}

static int af__svc_wait_ev(dm_in HANDLE hStopEv, dm_in HANDLE hWakeEv, dm_in HANDLE hChildProc, dm_in uint32 u32TimeoutMs)
{
  HANDLE ahEv[3] = {hStopEv, hWakeEv, hChildProc};
  DWORD dwW = 0u;

  if (NULL != g_stSvcOps.pfWaitEvents)
  {
    return g_stSvcOps.pfWaitEvents(hStopEv, hWakeEv, hChildProc, u32TimeoutMs, g_stSvcOps.pvCtx);
  }
  dwW = WaitForMultipleObjects((NULL != hChildProc) ? 3u : 2u, ahEv, FALSE, u32TimeoutMs);
  if (WAIT_OBJECT_0 == dwW) { return 0; }
  if ((WAIT_OBJECT_0 + 1u) == dwW) { return 1; }
  if ((WAIT_OBJECT_0 + 2u) == dwW) { return 2; }
  return (WAIT_TIMEOUT == dwW) ? 3 : 0;
}

int af_win_svc_run_loop(dm_in const char *pcExplicitDataDir, dm_in HANDLE hStopEv, dm_in HANDLE hWakeEv)
{
  af_win_svc_child_st stChild;
  uint32 u32Crashes = 0u;
  uint32 u32BackoffMs = 0u;

  memset(&stChild, 0, sizeof(stChild));
  for (;;)
  {
    uint32 u32Sess = (NULL != g_stSvcOps.pfGetActiveSession)
                         ? g_stSvcOps.pfGetActiveSession(g_stSvcOps.pvCtx)
                         : (uint32)WTSGetActiveConsoleSessionId();
    int iW = 0;

    if (stChild.bActive && (stChild.u32SessionId != u32Sess))
    {
      af__svc_stop_child(&stChild, 4000u);
      u32Crashes = 0u;
      u32BackoffMs = 0u;
    }
    if ((!stChild.bActive) && (AF_WIN_SVC_NO_SESSION != u32Sess))
    {
      char acDir[AF_PATH_MAX];
      int iSpawn = DM_IO;
      if (u32BackoffMs > 0u)
      {
        iW = af__svc_wait_ev(hStopEv, hWakeEv, NULL, u32BackoffMs);
        u32BackoffMs = 0u;
        if (0 == iW) { break; }
        if (1 == iW) { continue; }
        u32Sess = (NULL != g_stSvcOps.pfGetActiveSession)
                      ? g_stSvcOps.pfGetActiveSession(g_stSvcOps.pvCtx)
                      : (uint32)WTSGetActiveConsoleSessionId();
        if (AF_WIN_SVC_NO_SESSION == u32Sess) { continue; }
      }
      (void)af_win_svc_resolve_data_dir(pcExplicitDataDir, u32Sess, acDir, sizeof(acDir));
      iSpawn = (NULL != g_stSvcOps.pfSpawnChild)
                   ? g_stSvcOps.pfSpawnChild(u32Sess, acDir, &stChild, g_stSvcOps.pvCtx)
                   : af__svc_spawn_child_real(u32Sess, acDir, &stChild);
      if (DM_SUCCESS != iSpawn) { u32Crashes++; u32BackoffMs = af_win_svc_backoff_ms(u32Crashes); continue; }
    }
    iW = af__svc_wait_ev(hStopEv, hWakeEv, stChild.bActive ? stChild.hProcess : NULL, INFINITE);
    if (0 == iW) { break; }
    if (2 == iW)
    {
      uint64 u64Now = (NULL != g_stSvcOps.pfNowMs) ? g_stSvcOps.pfNowMs(g_stSvcOps.pvCtx) : GetTickCount64();
      uint64 u64RunMs = u64Now - stChild.u64StartMs;
      af__svc_stop_child(&stChild, 0u);
      u32Crashes = (u64RunMs >= AF_WIN_SVC_STABLE_MS) ? 1u : (u32Crashes + 1u);
      u32BackoffMs = af_win_svc_backoff_ms(u32Crashes);
    }
  }
  if (stChild.bActive) { af__svc_stop_child(&stChild, 5000u); }
  return DM_SUCCESS;
}

/* ============================ SCM Dispatcher 与服务控制 ============================ */

static void af__svc_report_state(dm_in DWORD dwState, dm_in DWORD dwExitCode, dm_in DWORD dwWaitHint)
{
  static DWORD s_dwCp = 1u;
  if (NULL == g_hSvcStatus) { return; }
  g_stSvcStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
  g_stSvcStatus.dwCurrentState = dwState;
  g_stSvcStatus.dwWin32ExitCode = dwExitCode;
  g_stSvcStatus.dwWaitHint = dwWaitHint;
  g_stSvcStatus.dwControlsAccepted =
      (SERVICE_RUNNING == dwState) ? (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE) : 0u;
  g_stSvcStatus.dwCheckPoint = ((SERVICE_RUNNING == dwState) || (SERVICE_STOPPED == dwState)) ? 0u : s_dwCp++;
  (void)SetServiceStatus(g_hSvcStatus, &g_stSvcStatus);
}

static DWORD WINAPI af__svc_ctrl_handler(DWORD dwCtrl, DWORD dwEvType, LPVOID pvEvData, LPVOID pvCtx)
{
  HANDLE hEv = NULL;

  (void)pvEvData;
  (void)pvCtx;
  if ((SERVICE_CONTROL_STOP == dwCtrl) || (SERVICE_CONTROL_SHUTDOWN == dwCtrl))
  {
    af__svc_report_state(SERVICE_STOP_PENDING, NO_ERROR, 6000u);
    AcquireSRWLockShared(&g_stSvcEvLock);
    hEv = g_hSvcStopEv;
    if (NULL != hEv) { (void)SetEvent(hEv); }
    ReleaseSRWLockShared(&g_stSvcEvLock);
    return NO_ERROR;
  }
  if (SERVICE_CONTROL_SESSIONCHANGE == dwCtrl)
  {
    if ((WTS_CONSOLE_CONNECT == dwEvType) || (WTS_CONSOLE_DISCONNECT == dwEvType) ||
        (WTS_SESSION_LOGON == dwEvType) || (WTS_SESSION_LOGOFF == dwEvType))
    {
      AcquireSRWLockShared(&g_stSvcEvLock);
      hEv = g_hSvcWakeEv;
      if (NULL != hEv) { (void)SetEvent(hEv); }
      ReleaseSRWLockShared(&g_stSvcEvLock);
    }
    return NO_ERROR;
  }
  if (SERVICE_CONTROL_INTERROGATE == dwCtrl)
  {
    if (NULL != g_hSvcStatus) { (void)SetServiceStatus(g_hSvcStatus, &g_stSvcStatus); }
    return NO_ERROR;
  }
  return ERROR_CALL_NOT_IMPLEMENTED;
}

static void WINAPI af__svc_main(DWORD dwArgc, LPWSTR *ppwcArgv)
{
  HANDLE hStop = NULL;
  HANDLE hWake = NULL;

  (void)dwArgc;
  (void)ppwcArgv;
  memset(&g_stSvcStatus, 0, sizeof(g_stSvcStatus));
  g_hSvcStatus = RegisterServiceCtrlHandlerExW(AF_WIN_SVC_NAME, af__svc_ctrl_handler, NULL);
  if (NULL == g_hSvcStatus) { return; }
  af__svc_report_state(SERVICE_START_PENDING, NO_ERROR, 5000u);
  hStop = CreateEventW(NULL, TRUE, FALSE, NULL);
  hWake = CreateEventW(NULL, FALSE, FALSE, NULL);
  if ((NULL == hStop) || (NULL == hWake))
  {
    if (NULL != hStop) { (void)CloseHandle(hStop); }
    if (NULL != hWake) { (void)CloseHandle(hWake); }
    af__svc_report_state(SERVICE_STOPPED, ERROR_OUTOFMEMORY, 0u);
    return;
  }
  AcquireSRWLockExclusive(&g_stSvcEvLock);
  (void)InterlockedExchangePointer((PVOID volatile *)&g_hSvcStopEv, hStop);
  (void)InterlockedExchangePointer((PVOID volatile *)&g_hSvcWakeEv, hWake);
  ReleaseSRWLockExclusive(&g_stSvcEvLock);
  af__svc_report_state(SERVICE_RUNNING, NO_ERROR, 0u);
  (void)af_win_svc_run_loop(g_acSvcRunDataDir, hStop, hWake);
  AcquireSRWLockExclusive(&g_stSvcEvLock);
  hStop = (HANDLE)InterlockedExchangePointer((PVOID volatile *)&g_hSvcStopEv, NULL);
  hWake = (HANDLE)InterlockedExchangePointer((PVOID volatile *)&g_hSvcWakeEv, NULL);
  ReleaseSRWLockExclusive(&g_stSvcEvLock);
  if (NULL != hStop) { (void)CloseHandle(hStop); }
  if (NULL != hWake) { (void)CloseHandle(hWake); }
  af__svc_report_state(SERVICE_STOPPED, NO_ERROR, 0u);
}

/* ============================ SCM 管理子命令 ============================ */

static const char *af__svc_state_str(dm_in DWORD dwState)
{
  static const char *const apcSt[8] = {"unknown", "stopped", "start_pending", "stop_pending",
                                       "running", "continue_pending", "pause_pending", "paused"};
  return (dwState <= 7u) ? apcSt[dwState] : "unknown";
}

static bool_t af__svc_wait_state(dm_in SC_HANDLE hSvc, dm_in DWORD dwWant, dm_in uint32 u32MaxMs)
{
  uint64 u64End = GetTickCount64() + (uint64)u32MaxMs;
  SERVICE_STATUS_PROCESS stSsp;
  DWORD dwNeed = 0u;
  for (;;)
  {
    memset(&stSsp, 0, sizeof(stSsp));
    if (!QueryServiceStatusEx(hSvc, SC_STATUS_PROCESS_INFO, (LPBYTE)&stSsp, (DWORD)sizeof(stSsp), &dwNeed)) { return DM_FALSE; }
    if (dwWant == stSsp.dwCurrentState) { return DM_TRUE; }
    if (GetTickCount64() >= u64End) { return DM_FALSE; }
    Sleep(100u);
  }
}

static int af__svc_cmd_install(dm_in const char *pcExplicitDir)
{
  char acExe[AF_PATH_MAX], acExeC[AF_PATH_MAX], acDir[AF_PATH_MAX], acDirC[AF_PATH_MAX], acBin[2560];
  wchar_t awcBin[2560];
  SC_HANDLE hScm = NULL, hSvc = NULL;
  SERVICE_DESCRIPTIONW stDesc = {(LPWSTR)AF_WIN_SVC_DESC};
  SC_ACTION astAct[3] = {{SC_ACTION_RESTART, 1000u}, {SC_ACTION_RESTART, 2000u}, {SC_ACTION_RESTART, 5000u}};
  SERVICE_FAILURE_ACTIONSW stFail;

  if (DM_SUCCESS != af_plat_exe_path(acExe, sizeof(acExe))) { return DM_IO; }
  af__svc_sanitize_path(acExe, acExeC, sizeof(acExeC));
  if ((NULL != pcExplicitDir) && ('\0' != pcExplicitDir[0]))
  {
    snprintf(acDir, sizeof(acDir), "%s", pcExplicitDir);
    af__svc_sanitize_path(acDir, acDirC, sizeof(acDirC));
    snprintf(acBin, sizeof(acBin), "\"%s\" service run --data-dir \"%s\"", acExeC, acDirC);
  }
  else
  {
    (void)af_plat_default_data_dir(acDir, sizeof(acDir));
    snprintf(acBin, sizeof(acBin), "\"%s\" service run", acExeC);
  }
  if (DM_SUCCESS != af_win_utf8_to_wide(acBin, awcBin, sizeof(awcBin) / sizeof(awcBin[0]))) { return DM_INVALID; }
  hScm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CREATE_SERVICE | SC_MANAGER_CONNECT);
  if (NULL == hScm) { fprintf(stderr, "service install failed: SCM err=%lu (Admin required)\n", (unsigned long)GetLastError()); return DM_FAILD; }
  (void)af__svc_write_reg_dir_real(acDir);
  hSvc = CreateServiceW(hScm, AF_WIN_SVC_NAME, AF_WIN_SVC_DISP_NAME, SERVICE_ALL_ACCESS,
                        SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, awcBin,
                        NULL, NULL, NULL, NULL, NULL);
  if ((NULL == hSvc) && (ERROR_SERVICE_EXISTS == GetLastError()))
  {
    hSvc = OpenServiceW(hScm, AF_WIN_SVC_NAME, SERVICE_CHANGE_CONFIG | SERVICE_QUERY_STATUS);
    if ((NULL != hSvc) && !ChangeServiceConfigW(hSvc, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
                                                SERVICE_ERROR_NORMAL, awcBin, NULL, NULL, NULL,
                                                NULL, NULL, AF_WIN_SVC_DISP_NAME))
    { (void)CloseServiceHandle(hSvc); hSvc = NULL; }
  }
  if (NULL == hSvc) { fprintf(stderr, "service install failed: err=%lu\n", (unsigned long)GetLastError()); (void)CloseServiceHandle(hScm); return DM_FAILD; }
  (void)ChangeServiceConfig2W(hSvc, SERVICE_CONFIG_DESCRIPTION, &stDesc);
  memset(&stFail, 0, sizeof(stFail));
  stFail.dwResetPeriod = 60u;
  stFail.cActions = 3u;
  stFail.lpsaActions = astAct;
  (void)ChangeServiceConfig2W(hSvc, SERVICE_CONFIG_FAILURE_ACTIONS, &stFail);
  (void)CloseServiceHandle(hSvc);
  (void)CloseServiceHandle(hScm);
  printf("service AfarService installed (data_dir=%s)\n", acDir);
  return DM_SUCCESS;
}

static int af__svc_cmd_uninstall(void)
{
  SC_HANDLE hScm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT), hSvc = NULL;
  SERVICE_STATUS stStat;
  BOOL bDel = FALSE;
  if (NULL == hScm) { fprintf(stderr, "service uninstall failed: SCM err=%lu\n", (unsigned long)GetLastError()); return DM_FAILD; }
  hSvc = OpenServiceW(hScm, AF_WIN_SVC_NAME, DELETE | SERVICE_STOP | SERVICE_QUERY_STATUS);
  if (NULL == hSvc)
  {
    DWORD dwErr = GetLastError();
    (void)CloseServiceHandle(hScm);
    if (ERROR_SERVICE_DOES_NOT_EXIST == dwErr) { printf("service AfarService not installed\n"); return DM_SUCCESS; }
    fprintf(stderr, "service uninstall failed: OpenService err=%lu\n", (unsigned long)dwErr);
    return DM_FAILD;
  }
  if (ControlService(hSvc, SERVICE_CONTROL_STOP, &stStat)) { (void)af__svc_wait_state(hSvc, SERVICE_STOPPED, 5000u); }
  bDel = DeleteService(hSvc);
  (void)CloseServiceHandle(hSvc);
  (void)CloseServiceHandle(hScm);
  if (!bDel) { fprintf(stderr, "service uninstall failed: DeleteService err=%lu\n", (unsigned long)GetLastError()); return DM_FAILD; }
  printf("service AfarService uninstalled\n");
  return DM_SUCCESS;
}

static int af__svc_cmd_start_stop(dm_in bool_t bStart)
{
  SC_HANDLE hScm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT), hSvc = NULL;
  SERVICE_STATUS stStat;
  bool_t bOk = DM_FALSE;
  if (NULL == hScm) { return DM_FAILD; }
  hSvc = OpenServiceW(hScm, AF_WIN_SVC_NAME, (bStart ? SERVICE_START : SERVICE_STOP) | SERVICE_QUERY_STATUS);
  if (NULL == hSvc) { fprintf(stderr, "service %s failed: OpenService err=%lu\n", bStart ? "start" : "stop", (unsigned long)GetLastError()); (void)CloseServiceHandle(hScm); return DM_FAILD; }
  if (bStart && (StartServiceW(hSvc, 0u, NULL) || (ERROR_SERVICE_ALREADY_RUNNING == GetLastError()))) { bOk = af__svc_wait_state(hSvc, SERVICE_RUNNING, 10000u); }
  else if ((!bStart) && (ControlService(hSvc, SERVICE_CONTROL_STOP, &stStat) || (ERROR_SERVICE_NOT_ACTIVE == GetLastError()))) { bOk = af__svc_wait_state(hSvc, SERVICE_STOPPED, 10000u); }
  (void)CloseServiceHandle(hSvc);
  (void)CloseServiceHandle(hScm);
  if (!bOk) { fprintf(stderr, "service %s failed (err=%lu)\n", bStart ? "start" : "stop", (unsigned long)GetLastError()); return DM_FAILD; }
  printf("service AfarService %s\n", bStart ? "running" : "stopped");
  return DM_SUCCESS;
}

static int af__svc_cmd_status(void)
{
  SC_HANDLE hScm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
  const char *pcState = "not_installed";
  DWORD dwPid = 0u;
  uint32 u32Sess = (uint32)WTSGetActiveConsoleSessionId();
  char acRegDir[AF_PATH_MAX], acSess[32];

  acRegDir[0] = '\0';
  (void)af__svc_read_reg_dir_real(acRegDir, sizeof(acRegDir));
  if (NULL != hScm)
  {
    SC_HANDLE hSvc = OpenServiceW(hScm, AF_WIN_SVC_NAME, SERVICE_QUERY_STATUS);
    if (NULL != hSvc)
    {
      SERVICE_STATUS_PROCESS stSsp;
      DWORD dwNeed = 0u;
      memset(&stSsp, 0, sizeof(stSsp));
      if (QueryServiceStatusEx(hSvc, SC_STATUS_PROCESS_INFO, (LPBYTE)&stSsp, (DWORD)sizeof(stSsp), &dwNeed)) { pcState = af__svc_state_str(stSsp.dwCurrentState); dwPid = stSsp.dwProcessId; }
      (void)CloseServiceHandle(hSvc);
    }
    (void)CloseServiceHandle(hScm);
  }
  if (AF_WIN_SVC_NO_SESSION == u32Sess) { snprintf(acSess, sizeof(acSess), "none"); }
  else { snprintf(acSess, sizeof(acSess), "%u", (unsigned)u32Sess); }
  printf("service: AfarService\nstatus: %s\npid: %lu\nconsole_session: %s\ndata_dir: %s\n",
         pcState, (unsigned long)dwPid, acSess, ('\0' != acRegDir[0]) ? acRegDir : "(default)");
  return DM_SUCCESS;
}

int af_plat_service_cmd(dm_in int argc, dm_in char **argv)
{
  int iAct = AF_WIN_SVC_ACT_NONE;
  char acDataDir[AF_PATH_MAX];
  SERVICE_TABLE_ENTRYW astTbl[2] = {{(LPWSTR)AF_WIN_SVC_NAME, af__svc_main}, {NULL, NULL}};

  if (DM_SUCCESS != af_win_svc_parse_args(argc, argv, &iAct, acDataDir, sizeof(acDataDir)))
  {
    fprintf(stderr, "usage: afar-agent service <install|uninstall|start|stop|status|run> [--data-dir <dir>]\n");
    return DM_INVALID;
  }
  if (AF_WIN_SVC_ACT_INSTALL == iAct) { return af__svc_cmd_install(acDataDir); }
  if (AF_WIN_SVC_ACT_UNINSTALL == iAct) { return af__svc_cmd_uninstall(); }
  if (AF_WIN_SVC_ACT_START == iAct) { return af__svc_cmd_start_stop(DM_TRUE); }
  if (AF_WIN_SVC_ACT_STOP == iAct) { return af__svc_cmd_start_stop(DM_FALSE); }
  if (AF_WIN_SVC_ACT_STATUS == iAct) { return af__svc_cmd_status(); }
  snprintf(g_acSvcRunDataDir, sizeof(g_acSvcRunDataDir), "%s", acDataDir);
  if (!StartServiceCtrlDispatcherW(astTbl))
  {
    fprintf(stderr, "service run must be launched by Windows SCM (err=%lu)\n", (unsigned long)GetLastError());
    return DM_FAILD;
  }
  return DM_SUCCESS;
}
