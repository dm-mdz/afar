/**
 ******************************************************************************
 * @file    af_lin_clip.c
 * @author  Afar_C
 * @version 1.1.0
 * @brief   Linux 剪贴板 PNG 校验、原生 Portal/Mutter Clipboard 会话接入与 UI/wl-copy 回退实现。
 ******************************************************************************
 */

#define DM_LOG_MOD "lin_clip"

#include "af_lin_int.h"

#include <gio/gio.h>
#include <gio/gunixfdlist.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define AF_LIN_CLIP_WLCOPY_TMO_MS 2000u
#define AF_LIN_CLIP_PORTAL_TMO_MS 2000
#define AF_LIN_CLIP_WRITE_TMO_MS  2000u
#define AF_LIN_CLIP_MIME_PNG      "image/png"
#define AF_LIN_CLIP_PORTAL_DEST   "org.freedesktop.portal.Desktop"
#define AF_LIN_CLIP_PORTAL_PATH   "/org/freedesktop/portal/desktop"
#define AF_LIN_CLIP_PORTAL_IFACE  "org.freedesktop.portal.Clipboard"
#define AF_LIN_CLIP_MUTTER_DEST   "org.gnome.Mutter.RemoteDesktop"
#define AF_LIN_CLIP_MUTTER_IFACE  "org.gnome.Mutter.RemoteDesktop.Session"
#define AF_LIN_CLIP_MUTTER_PREFIX "/org/gnome/Mutter/"

typedef struct af__lin_clip_portal
{
  GDBusConnection *pstBus;
  GMainContext *pstCtx;
  GMainLoop *pstLoop;
  GCancellable *pstCancel;
  pthread_t tLoopThr;
  bool_t bLoopRunning;
  bool_t bAttached;
  bool_t bMutter;
  guint uSubId;
  char acSessionHandle[256];
  uint8 *pu8Png;
  uint32 u32PngLen;
  uint64 u64Gen;
  const af_lin_clip_portal_ops_st *pstTestOps;
} af__lin_clip_portal_st;

typedef struct af__lin_clip_xfer
{
  GDBusConnection *pstBus;
  GCancellable *pstCancel;
  const af_lin_clip_portal_ops_st *pstOps;
  char acSession[256];
  bool_t bMutter;
} af__lin_clip_xfer_st;

static pthread_mutex_t g_stClipMtx = PTHREAD_MUTEX_INITIALIZER;
static af_plat_clip_png_fn g_pfClipHook = NULL;
static af__lin_clip_portal_st g_stPortalClip;

static uint32 af__lin_clip_be32(dm_in const uint8 *pu8P)
{
  return (((uint32)pu8P[0]) << 24) | (((uint32)pu8P[1]) << 16) | (((uint32)pu8P[2]) << 8) |
         (uint32)pu8P[3];
}

static bool_t af__lin_clip_is_mutter_path(dm_in const char *pcPath)
{
  if (NULL == pcPath) { return DM_FALSE; }
  return (0 == strncmp(pcPath, AF_LIN_CLIP_MUTTER_PREFIX, sizeof(AF_LIN_CLIP_MUTTER_PREFIX) - 1u))
             ? DM_TRUE
             : DM_FALSE;
}

bool_t af_lin_png_hdr_valid(dm_in const uint8 *pu8Png, dm_in uint32 u32Len, dm_out uint32 *pu32W,
                            dm_out uint32 *pu32H)
{
  static const uint8 k_au8Sig[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
  uint32 u32IhdrLen = 0u;
  uint32 u32W = 0u;
  uint32 u32H = 0u;

  if (NULL != pu32W) { *pu32W = 0u; }
  if (NULL != pu32H) { *pu32H = 0u; }
  if ((NULL == pu8Png) || (u32Len < AF_LIN_CLIP_PNG_MIN) || (u32Len > AF_LIN_CLIP_PNG_MAX))
  {
    return DM_FALSE;
  }
  if (0 != memcmp(pu8Png, k_au8Sig, sizeof(k_au8Sig))) { return DM_FALSE; }
  u32IhdrLen = af__lin_clip_be32(pu8Png + 8);
  if ((13u != u32IhdrLen) || (0 != memcmp(pu8Png + 12, "IHDR", 4u))) { return DM_FALSE; }
  u32W = af__lin_clip_be32(pu8Png + 16);
  u32H = af__lin_clip_be32(pu8Png + 20);
  if ((0u == u32W) || (0u == u32H) || (u32W > AF_LIN_CLIP_DIM_MAX) ||
      (u32H > AF_LIN_CLIP_DIM_MAX) || (((uint64)u32W * (uint64)u32H) > AF_LIN_CLIP_PIX_MAX))
  {
    return DM_FALSE;
  }
  if (NULL != pu32W) { *pu32W = u32W; }
  if (NULL != pu32H) { *pu32H = u32H; }
  return DM_TRUE;
}

static void af__lin_clip_kill_child(dm_in pid_t tPid)
{
  int iStatus = 0;

  (void)kill(-tPid, SIGKILL);
  (void)kill(tPid, SIGKILL);
  while ((waitpid(tPid, &iStatus, 0) < 0) && (EINTR == errno))
  {
  }
}

static bool_t af__lin_clip_write_all(dm_in int iFd, dm_in const uint8 *pu8Buf, dm_in uint32 u32Len,
                                     dm_in uint64 u64Deadline, dm_out bool_t *pbTimedOut)
{
  uint32 u32Off = 0u;
  sigset_t stPipeSet;
  sigset_t stOldSet;
  bool_t bSawEpipe = DM_FALSE;

  *pbTimedOut = DM_FALSE;
  sigemptyset(&stPipeSet);
  sigaddset(&stPipeSet, SIGPIPE);
  (void)pthread_sigmask(SIG_BLOCK, &stPipeSet, &stOldSet);
  while (u32Off < u32Len)
  {
    uint64 u64Now = dm_hrtime();
    struct pollfd stPfd;
    int iRemMs = 0;
    int iPr = 0;
    ssize_t sN = 0;

    if (u64Now >= u64Deadline)
    {
      *pbTimedOut = DM_TRUE;
      break;
    }
    iRemMs = (int)((u64Deadline - u64Now + 999999ULL) / 1000000ULL);
    stPfd.fd = iFd;
    stPfd.events = POLLOUT;
    stPfd.revents = 0;
    iPr = poll(&stPfd, 1u, iRemMs);
    if (iPr < 0)
    {
      if (EINTR == errno) { continue; }
      break;
    }
    if (0 == iPr)
    {
      *pbTimedOut = DM_TRUE;
      break;
    }
    if (0 != (stPfd.revents & (POLLERR | POLLHUP | POLLNVAL))) { break; }
    sN = write(iFd, pu8Buf + u32Off, (size_t)(u32Len - u32Off));
    if (sN < 0)
    {
      if ((EINTR == errno) || (EAGAIN == errno) || (EWOULDBLOCK == errno)) { continue; }
      if (EPIPE == errno) { bSawEpipe = DM_TRUE; }
      break;
    }
    if (0 == sN) { break; }
    u32Off += (uint32)sN;
  }
  if (bSawEpipe && (!sigismember(&stOldSet, SIGPIPE)))
  {
    struct timespec stZero = {0, 0};
    (void)sigtimedwait(&stPipeSet, NULL, &stZero);
  }
  (void)pthread_sigmask(SIG_SETMASK, &stOldSet, NULL);
  return (u32Off == u32Len) ? DM_TRUE : DM_FALSE;
}

/* ============================ Portal / Mutter Clipboard 会话 ============================ */

static void af__lin_clip_snap_xfer_locked(dm_out af__lin_clip_xfer_st *pstX)
{
  memset(pstX, 0, sizeof(*pstX));
  pstX->pstOps = g_stPortalClip.pstTestOps;
  pstX->bMutter = g_stPortalClip.bMutter;
  snprintf(pstX->acSession, sizeof(pstX->acSession), "%s", g_stPortalClip.acSessionHandle);
  if (NULL != g_stPortalClip.pstBus) { pstX->pstBus = (GDBusConnection *)g_object_ref(g_stPortalClip.pstBus); }
  if (NULL != g_stPortalClip.pstCancel) { pstX->pstCancel = (GCancellable *)g_object_ref(g_stPortalClip.pstCancel); }
}

static void af__lin_clip_xfer_release(dm_io af__lin_clip_xfer_st *pstX)
{
  if (NULL == pstX) { return; }
  g_clear_object(&pstX->pstCancel);
  g_clear_object(&pstX->pstBus);
}

static GVariant *af__lin_clip_dbus_call(dm_in const af__lin_clip_xfer_st *pstX,
                                        dm_in const char *pcMethod, dm_in GVariant *pstArgs,
                                        dm_out GError **ppErr)
{
  const char *pcDest = pstX->bMutter ? AF_LIN_CLIP_MUTTER_DEST : AF_LIN_CLIP_PORTAL_DEST;
  const char *pcPath = pstX->bMutter ? pstX->acSession : AF_LIN_CLIP_PORTAL_PATH;
  const char *pcIface = pstX->bMutter ? AF_LIN_CLIP_MUTTER_IFACE : AF_LIN_CLIP_PORTAL_IFACE;

  return g_dbus_connection_call_sync(pstX->pstBus, pcDest, pcPath, pcIface, pcMethod, pstArgs, NULL,
                                     G_DBUS_CALL_FLAGS_NONE, AF_LIN_CLIP_PORTAL_TMO_MS,
                                     pstX->pstCancel, ppErr);
}

static int af__lin_clip_call_set_sel(dm_in const af__lin_clip_xfer_st *pstX)
{
  static const char *const k_apcMimes[2] = {AF_LIN_CLIP_MIME_PNG, NULL};
  GVariantBuilder stB;
  GVariant *pstArgs = NULL;
  GVariant *pstRes = NULL;
  GError *pstErr = NULL;

  if (NULL != pstX->pstOps)
  {
    return (NULL != pstX->pstOps->pfSetSelection)
               ? pstX->pstOps->pfSetSelection(pstX->acSession, pstX->bMutter)
               : DM_UNSUPPORTED;
  }
  if (NULL == pstX->pstBus) { return DM_UNSUPPORTED; }
  g_variant_builder_init(&stB, G_VARIANT_TYPE("a{sv}"));
  if (pstX->bMutter)
  {
    GVariant *pstArr = g_variant_new_strv(k_apcMimes, -1);
    g_variant_builder_add(&stB, "{sv}", "mime-types", g_variant_new_tuple(&pstArr, 1u));
    pstArgs = g_variant_new("(a{sv})", &stB);
  }
  else
  {
    g_variant_builder_add(&stB, "{sv}", "mime_types", g_variant_new_strv(k_apcMimes, -1));
    pstArgs = g_variant_new("(oa{sv})", pstX->acSession, &stB);
  }
  pstRes = af__lin_clip_dbus_call(pstX, "SetSelection", pstArgs, &pstErr);
  if (NULL != pstErr)
  {
    DM_LOG_WARN("portal clipboard SetSelection failed (%s): %s",
                pstX->bMutter ? "mutter" : "xdg", pstErr->message);
    g_error_free(pstErr);
    return DM_FAILD;
  }
  g_clear_pointer(&pstRes, g_variant_unref);
  return DM_SUCCESS;
}

static int af__lin_clip_open_write_fd(dm_in const af__lin_clip_xfer_st *pstX,
                                      dm_in uint32 u32Serial)
{
  const char *pcDest = pstX->bMutter ? AF_LIN_CLIP_MUTTER_DEST : AF_LIN_CLIP_PORTAL_DEST;
  const char *pcPath = pstX->bMutter ? pstX->acSession : AF_LIN_CLIP_PORTAL_PATH;
  const char *pcIface = pstX->bMutter ? AF_LIN_CLIP_MUTTER_IFACE : AF_LIN_CLIP_PORTAL_IFACE;
  GVariant *pstArgs = NULL;
  GUnixFDList *pstFds = NULL;
  GError *pstErr = NULL;
  GVariant *pstRes = NULL;
  gint32 i32Idx = -1;
  int iFd = -1;

  if (NULL != pstX->pstOps)
  {
    return (NULL != pstX->pstOps->pfOpenWriteFd)
               ? pstX->pstOps->pfOpenWriteFd(pstX->acSession, pstX->bMutter, u32Serial)
               : -1;
  }
  if (NULL == pstX->pstBus) { return -1; }
  pstArgs = pstX->bMutter ? g_variant_new("(u)", (guint32)u32Serial)
                          : g_variant_new("(ou)", pstX->acSession, (guint32)u32Serial);
  pstRes = g_dbus_connection_call_with_unix_fd_list_sync(
      pstX->pstBus, pcDest, pcPath, pcIface, "SelectionWrite", pstArgs, G_VARIANT_TYPE("(h)"),
      G_DBUS_CALL_FLAGS_NONE, AF_LIN_CLIP_PORTAL_TMO_MS, NULL, &pstFds, pstX->pstCancel, &pstErr);
  if (NULL != pstErr)
  {
    g_error_free(pstErr);
    return -1;
  }
  if ((NULL != pstRes) && (NULL != pstFds))
  {
    g_variant_get(pstRes, "(h)", &i32Idx);
    if ((i32Idx >= 0) && (i32Idx < g_unix_fd_list_get_length(pstFds))) { iFd = g_unix_fd_list_get(pstFds, i32Idx, NULL); }
  }
  g_clear_object(&pstFds);
  g_clear_pointer(&pstRes, g_variant_unref);
  return iFd;
}

static void af__lin_clip_send_write_done(dm_in const af__lin_clip_xfer_st *pstX,
                                         dm_in uint32 u32Serial, dm_in bool_t bOk)
{
  GVariant *pstArgs = NULL;
  GVariant *pstRes = NULL;
  GError *pstErr = NULL;

  if (NULL != pstX->pstOps)
  {
    if (NULL != pstX->pstOps->pfWriteDone) { pstX->pstOps->pfWriteDone(pstX->acSession, pstX->bMutter, u32Serial, bOk); }
    return;
  }
  if (NULL == pstX->pstBus) { return; }
  pstArgs = pstX->bMutter
                ? g_variant_new("(ub)", (guint32)u32Serial, bOk ? TRUE : FALSE)
                : g_variant_new("(oub)", pstX->acSession, (guint32)u32Serial, bOk ? TRUE : FALSE);
  pstRes = af__lin_clip_dbus_call(pstX, "SelectionWriteDone", pstArgs, &pstErr);
  g_clear_error(&pstErr);
  g_clear_pointer(&pstRes, g_variant_unref);
}

static bool_t af__lin_clip_snap_for_transfer(dm_in const char *pcSession,
                                             dm_out af__lin_clip_xfer_st *pstX,
                                             dm_out uint8 **ppPng, dm_out uint32 *pu32Len)
{
  bool_t bMatch = DM_FALSE;

  memset(pstX, 0, sizeof(*pstX));
  *ppPng = NULL;
  *pu32Len = 0u;
  (void)pthread_mutex_lock(&g_stClipMtx);
  if (g_stPortalClip.bAttached && (0 == strcmp(g_stPortalClip.acSessionHandle, pcSession)) &&
      (NULL != g_stPortalClip.pu8Png) && (g_stPortalClip.u32PngLen > 0u))
  {
    uint8 *pu8Copy = (uint8 *)dm_malloc_tag((size_t)g_stPortalClip.u32PngLen, DM_MEM_TAG_OS);
    if (NULL != pu8Copy)
    {
      memcpy(pu8Copy, g_stPortalClip.pu8Png, (size_t)g_stPortalClip.u32PngLen);
      *ppPng = pu8Copy;
      *pu32Len = g_stPortalClip.u32PngLen;
    }
    af__lin_clip_snap_xfer_locked(pstX);
    bMatch = DM_TRUE;
  }
  (void)pthread_mutex_unlock(&g_stClipMtx);
  return bMatch;
}

static bool_t af__lin_clip_handle_transfer(dm_in const char *pcSession, dm_in const char *pcMime,
                                           dm_in uint32 u32Serial)
{
  af__lin_clip_xfer_st stXfer;
  uint8 *pu8Copy = NULL;
  uint32 u32Len = 0u;
  int iFd = -1;
  bool_t bWriteOk = DM_FALSE;
  bool_t bTimedOut = DM_FALSE;

  if ((NULL == pcSession) || (NULL == pcMime) || (0 != strcmp(pcMime, AF_LIN_CLIP_MIME_PNG)))
  {
    return DM_FALSE;
  }
  if (!af__lin_clip_snap_for_transfer(pcSession, &stXfer, &pu8Copy, &u32Len)) { return DM_FALSE; }
  if (NULL != pu8Copy) { iFd = af__lin_clip_open_write_fd(&stXfer, u32Serial); }
  if (iFd >= 0)
  {
    int iFl = fcntl(iFd, F_GETFL, 0);
    uint64 u64Deadline = dm_hrtime() + ((uint64)AF_LIN_CLIP_WRITE_TMO_MS * 1000000ULL);
    if (iFl >= 0) { (void)fcntl(iFd, F_SETFL, iFl | O_NONBLOCK); }
    bWriteOk = af__lin_clip_write_all(iFd, pu8Copy, u32Len, u64Deadline, &bTimedOut);
    (void)close(iFd);
  }
  af__lin_clip_send_write_done(&stXfer, u32Serial, bWriteOk);
  if (bWriteOk)
  {
    DM_LOG_INFO("portal clipboard transfer ok (serial=%u, bytes=%u)", u32Serial, u32Len);
  }
  else
  {
    DM_LOG_WARN("portal clipboard transfer failed (serial=%u, fd=%d, timeout=%d)", u32Serial, iFd,
                bTimedOut ? 1 : 0);
  }
  if (NULL != pu8Copy) { dm_free_tag(pu8Copy); }
  af__lin_clip_xfer_release(&stXfer);
  return DM_TRUE;
}

static void af__lin_clip_on_transfer_sig(dm_in GDBusConnection *pstConn, dm_in const gchar *pcSend,
                                         dm_in const gchar *pcObj, dm_in const gchar *pcIface,
                                         dm_in const gchar *pcSig, dm_in GVariant *pstParams,
                                         dm_io gpointer pvUser)
{
  const gchar *pcSess = NULL;
  const gchar *pcMime = NULL;
  guint32 u32Serial = 0u;

  (void)pstConn;
  (void)pcSend;
  (void)pcIface;
  (void)pcSig;
  (void)pvUser;
  if (NULL == pstParams) { return; }
  if (g_variant_is_of_type(pstParams, G_VARIANT_TYPE("(osu)")))
  {
    g_variant_get(pstParams, "(&o&su)", &pcSess, &pcMime, &u32Serial);
  }
  else if (g_variant_is_of_type(pstParams, G_VARIANT_TYPE("(su)")))
  {
    pcSess = pcObj;
    g_variant_get(pstParams, "(&su)", &pcMime, &u32Serial);
  }
  else
  {
    return;
  }
  (void)af__lin_clip_handle_transfer(pcSess, pcMime, (uint32)u32Serial);
}

static gboolean af__lin_clip_quit_idle(dm_io gpointer pvData)
{
  GMainLoop *pstLoop = (GMainLoop *)pvData;

  if (NULL != pstLoop) { g_main_loop_quit(pstLoop); }
  return G_SOURCE_REMOVE;
}

static void *af__lin_clip_loop_thread(dm_io void *pvArg)
{
  GMainLoop *pstLoop = (GMainLoop *)pvArg;
  GMainContext *pstCtx = g_main_loop_get_context(pstLoop);

  g_main_context_push_thread_default(pstCtx);
  g_main_loop_run(pstLoop);
  g_main_context_pop_thread_default(pstCtx);
  g_main_loop_unref(pstLoop);
  return NULL;
}

bool_t af_lin_clip_portal_request(dm_io void *pvBus, dm_in const char *pcSessionHandle)
{
  af__lin_clip_xfer_st stXfer;
  GVariantBuilder stB;
  GVariant *pstArgs = NULL;
  GVariant *pstRes = NULL;
  GError *pstErr = NULL;

  if ((NULL == pvBus) || (NULL == pcSessionHandle) || ('\0' == pcSessionHandle[0]))
  {
    return DM_FALSE;
  }
  memset(&stXfer, 0, sizeof(stXfer));
  stXfer.pstBus = (GDBusConnection *)pvBus;
  stXfer.bMutter = af__lin_clip_is_mutter_path(pcSessionHandle);
  snprintf(stXfer.acSession, sizeof(stXfer.acSession), "%s", pcSessionHandle);
  g_variant_builder_init(&stB, G_VARIANT_TYPE("a{sv}"));
  pstArgs = stXfer.bMutter ? g_variant_new("(a{sv})", &stB)
                           : g_variant_new("(oa{sv})", pcSessionHandle, &stB);
  pstRes = af__lin_clip_dbus_call(
      &stXfer, stXfer.bMutter ? "EnableClipboard" : "RequestClipboard", pstArgs, &pstErr);
  if (NULL != pstErr)
  {
    DM_LOG_INFO("portal clipboard unavailable (%s): %s", stXfer.bMutter ? "mutter" : "xdg",
                pstErr->message);
    g_error_free(pstErr);
    return DM_FALSE;
  }
  g_clear_pointer(&pstRes, g_variant_unref);
  return DM_TRUE;
}

bool_t af_lin_clip_portal_attach(dm_io void *pvBus, dm_in const char *pcSessionHandle)
{
  GDBusConnection *pstBus = (GDBusConnection *)pvBus;
  bool_t bMutter = af__lin_clip_is_mutter_path(pcSessionHandle);
  GMainContext *pstCtx = NULL;
  GMainLoop *pstLoop = NULL;
  GCancellable *pstCancel = NULL;
  guint uSubId = 0u;
  pthread_t tThr;

  if ((NULL == pstBus) || (NULL == pcSessionHandle) || ('\0' == pcSessionHandle[0]))
  {
    return DM_FALSE;
  }
  af_lin_clip_portal_detach();
  pstCtx = g_main_context_new();
  pstLoop = g_main_loop_new(pstCtx, FALSE);
  pstCancel = g_cancellable_new();
  g_main_context_push_thread_default(pstCtx);
  uSubId = g_dbus_connection_signal_subscribe(
      pstBus, bMutter ? AF_LIN_CLIP_MUTTER_DEST : AF_LIN_CLIP_PORTAL_DEST,
      bMutter ? AF_LIN_CLIP_MUTTER_IFACE : AF_LIN_CLIP_PORTAL_IFACE, "SelectionTransfer",
      bMutter ? pcSessionHandle : AF_LIN_CLIP_PORTAL_PATH, NULL, G_DBUS_SIGNAL_FLAGS_NONE,
      af__lin_clip_on_transfer_sig, NULL, NULL);
  g_main_context_pop_thread_default(pstCtx);

  (void)pthread_mutex_lock(&g_stClipMtx);
  g_stPortalClip.pstBus = (GDBusConnection *)g_object_ref(pstBus);
  g_stPortalClip.pstCtx = pstCtx;
  g_stPortalClip.pstLoop = pstLoop;
  g_stPortalClip.pstCancel = pstCancel;
  g_stPortalClip.uSubId = uSubId;
  g_stPortalClip.bMutter = bMutter;
  g_stPortalClip.bAttached = DM_TRUE;
  g_stPortalClip.u64Gen++;
  snprintf(g_stPortalClip.acSessionHandle, sizeof(g_stPortalClip.acSessionHandle), "%s",
           pcSessionHandle);
  (void)g_main_loop_ref(pstLoop);
  if (0 == pthread_create(&tThr, NULL, af__lin_clip_loop_thread, pstLoop))
  {
    g_stPortalClip.tLoopThr = tThr;
    g_stPortalClip.bLoopRunning = DM_TRUE;
    (void)pthread_mutex_unlock(&g_stClipMtx);
    DM_LOG_INFO("portal clipboard attached (%s)", bMutter ? "mutter" : "xdg");
    return DM_TRUE;
  }
  g_main_loop_unref(pstLoop);
  (void)pthread_mutex_unlock(&g_stClipMtx);
  af_lin_clip_portal_detach();
  return DM_FALSE;
}

void af_lin_clip_portal_detach(void)
{
  af__lin_clip_portal_st stOld;
  uint64 u64NextGen = 0u;

  (void)pthread_mutex_lock(&g_stClipMtx);
  stOld = g_stPortalClip;
  u64NextGen = g_stPortalClip.u64Gen + 1u;
  memset(&g_stPortalClip, 0, sizeof(g_stPortalClip));
  g_stPortalClip.u64Gen = u64NextGen;
  (void)pthread_mutex_unlock(&g_stClipMtx);

  if (NULL != stOld.pstCancel) { g_cancellable_cancel(stOld.pstCancel); }
  if ((NULL != stOld.pstBus) && (0u != stOld.uSubId))
  {
    g_dbus_connection_signal_unsubscribe(stOld.pstBus, stOld.uSubId);
  }
  if (stOld.bLoopRunning && (NULL != stOld.pstCtx) && (NULL != stOld.pstLoop))
  {
    GSource *pstQuit = g_idle_source_new();
    g_source_set_callback(pstQuit, af__lin_clip_quit_idle, stOld.pstLoop, NULL);
    g_source_attach(pstQuit, stOld.pstCtx);
    g_source_unref(pstQuit);
    (void)pthread_join(stOld.tLoopThr, NULL);
  }
  g_clear_pointer(&stOld.pstLoop, g_main_loop_unref);
  g_clear_pointer(&stOld.pstCtx, g_main_context_unref);
  g_clear_object(&stOld.pstCancel);
  g_clear_object(&stOld.pstBus);
  if (NULL != stOld.pu8Png) { dm_free_tag(stOld.pu8Png); }
}

bool_t af_lin_clip_portal_is_attached(void)
{
  bool_t bAttached = DM_FALSE;

  (void)pthread_mutex_lock(&g_stClipMtx);
  bAttached = g_stPortalClip.bAttached;
  (void)pthread_mutex_unlock(&g_stClipMtx);
  return bAttached;
}

void af_lin_clip_portal_set_ops_for_test(dm_in const af_lin_clip_portal_ops_st *pstOps,
                                         dm_in const char *pcSessionHandle, dm_in bool_t bMutter)
{
  af_lin_clip_portal_detach();
  if ((NULL == pstOps) || (NULL == pcSessionHandle) || ('\0' == pcSessionHandle[0])) { return; }
  (void)pthread_mutex_lock(&g_stClipMtx);
  g_stPortalClip.pstTestOps = pstOps;
  g_stPortalClip.bAttached = DM_TRUE;
  g_stPortalClip.bMutter = bMutter;
  g_stPortalClip.u64Gen++;
  snprintf(g_stPortalClip.acSessionHandle, sizeof(g_stPortalClip.acSessionHandle), "%s",
           pcSessionHandle);
  (void)pthread_mutex_unlock(&g_stClipMtx);
}

bool_t af_lin_clip_portal_dispatch_for_test(dm_in const char *pcSession, dm_in const char *pcMime,
                                            dm_in uint32 u32Serial)
{
  return af__lin_clip_handle_transfer(pcSession, pcMime, u32Serial);
}

static int af__lin_clip_portal_set_png(dm_in const uint8 *pu8Png, dm_in uint32 u32Len,
                                       dm_in uint32 u32W, dm_in uint32 u32H)
{
  af__lin_clip_xfer_st stXfer;
  uint8 *pu8Copy = NULL;
  uint8 *pu8Old = NULL;
  int iRc = DM_UNSUPPORTED;

  (void)pthread_mutex_lock(&g_stClipMtx);
  if (!g_stPortalClip.bAttached)
  {
    (void)pthread_mutex_unlock(&g_stClipMtx);
    return DM_UNSUPPORTED;
  }
  pu8Copy = (uint8 *)dm_malloc_tag((size_t)u32Len, DM_MEM_TAG_OS);
  if (NULL == pu8Copy)
  {
    (void)pthread_mutex_unlock(&g_stClipMtx);
    return DM_ALLOC;
  }
  memcpy(pu8Copy, pu8Png, (size_t)u32Len);
  pu8Old = g_stPortalClip.pu8Png;
  g_stPortalClip.pu8Png = pu8Copy;
  g_stPortalClip.u32PngLen = u32Len;
  g_stPortalClip.u64Gen++;
  af__lin_clip_snap_xfer_locked(&stXfer);
  (void)pthread_mutex_unlock(&g_stClipMtx);

  if (NULL != pu8Old) { dm_free_tag(pu8Old); }
  iRc = af__lin_clip_call_set_sel(&stXfer);
  af__lin_clip_xfer_release(&stXfer);
  if (DM_SUCCESS == iRc)
  {
    DM_LOG_INFO("portal clipboard SetSelection ok (%ux%u, %u bytes)", u32W, u32H, u32Len);
  }
  return iRc;
}

/* ============================ wl-copy 回退与统一入口 ============================ */

static int af__lin_clip_wait_child(dm_in pid_t tPid, dm_in uint64 u64Deadline)
{
  int iStatus = 0;

  while (dm_hrtime() < u64Deadline)
  {
    pid_t tW = waitpid(tPid, &iStatus, WNOHANG);
    if (tW == tPid)
    {
      return (WIFEXITED(iStatus) && (0 == WEXITSTATUS(iStatus))) ? DM_SUCCESS : DM_IO;
    }
    if ((tW < 0) && (EINTR != errno)) { return DM_IO; }
    dm_sleep(10u);
  }
  af__lin_clip_kill_child(tPid);
  return DM_TIMEOUT;
}

static pid_t af__lin_clip_spawn_wl_copy(dm_in const char *pcBin, dm_out int *piWriteFd,
                                        dm_out const char **ppcReason)
{
  int aiIn[2] = {-1, -1};
  pid_t tPid = -1;
  int iFl = 0;

  *piWriteFd = -1;
  if (0 != pipe2(aiIn, O_CLOEXEC))
  {
    *ppcReason = "pipe2 failed";
    return -1;
  }
  tPid = fork();
  if (tPid < 0)
  {
    (void)close(aiIn[0]);
    (void)close(aiIn[1]);
    *ppcReason = "fork failed";
    return -1;
  }
  if (0 == tPid)
  {
    int iNull = open("/dev/null", O_WRONLY);
    (void)setsid();
    (void)dup2(aiIn[0], STDIN_FILENO);
    if (iNull >= 0)
    {
      (void)dup2(iNull, STDOUT_FILENO);
      (void)dup2(iNull, STDERR_FILENO);
      if (iNull > STDERR_FILENO) { (void)close(iNull); }
    }
    (void)execl(pcBin, "wl-copy", "--type", AF_LIN_CLIP_MIME_PNG, (char *)NULL);
    _exit(127);
  }
  (void)close(aiIn[0]);
  iFl = fcntl(aiIn[1], F_GETFL, 0);
  if (iFl >= 0) { (void)fcntl(aiIn[1], F_SETFL, iFl | O_NONBLOCK); }
  *piWriteFd = aiIn[1];
  return tPid;
}

static int af__lin_clip_wl_copy(dm_in const uint8 *pu8Png, dm_in uint32 u32Len,
                                dm_out const char **ppcReason)
{
  const char *pcWl = getenv("WAYLAND_DISPLAY");
  char acBin[AF_PATH_MAX];
  int iWriteFd = -1;
  pid_t tPid = -1;
  uint64 u64Deadline = 0ULL;
  bool_t bTimedOut = DM_FALSE;
  bool_t bWrote = DM_FALSE;
  int iRc = DM_SUCCESS;

  *ppcReason = "ok";
  if ((NULL == pcWl) || ('\0' == pcWl[0]))
  {
    *ppcReason = "WAYLAND_DISPLAY not set";
    return DM_UNSUPPORTED;
  }
  if (!af_lin_find_in_path("wl-copy", acBin, sizeof(acBin)))
  {
    *ppcReason = "wl-copy not found in PATH";
    return DM_UNSUPPORTED;
  }
  tPid = af__lin_clip_spawn_wl_copy(acBin, &iWriteFd, ppcReason);
  if (tPid < 0) { return DM_IO; }
  u64Deadline = dm_hrtime() + ((uint64)AF_LIN_CLIP_WLCOPY_TMO_MS * 1000000ULL);
  bWrote = af__lin_clip_write_all(iWriteFd, pu8Png, u32Len, u64Deadline, &bTimedOut);
  (void)close(iWriteFd);
  if (!bWrote)
  {
    if (bTimedOut)
    {
      af__lin_clip_kill_child(tPid);
      *ppcReason = "wl-copy write timed out (compositor may lack data-control)";
      return DM_TIMEOUT;
    }
    (void)af__lin_clip_wait_child(tPid, u64Deadline);
    *ppcReason = "wl-copy pipe write failed";
    return DM_IO;
  }
  iRc = af__lin_clip_wait_child(tPid, u64Deadline);
  if (DM_TIMEOUT == iRc)
  {
    *ppcReason = "wl-copy exit timed out (compositor may lack data-control)";
  }
  else if (DM_SUCCESS != iRc)
  {
    *ppcReason = "wl-copy exited non-zero";
  }
  return iRc;
}

void af_plat_set_clip_hook(dm_in af_plat_clip_png_fn pfFn)
{
  (void)pthread_mutex_lock(&g_stClipMtx);
  g_pfClipHook = pfFn;
  (void)pthread_mutex_unlock(&g_stClipMtx);
}

int af_plat_clipboard_set_png(dm_in const uint8 *pu8Png, dm_in uint32 u32Len)
{
  uint32 u32W = 0u;
  uint32 u32H = 0u;
  af_plat_clip_png_fn pfHook = NULL;
  const char *pcWlReason = "unknown";
  int iPortalRc = DM_UNSUPPORTED;
  int iWlRc = DM_UNSUPPORTED;

  if (!af_lin_png_hdr_valid(pu8Png, u32Len, &u32W, &u32H)) { return DM_INVALID; }
  iPortalRc = af__lin_clip_portal_set_png(pu8Png, u32Len, u32W, u32H);
  if (DM_SUCCESS == iPortalRc) { return DM_SUCCESS; }
  (void)pthread_mutex_lock(&g_stClipMtx);
  pfHook = g_pfClipHook;
  (void)pthread_mutex_unlock(&g_stClipMtx);
  if (NULL != pfHook)
  {
    int iRc = pfHook(pu8Png, u32Len);
    if (DM_UNSUPPORTED != iRc) { return iRc; }
  }
  if (af_lin_portal_is_screen_locked())
  {
    DM_LOG_WARN("clipboard PNG write blocked: host screen is locked");
    return DM_UNSUPPORTED;
  }
  iWlRc = af__lin_clip_wl_copy(pu8Png, u32Len, &pcWlReason);
  if (DM_SUCCESS != iWlRc)
  {
    DM_LOG_WARN("clipboard PNG fallback wl-copy failed: %s (rc=%d)", pcWlReason, iWlRc);
  }
  return iWlRc;
}
