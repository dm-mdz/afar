/**
 ******************************************************************************
 * @file    af_lin_svc.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux systemd --user 服务管理实现（install/uninstall/start/stop/status/run）。
 ******************************************************************************
 */

#define DM_LOG_MOD "lin_svc"

#include "af_lin_int.h"

#include <errno.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define AF_LIN_SVC_UNIT_NAME   "afar-agent.service"
#define AF_LIN_SVC_CMD_TMO_MS  8000u

typedef enum af__lin_svc_act
{
  AF_LIN_SVC_NONE = 0,
  AF_LIN_SVC_INSTALL = 1,
  AF_LIN_SVC_UNINSTALL = 2,
  AF_LIN_SVC_START = 3,
  AF_LIN_SVC_STOP = 4,
  AF_LIN_SVC_STATUS = 5,
  AF_LIN_SVC_RUN = 6
} af__lin_svc_act_et;

typedef struct af__lin_svc_req
{
  af__lin_svc_act_et eAct;
  char acExe[AF_PATH_MAX];
  char acDataDir[AF_PATH_MAX];
} af__lin_svc_req_st;

static bool_t af__lin_svc_skip_ctl(void)
{
  const char *pcVal = getenv("AFAR_SYSTEMD_SKIP_CTL");
  return ((NULL != pcVal) && ('1' == pcVal[0]) && ('\0' == pcVal[1])) ? DM_TRUE : DM_FALSE;
}

static int af__lin_svc_unit_dir(dm_out char *pcDir, dm_in size_t uCap)
{
  const char *pcOv = getenv("AFAR_SYSTEMD_UNIT_DIR");
  const char *pcXdg = NULL;
  const char *pcHome = NULL;
  struct passwd stPw;
  struct passwd *pstRes = NULL;
  char acPwBuf[512];
  int iN = 0;

  if ((NULL == pcDir) || (0u == uCap))
  {
    return DM_INVALID;
  }
  if ((NULL != pcOv) && ('\0' != pcOv[0]))
  {
    iN = snprintf(pcDir, uCap, "%s", pcOv);
    return ((iN > 0) && ((size_t)iN < uCap)) ? DM_SUCCESS : AF_ERR_TOO_BIG;
  }
  pcXdg = getenv("XDG_CONFIG_HOME");
  if ((NULL != pcXdg) && ('\0' != pcXdg[0]))
  {
    iN = snprintf(pcDir, uCap, "%s/systemd/user", pcXdg);
    return ((iN > 0) && ((size_t)iN < uCap)) ? DM_SUCCESS : AF_ERR_TOO_BIG;
  }
  pcHome = getenv("HOME");
  if ((NULL == pcHome) || ('\0' == pcHome[0]))
  {
    if ((0 == getpwuid_r(getuid(), &stPw, acPwBuf, sizeof(acPwBuf), &pstRes)) && (NULL != pstRes))
    {
      pcHome = pstRes->pw_dir;
    }
  }
  if ((NULL == pcHome) || ('\0' == pcHome[0]))
  {
    return DM_IO;
  }
  iN = snprintf(pcDir, uCap, "%s/.config/systemd/user", pcHome);
  return ((iN > 0) && ((size_t)iN < uCap)) ? DM_SUCCESS : AF_ERR_TOO_BIG;
}

static int af__lin_svc_unit_path(dm_out char *pcDir, dm_in size_t uDirCap, dm_out char *pcUnit,
                                 dm_in size_t uUnitCap)
{
  int iRc = af__lin_svc_unit_dir(pcDir, uDirCap);
  int iN = 0;

  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  iN = snprintf(pcUnit, uUnitCap, "%s/%s", pcDir, AF_LIN_SVC_UNIT_NAME);
  return ((iN > 0) && ((size_t)iN < uUnitCap)) ? DM_SUCCESS : AF_ERR_TOO_BIG;
}

static int af__lin_svc_run_ctl(dm_in const char *const *ppcArgv, dm_out char *pcOut,
                               dm_in size_t uCap, dm_out int *piExit)
{
  if (af__lin_svc_skip_ctl())
  {
    if ((NULL != pcOut) && (uCap > 0u)) { pcOut[0] = '\0'; }
    if (NULL != piExit) { *piExit = 0; }
    return DM_SUCCESS;
  }
  return af_plat_run_cmd_cancellable(ppcArgv, NULL, NULL, pcOut, uCap, AF_LIN_SVC_CMD_TMO_MS,
                                     piExit);
}

static bool_t af__lin_svc_path_safe(dm_in const char *pcStr)
{
  const char *pcP = pcStr;

  if (NULL == pcP) { return DM_TRUE; }
  while ('\0' != *pcP)
  {
    if (('\r' == *pcP) || ('\n' == *pcP) || ('"' == *pcP)) { return DM_FALSE; }
    pcP++;
  }
  return DM_TRUE;
}

static int af__lin_svc_format_unit(dm_in const char *pcExe, dm_in const char *pcDataDir,
                                   dm_out char *pcOut, dm_in size_t uCap)
{
  int iN = 0;

  if ((NULL == pcExe) || ('\0' == pcExe[0]) || (NULL == pcOut) || (0u == uCap))
  {
    return DM_INVALID;
  }
  if ((!af__lin_svc_path_safe(pcExe)) || (!af__lin_svc_path_safe(pcDataDir)))
  {
    return DM_INVALID;
  }
  if ((NULL != pcDataDir) && ('\0' != pcDataDir[0]))
  {
    iN = snprintf(pcOut, uCap,
                  "[Unit]\n"
                  "Description=Afar Remote Display Agent\n"
                  "After=graphical-session.target pipewire.service\n"
                  "\n"
                  "[Service]\n"
                  "Type=simple\n"
                  "ExecStart=\"%s\" run --data-dir \"%s\"\n"
                  "Restart=on-failure\n"
                  "RestartSec=3\n"
                  "\n"
                  "[Install]\n"
                  "WantedBy=graphical-session.target\n",
                  pcExe, pcDataDir);
  }
  else
  {
    iN = snprintf(pcOut, uCap,
                  "[Unit]\n"
                  "Description=Afar Remote Display Agent\n"
                  "After=graphical-session.target pipewire.service\n"
                  "\n"
                  "[Service]\n"
                  "Type=simple\n"
                  "ExecStart=\"%s\" run\n"
                  "Restart=on-failure\n"
                  "RestartSec=3\n"
                  "\n"
                  "[Install]\n"
                  "WantedBy=graphical-session.target\n",
                  pcExe);
  }
  return ((iN > 0) && ((size_t)iN < uCap)) ? DM_SUCCESS : AF_ERR_TOO_BIG;
}

static int af__lin_svc_parse_args(dm_in int argc, dm_in char **argv, dm_out af__lin_svc_req_st *pstReq)
{
  static const char *const k_apcActs[6] = {"install", "uninstall", "start",
                                           "stop",    "status",    "run"};
  int i = 0;

  memset(pstReq, 0, sizeof(*pstReq));
  if ((argc < 1) || (NULL == argv) || (NULL == argv[0]))
  {
    return DM_INVALID;
  }
  for (i = 0; i < 6; i++)
  {
    if (0 == strcmp(argv[0], k_apcActs[i]))
    {
      pstReq->eAct = (af__lin_svc_act_et)(i + 1);
      break;
    }
  }
  if (AF_LIN_SVC_NONE == pstReq->eAct)
  {
    return DM_INVALID;
  }
  for (i = 1; i < argc; i++)
  {
    if (NULL == argv[i]) { return DM_INVALID; }
    if (0 == strcmp(argv[i], "--data-dir"))
    {
      if (((i + 1) >= argc) || (NULL == argv[i + 1]) || ('\0' == argv[i + 1][0])) { return DM_INVALID; }
      snprintf(pstReq->acDataDir, sizeof(pstReq->acDataDir), "%s", argv[++i]);
    }
    else if (0 == strncmp(argv[i], "--data-dir=", 11u))
    {
      if ('\0' == argv[i][11]) { return DM_INVALID; }
      snprintf(pstReq->acDataDir, sizeof(pstReq->acDataDir), "%s", argv[i] + 11u);
    }
    else if (0 == strcmp(argv[i], "--exe"))
    {
      if (((i + 1) >= argc) || (NULL == argv[i + 1]) || ('\0' == argv[i + 1][0])) { return DM_INVALID; }
      snprintf(pstReq->acExe, sizeof(pstReq->acExe), "%s", argv[++i]);
    }
    else if (0 == strncmp(argv[i], "--exe=", 6u))
    {
      if ('\0' == argv[i][6]) { return DM_INVALID; }
      snprintf(pstReq->acExe, sizeof(pstReq->acExe), "%s", argv[i] + 6u);
    }
    else if ((AF_LIN_SVC_INSTALL == pstReq->eAct) && ('-' != argv[i][0]) &&
             ('\0' == pstReq->acExe[0]))
    {
      snprintf(pstReq->acExe, sizeof(pstReq->acExe), "%s", argv[i]);
    }
    else
    {
      return DM_INVALID;
    }
  }
  return DM_SUCCESS;
}

static int af__lin_svc_install(dm_in const af__lin_svc_req_st *pstReq)
{
  char acExe[AF_PATH_MAX];
  char acDir[AF_PATH_MAX];
  char acUnit[AF_PATH_MAX];
  char acBody[3072];
  char acOut[512];
  const char *apcReload[] = {"systemctl", "--user", "daemon-reload", NULL};
  const char *apcEnable[] = {"systemctl", "--user", "enable", "--now", AF_LIN_SVC_UNIT_NAME, NULL};
  int iExit = -1;
  int iRc = DM_SUCCESS;

  if ('\0' != pstReq->acExe[0])
  {
    snprintf(acExe, sizeof(acExe), "%s", pstReq->acExe);
  }
  else if (DM_SUCCESS != af_plat_exe_path(acExe, sizeof(acExe)))
  {
    fprintf(stderr, "service install failed: cannot resolve executable path\n");
    return DM_IO;
  }
  if (0 != access(acExe, X_OK))
  {
    fprintf(stderr, "service install failed: not executable: %s\n", acExe);
    return DM_INVALID;
  }
  iRc = af__lin_svc_unit_path(acDir, sizeof(acDir), acUnit, sizeof(acUnit));
  if (DM_SUCCESS != iRc) { return iRc; }
  iRc = af_plat_mkdir_private(acDir);
  if (DM_SUCCESS != iRc) { return iRc; }
  iRc = af__lin_svc_format_unit(acExe, pstReq->acDataDir, acBody, sizeof(acBody));
  if (DM_SUCCESS != iRc) { return iRc; }
  iRc = af_plat_write_atomic(acUnit, acBody, strlen(acBody));
  if (DM_SUCCESS != iRc)
  {
    fprintf(stderr, "service install failed: cannot write %s\n", acUnit);
    return iRc;
  }
  (void)chmod(acUnit, 0644);
  if ((DM_SUCCESS != af__lin_svc_run_ctl(apcReload, acOut, sizeof(acOut), &iExit)) || (0 != iExit))
  {
    fprintf(stderr, "service install failed: systemctl daemon-reload exited %d (%s)\n", iExit, acOut);
    return DM_FAILD;
  }
  if ((DM_SUCCESS != af__lin_svc_run_ctl(apcEnable, acOut, sizeof(acOut), &iExit)) || (0 != iExit))
  {
    fprintf(stderr, "service install failed: systemctl enable --now exited %d (%s)\n", iExit, acOut);
    return DM_FAILD;
  }
  printf("service %s installed (%s)\n", AF_LIN_SVC_UNIT_NAME, acUnit);
  return DM_SUCCESS;
}

static int af__lin_svc_uninstall(void)
{
  char acDir[AF_PATH_MAX];
  char acUnit[AF_PATH_MAX];
  char acOut[512];
  const char *apcDisable[] = {"systemctl", "--user", "disable", "--now", AF_LIN_SVC_UNIT_NAME, NULL};
  const char *apcReload[] = {"systemctl", "--user", "daemon-reload", NULL};
  int iExit = -1;
  int iRc = DM_SUCCESS;

  iRc = af__lin_svc_unit_path(acDir, sizeof(acDir), acUnit, sizeof(acUnit));
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  (void)af__lin_svc_run_ctl(apcDisable, acOut, sizeof(acOut), &iExit);
  if ((0 != unlink(acUnit)) && (ENOENT != errno))
  {
    fprintf(stderr, "service uninstall failed: cannot remove %s\n", acUnit);
    return DM_IO;
  }
  (void)af__lin_svc_run_ctl(apcReload, acOut, sizeof(acOut), &iExit);
  printf("service %s uninstalled\n", AF_LIN_SVC_UNIT_NAME);
  return DM_SUCCESS;
}

static int af__lin_svc_start_stop(dm_in bool_t bStart)
{
  const char *apcArgv[5] = {"systemctl", "--user", bStart ? "start" : "stop",
                            AF_LIN_SVC_UNIT_NAME, NULL};
  char acOut[512];
  int iExit = -1;

  if ((DM_SUCCESS != af__lin_svc_run_ctl(apcArgv, acOut, sizeof(acOut), &iExit)) || (0 != iExit))
  {
    fprintf(stderr, "service %s failed (exit=%d): %s\n", bStart ? "start" : "stop", iExit, acOut);
    return DM_FAILD;
  }
  printf("service %s %s\n", AF_LIN_SVC_UNIT_NAME, bStart ? "started" : "stopped");
  return DM_SUCCESS;
}

static void af__lin_trim_eol(dm_io char *pcStr)
{
  size_t uLen = strlen(pcStr);
  while ((uLen > 0u) && (('\n' == pcStr[uLen - 1u]) || ('\r' == pcStr[uLen - 1u])))
  {
    pcStr[--uLen] = '\0';
  }
}

static int af__lin_svc_status(void)
{
  char acDir[AF_PATH_MAX];
  char acUnit[AF_PATH_MAX];
  char acState[128] = "not_installed";
  char acPid[64] = "0";
  const char *apcActive[] = {"systemctl", "--user", "is-active", AF_LIN_SVC_UNIT_NAME, NULL};
  const char *apcPid[] = {"systemctl", "--user", "show", "-p", "MainPID", "--value",
                          AF_LIN_SVC_UNIT_NAME, NULL};
  int iExit = -1;
  bool_t bInstalled = DM_FALSE;

  if (DM_SUCCESS != af__lin_svc_unit_path(acDir, sizeof(acDir), acUnit, sizeof(acUnit)))
  {
    return DM_IO;
  }
  bInstalled = af_plat_file_exists(acUnit);
  if (bInstalled)
  {
    if (DM_SUCCESS == af__lin_svc_run_ctl(apcActive, acState, sizeof(acState), &iExit))
    {
      af__lin_trim_eol(acState);
      if ('\0' == acState[0])
      {
        snprintf(acState, sizeof(acState), "installed");
      }
    }
    if (DM_SUCCESS == af__lin_svc_run_ctl(apcPid, acPid, sizeof(acPid), &iExit))
    {
      af__lin_trim_eol(acPid);
      if ('\0' == acPid[0])
      {
        snprintf(acPid, sizeof(acPid), "0");
      }
    }
  }
  printf("service: %s\nstatus: %s\npid: %s\nunit: %s\n", AF_LIN_SVC_UNIT_NAME, acState, acPid,
         acUnit);
  return DM_SUCCESS;
}

static int af__lin_svc_run(dm_in const af__lin_svc_req_st *pstReq)
{
  char acExe[AF_PATH_MAX];
  char *apcExec[5];
  int iN = 0;

  if (DM_SUCCESS != af_plat_exe_path(acExe, sizeof(acExe)))
  {
    return DM_IO;
  }
  apcExec[iN++] = acExe;
  apcExec[iN++] = (char *)"run";
  if ('\0' != pstReq->acDataDir[0])
  {
    apcExec[iN++] = (char *)"--data-dir";
    apcExec[iN++] = (char *)(uintptr_t)pstReq->acDataDir;
  }
  apcExec[iN] = NULL;
  (void)execv(acExe, apcExec);
  return DM_IO;
}

int af_plat_service_cmd(dm_in int argc, dm_in char **argv)
{
  af__lin_svc_req_st stReq;

  if (DM_SUCCESS != af__lin_svc_parse_args(argc, argv, &stReq))
  {
    fprintf(stderr, "usage: afar-agent service <install|uninstall|start|stop|status|run> "
                    "[--data-dir <dir>]\n");
    return DM_INVALID;
  }
  if (AF_LIN_SVC_INSTALL == stReq.eAct) { return af__lin_svc_install(&stReq); }
  if (AF_LIN_SVC_UNINSTALL == stReq.eAct) { return af__lin_svc_uninstall(); }
  if (AF_LIN_SVC_START == stReq.eAct) { return af__lin_svc_start_stop(DM_TRUE); }
  if (AF_LIN_SVC_STOP == stReq.eAct) { return af__lin_svc_start_stop(DM_FALSE); }
  if (AF_LIN_SVC_STATUS == stReq.eAct) { return af__lin_svc_status(); }
  return af__lin_svc_run(&stReq);
}
