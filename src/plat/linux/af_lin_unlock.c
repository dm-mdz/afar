/**
 ******************************************************************************
 * @file    af_lin_unlock.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux 真实 PAM 密码校验、logind LockedHint 锁屏权威判定与 GNOME 会话解锁实现。
 ******************************************************************************
 */

#define DM_LOG_MOD "lin_unlock"

#include "af_lin_int.h"

#include <dm/os.h>
#include <gio/gio.h>

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define AF_LIN_LOGIN1_DEST      "org.freedesktop.login1"
#define AF_LIN_LOGIN1_USER_IF   "org.freedesktop.login1.User"
#define AF_LIN_LOGIN1_SESS_IF   "org.freedesktop.login1.Session"
#define AF_LIN_DBUS_PROPS_IF    "org.freedesktop.DBus.Properties"
#define AF_LIN_GNOME_SS_DEST    "org.gnome.ScreenSaver"
#define AF_LIN_GNOME_SS_PATH    "/org/gnome/ScreenSaver"
#define AF_LIN_FD_SS_DEST       "org.freedesktop.ScreenSaver"
#define AF_LIN_FD_SS_PATH       "/org/freedesktop/ScreenSaver"
#define AF_LIN_UNLOCK_CALL_MS   1500
#define AF_LIN_UNLOCK_POLL_CNT  40u
#define AF_LIN_UNLOCK_POLL_MS   50u
#define AF_LIN_WAKE_POLL_CNT    12u
#define AF_LIN_WAKE_POLL_MS     50u

#define AF_PAM_SUCCESS          0
#define AF_PAM_AUTH_ERR         7
#define AF_PAM_CRED_INSUFF      8
#define AF_PAM_USER_UNKNOWN     10
#define AF_PAM_MAXTRIES         11
#define AF_PAM_CONV_ERR         19
#define AF_PAM_PROMPT_ECHO_OFF  1
#define AF_PAM_PROMPT_ECHO_ON   2
#define AF_PAM_SILENT           0x8000
#define AF_PAM_MAX_MSG          64

typedef struct af__pam_msg
{
  int iMsgStyle;
  const char *pcMsg;
} af__pam_msg_st;

typedef struct af__pam_resp
{
  char *pcResp;
  int iRespRetcode;
} af__pam_resp_st;

typedef int (*af__pam_conv_fn)(int iNumMsg, const af__pam_msg_st **ppstMsg,
                               af__pam_resp_st **ppstResp, void *pvAppData);

typedef struct af__pam_conv
{
  af__pam_conv_fn pfConv;
  void *pvAppData;
} af__pam_conv_st;

typedef void *(*af__libc_calloc_fn)(size_t uNum, size_t uSize);
typedef void (*af__libc_free_fn)(void *pvPtr);
typedef int (*af__pam_start_fn)(const char *pcSvc, const char *pcUser,
                                const af__pam_conv_st *pstConv, void **ppvPamh);
typedef int (*af__pam_auth_fn)(void *pvPamh, int iFlags);
typedef int (*af__pam_end_fn)(void *pvPamh, int iStatus);

typedef struct af__pam_api
{
  bool_t bTried;
  bool_t bReady;
  void *pvLib;
  af__pam_start_fn pfStart;
  af__pam_auth_fn pfAuth;
  af__pam_end_fn pfEnd;
  af__libc_calloc_fn pfCalloc;
  af__libc_free_fn pfFree;
} af__pam_api_st;

typedef struct af__pam_pass_ctx
{
  const char *pcPass;
  size_t uPassLen;
  af__libc_calloc_fn pfCalloc;
  af__libc_free_fn pfFree;
} af__pam_pass_ctx_st;

static pthread_mutex_t g_stPamMtx = PTHREAD_MUTEX_INITIALIZER;
static af__pam_api_st g_stPamApi;

/* ============================ Linux-PAM 真实密码校验 ============================ */

static bool_t af__lin_pam_ensure(dm_out af__pam_api_st *pstOut)
{
  bool_t bOk = DM_FALSE;

  (void)pthread_mutex_lock(&g_stPamMtx);
  if (!g_stPamApi.bTried)
  {
    void *pvLib = dlopen("libpam.so.0", RTLD_LAZY | RTLD_LOCAL);
    g_stPamApi.bTried = DM_TRUE;
    if (NULL == pvLib)
    {
      pvLib = dlopen("libpam.so", RTLD_LAZY | RTLD_LOCAL);
    }
    if (NULL != pvLib)
    {
      g_stPamApi.pvLib = pvLib;
      g_stPamApi.pfStart = (af__pam_start_fn)dlsym(pvLib, "pam_start");
      g_stPamApi.pfAuth = (af__pam_auth_fn)dlsym(pvLib, "pam_authenticate");
      g_stPamApi.pfEnd = (af__pam_end_fn)dlsym(pvLib, "pam_end");
      g_stPamApi.pfCalloc = (af__libc_calloc_fn)dlsym(RTLD_DEFAULT, "calloc");
      g_stPamApi.pfFree = (af__libc_free_fn)dlsym(RTLD_DEFAULT, "free");
      if ((NULL != g_stPamApi.pfStart) && (NULL != g_stPamApi.pfAuth) &&
          (NULL != g_stPamApi.pfEnd) && (NULL != g_stPamApi.pfCalloc) &&
          (NULL != g_stPamApi.pfFree))
      {
        g_stPamApi.bReady = DM_TRUE;
      }
    }
  }
  bOk = g_stPamApi.bReady;
  if (bOk)
  {
    *pstOut = g_stPamApi;
  }
  (void)pthread_mutex_unlock(&g_stPamMtx);
  return bOk;
}

static void af__lin_pam_free_partial(dm_in const af__pam_pass_ctx_st *pstCtx,
                                     dm_io af__pam_resp_st *pastResp, dm_in int iFilled)
{
  int i = 0;

  for (i = 0; i < iFilled; i++)
  {
    if (NULL != pastResp[i].pcResp)
    {
      dm_secure_zero(pastResp[i].pcResp, pstCtx->uPassLen + 1u);
      pstCtx->pfFree(pastResp[i].pcResp);
      pastResp[i].pcResp = NULL;
    }
  }
  pstCtx->pfFree(pastResp);
}

static int af__lin_pam_conv(int iNumMsg, const af__pam_msg_st **ppstMsg,
                            af__pam_resp_st **ppstResp, void *pvAppData)
{
  const af__pam_pass_ctx_st *pstCtx = (const af__pam_pass_ctx_st *)pvAppData;
  af__pam_resp_st *pastResp = NULL;
  int i = 0;

  if ((iNumMsg <= 0) || (iNumMsg > AF_PAM_MAX_MSG) || (NULL == ppstMsg) || (NULL == ppstResp) ||
      (NULL == pstCtx) || (NULL == pstCtx->pcPass))
  {
    return AF_PAM_CONV_ERR;
  }
  pastResp = (af__pam_resp_st *)pstCtx->pfCalloc((size_t)iNumMsg, sizeof(af__pam_resp_st));
  if (NULL == pastResp)
  {
    return AF_PAM_CONV_ERR;
  }
  for (i = 0; i < iNumMsg; i++)
  {
    int iStyle = (NULL != ppstMsg[i]) ? ppstMsg[i]->iMsgStyle : 0;
    if ((AF_PAM_PROMPT_ECHO_OFF == iStyle) || (AF_PAM_PROMPT_ECHO_ON == iStyle))
    {
      char *pcCopy = (char *)pstCtx->pfCalloc(pstCtx->uPassLen + 1u, 1u);
      if (NULL == pcCopy)
      {
        af__lin_pam_free_partial(pstCtx, pastResp, i);
        return AF_PAM_CONV_ERR;
      }
      memcpy(pcCopy, pstCtx->pcPass, pstCtx->uPassLen);
      pcCopy[pstCtx->uPassLen] = '\0';
      pastResp[i].pcResp = pcCopy;
    }
  }
  *ppstResp = pastResp;
  return AF_PAM_SUCCESS;
}

int af_plat_od_verify(dm_in const char *pcUser, dm_in const char *pcPass)
{
  af__pam_api_st stApi;
  af__pam_pass_ctx_st stPassCtx;
  af__pam_conv_st stConv;
  void *pvPamh = NULL;
  const char *pcSvc = NULL;
  int iRc = AF_PAM_CONV_ERR;

  if ((NULL == pcUser) || ('\0' == pcUser[0]) || (NULL == pcPass) || ('\0' == pcPass[0]))
  {
    return -2;
  }
  if (!af__lin_pam_ensure(&stApi))
  {
    return -2;
  }
  stPassCtx.pcPass = pcPass;
  stPassCtx.uPassLen = strlen(pcPass);
  stPassCtx.pfCalloc = stApi.pfCalloc;
  stPassCtx.pfFree = stApi.pfFree;
  stConv.pfConv = af__lin_pam_conv;
  stConv.pvAppData = &stPassCtx;
  pcSvc = (0 == access("/etc/pam.d/sudo", R_OK)) ? "sudo" : "login";

  iRc = stApi.pfStart(pcSvc, pcUser, &stConv, &pvPamh);
  if ((AF_PAM_SUCCESS != iRc) || (NULL == pvPamh))
  {
    if (NULL != pvPamh)
    {
      (void)stApi.pfEnd(pvPamh, iRc);
    }
    return -2;
  }
  iRc = stApi.pfAuth(pvPamh, AF_PAM_SILENT);
  (void)stApi.pfEnd(pvPamh, iRc);
  if (AF_PAM_SUCCESS == iRc)
  {
    return 0;
  }
  if ((AF_PAM_AUTH_ERR == iRc) || (AF_PAM_CRED_INSUFF == iRc) || (AF_PAM_USER_UNKNOWN == iRc) ||
      (AF_PAM_MAXTRIES == iRc))
  {
    return -1;
  }
  return -2;
}

/* ============================ logind LockedHint 与纯熄屏唤醒 ============================ */

static bool_t af__lin_logind_get_display_path(dm_io GDBusConnection *pstBus, dm_out char *pcOut,
                                              dm_in size_t uCap)
{
  char acUserPath[128];
  GError *pstErr = NULL;
  GVariant *pstRes = NULL;
  GVariant *pstInner = NULL;
  const gchar *pcSid = NULL;
  const gchar *pcPath = NULL;
  bool_t bOk = DM_FALSE;

  pcOut[0] = '\0';
  snprintf(acUserPath, sizeof(acUserPath), "/org/freedesktop/login1/user/_%u", (unsigned)getuid());
  pstRes = g_dbus_connection_call_sync(
      pstBus, AF_LIN_LOGIN1_DEST, acUserPath, AF_LIN_DBUS_PROPS_IF, "Get",
      g_variant_new("(ss)", AF_LIN_LOGIN1_USER_IF, "Display"), G_VARIANT_TYPE("(v)"),
      G_DBUS_CALL_FLAGS_NO_AUTO_START, AF_LIN_UNLOCK_CALL_MS, NULL, &pstErr);
  if (NULL != pstErr)
  {
    g_error_free(pstErr);
    return DM_FALSE;
  }
  if (NULL == pstRes)
  {
    return DM_FALSE;
  }
  g_variant_get(pstRes, "(v)", &pstInner);
  if ((NULL != pstInner) && g_variant_is_of_type(pstInner, G_VARIANT_TYPE("(so)")))
  {
    g_variant_get(pstInner, "(&s&o)", &pcSid, &pcPath);
    if ((NULL != pcPath) && ('/' == pcPath[0]) && (0 != strcmp(pcPath, "/")))
    {
      snprintf(pcOut, uCap, "%s", pcPath);
      bOk = DM_TRUE;
    }
  }
  if (NULL != pstInner)
  {
    g_variant_unref(pstInner);
  }
  g_variant_unref(pstRes);
  return bOk;
}

bool_t af_lin_logind_is_screen_locked(dm_out bool_t *pbLocked)
{
  GError *pstErr = NULL;
  GDBusConnection *pstBus = NULL;
  GVariant *pstRes = NULL;
  GVariant *pstInner = NULL;
  char acSessPath[256];
  bool_t bOk = DM_FALSE;

  if (NULL == pbLocked)
  {
    return DM_FALSE;
  }
  *pbLocked = DM_FALSE;
  pstBus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &pstErr);
  if (NULL != pstErr)
  {
    g_error_free(pstErr);
    return DM_FALSE;
  }
  if (NULL == pstBus)
  {
    return DM_FALSE;
  }
  if (af__lin_logind_get_display_path(pstBus, acSessPath, sizeof(acSessPath)))
  {
    pstRes = g_dbus_connection_call_sync(
        pstBus, AF_LIN_LOGIN1_DEST, acSessPath, AF_LIN_DBUS_PROPS_IF, "Get",
        g_variant_new("(ss)", AF_LIN_LOGIN1_SESS_IF, "LockedHint"), G_VARIANT_TYPE("(v)"),
        G_DBUS_CALL_FLAGS_NO_AUTO_START, AF_LIN_UNLOCK_CALL_MS, NULL, &pstErr);
    if (NULL != pstErr)
    {
      g_error_free(pstErr);
    }
    if (NULL != pstRes)
    {
      g_variant_get(pstRes, "(v)", &pstInner);
      if ((NULL != pstInner) && g_variant_is_of_type(pstInner, G_VARIANT_TYPE_BOOLEAN))
      {
        *pbLocked = g_variant_get_boolean(pstInner) ? DM_TRUE : DM_FALSE;
        bOk = DM_TRUE;
      }
      if (NULL != pstInner)
      {
        g_variant_unref(pstInner);
      }
      g_variant_unref(pstRes);
    }
  }
  g_object_unref(pstBus);
  return bOk;
}

static bool_t af__lin_saver_is_active(dm_io GDBusConnection *pstBus)
{
  static const char *const k_apcDest[2] = {AF_LIN_GNOME_SS_DEST, AF_LIN_FD_SS_DEST};
  static const char *const k_apcPath[2] = {AF_LIN_GNOME_SS_PATH, AF_LIN_FD_SS_PATH};
  uint32 i = 0u;

  for (i = 0u; i < 2u; i++)
  {
    GError *pstErr = NULL;
    GVariant *pstRes = g_dbus_connection_call_sync(
        pstBus, k_apcDest[i], k_apcPath[i], k_apcDest[i], "GetActive", NULL, G_VARIANT_TYPE("(b)"),
        G_DBUS_CALL_FLAGS_NO_AUTO_START, AF_LIN_UNLOCK_CALL_MS, NULL, &pstErr);
    if (NULL != pstErr)
    {
      g_error_free(pstErr);
      continue;
    }
    if (NULL != pstRes)
    {
      gboolean bAct = FALSE;
      g_variant_get(pstRes, "(b)", &bAct);
      g_variant_unref(pstRes);
      return bAct ? DM_TRUE : DM_FALSE;
    }
  }
  return DM_FALSE;
}

static bool_t af__lin_dbus_deactivate_saver(dm_io GDBusConnection *pstBus)
{
  static const char *const k_apcDest[2] = {AF_LIN_GNOME_SS_DEST, AF_LIN_FD_SS_DEST};
  static const char *const k_apcPath[2] = {AF_LIN_GNOME_SS_PATH, AF_LIN_FD_SS_PATH};
  uint32 i = 0u;

  for (i = 0u; i < 2u; i++)
  {
    GError *pstErr = NULL;
    GVariant *pstRes = g_dbus_connection_call_sync(
        pstBus, k_apcDest[i], k_apcPath[i], k_apcDest[i], "SetActive",
        g_variant_new("(b)", FALSE), NULL, G_DBUS_CALL_FLAGS_NO_AUTO_START, AF_LIN_UNLOCK_CALL_MS,
        NULL, &pstErr);
    if (NULL != pstErr)
    {
      g_error_free(pstErr);
      continue;
    }
    if (NULL != pstRes)
    {
      g_variant_unref(pstRes);
    }
    return DM_TRUE;
  }
  return DM_FALSE;
}

static bool_t af__lin_wake_is_locked_cb(dm_io void *pvCtx)
{
  (void)pvCtx;
  return af_lin_portal_is_screen_locked();
}

static bool_t af__lin_wake_saver_active_cb(dm_io void *pvCtx)
{
  return af__lin_saver_is_active((GDBusConnection *)pvCtx);
}

static void af__lin_wake_sim_activity_cb(dm_io void *pvCtx)
{
  GDBusConnection *pstBus = (GDBusConnection *)pvCtx;
  GError *pstErr = NULL;
  GVariant *pstRes = g_dbus_connection_call_sync(
      pstBus, AF_LIN_FD_SS_DEST, AF_LIN_FD_SS_PATH, AF_LIN_FD_SS_DEST, "SimulateUserActivity",
      NULL, NULL, G_DBUS_CALL_FLAGS_NO_AUTO_START, AF_LIN_UNLOCK_CALL_MS, NULL, &pstErr);

  if (NULL != pstRes)
  {
    g_variant_unref(pstRes);
  }
  if (NULL != pstErr)
  {
    g_error_free(pstErr);
  }
}

static bool_t af__lin_wake_deactivate_cb(dm_io void *pvCtx)
{
  return af__lin_dbus_deactivate_saver((GDBusConnection *)pvCtx);
}

static void af__lin_wake_sleep(dm_in const af_lin_wake_ops_st *pstOps, dm_in uint32 u32Ms)
{
  if (NULL != pstOps->pfSleepMs)
  {
    pstOps->pfSleepMs(u32Ms);
  }
  else
  {
    dm_sleep(u32Ms);
  }
}

bool_t af_lin_wake_screensaver_exec(dm_in const af_lin_wake_ops_st *pstOps, dm_io void *pvCtx)
{
  uint32 i = 0u;

  if ((NULL == pstOps) || (NULL == pstOps->pfIsScreenLocked) || (NULL == pstOps->pfSaverIsActive) ||
      (NULL == pstOps->pfSimulateActivity) || (NULL == pstOps->pfDeactivateSaver))
  {
    return DM_FALSE;
  }
  /* 绝对安全底线：真锁屏时严禁唤醒或绕过锁屏 */
  if (pstOps->pfIsScreenLocked(pvCtx))
  {
    return DM_FALSE;
  }
  if (!pstOps->pfSaverIsActive(pvCtx))
  {
    return DM_TRUE;
  }
  pstOps->pfSimulateActivity(pvCtx);
  af__lin_wake_sleep(pstOps, AF_LIN_WAKE_POLL_MS);
  if (!pstOps->pfSaverIsActive(pvCtx))
  {
    return DM_TRUE;
  }
  /* 再次复核锁屏状态，防止 50ms 窗口内并发锁屏竞态 */
  if (pstOps->pfIsScreenLocked(pvCtx))
  {
    return DM_FALSE;
  }
  if (!pstOps->pfDeactivateSaver(pvCtx))
  {
    DM_LOG_WARN("failed to dismiss unlocked lid-blank screensaver shield via SetActive(false)");
    return DM_FALSE;
  }
  for (i = 0u; i < AF_LIN_WAKE_POLL_CNT; i++)
  {
    if (!pstOps->pfSaverIsActive(pvCtx))
    {
      DM_LOG_INFO("dismissed unlocked lid-blank screensaver shield");
      return DM_TRUE;
    }
    af__lin_wake_sleep(pstOps, AF_LIN_WAKE_POLL_MS);
  }
  if (!pstOps->pfSaverIsActive(pvCtx))
  {
    DM_LOG_INFO("dismissed unlocked lid-blank screensaver shield");
    return DM_TRUE;
  }
  DM_LOG_WARN("unlocked lid-blank screensaver shield still active after %ums",
              AF_LIN_WAKE_POLL_CNT * AF_LIN_WAKE_POLL_MS);
  return DM_FALSE;
}

void af_lin_portal_wake_screensaver_if_unlocked(void)
{
  static const af_lin_wake_ops_st k_stOps = {
      .pfIsScreenLocked = af__lin_wake_is_locked_cb,
      .pfSaverIsActive = af__lin_wake_saver_active_cb,
      .pfSimulateActivity = af__lin_wake_sim_activity_cb,
      .pfDeactivateSaver = af__lin_wake_deactivate_cb,
      .pfSleepMs = dm_sleep,
  };
  GError *pstErr = NULL;
  GDBusConnection *pstBus = NULL;

  /* 绝对安全底线：真锁屏时严禁唤醒或绕过锁屏 */
  if (af_lin_portal_is_screen_locked())
  {
    return;
  }
  pstBus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &pstErr);
  if (NULL != pstErr)
  {
    g_error_free(pstErr);
    return;
  }
  if (NULL == pstBus)
  {
    return;
  }
  (void)af_lin_wake_screensaver_exec(&k_stOps, pstBus);
  g_object_unref(pstBus);
}

/* ============================ 经真实密码鉴权的会话解锁 ============================ */

int af_plat_unlock_session(dm_in const char *pcPassword)
{
  char acUser[64];
  GError *pstErr = NULL;
  GDBusConnection *pstBus = NULL;
  bool_t bCalled = DM_FALSE;
  int iOdRc = -2;
  uint32 i = 0u;

  if ((NULL == pcPassword) || ('\0' == pcPassword[0]))
  {
    return DM_INVALID;
  }
  acUser[0] = '\0';
  af_plat_current_user(acUser, sizeof(acUser));
  if ('\0' == acUser[0])
  {
    return DM_FAILD;
  }
  /* 必须先通过真实 OS 登录密码验证，严禁跳过鉴权 */
  iOdRc = af_plat_od_verify(acUser, pcPassword);
  if (-1 == iOdRc)
  {
    return AF_ERR_WRONG_PW;
  }
  if (0 != iOdRc)
  {
    return DM_FAILD;
  }
  if (!af_lin_portal_is_screen_locked())
  {
    af_lin_portal_wake_screensaver_if_unlocked();
    return DM_SUCCESS;
  }
  pstBus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &pstErr);
  if (NULL != pstErr)
  {
    g_error_free(pstErr);
    return DM_FAILD;
  }
  if (NULL == pstBus)
  {
    return DM_FAILD;
  }
  bCalled = af__lin_dbus_deactivate_saver(pstBus);
  g_object_unref(pstBus);
  if (!bCalled)
  {
    return DM_FAILD;
  }
  for (i = 0u; i < AF_LIN_UNLOCK_POLL_CNT; i++)
  {
    if (!af_lin_portal_is_screen_locked())
    {
      return DM_SUCCESS;
    }
    dm_sleep(AF_LIN_UNLOCK_POLL_MS);
  }
  return DM_FAILD;
}
