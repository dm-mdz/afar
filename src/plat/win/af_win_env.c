/**
 ******************************************************************************
 * @file    af_win_env.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows 环境探测原语（W0 无 Mac 待办误告警基线，由 W2 独占扩展）。
 ******************************************************************************
 */

#include "af_win_int.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <dm/os.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static INIT_ONCE g_stWinEnvWsaOnce = INIT_ONCE_STATIC_INIT;

static void af__win_env_wsa_fini(void)
{
  (void)WSACleanup();
}

static BOOL CALLBACK af__win_env_wsa_cb(PINIT_ONCE pOnce, PVOID pvParam, PVOID *ppvCtx)
{
  WSADATA stWsa;
  (void)pOnce;
  (void)pvParam;
  (void)ppvCtx;
  if (0 == WSAStartup(MAKEWORD(2, 2), &stWsa))
  {
    (void)atexit(af__win_env_wsa_fini);
  }
  return TRUE;
}

int af_plat_env_probe(const char *pcExe, const _Atomic bool_t *pbCancel,
                      af_plat_env_info_st *pstOut)
{
  (void)pcExe;
  if (NULL == pstOut)
  {
    return DM_INVALID;
  }
  if ((NULL != pbCancel) && atomic_load(pbCancel))
  {
    return DM_SHUTTING_DOWN;
  }
  memset(pstOut, 0, sizeof(*pstOut));
  af_plat_current_user(pstOut->acUser, sizeof(pstOut->acUser));
  /* Windows V1 无 Mac 专属待办（LaunchAgent/FileVault/AutoLogin），默认标记就绪防误告警 */
  pstOut->bAgent = DM_TRUE;
  pstOut->bFw = DM_TRUE;
  pstOut->bAutoRestart = DM_TRUE;
  pstOut->bAutoLogin = DM_TRUE;
  pstOut->bFileVault = DM_FALSE;
  pstOut->bRemoteLogin = DM_FALSE;
  pstOut->bPermSc = af_plat_perm_screen_capture();
  pstOut->bPermAx = af_plat_perm_accessibility();
  return DM_SUCCESS;
}

bool_t af_plat_is_elevated(void)
{
  HANDLE hTok = NULL;
  TOKEN_ELEVATION stEl;
  DWORD dwSz = 0u;
  bool_t bElevated = DM_FALSE;

  if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hTok) && (NULL != hTok))
  {
    memset(&stEl, 0, sizeof(stEl));
    if (GetTokenInformation(hTok, TokenElevation, &stEl, sizeof(stEl), &dwSz) &&
        (0u != stEl.TokenIsElevated))
    {
      bElevated = DM_TRUE;
    }
    (void)CloseHandle(hTok);
  }
  return bElevated;
}

int af_plat_system_restart(void)
{
  HANDLE hTok = NULL;
  TOKEN_PRIVILEGES stTp;

  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hTok))
  {
    return DM_FAILD;
  }
  memset(&stTp, 0, sizeof(stTp));
  stTp.PrivilegeCount = 1u;
  stTp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
  if (LookupPrivilegeValueW(NULL, L"SeShutdownPrivilege", &stTp.Privileges[0].Luid))
  {
    (void)AdjustTokenPrivileges(hTok, FALSE, &stTp, 0u, NULL, NULL);
  }
  (void)CloseHandle(hTok);
  return InitiateSystemShutdownExW(NULL, NULL, 0u, FALSE, TRUE,
                                   SHTDN_REASON_MAJOR_APPLICATION | SHTDN_REASON_FLAG_PLANNED)
             ? DM_SUCCESS
             : DM_FAILD;
}

static int af__win_tcp_poll_connect(dm_in SOCKET uSock, dm_in uint32 u32TimeoutMs,
                                    dm_in const _Atomic bool_t *pbCancel)
{
  uint64 u64Deadline = dm_hrtime() + ((uint64)((u32TimeoutMs > 0u) ? u32TimeoutMs : 200u) * 1000000ULL);
  int iRes = DM_IO;

  while (dm_hrtime() < u64Deadline)
  {
    WSAPOLLFD stPfd;
    int iPr = 0;

    if ((NULL != pbCancel) && atomic_load(pbCancel))
    {
      return DM_SHUTTING_DOWN;
    }
    memset(&stPfd, 0, sizeof(stPfd));
    stPfd.fd = uSock;
    stPfd.events = POLLWRNORM;
    iPr = WSAPoll(&stPfd, 1u, 50);
    if (iPr > 0)
    {
      int iSoErr = 0;
      int iOptLen = (int)sizeof(iSoErr);
      if ((0 == (stPfd.revents & (POLLERR | POLLHUP | POLLNVAL))) &&
          (0 == getsockopt(uSock, SOL_SOCKET, SO_ERROR, (char *)&iSoErr, &iOptLen)) &&
          (0 == iSoErr))
      {
        iRes = DM_SUCCESS;
      }
      break;
    }
    if (iPr < 0)
    {
      break;
    }
  }
  return iRes;
}

int af_plat_tcp_probe(const char *pcIp, uint16 u16Port, uint32 u32TimeoutMs,
                      const _Atomic bool_t *pbCancel)
{
  struct sockaddr_in stAddr;
  SOCKET uSock = INVALID_SOCKET;
  u_long ulNonBlk = 1u;
  int iRc = 0;
  int iRes = DM_IO;

  if ((NULL == pcIp) || (0u == u16Port))
  {
    return DM_INVALID;
  }
  if ((NULL != pbCancel) && atomic_load(pbCancel))
  {
    return DM_SHUTTING_DOWN;
  }
  (void)InitOnceExecuteOnce(&g_stWinEnvWsaOnce, af__win_env_wsa_cb, NULL, NULL);
  memset(&stAddr, 0, sizeof(stAddr));
  stAddr.sin_family = AF_INET;
  stAddr.sin_port = htons(u16Port);
  if (1 != inet_pton(AF_INET, pcIp, &stAddr.sin_addr))
  {
    return DM_INVALID;
  }
  uSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (INVALID_SOCKET == uSock)
  {
    return DM_IO;
  }
  (void)ioctlsocket(uSock, FIONBIO, &ulNonBlk);
  iRc = connect(uSock, (const struct sockaddr *)&stAddr, (int)sizeof(stAddr));
  if (0 == iRc)
  {
    (void)closesocket(uSock);
    return DM_SUCCESS;
  }
  if ((SOCKET_ERROR == iRc) && (WSAEWOULDBLOCK == WSAGetLastError()))
  {
    iRes = af__win_tcp_poll_connect(uSock, u32TimeoutMs, pbCancel);
  }
  (void)closesocket(uSock);
  return iRes;
}

/* ============================ 可取消子进程（JobObject 强杀整树） ============================ */

static int af__win_build_cmdline(const char *const *ppcArgv, wchar_t *pwcCmd, size_t uCap)
{
  char acCmd[2048];
  size_t uPos = 0u;
  size_t i = 0u;

  acCmd[0] = '\0';
  for (i = 0u; NULL != ppcArgv[i]; i++)
  {
    bool_t bQuote = (('\0' == ppcArgv[i][0]) || (NULL != strchr(ppcArgv[i], ' ')) ||
                     (NULL != strchr(ppcArgv[i], '\t')));
    int iN = snprintf(acCmd + uPos, sizeof(acCmd) - uPos, bQuote ? "%s\"%s\"" : "%s%s",
                      (i > 0u) ? " " : "", ppcArgv[i]);
    if ((iN < 0) || ((size_t)iN >= (sizeof(acCmd) - uPos))) { return DM_TOO_BIG; }
    uPos += (size_t)iN;
  }
  return af_win_utf8_to_wide(acCmd, pwcCmd, uCap);
}

static void af__win_drain_pipe(HANDLE hRd, char *pcOut, size_t uOutCap, size_t *puUsed)
{
  DWORD dwAvail = 0u;
  while (PeekNamedPipe(hRd, NULL, 0u, NULL, &dwAvail, NULL) && (dwAvail > 0u))
  {
    char acTmp[512];
    DWORD dwWant = (dwAvail > sizeof(acTmp)) ? (DWORD)sizeof(acTmp) : dwAvail;
    DWORD dwRead = 0u;
    if ((!ReadFile(hRd, acTmp, dwWant, &dwRead, NULL)) || (0u == dwRead)) { break; }
    if ((NULL != pcOut) && (uOutCap > 1u) && (*puUsed < (uOutCap - 1u)))
    {
      size_t uCopy = (size_t)dwRead;
      if (uCopy > (uOutCap - 1u - *puUsed)) { uCopy = uOutCap - 1u - *puUsed; }
      memcpy(pcOut + *puUsed, acTmp, uCopy);
      *puUsed += uCopy;
      pcOut[*puUsed] = '\0';
    }
  }
}

static int af__win_spawn_job_proc(const wchar_t *pwcCmd, HANDLE *phRd, HANDLE *phJob,
                                  PROCESS_INFORMATION *pstPi)
{
  SECURITY_ATTRIBUTES stSa = {sizeof(stSa), NULL, TRUE};
  HANDLE hRd = NULL;
  HANDLE hWr = NULL;
  HANDLE hJob = NULL;
  STARTUPINFOW stSi;

  if (!CreatePipe(&hRd, &hWr, &stSa, 0u)) { return DM_IO; }
  (void)SetHandleInformation(hRd, HANDLE_FLAG_INHERIT, 0u);
  hJob = CreateJobObjectW(NULL, NULL);
  if (NULL != hJob)
  {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION stLim;
    memset(&stLim, 0, sizeof(stLim));
    stLim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    (void)SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &stLim, sizeof(stLim));
  }
  memset(&stSi, 0, sizeof(stSi));
  stSi.cb = sizeof(stSi);
  stSi.dwFlags = STARTF_USESTDHANDLES;
  stSi.hStdOutput = hWr;
  stSi.hStdError = hWr;
  memset(pstPi, 0, sizeof(*pstPi));
  if (!CreateProcessW(NULL, (LPWSTR)pwcCmd, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                      NULL, NULL, &stSi, pstPi))
  {
    (void)CloseHandle(hRd);
    (void)CloseHandle(hWr);
    if (NULL != hJob) { (void)CloseHandle(hJob); }
    return DM_IO;
  }
  (void)CloseHandle(hWr);
  if (NULL != hJob) { (void)AssignProcessToJobObject(hJob, pstPi->hProcess); }
  (void)ResumeThread(pstPi->hThread);
  *phRd = hRd;
  *phJob = hJob;
  return DM_SUCCESS;
}

int af_plat_run_cmd_cancellable(const char *const *ppcArgv, const char *pcStdin,
                                const _Atomic bool_t *pbCancel, char *pcOut, size_t uOutCap,
                                uint32 u32TimeoutMs, int *piExitCode)
{
  wchar_t awcCmd[2048];
  HANDLE hRd = NULL;
  HANDLE hJob = NULL;
  PROCESS_INFORMATION stPi;
  uint64 u64Deadline = 0u;
  size_t uUsed = 0u;
  int iRet = DM_SUCCESS;

  (void)pcStdin;
  if ((NULL == ppcArgv) || (NULL == ppcArgv[0])) { return DM_INVALID; }
  if ((NULL != pcOut) && (uOutCap > 0u)) { pcOut[0] = '\0'; }
  if (NULL != piExitCode) { *piExitCode = -1; }
  if (DM_SUCCESS != af__win_build_cmdline(ppcArgv, awcCmd, sizeof(awcCmd) / sizeof(awcCmd[0])))
  {
    return DM_INVALID;
  }
  iRet = af__win_spawn_job_proc(awcCmd, &hRd, &hJob, &stPi);
  if (DM_SUCCESS != iRet) { return iRet; }
  u64Deadline = dm_hrtime() + ((uint64)((0u != u32TimeoutMs) ? u32TimeoutMs : 30000u) * 1000000ULL);
  for (;;)
  {
    DWORD dwW = WaitForSingleObject(stPi.hProcess, 20u);
    af__win_drain_pipe(hRd, pcOut, uOutCap, &uUsed);
    if (WAIT_OBJECT_0 == dwW)
    {
      DWORD dwCode = 0u;
      if ((NULL != piExitCode) && GetExitCodeProcess(stPi.hProcess, &dwCode))
      {
        *piExitCode = (int)dwCode;
      }
      break;
    }
    if ((NULL != pbCancel) && atomic_load(pbCancel))
    {
      (void)TerminateProcess(stPi.hProcess, 1u);
      iRet = DM_SHUTTING_DOWN;
      break;
    }
    if (dm_hrtime() >= u64Deadline)
    {
      (void)TerminateProcess(stPi.hProcess, 1u);
      iRet = DM_TIMEOUT;
      break;
    }
  }
  if (NULL != hJob) { (void)CloseHandle(hJob); }
  (void)CloseHandle(stPi.hThread);
  (void)CloseHandle(stPi.hProcess);
  (void)CloseHandle(hRd);
  return iRet;
}

int af_plat_exe_path(dm_out char *pcBuf, dm_in size_t uCap)
{
  wchar_t awcExe[AF_PATH_MAX];
  DWORD dwLen = 0u;

  if ((NULL == pcBuf) || (0u == uCap))
  {
    return DM_INVALID;
  }
  pcBuf[0] = '\0';
  dwLen = GetModuleFileNameW(NULL, awcExe, (DWORD)(sizeof(awcExe) / sizeof(awcExe[0])));
  if ((0u == dwLen) || (dwLen >= (DWORD)(sizeof(awcExe) / sizeof(awcExe[0]))))
  {
    return DM_FAILD;
  }
  return af_win_wide_to_utf8(awcExe, pcBuf, uCap);
}

int af_plat_strcasecmp(dm_in const char *pcA, dm_in const char *pcB)
{
  if ((NULL == pcA) || (NULL == pcB))
  {
    return (pcA == pcB) ? 0 : ((NULL == pcA) ? -1 : 1);
  }
  return _stricmp(pcA, pcB);
}

bool_t af_plat_localtime(dm_in uint64 u64EpochSec, dm_out int *piYear, dm_out int *piMon,
                         dm_out int *piDay)
{
  time_t tVal = (time_t)u64EpochSec;
  struct tm stTm;

  if ((NULL == piYear) || (NULL == piMon) || (NULL == piDay))
  {
    return DM_FALSE;
  }
  if (0 != localtime_s(&stTm, &tVal))
  {
    return DM_FALSE;
  }
  *piYear = stTm.tm_year + 1900;
  *piMon = stTm.tm_mon + 1;
  *piDay = stTm.tm_mday;
  return DM_TRUE;
}

int af_plat_screensaver_get(dm_out int *piSec, dm_out bool_t *pbExists)
{
  UINT uSec = 0u;

  if ((NULL == piSec) || (NULL == pbExists)) { return DM_INVALID; }
  *piSec = 0;
  *pbExists = DM_FALSE;
  if (SystemParametersInfoW(SPI_GETSCREENSAVETIMEOUT, 0u, &uSec, 0u))
  {
    *piSec = (int)uSec;
    *pbExists = DM_TRUE;
  }
  return DM_SUCCESS;
}

int af_plat_screensaver_set(dm_in int iSec) { (void)iSec; return DM_SUCCESS; }
int af_plat_screensaver_delete(void) { return DM_SUCCESS; }

void af_plat_current_user(dm_out char *pcBuf, dm_in size_t uCap)
{
  wchar_t awcUser[256];
  DWORD dwLen = (DWORD)(sizeof(awcUser) / sizeof(awcUser[0]));

  if ((NULL == pcBuf) || (0u == uCap)) { return; }
  pcBuf[0] = '\0';
  if (GetUserNameW(awcUser, &dwLen)) { (void)af_win_wide_to_utf8(awcUser, pcBuf, uCap); }
}

void af_plat_host_name(dm_out char *pcBuf, dm_in size_t uCap)
{
  wchar_t awcHost[256];
  DWORD dwLen = (DWORD)(sizeof(awcHost) / sizeof(awcHost[0]));

  if ((NULL == pcBuf) || (0u == uCap)) { return; }
  if (GetComputerNameExW(ComputerNameDnsHostname, awcHost, &dwLen) &&
      (DM_SUCCESS == af_win_wide_to_utf8(awcHost, pcBuf, uCap)) && ('\0' != pcBuf[0]))
  {
    return;
  }
  snprintf(pcBuf, uCap, "Windows");
}
