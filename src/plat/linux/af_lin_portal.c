/**
 ******************************************************************************
 * @file    af_lin_portal.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux 双轨会话（GNOME Mutter 快轨 + XDG Desktop Portal 主轨）、restore_token 持久化与锁屏检测。
 ******************************************************************************
 */

#define DM_LOG_MOD "lin_portal"

#include "af_lin_int.h"

#include <gio/gio.h>
#include <gio/gunixfdlist.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define AF_PORTAL_DEST       "org.freedesktop.portal.Desktop"
#define AF_PORTAL_PATH       "/org/freedesktop/portal/desktop"
#define AF_PORTAL_SC_IFACE   "org.freedesktop.portal.ScreenCast"
#define AF_PORTAL_RD_IFACE   "org.freedesktop.portal.RemoteDesktop"
#define AF_PORTAL_REQ_IFACE  "org.freedesktop.portal.Request"
#define AF_PORTAL_SESS_IFACE "org.freedesktop.portal.Session"
#define AF_MUTTER_SC_DEST    "org.gnome.Mutter.ScreenCast"
#define AF_MUTTER_SC_PATH    "/org/gnome/Mutter/ScreenCast"
#define AF_MUTTER_SC_SESS    "org.gnome.Mutter.ScreenCast.Session"
#define AF_MUTTER_SC_STREAM  "org.gnome.Mutter.ScreenCast.Stream"
#define AF_MUTTER_RD_DEST    "org.gnome.Mutter.RemoteDesktop"
#define AF_MUTTER_RD_PATH    "/org/gnome/Mutter/RemoteDesktop"
#define AF_MUTTER_RD_SESS    "org.gnome.Mutter.RemoteDesktop.Session"
#define AF_PORTAL_CALL_MS    5000
#define AF_PORTAL_START_MS   60000
#define AF_PORTAL_LOCK_MS    1500
#define AF_PORTAL_TOK_CAP    512u

typedef struct af__portal_wait
{
  GMainLoop *pstLoop; bool_t bDone; uint32 u32Resp, u32NodeId; GVariant *pstResults;
} af__portal_wait_st;

typedef struct af__portal_state
{
  pthread_mutex_t stMtx;
  GDBusConnection *pstBus; GCancellable *pstCancel; GMainLoop *pstActiveLoop;
  bool_t bActive, bIsMutter;
  af_lin_portal_info_st stInfo;
  char acSessionPath[256], acMutterScPath[256], acMutterStreamPath[256];
  uint32 u32Seq;
} af__portal_state_st;

typedef struct af__xdg_req_cfg
{
  GDBusConnection *pstBus; GMainContext *pstCtx; GCancellable *pstCancel;
  const char *pcIface, *pcMethod, *pcReqPath;
  GVariant *pstParams; uint32 u32TimeoutMs;
} af__xdg_req_cfg_st;

static af__portal_state_st g_stPortal = {
    .stMtx = PTHREAD_MUTEX_INITIALIZER,
    .stInfo = {.iPwFd = -1, .iEisFd = -1},
};

/* ============================ 等待循环、请求路径与 FD 工具 ============================ */

static void af__portal_reset_info(dm_out af_lin_portal_info_st *pstInfo)
{
  if (NULL != pstInfo) { memset(pstInfo, 0, sizeof(*pstInfo)); pstInfo->iPwFd = -1; pstInfo->iEisFd = -1; }
}

static bool_t af__portal_token_path(dm_out char *pcOut, dm_in size_t uCap)
{
  char acDir[AF_PATH_MAX];
  if ((NULL == pcOut) || (0u == uCap) || (DM_SUCCESS != af_plat_default_data_dir(acDir, sizeof(acDir)))) { return DM_FALSE; }
  (void)af_plat_mkdir_private(acDir);
  snprintf(pcOut, uCap, "%s/portal-token.json", acDir);
  return DM_TRUE;
}

static gboolean af__portal_on_timeout(dm_io gpointer pvData)
{
  af__portal_wait_st *pstW = (af__portal_wait_st *)pvData;
  if ((NULL != pstW) && (NULL != pstW->pstLoop)) { g_main_loop_quit(pstW->pstLoop); }
  return G_SOURCE_REMOVE;
}
static void af__portal_on_cancel(dm_in GCancellable *pstC, dm_io gpointer pvData)
{
  af__portal_wait_st *pstW = (af__portal_wait_st *)pvData;
  (void)pstC;
  if ((NULL != pstW) && (NULL != pstW->pstLoop)) { g_main_loop_quit(pstW->pstLoop); }
}

static void af__portal_on_sig(dm_in GDBusConnection *pstConn, dm_in const gchar *pcSender,
                              dm_in const gchar *pcObj, dm_in const gchar *pcIface,
                              dm_in const gchar *pcSig, dm_in GVariant *pstParams,
                              dm_io gpointer pvUser)
{
  af__portal_wait_st *pstW = (af__portal_wait_st *)pvUser;
  (void)pstConn; (void)pcSender; (void)pcObj; (void)pcIface;
  if ((NULL == pstW) || (NULL == pstParams)) { return; }
  if (0 == strcmp(pcSig, "PipeWireStreamAdded"))
  {
    guint32 u32Node = 0u;
    g_variant_get(pstParams, "(u)", &u32Node);
    pstW->u32NodeId = (uint32)u32Node;
  }
  else
  {
    guint32 u32Code = 2u; GVariant *pstDict = NULL;
    g_variant_get(pstParams, "(u@a{sv})", &u32Code, &pstDict);
    pstW->u32Resp = (uint32)u32Code; pstW->pstResults = pstDict;
  }
  pstW->bDone = DM_TRUE;
  if (NULL != pstW->pstLoop) { g_main_loop_quit(pstW->pstLoop); }
}

static void af__portal_run_wait(dm_io GMainContext *pstCtx, dm_in GCancellable *pstCancel,
                                dm_io af__portal_wait_st *pstWait, dm_in uint32 u32TimeoutMs)
{
  GSource *pstTimer = g_timeout_source_new(u32TimeoutMs);
  gulong uCancelId = 0u;

  pstWait->pstLoop = g_main_loop_new(pstCtx, FALSE);
  g_source_set_callback(pstTimer, af__portal_on_timeout, pstWait, NULL);
  g_source_attach(pstTimer, pstCtx); g_source_unref(pstTimer);
  if (NULL != pstCancel) { uCancelId = g_cancellable_connect(pstCancel, G_CALLBACK(af__portal_on_cancel), pstWait, NULL); }
  (void)pthread_mutex_lock(&g_stPortal.stMtx);
  g_stPortal.pstActiveLoop = pstWait->pstLoop;
  (void)pthread_mutex_unlock(&g_stPortal.stMtx);
  if ((!pstWait->bDone) && ((NULL == pstCancel) || (!g_cancellable_is_cancelled(pstCancel)))) { g_main_loop_run(pstWait->pstLoop); }
  (void)pthread_mutex_lock(&g_stPortal.stMtx);
  g_stPortal.pstActiveLoop = NULL;
  (void)pthread_mutex_unlock(&g_stPortal.stMtx);
  if ((NULL != pstCancel) && (0u != uCancelId)) { g_cancellable_disconnect(pstCancel, uCancelId); }
  g_main_loop_unref(pstWait->pstLoop); pstWait->pstLoop = NULL;
}

static void af__portal_make_req_path(dm_in GDBusConnection *pstBus, dm_out char acTok[64],
                                     dm_out char acPath[256])
{
  const gchar *pcUnique = g_dbus_connection_get_unique_name(pstBus);
  char acSender[128] = {0};
  size_t i = 0u, j = 0u;
  uint32 u32Seq = 0u;

  (void)pthread_mutex_lock(&g_stPortal.stMtx);
  u32Seq = ++g_stPortal.u32Seq;
  (void)pthread_mutex_unlock(&g_stPortal.stMtx);
  for (i = 0u; (NULL != pcUnique) && ('\0' != pcUnique[i]) && (j + 1u < sizeof(acSender)); i++)
  {
    if (':' != pcUnique[i]) { acSender[j++] = ('.' == pcUnique[i]) ? '_' : pcUnique[i]; }
  }
  snprintf(acTok, 64u, "afar_%u_%u", (unsigned)getpid(), (unsigned)u32Seq);
  snprintf(acPath, 256u, "/org/freedesktop/portal/desktop/request/%s/%s", acSender, acTok);
}

static int af__portal_call_fd(dm_in GDBusConnection *pstBus, dm_in const char *pcDest,
                              dm_in const char *pcPath, dm_in const char *pcIface,
                              dm_in const char *pcMethod, dm_in GVariant *pstParams,
                              dm_in GCancellable *pstCancel)
{
  GUnixFDList *pstFds = NULL; GError *pstErr = NULL;
  GVariant *pstRes = g_dbus_connection_call_with_unix_fd_list_sync(
      pstBus, pcDest, pcPath, pcIface, pcMethod, pstParams, G_VARIANT_TYPE("(h)"),
      G_DBUS_CALL_FLAGS_NONE, AF_PORTAL_CALL_MS, NULL, &pstFds, pstCancel, &pstErr);
  gint32 i32Idx = -1; int iFd = -1;

  if (NULL != pstErr)
  {
    DM_LOG_WARN("portal %s fd failed: %s", pcMethod, pstErr->message);
    g_error_free(pstErr);
    return -1;
  }
  if ((NULL != pstRes) && (NULL != pstFds))
  {
    g_variant_get(pstRes, "(h)", &i32Idx);
    if ((i32Idx >= 0) && (i32Idx < g_unix_fd_list_get_length(pstFds))) { iFd = g_unix_fd_list_get(pstFds, i32Idx, NULL); }
  }
  if (NULL != pstFds) { g_object_unref(pstFds); }
  if (NULL != pstRes) { g_variant_unref(pstRes); }
  return iFd;
}

static bool_t af__portal_call_obj(dm_in GDBusConnection *pstBus, dm_in const char *pcDest,
                                  dm_in const char *pcPath, dm_in const char *pcIface,
                                  dm_in const char *pcMethod, dm_in GVariant *pstParams,
                                  dm_in GCancellable *pstCancel, dm_out char acOut[256])
{
  GError *pstErr = NULL;
  GVariant *pstRes = g_dbus_connection_call_sync(
      pstBus, pcDest, pcPath, pcIface, pcMethod, pstParams, G_VARIANT_TYPE("(o)"),
      G_DBUS_CALL_FLAGS_NONE, AF_PORTAL_CALL_MS, pstCancel, &pstErr);
  const gchar *pcTmp = NULL;

  acOut[0] = '\0';
  if (NULL != pstErr)
  {
    DM_LOG_WARN("portal %s obj failed: %s", pcMethod, pstErr->message);
    g_error_free(pstErr);
    return DM_FALSE;
  }
  if (NULL == pstRes) { return DM_FALSE; }
  g_variant_get(pstRes, "(&o)", &pcTmp);
  snprintf(acOut, 256u, "%s", (NULL != pcTmp) ? pcTmp : "");
  g_variant_unref(pstRes);
  return ('\0' != acOut[0]) ? DM_TRUE : DM_FALSE;
}

/* ============================ 锁屏检测、权限与 Token 原子持久化 ============================ */

static GDBusConnection *af__portal_session_bus(dm_in GCancellable *pstCancel)
{
  GError *pstErr = NULL;
  GDBusConnection *pstBus = g_bus_get_sync(G_BUS_TYPE_SESSION, pstCancel, &pstErr);
  if (NULL != pstErr) { g_error_free(pstErr); return NULL; }
  return pstBus;
}

static void af__xdg_close_session(dm_in GDBusConnection *pstBus, dm_in const char *pcSess)
{
  if ((NULL != pstBus) && (NULL != pcSess) && ('\0' != pcSess[0]))
  {
    g_dbus_connection_call(pstBus, AF_PORTAL_DEST, pcSess, AF_PORTAL_SESS_IFACE, "Close", NULL,
                           NULL, G_DBUS_CALL_FLAGS_NONE, AF_PORTAL_LOCK_MS, NULL, NULL, NULL);
  }
}

bool_t af_lin_portal_needs_screencast(dm_in uint32 u32SrcTypes)
{
  return (0u != u32SrcTypes) ? DM_TRUE : DM_FALSE;
}

static void af__mutter_stop_sessions(dm_in GDBusConnection *pstBus, dm_in const char *pcRd,
                                     dm_in const char *pcSc)
{
  const char *const apcD[2] = {AF_MUTTER_SC_DEST, AF_MUTTER_RD_DEST};
  const char *const apcI[2] = {AF_MUTTER_SC_SESS, AF_MUTTER_RD_SESS};
  const char *const apcP[2] = {pcSc, pcRd};
  uint32 i = 0u;

  if (NULL == pstBus) { return; }
  for (i = 0u; i < 2u; i++)
  {
    if ((NULL != apcP[i]) && ('\0' != apcP[i][0]))
    {
      g_dbus_connection_call(pstBus, apcD[i], apcP[i], apcI[i], "Stop", NULL, NULL,
                             G_DBUS_CALL_FLAGS_NONE, AF_PORTAL_LOCK_MS, NULL, NULL, NULL);
    }
  }
}

static void af__portal_commit(dm_in GDBusConnection *pstBus, dm_in bool_t bMutter,
                              dm_in uint32 u32SrcTypes, dm_in const char *const apcP[3],
                              dm_in const af_lin_portal_info_st *pstInfo)
{
  (void)pthread_mutex_lock(&g_stPortal.stMtx);
  g_stPortal.pstBus = (GDBusConnection *)g_object_ref(pstBus);
  g_stPortal.bActive = DM_TRUE;
  g_stPortal.bIsMutter = bMutter;
  snprintf(g_stPortal.acSessionPath, sizeof(g_stPortal.acSessionPath), "%s", apcP[0]);
  snprintf(g_stPortal.acMutterScPath, sizeof(g_stPortal.acMutterScPath), "%s", apcP[1]);
  snprintf(g_stPortal.acMutterStreamPath, sizeof(g_stPortal.acMutterStreamPath), "%s", apcP[2]);
  g_stPortal.stInfo = *pstInfo;
  (void)pthread_mutex_unlock(&g_stPortal.stMtx);
  DM_LOG_INFO("portal opened track=%s src=%u node=%u eis=%d dbus_fb=%d",
              bMutter ? "mutter" : "xdg", (unsigned)u32SrcTypes, (unsigned)pstInfo->u32PwNodeId,
              (pstInfo->iEisFd >= 0) ? 1 : 0, (int)pstInfo->bFallbackDbus);
}

static bool_t af__portal_probe_prop(dm_in GDBusConnection *pstBus, dm_in const char *pcDest,
                                    dm_in const char *pcPath, dm_in const char *pcIface,
                                    dm_in const char *pcProp)
{
  GError *pstErr = NULL;
  GVariant *pstRes = g_dbus_connection_call_sync(
      pstBus, pcDest, pcPath, "org.freedesktop.DBus.Properties", "Get",
      g_variant_new("(ss)", pcIface, pcProp), G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE,
      AF_PORTAL_LOCK_MS, NULL, &pstErr);
  if (NULL != pstErr) { g_error_free(pstErr); return DM_FALSE; }
  if (NULL != pstRes) { g_variant_unref(pstRes); return DM_TRUE; }
  return DM_FALSE;
}

bool_t af_lin_portal_is_available(void)
{
  GDBusConnection *pstBus = af__portal_session_bus(NULL);
  bool_t bAvail = DM_FALSE;

  if (NULL == pstBus) { return DM_FALSE; }
  bAvail = (af__portal_probe_prop(pstBus, AF_PORTAL_DEST, AF_PORTAL_PATH, AF_PORTAL_SC_IFACE,
                                  "version") ||
            af__portal_probe_prop(pstBus, AF_MUTTER_SC_DEST, AF_MUTTER_SC_PATH, AF_MUTTER_SC_DEST,
                                  "Version"))
               ? DM_TRUE
               : DM_FALSE;
  g_object_unref(pstBus);
  return bAvail;
}

/* ============================ GNOME 50 Mutter 未锁屏快轨 ============================ */

static bool_t af__mutter_setup_stream(dm_in GDBusConnection *pstBus, dm_in GCancellable *pstCancel,
                                      dm_in uint32 u32SrcTypes, dm_in bool_t bNoCursor,
                                      dm_out char aacPaths[3][256])
{
  GVariant *pstProp = NULL;
  GVariant *pstIn = NULL;
  GVariantBuilder stB;
  GError *pstErr = NULL;
  char acConn[64] = {0};
  bool_t bVirtOnly = ((0u != (u32SrcTypes & AF_LIN_PORTAL_SRC_VIRTUAL)) &&
                      (0u == (u32SrcTypes & AF_LIN_PORTAL_SRC_MONITOR)))
                         ? DM_TRUE
                         : DM_FALSE;

  if (!af__portal_call_obj(pstBus, AF_MUTTER_RD_DEST, AF_MUTTER_RD_PATH, AF_MUTTER_RD_DEST,
                           "CreateSession", NULL, pstCancel, aacPaths[0]))
  {
    return DM_FALSE;
  }
  if (!af_lin_portal_needs_screencast(u32SrcTypes)) { return DM_TRUE; }
  pstProp = g_dbus_connection_call_sync(
      pstBus, AF_MUTTER_RD_DEST, aacPaths[0], "org.freedesktop.DBus.Properties", "Get",
      g_variant_new("(ss)", AF_MUTTER_RD_SESS, "SessionId"), G_VARIANT_TYPE("(v)"),
      G_DBUS_CALL_FLAGS_NONE, AF_PORTAL_CALL_MS, pstCancel, &pstErr);
  if (NULL != pstErr)
  {
    DM_LOG_WARN("Mutter SessionId failed: %s", pstErr->message);
    g_error_free(pstErr);
    return DM_FALSE;
  }
  g_variant_get(pstProp, "(v)", &pstIn);
  g_variant_builder_init(&stB, G_VARIANT_TYPE("a{sv}"));
  g_variant_builder_add(&stB, "{sv}", "remote-desktop-session-id",
                        g_variant_new_string(g_variant_get_string(pstIn, NULL)));
  g_variant_unref(pstIn);
  g_variant_unref(pstProp);
  if (!af__portal_call_obj(pstBus, AF_MUTTER_SC_DEST, AF_MUTTER_SC_PATH, AF_MUTTER_SC_DEST,
                           "CreateSession", g_variant_new("(a{sv})", &stB), pstCancel, aacPaths[1]))
  {
    return DM_FALSE;
  }
  if (!bVirtOnly) { (void)af_lin_disp_first_active_conn(acConn, sizeof(acConn)); }
  g_variant_builder_init(&stB, G_VARIANT_TYPE("a{sv}"));
  g_variant_builder_add(&stB, "{sv}", "cursor-mode", g_variant_new_uint32(bNoCursor ? 2u : 1u));
  if (bVirtOnly || ('\0' == acConn[0]))
  {
    g_variant_builder_add(&stB, "{sv}", "is-platform", g_variant_new_boolean(FALSE));
    return af__portal_call_obj(pstBus, AF_MUTTER_SC_DEST, aacPaths[1], AF_MUTTER_SC_SESS,
                               "RecordVirtual", g_variant_new("(a{sv})", &stB), pstCancel,
                               aacPaths[2]);
  }
  return af__portal_call_obj(pstBus, AF_MUTTER_SC_DEST, aacPaths[1], AF_MUTTER_SC_SESS,
                             "RecordMonitor", g_variant_new("(sa{sv})", acConn, &stB), pstCancel,
                             aacPaths[2]);
}

static int af__portal_try_mutter(dm_in GDBusConnection *pstBus, dm_io GMainContext *pstCtx,
                                 dm_in GCancellable *pstCancel, dm_in uint32 u32SrcTypes,
                                 dm_in bool_t bNoCursor)
{
  char aacP[3][256] = {{0}};
  af__portal_wait_st stWait = {0};
  guint uSubId = 0u;
  GVariant *pstRes = NULL;
  GVariantBuilder stB;
  GError *pstErr = NULL;
  af_lin_portal_info_st stInfo;
  const char *apcPaths[3] = {aacP[0], aacP[1], aacP[2]};
  bool_t bNeedSc = af_lin_portal_needs_screencast(u32SrcTypes);
  bool_t bClipReq = DM_FALSE;

  if (!af__mutter_setup_stream(pstBus, pstCancel, u32SrcTypes, bNoCursor, aacP))
  {
    af__mutter_stop_sessions(pstBus, aacP[0], aacP[1]);
    return DM_UNSUPPORTED;
  }
  bClipReq = af_lin_clip_portal_request(pstBus, aacP[0]);
  if (bNeedSc)
  {
    uSubId = g_dbus_connection_signal_subscribe(
        pstBus, AF_MUTTER_SC_DEST, AF_MUTTER_SC_STREAM, "PipeWireStreamAdded", aacP[2], NULL,
        G_DBUS_SIGNAL_FLAGS_NONE, af__portal_on_sig, &stWait, NULL);
  }
  pstRes = g_dbus_connection_call_sync(pstBus, AF_MUTTER_RD_DEST, aacP[0], AF_MUTTER_RD_SESS,
                                       "Start", NULL, NULL, G_DBUS_CALL_FLAGS_NONE,
                                       AF_PORTAL_CALL_MS, pstCancel, &pstErr);
  if (NULL != pstErr)
  {
    DM_LOG_WARN("Mutter RemoteDesktop Start failed: %s", pstErr->message);
    g_error_free(pstErr);
    if (0u != uSubId) { g_dbus_connection_signal_unsubscribe(pstBus, uSubId); }
    af__mutter_stop_sessions(pstBus, aacP[0], aacP[1]);
    return DM_FAILD;
  }
  if (NULL != pstRes) { g_variant_unref(pstRes); }
  if (bNeedSc)
  {
    af__portal_run_wait(pstCtx, pstCancel, &stWait, AF_PORTAL_CALL_MS);
    g_dbus_connection_signal_unsubscribe(pstBus, uSubId);
    if ((!stWait.bDone) || (0u == stWait.u32NodeId))
    {
      DM_LOG_WARN("Mutter PipeWireStreamAdded wait failed (done=%d node=%u)", (int)stWait.bDone,
                  (unsigned)stWait.u32NodeId);
      af__mutter_stop_sessions(pstBus, aacP[0], aacP[1]);
      return DM_FAILD;
    }
  }
  g_variant_builder_init(&stB, G_VARIANT_TYPE("a{sv}"));
  af__portal_reset_info(&stInfo);
  stInfo.u32PwNodeId = bNeedSc ? stWait.u32NodeId : 0u;
  stInfo.iEisFd = af__portal_call_fd(pstBus, AF_MUTTER_RD_DEST, aacP[0], AF_MUTTER_RD_SESS,
                                     "ConnectToEIS", g_variant_new("(a{sv})", &stB), pstCancel);
  stInfo.bHasCursorMeta = bNoCursor;
  stInfo.bFallbackDbus = (stInfo.iEisFd < 0) ? DM_TRUE : DM_FALSE;
  af__portal_commit(pstBus, DM_TRUE, u32SrcTypes, apcPaths, &stInfo);
  if (bClipReq) { (void)af_lin_clip_portal_attach(pstBus, aacP[0]); }
  return DM_SUCCESS;
}

/* ============================ 标准 XDG Portal 主轨 ============================ */

static int af__xdg_call_req(dm_in const af__xdg_req_cfg_st *pstC, dm_out uint32 *pu32Code, dm_out GVariant **ppResults)
{
  af__portal_wait_st stWait = {0};
  guint uSubId = g_dbus_connection_signal_subscribe(pstC->pstBus, AF_PORTAL_DEST, AF_PORTAL_REQ_IFACE, "Response",
                                                    pstC->pcReqPath, NULL, G_DBUS_SIGNAL_FLAGS_NONE, af__portal_on_sig, &stWait, NULL);
  GError *pstErr = NULL;
  GVariant *pstRet = g_dbus_connection_call_sync(pstC->pstBus, AF_PORTAL_DEST, AF_PORTAL_PATH, pstC->pcIface, pstC->pcMethod,
                                                 pstC->pstParams, G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE,
                                                 AF_PORTAL_CALL_MS, pstC->pstCancel, &pstErr);

  *pu32Code = 2u; *ppResults = NULL;
  if (NULL != pstErr)
  {
    DM_LOG_WARN("XDG %s failed: %s", pstC->pcMethod, pstErr->message);
    g_error_free(pstErr);
    g_dbus_connection_signal_unsubscribe(pstC->pstBus, uSubId);
    return DM_FAILD;
  }
  if (NULL != pstRet) { g_variant_unref(pstRet); }
  af__portal_run_wait(pstC->pstCtx, pstC->pstCancel, &stWait, pstC->u32TimeoutMs);
  g_dbus_connection_signal_unsubscribe(pstC->pstBus, uSubId);
  if (!stWait.bDone)
  {
    if (NULL != stWait.pstResults) { g_variant_unref(stWait.pstResults); }
    return DM_TIMEOUT;
  }
  *pu32Code = stWait.u32Resp;
  *ppResults = stWait.pstResults;
  return DM_SUCCESS;
}

static bool_t af__xdg_parse_start(dm_in GVariant *pstRes, dm_in const char *pcTokPath,
                                  dm_in uint32 u32SrcTypes, dm_out af_lin_portal_info_st *pstInfo)
{
  const gchar *pcNewTok = NULL;
  GVariant *pstStreams = NULL;
  GVariant *pstProps = NULL;
  GVariantIter stIt;
  guint32 u32Node = 0u;

  if ((NULL == pstRes) || (NULL == pstInfo)) { return DM_FALSE; }
  if (g_variant_lookup(pstRes, "restore_token", "&s", &pcNewTok) && (NULL != pcNewTok) &&
      ('\0' != pcNewTok[0]) && (NULL != pcTokPath) && ('\0' != pcTokPath[0]))
  {
    (void)af_lin_portal_token_save(pcTokPath, pcNewTok);
  }
  if (!af_lin_portal_needs_screencast(u32SrcTypes)) { return DM_TRUE; }
  pstStreams = g_variant_lookup_value(pstRes, "streams", G_VARIANT_TYPE("a(ua{sv})"));
  if (NULL == pstStreams) { return DM_FALSE; }
  g_variant_iter_init(&stIt, pstStreams);
  if (g_variant_iter_next(&stIt, "(u@a{sv})", &u32Node, &pstProps))
  {
    gint32 i32W = 0;
    gint32 i32H = 0;
    pstInfo->u32PwNodeId = (uint32)u32Node;
    if ((NULL != pstProps) && g_variant_lookup(pstProps, "size", "(ii)", &i32W, &i32H) &&
        (i32W > 0) && (i32H > 0))
    {
      pstInfo->u32SrcW = (uint32)i32W;
      pstInfo->u32SrcH = (uint32)i32H;
    }
    if (NULL != pstProps) { g_variant_unref(pstProps); }
  }
  g_variant_unref(pstStreams);
  return (0u != pstInfo->u32PwNodeId) ? DM_TRUE : DM_FALSE;
}

bool_t af_lin_portal_parse_start_for_test(dm_in const void *pvRes, dm_in uint32 u32SrcTypes,
                                          dm_out af_lin_portal_info_st *pstInfo)
{
  if (NULL == pstInfo) { return DM_FALSE; }
  af__portal_reset_info(pstInfo);
  return af__xdg_parse_start((GVariant *)pvRes, "", u32SrcTypes, pstInfo);
}

static void af__xdg_init_opts(dm_in GDBusConnection *pstBus, dm_out char acTok[64],
                              dm_out char acReq[256], dm_out GVariantBuilder *pstB,
                              dm_in const char *pcRestoreTok)
{
  af__portal_make_req_path(pstBus, acTok, acReq);
  g_variant_builder_init(pstB, G_VARIANT_TYPE("a{sv}"));
  g_variant_builder_add(pstB, "{sv}", "handle_token", g_variant_new_string(acTok));
  if (NULL != pcRestoreTok)
  {
    g_variant_builder_add(pstB, "{sv}", "persist_mode", g_variant_new_uint32(2u));
    if ('\0' != pcRestoreTok[0]) { g_variant_builder_add(pstB, "{sv}", "restore_token", g_variant_new_string(pcRestoreTok)); }
  }
}

static bool_t af__xdg_call_ok(dm_in const af__xdg_req_cfg_st *pstC)
{
  GVariant *pstRes = NULL; uint32 u32Code = 2u; int iRc = af__xdg_call_req(pstC, &u32Code, &pstRes);
  if (NULL != pstRes) { g_variant_unref(pstRes); }
  return ((DM_SUCCESS == iRc) && (0u == u32Code)) ? DM_TRUE : DM_FALSE;
}

static int af__xdg_prepare(dm_in GDBusConnection *pstBus, dm_io GMainContext *pstCtx,
                           dm_in GCancellable *pstCancel, dm_in uint32 u32SrcTypes,
                           dm_in bool_t bNoCursor, dm_in const char *pcTok, dm_out char acSess[256])
{
  char acTok[64], acReq[256]; GVariantBuilder stB; GVariant *pstRes = NULL;
  uint32 u32Code = 2u; const gchar *pcH = NULL;
  af__xdg_req_cfg_st stC = {pstBus, pstCtx, pstCancel, AF_PORTAL_RD_IFACE,
                            "CreateSession", acReq, NULL, AF_PORTAL_CALL_MS};

  af__xdg_init_opts(pstBus, acTok, acReq, &stB, NULL);
  g_variant_builder_add(&stB, "{sv}", "session_handle_token", g_variant_new_string(acTok));
  stC.pstParams = g_variant_new("(a{sv})", &stB);
  if ((DM_SUCCESS != af__xdg_call_req(&stC, &u32Code, &pstRes)) || (0u != u32Code) ||
      (NULL == pstRes) || (!g_variant_lookup(pstRes, "session_handle", "&s", &pcH)))
  {
    if (NULL != pstRes) { g_variant_unref(pstRes); }
    return AF_ERR_PERM_SC;
  }
  snprintf(acSess, 256u, "%s", pcH); g_variant_unref(pstRes);

  af__xdg_init_opts(pstBus, acTok, acReq, &stB, pcTok);
  g_variant_builder_add(&stB, "{sv}", "types", g_variant_new_uint32(7u));
  stC.pcMethod = "SelectDevices";
  stC.pstParams = g_variant_new("(oa{sv})", acSess, &stB);
  if (!af__xdg_call_ok(&stC)) { return AF_ERR_PERM_SC; }
  if (!af_lin_portal_needs_screencast(u32SrcTypes)) { return DM_SUCCESS; }

  af__xdg_init_opts(pstBus, acTok, acReq, &stB, pcTok);
  g_variant_builder_add(&stB, "{sv}", "types", g_variant_new_uint32(u32SrcTypes));
  g_variant_builder_add(&stB, "{sv}", "cursor_mode", g_variant_new_uint32(bNoCursor ? 4u : 2u));
  g_variant_builder_add(&stB, "{sv}", "multiple", g_variant_new_boolean(FALSE));
  stC.pcIface = AF_PORTAL_SC_IFACE;
  stC.pcMethod = "SelectSources";
  stC.pstParams = g_variant_new("(oa{sv})", acSess, &stB);
  return af__xdg_call_ok(&stC) ? DM_SUCCESS : AF_ERR_PERM_SC;
}

static void af__xdg_open_fds(dm_in GDBusConnection *pstBus, dm_in GCancellable *pstCancel,
                             dm_in const char *pcSess, dm_in bool_t bNeedSc,
                             dm_io af_lin_portal_info_st *pstNew)
{
  GVariantBuilder stB;

  if (bNeedSc)
  {
    g_variant_builder_init(&stB, G_VARIANT_TYPE("a{sv}"));
    pstNew->iPwFd = af__portal_call_fd(pstBus, AF_PORTAL_DEST, AF_PORTAL_PATH, AF_PORTAL_SC_IFACE,
                                       "OpenPipeWireRemote",
                                       g_variant_new("(oa{sv})", pcSess, &stB), pstCancel);
  }
  g_variant_builder_init(&stB, G_VARIANT_TYPE("a{sv}"));
  pstNew->iEisFd = af__portal_call_fd(pstBus, AF_PORTAL_DEST, AF_PORTAL_PATH, AF_PORTAL_RD_IFACE,
                                      "ConnectToEIS", g_variant_new("(oa{sv})", pcSess, &stB),
                                      pstCancel);
  pstNew->bFallbackDbus = (pstNew->iEisFd < 0) ? DM_TRUE : DM_FALSE;
}

static int af__portal_open_xdg(dm_in GDBusConnection *pstBus, dm_io GMainContext *pstCtx,
                               dm_in GCancellable *pstCancel, dm_in uint32 u32SrcTypes,
                               dm_in bool_t bNoCursor)
{
  char acTokPath[AF_PATH_MAX] = {0};
  char acSavedTok[AF_PORTAL_TOK_CAP] = {0};
  char acSess[256] = {0};
  char acTok[64];
  char acReq[256];
  GVariantBuilder stB;
  GVariant *pstRes = NULL;
  uint32 u32Code = 2u;
  af_lin_portal_info_st stNew;
  int iRc = DM_SUCCESS;
  bool_t bClipReq = DM_FALSE;
  bool_t bClipGranted = DM_FALSE;
  af__xdg_req_cfg_st stC = {pstBus, pstCtx, pstCancel, AF_PORTAL_RD_IFACE,
                            "Start", acReq, NULL, AF_PORTAL_START_MS};

  af__portal_reset_info(&stNew);
  if (af__portal_token_path(acTokPath, sizeof(acTokPath)))
  {
    (void)af_lin_portal_token_load(acTokPath, acSavedTok, sizeof(acSavedTok));
  }
  iRc = af__xdg_prepare(pstBus, pstCtx, pstCancel, u32SrcTypes, bNoCursor, acSavedTok, acSess);
  if (DM_SUCCESS != iRc)
  {
    dm_secure_zero(acSavedTok, sizeof(acSavedTok));
    af__xdg_close_session(pstBus, acSess);
    DM_LOG_WARN("XDG portal prepare failed src=%u rc=%d", (unsigned)u32SrcTypes, iRc);
    return iRc;
  }
  bClipReq = af_lin_clip_portal_request(pstBus, acSess);
  af__xdg_init_opts(pstBus, acTok, acReq, &stB, NULL);
  stC.pstParams = g_variant_new("(osa{sv})", acSess, "", &stB);
  iRc = af__xdg_call_req(&stC, &u32Code, &pstRes);
  if ((DM_SUCCESS != iRc) || (0u != u32Code))
  {
    if (('\0' != acSavedTok[0]) && ('\0' != acTokPath[0])) { af_lin_portal_token_clear(acTokPath); }
    dm_secure_zero(acSavedTok, sizeof(acSavedTok));
    if (NULL != pstRes) { g_variant_unref(pstRes); }
    af__xdg_close_session(pstBus, acSess);
    DM_LOG_WARN("XDG portal Start failed rc=%d resp=%u", iRc, (unsigned)u32Code);
    return AF_ERR_PERM_SC;
  }
  dm_secure_zero(acSavedTok, sizeof(acSavedTok));
  if (bClipReq)
  {
    gboolean bEn = TRUE;
    bClipGranted = ((!g_variant_lookup(pstRes, "clipboard_enabled", "b", &bEn)) || bEn)
                       ? DM_TRUE
                       : DM_FALSE;
  }
  if (!af__xdg_parse_start(pstRes, acTokPath, u32SrcTypes, &stNew))
  {
    g_variant_unref(pstRes);
    af__xdg_close_session(pstBus, acSess);
    DM_LOG_WARN("XDG portal Start parse failed src=%u", (unsigned)u32SrcTypes);
    return DM_FAILD;
  }
  g_variant_unref(pstRes);
  af__xdg_open_fds(pstBus, pstCancel, acSess, af_lin_portal_needs_screencast(u32SrcTypes), &stNew);
  stNew.bHasCursorMeta = bNoCursor;
  {
    const char *apcPaths[3] = {acSess, "", ""};
    af__portal_commit(pstBus, DM_FALSE, u32SrcTypes, apcPaths, &stNew);
  }
  if (bClipGranted) { (void)af_lin_clip_portal_attach(pstBus, acSess); }
  return DM_SUCCESS;
}

/* ============================ 公开生命周期与 D-Bus 兜底注入 ============================ */

int af_lin_portal_session_open(dm_in uint32 u32SrcTypes, dm_in bool_t bNoCursor,
                               dm_out af_lin_portal_info_st *pstInfo)
{
  GMainContext *pstCtx = NULL; GCancellable *pstCancel = NULL; GDBusConnection *pstBus = NULL;
  const char *pcForceXdg = getenv("AFAR_LIN_PORTAL_FORCE_XDG");
  af_lin_portal_info_st stBind;
  int iRc = DM_UNSUPPORTED;

  af__portal_reset_info(pstInfo); af__portal_reset_info(&stBind);
  if (af_lin_portal_is_screen_locked())
  {
    return AF_ERR_LOCKED;
  }
  af_lin_portal_wake_screensaver_if_unlocked();
  af_lin_portal_session_close();

  pstCtx = g_main_context_new(); g_main_context_push_thread_default(pstCtx);
  pstCancel = g_cancellable_new();
  (void)pthread_mutex_lock(&g_stPortal.stMtx);
  g_stPortal.pstCancel = (GCancellable *)g_object_ref(pstCancel);
  (void)pthread_mutex_unlock(&g_stPortal.stMtx);

  pstBus = af__portal_session_bus(pstCancel);
  if (NULL != pstBus)
  {
    if ((NULL == pcForceXdg) || ('1' != pcForceXdg[0])) { iRc = af__portal_try_mutter(pstBus, pstCtx, pstCancel, u32SrcTypes, bNoCursor); }
    if ((DM_SUCCESS != iRc) && (!g_cancellable_is_cancelled(pstCancel))) { iRc = af__portal_open_xdg(pstBus, pstCtx, pstCancel, u32SrcTypes, bNoCursor); }
    g_object_unref(pstBus);
  }
  (void)pthread_mutex_lock(&g_stPortal.stMtx);
  if (NULL != g_stPortal.pstCancel) { g_object_unref(g_stPortal.pstCancel); g_stPortal.pstCancel = NULL; }
  if (DM_SUCCESS == iRc) { stBind = g_stPortal.stInfo; if (NULL != pstInfo) { *pstInfo = stBind; } }
  (void)pthread_mutex_unlock(&g_stPortal.stMtx);
  if (DM_SUCCESS == iRc) { (void)af_lin_inject_bind_eis(stBind.iEisFd, stBind.u32PwNodeId, stBind.bFallbackDbus); }
  g_object_unref(pstCancel); g_main_context_pop_thread_default(pstCtx); g_main_context_unref(pstCtx);
  return iRc;
}

void af_lin_portal_session_cancel(void)
{
  (void)pthread_mutex_lock(&g_stPortal.stMtx);
  if (NULL != g_stPortal.pstCancel) { g_cancellable_cancel(g_stPortal.pstCancel); }
  if (NULL != g_stPortal.pstActiveLoop) { g_main_loop_quit(g_stPortal.pstActiveLoop); }
  (void)pthread_mutex_unlock(&g_stPortal.stMtx);
}

void af_lin_portal_session_close(void)
{
  GDBusConnection *pstBus = NULL; bool_t bMutter = DM_FALSE;
  char acRd[256] = {0}, acSc[256] = {0};
  int iPwFd = -1, iEisFd = -1;

  af_lin_portal_session_cancel();
  af_lin_clip_portal_detach();
  af_lin_inject_unbind_eis();
  (void)pthread_mutex_lock(&g_stPortal.stMtx);
  pstBus = g_stPortal.pstBus; bMutter = g_stPortal.bIsMutter;
  snprintf(acRd, sizeof(acRd), "%s", g_stPortal.acSessionPath);
  snprintf(acSc, sizeof(acSc), "%s", g_stPortal.acMutterScPath);
  iPwFd = g_stPortal.stInfo.iPwFd; iEisFd = g_stPortal.stInfo.iEisFd;
  g_stPortal.pstBus = NULL; g_stPortal.bActive = DM_FALSE; g_stPortal.bIsMutter = DM_FALSE;
  g_stPortal.acSessionPath[0] = '\0'; g_stPortal.acMutterScPath[0] = '\0'; g_stPortal.acMutterStreamPath[0] = '\0';
  af__portal_reset_info(&g_stPortal.stInfo);
  (void)pthread_mutex_unlock(&g_stPortal.stMtx);
  if (iPwFd >= 0) { (void)close(iPwFd); }
  if (iEisFd >= 0) { (void)close(iEisFd); }
  if (NULL == pstBus) { return; }
  if (bMutter) { af__mutter_stop_sessions(pstBus, acRd, acSc); }
  else { af__xdg_close_session(pstBus, acRd); }
  g_object_unref(pstBus);
}

bool_t af_lin_portal_get_info(dm_out af_lin_portal_info_st *pstInfo)
{
  bool_t bAct = DM_FALSE;
  af__portal_reset_info(pstInfo);
  (void)pthread_mutex_lock(&g_stPortal.stMtx);
  bAct = g_stPortal.bActive;
  if (bAct && (NULL != pstInfo)) { *pstInfo = g_stPortal.stInfo; }
  (void)pthread_mutex_unlock(&g_stPortal.stMtx);
  return bAct;
}

static bool_t af__portal_snap(dm_out GDBusConnection **ppBus, dm_out bool_t *pbM,
                              dm_out char acS[256], dm_out char acSt[256])
{
  bool_t bOk = DM_FALSE;
  *ppBus = NULL; *pbM = DM_FALSE; acS[0] = '\0'; acSt[0] = '\0';
  (void)pthread_mutex_lock(&g_stPortal.stMtx);
  if (g_stPortal.bActive && (NULL != g_stPortal.pstBus) && ('\0' != g_stPortal.acSessionPath[0]))
  {
    *ppBus = (GDBusConnection *)g_object_ref(g_stPortal.pstBus); *pbM = g_stPortal.bIsMutter;
    snprintf(acS, 256u, "%s", g_stPortal.acSessionPath);
    snprintf(acSt, 256u, "%s", g_stPortal.acMutterStreamPath);
    bOk = DM_TRUE;
  }
  (void)pthread_mutex_unlock(&g_stPortal.stMtx);
  return bOk;
}

static int af__portal_fire(dm_in GDBusConnection *pstBus, dm_in bool_t bM, dm_in const char *pcS,
                           dm_in const char *pcMethod, dm_in GVariant *pstArgs)
{
  g_dbus_connection_call(pstBus, bM ? AF_MUTTER_RD_DEST : AF_PORTAL_DEST, bM ? pcS : AF_PORTAL_PATH,
                         bM ? AF_MUTTER_RD_SESS : AF_PORTAL_RD_IFACE, pcMethod, pstArgs, NULL,
                         G_DBUS_CALL_FLAGS_NONE, AF_PORTAL_LOCK_MS, NULL, NULL, NULL);
  g_object_unref(pstBus);
  return DM_SUCCESS;
}

static int af__portal_notify_i32_state(dm_in const char *pcMethod, dm_in bool_t bUnsigned,
                                       dm_in int32 i32Val, dm_in uint32 u32State)
{
  GDBusConnection *pstBus = NULL; bool_t bM = DM_FALSE; char acS[256], acSt[256]; GVariantBuilder stB;
  if (!af__portal_snap(&pstBus, &bM, acS, acSt)) { return DM_UNSUPPORTED; }
  if (bM)
  {
    GVariant *pstV = bUnsigned ? g_variant_new("(ub)", (guint32)i32Val, (0u != u32State) ? TRUE : FALSE)
                               : g_variant_new("(ib)", (gint32)i32Val, (0u != u32State) ? TRUE : FALSE);
    return af__portal_fire(pstBus, DM_TRUE, acS, pcMethod, pstV);
  }
  g_variant_builder_init(&stB, G_VARIANT_TYPE("a{sv}"));
  return af__portal_fire(pstBus, DM_FALSE, acS, pcMethod,
                         g_variant_new("(oa{sv}iu)", acS, &stB, (gint32)i32Val, (guint32)u32State));
}

int af_lin_portal_notify_pointer_abs(dm_in uint32 u32NodeId, dm_in double dX, dm_in double dY)
{
  GDBusConnection *pstBus = NULL; bool_t bM = DM_FALSE; char acS[256], acSt[256]; GVariantBuilder stB;
  if (!af__portal_snap(&pstBus, &bM, acS, acSt)) { return DM_UNSUPPORTED; }
  if (bM) { return af__portal_fire(pstBus, DM_TRUE, acS, "NotifyPointerMotionAbsolute", g_variant_new("(sdd)", acSt, dX, dY)); }
  g_variant_builder_init(&stB, G_VARIANT_TYPE("a{sv}"));
  return af__portal_fire(pstBus, DM_FALSE, acS, "NotifyPointerMotionAbsolute", g_variant_new("(oa{sv}udd)", acS, &stB, (guint32)u32NodeId, dX, dY));
}

int af_lin_portal_notify_pointer_axis(dm_in double dDx, dm_in double dDy)
{
  GDBusConnection *pstBus = NULL; bool_t bM = DM_FALSE; char acS[256], acSt[256]; GVariantBuilder stB;
  if (!af__portal_snap(&pstBus, &bM, acS, acSt)) { return DM_UNSUPPORTED; }
  if (bM) { return af__portal_fire(pstBus, DM_TRUE, acS, "NotifyPointerAxis", g_variant_new("(ddu)", dDx, dDy, (guint32)0u)); }
  g_variant_builder_init(&stB, G_VARIANT_TYPE("a{sv}"));
  return af__portal_fire(pstBus, DM_FALSE, acS, "NotifyPointerAxis", g_variant_new("(oa{sv}dd)", acS, &stB, dDx, dDy));
}

int af_lin_portal_notify_pointer_btn(dm_in int32 i32Btn, dm_in uint32 u32State) { return af__portal_notify_i32_state("NotifyPointerButton", DM_FALSE, i32Btn, u32State); }
int af_lin_portal_notify_keycode(dm_in int32 i32Keycode, dm_in uint32 u32State) { return af__portal_notify_i32_state("NotifyKeyboardKeycode", DM_TRUE, i32Keycode, u32State); }
int af_lin_portal_notify_keysym(dm_in int32 i32Keysym, dm_in uint32 u32State) { return af__portal_notify_i32_state("NotifyKeyboardKeysym", DM_TRUE, i32Keysym, u32State); }
