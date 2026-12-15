/**
 ******************************************************************************
 * @file    af_lin_disp.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux org.gnome.Mutter.DisplayConfig 多屏枚举、HiDPI 切模、布局提交与热插拔监听。
 ******************************************************************************
 */

#define DM_LOG_MOD "lin_disp"

#include "af_lin_int.h"

#include <dm/json.h>
#include <dm/link.h>
#include <gio/gio.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define AF_LIN_DC_DEST      "org.gnome.Mutter.DisplayConfig"
#define AF_LIN_DC_PATH      "/org/gnome/Mutter/DisplayConfig"
#define AF_LIN_DC_IFACE     "org.gnome.Mutter.DisplayConfig"
#define AF_LIN_DC_CALL_MS   3000
#define AF_LIN_DC_CACHE_NS  10000000000ULL

static pthread_mutex_t g_stDispMtx = PTHREAD_MUTEX_INITIALIZER;
static af_lin_disp_ent_st g_astDisps[AF_DISP_MAX];
static uint32 g_u32DispCnt = 0u;
static uint32 g_u32DispSerial = 0u;
static uint32 g_u32DispLayoutMode = 1u;
static bool_t g_bDispValid = DM_FALSE;
static bool_t g_bDispDirty = DM_TRUE;
static uint64 g_u64DispRefreshNs = 0ULL;
static _Atomic uint64 g_u64DispWarnNs = 0ULL;
static af_lin_disp_fetch_fn g_pfDispFetchHook = NULL;

static _Atomic uint g_uiWatchLink = 0u;
static _Atomic bool_t g_bWatchActive = DM_FALSE;
static pthread_mutex_t g_stWatchMtx = PTHREAD_MUTEX_INITIALIZER;
static GDBusConnection *g_pstWatchBus = NULL;
static guint g_uWatchSubId = 0u;

static GDBusConnection *af__lin_disp_bus(void)
{
  GError *pstErr = NULL;
  GDBusConnection *pstBus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &pstErr);

  if (NULL != pstErr)
  {
    g_error_free(pstErr);
    return NULL;
  }
  return pstBus;
}

/* ============================ D-Bus 刷新、查询与缓存 ============================ */

static int af__lin_disp_fetch_dbus(dm_out af_lin_disp_ent_st astNew[AF_DISP_MAX],
                                   dm_out uint32 *pu32Cnt, dm_out uint32 *pu32Ser,
                                   dm_out uint32 *pu32LMode)
{
  GError *pstErr = NULL;
  GDBusConnection *pstBus = af__lin_disp_bus();
  GVariant *pstRes = NULL;

  *pu32Cnt = 0u;
  *pu32Ser = 0u;
  *pu32LMode = 1u;
  if (NULL == pstBus) { return DM_UNSUPPORTED; }
  pstRes = g_dbus_connection_call_sync(pstBus, AF_LIN_DC_DEST, AF_LIN_DC_PATH, AF_LIN_DC_IFACE,
                                       "GetCurrentState", NULL, NULL, G_DBUS_CALL_FLAGS_NONE,
                                       AF_LIN_DC_CALL_MS, NULL, &pstErr);
  g_object_unref(pstBus);
  if (NULL != pstErr)
  {
    if (af_diag_warn_allow(&g_u64DispWarnNs, AF_DIAG_SLOW_WARN_WIN_NS))
    {
      DM_LOG_WARN("DisplayConfig GetCurrentState failed: %s", pstErr->message);
    }
    g_error_free(pstErr);
    return DM_TIMEOUT;
  }
  if (NULL == pstRes) { return DM_FAILD; }
  *pu32Cnt = af_lin_disp_parse_state_var(pstRes, astNew, pu32Ser, pu32LMode);
  g_variant_unref(pstRes);
  return DM_SUCCESS;
}

static uint32 af__lin_disp_refresh(void)
{
  af_lin_disp_ent_st astNew[AF_DISP_MAX];
  af_lin_disp_fetch_fn pfFetch = NULL;
  uint32 u32Cnt = 0u;
  uint32 u32Ser = 0u;
  uint32 u32LMode = 1u;
  int iRc = DM_FAILD;

  (void)pthread_mutex_lock(&g_stDispMtx);
  pfFetch = g_pfDispFetchHook;
  (void)pthread_mutex_unlock(&g_stDispMtx);
  iRc = (NULL != pfFetch) ? pfFetch(astNew, &u32Cnt, &u32Ser, &u32LMode)
                          : af__lin_disp_fetch_dbus(astNew, &u32Cnt, &u32Ser, &u32LMode);

  (void)pthread_mutex_lock(&g_stDispMtx);
  if (DM_SUCCESS != iRc)
  {
    uint32 u32Keep = g_bDispValid ? g_u32DispCnt : 0u;
    g_bDispDirty = DM_TRUE;
    (void)pthread_mutex_unlock(&g_stDispMtx);
    return u32Keep;
  }
  if (u32Cnt > AF_DISP_MAX) { u32Cnt = AF_DISP_MAX; }
  g_u32DispCnt = u32Cnt;
  g_u32DispSerial = u32Ser;
  g_u32DispLayoutMode = u32LMode;
  if (u32Cnt > 0u) { memcpy(g_astDisps, astNew, sizeof(af_lin_disp_ent_st) * u32Cnt); }
  g_bDispValid = DM_TRUE;
  g_bDispDirty = DM_FALSE;
  g_u64DispRefreshNs = dm_hrtime();
  (void)pthread_mutex_unlock(&g_stDispMtx);
  return u32Cnt;
}

void af_lin_disp_set_ops_for_test(dm_in af_lin_disp_fetch_fn pfFetch, dm_in bool_t bWatchActive)
{
  (void)pthread_mutex_lock(&g_stDispMtx);
  g_pfDispFetchHook = pfFetch;
  g_u32DispCnt = 0u;
  g_u32DispSerial = 0u;
  g_u32DispLayoutMode = 1u;
  g_bDispValid = DM_FALSE;
  g_bDispDirty = DM_TRUE;
  g_u64DispRefreshNs = 0ULL;
  (void)pthread_mutex_unlock(&g_stDispMtx);
  atomic_store_explicit(&g_bWatchActive, bWatchActive ? DM_TRUE : DM_FALSE, memory_order_relaxed);
}

/* ============================ 查询、缓存与模式/布局提交 ============================ */

void af_lin_disp_force_refresh(void)
{
  (void)af__lin_disp_refresh();
}

static bool_t af__lin_disp_find_cached(dm_in uint32 u32DispId, dm_out af_lin_disp_ent_st *pstOut)
{
  bool_t bFound = DM_FALSE;
  uint32 i = 0u;

  (void)pthread_mutex_lock(&g_stDispMtx);
  if ((0u == u32DispId) && (g_u32DispCnt > 0u))
  {
    *pstOut = g_astDisps[0];
    bFound = DM_TRUE;
  }
  for (i = 0u; (!bFound) && (i < g_u32DispCnt); i++)
  {
    if (g_astDisps[i].stInfo.u32Id == u32DispId)
    {
      *pstOut = g_astDisps[i];
      bFound = DM_TRUE;
    }
  }
  (void)pthread_mutex_unlock(&g_stDispMtx);
  return bFound;
}

static bool_t af__lin_disp_find(dm_in uint32 u32DispId, dm_out af_lin_disp_ent_st *pstOut)
{
  if (af__lin_disp_find_cached(u32DispId, pstOut))
  {
    return DM_TRUE;
  }
  return (0u != af__lin_disp_refresh()) ? af__lin_disp_find_cached(u32DispId, pstOut) : DM_FALSE;
}

bool_t af_lin_disp_connector_for_id(dm_in uint32 u32DispId, dm_out char *pcOut, dm_in size_t uCap)
{
  af_lin_disp_ent_st stE;

  if ((NULL == pcOut) || (0u == uCap))
  {
    return DM_FALSE;
  }
  pcOut[0] = '\0';
  if (!af__lin_disp_find_cached(u32DispId, &stE))
  {
    return DM_FALSE;
  }
  snprintf(pcOut, uCap, "%s", stE.acConnector);
  return ('\0' != pcOut[0]) ? DM_TRUE : DM_FALSE;
}

bool_t af_lin_disp_first_active_conn(dm_out char *pcOut, dm_in size_t uCap)
{
  af_disp_info_st astDisp[AF_DISP_MAX];
  uint32 u32Cnt = 0u;
  uint32 i = 0u;

  if ((NULL == pcOut) || (0u == uCap)) { return DM_FALSE; }
  pcOut[0] = '\0';
  u32Cnt = af_plat_disp_online(astDisp, AF_DISP_MAX);
  for (i = 0u; i < u32Cnt; i++)
  {
    if ((!astDisp[i].bInactive) && af_lin_disp_connector_for_id(astDisp[i].u32Id, pcOut, uCap) &&
        ('\0' != pcOut[0]))
    {
      return DM_TRUE;
    }
  }
  return DM_FALSE;
}

uint32 af_plat_disp_online(dm_out af_disp_info_st *pastOut, dm_in uint32 u32Cap)
{
  bool_t bNeedRefresh = DM_TRUE;
  uint64 u64Now = 0ULL;
  uint32 u32Ret = 0u;
  uint32 i = 0u;

  if ((NULL == pastOut) || (0u == u32Cap))
  {
    return 0u;
  }
  if (atomic_load_explicit(&g_bWatchActive, memory_order_relaxed))
  {
    u64Now = dm_hrtime();
    (void)pthread_mutex_lock(&g_stDispMtx);
    if (g_bDispValid && (!g_bDispDirty) && (0ULL != g_u64DispRefreshNs) &&
        (u64Now >= g_u64DispRefreshNs) && ((u64Now - g_u64DispRefreshNs) < AF_LIN_DC_CACHE_NS))
    {
      bNeedRefresh = DM_FALSE;
    }
    (void)pthread_mutex_unlock(&g_stDispMtx);
  }
  if (bNeedRefresh)
  {
    (void)af__lin_disp_refresh();
  }
  (void)pthread_mutex_lock(&g_stDispMtx);
  u32Ret = g_bDispValid ? g_u32DispCnt : 0u;
  if (u32Ret > u32Cap)
  {
    u32Ret = u32Cap;
  }
  for (i = 0u; i < u32Ret; i++)
  {
    pastOut[i] = g_astDisps[i].stInfo;
  }
  (void)pthread_mutex_unlock(&g_stDispMtx);
  return u32Ret;
}

uint32 af_plat_disp_modes(dm_in uint32 u32DispId, dm_out af_disp_mode_st *pastOut, dm_in uint32 u32Cap)
{
  af_lin_disp_ent_st stE;
  af_lin_phys_mode_st astPhys[AF_DISP_MODES_MAX];
  uint32 i = 0u;

  if ((NULL == pastOut) || (0u == u32Cap) || (!af__lin_disp_find(u32DispId, &stE)))
  {
    return 0u;
  }
  for (i = 0u; (i < stE.u32ModeCnt) && (i < AF_DISP_MODES_MAX); i++)
  {
    memset(&astPhys[i], 0, sizeof(astPhys[i]));
    astPhys[i].stMode = stE.astModes[i].stMode;
    astPhys[i].u32ScaleCnt = stE.astModes[i].u32ScaleCnt;
    memcpy(astPhys[i].adScales, stE.astModes[i].adScales, sizeof(astPhys[i].adScales));
    astPhys[i].bCurrent = (0 == strcmp(stE.astModes[i].acId, stE.acCurModeId)) ? DM_TRUE : DM_FALSE;
  }
  return af_lin_disp_expand_modes(astPhys, stE.u32ModeCnt, stE.dScale, pastOut, u32Cap);
}

bool_t af_plat_disp_bounds(dm_in uint32 u32DispId, dm_out af_rect_f_st *pstOut)
{
  af_lin_disp_ent_st stE;

  if (NULL == pstOut)
  {
    return DM_FALSE;
  }
  memset(pstOut, 0, sizeof(*pstOut));
  if (!af__lin_disp_find(u32DispId, &stE))
  {
    return DM_FALSE;
  }
  pstOut->dX = (double)stE.stInfo.i32X;
  pstOut->dY = (double)stE.stInfo.i32Y;
  pstOut->dW = (double)stE.stInfo.u32BoundW;
  pstOut->dH = (double)stE.stInfo.u32BoundH;
  return ((pstOut->dW > 0.0) && (pstOut->dH > 0.0)) ? DM_TRUE : DM_FALSE;
}

uint16 af_plat_disp_max_fps(dm_in uint32 u32DispId)
{
  af_lin_disp_ent_st stE;
  uint32 u32Hz100 = 0u;
  uint32 i = 0u;

  if (!af__lin_disp_find(u32DispId, &stE))
  {
    return 60u;
  }
  u32Hz100 = stE.stInfo.bHasCur ? stE.stInfo.stCur.u32Hz100 : 0u;
  for (i = 0u; i < stE.u32ModeCnt; i++)
  {
    if (stE.astModes[i].stMode.u32Hz100 > u32Hz100)
    {
      u32Hz100 = stE.astModes[i].stMode.u32Hz100;
    }
  }
  return (u32Hz100 >= 11000u) ? 120u : 60u;
}

static void af__lin_plan_origin(dm_in const af_lin_lm_plan_st *pastLms, dm_in uint32 u32LmCnt,
                                dm_out int32 *pi32MinX, dm_out int32 *pi32MinY,
                                dm_out bool_t *pbHasPrim)
{
  uint32 i = 0u;

  *pi32MinX = pastLms[0].i32X;
  *pi32MinY = pastLms[0].i32Y;
  *pbHasPrim = DM_FALSE;
  for (i = 0u; i < u32LmCnt; i++)
  {
    if (pastLms[i].i32X < *pi32MinX)
    {
      *pi32MinX = pastLms[i].i32X;
    }
    if (pastLms[i].i32Y < *pi32MinY)
    {
      *pi32MinY = pastLms[i].i32Y;
    }
    if (pastLms[i].bPrimary)
    {
      *pbHasPrim = DM_TRUE;
    }
  }
}

static int af__lin_submit_plan(dm_in uint32 u32Ser, dm_in const af_lin_disp_ent_st *pastDisps,
                               dm_in const af_lin_lm_plan_st *pastLms, dm_in uint32 u32LmCnt)
{
  GDBusConnection *pstBus = NULL;
  GVariantBuilder stLmsB;
  GVariantBuilder stPropsB;
  GVariant *pstRes = NULL;
  GError *pstErr = NULL;
  int32 i32MinX = 0;
  int32 i32MinY = 0;
  bool_t bHasPrim = DM_FALSE;
  uint32 i = 0u;
  uint32 j = 0u;

  if (0u == u32LmCnt)
  {
    return DM_INVALID;
  }
  af__lin_plan_origin(pastLms, u32LmCnt, &i32MinX, &i32MinY, &bHasPrim);
  g_variant_builder_init(&stLmsB, G_VARIANT_TYPE("a(iiduba(ssa{sv}))"));
  for (i = 0u; i < u32LmCnt; i++)
  {
    GVariantBuilder stMonsB;
    gboolean bPrim = (pastLms[i].bPrimary || ((!bHasPrim) && (0u == i))) ? TRUE : FALSE;
    g_variant_builder_init(&stMonsB, G_VARIANT_TYPE("a(ssa{sv})"));
    for (j = 0u; j < pastLms[i].u32MonCnt; j++)
    {
      const af_lin_disp_ent_st *pstE = &pastDisps[pastLms[i].au32Idx[j]];
      const char *pcM = ('\0' != pstE->acCurModeId[0])
                            ? pstE->acCurModeId
                            : ((pstE->u32ModeCnt > 0u) ? pstE->astModes[0].acId : "");
      GVariantBuilder stMpB;
      g_variant_builder_init(&stMpB, G_VARIANT_TYPE("a{sv}"));
      g_variant_builder_add(&stMonsB, "(ssa{sv})", pstE->acConnector, pcM, &stMpB);
    }
    g_variant_builder_add(&stLmsB, "(iiduba(ssa{sv}))", (gint32)(pastLms[i].i32X - i32MinX),
                          (gint32)(pastLms[i].i32Y - i32MinY), pastLms[i].dScale,
                          (guint32)pastLms[i].u32Transform, bPrim, &stMonsB);
  }
  g_variant_builder_init(&stPropsB, G_VARIANT_TYPE("a{sv}"));
  pstBus = af__lin_disp_bus();
  if (NULL == pstBus)
  {
    g_variant_builder_clear(&stLmsB);
    g_variant_builder_clear(&stPropsB);
    return DM_UNSUPPORTED;
  }
  pstRes = g_dbus_connection_call_sync(pstBus, AF_LIN_DC_DEST, AF_LIN_DC_PATH, AF_LIN_DC_IFACE,
                                       "ApplyMonitorsConfig",
                                       g_variant_new("(uua(iiduba(ssa{sv}))a{sv})", (guint32)u32Ser,
                                                     (guint32)1u, &stLmsB, &stPropsB),
                                       NULL, G_DBUS_CALL_FLAGS_NONE, AF_LIN_DC_CALL_MS, NULL,
                                       &pstErr);
  g_object_unref(pstBus);
  if (NULL != pstErr)
  {
    DM_LOG_WARN("ApplyMonitorsConfig failed: %s", pstErr->message);
    g_error_free(pstErr);
    return DM_FAILD;
  }
  if (NULL != pstRes)
  {
    g_variant_unref(pstRes);
  }
  (void)af__lin_disp_refresh();
  return DM_SUCCESS;
}

static uint32 af__lin_snap_cur(dm_out af_lin_disp_ent_st astCur[AF_DISP_MAX],
                               dm_out uint32 *pu32Ser, dm_out uint32 *pu32LMode)
{
  uint32 u32Cnt = 0u;

  if (0u == af__lin_disp_refresh()) { return 0u; }
  (void)pthread_mutex_lock(&g_stDispMtx);
  u32Cnt = g_u32DispCnt;
  *pu32Ser = g_u32DispSerial;
  if (NULL != pu32LMode) { *pu32LMode = g_u32DispLayoutMode; }
  if (u32Cnt > 0u) { memcpy(astCur, g_astDisps, sizeof(af_lin_disp_ent_st) * u32Cnt); }
  (void)pthread_mutex_unlock(&g_stDispMtx);
  return u32Cnt;
}

static uint32 af__lin_find_disp_idx(dm_in const af_lin_disp_ent_st *pastCur, dm_in uint32 u32Cnt,
                                    dm_in uint32 u32DispId)
{
  uint32 i = 0u;

  for (i = 0u; i < u32Cnt; i++)
  {
    if (pastCur[i].stInfo.u32Id == u32DispId) { return i; }
  }
  return u32Cnt;
}

static uint32 af__lin_find_mode_idx(dm_in const af_lin_disp_ent_st *pstDisp, dm_in uint32 u32Pw,
                                    dm_in uint32 u32Ph)
{
  uint32 m = 0u;

  for (m = 0u; m < pstDisp->u32ModeCnt; m++)
  {
    if ((pstDisp->astModes[m].stMode.u32Pw == u32Pw) &&
        (pstDisp->astModes[m].stMode.u32Ph == u32Ph))
    {
      return m;
    }
  }
  return pstDisp->u32ModeCnt;
}

int af_plat_disp_set_mode(dm_in uint32 u32DispId, dm_in const af_disp_mode_st *pstWant,
                          dm_in bool_t bAllowCgsFallback)
{
  af_lin_disp_ent_st astCur[AF_DISP_MAX];
  af_lin_lm_plan_st astLms[AF_DISP_MAX];
  uint32 u32Ser = 0u;
  uint32 u32LMode = 1u;
  uint32 u32Cnt = 0u;
  uint32 u32W = 0u;
  uint32 u32H = 0u;
  uint32 u32D = 0u;
  uint32 u32M = 0u;
  double dWantScale = 1.0;
  double dEffScale = 1.0;
  int iRc = DM_NOT_FOUND;

  (void)bAllowCgsFallback;
  if (NULL == pstWant)
  {
    return DM_INVALID;
  }
  u32W = (0u != pstWant->u32Pw) ? pstWant->u32Pw : pstWant->u32W;
  u32H = (0u != pstWant->u32Ph) ? pstWant->u32Ph : pstWant->u32H;
  if ((0u == u32W) || (0u == u32H))
  {
    return DM_INVALID;
  }
  u32Cnt = af__lin_snap_cur(astCur, &u32Ser, &u32LMode);
  if (0u == u32Cnt)
  {
    return DM_UNSUPPORTED;
  }
  u32D = af__lin_find_disp_idx(astCur, u32Cnt, u32DispId);
  u32M = (u32D < u32Cnt) ? af__lin_find_mode_idx(&astCur[u32D], u32W, u32H) : 0u;
  if (((u32D >= u32Cnt) || (u32M >= astCur[u32D].u32ModeCnt)) &&
      af_lin_vd_is_virtual_id(u32DispId) &&
      (DM_SUCCESS == af_lin_vd_resize_for_disp(u32DispId, u32W, u32H)))
  {
    u32Cnt = af__lin_snap_cur(astCur, &u32Ser, &u32LMode);
    u32D = af__lin_find_disp_idx(astCur, u32Cnt, u32DispId);
    u32M = (u32D < u32Cnt) ? af__lin_find_mode_idx(&astCur[u32D], u32W, u32H) : 0u;
  }
  if ((u32D >= u32Cnt) || (u32M >= astCur[u32D].u32ModeCnt))
  {
    return DM_NOT_FOUND;
  }
  dWantScale = ((pstWant->u32W > 0u) && (pstWant->u32Pw > 0u))
                   ? ((double)pstWant->u32Pw / (double)pstWant->u32W)
                   : astCur[u32D].dScale;
  dEffScale = af_lin_disp_snap_scale(&astCur[u32D], astCur[u32D].astModes[u32M].acId, dWantScale);
  if ((!astCur[u32D].stInfo.bInactive) &&
      (0 == strcmp(astCur[u32D].acCurModeId, astCur[u32D].astModes[u32M].acId)) &&
      (fabs(astCur[u32D].dScale - dEffScale) < 1e-4))
  {
    return DM_SUCCESS;
  }
  memcpy(astCur[u32D].acCurModeId, astCur[u32D].astModes[u32M].acId,
         sizeof(astCur[u32D].acCurModeId));
  astCur[u32D].acCurModeId[sizeof(astCur[u32D].acCurModeId) - 1u] = '\0';
  astCur[u32D].dScale = dEffScale;
  iRc = af__lin_submit_plan(u32Ser, astCur, astLms,
                            af_lin_disp_build_lms(astCur, u32Cnt, u32LMode, astLms));
  if (DM_SUCCESS == iRc)
  {
    DM_LOG_INFO("set_mode dispId=%u conn=%s mode=%s (%ux%u) scale=%.2f logical=%ux%u",
                (unsigned)u32DispId, astCur[u32D].acConnector, astCur[u32D].acCurModeId,
                (unsigned)u32W, (unsigned)u32H, dEffScale,
                (unsigned)llround((double)u32W / dEffScale),
                (unsigned)llround((double)u32H / dEffScale));
  }
  return iRc;
}

int af_plat_disp_apply_layout(dm_in const af_plat_disp_origin_st *pastItems, dm_in uint32 u32Count)
{
  af_lin_disp_ent_st astCur[AF_DISP_MAX];
  af_lin_lm_plan_st astLms[AF_DISP_MAX];
  uint32 u32Ser = 0u;
  uint32 u32LMode = 1u;
  uint32 u32Cnt = 0u;
  uint32 i = 0u;
  uint32 j = 0u;
  bool_t bAnySetMain = DM_FALSE;

  if ((NULL == pastItems) || (0u == u32Count))
  {
    return DM_INVALID;
  }
  u32Cnt = af__lin_snap_cur(astCur, &u32Ser, &u32LMode);
  if (0u == u32Cnt)
  {
    return DM_UNSUPPORTED;
  }
  for (i = 0u; i < u32Count; i++)
  {
    if (pastItems[i].bSetOrigin && (0 == pastItems[i].i32X) && (0 == pastItems[i].i32Y))
    {
      bAnySetMain = DM_TRUE;
    }
  }
  for (i = 0u; i < u32Count; i++)
  {
    for (j = 0u; j < u32Cnt; j++)
    {
      if (astCur[j].stInfo.u32Id != pastItems[i].u32DispId)
      {
        continue;
      }
      if (pastItems[i].bUnmirror)
      {
        astCur[j].stInfo.u32MirrorOf = 0u;
        astCur[j].stInfo.bInMirrorSet = DM_FALSE;
        astCur[j].stInfo.bInactive = DM_FALSE;
      }
      if (0u != pastItems[i].u32MirrorOf)
      {
        astCur[j].stInfo.u32MirrorOf = pastItems[i].u32MirrorOf;
        astCur[j].stInfo.bInMirrorSet = DM_TRUE;
        astCur[j].stInfo.bMain = DM_FALSE;
      }
      if (pastItems[i].bSetOrigin)
      {
        astCur[j].stInfo.i32X = pastItems[i].i32X;
        astCur[j].stInfo.i32Y = pastItems[i].i32Y;
        if (bAnySetMain)
        {
          astCur[j].stInfo.bMain =
              ((0 == pastItems[i].i32X) && (0 == pastItems[i].i32Y)) ? DM_TRUE : DM_FALSE;
        }
      }
    }
  }
  return af__lin_submit_plan(u32Ser, astCur, astLms,
                             af_lin_disp_build_lms(astCur, u32Cnt, u32LMode, astLms));
}

int af_plat_disp_mirror(dm_in uint32 u32DispId, dm_in uint32 u32MasterId)
{
  af_plat_disp_origin_st stOp = {0};

  if (0u == u32DispId) { return DM_INVALID; }
  stOp.u32DispId = u32DispId;
  if (0u == u32MasterId) { stOp.bUnmirror = DM_TRUE; }
  else { stOp.u32MirrorOf = u32MasterId; }
  return af_plat_disp_apply_layout(&stOp, 1u);
}

/* ============================ MonitorsChanged 热插拔信号监听 ============================ */

static void af__lin_on_monitors_changed(dm_in GDBusConnection *pstConn, dm_in const gchar *pcSender,
                                        dm_in const gchar *pcObj, dm_in const gchar *pcIface,
                                        dm_in const gchar *pcSig, dm_in GVariant *pstParams,
                                        dm_io gpointer pvUser)
{
  (void)pstConn;
  (void)pcSender;
  (void)pcObj;
  (void)pcIface;
  (void)pcSig;
  (void)pstParams;
  (void)pvUser;
  af_plat_notify_disp_changed();
}

void af_plat_disp_watch_start(dm_in uint uiLinkID)
{
  GDBusConnection *pstBus = NULL;

  atomic_store(&g_uiWatchLink, uiLinkID);
  (void)pthread_mutex_lock(&g_stWatchMtx);
  if (0u != g_uWatchSubId)
  {
    (void)pthread_mutex_unlock(&g_stWatchMtx);
    return;
  }
  pstBus = af__lin_disp_bus();
  if (NULL != pstBus)
  {
    g_pstWatchBus = pstBus;
    g_uWatchSubId = g_dbus_connection_signal_subscribe(
        pstBus, AF_LIN_DC_DEST, AF_LIN_DC_IFACE, "MonitorsChanged", AF_LIN_DC_PATH, NULL,
        G_DBUS_SIGNAL_FLAGS_NONE, af__lin_on_monitors_changed, NULL, NULL);
    atomic_store_explicit(&g_bWatchActive, (0u != g_uWatchSubId) ? DM_TRUE : DM_FALSE,
                          memory_order_relaxed);
  }
  (void)pthread_mutex_unlock(&g_stWatchMtx);
}

void af_plat_disp_watch_stop(void)
{
  GDBusConnection *pstBus = NULL;
  guint uSubId = 0u;

  atomic_store(&g_uiWatchLink, 0u);
  atomic_store_explicit(&g_bWatchActive, DM_FALSE, memory_order_relaxed);
  (void)pthread_mutex_lock(&g_stWatchMtx);
  pstBus = g_pstWatchBus;
  uSubId = g_uWatchSubId;
  g_pstWatchBus = NULL;
  g_uWatchSubId = 0u;
  (void)pthread_mutex_unlock(&g_stWatchMtx);
  if ((NULL != pstBus) && (0u != uSubId))
  {
    g_dbus_connection_signal_unsubscribe(pstBus, uSubId);
  }
  if (NULL != pstBus)
  {
    g_object_unref(pstBus);
  }
}

void af_plat_notify_disp_changed(void)
{
  uint uiLink = atomic_load(&g_uiWatchLink);

  (void)pthread_mutex_lock(&g_stDispMtx);
  g_bDispDirty = DM_TRUE;
  (void)pthread_mutex_unlock(&g_stDispMtx);
  if (0u != uiLink)
  {
    (void)dm_queue_post_async(uiLink, NULL, 0u);
  }
}

/* ============================ 锁屏与 Portal 权限透传契约 ============================ */

static bool_t af__lin_query_saver(dm_in GDBusConnection *pstBus, dm_in const char *pcDest,
                                  dm_in const char *pcPath, dm_out bool_t *pbLocked)
{
  GError *pstErr = NULL;
  gboolean bAct = FALSE;
  GVariant *pstRes = g_dbus_connection_call_sync(
      pstBus, pcDest, pcPath, pcDest, "GetActive", NULL, G_VARIANT_TYPE("(b)"),
      G_DBUS_CALL_FLAGS_NO_AUTO_START, 1500, NULL, &pstErr);

  if (NULL != pstErr)
  {
    g_error_free(pstErr);
    return DM_FALSE;
  }
  if (NULL == pstRes) { return DM_FALSE; }
  g_variant_get(pstRes, "(b)", &bAct);
  g_variant_unref(pstRes);
  *pbLocked = bAct ? DM_TRUE : DM_FALSE;
  return DM_TRUE;
}

bool_t af_lin_portal_is_screen_locked(void)
{
  GDBusConnection *pstBus = NULL;
  bool_t bLocked = DM_FALSE;

  if (af_lin_logind_is_screen_locked(&bLocked)) { return bLocked; }
  pstBus = af__lin_disp_bus();
  if (NULL == pstBus) { return DM_FALSE; }
  if (!af__lin_query_saver(pstBus, "org.gnome.ScreenSaver", "/org/gnome/ScreenSaver", &bLocked))
  {
    (void)af__lin_query_saver(pstBus, "org.freedesktop.ScreenSaver",
                              "/org/freedesktop/ScreenSaver", &bLocked);
  }
  g_object_unref(pstBus);
  return bLocked;
}

bool_t af_plat_perm_screen_capture(void) { return af_lin_portal_is_available(); }
bool_t af_plat_perm_accessibility(void) { return af_lin_portal_is_available(); }
void af_plat_request_screen_capture(void) { (void)af_lin_portal_is_available(); }
void af_plat_request_accessibility(void) { (void)af_lin_portal_is_available(); }
bool_t af_plat_is_secure_input(void) { return af_lin_portal_is_screen_locked(); }
bool_t af_plat_is_screen_locked(void) { return af_lin_portal_is_screen_locked(); }

int af_lin_portal_token_load(dm_in const char *pcPath, dm_out char *pcOut, dm_in size_t uCap)
{
  uint8 *pu8Buf = NULL;
  size_t uLen = 0u;
  int iRc = DM_NOT_FOUND;
  int iJErr = DM_SUCCESS;
  yyjson_doc *pstDoc = NULL;

  if ((NULL == pcPath) || (NULL == pcOut) || (0u == uCap)) { return DM_INVALID; }
  pcOut[0] = '\0';
  iRc = af_plat_read_file(pcPath, 4096u, &pu8Buf, &uLen);
  if (DM_SUCCESS != iRc) { return iRc; }
  pstDoc = dm_json_read_sensitive((const char *)pu8Buf, uLen, 4096u, &iJErr);
  if (NULL != pstDoc)
  {
    const char *pcVal = dm_json_str(yyjson_doc_get_root(pstDoc), "/restore_token", NULL);
    iRc = DM_NOT_FOUND;
    if ((NULL != pcVal) && ('\0' != pcVal[0]))
    {
      snprintf(pcOut, uCap, "%s", pcVal);
      iRc = DM_SUCCESS;
    }
    yyjson_doc_free(pstDoc);
  }
  else
  {
    snprintf(pcOut, uCap, "%s", (const char *)pu8Buf);
    iRc = ('\0' != pcOut[0]) ? DM_SUCCESS : DM_NOT_FOUND;
  }
  dm_secure_zero(pu8Buf, uLen);
  dm_free_tag(pu8Buf);
  return iRc;
}

int af_lin_portal_token_save(dm_in const char *pcPath, dm_in const char *pcToken)
{
  yyjson_mut_doc *pstDoc = NULL;
  yyjson_mut_val *pstRoot = NULL;
  char *pcJson = NULL;
  size_t uJsonLen = 0u;
  int iRc = DM_ALLOC;

  if ((NULL == pcPath) || (NULL == pcToken)) { return DM_INVALID; }
  pstDoc = yyjson_mut_doc_new(dm_json_alc_sensitive());
  if (NULL == pstDoc) { return DM_ALLOC; }
  pstRoot = yyjson_mut_obj(pstDoc);
  yyjson_mut_doc_set_root(pstDoc, pstRoot);
  (void)yyjson_mut_obj_add_str(pstDoc, pstRoot, "restore_token", pcToken);
  pcJson = dm_json_write_mut_sensitive(pstDoc, &uJsonLen);
  if (NULL != pcJson)
  {
    iRc = af_plat_write_atomic(pcPath, pcJson, uJsonLen);
    dm_json_free_str_sensitive(pcJson);
  }
  yyjson_mut_doc_free(pstDoc);
  return iRc;
}

void af_lin_portal_token_clear(dm_in const char *pcPath)
{
  if ((NULL != pcPath) && ('\0' != pcPath[0])) { (void)unlink(pcPath); }
}
