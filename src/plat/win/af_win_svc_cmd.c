/**
 ******************************************************************************
 * @file    af_win_svc_cmd.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows LocalSystem SCM 系统服务管理子命令（install/uninstall/start/stop/status）。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_svc"

#include "af_win_int.h"

#include <wtsapi32.h>

#include <stdio.h>
#include <string.h>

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
    if (!QueryServiceStatusEx(hSvc, SC_STATUS_PROCESS_INFO, (LPBYTE)&stSsp, (DWORD)sizeof(stSsp),
                              &dwNeed))
    {
      return DM_FALSE;
    }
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
  SC_ACTION astAct[3] = {{SC_ACTION_RESTART, 1000u}, {SC_ACTION_RESTART, 2000u},
                         {SC_ACTION_RESTART, 5000u}};
  SERVICE_FAILURE_ACTIONSW stFail;

  if (DM_SUCCESS != af_plat_exe_path(acExe, sizeof(acExe))) { return DM_IO; }
  af_win_svc_sanitize_path(acExe, acExeC, sizeof(acExeC));
  if ((NULL != pcExplicitDir) && ('\0' != pcExplicitDir[0]))
  {
    snprintf(acDir, sizeof(acDir), "%s", pcExplicitDir);
    af_win_svc_sanitize_path(acDir, acDirC, sizeof(acDirC));
    snprintf(acBin, sizeof(acBin), "\"%s\" service run --data-dir \"%s\"", acExeC, acDirC);
  }
  else
  {
    (void)af_plat_default_data_dir(acDir, sizeof(acDir));
    snprintf(acBin, sizeof(acBin), "\"%s\" service run", acExeC);
  }
  if (DM_SUCCESS != af_win_utf8_to_wide(acBin, awcBin, sizeof(awcBin) / sizeof(awcBin[0])))
  {
    return DM_INVALID;
  }
  hScm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CREATE_SERVICE | SC_MANAGER_CONNECT);
  if (NULL == hScm)
  {
    fprintf(stderr, "service install failed: SCM err=%lu (Admin required)\n",
            (unsigned long)GetLastError());
    return DM_FAILD;
  }
  (void)af_win_svc_write_reg_dir(acDir);
  hSvc = CreateServiceW(hScm, AF_WIN_SVC_NAME, AF_WIN_SVC_DISP_NAME, SERVICE_ALL_ACCESS,
                        SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, awcBin,
                        NULL, NULL, NULL, NULL, NULL);
  if ((NULL == hSvc) && (ERROR_SERVICE_EXISTS == GetLastError()))
  {
    hSvc = OpenServiceW(hScm, AF_WIN_SVC_NAME, SERVICE_CHANGE_CONFIG | SERVICE_QUERY_STATUS);
    if ((NULL != hSvc) && !ChangeServiceConfigW(hSvc, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
                                                SERVICE_ERROR_NORMAL, awcBin, NULL, NULL, NULL,
                                                NULL, NULL, AF_WIN_SVC_DISP_NAME))
    {
      (void)CloseServiceHandle(hSvc);
      hSvc = NULL;
    }
  }
  if (NULL == hSvc)
  {
    fprintf(stderr, "service install failed: err=%lu\n", (unsigned long)GetLastError());
    (void)CloseServiceHandle(hScm);
    return DM_FAILD;
  }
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

  if (NULL == hScm)
  {
    fprintf(stderr, "service uninstall failed: SCM err=%lu\n", (unsigned long)GetLastError());
    return DM_FAILD;
  }
  hSvc = OpenServiceW(hScm, AF_WIN_SVC_NAME, DELETE | SERVICE_STOP | SERVICE_QUERY_STATUS);
  if (NULL == hSvc)
  {
    DWORD dwErr = GetLastError();
    (void)CloseServiceHandle(hScm);
    if (ERROR_SERVICE_DOES_NOT_EXIST == dwErr)
    {
      printf("service AfarService not installed\n");
      return DM_SUCCESS;
    }
    fprintf(stderr, "service uninstall failed: OpenService err=%lu\n", (unsigned long)dwErr);
    return DM_FAILD;
  }
  if (ControlService(hSvc, SERVICE_CONTROL_STOP, &stStat))
  {
    (void)af__svc_wait_state(hSvc, SERVICE_STOPPED, 5000u);
  }
  bDel = DeleteService(hSvc);
  (void)CloseServiceHandle(hSvc);
  (void)CloseServiceHandle(hScm);
  if (!bDel)
  {
    fprintf(stderr, "service uninstall failed: DeleteService err=%lu\n",
            (unsigned long)GetLastError());
    return DM_FAILD;
  }
  printf("service AfarService uninstalled\n");
  return DM_SUCCESS;
}

static int af__svc_cmd_start_stop(dm_in bool_t bStart)
{
  SC_HANDLE hScm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT), hSvc = NULL;
  SERVICE_STATUS stStat;
  bool_t bOk = DM_FALSE;

  if (NULL == hScm) { return DM_FAILD; }
  hSvc = OpenServiceW(hScm, AF_WIN_SVC_NAME,
                      (bStart ? SERVICE_START : SERVICE_STOP) | SERVICE_QUERY_STATUS);
  if (NULL == hSvc)
  {
    fprintf(stderr, "service %s failed: OpenService err=%lu\n", bStart ? "start" : "stop",
            (unsigned long)GetLastError());
    (void)CloseServiceHandle(hScm);
    return DM_FAILD;
  }
  if (bStart && (StartServiceW(hSvc, 0u, NULL) || (ERROR_SERVICE_ALREADY_RUNNING == GetLastError())))
  {
    bOk = af__svc_wait_state(hSvc, SERVICE_RUNNING, 10000u);
  }
  else if ((!bStart) &&
           (ControlService(hSvc, SERVICE_CONTROL_STOP, &stStat) ||
            (ERROR_SERVICE_NOT_ACTIVE == GetLastError())))
  {
    bOk = af__svc_wait_state(hSvc, SERVICE_STOPPED, 10000u);
  }
  (void)CloseServiceHandle(hSvc);
  (void)CloseServiceHandle(hScm);
  if (!bOk)
  {
    fprintf(stderr, "service %s failed (err=%lu)\n", bStart ? "start" : "stop",
            (unsigned long)GetLastError());
    return DM_FAILD;
  }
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
  (void)af_win_svc_read_reg_dir(acRegDir, sizeof(acRegDir));
  if (NULL != hScm)
  {
    SC_HANDLE hSvc = OpenServiceW(hScm, AF_WIN_SVC_NAME, SERVICE_QUERY_STATUS);
    if (NULL != hSvc)
    {
      SERVICE_STATUS_PROCESS stSsp;
      DWORD dwNeed = 0u;
      memset(&stSsp, 0, sizeof(stSsp));
      if (QueryServiceStatusEx(hSvc, SC_STATUS_PROCESS_INFO, (LPBYTE)&stSsp, (DWORD)sizeof(stSsp),
                               &dwNeed))
      {
        pcState = af__svc_state_str(stSsp.dwCurrentState);
        dwPid = stSsp.dwProcessId;
      }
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

int af_win_svc_cmd_exec(dm_in int iAct, dm_in const char *pcExplicitDir)
{
  if (AF_WIN_SVC_ACT_INSTALL == iAct) { return af__svc_cmd_install(pcExplicitDir); }
  if (AF_WIN_SVC_ACT_UNINSTALL == iAct) { return af__svc_cmd_uninstall(); }
  if (AF_WIN_SVC_ACT_START == iAct) { return af__svc_cmd_start_stop(DM_TRUE); }
  if (AF_WIN_SVC_ACT_STOP == iAct) { return af__svc_cmd_start_stop(DM_FALSE); }
  if (AF_WIN_SVC_ACT_STATUS == iAct) { return af__svc_cmd_status(); }
  return DM_INVALID;
}
