/**
 ******************************************************************************
 * @file    af_plat_env_mac.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   macOS 跨平台能力原语、路径/原子文件、环境探测与系统重启实现（AF-013）。
 ******************************************************************************
 */

#define _DARWIN_C_SOURCE

#include <dm.h>
#include <dm/mem.h>
#include <dm/os.h>
#include "plat/af_plat.h"
#include "plat/af_objc_undef.h"

#import <Foundation/Foundation.h>

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define AF_MAC_ENV_OUT_CAP 8192u
#define AF_MAC_ENV_CMD_MS  5000u
#define AF_MAC_TCP_MS      2000u

static _Atomic uint32 g_u32MacTmpSeq = 0u;
static char g_acMacDataDirOverride[AF_PATH_MAX];

void af_plat_early_init(int argc, char **argv)
{
  (void)argc;
  (void)argv;
}

const char *af_plat_host_os(void)
{
  return "macos";
}

bool_t af_plat_has_sidecar(void)
{
  return DM_TRUE;
}

bool_t af_plat_has_virtual_display(void)
{
  return DM_TRUE;
}

bool_t af_plat_has_bt_keyboard(void)
{
  return DM_TRUE;
}

void af_plat_set_ui_hooks(const af_plat_ui_hooks_st *pstHooks)
{
  (void)pstHooks;
}

void af_plat_drain_main_queue(void)
{
}

void af_plat_notify_disp_changed(void)
{
}

void af_plat_set_data_dir_override(const char *pcDir)
{
  if ((NULL == pcDir) || ('\0' == pcDir[0]))
  {
    g_acMacDataDirOverride[0] = '\0';
  }
  else
  {
    snprintf(g_acMacDataDirOverride, sizeof(g_acMacDataDirOverride), "%s", pcDir);
  }
}

int af_plat_default_data_dir(char *pcBuf, size_t uCap)
{
  const char *pcHome = NULL;

  if ((NULL == pcBuf) || (0u == uCap))
  {
    return DM_INVALID;
  }
  if ('\0' != g_acMacDataDirOverride[0])
  {
    snprintf(pcBuf, uCap, "%s", g_acMacDataDirOverride);
    return DM_SUCCESS;
  }
  pcHome = getenv("HOME");
  if ((NULL == pcHome) || ('\0' == pcHome[0]))
  {
    pcHome = "/tmp";
  }
  snprintf(pcBuf, uCap, "%s/Library/Application Support/Afar", pcHome);
  return DM_SUCCESS;
}

int af_plat_exe_path(char *pcBuf, size_t uCap)
{
  char acRaw[PATH_MAX];
  char acReal[PATH_MAX];
  uint32 u32Sz = (uint32)sizeof(acRaw);

  if ((NULL == pcBuf) || (0u == uCap))
  {
    return DM_INVALID;
  }
  pcBuf[0] = '\0';
  if (0 != _NSGetExecutablePath(acRaw, &u32Sz))
  {
    return DM_FAILD;
  }
  snprintf(pcBuf, uCap, "%s", (NULL != realpath(acRaw, acReal)) ? acReal : acRaw);
  return DM_SUCCESS;
}

int af_plat_mkdir_private(const char *pcDir)
{
  char acTmp[AF_PATH_MAX];
  size_t uLen = 0u;
  char *pcP = NULL;

  if ((NULL == pcDir) || ('\0' == pcDir[0]))
  {
    return DM_INVALID;
  }
  uLen = strlen(pcDir);
  if (uLen >= sizeof(acTmp))
  {
    return DM_TOO_BIG;
  }
  memcpy(acTmp, pcDir, uLen + 1u);
  for (pcP = acTmp + 1; '\0' != *pcP; pcP++)
  {
    if ('/' == *pcP)
    {
      *pcP = '\0';
      if ((0 != mkdir(acTmp, 0700)) && (EEXIST != errno))
      {
        return DM_IO;
      }
      *pcP = '/';
    }
  }
  if ((0 != mkdir(acTmp, 0700)) && (EEXIST != errno))
  {
    return DM_IO;
  }
  (void)chmod(acTmp, 0700);
  return DM_SUCCESS;
}

int af_plat_write_atomic(const char *pcPath, const void *pvData, size_t uLen)
{
  char acTmp[AF_PATH_MAX];
  int iFd = -1;
  size_t uOff = 0u;
  const uint8 *pu8 = (const uint8 *)pvData;
  uint32 u32Seq = 0u;
  int iN = 0;

  if ((NULL == pcPath) || ((uLen > 0u) && (NULL == pvData)))
  {
    return DM_INVALID;
  }
  u32Seq = atomic_fetch_add(&g_u32MacTmpSeq, 1u) + 1u;
  iN = snprintf(acTmp, sizeof(acTmp), "%s.tmp.%d.%u", pcPath, (int)getpid(), u32Seq);
  if ((iN <= 0) || ((size_t)iN >= sizeof(acTmp)))
  {
    return DM_TOO_BIG;
  }
  iFd = open(acTmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (iFd < 0)
  {
    return DM_IO;
  }
  while (uOff < uLen)
  {
    ssize_t iW = write(iFd, pu8 + uOff, uLen - uOff);
    if (iW < 0)
    {
      if (EINTR == errno)
      {
        continue;
      }
      close(iFd);
      (void)unlink(acTmp);
      return DM_IO;
    }
    uOff += (size_t)iW;
  }
  if ((0 != fsync(iFd)) || (0 != fchmod(iFd, 0600)))
  {
    close(iFd);
    (void)unlink(acTmp);
    return DM_IO;
  }
  if (0 != close(iFd))
  {
    (void)unlink(acTmp);
    return DM_IO;
  }
  if (0 != rename(acTmp, pcPath))
  {
    (void)unlink(acTmp);
    return DM_IO;
  }
  return DM_SUCCESS;
}

int af_plat_read_file(const char *pcPath, size_t uMaxBytes, uint8 **ppu8Out, size_t *puLen)
{
  FILE *pf = NULL;
  long lSz = 0;
  uint8 *pu8Buf = NULL;

  if ((NULL == pcPath) || (NULL == ppu8Out) || (NULL == puLen) || (0u == uMaxBytes))
  {
    return DM_INVALID;
  }
  *ppu8Out = NULL;
  *puLen = 0u;
  pf = fopen(pcPath, "rb");
  if (NULL == pf)
  {
    return (ENOENT == errno) ? DM_NOT_FOUND : DM_IO;
  }
  if ((0 != fseek(pf, 0, SEEK_END)) || ((lSz = ftell(pf)) < 0))
  {
    fclose(pf);
    return DM_IO;
  }
  if ((size_t)lSz > uMaxBytes)
  {
    fclose(pf);
    return DM_TOO_BIG;
  }
  rewind(pf);
  pu8Buf = (uint8 *)dm_malloc_tag((size_t)lSz + 1u, DM_MEM_TAG_JSON);
  if (NULL == pu8Buf)
  {
    fclose(pf);
    return DM_ALLOC;
  }
  if ((lSz > 0) && ((size_t)lSz != fread(pu8Buf, 1u, (size_t)lSz, pf)))
  {
    dm_secure_zero(pu8Buf, (size_t)lSz + 1u);
    dm_free_tag(pu8Buf);
    fclose(pf);
    return DM_IO;
  }
  pu8Buf[lSz] = '\0';
  fclose(pf);
  *ppu8Out = pu8Buf;
  *puLen = (size_t)lSz;
  return DM_SUCCESS;
}

bool_t af_plat_file_exists(const char *pcPath)
{
  struct stat stSb;

  if ((NULL == pcPath) || ('\0' == pcPath[0]))
  {
    return DM_FALSE;
  }
  return (0 == stat(pcPath, &stSb)) ? DM_TRUE : DM_FALSE;
}

int af_plat_file_rename(const char *pcOld, const char *pcNew)
{
  if ((NULL == pcOld) || (NULL == pcNew))
  {
    return DM_INVALID;
  }
  return (0 == rename(pcOld, pcNew)) ? DM_SUCCESS : DM_IO;
}

int af_plat_strcasecmp(const char *pcA, const char *pcB)
{
  if ((NULL == pcA) || (NULL == pcB))
  {
    return (pcA == pcB) ? 0 : ((NULL == pcA) ? -1 : 1);
  }
  return strcasecmp(pcA, pcB);
}

bool_t af_plat_localtime(uint64 u64EpochSec, int *piYear, int *piMon, int *piDay)
{
  time_t tVal = (time_t)u64EpochSec;
  struct tm stTm;

  if ((NULL == piYear) || (NULL == piMon) || (NULL == piDay))
  {
    return DM_FALSE;
  }
  if (NULL == localtime_r(&tVal, &stTm))
  {
    return DM_FALSE;
  }
  *piYear = stTm.tm_year + 1900;
  *piMon = stTm.tm_mon + 1;
  *piDay = stTm.tm_mday;
  return DM_TRUE;
}

bool_t af_plat_is_elevated(void)
{
  return (0 == geteuid()) ? DM_TRUE : DM_FALSE;
}

bool_t af_plat_is_local_system(void)
{
  return DM_FALSE;
}

int af_plat_service_cmd(int argc, char **argv)
{
  (void)argc;
  (void)argv;
  return DM_UNSUPPORTED;
}

uint32 af_plat_user_id(void)
{
  return (uint32)getuid();
}

int af_plat_tcp_probe(const char *pcIp, uint16 u16Port, uint32 u32TimeoutMs,
                      const _Atomic bool_t *pbCancel)
{
  struct sockaddr_in stAddr;
  int iFd = -1;
  int iRc = 0;
  uint64 u64Deadline = 0u;
  int iRes = DM_IO;

  if ((NULL == pcIp) || (0u == u16Port))
  {
    return DM_INVALID;
  }
  iFd = socket(AF_INET, SOCK_STREAM, 0);
  if (iFd < 0)
  {
    return DM_IO;
  }
  (void)fcntl(iFd, F_SETFL, O_NONBLOCK);
  memset(&stAddr, 0, sizeof(stAddr));
  stAddr.sin_family = AF_INET;
  stAddr.sin_port = htons(u16Port);
  if (1 != inet_pton(AF_INET, pcIp, &stAddr.sin_addr))
  {
    close(iFd);
    return DM_INVALID;
  }
  iRc = connect(iFd, (struct sockaddr *)&stAddr, sizeof(stAddr));
  if (0 == iRc)
  {
    close(iFd);
    return DM_SUCCESS;
  }
  if (EINPROGRESS != errno)
  {
    close(iFd);
    return DM_IO;
  }
  u64Deadline = dm_hrtime() + ((uint64)((u32TimeoutMs > 0u) ? u32TimeoutMs : 200u) * 1000000ULL);
  while (dm_hrtime() < u64Deadline)
  {
    struct pollfd stPfd = {.fd = iFd, .events = POLLOUT};
    int iPr = 0;
    if ((NULL != pbCancel) && atomic_load(pbCancel))
    {
      iRes = DM_SHUTTING_DOWN;
      break;
    }
    iPr = poll(&stPfd, 1u, 50);
    if (iPr > 0)
    {
      int iSoErr = 0;
      socklen_t uLen = sizeof(iSoErr);
      if ((0 == getsockopt(iFd, SOL_SOCKET, SO_ERROR, &iSoErr, &uLen)) && (0 == iSoErr))
      {
        iRes = DM_SUCCESS;
      }
      break;
    }
    if ((iPr < 0) && (EINTR != errno))
    {
      break;
    }
  }
  close(iFd);
  return iRes;
}

static bool_t af__mac_env_canceled(const _Atomic bool_t *pbCancel)
{
  return ((NULL != pbCancel) && atomic_load(pbCancel)) ? DM_TRUE : DM_FALSE;
}

static const char *af__mac_strcasestr(const char *pcHay, const char *pcNeedle)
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

static void af__mac_parse_ssh_line(const char *pcLine, const char *pcEnd,
                                   af_plat_env_info_st *pstOut)
{
  const char *pcT1 = pcLine;
  const char *pcT1E = NULL;
  const char *pcT2 = NULL;
  const char *pcT2E = NULL;
  size_t uL1 = 0u;
  size_t uL2 = 0u;

  while ((pcT1 < pcEnd) && ((' ' == *pcT1) || ('\t' == *pcT1) || ('\r' == *pcT1))) { pcT1++; }
  if ((pcT1 >= pcEnd) || ('#' == *pcT1)) { return; }
  pcT1E = pcT1;
  while ((pcT1E < pcEnd) && (0 == isspace((unsigned char)*pcT1E))) { pcT1E++; }
  pcT2 = pcT1E;
  while ((pcT2 < pcEnd) && ((' ' == *pcT2) || ('\t' == *pcT2))) { pcT2++; }
  pcT2E = pcT2;
  while ((pcT2E < pcEnd) && (0 == isspace((unsigned char)*pcT2E))) { pcT2E++; }
  if ((pcT1E <= pcT1) || (pcT2E <= pcT2)) { return; }
  uL1 = (size_t)(pcT1E - pcT1);
  uL2 = (size_t)(pcT2E - pcT2);
  if ((uL1 + 1u + uL2) < AF_PLAT_SSH_KEY_LEN)
  {
    char *pcDst = pstOut->aacSshKeys[pstOut->u32SshKeyCnt++];
    memcpy(pcDst, pcT1, uL1);
    pcDst[uL1] = ' ';
    memcpy(pcDst + uL1 + 1u, pcT2, uL2);
    pcDst[uL1 + 1u + uL2] = '\0';
  }
}

static void af__mac_probe_ssh_keys(af_plat_env_info_st *pstOut)
{
  static const char *const apcFiles[3] = {
      "/etc/ssh/ssh_host_ecdsa_key.pub",
      "/etc/ssh/ssh_host_rsa_key.pub",
      "/etc/ssh/ssh_host_ed25519_key.pub"};
  int i = 0;

  for (i = 0; i < 3; i++)
  {
    uint8 *pu8Raw = NULL;
    size_t uLen = 0u;
    const char *pcLine = NULL;
    if (DM_SUCCESS != af_plat_read_file(apcFiles[i], AF_MAC_ENV_OUT_CAP, &pu8Raw, &uLen))
    {
      continue;
    }
    pcLine = (const char *)pu8Raw;
    while (('\0' != *pcLine) && (pstOut->u32SshKeyCnt < AF_PLAT_SSH_KEYS_MAX))
    {
      const char *pcNext = strchr(pcLine, '\n');
      const char *pcEnd = (NULL != pcNext) ? pcNext : (pcLine + strlen(pcLine));
      af__mac_parse_ssh_line(pcLine, pcEnd, pstOut);
      if (NULL == pcNext) { break; }
      pcLine = pcNext + 1;
    }
    dm_free_tag(pu8Raw);
  }
}

static bool_t af__mac_probe_agent(const char *pcExe, const _Atomic bool_t *pbCancel, char *pcBuf)
{
  char acHome[384];
  char acPlist[512];
  char acTarget[64];
  size_t uHomeCap = sizeof(acHome);
  uint8 *pu8Raw = NULL;
  size_t uLen = 0u;
  int iExit = -1;

  if (DM_SUCCESS != dm_os_homedir(acHome, &uHomeCap)) { return DM_FALSE; }
  snprintf(acPlist, sizeof(acPlist), "%s/Library/LaunchAgents/com.afar.agent.plist", acHome);
  if (DM_SUCCESS != af_plat_read_file(acPlist, AF_MAC_ENV_OUT_CAP, &pu8Raw, &uLen)) { return DM_FALSE; }
  {
    bool_t bHas = (NULL != pcExe) && (NULL != strstr((const char *)pu8Raw, pcExe));
    dm_free_tag(pu8Raw);
    if (!bHas) { return DM_FALSE; }
  }
  snprintf(acTarget, sizeof(acTarget), "gui/%u/com.afar.agent", (unsigned)getuid());
  {
    const char *apcLc[] = {"/bin/launchctl", "print", acTarget, NULL};
    if (DM_SUCCESS != af_plat_run_cmd_cancellable(apcLc, NULL, pbCancel, pcBuf, AF_MAC_ENV_OUT_CAP,
                                                  AF_MAC_ENV_CMD_MS, &iExit))
    {
      return DM_FALSE;
    }
  }
  return ((0 == iExit) && (NULL == af__mac_strcasestr(pcBuf, "could not find service")))
             ? DM_TRUE
             : DM_FALSE;
}

static bool_t af__mac_probe_fw(const char *pcExe, const _Atomic bool_t *pbCancel, char *pcBuf)
{
  const char *apcFw[] = {"/usr/libexec/ApplicationFirewall/socketfilterfw", "--getglobalstate",
                         NULL};
  int iExit = -1;

  if ((DM_SUCCESS == af_plat_run_cmd_cancellable(apcFw, NULL, pbCancel, pcBuf, AF_MAC_ENV_OUT_CAP,
                                                 AF_MAC_ENV_CMD_MS, &iExit)) &&
      (0 == iExit) && ((NULL != af__mac_strcasestr(pcBuf, "state = 0")) ||
                       (NULL != af__mac_strcasestr(pcBuf, "disabled"))))
  {
    return DM_TRUE;
  }
  if ((NULL == pcExe) || af__mac_env_canceled(pbCancel)) { return DM_FALSE; }
  {
    const char *apcApp[] = {"/usr/libexec/ApplicationFirewall/socketfilterfw", "--getappblocked",
                            pcExe, NULL};
    if ((DM_SUCCESS == af_plat_run_cmd_cancellable(apcApp, NULL, pbCancel, pcBuf,
                                                   AF_MAC_ENV_OUT_CAP, AF_MAC_ENV_CMD_MS,
                                                   &iExit)) &&
        (0 == iExit) && (NULL != af__mac_strcasestr(pcBuf, "permitted")) &&
        (NULL == af__mac_strcasestr(pcBuf, "blocked")))
    {
      return DM_TRUE;
    }
  }
  return DM_FALSE;
}

int af_plat_env_probe(const char *pcExe, const _Atomic bool_t *pbCancel, af_plat_env_info_st *pstOut)
{
  char *pcBuf = NULL;
  int iExit = -1;

  if (NULL == pstOut) { return DM_INVALID; }
  memset(pstOut, 0, sizeof(*pstOut));
  pcBuf = (char *)dm_malloc_tag(AF_MAC_ENV_OUT_CAP, DM_MEM_TAG_JSON);
  if (NULL == pcBuf) { return DM_ALLOC; }
  af_plat_current_user(pstOut->acUser, sizeof(pstOut->acUser));
  if (!af__mac_env_canceled(pbCancel)) { pstOut->bAgent = af__mac_probe_agent(pcExe, pbCancel, pcBuf); }
  if (!af__mac_env_canceled(pbCancel)) { pstOut->bFw = af__mac_probe_fw(pcExe, pbCancel, pcBuf); }
  if (!af__mac_env_canceled(pbCancel))
  {
    const char *apcPm[] = {"/usr/bin/pmset", "-g", NULL};
    if ((DM_SUCCESS == af_plat_run_cmd_cancellable(apcPm, NULL, pbCancel, pcBuf, AF_MAC_ENV_OUT_CAP,
                                                   AF_MAC_ENV_CMD_MS, &iExit)) &&
        (0 == iExit) && (NULL != strstr(pcBuf, "autorestart")) && (NULL != strstr(pcBuf, "1")))
    {
      pstOut->bAutoRestart = DM_TRUE;
    }
  }
  if (!af__mac_env_canceled(pbCancel))
  {
    const char *apcFv[] = {"/usr/bin/fdesetup", "isactive", NULL};
    if ((DM_SUCCESS == af_plat_run_cmd_cancellable(apcFv, NULL, pbCancel, pcBuf, AF_MAC_ENV_OUT_CAP,
                                                   AF_MAC_ENV_CMD_MS, &iExit)) &&
        (0 == iExit) && (NULL != af__mac_strcasestr(pcBuf, "true")) &&
        (NULL == af__mac_strcasestr(pcBuf, "false")))
    {
      pstOut->bFileVault = DM_TRUE;
    }
  }
  if (!af__mac_env_canceled(pbCancel))
  {
    const char *apcAl[] = {"/usr/bin/defaults", "read",
                           "/Library/Preferences/com.apple.loginwindow", "autoLoginUser", NULL};
    if ((DM_SUCCESS == af_plat_run_cmd_cancellable(apcAl, NULL, pbCancel, pcBuf, AF_MAC_ENV_OUT_CAP,
                                                   AF_MAC_ENV_CMD_MS, &iExit)) &&
        (0 == iExit) && ('\0' != pcBuf[0]))
    {
      pstOut->bAutoLogin = DM_TRUE;
    }
  }
  if (!af__mac_env_canceled(pbCancel))
  {
    pstOut->bRemoteLogin =
        (DM_SUCCESS == af_plat_tcp_probe("127.0.0.1", 22u, AF_MAC_TCP_MS, pbCancel)) ? DM_TRUE
                                                                                     : DM_FALSE;
    af__mac_probe_ssh_keys(pstOut);
    pstOut->bPermSc = af_plat_perm_screen_capture();
    pstOut->bPermAx = af_plat_perm_accessibility();
  }
  dm_free_tag(pcBuf);
  return af__mac_env_canceled(pbCancel) ? DM_SHUTTING_DOWN : DM_SUCCESS;
}

int af_plat_system_restart(void)
{
  const char *apcSysEv[] = {
      "/usr/bin/osascript", "-e",
      "tell application \"System Events\" to restart with state saving preference", NULL};
  const char *apcLw[] = {"/usr/bin/osascript", "-e",
                         "tell application \"loginwindow\" to \xC2\xAB""event aevtrest\xC2\xBB",
                         NULL};
  char acOut[256];
  int iExit = -1;
  int iRc = af_plat_run_cmd_cancellable(apcSysEv, NULL, &g_bAfQuitting, acOut, sizeof(acOut),
                                        60000u, &iExit);
  if ((DM_SUCCESS == iRc) && (0 == iExit))
  {
    return DM_SUCCESS;
  }
  iRc = af_plat_run_cmd_cancellable(apcLw, NULL, &g_bAfQuitting, acOut, sizeof(acOut), 60000u,
                                    &iExit);
  return ((DM_SUCCESS == iRc) && (0 == iExit)) ? DM_SUCCESS : DM_FAILD;
}
