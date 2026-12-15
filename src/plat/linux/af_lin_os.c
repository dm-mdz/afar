/**
 ******************************************************************************
 * @file    af_lin_os.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux 平台 OS 原语、主线程投递队列、原子文件读写、通知与 D-Bus 防休眠实现。
 ******************************************************************************
 */

#define DM_LOG_MOD "lin_os"

#include "af_lin_int.h"

#include <gio/gio.h>

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define AF_LIN_DBUS_TIMEOUT_MS 2000
#define AF_LIN_WAIT_PID_MAX_MS 10000u
#define AF_LIN_INHIBIT_FLAGS   12u /* suspend (4) | idle (8) */

_Atomic bool_t g_bAfQuitting = DM_FALSE;
_Atomic bool_t g_bAfQuitRequested = DM_FALSE;

typedef struct af__lin_main_node
{
  af_main_fn pfFn;
  void *pvCtx;
  struct af__lin_main_node *pstNext;
} af__lin_main_node_st;

typedef struct af__lin_pwr_state
{
  bool_t bHeld;
  GDBusConnection *pstBus;
  uint32 u32GnomeCookie;
  uint32 u32SsCookie;
  char acPortalReq[256];
} af__lin_pwr_state_st;

static pthread_mutex_t g_stMainQMtx = PTHREAD_MUTEX_INITIALIZER;
static af__lin_main_node_st *g_pstMainQHead = NULL;
static af__lin_main_node_st *g_pstMainQTail = NULL;
static af_plat_ui_hooks_st g_stUiHooks;

static pthread_mutex_t g_stDataDirMtx = PTHREAD_MUTEX_INITIALIZER;
static char g_acDataDirOverride[AF_PATH_MAX];
static _Atomic uint32 g_u32LinTmpSeq = 0u;

static pthread_mutex_t g_stPwrMtx = PTHREAD_MUTEX_INITIALIZER;
static af__lin_pwr_state_st g_stPwr;

/* ============================ 早期初始化 ============================ */

static void af__lin_wait_old_pid(dm_in long lPid)
{
  uint64 u64Deadline = 0u;

  if (lPid <= 1L) { return; }
  u64Deadline = dm_hrtime() + ((uint64)AF_LIN_WAIT_PID_MAX_MS * 1000000ULL);
  while (dm_hrtime() < u64Deadline)
  {
    if ((0 != kill((pid_t)lPid, 0)) && (ESRCH == errno)) { break; }
    dm_sleep(50u);
  }
}

void af_plat_early_init(dm_in int argc, dm_in char **argv)
{
  int i = 0;

  (void)signal(SIGPIPE, SIG_IGN);
  if (NULL == argv) { return; }
  for (i = 1; i < argc; i++)
  {
    if ((NULL != argv[i]) && (0 == strcmp(argv[i], "--wait-pid")) && ((i + 1) < argc) &&
        (NULL != argv[i + 1]))
    {
      af__lin_wait_old_pid(strtol(argv[++i], NULL, 10));
    }
  }
}

/* ============================ 主线程队列与 UI 钩子 ============================ */

void af_plat_set_ui_hooks(dm_in const af_plat_ui_hooks_st *pstHooks)
{
  (void)pthread_mutex_lock(&g_stMainQMtx);
  if (NULL == pstHooks) { memset(&g_stUiHooks, 0, sizeof(g_stUiHooks)); }
  else { g_stUiHooks = *pstHooks; }
  (void)pthread_mutex_unlock(&g_stMainQMtx);
}

void af_plat_run_on_main(dm_in af_main_fn pfFn, dm_io void *pvCtx)
{
  af__lin_main_node_st *pstNode = NULL;
  void (*pfWake)(void) = NULL;

  if (NULL == pfFn) { return; }
  (void)pthread_mutex_lock(&g_stMainQMtx);
  pfWake = g_stUiHooks.pfWakeMain;
  if (NULL == pfWake)
  {
    (void)pthread_mutex_unlock(&g_stMainQMtx);
    pfFn(pvCtx);
    return;
  }
  pstNode = (af__lin_main_node_st *)dm_calloc_tag(1u, sizeof(*pstNode), DM_MEM_TAG_OS);
  if (NULL != pstNode)
  {
    pstNode->pfFn = pfFn;
    pstNode->pvCtx = pvCtx;
    if (NULL == g_pstMainQTail) { g_pstMainQHead = pstNode; g_pstMainQTail = pstNode; }
    else { g_pstMainQTail->pstNext = pstNode; g_pstMainQTail = pstNode; }
  }
  (void)pthread_mutex_unlock(&g_stMainQMtx);
  if (NULL != pstNode) { pfWake(); }
}

void af_plat_drain_main_queue(void)
{
  af__lin_main_node_st *pstList = NULL;

  (void)pthread_mutex_lock(&g_stMainQMtx);
  pstList = g_pstMainQHead;
  g_pstMainQHead = NULL;
  g_pstMainQTail = NULL;
  (void)pthread_mutex_unlock(&g_stMainQMtx);

  while (NULL != pstList)
  {
    af__lin_main_node_st *pstNext = pstList->pstNext;
    af_main_fn pfFn = pstList->pfFn;
    void *pvCtx = pstList->pvCtx;
    dm_free_tag(pstList);
    if (NULL != pfFn) { pfFn(pvCtx); }
    pstList = pstNext;
  }
}

void af_plat_webview_force_close(dm_io void *pvWebView)
{
  void (*pfClose)(dm_io void *) = NULL;

  (void)pthread_mutex_lock(&g_stMainQMtx);
  pfClose = g_stUiHooks.pfWebViewClose;
  (void)pthread_mutex_unlock(&g_stMainQMtx);
  if (NULL != pfClose) { pfClose(pvWebView); }
}

/* ============================ 浏览器打开与桌面通知 ============================ */

static bool_t af__lin_url_is_safe(dm_in const char *pcUrl)
{
  const char *pcP = pcUrl;

  if ((NULL == pcUrl) || ('\0' == pcUrl[0])) { return DM_FALSE; }
  if ((0 != strncmp(pcUrl, "http://", 7u)) && (0 != strncmp(pcUrl, "https://", 8u)))
  {
    return DM_FALSE;
  }
  while ('\0' != *pcP)
  {
    unsigned char uc = (unsigned char)*pcP;
    if ((uc < 0x20u) || (0x7Fu == uc)) { return DM_FALSE; }
    pcP++;
  }
  return DM_TRUE;
}

const char *af_lin_strcasestr(dm_in const char *pcHay, dm_in const char *pcNeedle)
{
  size_t uN = 0u;
  size_t i = 0u;

  if ((NULL == pcHay) || (NULL == pcNeedle) || ('\0' == pcNeedle[0])) { return NULL; }
  uN = strlen(pcNeedle);
  for (; '\0' != *pcHay; pcHay++)
  {
    for (i = 0u; i < uN; i++)
    {
      unsigned char ucA = (unsigned char)pcHay[i];
      unsigned char ucB = (unsigned char)pcNeedle[i];
      if (('\0' == ucA) || (tolower(ucA) != tolower(ucB))) { break; }
    }
    if (i == uN) { return pcHay; }
  }
  return NULL;
}

bool_t af_lin_find_in_path(dm_in const char *pcCmd, dm_out char *pcOut, dm_in size_t uCap)
{
  const char *pcPath = getenv("PATH");
  const char *pcCur = (NULL != pcPath) ? pcPath : "/usr/bin:/bin:/usr/local/bin";

  if ((NULL == pcCmd) || (NULL == pcOut) || (0u == uCap)) { return DM_FALSE; }
  pcOut[0] = '\0';
  while ('\0' != *pcCur)
  {
    const char *pcSep = strchr(pcCur, ':');
    size_t uLen = (NULL != pcSep) ? (size_t)(pcSep - pcCur) : strlen(pcCur);
    if ((uLen > 0u) && ((uLen + 1u + strlen(pcCmd) + 1u) < uCap))
    {
      memcpy(pcOut, pcCur, uLen);
      pcOut[uLen] = '/';
      snprintf(pcOut + uLen + 1u, uCap - uLen - 1u, "%s", pcCmd);
      if (0 == access(pcOut, X_OK)) { return DM_TRUE; }
    }
    if (NULL == pcSep) { break; }
    pcCur = pcSep + 1;
  }
  pcOut[0] = '\0';
  return DM_FALSE;
}

int af_plat_open_url(dm_in const char *pcUrl)
{
  char acBin[AF_PATH_MAX];
  pid_t tPid = -1;
  int iStatus = 0;

  if (!af__lin_url_is_safe(pcUrl)) { return DM_INVALID; }
  if (!af_lin_find_in_path("xdg-open", acBin, sizeof(acBin))) { return DM_UNSUPPORTED; }
  tPid = fork();
  if (tPid < 0) { return DM_IO; }
  if (0 == tPid)
  {
    pid_t tGrand = -1;
    (void)setsid();
    tGrand = fork();
    if (0 == tGrand)
    {
      int iDevNull = open("/dev/null", O_RDWR);
      if (iDevNull >= 0)
      {
        (void)dup2(iDevNull, STDIN_FILENO);
        (void)dup2(iDevNull, STDOUT_FILENO);
        (void)dup2(iDevNull, STDERR_FILENO);
        if (iDevNull > STDERR_FILENO) { (void)close(iDevNull); }
      }
      (void)execl(acBin, "xdg-open", pcUrl, (char *)NULL);
      _exit(127);
    }
    _exit((tGrand < 0) ? 1 : 0);
  }
  while ((waitpid(tPid, &iStatus, 0) < 0) && (EINTR == errno))
  {
  }
  return (WIFEXITED(iStatus) && (0 == WEXITSTATUS(iStatus))) ? DM_SUCCESS : DM_FAILD;
}

static GDBusConnection *af__lin_session_bus(void)
{
  const char *pcBusEnv = getenv("DBUS_SESSION_BUS_ADDRESS");
  GError *pstErr = NULL;
  GDBusConnection *pstBus = NULL;

  if ((NULL == pcBusEnv) || ('\0' == pcBusEnv[0])) { return NULL; }
  pstBus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &pstErr);
  if (NULL != pstErr) { g_error_free(pstErr); }
  return pstBus;
}

static void af__lin_dbus_notify(dm_in const char *pcTitle, dm_in const char *pcBody)
{
  GDBusConnection *pstBus = af__lin_session_bus();
  GError *pstErr = NULL;
  GVariantBuilder stActs;
  GVariantBuilder stHints;
  GVariant *pstParams = NULL;
  GVariant *pstRes = NULL;

  if (NULL == pstBus) { return; }
  g_variant_builder_init(&stActs, G_VARIANT_TYPE("as"));
  g_variant_builder_init(&stHints, G_VARIANT_TYPE("a{sv}"));
  pstParams = g_variant_new("(susssasa{sv}i)", "Afar", (guint32)0u, AF_LIN_APP_ID,
                            (NULL != pcTitle) ? pcTitle : "Afar",
                            (NULL != pcBody) ? pcBody : "", &stActs, &stHints, (gint32)-1);
  pstRes = g_dbus_connection_call_sync(pstBus, "org.freedesktop.Notifications",
                                       "/org/freedesktop/Notifications",
                                       "org.freedesktop.Notifications", "Notify", pstParams, NULL,
                                       G_DBUS_CALL_FLAGS_NONE, AF_LIN_DBUS_TIMEOUT_MS, NULL,
                                       &pstErr);
  if (NULL != pstRes) { g_variant_unref(pstRes); }
  if (NULL != pstErr) { g_error_free(pstErr); }
  g_object_unref(pstBus);
}

void af_plat_notify(dm_in const char *pcTitle, dm_in const char *pcBody, dm_in const char *pcTag)
{
  void (*pfNotify)(dm_in const char *, dm_in const char *, dm_in const char *) = NULL;

  (void)pthread_mutex_lock(&g_stMainQMtx);
  pfNotify = g_stUiHooks.pfTrayNotify;
  (void)pthread_mutex_unlock(&g_stMainQMtx);
  if (NULL != pfNotify)
  {
    pfNotify(pcTitle, pcBody, pcTag);
    return;
  }
  af__lin_dbus_notify(pcTitle, pcBody);
}

/* ============================ D-Bus 防休眠（Inhibit / Uninhibit） ============================ */

typedef struct af__lin_dbus_target
{
  const char *pcBus;
  const char *pcObj;
  const char *pcIface;
  const char *pcMethod;
} af__lin_dbus_target_st;

static GVariant *af__lin_dbus_call(dm_io GDBusConnection *pstBus,
                                   dm_in const af__lin_dbus_target_st *pstTgt,
                                   dm_io GVariant *pstParams, dm_in const char *pcReplyType)
{
  GError *pstErr = NULL;
  const GVariantType *pstType = (NULL != pcReplyType) ? G_VARIANT_TYPE(pcReplyType) : NULL;
  GVariant *pstRes = g_dbus_connection_call_sync(
      pstBus, pstTgt->pcBus, pstTgt->pcObj, pstTgt->pcIface, pstTgt->pcMethod, pstParams, pstType,
      G_DBUS_CALL_FLAGS_NONE, AF_LIN_DBUS_TIMEOUT_MS, NULL, &pstErr);

  if (NULL != pstErr) { g_error_free(pstErr); }
  return pstRes;
}

static uint32 af__lin_pwr_inhibit_u32(dm_io GDBusConnection *pstBus,
                                      dm_in const af__lin_dbus_target_st *pstTgt,
                                      dm_io GVariant *pstParams)
{
  guint32 u32Cookie = 0u;
  GVariant *pstRes = af__lin_dbus_call(pstBus, pstTgt, pstParams, "(u)");

  if (NULL != pstRes)
  {
    g_variant_get(pstRes, "(u)", &u32Cookie);
    g_variant_unref(pstRes);
  }
  return (uint32)u32Cookie;
}

static void af__lin_pwr_inhibit_portal(dm_io GDBusConnection *pstBus, dm_out char *pcReqPath,
                                       dm_in size_t uCap)
{
  static const af__lin_dbus_target_st k_stTgt = {"org.freedesktop.portal.Desktop",
                                                 "/org/freedesktop/portal/desktop",
                                                 "org.freedesktop.portal.Inhibit", "Inhibit"};
  GVariantBuilder stOpts;
  GVariant *pstRes = NULL;
  const char *pcObj = NULL;

  pcReqPath[0] = '\0';
  g_variant_builder_init(&stOpts, G_VARIANT_TYPE("a{sv}"));
  g_variant_builder_add(&stOpts, "{sv}", "reason",
                        g_variant_new_string("Afar keeping display active"));
  pstRes = af__lin_dbus_call(
      pstBus, &k_stTgt, g_variant_new("(sua{sv})", "", (guint32)AF_LIN_INHIBIT_FLAGS, &stOpts),
      "(o)");
  if (NULL != pstRes)
  {
    g_variant_get(pstRes, "(&o)", &pcObj);
    if ((NULL != pcObj) && ('\0' != pcObj[0])) { snprintf(pcReqPath, uCap, "%s", pcObj); }
    g_variant_unref(pstRes);
  }
}

static void af__lin_pwr_release_locked(void)
{
  if (NULL != g_stPwr.pstBus)
  {
    if (0u != g_stPwr.u32GnomeCookie)
    {
      static const af__lin_dbus_target_st k_stG = {
          "org.gnome.SessionManager", "/org/gnome/SessionManager", "org.gnome.SessionManager",
          "Uninhibit"};
      GVariant *pstR = af__lin_dbus_call(g_stPwr.pstBus, &k_stG,
                                         g_variant_new("(u)", (guint32)g_stPwr.u32GnomeCookie),
                                         NULL);
      if (NULL != pstR) { g_variant_unref(pstR); }
    }
    if (0u != g_stPwr.u32SsCookie)
    {
      static const af__lin_dbus_target_st k_stS = {
          "org.freedesktop.ScreenSaver", "/org/freedesktop/ScreenSaver",
          "org.freedesktop.ScreenSaver", "UnInhibit"};
      GVariant *pstR = af__lin_dbus_call(g_stPwr.pstBus, &k_stS,
                                         g_variant_new("(u)", (guint32)g_stPwr.u32SsCookie), NULL);
      if (NULL != pstR) { g_variant_unref(pstR); }
    }
    if ('\0' != g_stPwr.acPortalReq[0])
    {
      af__lin_dbus_target_st stP = {"org.freedesktop.portal.Desktop", g_stPwr.acPortalReq,
                                    "org.freedesktop.portal.Request", "Close"};
      GVariant *pstR = af__lin_dbus_call(g_stPwr.pstBus, &stP, NULL, NULL);
      if (NULL != pstR) { g_variant_unref(pstR); }
    }
    g_object_unref(g_stPwr.pstBus);
    g_stPwr.pstBus = NULL;
  }
  g_stPwr.u32GnomeCookie = 0u;
  g_stPwr.u32SsCookie = 0u;
  g_stPwr.acPortalReq[0] = '\0';
  g_stPwr.bHeld = DM_FALSE;
}

int af_plat_power_hold(dm_in bool_t bHold)
{
  static const af__lin_dbus_target_st k_stGnome = {
      "org.gnome.SessionManager", "/org/gnome/SessionManager", "org.gnome.SessionManager",
      "Inhibit"};
  static const af__lin_dbus_target_st k_stSs = {
      "org.freedesktop.ScreenSaver", "/org/freedesktop/ScreenSaver",
      "org.freedesktop.ScreenSaver", "Inhibit"};

  (void)pthread_mutex_lock(&g_stPwrMtx);
  if (!bHold)
  {
    af__lin_pwr_release_locked();
    (void)pthread_mutex_unlock(&g_stPwrMtx);
    return DM_SUCCESS;
  }
  if (g_stPwr.bHeld)
  {
    (void)pthread_mutex_unlock(&g_stPwrMtx);
    return DM_SUCCESS;
  }
  g_stPwr.bHeld = DM_TRUE;
  g_stPwr.pstBus = af__lin_session_bus();
  if (NULL != g_stPwr.pstBus)
  {
    g_stPwr.u32GnomeCookie = af__lin_pwr_inhibit_u32(
        g_stPwr.pstBus, &k_stGnome,
        g_variant_new("(susu)", AF_LIN_APP_ID, (guint32)0u, "Afar keeping display active",
                      (guint32)AF_LIN_INHIBIT_FLAGS));
    g_stPwr.u32SsCookie = af__lin_pwr_inhibit_u32(
        g_stPwr.pstBus, &k_stSs, g_variant_new("(ss)", "Afar", "Afar keeping display active"));
    if ((0u == g_stPwr.u32GnomeCookie) && (0u == g_stPwr.u32SsCookie))
    {
      af__lin_pwr_inhibit_portal(g_stPwr.pstBus, g_stPwr.acPortalReq, sizeof(g_stPwr.acPortalReq));
    }
  }
  (void)pthread_mutex_unlock(&g_stPwrMtx);
  return DM_SUCCESS;
}

/* ============================ 数据目录与原子文件系统原语 ============================ */

void af_plat_set_data_dir_override(dm_in const char *pcDir)
{
  (void)pthread_mutex_lock(&g_stDataDirMtx);
  if ((NULL == pcDir) || ('\0' == pcDir[0])) { g_acDataDirOverride[0] = '\0'; }
  else { snprintf(g_acDataDirOverride, sizeof(g_acDataDirOverride), "%s", pcDir); }
  (void)pthread_mutex_unlock(&g_stDataDirMtx);
}

int af_plat_default_data_dir(dm_out char *pcBuf, dm_in size_t uCap)
{
  const char *pcEnv = NULL;
  struct passwd stPw;
  struct passwd *pstRes = NULL;
  char acPwBuf[512];

  if ((NULL == pcBuf) || (0u == uCap)) { return DM_INVALID; }
  (void)pthread_mutex_lock(&g_stDataDirMtx);
  if ('\0' != g_acDataDirOverride[0])
  {
    snprintf(pcBuf, uCap, "%s", g_acDataDirOverride);
    (void)pthread_mutex_unlock(&g_stDataDirMtx);
    return DM_SUCCESS;
  }
  (void)pthread_mutex_unlock(&g_stDataDirMtx);
  pcEnv = getenv("AFAR_DATA_DIR");
  if ((NULL != pcEnv) && ('\0' != pcEnv[0])) { snprintf(pcBuf, uCap, "%s", pcEnv); return DM_SUCCESS; }
  pcEnv = getenv("XDG_DATA_HOME");
  if ((NULL != pcEnv) && ('\0' != pcEnv[0])) { snprintf(pcBuf, uCap, "%s/Afar", pcEnv); return DM_SUCCESS; }
  pcEnv = getenv("HOME");
  if (((NULL == pcEnv) || ('\0' == pcEnv[0])) &&
      (0 == getpwuid_r(getuid(), &stPw, acPwBuf, sizeof(acPwBuf), &pstRes)) && (NULL != pstRes))
  {
    pcEnv = pstRes->pw_dir;
  }
  snprintf(pcBuf, uCap, "%s/.local/share/Afar",
           ((NULL != pcEnv) && ('\0' != pcEnv[0])) ? pcEnv : "/tmp");
  return DM_SUCCESS;
}

int af_plat_mkdir_private(dm_in const char *pcDir)
{
  char acBuf[AF_PATH_MAX];
  size_t uLen = 0u;
  size_t i = 0u;
  int iN = 0;

  if ((NULL == pcDir) || ('\0' == pcDir[0])) { return DM_INVALID; }
  iN = snprintf(acBuf, sizeof(acBuf), "%s", pcDir);
  if ((iN <= 0) || ((size_t)iN >= sizeof(acBuf))) { return DM_TOO_BIG; }
  uLen = (size_t)iN;
  while ((uLen > 1u) && ('/' == acBuf[uLen - 1u])) { acBuf[--uLen] = '\0'; }
  for (i = 1u; i < uLen; i++)
  {
    if ('/' == acBuf[i])
    {
      acBuf[i] = '\0';
      if ((0 != mkdir(acBuf, 0700)) && (EEXIST != errno)) { return DM_IO; }
      acBuf[i] = '/';
    }
  }
  if ((0 != mkdir(acBuf, 0700)) && (EEXIST != errno)) { return DM_IO; }
  return (0 == chmod(acBuf, 0700)) ? DM_SUCCESS : DM_IO;
}

static void af__lin_fsync_parent_dir(dm_in const char *pcPath)
{
  char acCopy[AF_PATH_MAX];
  char *pcDir = NULL;
  int iDirFd = -1;

  snprintf(acCopy, sizeof(acCopy), "%s", pcPath);
  pcDir = dirname(acCopy);
  if ((NULL == pcDir) || ('\0' == pcDir[0])) { return; }
  iDirFd = open(pcDir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (iDirFd >= 0)
  {
    (void)fsync(iDirFd);
    (void)close(iDirFd);
  }
}

int af_plat_write_atomic(dm_in const char *pcPath, dm_in const void *pvData, dm_in size_t uLen)
{
  char acTmp[AF_PATH_MAX];
  const uint8 *pu8P = (const uint8 *)pvData;
  size_t uOff = 0u;
  uint32 u32Seq = 0u;
  int iN = 0;
  int iFd = -1;

  if ((NULL == pcPath) || ('\0' == pcPath[0]) || ((NULL == pvData) && (uLen > 0u))) { return DM_INVALID; }
  u32Seq = atomic_fetch_add(&g_u32LinTmpSeq, 1u) + 1u;
  iN = snprintf(acTmp, sizeof(acTmp), "%s.tmp.%ld.%u", pcPath, (long)getpid(), (unsigned)u32Seq);
  if ((iN <= 0) || ((size_t)iN >= sizeof(acTmp))) { return DM_TOO_BIG; }
  iFd = open(acTmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (iFd < 0) { return DM_IO; }
  (void)fchmod(iFd, 0600);
  while (uOff < uLen)
  {
    ssize_t sN = write(iFd, pu8P + uOff, uLen - uOff);
    if (sN <= 0)
    {
      if ((sN < 0) && (EINTR == errno)) { continue; }
      (void)close(iFd);
      (void)unlink(acTmp);
      return DM_IO;
    }
    uOff += (size_t)sN;
  }
  if ((0 != fsync(iFd)) || (0 != close(iFd)))
  {
    (void)unlink(acTmp);
    return DM_IO;
  }
  if (0 != rename(acTmp, pcPath))
  {
    (void)unlink(acTmp);
    return DM_IO;
  }
  af__lin_fsync_parent_dir(pcPath);
  return DM_SUCCESS;
}

int af_plat_read_file(dm_in const char *pcPath, dm_in size_t uMaxBytes, dm_out uint8 **ppu8Out,
                      dm_out size_t *puLen)
{
  struct stat stSb;
  uint8 *pu8Buf = NULL;
  int iFd = -1;
  size_t uWant = 0u;
  size_t uOff = 0u;

  if ((NULL == pcPath) || (NULL == ppu8Out) || (NULL == puLen) || (0u == uMaxBytes)) { return DM_INVALID; }
  *ppu8Out = NULL;
  *puLen = 0u;
  iFd = open(pcPath, O_RDONLY | O_CLOEXEC);
  if (iFd < 0) { return (ENOENT == errno) ? DM_NOT_FOUND : DM_IO; }
  if ((0 != fstat(iFd, &stSb)) || (stSb.st_size < 0)) { (void)close(iFd); return DM_IO; }
  if ((size_t)stSb.st_size > uMaxBytes) { (void)close(iFd); return DM_TOO_BIG; }
  uWant = (size_t)stSb.st_size;
  pu8Buf = (uint8 *)dm_malloc_tag(uWant + 1u, DM_MEM_TAG_FS);
  if (NULL == pu8Buf) { (void)close(iFd); return DM_ALLOC; }
  while (uOff < uWant)
  {
    ssize_t sN = read(iFd, pu8Buf + uOff, uWant - uOff);
    if (sN < 0)
    {
      if (EINTR == errno) { continue; }
      dm_secure_zero(pu8Buf, uWant + 1u);
      dm_free_tag(pu8Buf);
      (void)close(iFd);
      return DM_IO;
    }
    if (0 == sN) { break; }
    uOff += (size_t)sN;
  }
  (void)close(iFd);
  pu8Buf[uOff] = '\0';
  *ppu8Out = pu8Buf;
  *puLen = uOff;
  return DM_SUCCESS;
}

bool_t af_plat_file_exists(dm_in const char *pcPath)
{
  struct stat stSb;
  if ((NULL == pcPath) || ('\0' == pcPath[0])) { return DM_FALSE; }
  return (0 == stat(pcPath, &stSb)) ? DM_TRUE : DM_FALSE;
}

int af_plat_file_rename(dm_in const char *pcOld, dm_in const char *pcNew)
{
  if ((NULL == pcOld) || (NULL == pcNew)) { return DM_INVALID; }
  return (0 == rename(pcOld, pcNew)) ? DM_SUCCESS : DM_IO;
}

bool_t af_plat_is_elevated(void) { return (0 == geteuid()) ? DM_TRUE : DM_FALSE; }
bool_t af_plat_is_local_system(void) { return DM_FALSE; }
uint32 af_plat_user_id(void) { return (uint32)getuid(); }
