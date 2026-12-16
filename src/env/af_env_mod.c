/**
 ******************************************************************************
 * @file    af_env_mod.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   af_env DM 模块（ModID 21）：6 项只读环境探测、防重入合并、可取消子进程与 60s 巡检。
 ******************************************************************************
 */

#define DM_LOG_MOD "env"

#include "af_env.h"
#include "../af_modules.h"
#include "../plat/af_plat.h"

#include <dm/adapter.h>
#include <dm/log.h>
#include <dm/mem.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AF_ENV_POLL_MS        60000u
#define AF_ENV_FAST_POLL_MS   2500u
#define AF_ENV_FAST_WIN_MS    120000u
#define AF_ENV_CMD_TIMEOUT    5000u
#define AF_ENV_TCP_TIMEOUT    2000u
#define AF_ENV_OUT_CAP        8192u
#define AF_ENV_LINK_FAST_PERM AF_MOD_LINKID(AF_MOD_ENV, 0x02u)

typedef struct af__env_job
{
  af_env_hooks_st stHooks;
  char acSshDir[512];
  char acPlistPath[512];
  char acExePath[512];
  af_env_snap_st stSnap;
  bool_t bCancelled;
} af__env_job_st;

static af_env_snap_st g_stEnvSnap;
static af_env_hooks_st g_stEnvHooks;
static bool_t g_bEnvProbing = DM_FALSE;
static bool_t g_bEnvNeedReprobe = DM_FALSE;
static bool_t g_bEnvDraining = DM_FALSE;
static uint32 g_u32EnvTimerId = 0u;
static uint32 g_u32EnvFastTimerId = 0u;
static uint64 g_u64EnvFastUntilMs = 0u;
static int g_iEnvDrainHold = -1;
static bool_t g_bEnvLastLocked = DM_FALSE;
static bool_t g_bEnvLockKnown = DM_FALSE;

/* ============================ 纯解析函数 ============================ */

static const char *af__strcasestr(dm_in const char *pcHay, dm_in const char *pcNeedle)
{
  size_t uNLen = 0u;

  if ((NULL == pcHay) || (NULL == pcNeedle))
  {
    return NULL;
  }
  uNLen = strlen(pcNeedle);
  if (0u == uNLen)
  {
    return pcHay;
  }
  while ('\0' != *pcHay)
  {
    size_t i = 0u;
    while ((i < uNLen) && (tolower((unsigned char)pcHay[i]) == tolower((unsigned char)pcNeedle[i])))
    {
      i++;
    }
    if (i == uNLen)
    {
      return pcHay;
    }
    pcHay++;
  }
  return NULL;
}

static bool_t af__env_realpath(dm_in const char *pcPath, dm_out char *pcOut, dm_in size_t uCap)
{
  dm_fs_st stReq;
  const char *pcPtr = NULL;

  if ((NULL == pcPath) || (NULL == pcOut) || (0u == uCap)) { return DM_FALSE; }
  memset(&stReq, 0, sizeof(stReq));
  pcPtr = (0 == dm_fs_realpath(NULL, &stReq, pcPath, NULL))
              ? (const char *)dm_fs_get_ptr(&stReq)
              : NULL;
  if ((NULL != pcPtr) && (strlen(pcPtr) < uCap))
  {
    snprintf(pcOut, uCap, "%s", pcPtr);
    dm_fs_req_cleanup(&stReq);
    return DM_TRUE;
  }
  dm_fs_req_cleanup(&stReq);
  return DM_FALSE;
}

bool_t af_env_parse_agent_plist(dm_in const char *pcXml, dm_in const char *pcExePath)
{
  const char *pcKey = NULL;
  const char *pcArr = NULL;
  const char *pcS = NULL;
  const char *pcE = NULL;
  char acFound[AF_PATH_MAX];
  char acRealA[AF_PATH_MAX];
  char acRealB[AF_PATH_MAX];
  size_t uLen = 0u;

  if ((NULL == pcXml) || (NULL == pcExePath) || ('\0' == pcExePath[0])) { return DM_FALSE; }
  pcKey = strstr(pcXml, "<key>ProgramArguments</key>");
  pcArr = (NULL != pcKey) ? strstr(pcKey, "<array>") : NULL;
  pcS = (NULL != pcArr) ? strstr(pcArr, "<string>") : NULL;
  if (NULL == pcS) { return DM_FALSE; }
  pcS += 8;
  pcE = strstr(pcS, "</string>");
  if (NULL == pcE) { return DM_FALSE; }
  while ((pcS < pcE) && (0 != isspace((unsigned char)*pcS))) { pcS++; }
  while ((pcE > pcS) && (0 != isspace((unsigned char)pcE[-1]))) { pcE--; }
  uLen = (size_t)(pcE - pcS);
  if ((0u == uLen) || (uLen >= sizeof(acFound))) { return DM_FALSE; }
  memcpy(acFound, pcS, uLen);
  acFound[uLen] = '\0';
  if (0 == strcmp(acFound, pcExePath)) { return DM_TRUE; }
  if (af__env_realpath(acFound, acRealA, sizeof(acRealA)) &&
      af__env_realpath(pcExePath, acRealB, sizeof(acRealB)))
  {
    return (0 == strcmp(acRealA, acRealB)) ? DM_TRUE : DM_FALSE;
  }
  return DM_FALSE;
}

bool_t af_env_parse_launchctl_ok(dm_in int iExitCode, dm_in const char *pcOut)
{
  if (0 != iExitCode) { return DM_FALSE; }
  if ((NULL != pcOut) && (NULL != af__strcasestr(pcOut, "could not find service")))
  {
    return DM_FALSE;
  }
  return DM_TRUE;
}

bool_t af_env_parse_fw_global_off(dm_in int iExitCode, dm_in const char *pcOut)
{
  if ((0 != iExitCode) || (NULL == pcOut)) { return DM_FALSE; }
  return ((NULL != af__strcasestr(pcOut, "state = 0")) ||
          (NULL != af__strcasestr(pcOut, "disabled")))
             ? DM_TRUE
             : DM_FALSE;
}

bool_t af_env_parse_fw_app_permitted(dm_in int iExitCode, dm_in const char *pcOut)
{
  if ((0 != iExitCode) || (NULL == pcOut)) { return DM_FALSE; }
  return ((NULL != af__strcasestr(pcOut, "permitted")) &&
          (NULL == af__strcasestr(pcOut, "blocked")))
             ? DM_TRUE
             : DM_FALSE;
}

bool_t af_env_parse_pmset_autorestart(dm_in const char *pcOut)
{
  const char *pcLine = pcOut;

  if (NULL == pcOut)
  {
    return DM_FALSE;
  }
  while ('\0' != *pcLine)
  {
    const char *pcP = pcLine;
    const char *pcNext = strchr(pcLine, '\n');
    while ((' ' == *pcP) || ('\t' == *pcP))
    {
      pcP++;
    }
    if ((0 == strncmp(pcP, "autorestart", 11u)) && ((' ' == pcP[11]) || ('\t' == pcP[11])))
    {
      pcP += 11;
      while ((' ' == *pcP) || ('\t' == *pcP))
      {
        pcP++;
      }
      if (('1' == pcP[0]) && (('\0' == pcP[1]) || ('\r' == pcP[1]) || ('\n' == pcP[1]) ||
                              (' ' == pcP[1]) || ('\t' == pcP[1])))
      {
        return DM_TRUE;
      }
    }
    if (NULL == pcNext)
    {
      break;
    }
    pcLine = pcNext + 1;
  }
  return DM_FALSE;
}

bool_t af_env_parse_filevault(dm_in int iExitCode, dm_in const char *pcOut)
{
  if ((0 != iExitCode) || (NULL == pcOut))
  {
    return DM_FALSE;
  }
  return ((NULL != af__strcasestr(pcOut, "true")) && (NULL == af__strcasestr(pcOut, "false")))
             ? DM_TRUE
             : DM_FALSE;
}

bool_t af_env_parse_autologin(dm_in int iExitCode, dm_in const char *pcOut)
{
  const char *pcP = pcOut;

  if ((0 != iExitCode) || (NULL == pcOut))
  {
    return DM_FALSE;
  }
  while (('\0' != *pcP) && (0 != isspace((unsigned char)*pcP)))
  {
    pcP++;
  }
  return ('\0' != *pcP) ? DM_TRUE : DM_FALSE;
}

uint32 af_env_parse_ssh_pub(dm_in const char *pcText, dm_out char aacOut[][AF_SSH_KEY_LEN],
                            dm_io uint32 *pu32Cnt, dm_in uint32 u32Cap)
{
  const char *pcLine = pcText;
  uint32 u32Added = 0u;

  if ((NULL == pcText) || (NULL == aacOut) || (NULL == pu32Cnt))
  {
    return 0u;
  }
  while (('\0' != *pcLine) && (*pu32Cnt < u32Cap))
  {
    const char *pcNext = strchr(pcLine, '\n');
    const char *pcEnd = (NULL != pcNext) ? pcNext : (pcLine + strlen(pcLine));
    const char *pcT1 = pcLine;
    const char *pcT1End = NULL;
    const char *pcT2 = NULL;
    const char *pcT2End = NULL;

    while ((pcT1 < pcEnd) && ((' ' == *pcT1) || ('\t' == *pcT1) || ('\r' == *pcT1)))
    {
      pcT1++;
    }
    if ((pcT1 < pcEnd) && ('#' != *pcT1))
    {
      pcT1End = pcT1;
      while ((pcT1End < pcEnd) && (0 == isspace((unsigned char)*pcT1End)))
      {
        pcT1End++;
      }
      pcT2 = pcT1End;
      while ((pcT2 < pcEnd) && ((' ' == *pcT2) || ('\t' == *pcT2)))
      {
        pcT2++;
      }
      pcT2End = pcT2;
      while ((pcT2End < pcEnd) && (0 == isspace((unsigned char)*pcT2End)))
      {
        pcT2End++;
      }
      if ((pcT1End > pcT1) && (pcT2End > pcT2))
      {
        size_t uL1 = (size_t)(pcT1End - pcT1);
        size_t uL2 = (size_t)(pcT2End - pcT2);
        if ((uL1 + 1u + uL2) < AF_SSH_KEY_LEN)
        {
          memcpy(aacOut[*pu32Cnt], pcT1, uL1);
          aacOut[*pu32Cnt][uL1] = ' ';
          memcpy(aacOut[*pu32Cnt] + uL1 + 1u, pcT2, uL2);
          aacOut[*pu32Cnt][uL1 + 1u + uL2] = '\0';
          (*pu32Cnt)++;
          u32Added++;
        }
      }
    }
    if (NULL == pcNext)
    {
      break;
    }
    pcLine = pcNext + 1;
  }
  return u32Added;
}

/* ============================ 底层命令与探测执行 ============================ */

static int af__default_run_cmd(dm_in const char *const *ppcArgv,
                               dm_in const _Atomic bool_t *pbCancel, dm_out char *pcOut,
                               dm_in size_t uOutCap, dm_in uint32 u32TimeoutMs,
                               dm_out int *piExitCode)
{
  return af_plat_run_cmd_cancellable(ppcArgv, NULL, pbCancel, pcOut, uOutCap, u32TimeoutMs,
                                     piExitCode);
}

static bool_t af__default_tcp_probe(dm_in const char *pcIp, dm_in uint16 u16Port,
                                    dm_in uint32 u32TimeoutMs, dm_in const _Atomic bool_t *pbCancel)
{
  return (DM_SUCCESS == af_plat_tcp_probe(pcIp, u16Port, u32TimeoutMs, pbCancel)) ? DM_TRUE
                                                                                  : DM_FALSE;
}

static bool_t af__read_small_file(dm_in const char *pcPath, dm_out char *pcBuf, dm_in size_t uCap)
{
  uint8 *pu8Raw = NULL;
  size_t uLen = 0u;
  size_t uCopy = 0u;

  if ((NULL == pcPath) || (NULL == pcBuf) || (uCap < 2u))
  {
    return DM_FALSE;
  }
  if (DM_SUCCESS != af_plat_read_file(pcPath, uCap - 1u, &pu8Raw, &uLen))
  {
    return DM_FALSE;
  }
  uCopy = (uLen < (uCap - 1u)) ? uLen : (uCap - 1u);
  if (uCopy > 0u)
  {
    memcpy(pcBuf, pu8Raw, uCopy);
  }
  pcBuf[uCopy] = '\0';
  dm_free_tag(pu8Raw);
  return (uCopy > 0u) ? DM_TRUE : DM_FALSE;
}

static bool_t af__probe_agent(dm_in const af__env_job_st *pstJob, dm_in af_env_cmd_fn pfCmd,
                              dm_out char *pcBuf, dm_in size_t uBufCap)
{
  char acTarget[64];
  int iExit = -1;
  bool_t bPlistOk = DM_FALSE;

  if (af__read_small_file(pstJob->acPlistPath, pcBuf, uBufCap))
  {
    bPlistOk = af_env_parse_agent_plist(pcBuf, pstJob->acExePath);
    if ((!bPlistOk) && (0 == strncmp(pcBuf, "bplist", 6u)))
    {
      const char *apcPl[] = {"/usr/bin/plutil",   "-convert", "xml1", "-o", "-",
                             pstJob->acPlistPath, NULL};
      if ((DM_SUCCESS ==
           pfCmd(apcPl, &g_bAfQuitting, pcBuf, uBufCap, AF_ENV_CMD_TIMEOUT, &iExit)) &&
          (0 == iExit))
      {
        bPlistOk = af_env_parse_agent_plist(pcBuf, pstJob->acExePath);
      }
    }
  }
  if (!bPlistOk || atomic_load(&g_bAfQuitting))
  {
    return DM_FALSE;
  }
  snprintf(acTarget, sizeof(acTarget), "gui/%u/com.afar.agent", (unsigned)af_plat_user_id());
  {
    const char *apcLc[] = {"/bin/launchctl", "print", acTarget, NULL};
    if (DM_SUCCESS != pfCmd(apcLc, &g_bAfQuitting, pcBuf, uBufCap, AF_ENV_CMD_TIMEOUT, &iExit))
    {
      return DM_FALSE;
    }
  }
  return af_env_parse_launchctl_ok(iExit, pcBuf);
}

static bool_t af__probe_fw(dm_in const af__env_job_st *pstJob, dm_in af_env_cmd_fn pfCmd,
                           dm_out char *pcBuf, dm_in size_t uBufCap)
{
  int iExit = -1;
  const char *apcGlobal[] = {"/usr/libexec/ApplicationFirewall/socketfilterfw", "--getglobalstate",
                             NULL};
  const char *apcApp[] = {"/usr/libexec/ApplicationFirewall/socketfilterfw", "--getappblocked",
                          pstJob->acExePath, NULL};

  if (DM_SUCCESS != pfCmd(apcGlobal, &g_bAfQuitting, pcBuf, uBufCap, AF_ENV_CMD_TIMEOUT, &iExit))
  {
    return DM_FALSE;
  }
  if (af_env_parse_fw_global_off(iExit, pcBuf))
  {
    return DM_TRUE;
  }
  if (atomic_load(&g_bAfQuitting))
  {
    return DM_FALSE;
  }
  if (DM_SUCCESS != pfCmd(apcApp, &g_bAfQuitting, pcBuf, uBufCap, AF_ENV_CMD_TIMEOUT, &iExit))
  {
    return DM_FALSE;
  }
  return af_env_parse_fw_app_permitted(iExit, pcBuf);
}

static void af__probe_ssh_keys(dm_in const char *pcSshDir, dm_io af_env_snap_st *pstSnap,
                               dm_out char *pcBuf, dm_in size_t uBufCap)
{
  static const char *const apcFiles[3] = {"ssh_host_ecdsa_key.pub", "ssh_host_rsa_key.pub",
                                          "ssh_host_ed25519_key.pub"};
  char acPath[600];
  int i = 0;

  for (i = 0; i < 3; i++)
  {
    snprintf(acPath, sizeof(acPath), "%s/%s", pcSshDir, apcFiles[i]);
    if (af__read_small_file(acPath, pcBuf, uBufCap))
    {
      (void)af_env_parse_ssh_pub(pcBuf, pstSnap->aacSshKeys, &pstSnap->u32SshKeyCnt,
                                 AF_SSH_KEYS_MAX);
    }
  }
}

static void af__env_work_plat(dm_io af__env_job_st *pstJob)
{
  af_plat_env_info_st stInfo;
  uint32 i = 0u;

  if (DM_SUCCESS != af_plat_env_probe(pstJob->acExePath, &g_bAfQuitting, &stInfo))
  {
    pstJob->bCancelled = atomic_load(&g_bAfQuitting);
    return;
  }
  pstJob->stSnap.bAgent = stInfo.bAgent;
  pstJob->stSnap.bFw = stInfo.bFw;
  pstJob->stSnap.bAutoRestart = stInfo.bAutoRestart;
  pstJob->stSnap.bFileVault = stInfo.bFileVault;
  pstJob->stSnap.bAutoLogin = stInfo.bAutoLogin;
  pstJob->stSnap.bRemoteLogin = stInfo.bRemoteLogin;
  snprintf(pstJob->stSnap.acUser, sizeof(pstJob->stSnap.acUser), "%s", stInfo.acUser);
  pstJob->stSnap.u32SshKeyCnt =
      (stInfo.u32SshKeyCnt <= AF_SSH_KEYS_MAX) ? stInfo.u32SshKeyCnt : AF_SSH_KEYS_MAX;
  for (i = 0u; i < pstJob->stSnap.u32SshKeyCnt; i++)
  {
    snprintf(pstJob->stSnap.aacSshKeys[i], AF_SSH_KEY_LEN, "%s", stInfo.aacSshKeys[i]);
  }
  pstJob->stSnap.bPermSc = (NULL != pstJob->stHooks.pfPermSc) ? pstJob->stHooks.pfPermSc()
                                                              : stInfo.bPermSc;
  pstJob->stSnap.bPermAx = (NULL != pstJob->stHooks.pfPermAx) ? pstJob->stHooks.pfPermAx()
                                                              : stInfo.bPermAx;
  pstJob->bCancelled = atomic_load(&g_bAfQuitting);
}

static void af__env_work(dm_io void *pvArg)
{
  af__env_job_st *pstJob = (af__env_job_st *)pvArg;
  af_env_cmd_fn pfCmd =
      (NULL != pstJob->stHooks.pfRunCmd) ? pstJob->stHooks.pfRunCmd : af__default_run_cmd;
  af_env_tcp_probe_fn pfTcp =
      (NULL != pstJob->stHooks.pfTcpProbe) ? pstJob->stHooks.pfTcpProbe : af__default_tcp_probe;
  char *pcBuf = NULL;
  int iExit = -1;

  if ((NULL == pstJob->stHooks.pfRunCmd) && (NULL == pstJob->stHooks.pfTcpProbe))
  {
    af__env_work_plat(pstJob);
    return;
  }
  pcBuf = (char *)dm_malloc_tag(AF_ENV_OUT_CAP, AF_TAG_JSON);

  if (NULL == pcBuf)
  {
    pstJob->bCancelled = DM_TRUE;
    return;
  }
  af_plat_current_user(pstJob->stSnap.acUser, sizeof(pstJob->stSnap.acUser));

  if (!atomic_load(&g_bAfQuitting))
  {
    pstJob->stSnap.bAgent = af__probe_agent(pstJob, pfCmd, pcBuf, AF_ENV_OUT_CAP);
  }
  if (!atomic_load(&g_bAfQuitting))
  {
    pstJob->stSnap.bFw = af__probe_fw(pstJob, pfCmd, pcBuf, AF_ENV_OUT_CAP);
  }
  if (!atomic_load(&g_bAfQuitting))
  {
    const char *apcPm[] = {"/usr/bin/pmset", "-g", NULL};
    if ((DM_SUCCESS ==
         pfCmd(apcPm, &g_bAfQuitting, pcBuf, AF_ENV_OUT_CAP, AF_ENV_CMD_TIMEOUT, &iExit)) &&
        (0 == iExit))
    {
      pstJob->stSnap.bAutoRestart = af_env_parse_pmset_autorestart(pcBuf);
    }
  }
  if (!atomic_load(&g_bAfQuitting))
  {
    const char *apcFv[] = {"/usr/bin/fdesetup", "isactive", NULL};
    if (DM_SUCCESS ==
        pfCmd(apcFv, &g_bAfQuitting, pcBuf, AF_ENV_OUT_CAP, AF_ENV_CMD_TIMEOUT, &iExit))
    {
      pstJob->stSnap.bFileVault = af_env_parse_filevault(iExit, pcBuf);
    }
  }
  if (!atomic_load(&g_bAfQuitting))
  {
    const char *apcAl[] = {"/usr/bin/defaults", "read",
                           "/Library/Preferences/com.apple.loginwindow", "autoLoginUser", NULL};
    if (DM_SUCCESS ==
        pfCmd(apcAl, &g_bAfQuitting, pcBuf, AF_ENV_OUT_CAP, AF_ENV_CMD_TIMEOUT, &iExit))
    {
      pstJob->stSnap.bAutoLogin = af_env_parse_autologin(iExit, pcBuf);
    }
  }
  if (!atomic_load(&g_bAfQuitting))
  {
    pstJob->stSnap.bRemoteLogin = pfTcp("127.0.0.1", 22u, AF_ENV_TCP_TIMEOUT, &g_bAfQuitting);
  }
  if (!atomic_load(&g_bAfQuitting))
  {
    af__probe_ssh_keys(pstJob->acSshDir, &pstJob->stSnap, pcBuf, AF_ENV_OUT_CAP);
    pstJob->stSnap.bPermSc = (NULL != pstJob->stHooks.pfPermSc)
                                 ? pstJob->stHooks.pfPermSc()
                                 : af_plat_perm_screen_capture();
    pstJob->stSnap.bPermAx = (NULL != pstJob->stHooks.pfPermAx)
                                 ? pstJob->stHooks.pfPermAx()
                                 : af_plat_perm_accessibility();
  }
  pstJob->bCancelled = atomic_load(&g_bAfQuitting);
  dm_free_tag(pcBuf);
}

static void af__env_stop_fast_poll(void)
{
  if (0u != g_u32EnvFastTimerId)
  {
    (void)af_rt_timer_del(g_u32EnvFastTimerId);
    g_u32EnvFastTimerId = 0u;
  }
  g_u64EnvFastUntilMs = 0u;
}

static void af__env_log_transitions(dm_in bool_t bWasReady, dm_in bool_t bPrevSc,
                                    dm_in bool_t bPrevAx)
{
  bool_t bLocked = af_plat_is_screen_locked();

  if ((!bWasReady) || (g_stEnvSnap.bPermSc != bPrevSc) || (g_stEnvSnap.bPermAx != bPrevAx))
  {
    DM_LOG_INFO("env perms state (sc=%d ax=%d)", g_stEnvSnap.bPermSc ? 1 : 0,
                g_stEnvSnap.bPermAx ? 1 : 0);
  }
  if ((!g_bEnvLockKnown) || (bLocked != g_bEnvLastLocked))
  {
    g_bEnvLockKnown = DM_TRUE;
    g_bEnvLastLocked = bLocked;
    DM_LOG_INFO("env screen lock state (locked=%d)", bLocked ? 1 : 0);
  }
}

static void af__env_after(dm_io void *pvArg, dm_in int iStatus)
{
  af__env_job_st *pstJob = (af__env_job_st *)pvArg;
  bool_t bOk = ((0 == iStatus) && (!pstJob->bCancelled) && (!atomic_load(&g_bAfQuitting)) &&
                (!g_bEnvDraining))
                   ? DM_TRUE
                   : DM_FALSE;

  g_bEnvProbing = DM_FALSE;
  if (bOk)
  {
    bool_t bWasReady = g_stEnvSnap.bReady;
    bool_t bPrevSc = g_stEnvSnap.bPermSc;
    bool_t bPrevAx = g_stEnvSnap.bPermAx;
    g_stEnvSnap = pstJob->stSnap;
    g_stEnvSnap.bReady = DM_TRUE;
    af__env_log_transitions(bWasReady, bPrevSc, bPrevAx);
    if (g_stEnvSnap.bPermSc && g_stEnvSnap.bPermAx)
    {
      af__env_stop_fast_poll();
    }
    (void)af_rt_ev_pub(AF_EV_ENV_UPDATED, &g_stEnvSnap, (uint32)sizeof(g_stEnvSnap));
  }
  dm_free_tag(pstJob);

  if (g_iEnvDrainHold >= 0)
  {
    af_rt_drain_release(g_iEnvDrainHold);
    g_iEnvDrainHold = -1;
    return;
  }
  if (g_bEnvNeedReprobe && (!g_bEnvDraining) && (!atomic_load(&g_bAfQuitting)))
  {
    g_bEnvNeedReprobe = DM_FALSE;
    af_env_probe_now();
  }
}

static void af__fill_job_paths(dm_out af__env_job_st *pstJob)
{
  char acHome[384];
  size_t uHomeCap = sizeof(acHome);

  pstJob->stHooks = g_stEnvHooks;
  snprintf(pstJob->acSshDir, sizeof(pstJob->acSshDir), "%s",
           ((NULL != g_stEnvHooks.pcSshDir) && ('\0' != g_stEnvHooks.pcSshDir[0]))
               ? g_stEnvHooks.pcSshDir
               : "/etc/ssh");
  if ((NULL != g_stEnvHooks.pcPlistPath) && ('\0' != g_stEnvHooks.pcPlistPath[0]))
  {
    snprintf(pstJob->acPlistPath, sizeof(pstJob->acPlistPath), "%s", g_stEnvHooks.pcPlistPath);
  }
  else if (DM_SUCCESS == dm_os_homedir(acHome, &uHomeCap))
  {
    snprintf(pstJob->acPlistPath, sizeof(pstJob->acPlistPath),
             "%s/Library/LaunchAgents/com.afar.agent.plist", acHome);
  }
  if ((NULL != g_stEnvHooks.pcExePath) && ('\0' != g_stEnvHooks.pcExePath[0]))
  {
    snprintf(pstJob->acExePath, sizeof(pstJob->acExePath), "%s", g_stEnvHooks.pcExePath);
  }
  else
  {
    (void)af_plat_exe_path(pstJob->acExePath, sizeof(pstJob->acExePath));
  }
}

/* ============================ 公开 API 与 DM 模块 ============================ */

void af_env_get_snapshot(dm_out af_env_snap_st *pstOut)
{
  if (NULL != pstOut)
  {
    *pstOut = g_stEnvSnap;
  }
}

void af_env_set_hooks(dm_in const af_env_hooks_st *pstHooks)
{
  if (NULL == pstHooks)
  {
    memset(&g_stEnvHooks, 0, sizeof(g_stEnvHooks));
  }
  else
  {
    g_stEnvHooks = *pstHooks;
  }
}

void af_env_probe_now(void)
{
  af__env_job_st *pstJob = NULL;

  if (g_bEnvDraining || atomic_load(&g_bAfQuitting))
  {
    return;
  }
  if (g_bEnvProbing)
  {
    g_bEnvNeedReprobe = DM_TRUE;
    return;
  }
  pstJob = (af__env_job_st *)dm_calloc_tag(1u, sizeof(*pstJob), AF_TAG_JSON);
  if (NULL == pstJob)
  {
    return;
  }
  af__fill_job_paths(pstJob);
  g_bEnvProbing = DM_TRUE;
  g_bEnvNeedReprobe = DM_FALSE;
  if (DM_SUCCESS != af_rt_pool_submit(AF_LANE_HEAVY, af__env_work, af__env_after, pstJob))
  {
    g_bEnvProbing = DM_FALSE;
    dm_free_tag(pstJob);
  }
}

static bool_t af__env_poll_perms_once(void)
{
  bool_t bSc = (NULL != g_stEnvHooks.pfPermSc) ? g_stEnvHooks.pfPermSc()
                                               : af_plat_perm_screen_capture();
  bool_t bAx = (NULL != g_stEnvHooks.pfPermAx) ? g_stEnvHooks.pfPermAx()
                                               : af_plat_perm_accessibility();
  if ((bSc != g_stEnvSnap.bPermSc) || (bAx != g_stEnvSnap.bPermAx))
  {
    g_stEnvSnap.bPermSc = bSc;
    g_stEnvSnap.bPermAx = bAx;
    DM_LOG_INFO("env perms polled change (sc=%d ax=%d)", bSc ? 1 : 0, bAx ? 1 : 0);
    (void)af_rt_ev_pub(AF_EV_ENV_UPDATED, &g_stEnvSnap, (uint32)sizeof(g_stEnvSnap));
  }
  return (bSc && bAx) ? DM_TRUE : DM_FALSE;
}

void af_env_start_fast_perm_poll(dm_in uint32 u32WindowMs)
{
  uint32 u32Win = (u32WindowMs > 0u) ? u32WindowMs : AF_ENV_FAST_WIN_MS;
  uint32 u32Step = (g_stEnvHooks.u32FastPollMs > 0u) ? g_stEnvHooks.u32FastPollMs
                                                     : AF_ENV_FAST_POLL_MS;
  if (g_bEnvDraining || atomic_load(&g_bAfQuitting)) { return; }
  if (af__env_poll_perms_once()) { af__env_stop_fast_poll(); return; }
  g_u64EnvFastUntilMs = (dm_hrtime() / 1000000ULL) + (uint64)u32Win;
  if (0u == g_u32EnvFastTimerId)
  {
    (void)af_rt_timer_add(u32Step, u32Step, AF_ENV_LINK_FAST_PERM, 0u, &g_u32EnvFastTimerId);
  }
}

static int af__on_env_fast_perm(dm_io af_rt_msg_st *pstMsg)
{
  (void)pstMsg;
  if (g_bEnvDraining || atomic_load(&g_bAfQuitting)) { af__env_stop_fast_poll(); return DM_SUCCESS; }
  if (af__env_poll_perms_once() || ((dm_hrtime() / 1000000ULL) >= g_u64EnvFastUntilMs))
  {
    af__env_stop_fast_poll();
  }
  return DM_SUCCESS;
}

static int af__on_env_probe_link(dm_io af_rt_msg_st *pstMsg) { (void)pstMsg; af_env_probe_now(); return DM_SUCCESS; }

static int af__on_env_ready(dm_io af_rt_msg_st *pstMsg)
{
  (void)pstMsg;
  (void)af_rt_timer_add(AF_ENV_POLL_MS, AF_ENV_POLL_MS, AF_LINK_ENV_PROBE, 0u, &g_u32EnvTimerId);
  af_env_probe_now();
  return DM_SUCCESS;
}

static void af__env_reset_state(void)
{
  memset(&g_stEnvSnap, 0, sizeof(g_stEnvSnap));
  g_bEnvProbing = DM_FALSE; g_bEnvNeedReprobe = DM_FALSE; g_bEnvDraining = DM_FALSE;
  g_u32EnvTimerId = 0u; g_u32EnvFastTimerId = 0u; g_u64EnvFastUntilMs = 0u; g_iEnvDrainHold = -1;
  g_bEnvLastLocked = DM_FALSE; g_bEnvLockKnown = DM_FALSE;
}

static int af__env_init(void)
{
  af__env_reset_state();
  g_stEnvSnap.bPermSc = (NULL != g_stEnvHooks.pfPermSc) ? g_stEnvHooks.pfPermSc()
                                                        : af_plat_perm_screen_capture();
  g_stEnvSnap.bPermAx = (NULL != g_stEnvHooks.pfPermAx) ? g_stEnvHooks.pfPermAx()
                                                        : af_plat_perm_accessibility();
  if ((DM_SUCCESS != af_rt_queue_reg(AF_LINK_ENV_PROBE, af__on_env_probe_link))
      || (DM_SUCCESS != af_rt_queue_reg(AF_ENV_LINK_FAST_PERM, af__on_env_fast_perm))
      || (DM_SUCCESS != af_rt_ev_sub(AF_EV_READY, af__on_env_ready)))
  {
    return DM_FAILD;
  }
  return DM_SUCCESS;
}

static void af__env_drain(dm_io af_rt_drain_st *pstDrain)
{
  g_bEnvDraining = DM_TRUE;
  g_bEnvNeedReprobe = DM_FALSE;
  af__env_stop_fast_poll();
  if (0u != g_u32EnvTimerId) { (void)af_rt_timer_del(g_u32EnvTimerId); g_u32EnvTimerId = 0u; }
  if (g_bEnvProbing) { g_iEnvDrainHold = af_rt_drain_hold(pstDrain); }
}

static void af__env_fini(void)
{
  (void)af_rt_ev_unsub(AF_EV_READY, af__on_env_ready);
  af__env_reset_state();
}

const af_rt_module_st g_stAfEnvMod = {.u16ModID = AF_MOD_ENV, .pcName = "af_env",
                                      .pfInit = af__env_init, .pfDrain = af__env_drain,
                                      .pfFini = af__env_fini};

const af_rt_module_st *af_env_module(void) { return &g_stAfEnvMod; }
