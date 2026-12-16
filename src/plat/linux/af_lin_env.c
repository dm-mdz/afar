/**
 ******************************************************************************
 * @file    af_lin_env.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux 环境探测、进程组可取消子进程、TCP 探针、屏保与重启原语实现。
 ******************************************************************************
 */

#define DM_LOG_MOD "lin_env"

#include "af_lin_int.h"

#include <gio/gio.h>

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define AF_LIN_ENV_CMD_TIMEOUT_MS 2000u
#define AF_LIN_ENV_KILL_GRACE_MS  50u
#define AF_LIN_ENV_DBUS_TMO_MS    3000

/* ============================ 基础路径、用户与时间原语 ============================ */

int af_plat_exe_path(dm_out char *pcBuf, dm_in size_t uCap)
{
  char acTmp[AF_PATH_MAX];
  size_t uLen = sizeof(acTmp);

  if ((NULL == pcBuf) || (uCap < 2u)) { return DM_INVALID; }
  pcBuf[0] = '\0';
  if ((0 != dm_exepath(acTmp, &uLen)) || (0u == uLen) || (uLen >= (sizeof(acTmp) - 1u)))
  {
    return DM_IO;
  }
  if ((uLen + 1u) > uCap) { return AF_ERR_TOO_BIG; }
  memcpy(pcBuf, acTmp, uLen);
  pcBuf[uLen] = '\0';
  return DM_SUCCESS;
}

void af_plat_current_user(dm_out char *pcBuf, dm_in size_t uCap)
{
  struct passwd stPw;
  struct passwd *pstRes = NULL;
  char acTmp[512];
  const char *pcUser = NULL;

  if ((NULL == pcBuf) || (0u == uCap)) { return; }
  if ((0 == getpwuid_r(getuid(), &stPw, acTmp, sizeof(acTmp), &pstRes)) && (NULL != pstRes) &&
      (NULL != pstRes->pw_name) && ('\0' != pstRes->pw_name[0]))
  {
    pcUser = pstRes->pw_name;
  }
  else
  {
    pcUser = getenv("USER");
  }
  snprintf(pcBuf, uCap, "%s", ((NULL != pcUser) && ('\0' != pcUser[0])) ? pcUser : "linux");
}

void af_plat_host_name(dm_out char *pcBuf, dm_in size_t uCap)
{
  char acHost[256];
  size_t uLen = sizeof(acHost);

  if ((NULL == pcBuf) || (0u == uCap)) { return; }
  if ((0 == dm_os_gethostname(acHost, &uLen)) && ('\0' != acHost[0]))
  {
    snprintf(pcBuf, uCap, "%s", acHost);
    return;
  }
  snprintf(pcBuf, uCap, "linux");
}

int af_plat_strcasecmp(dm_in const char *pcA, dm_in const char *pcB)
{
  if ((NULL == pcA) || (NULL == pcB)) { return (pcA == pcB) ? 0 : ((NULL == pcA) ? -1 : 1); }
  return strcasecmp(pcA, pcB);
}

bool_t af_plat_localtime(dm_in uint64 u64EpochSec, dm_out int *piYear, dm_out int *piMon,
                         dm_out int *piDay)
{
  time_t tSec = (time_t)u64EpochSec;
  struct tm stTm;

  if ((NULL == piYear) || (NULL == piMon) || (NULL == piDay)) { return DM_FALSE; }
  if (NULL == localtime_r(&tSec, &stTm)) { return DM_FALSE; }
  *piYear = stTm.tm_year + 1900;
  *piMon = stTm.tm_mon + 1;
  *piDay = stTm.tm_mday;
  return DM_TRUE;
}

/* ============================ 进程组可取消子进程（零僵尸） ============================ */

static bool_t af__lin_drain_fd(dm_in int iFd, dm_out char *pcOut, dm_in size_t uCap,
                               dm_io size_t *puUsed)
{
  char acTmp[512];

  for (;;)
  {
    ssize_t sN = read(iFd, acTmp, sizeof(acTmp));
    if (sN > 0)
    {
      if ((NULL != pcOut) && (uCap > 1u) && (*puUsed < (uCap - 1u)))
      {
        size_t uAvail = (uCap - 1u) - *puUsed;
        size_t uCopy = ((size_t)sN < uAvail) ? (size_t)sN : uAvail;
        memcpy(pcOut + *puUsed, acTmp, uCopy);
        *puUsed += uCopy;
        pcOut[*puUsed] = '\0';
      }
    }
    else if (0 == sN) { return DM_TRUE; }
    else if (EINTR == errno) { continue; }
    else { return ((EAGAIN == errno) || (EWOULDBLOCK == errno)) ? DM_FALSE : DM_TRUE; }
  }
}

static void af__lin_write_stdin(dm_in int iFd, dm_in const char *pcStdin)
{
  size_t uLen = strlen(pcStdin);
  size_t uOff = 0u;

  while (uOff < uLen)
  {
    ssize_t sWr = write(iFd, pcStdin + uOff, uLen - uOff);
    if (sWr < 0)
    {
      if (EINTR == errno) { continue; }
      break;
    }
    if (0 == sWr) { break; }
    uOff += (size_t)sWr;
  }
}

static void af__lin_kill_pgroup_and_reap(dm_in pid_t tPid, dm_out int *piStatus)
{
  uint64 u64GraceEnd = dm_hrtime() + ((uint64)AF_LIN_ENV_KILL_GRACE_MS * 1000000ULL);
  pid_t tW = 0;

  (void)kill(-tPid, SIGTERM);
  while (dm_hrtime() < u64GraceEnd)
  {
    tW = waitpid(tPid, piStatus, WNOHANG);
    if ((tW == tPid) || ((tW < 0) && (ECHILD == errno))) { return; }
    dm_sleep(5u);
  }
  (void)kill(-tPid, SIGKILL);
  while ((waitpid(tPid, piStatus, 0) < 0) && (EINTR == errno))
  {
  }
}

static int af__lin_spawn_cmd(dm_in const char *const *ppcArgv, dm_in const char *pcStdin,
                             dm_out int *piOutRd, dm_out pid_t *ptPid)
{
  int aiOut[2] = {-1, -1};
  int aiIn[2] = {-1, -1};
  pid_t tPid = -1;

  if (0 != pipe2(aiOut, O_CLOEXEC)) { return DM_IO; }
  if ((NULL != pcStdin) && (0 != pipe2(aiIn, O_CLOEXEC)))
  {
    (void)close(aiOut[0]);
    (void)close(aiOut[1]);
    return DM_IO;
  }
  tPid = fork();
  if (tPid < 0)
  {
    (void)close(aiOut[0]);
    (void)close(aiOut[1]);
    if (aiIn[0] >= 0) { (void)close(aiIn[0]); }
    if (aiIn[1] >= 0) { (void)close(aiIn[1]); }
    return DM_IO;
  }
  if (0 == tPid)
  {
    (void)setsid();
    (void)dup2(aiOut[1], STDOUT_FILENO);
    (void)dup2(aiOut[1], STDERR_FILENO);
    if (aiIn[0] >= 0) { (void)dup2(aiIn[0], STDIN_FILENO); }
    else
    {
      int iNull = open("/dev/null", O_RDONLY);
      if (iNull >= 0)
      {
        (void)dup2(iNull, STDIN_FILENO);
        if (iNull > STDERR_FILENO) { (void)close(iNull); }
      }
    }
    (void)execvp(ppcArgv[0], (char *const *)(uintptr_t)ppcArgv);
    _exit(127);
  }
  (void)close(aiOut[1]);
  if (aiIn[0] >= 0) { (void)close(aiIn[0]); }
  if (aiIn[1] >= 0) { af__lin_write_stdin(aiIn[1], pcStdin); (void)close(aiIn[1]); }
  (void)fcntl(aiOut[0], F_SETFL, O_NONBLOCK);
  *piOutRd = aiOut[0];
  *ptPid = tPid;
  return DM_SUCCESS;
}

int af_plat_run_cmd_cancellable(dm_in const char *const *ppcArgv, dm_in const char *pcStdin,
                                dm_in const _Atomic bool_t *pbCancel, dm_out char *pcOut,
                                dm_in size_t uOutCap, dm_in uint32 u32TimeoutMs,
                                dm_out int *piExitCode)
{
  int iOutRd = -1;
  pid_t tPid = -1;
  uint64 u64Deadline = 0u;
  size_t uUsed = 0u;
  int iStatus = 0;
  int iRet = DM_SUCCESS;

  if ((NULL == ppcArgv) || (NULL == ppcArgv[0])) { return DM_INVALID; }
  if ((NULL != pcOut) && (uOutCap > 0u)) { pcOut[0] = '\0'; }
  if (NULL != piExitCode) { *piExitCode = -1; }
  if ((NULL != pbCancel) && atomic_load(pbCancel)) { return AF_ERR_SHUTTING_DOWN; }
  iRet = af__lin_spawn_cmd(ppcArgv, pcStdin, &iOutRd, &tPid);
  if (DM_SUCCESS != iRet) { return iRet; }
  u64Deadline = dm_hrtime() + ((uint64)((0u != u32TimeoutMs) ? u32TimeoutMs : 30000u) * 1000000ULL);
  for (;;)
  {
    pid_t tW = waitpid(tPid, &iStatus, WNOHANG);
    if ((iOutRd >= 0) && af__lin_drain_fd(iOutRd, pcOut, uOutCap, &uUsed))
    {
      (void)close(iOutRd);
      iOutRd = -1;
    }
    if (tW == tPid)
    {
      if (NULL != piExitCode) { *piExitCode = WIFEXITED(iStatus) ? WEXITSTATUS(iStatus) : -1; }
      break;
    }
    if ((NULL != pbCancel) && atomic_load(pbCancel))
    {
      af__lin_kill_pgroup_and_reap(tPid, &iStatus);
      iRet = AF_ERR_SHUTTING_DOWN;
      break;
    }
    if (dm_hrtime() >= u64Deadline)
    {
      af__lin_kill_pgroup_and_reap(tPid, &iStatus);
      iRet = DM_TIMEOUT;
      break;
    }
    if (iOutRd >= 0)
    {
      struct pollfd stPfd = {.fd = iOutRd, .events = POLLIN};
      if ((poll(&stPfd, 1u, 20) > 0) && (0 != (stPfd.revents & (POLLHUP | POLLERR | POLLNVAL))))
      {
        (void)af__lin_drain_fd(iOutRd, pcOut, uOutCap, &uUsed);
        (void)close(iOutRd);
        iOutRd = -1;
      }
    }
    else { dm_sleep(20u); }
  }
  if (iOutRd >= 0) { (void)af__lin_drain_fd(iOutRd, pcOut, uOutCap, &uUsed); (void)close(iOutRd); }
  return iRet;
}

/* ============================ 非阻塞 TCP 探针 ============================ */

static int af__lin_tcp_poll_connect(dm_in int iFd, dm_in uint32 u32TimeoutMs,
                                    dm_in const _Atomic bool_t *pbCancel)
{
  uint64 u64Deadline = dm_hrtime() + ((uint64)((0u != u32TimeoutMs) ? u32TimeoutMs : 500u) * 1000000ULL);

  while (dm_hrtime() < u64Deadline)
  {
    struct pollfd stPfd = {.fd = iFd, .events = POLLOUT};
    int iPr = 0;

    if ((NULL != pbCancel) && atomic_load(pbCancel)) { return AF_ERR_SHUTTING_DOWN; }
    iPr = poll(&stPfd, 1u, 20);
    if (iPr > 0)
    {
      int iErr = 0;
      socklen_t uLen = (socklen_t)sizeof(iErr);
      if ((0 == (stPfd.revents & (POLLERR | POLLHUP | POLLNVAL))) &&
          (0 == getsockopt(iFd, SOL_SOCKET, SO_ERROR, &iErr, &uLen)) && (0 == iErr))
      {
        return DM_SUCCESS;
      }
      return DM_FAILD;
    }
    if ((iPr < 0) && (EINTR != errno)) { return DM_IO; }
  }
  return DM_TIMEOUT;
}

int af_plat_tcp_probe(dm_in const char *pcIp, dm_in uint16 u16Port, dm_in uint32 u32TimeoutMs,
                      dm_in const _Atomic bool_t *pbCancel)
{
  struct sockaddr_storage stSs;
  socklen_t uAddrLen = 0u;
  int iFamily = AF_INET;
  int iFd = -1;
  int iRc = DM_FAILD;

  if ((NULL == pcIp) || (0u == u16Port)) { return DM_INVALID; }
  if ((NULL != pbCancel) && atomic_load(pbCancel)) { return AF_ERR_SHUTTING_DOWN; }
  memset(&stSs, 0, sizeof(stSs));
  {
    struct sockaddr_in *pstV4 = (struct sockaddr_in *)&stSs;
    struct sockaddr_in6 *pstV6 = (struct sockaddr_in6 *)&stSs;
    if (1 == inet_pton(AF_INET, pcIp, &pstV4->sin_addr))
    {
      pstV4->sin_family = AF_INET;
      pstV4->sin_port = htons(u16Port);
      iFamily = AF_INET;
      uAddrLen = (socklen_t)sizeof(*pstV4);
    }
    else if (1 == inet_pton(AF_INET6, pcIp, &pstV6->sin6_addr))
    {
      pstV6->sin6_family = AF_INET6;
      pstV6->sin6_port = htons(u16Port);
      iFamily = AF_INET6;
      uAddrLen = (socklen_t)sizeof(*pstV6);
    }
    else { return DM_INVALID; }
  }
  iFd = socket(iFamily, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (iFd < 0) { return DM_IO; }
  if (0 == connect(iFd, (const struct sockaddr *)&stSs, uAddrLen))
  {
    (void)close(iFd);
    return DM_SUCCESS;
  }
  if (EINPROGRESS == errno) { iRc = af__lin_tcp_poll_connect(iFd, u32TimeoutMs, pbCancel); }
  (void)close(iFd);
  return iRc;
}

/* ============================ 环境探测（systemd / 防火墙 / SSH / Portal） ============================ */

static bool_t af__lin_probe_agent(dm_in const _Atomic bool_t *pbCancel)
{
  const char *apcArgv[] = {"systemctl", "--user", "is-active", "afar-agent.service", NULL};
  char acOut[128];
  int iExit = -1;

  return ((DM_SUCCESS == af_plat_run_cmd_cancellable(apcArgv, NULL, pbCancel, acOut, sizeof(acOut),
                                                     AF_LIN_ENV_CMD_TIMEOUT_MS, &iExit)) &&
          (0 == iExit) && (0 == strncmp(acOut, "active", 6u)))
             ? DM_TRUE
             : DM_FALSE;
}

static bool_t af__lin_probe_firewall(dm_in const _Atomic bool_t *pbCancel)
{
  const char *apcUfw[] = {"ufw", "status", NULL};
  const char *apcFwd[] = {"firewall-cmd", "--state", NULL};
  char acOut[1024];
  int iExit = -1;

  if ((DM_SUCCESS == af_plat_run_cmd_cancellable(apcUfw, NULL, pbCancel, acOut, sizeof(acOut),
                                                 AF_LIN_ENV_CMD_TIMEOUT_MS, &iExit)) &&
      (0 == iExit))
  {
    if (NULL != af_lin_strcasestr(acOut, "inactive")) { return DM_TRUE; }
    if (NULL != af_lin_strcasestr(acOut, "active"))
    {
      return (NULL != af_lin_strcasestr(acOut, "47911")) ? DM_TRUE : DM_FALSE;
    }
  }
  if ((DM_SUCCESS == af_plat_run_cmd_cancellable(apcFwd, NULL, pbCancel, acOut, sizeof(acOut),
                                                 AF_LIN_ENV_CMD_TIMEOUT_MS, &iExit)) &&
      (0 == iExit) && (NULL != af_lin_strcasestr(acOut, "running")))
  {
    const char *apcPorts[] = {"firewall-cmd", "--list-ports", NULL};
    if ((DM_SUCCESS == af_plat_run_cmd_cancellable(apcPorts, NULL, pbCancel, acOut, sizeof(acOut),
                                                   AF_LIN_ENV_CMD_TIMEOUT_MS, &iExit)) &&
        (0 == iExit))
    {
      return (NULL != af_lin_strcasestr(acOut, "47911")) ? DM_TRUE : DM_FALSE;
    }
    return DM_FALSE;
  }
  return DM_TRUE;
}

static bool_t af__lin_probe_ssh_svc(dm_in const _Atomic bool_t *pbCancel)
{
  const char *apcSsh[] = {"systemctl", "is-active", "ssh", NULL};
  const char *apcSshd[] = {"systemctl", "is-active", "sshd", NULL};
  char acOut[64];
  int iExit = -1;

  if (DM_SUCCESS == af_plat_tcp_probe("127.0.0.1", 22u, 800u, pbCancel)) { return DM_TRUE; }
  if ((DM_SUCCESS == af_plat_run_cmd_cancellable(apcSsh, NULL, pbCancel, acOut, sizeof(acOut),
                                                 AF_LIN_ENV_CMD_TIMEOUT_MS, &iExit)) &&
      (0 == iExit))
  {
    return DM_TRUE;
  }
  return ((DM_SUCCESS == af_plat_run_cmd_cancellable(apcSshd, NULL, pbCancel, acOut, sizeof(acOut),
                                                     AF_LIN_ENV_CMD_TIMEOUT_MS, &iExit)) &&
          (0 == iExit))
             ? DM_TRUE
             : DM_FALSE;
}

static void af__lin_parse_auth_keys(dm_in const char *pcText, dm_io af_plat_env_info_st *pstOut)
{
  const char *pcLine = pcText;

  while (('\0' != *pcLine) && (pstOut->u32SshKeyCnt < AF_PLAT_SSH_KEYS_MAX))
  {
    const char *pcNext = strchr(pcLine, '\n');
    const char *pcEnd = (NULL != pcNext) ? pcNext : (pcLine + strlen(pcLine));
    const char *pcP = pcLine;
    const char *pcT1 = NULL;
    const char *pcT2 = NULL;

    while ((pcP < pcEnd) && ((' ' == *pcP) || ('\t' == *pcP) || ('\r' == *pcP))) { pcP++; }
    if ((pcP < pcEnd) && ('#' != *pcP))
    {
      size_t uL1 = 0u;
      size_t uL2 = 0u;
      pcT1 = pcP;
      while ((pcP < pcEnd) && (0 == isspace((unsigned char)*pcP))) { pcP++; }
      uL1 = (size_t)(pcP - pcT1);
      while ((pcP < pcEnd) && ((' ' == *pcP) || ('\t' == *pcP))) { pcP++; }
      pcT2 = pcP;
      while ((pcP < pcEnd) && (0 == isspace((unsigned char)*pcP))) { pcP++; }
      uL2 = (size_t)(pcP - pcT2);
      if ((uL1 > 0u) && (uL2 > 0u) && ((uL1 + 1u + uL2) < AF_PLAT_SSH_KEY_LEN))
      {
        char *pcDst = pstOut->aacSshKeys[pstOut->u32SshKeyCnt];
        memcpy(pcDst, pcT1, uL1);
        pcDst[uL1] = ' ';
        memcpy(pcDst + uL1 + 1u, pcT2, uL2);
        pcDst[uL1 + 1u + uL2] = '\0';
        pstOut->u32SshKeyCnt++;
      }
    }
    if (NULL == pcNext) { break; }
    pcLine = pcNext + 1;
  }
}

static void af__lin_probe_auth_keys(dm_io af_plat_env_info_st *pstOut)
{
  const char *pcHome = getenv("HOME");
  struct passwd stPw;
  struct passwd *pstRes = NULL;
  char acPwBuf[512];
  char acPath[AF_PATH_MAX];
  uint8 *pu8Raw = NULL;
  size_t uLen = 0u;

  if (((NULL == pcHome) || ('\0' == pcHome[0])) &&
      (0 == getpwuid_r(getuid(), &stPw, acPwBuf, sizeof(acPwBuf), &pstRes)) && (NULL != pstRes))
  {
    pcHome = pstRes->pw_dir;
  }
  if ((NULL == pcHome) || ('\0' == pcHome[0])) { return; }
  snprintf(acPath, sizeof(acPath), "%s/.ssh/authorized_keys", pcHome);
  if (DM_SUCCESS != af_plat_read_file(acPath, 65536u, &pu8Raw, &uLen)) { return; }
  af__lin_parse_auth_keys((const char *)pu8Raw, pstOut);
  dm_free_tag(pu8Raw);
}

static bool_t af__lin_probe_portal_screencast(void)
{
  const char *pcBusEnv = getenv("DBUS_SESSION_BUS_ADDRESS");
  GError *pstErr = NULL;
  GDBusConnection *pstBus = NULL;
  GVariant *pstRes = NULL;
  bool_t bOk = DM_FALSE;

  if (af_lin_portal_is_available()) { return DM_TRUE; }
  if ((NULL == pcBusEnv) || ('\0' == pcBusEnv[0])) { return DM_FALSE; }
  pstBus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &pstErr);
  if (NULL != pstErr) { g_error_free(pstErr); pstErr = NULL; }
  if (NULL == pstBus) { return DM_FALSE; }
  pstRes = g_dbus_connection_call_sync(
      pstBus, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
      "org.freedesktop.DBus.Properties", "Get",
      g_variant_new("(ss)", "org.freedesktop.portal.ScreenCast", "version"),
      G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, AF_LIN_ENV_DBUS_TMO_MS, NULL, &pstErr);
  if (NULL != pstRes) { bOk = DM_TRUE; g_variant_unref(pstRes); }
  if (NULL != pstErr) { g_error_free(pstErr); }
  g_object_unref(pstBus);
  return bOk;
}

int af_plat_env_probe(dm_in const char *pcExe, dm_in const _Atomic bool_t *pbCancel,
                      dm_out af_plat_env_info_st *pstOut)
{
  bool_t bPortal = DM_FALSE;

  (void)pcExe;
  if (NULL == pstOut) { return DM_INVALID; }
  if ((NULL != pbCancel) && atomic_load(pbCancel)) { return AF_ERR_SHUTTING_DOWN; }
  memset(pstOut, 0, sizeof(*pstOut));
  af_plat_current_user(pstOut->acUser, sizeof(pstOut->acUser));
  pstOut->bAutoRestart = DM_TRUE;
  pstOut->bAutoLogin = DM_TRUE;
  pstOut->bFileVault = DM_FALSE;
  pstOut->bAgent = af__lin_probe_agent(pbCancel);
  if ((NULL != pbCancel) && atomic_load(pbCancel)) { return AF_ERR_SHUTTING_DOWN; }
  pstOut->bFw = af__lin_probe_firewall(pbCancel);
  if ((NULL != pbCancel) && atomic_load(pbCancel)) { return AF_ERR_SHUTTING_DOWN; }
  pstOut->bRemoteLogin = af__lin_probe_ssh_svc(pbCancel);
  if ((NULL != pbCancel) && atomic_load(pbCancel)) { return AF_ERR_SHUTTING_DOWN; }
  af__lin_probe_auth_keys(pstOut);
  bPortal = af__lin_probe_portal_screencast();
  pstOut->bPermSc = (bPortal || af_plat_perm_screen_capture()) ? af_plat_perm_screen_capture() : DM_FALSE;
  pstOut->bPermAx = af_plat_perm_accessibility();
  return DM_SUCCESS;
}

/* ============================ 屏保读写（gsettings）与系统重启（logind） ============================ */

int af_plat_screensaver_get(dm_out int *piSec, dm_out bool_t *pbExists)
{
  const char *apcArgv[] = {"gsettings", "get", "org.gnome.desktop.session", "idle-delay", NULL};
  char acOut[128];
  const char *pcP = acOut;
  int iExit = -1;

  if ((NULL == piSec) || (NULL == pbExists)) { return DM_INVALID; }
  *piSec = 0;
  *pbExists = DM_FALSE;
  if ((DM_SUCCESS != af_plat_run_cmd_cancellable(apcArgv, NULL, NULL, acOut, sizeof(acOut),
                                                 AF_LIN_ENV_CMD_TIMEOUT_MS, &iExit)) ||
      (0 != iExit))
  {
    return DM_SUCCESS;
  }
  while (('\0' != *pcP) && (0 == isdigit((unsigned char)*pcP))) { pcP++; }
  if (0 != isdigit((unsigned char)*pcP))
  {
    unsigned long ulVal = strtoul(pcP, NULL, 10);
    *piSec = (ulVal > 86400UL) ? 86400 : (int)ulVal;
    *pbExists = DM_TRUE;
  }
  return DM_SUCCESS;
}

int af_plat_screensaver_set(dm_in int iSec)
{
  char acVal[32];
  const char *apcArgv[6] = {"gsettings", "set", "org.gnome.desktop.session", "idle-delay", acVal,
                            NULL};
  char acOut[128];
  int iExit = -1;

  if (iSec < 0) { return DM_INVALID; }
  snprintf(acVal, sizeof(acVal), "%u", (unsigned)iSec);
  (void)af_plat_run_cmd_cancellable(apcArgv, NULL, NULL, acOut, sizeof(acOut),
                                    AF_LIN_ENV_CMD_TIMEOUT_MS, &iExit);
  return DM_SUCCESS;
}

int af_plat_screensaver_delete(void)
{
  const char *apcArgv[] = {"gsettings", "reset", "org.gnome.desktop.session", "idle-delay", NULL};
  char acOut[128];
  int iExit = -1;

  (void)af_plat_run_cmd_cancellable(apcArgv, NULL, NULL, acOut, sizeof(acOut),
                                    AF_LIN_ENV_CMD_TIMEOUT_MS, &iExit);
  return DM_SUCCESS;
}

int af_plat_system_restart(void)
{
  GError *pstErr = NULL;
  GDBusConnection *pstBus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &pstErr);
  GVariant *pstRes = NULL;
  int iRc = DM_FAILD;

  if (NULL != pstErr) { g_error_free(pstErr); pstErr = NULL; }
  if (NULL == pstBus) { return DM_FAILD; }
  pstRes = g_dbus_connection_call_sync(pstBus, "org.freedesktop.login1", "/org/freedesktop/login1",
                                       "org.freedesktop.login1.Manager", "Reboot",
                                       g_variant_new("(b)", FALSE), NULL, G_DBUS_CALL_FLAGS_NONE,
                                       AF_LIN_ENV_DBUS_TMO_MS, NULL, &pstErr);
  if (NULL != pstRes) { iRc = DM_SUCCESS; g_variant_unref(pstRes); }
  if (NULL != pstErr) { g_error_free(pstErr); }
  g_object_unref(pstBus);
  return iRc;
}
