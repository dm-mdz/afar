/**
 ******************************************************************************
 * @file    af_lin_vd.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux 独立虚拟显示器（Mutter RecordVirtual + PipeWire SPA 协商 / Portal VIRTUAL 回退）与共享流交接。
 ******************************************************************************
 */

#define DM_LOG_MOD "lin_vd"

#include "af_lin_int.h"

#include <dm/os.h>
#include <gio/gio.h>
#include <pipewire/pipewire.h>
#include <spa/buffer/meta.h>
#include <spa/param/video/format-utils.h>

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define AF_LIN_VD_MAX          4u
#define AF_LIN_VD_MIN_W        640u
#define AF_LIN_VD_MIN_H        480u
#define AF_LIN_VD_MAX_W        3840u
#define AF_LIN_VD_MAX_H        2160u
#define AF_LIN_VD_CALL_MS      5000
#define AF_LIN_VD_WAIT_POLLS   60u
#define AF_LIN_VD_WAIT_STEP_MS 50u

#define AF_VD_MUTTER_DEST      "org.gnome.Mutter.ScreenCast"
#define AF_VD_MUTTER_PATH      "/org/gnome/Mutter/ScreenCast"
#define AF_VD_MUTTER_SESS      "org.gnome.Mutter.ScreenCast.Session"
#define AF_VD_MUTTER_STREAM    "org.gnome.Mutter.ScreenCast.Stream"

typedef struct af__vd_node_wait
{
  GMainLoop *pstLoop;
  uint32 u32NodeId;
  bool_t bDone;
} af__vd_node_wait_st;

typedef struct af__lin_vd_slot
{
  bool_t bActive;
  bool_t bPortalFallback;
  uint64 u64Handle;
  uint32 u32DispId;
  uint32 u32W;
  uint32 u32H;
  uint32 u32PwNodeId;
  char acSessPath[256];
  char acStreamPath[256];
  GDBusConnection *pstBus;
  struct pw_thread_loop *pstPwLoop;
  struct pw_context *pstPwCtx;
  struct pw_core *pstPwCore;
  struct pw_stream *pstPwStream;
  struct spa_hook stStreamHook;
  bool_t bStreamHookAdded;
  struct spa_video_info_raw stVidFmt;
  bool_t bHasFmt;
  _Atomic bool_t bReady;
  _Atomic uint64 u64DropInvalid;
  pthread_mutex_t stSinkMtx;
  af_lin_cap_frame_cb pfSink;
  void *pvSinkUser;
} af__lin_vd_slot_st;

static pthread_mutex_t g_stVdMtx = PTHREAD_MUTEX_INITIALIZER;
static af__lin_vd_slot_st *g_apstVdSlots[AF_LIN_VD_MAX];
static uint64 g_u64NextVdHandle = 1u;

/* ============================ PipeWire 参数构造与回调 ============================ */

static const struct spa_pod *af__vd_build_fmt_pod(dm_out uint8 au8Buf[512], dm_in uint32 u32W,
                                                  dm_in uint32 u32H)
{
  struct spa_pod_builder stB = SPA_POD_BUILDER_INIT(au8Buf, 512u);
  struct spa_rectangle stDef = SPA_RECTANGLE(u32W, u32H);
  struct spa_rectangle stMin = SPA_RECTANGLE(AF_LIN_VD_MIN_W, AF_LIN_VD_MIN_H);
  struct spa_rectangle stMax = SPA_RECTANGLE(AF_LIN_VD_MAX_W, AF_LIN_VD_MAX_H);
  struct spa_fraction stFps = SPA_FRACTION(60u, 1u);
  struct spa_fraction stFpsMin = SPA_FRACTION(0u, 1u);
  struct spa_fraction stFpsMax = SPA_FRACTION(120u, 1u);

  return (const struct spa_pod *)spa_pod_builder_add_object(
      &stB, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat, SPA_FORMAT_mediaType,
      SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype,
      SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format,
      SPA_POD_CHOICE_ENUM_Id(5, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx,
                             SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_RGBA),
      SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&stDef, &stMin, &stMax),
      SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&stFps, &stFpsMin, &stFpsMax));
}

/* ============================ PipeWire 回调与帧交接 ============================ */

static void af__vd_on_param_changed(dm_io void *pvUser, dm_in uint32_t u32Id,
                                    dm_in const struct spa_pod *pstParam)
{
  af__lin_vd_slot_st *pstS = (af__lin_vd_slot_st *)pvUser;
  uint8 au8Buf[256];
  struct spa_pod_builder stB = SPA_POD_BUILDER_INIT(au8Buf, sizeof(au8Buf));
  const struct spa_pod *apstParams[2];

  if ((NULL == pstS) || (NULL == pstParam) || (SPA_PARAM_Format != u32Id)) { return; }
  if (spa_format_video_raw_parse(pstParam, &pstS->stVidFmt) < 0) { return; }
  pstS->bHasFmt = DM_TRUE;
  if ((pstS->stVidFmt.size.width > 0u) && (pstS->stVidFmt.size.height > 0u))
  {
    pstS->u32W = pstS->stVidFmt.size.width;
    pstS->u32H = pstS->stVidFmt.size.height;
  }
  apstParams[0] = (const struct spa_pod *)spa_pod_builder_add_object(
      &stB, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers, SPA_PARAM_BUFFERS_buffers,
      SPA_POD_CHOICE_RANGE_Int(3, 2, 4), SPA_PARAM_BUFFERS_dataType,
      SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr)));
  apstParams[1] = (const struct spa_pod *)spa_pod_builder_add_object(
      &stB, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type,
      SPA_POD_Id(SPA_META_Cursor), SPA_PARAM_META_size,
      SPA_POD_Int((int32_t)sizeof(struct spa_meta_cursor)));
  (void)pw_stream_update_params(pstS->pstPwStream, apstParams, 2u);
}

static void af__vd_on_process(dm_io void *pvUser)
{
  af__lin_vd_slot_st *pstS = (af__lin_vd_slot_st *)pvUser;
  struct pw_buffer *pstLatest = NULL;
  struct pw_buffer *pstNext = NULL;
  af_lin_cap_frame_st stFr;
  af_lin_pix_fmt_et eFmt = AF_LIN_PIX_BGRX;
  uint32 u32Fourcc = 0u;
  uint32 u32Stride = 0u;
  uint32 u32NextStride = 0u;
  struct spa_meta_cursor *pstCur = NULL;
  bool_t bPause = DM_FALSE;

  if ((NULL == pstS) || (NULL == pstS->pstPwStream)) { return; }
  while (NULL != (pstNext = pw_stream_dequeue_buffer(pstS->pstPwStream)))
  {
    if (pstS->bHasFmt &&
        af_lin_pw_spa_buf_valid(pstNext->buffer, &pstS->stVidFmt, DM_TRUE, &u32NextStride, NULL))
    {
      if (NULL != pstLatest) { (void)pw_stream_queue_buffer(pstS->pstPwStream, pstLatest); }
      pstLatest = pstNext;
      u32Stride = u32NextStride;
    }
    else
    {
      (void)pw_stream_queue_buffer(pstS->pstPwStream, pstNext);
      atomic_fetch_add_explicit(&pstS->u64DropInvalid, 1ULL, memory_order_relaxed);
    }
  }
  if (NULL == pstLatest) { return; }

  (void)pthread_mutex_lock(&pstS->stSinkMtx);
  if (NULL == pstS->pfSink)
  {
    bPause = atomic_load_explicit(&pstS->bReady, memory_order_relaxed);
  }
  else if (af_lin_pw_map_pix_fmt((uint32)pstS->stVidFmt.format, &eFmt, &u32Fourcc, NULL))
  {
    struct spa_buffer *pstBuf = pstLatest->buffer;
    struct spa_data *pstD = &pstBuf->datas[0];
    memset(&stFr, 0, sizeof(stFr));
    stFr.iDmaFd = -1;
    stFr.u32W = pstS->stVidFmt.size.width;
    stFr.u32H = pstS->stVidFmt.size.height;
    stFr.eFmt = eFmt;
    stFr.u32DrmFourcc = u32Fourcc;
    stFr.u64DrmModifier = pstS->stVidFmt.modifier;
    stFr.u64CaptureUs = dm_hrtime() / 1000ULL;
    stFr.u32Stride = u32Stride;
    if (SPA_DATA_DmaBuf == pstD->type)
    {
      stFr.bIsDmabuf = DM_TRUE;
      stFr.iDmaFd = (int)pstD->fd;
      stFr.u32DmaOffset = pstD->chunk->offset;
    }
    else
    {
      stFr.pu8Data = ((const uint8 *)pstD->data) + pstD->chunk->offset;
    }
    pstCur = (struct spa_meta_cursor *)spa_buffer_find_meta_data(pstBuf, SPA_META_Cursor,
                                                                 sizeof(*pstCur));
    if ((NULL != pstCur) && spa_meta_cursor_is_valid(pstCur))
    {
      stFr.bCursorVisible = DM_TRUE;
      stFr.i32CursorX = pstCur->position.x;
      stFr.i32CursorY = pstCur->position.y;
    }
    pstS->pfSink(&stFr, pstS->pvSinkUser);
  }
  (void)pthread_mutex_unlock(&pstS->stSinkMtx);
  (void)pw_stream_queue_buffer(pstS->pstPwStream, pstLatest);
  if (bPause) { (void)pw_stream_set_active(pstS->pstPwStream, false); }
}

static const struct pw_stream_events k_stVdStreamEvents = {
    PW_VERSION_STREAM_EVENTS,
    .param_changed = af__vd_on_param_changed,
    .process = af__vd_on_process,
};

static void af__vd_set_pw_active(dm_io af__lin_vd_slot_st *pstS, dm_in bool_t bActive)
{
  if ((NULL == pstS) || (NULL == pstS->pstPwLoop) || (NULL == pstS->pstPwStream)) { return; }
  pw_thread_loop_lock(pstS->pstPwLoop);
  (void)pw_stream_set_active(pstS->pstPwStream, bActive ? true : false);
  pw_thread_loop_unlock(pstS->pstPwLoop);
}

static void af__vd_stop_mutter_sess(dm_io af__lin_vd_slot_st *pstS)
{
  GError *pstErr = NULL;
  GVariant *pstRes = NULL;

  if ((NULL == pstS) || (NULL == pstS->pstBus) || ('\0' == pstS->acSessPath[0])) { return; }
  pstRes = g_dbus_connection_call_sync(pstS->pstBus, AF_VD_MUTTER_DEST, pstS->acSessPath,
                                       AF_VD_MUTTER_SESS, "Stop", NULL, NULL,
                                       G_DBUS_CALL_FLAGS_NONE, 1500, NULL, &pstErr);
  if (NULL != pstErr)
  {
    DM_LOG_WARN("Mutter ScreenCast Stop failed: %s", pstErr->message);
    g_error_free(pstErr);
  }
  if (NULL != pstRes) { g_variant_unref(pstRes); }
  pstS->acSessPath[0] = '\0';
  pstS->acStreamPath[0] = '\0';
}

static bool_t af__vd_start_pw(dm_io af__lin_vd_slot_st *pstS, dm_in int iPwFd,
                              dm_in uint32 u32NodeId, dm_in uint32 u32W, dm_in uint32 u32H)
{
  uint8 au8Pod[512];
  const struct spa_pod *pstParam = NULL;
  struct pw_properties *pstProps = NULL;
  int iDup = -1;

  af_lin_pw_init_once();
  pstS->pstPwLoop = pw_thread_loop_new("afar_vd", NULL);
  if (NULL == pstS->pstPwLoop) { return DM_FALSE; }
  pstS->pstPwCtx = pw_context_new(pw_thread_loop_get_loop(pstS->pstPwLoop), NULL, 0u);
  if (NULL == pstS->pstPwCtx) { return DM_FALSE; }
  if (iPwFd >= 0)
  {
    iDup = fcntl(iPwFd, F_DUPFD_CLOEXEC, 0);
    pstS->pstPwCore = (iDup >= 0) ? pw_context_connect_fd(pstS->pstPwCtx, iDup, NULL, 0u) : NULL;
  }
  else
  {
    pstS->pstPwCore = pw_context_connect(pstS->pstPwCtx, NULL, 0u);
  }
  if (NULL == pstS->pstPwCore)
  {
    if (iDup >= 0) { (void)close(iDup); }
    return DM_FALSE;
  }

  pstProps = pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture",
                               PW_KEY_MEDIA_ROLE, "Screen", PW_KEY_APP_ID, AF_LIN_APP_ID, NULL);
  pstS->pstPwStream = pw_stream_new(pstS->pstPwCore, "afar-virtual-display", pstProps);
  if (NULL == pstS->pstPwStream) { return DM_FALSE; }

  pw_stream_add_listener(pstS->pstPwStream, &pstS->stStreamHook, &k_stVdStreamEvents, pstS);
  pstS->bStreamHookAdded = DM_TRUE;
  pstParam = af__vd_build_fmt_pod(au8Pod, u32W, u32H);
  if (pw_stream_connect(pstS->pstPwStream, PW_DIRECTION_INPUT, u32NodeId,
                        (enum pw_stream_flags)(PW_STREAM_FLAG_AUTOCONNECT |
                                               PW_STREAM_FLAG_MAP_BUFFERS),
                        &pstParam, 1u) < 0)
  {
    return DM_FALSE;
  }
  if (0 != pw_thread_loop_start(pstS->pstPwLoop)) { return DM_FALSE; }
  pstS->u32PwNodeId = u32NodeId;
  return DM_TRUE;
}

static void af__vd_teardown_slot(dm_io af__lin_vd_slot_st *pstS)
{
  if (NULL == pstS) { return; }
  if (NULL != pstS->pstPwLoop) { pw_thread_loop_stop(pstS->pstPwLoop); }
  if (NULL != pstS->pstPwStream)
  {
    if (pstS->bStreamHookAdded)
    {
      spa_hook_remove(&pstS->stStreamHook);
      pstS->bStreamHookAdded = DM_FALSE;
    }
    pw_stream_destroy(pstS->pstPwStream);
    pstS->pstPwStream = NULL;
  }
  if (NULL != pstS->pstPwCore) { (void)pw_core_disconnect(pstS->pstPwCore); pstS->pstPwCore = NULL; }
  if (NULL != pstS->pstPwCtx) { pw_context_destroy(pstS->pstPwCtx); pstS->pstPwCtx = NULL; }
  if (NULL != pstS->pstPwLoop) { pw_thread_loop_destroy(pstS->pstPwLoop); pstS->pstPwLoop = NULL; }
  if (pstS->bPortalFallback) { af_lin_portal_session_close(); }
  else { af__vd_stop_mutter_sess(pstS); }
  if (NULL != pstS->pstBus) { g_object_unref(pstS->pstBus); pstS->pstBus = NULL; }
  (void)pthread_mutex_destroy(&pstS->stSinkMtx);
  dm_free_tag(pstS);
}

/* ============================ Mutter RecordVirtual D-Bus 建流 ============================ */

static void af__vd_on_pw_added(dm_in GDBusConnection *pstConn, dm_in const gchar *pcSender,
                               dm_in const gchar *pcObj, dm_in const gchar *pcIface,
                               dm_in const gchar *pcSig, dm_in GVariant *pstParams,
                               dm_io gpointer pvUser)
{
  af__vd_node_wait_st *pstW = (af__vd_node_wait_st *)pvUser;
  guint32 u32Node = 0u;

  (void)pstConn; (void)pcSender; (void)pcObj; (void)pcIface; (void)pcSig;
  if ((NULL == pstW) || (NULL == pstParams)) { return; }
  g_variant_get(pstParams, "(u)", &u32Node);
  pstW->u32NodeId = (uint32)u32Node;
  pstW->bDone = DM_TRUE;
  if (NULL != pstW->pstLoop) { g_main_loop_quit(pstW->pstLoop); }
}

static gboolean af__vd_on_timeout(dm_io gpointer pvUser)
{
  af__vd_node_wait_st *pstW = (af__vd_node_wait_st *)pvUser;
  if ((NULL != pstW) && (NULL != pstW->pstLoop)) { g_main_loop_quit(pstW->pstLoop); }
  return G_SOURCE_REMOVE;
}

static bool_t af__vd_mutter_create_stream(dm_io af__lin_vd_slot_st *pstS)
{
  GError *pstErr = NULL;
  GVariant *pstRes = NULL;
  GVariantBuilder stB;
  const gchar *pcPath = NULL;

  pstS->pstBus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &pstErr);
  if (NULL != pstErr) { g_error_free(pstErr); }
  if (NULL == pstS->pstBus) { return DM_FALSE; }

  g_variant_builder_init(&stB, G_VARIANT_TYPE("a{sv}"));
  pstRes = g_dbus_connection_call_sync(pstS->pstBus, AF_VD_MUTTER_DEST, AF_VD_MUTTER_PATH,
                                       AF_VD_MUTTER_DEST, "CreateSession",
                                       g_variant_new("(a{sv})", &stB), G_VARIANT_TYPE("(o)"),
                                       G_DBUS_CALL_FLAGS_NONE, AF_LIN_VD_CALL_MS, NULL, &pstErr);
  if (NULL != pstErr) { g_error_free(pstErr); return DM_FALSE; }
  g_variant_get(pstRes, "(&o)", &pcPath);
  snprintf(pstS->acSessPath, sizeof(pstS->acSessPath), "%s", (NULL != pcPath) ? pcPath : "");
  g_variant_unref(pstRes);

  g_variant_builder_init(&stB, G_VARIANT_TYPE("a{sv}"));
  g_variant_builder_add(&stB, "{sv}", "cursor-mode", g_variant_new_uint32(1u));
  g_variant_builder_add(&stB, "{sv}", "is-platform", g_variant_new_boolean(FALSE));
  pstRes = g_dbus_connection_call_sync(pstS->pstBus, AF_VD_MUTTER_DEST, pstS->acSessPath,
                                       AF_VD_MUTTER_SESS, "RecordVirtual",
                                       g_variant_new("(a{sv})", &stB), G_VARIANT_TYPE("(o)"),
                                       G_DBUS_CALL_FLAGS_NONE, AF_LIN_VD_CALL_MS, NULL, &pstErr);
  if (NULL != pstErr) { g_error_free(pstErr); return DM_FALSE; }
  g_variant_get(pstRes, "(&o)", &pcPath);
  snprintf(pstS->acStreamPath, sizeof(pstS->acStreamPath), "%s", (NULL != pcPath) ? pcPath : "");
  g_variant_unref(pstRes);
  return ('\0' != pstS->acStreamPath[0]) ? DM_TRUE : DM_FALSE;
}

static bool_t af__vd_open_mutter_stream(dm_io af__lin_vd_slot_st *pstS, dm_out uint32 *pu32NodeId)
{
  GMainContext *pstCtx = g_main_context_new();
  af__vd_node_wait_st stWait = {0};
  GError *pstErr = NULL;
  GVariant *pstRes = NULL;
  guint uSubId = 0u;
  GSource *pstTmr = NULL;

  *pu32NodeId = 0u;
  g_main_context_push_thread_default(pstCtx);
  if (!af__vd_mutter_create_stream(pstS))
  {
    af__vd_stop_mutter_sess(pstS);
    g_main_context_pop_thread_default(pstCtx);
    g_main_context_unref(pstCtx);
    return DM_FALSE;
  }
  stWait.pstLoop = g_main_loop_new(pstCtx, FALSE);
  uSubId = g_dbus_connection_signal_subscribe(
      pstS->pstBus, AF_VD_MUTTER_DEST, AF_VD_MUTTER_STREAM, "PipeWireStreamAdded",
      pstS->acStreamPath, NULL, G_DBUS_SIGNAL_FLAGS_NONE, af__vd_on_pw_added, &stWait, NULL);
  pstTmr = g_timeout_source_new(AF_LIN_VD_CALL_MS);
  g_source_set_callback(pstTmr, af__vd_on_timeout, &stWait, NULL);
  g_source_attach(pstTmr, pstCtx);
  g_source_unref(pstTmr);

  pstRes = g_dbus_connection_call_sync(pstS->pstBus, AF_VD_MUTTER_DEST, pstS->acSessPath,
                                       AF_VD_MUTTER_SESS, "Start", NULL, NULL,
                                       G_DBUS_CALL_FLAGS_NONE, AF_LIN_VD_CALL_MS, NULL, &pstErr);
  if (NULL == pstErr)
  {
    if (NULL != pstRes) { g_variant_unref(pstRes); }
    if (!stWait.bDone) { g_main_loop_run(stWait.pstLoop); }
  }
  else { g_error_free(pstErr); }
  g_dbus_connection_signal_unsubscribe(pstS->pstBus, uSubId);
  g_main_loop_unref(stWait.pstLoop);
  g_main_context_pop_thread_default(pstCtx);
  g_main_context_unref(pstCtx);
  *pu32NodeId = stWait.u32NodeId;
  if ((!stWait.bDone) || (0u == stWait.u32NodeId))
  {
    af__vd_stop_mutter_sess(pstS);
    return DM_FALSE;
  }
  return DM_TRUE;
}

static bool_t af__vd_id_in_list(dm_in uint32 u32Id, dm_in const uint32 *pau32Ids,
                                dm_in uint32 u32Cnt)
{
  uint32 j = 0u;

  for (j = 0u; j < u32Cnt; j++)
  {
    if (pau32Ids[j] == u32Id) { return DM_TRUE; }
  }
  return DM_FALSE;
}

static uint32 af__vd_wait_new_disp(dm_in const uint32 *pau32Before, dm_in uint32 u32BeforeCnt)
{
  af_disp_info_st astCur[AF_DISP_MAX];
  char acConn[64];
  uint32 u32Poll = 0u;
  uint32 i = 0u;

  for (u32Poll = 0u; u32Poll < AF_LIN_VD_WAIT_POLLS; u32Poll++)
  {
    uint32 u32Cnt = 0u;
    af_lin_disp_force_refresh();
    u32Cnt = af_plat_disp_online(astCur, AF_DISP_MAX);
    for (i = 0u; i < u32Cnt; i++)
    {
      if (astCur[i].bInactive || (!astCur[i].bHasCur) || (0u == astCur[i].stCur.u32Pw) ||
          (0u == astCur[i].stCur.u32Ph) ||
          (!af_lin_disp_connector_for_id(astCur[i].u32Id, acConn, sizeof(acConn))) ||
          (!af_lin_disp_is_virtual_connector(acConn)))
      {
        continue;
      }
      if (!af__vd_id_in_list(astCur[i].u32Id, pau32Before, u32BeforeCnt))
      {
        return astCur[i].u32Id;
      }
    }
    dm_sleep(AF_LIN_VD_WAIT_STEP_MS);
  }
  return 0u;
}

static bool_t af__vd_wait_mode(dm_in uint32 u32DispId, dm_in uint32 u32Pw, dm_in uint32 u32Ph)
{
  af_disp_info_st astCur[AF_DISP_MAX];
  uint32 u32Poll = 0u;
  uint32 i = 0u;

  for (u32Poll = 0u; u32Poll < 20u; u32Poll++)
  {
    uint32 u32Cnt = 0u;
    af_lin_disp_force_refresh();
    u32Cnt = af_plat_disp_online(astCur, AF_DISP_MAX);
    for (i = 0u; i < u32Cnt; i++)
    {
      if ((astCur[i].u32Id == u32DispId) && (!astCur[i].bInactive) && astCur[i].bHasCur &&
          (astCur[i].stCur.u32Pw == u32Pw) && (astCur[i].stCur.u32Ph == u32Ph))
      {
        return DM_TRUE;
      }
    }
    dm_sleep(AF_LIN_VD_WAIT_STEP_MS);
  }
  return DM_FALSE;
}

static void af__vd_apply_hidpi_mode(dm_in uint32 u32DispId, dm_in const af_disp_mode_st *pstWant)
{
  af_rect_f_st stBounds;
  double dWantScale = 1.0;
  double dActualScale = 1.0;
  int iSetRc = DM_SUCCESS;

  if ((0u == u32DispId) || (NULL == pstWant) || (0u == pstWant->u32Pw) || (0u == pstWant->u32W))
  {
    return;
  }
  dWantScale = (double)pstWant->u32Pw / (double)pstWant->u32W;
  iSetRc = af_plat_disp_set_mode(u32DispId, pstWant, DM_FALSE);
  memset(&stBounds, 0, sizeof(stBounds));
  if (af_plat_disp_bounds(u32DispId, &stBounds) && (stBounds.dW > 0.0))
  {
    dActualScale = (double)pstWant->u32Pw / stBounds.dW;
  }
  DM_LOG_INFO("Linux VD HiDPI dispId=%u phys=%ux%u want=%ux%u(%.2fx) actual=%.0fx%.0f(%.2fx) rc=%d",
              (unsigned)u32DispId, (unsigned)pstWant->u32Pw, (unsigned)pstWant->u32Ph,
              (unsigned)pstWant->u32W, (unsigned)pstWant->u32H, dWantScale, stBounds.dW,
              stBounds.dH, dActualScale, iSetRc);
}

static int af__vd_register_slot(dm_io af__lin_vd_slot_st *pstS, dm_out uint32 *pu32DispId,
                                dm_out uint64 *pu64Handle)
{
  uint32 i = 0u;

  (void)pthread_mutex_lock(&g_stVdMtx);
  for (i = 0u; i < AF_LIN_VD_MAX; i++)
  {
    if (NULL == g_apstVdSlots[i])
    {
      pstS->bActive = DM_TRUE;
      pstS->u64Handle = g_u64NextVdHandle++;
      atomic_store_explicit(&pstS->bReady, DM_TRUE, memory_order_release);
      g_apstVdSlots[i] = pstS;
      *pu32DispId = pstS->u32DispId;
      *pu64Handle = pstS->u64Handle;
      (void)pthread_mutex_unlock(&g_stVdMtx);
      af__vd_set_pw_active(pstS, DM_FALSE);
      return DM_SUCCESS;
    }
  }
  (void)pthread_mutex_unlock(&g_stVdMtx);
  return DM_BUSY;
}

static af__lin_vd_slot_st *af__vd_find_slot_locked(dm_in uint32 u32DispId, dm_in uint64 u64Handle)
{
  uint32 i = 0u;

  for (i = 0u; i < AF_LIN_VD_MAX; i++)
  {
    af__lin_vd_slot_st *pstS = g_apstVdSlots[i];
    if ((NULL != pstS) && pstS->bActive &&
        (((0u != u32DispId) && (pstS->u32DispId == u32DispId)) ||
         ((0u != u64Handle) && (pstS->u64Handle == u64Handle))))
    {
      return pstS;
    }
  }
  return NULL;
}

static int af__vd_open_source(dm_io af__lin_vd_slot_st *pstS, dm_out uint32 *pu32NodeId,
                              dm_out int *piPwFd)
{
  af_lin_portal_info_st stPInfo;
  int iPRc = DM_SUCCESS;

  *pu32NodeId = 0u;
  *piPwFd = -1;
  if (af__vd_open_mutter_stream(pstS, pu32NodeId)) { return DM_SUCCESS; }
  iPRc = af_lin_portal_session_open(AF_LIN_PORTAL_SRC_VIRTUAL, DM_FALSE, &stPInfo);
  if ((DM_SUCCESS != iPRc) || (0u == stPInfo.u32PwNodeId))
  {
    return (DM_SUCCESS != iPRc) ? iPRc : DM_UNSUPPORTED;
  }
  pstS->bPortalFallback = DM_TRUE;
  *pu32NodeId = stPInfo.u32PwNodeId;
  *piPwFd = stPInfo.iPwFd;
  return DM_SUCCESS;
}

/* ============================ 公开虚拟屏与共享流交接契约 ============================ */

bool_t af_plat_has_virtual_display(void) { return DM_TRUE; }

int af_plat_vd_create(dm_in uint32 u32Serial, dm_in uint32 u32MaxPw, dm_in uint32 u32MaxPh,
                      dm_in const af_vd_mode_req_st *pastModes, dm_in uint32 u32Count,
                      dm_out uint32 *pu32DispId, dm_out uint64 *pu64Handle)
{
  af__lin_vd_slot_st *pstS = NULL;
  af_disp_info_st astPre[AF_DISP_MAX];
  af_disp_mode_st stWant;
  uint32 au32PreIds[AF_DISP_MAX];
  uint32 u32PreCnt = 0u;
  uint32 u32NodeId = 0u;
  int iPwFd = -1;
  int iRc = DM_SUCCESS;
  uint32 i = 0u;

  (void)u32Serial;
  (void)u32MaxPh;
  if ((NULL == pastModes) || (0u == u32Count) || (NULL == pu32DispId) || (NULL == pu64Handle))
  {
    return DM_INVALID;
  }
  *pu32DispId = 0u;
  *pu64Handle = 0u;
  if (af_lin_portal_is_screen_locked()) { return AF_ERR_LOCKED; }
  af_lin_portal_wake_screensaver_if_unlocked();
  if (!af_lin_vd_pick_target_mode(u32MaxPw, pastModes, u32Count, &stWant)) { return DM_INVALID; }

  u32PreCnt = af_plat_disp_online(astPre, AF_DISP_MAX);
  for (i = 0u; i < u32PreCnt; i++) { au32PreIds[i] = astPre[i].u32Id; }

  pstS = (af__lin_vd_slot_st *)dm_calloc_tag(1u, sizeof(*pstS), AF_TAG_STREAM);
  if (NULL == pstS) { return DM_ALLOC; }
  (void)pthread_mutex_init(&pstS->stSinkMtx, NULL);
  pstS->u32W = stWant.u32Pw;
  pstS->u32H = stWant.u32Ph;

  iRc = af__vd_open_source(pstS, &u32NodeId, &iPwFd);
  if (DM_SUCCESS != iRc) { af__vd_teardown_slot(pstS); return iRc; }
  if (!af__vd_start_pw(pstS, iPwFd, u32NodeId, stWant.u32Pw, stWant.u32Ph))
  {
    af__vd_teardown_slot(pstS);
    return DM_FAILD;
  }
  pstS->u32DispId = af__vd_wait_new_disp(au32PreIds, u32PreCnt);
  if (0u == pstS->u32DispId) { af__vd_teardown_slot(pstS); return DM_FAILD; }
  iRc = af__vd_register_slot(pstS, pu32DispId, pu64Handle);
  if (DM_SUCCESS != iRc) { af__vd_teardown_slot(pstS); return iRc; }
  af__vd_apply_hidpi_mode(pstS->u32DispId, &stWant);
  DM_LOG_INFO("created Linux VD dispId=%u node=%u phys=%ux%u target_logical=%ux%u",
              (unsigned)*pu32DispId, (unsigned)u32NodeId, (unsigned)stWant.u32Pw,
              (unsigned)stWant.u32Ph, (unsigned)stWant.u32W, (unsigned)stWant.u32H);
  return DM_SUCCESS;
}

static int af__vd_update_slot_pw(dm_io af__lin_vd_slot_st *pstS, dm_in uint32 u32W,
                                 dm_in uint32 u32H)
{
  uint8 au8Pod[512];
  const struct spa_pod *pstParam = NULL;
  int iRc = DM_FAILD;

  if ((NULL == pstS->pstPwLoop) || (NULL == pstS->pstPwStream)) { return DM_FAILD; }
  pw_thread_loop_lock(pstS->pstPwLoop);
  pstParam = af__vd_build_fmt_pod(au8Pod, u32W, u32H);
  iRc = (0 == pw_stream_update_params(pstS->pstPwStream, &pstParam, 1u)) ? DM_SUCCESS : DM_FAILD;
  pw_thread_loop_unlock(pstS->pstPwLoop);
  if (DM_SUCCESS == iRc)
  {
    pstS->u32W = u32W;
    pstS->u32H = u32H;
  }
  return iRc;
}

int af_lin_vd_resize_for_disp(dm_in uint32 u32DispId, dm_in uint32 u32Pw, dm_in uint32 u32Ph)
{
  uint32 u32W = u32Pw & (~1u);
  uint32 u32H = u32Ph & (~1u);
  af__lin_vd_slot_st *pstS = NULL;
  int iRc = DM_NOT_FOUND;

  if ((0u == u32DispId) || (u32W < AF_LIN_VD_MIN_W) || (u32W > AF_LIN_VD_MAX_W) ||
      (u32H < AF_LIN_VD_MIN_H) || (u32H > AF_LIN_VD_MAX_H))
  {
    return DM_INVALID;
  }
  (void)pthread_mutex_lock(&g_stVdMtx);
  pstS = af__vd_find_slot_locked(u32DispId, 0u);
  if (NULL != pstS) { iRc = af__vd_update_slot_pw(pstS, u32W, u32H); }
  (void)pthread_mutex_unlock(&g_stVdMtx);
  if (DM_SUCCESS != iRc) { return iRc; }
  return af__vd_wait_mode(u32DispId, u32W, u32H) ? DM_SUCCESS : DM_TIMEOUT;
}

int af_plat_vd_apply(dm_in uint64 u64Handle, dm_in const af_vd_mode_req_st *pastModes,
                     dm_in uint32 u32Count)
{
  af_disp_mode_st stWant;
  af__lin_vd_slot_st *pstS = NULL;
  uint32 u32DispId = 0u;
  int iRc = DM_NOT_FOUND;

  if ((0u == u64Handle) || (NULL == pastModes) || (0u == u32Count) ||
      (!af_lin_vd_pick_target_mode(0u, pastModes, u32Count, &stWant)))
  {
    return DM_INVALID;
  }
  (void)pthread_mutex_lock(&g_stVdMtx);
  pstS = af__vd_find_slot_locked(0u, u64Handle);
  if (NULL != pstS)
  {
    u32DispId = pstS->u32DispId;
    iRc = af__vd_update_slot_pw(pstS, stWant.u32Pw, stWant.u32Ph);
  }
  (void)pthread_mutex_unlock(&g_stVdMtx);
  if ((DM_SUCCESS == iRc) && (0u != u32DispId))
  {
    (void)af__vd_wait_mode(u32DispId, stWant.u32Pw, stWant.u32Ph);
    af__vd_apply_hidpi_mode(u32DispId, &stWant);
    af_lin_disp_force_refresh();
  }
  return iRc;
}

void af_plat_vd_destroy(dm_in uint64 u64Handle)
{
  af__lin_vd_slot_st *pstDrop = NULL;
  uint32 i = 0u;

  if (0u == u64Handle) { return; }
  (void)pthread_mutex_lock(&g_stVdMtx);
  for (i = 0u; i < AF_LIN_VD_MAX; i++)
  {
    if ((NULL != g_apstVdSlots[i]) && (g_apstVdSlots[i]->u64Handle == u64Handle))
    {
      pstDrop = g_apstVdSlots[i];
      g_apstVdSlots[i] = NULL;
      break;
    }
  }
  (void)pthread_mutex_unlock(&g_stVdMtx);
  if (NULL != pstDrop) { af__vd_teardown_slot(pstDrop); af_lin_disp_force_refresh(); }
}

void af_plat_vd_destroy_all(void)
{
  af__lin_vd_slot_st *apstDrop[AF_LIN_VD_MAX];
  uint32 u32Cnt = 0u;
  uint32 i = 0u;

  (void)pthread_mutex_lock(&g_stVdMtx);
  for (i = 0u; i < AF_LIN_VD_MAX; i++)
  {
    if (NULL != g_apstVdSlots[i]) { apstDrop[u32Cnt++] = g_apstVdSlots[i]; g_apstVdSlots[i] = NULL; }
  }
  (void)pthread_mutex_unlock(&g_stVdMtx);
  for (i = 0u; i < u32Cnt; i++) { af__vd_teardown_slot(apstDrop[i]); }
  if (u32Cnt > 0u) { af_lin_disp_force_refresh(); }
}

bool_t af_lin_vd_is_virtual_id(dm_in uint32 u32DispId)
{
  return af_lin_vd_get_size(u32DispId, NULL, NULL);
}

static int af__vd_set_sink(dm_in uint32 u32DispId, dm_in af_lin_cap_frame_cb pfOnFrame,
                           dm_io void *pvUser)
{
  int iRc = DM_UNSUPPORTED;
  uint32 i = 0u;

  if (0u == u32DispId) { return DM_UNSUPPORTED; }
  (void)pthread_mutex_lock(&g_stVdMtx);
  for (i = 0u; i < AF_LIN_VD_MAX; i++)
  {
    af__lin_vd_slot_st *pstS = g_apstVdSlots[i];
    if ((NULL != pstS) && (pstS->u32DispId == u32DispId) && ((NULL == pfOnFrame) || pstS->bActive))
    {
      (void)pthread_mutex_lock(&pstS->stSinkMtx);
      pstS->pfSink = pfOnFrame;
      pstS->pvSinkUser = pvUser;
      (void)pthread_mutex_unlock(&pstS->stSinkMtx);
      af__vd_set_pw_active(pstS, (NULL != pfOnFrame) ? DM_TRUE : DM_FALSE);
      iRc = DM_SUCCESS;
      break;
    }
  }
  (void)pthread_mutex_unlock(&g_stVdMtx);
  return iRc;
}

int af_lin_vd_attach_sink(dm_in uint32 u32DispId, dm_in af_lin_cap_frame_cb pfOnFrame,
                          dm_io void *pvUser)
{
  return (NULL != pfOnFrame) ? af__vd_set_sink(u32DispId, pfOnFrame, pvUser) : DM_UNSUPPORTED;
}

void af_lin_vd_detach_sink(dm_in uint32 u32DispId)
{
  (void)af__vd_set_sink(u32DispId, NULL, NULL);
}

bool_t af_lin_vd_get_size(dm_in uint32 u32DispId, dm_out uint32 *pu32W, dm_out uint32 *pu32H)
{
  af__lin_vd_slot_st *pstS = NULL;
  bool_t bFound = DM_FALSE;

  if (NULL != pu32W) { *pu32W = 0u; }
  if (NULL != pu32H) { *pu32H = 0u; }
  if (0u == u32DispId) { return DM_FALSE; }
  (void)pthread_mutex_lock(&g_stVdMtx);
  pstS = af__vd_find_slot_locked(u32DispId, 0u);
  if (NULL != pstS)
  {
    if (NULL != pu32W) { *pu32W = pstS->u32W; }
    if (NULL != pu32H) { *pu32H = pstS->u32H; }
    bFound = DM_TRUE;
  }
  (void)pthread_mutex_unlock(&g_stVdMtx);
  return bFound;
}
