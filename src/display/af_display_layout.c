/**
 ******************************************************************************
 * @file    af_display_layout.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   af_display（ModID 17）逻辑屏归并、布局状态编排与排列页命令。
 ******************************************************************************
 */

#include "af_display.h"
#include "af_display_mode.h"
#include "../af_modules.h"
#include "../af_store.h"

#include <dm/event.h>
#include <dm/json.h>
#include <dm/link.h>
#include <dm/mem.h>

#include <stdio.h>
#include <string.h>

#define AF_DISP_AUTH_CACHE_MAX 16u
#define AF_LAYOUT_CONVERGE_MS  2500u
#define AF_LAYOUT_CONVERGE_MAX 2u

extern bool_t af__disp_layout_lookup_saved(dm_io af_state_st *pstState,
                                           dm_in const af_layout_snap_st *pstCur,
                                           dm_in const char *pcFallbackIpad,
                                           dm_out af_layout_apply_req_st *pstReq);
extern void af__disp_layout_build_default(dm_in const af_layout_snap_st *pstCur,
                                          dm_out af_layout_apply_req_st *pstReq);
extern void af__disp_layout_save_snap(dm_io af_state_st *pstState,
                                      dm_in const af_layout_snap_st *pstSnap);

extern bool_t af__disp_mod_is_busy(dm_out bool_t *pbDraining);
extern int af__disp_mod_submit_layout(dm_in const af_plat_disp_origin_st *pastOrigins,
                                      dm_in uint32 u32Count, dm_in const af_mode_topology_st *before);
extern void af__disp_mod_get_env(dm_out uint32 *pu32VdId, dm_out const char **ppcKey,
                                 dm_out const char **ppcMode,
                                 dm_out const af_display_ops_st **ppstOps);
extern void af__disp_mod_after_layout(dm_in bool_t bArmGuard, dm_in bool_t bPublish,
                                      dm_in int32 i32VdX, dm_in int32 i32VdY,
                                      dm_in uint32 u32Gen);
extern void af__disp_mod_check_drain(void);
extern void af__disp_mod_clear_sc_mirror_guard(void);
extern bool_t af__disp_direct_is_mirror_phys(void);
extern int af__disp_direct_exit_mirror_phys(dm_in af_layout_done_cb pfDone, dm_io void *pvCtx);

typedef struct af__layout_ctx
{
  bool_t bLayoutIsUser;
  bool_t bLayoutWasUnmirror;
  bool_t bLayoutIsUndo;
  bool_t bLayoutIsConverge;
  bool_t bConverging;
  uint64 u64ConvergeUntilMs;
  uint32 u32ConvergeRetries;
  bool_t bPendingPostUnmirror;
  bool_t bHasTopoHash;
  bool_t bCanUndo;
  uint32 u32LayoutGen;
  uint64 u64TopoHash;
  uint32 u32SaveInflight;
  uint32 u32AppliedIpadDispId;
  char acAppliedComboKey[24];
  af_layout_snap_st stSnap;
  af_layout_snap_st stTarget;
  af_layout_snap_st stPreSnap;
  af_layout_snap_st stUndoSnap;
  af_mode_topology_st modeSaved;
  af_mode_topology_st modeLastRead;
  af_mode_plan_st modePlan;
  bool_t modePending;
  bool_t modeRetryRestore;
  af_layout_done_cb pfCb;
  void *pvCtx;
  char aacAuthDevId[AF_DISP_AUTH_CACHE_MAX][37];
  char aacAuthScName[AF_DISP_AUTH_CACHE_MAX][65];
  uint32 u32AuthBindCnt;
} af__layout_ctx_st;

static af__layout_ctx_st g_stLay;
static af_layout_push_cb g_pfLayoutUiCb = NULL;

/* ============================ 布局事务准备与原点打包 ============================ */

static int af__find_item_by_key(dm_in const af_layout_snap_st *pstSnap, dm_in const char *pcKey)
{
  uint32 i = 0u;
  if ((NULL == pcKey) || ('\0' == pcKey[0])) { return -1; }
  for (i = 0u; i < pstSnap->u32Count; i++)
  {
    if (0 == strcmp(pstSnap->astItems[i].acKey, pcKey)) { return (int)i; }
  }
  return -1;
}

static void af__pack_origins_main_first(dm_in const af_layout_snap_st *pstTarget,
                                        dm_out af_plat_disp_origin_st *pastOrigins,
                                        dm_out uint32 *pu32Out)
{
  uint32 u32Out = 0u, pass = 0u, i = 0u;
  for (pass = 0u; pass < 2u; pass++)
  {
    bool_t bWantMain = (0u == pass) ? DM_TRUE : DM_FALSE;
    for (i = 0u; i < pstTarget->u32Count; i++)
    {
      if (pstTarget->astItems[i].bMain == bWantMain)
      {
        pastOrigins[u32Out++] = (af_plat_disp_origin_st){
            .u32DispId = pstTarget->astItems[i].u32DispId, .i32X = pstTarget->astItems[i].i32X,
            .i32Y = pstTarget->astItems[i].i32Y, .bUnmirror = DM_FALSE, .bSetOrigin = DM_TRUE};
      }
    }
  }
  *pu32Out = u32Out;
}

int af_disp_layout_prepare_apply(dm_in const af_layout_snap_st *pstCur,
                                 dm_in const af_layout_apply_req_st *pstReq,
                                 dm_out af_layout_snap_st *pstTarget,
                                 dm_out af_plat_disp_origin_st *pastOrigins,
                                 dm_out uint32 *pu32OriginCnt)
{
  uint32 i = 0u;
  if ((NULL == pstCur) || (NULL == pstReq) || (NULL == pstTarget) || (NULL == pastOrigins) || (NULL == pu32OriginCnt) || (pstReq->bMirror && pstReq->bUnmirror)) { return DM_INVALID; }
  *pu32OriginCnt = 0u;
  if (pstCur->u32Count < 2u) { return AF_ERR_LAYOUT_SINGLE; }
  *pstTarget = *pstCur;
  if (pstReq->bUnmirror)
  {
    bool_t found = DM_FALSE;
    if (*pstCur->acDisplayMode && !pstCur->bCanExtend) { return DM_INVALID; }
    pstTarget->bMirrored = DM_FALSE;
    for (i = 0u; i < pstCur->u32Count; i++)
    {
      const af_layout_item_st *item = &pstCur->astItems[i];
      bool_t detach = *item->acMirrorOfKey && (item->eRole == AF_LROLE_IPAD || !strcmp(item->acMirrorOfKey, "ipad"));
      if (detach && found) { return DM_INVALID; }
      pastOrigins[i] = (af_plat_disp_origin_st){.u32DispId = item->u32DispId, .bUnmirror = detach};
      found |= detach;
    }
    *pu32OriginCnt = pstCur->u32Count;
    return found ? DM_SUCCESS : DM_INVALID;
  }
  if (pstCur->bMirrored || (pstReq->u32Count > AF_LAYOUT_MAX)) { return DM_INVALID; }
  for (i = 0u; i < pstReq->u32Count; i++)
  {
    int iIdx = af__find_item_by_key(pstTarget, pstReq->astItems[i].acKey);
    if (iIdx < 0) { return DM_INVALID; }
    pstTarget->astItems[iIdx].i32X = pstReq->astItems[i].i32X;
    pstTarget->astItems[iIdx].i32Y = pstReq->astItems[i].i32Y;
    pstTarget->astItems[iIdx].bMain = pstReq->astItems[i].bMain;
  }
  if ('\0' != pstReq->acMainKey[0])
  {
    int iMain = af__find_item_by_key(pstTarget, pstReq->acMainKey);
    if (iMain < 0) { return DM_INVALID; }
    for (i = 0u; i < pstTarget->u32Count; i++) { pstTarget->astItems[i].bMain = ((int)i == iMain) ? DM_TRUE : DM_FALSE; }
  }
  if (!af_disp_layout_preserve_exact(pstTarget->astItems, pstTarget->u32Count))
  {
    if (DM_SUCCESS != af_disp_layout_normalize(pstTarget->astItems, pstTarget->u32Count, NULL)) { return DM_INVALID; }
  }
  af__pack_origins_main_first(pstTarget, pastOrigins, pu32OriginCnt);
  return DM_SUCCESS;
}

/* ============================ DM 线程布局状态机、UI 协议与外部接口 ============================ */

static void af__lay_push_ui(void)
{
  char acJson[8192];
  bool_t bDraining = DM_FALSE;
  (void)af__disp_mod_is_busy(&bDraining);
  if ((NULL == g_pfLayoutUiCb) || bDraining) { return; }
  if (DM_SUCCESS == af_disp_layout_to_json(&g_stLay.stSnap, acJson, sizeof(acJson))) { g_pfLayoutUiCb(acJson); }
}

static void af__lay_fire_cb(dm_in int iStatus, dm_in const af_layout_snap_st *pstAfter)
{
  af_layout_done_cb pfCb = g_stLay.pfCb;
  void *pvCtx = g_stLay.pvCtx;
  if (NULL == pfCb) { return; }
  g_stLay.pfCb = NULL; g_stLay.pvCtx = NULL;
  pfCb(iStatus, pstAfter, pvCtx);
}

static void af__lay_on_saved(dm_in int iStatus, dm_io void *pvCtx)
{
  (void)iStatus; (void)pvCtx;
  if (g_stLay.u32SaveInflight > 0u) { g_stLay.u32SaveInflight--; }
  af__disp_mod_check_drain();
}

static void af__lay_describe_mirror_phys(dm_in const af_mode_topology_st *topo,
                                         dm_io af_layout_snap_st *pstSnap)
{
  const af_layout_item_st *pstPhys = NULL;
  af_layout_item_st *pstIpad = NULL;
  uint32 i = 0u;
  snprintf(pstSnap->acDisplayMode, sizeof(pstSnap->acDisplayMode), "unavailable");
  pstSnap->acSourceKey[0] = '\0'; pstSnap->bCanExtend = pstSnap->bCanMirror = DM_FALSE;
  for (i = 0u; i < pstSnap->u32Count; i++)
  {
    if (AF_LROLE_IPAD == pstSnap->astItems[i].eRole) { pstIpad = &pstSnap->astItems[i]; }
    else if ((NULL == pstPhys) || ((0u != topo->vd) && (pstSnap->astItems[i].u32DispId == topo->vd)))
    { pstPhys = &pstSnap->astItems[i]; }
  }
  if ((NULL == pstPhys) || ((NULL == pstIpad) && (pstSnap->u32Count >= AF_LAYOUT_MAX))) { return; }
  if (NULL == pstIpad) { pstIpad = &pstSnap->astItems[pstSnap->u32Count++]; }
  *pstIpad = (af_layout_item_st){.u32DispId = 0u, .eRole = AF_LROLE_IPAD, .i32X = pstPhys->i32X,
                                 .i32Y = pstPhys->i32Y, .u32W = pstPhys->u32W, .u32H = pstPhys->u32H};
  snprintf(pstIpad->acKey, sizeof(pstIpad->acKey), "ipad");
  snprintf(pstIpad->acName, sizeof(pstIpad->acName), "iPad");
  snprintf(pstIpad->acMirrorOfKey, sizeof(pstIpad->acMirrorOfKey), "%s", pstPhys->acKey);
  af_disp_layout_combo_key(pstSnap->astItems, pstSnap->u32Count, topo->device,
                           pstSnap->acComboKey, sizeof(pstSnap->acComboKey));
  pstSnap->bMirrored = pstSnap->bCanExtend = pstSnap->bCanMirror = DM_TRUE;
  snprintf(pstSnap->acDisplayMode, sizeof(pstSnap->acDisplayMode), "mirror");
  snprintf(pstSnap->acSourceKey, sizeof(pstSnap->acSourceKey), "%s", pstPhys->acKey);
}

static void af__lay_describe(const af_mode_topology_st *topo, af_layout_snap_st *pstSnap)
{
  bool_t bMirPhys = af__disp_direct_is_mirror_phys();
  (void)af_disp_layout_build_logical(topo->screens, topo->count, bMirPhys ? 0u : topo->vd, topo->device, pstSnap);
  snprintf(pstSnap->acMode, sizeof(pstSnap->acMode), "%s", topo->session);
  if (bMirPhys) { af__lay_describe_mirror_phys(topo, pstSnap); }
  else { af_mode_describe(topo, pstSnap); }
  pstSnap->u32Gen = g_stLay.u32LayoutGen; pstSnap->bCanUndo = g_stLay.bCanUndo;
}

static void af__lay_read_topology(af_mode_topology_st *topo)
{
  const char *pcKey = "", *pcMode = "idle";
  const af_display_ops_st *pstOps = NULL;
  memset(topo, 0, sizeof(*topo));
  af__disp_mod_get_env(&topo->vd, &pcKey, &pcMode, &pstOps);
  topo->count = pstOps->pfDispOnline(topo->screens, AF_DISP_MAX);
  snprintf(topo->session, sizeof(topo->session), "%s", pcMode);
  snprintf(topo->device, sizeof(topo->device), "%s", pcKey);
}

static void af__mode_validate_saved(const af_mode_topology_st *live, const af_layout_snap_st *snap,
                                    bool_t newMirror)
{
  if (!g_stLay.modeSaved.count || g_stLay.modePending) { return; }
  /* 外部系统设置改了组、主屏或位置，接下来的请求以新现场为准。一次失败还原可重试；
     若在已扩展状态重新点复制，则无论是否轮询过，都开始新的一轮。 */
  if (!af_mode_topology_matches(&g_stLay.modeLastRead, live, DM_TRUE) ||
      (!strcmp(snap->acDisplayMode, "extend") && (newMirror || !g_stLay.modeRetryRestore)))
  {
    g_stLay.modeSaved.count = 0;
    g_stLay.modeRetryRestore = DM_FALSE;
  }
}

static void af__lay_build_live(dm_out af_layout_snap_st *pstSnap)
{
  af_mode_topology_st topo;
  af__lay_read_topology(&topo);
  af__lay_describe(&topo, pstSnap);
  af__mode_validate_saved(&topo, pstSnap, DM_FALSE);
}

/* 自动跟随与防拔线仅在有真实用户镜像或本次事务在途时让路。 */
bool_t af__disp_mode_active(void)
{
  return g_stLay.modePending || !strcmp(g_stLay.stSnap.acDisplayMode, "mirror");
}

static void af__lay_save_async(void)
{
  g_stLay.u32SaveInflight++;
  if (DM_SUCCESS != af_store_save_async(af__lay_on_saved, NULL)) { g_stLay.u32SaveInflight--; }
}

void af__disp_layout_save_default_mode(dm_in const char *pcMode)
{
  if (DM_SUCCESS == af_store_set_default_display_mode(pcMode)) { af__lay_save_async(); }
}

void af__disp_layout_refresh_live(dm_out af_layout_snap_st *pstOut)
{
  af_layout_snap_st stCur;
  uint64 u64Hash = 0u;
  bool_t bChg = DM_FALSE;
  af__lay_build_live(&stCur);
  u64Hash = af_disp_layout_topo_hash(&stCur);
  if ((!g_stLay.bHasTopoHash) || (u64Hash != g_stLay.u64TopoHash))
  {
    if (g_stLay.bHasTopoHash) { g_stLay.u32LayoutGen++; g_stLay.bCanUndo = DM_FALSE; }
    bChg = DM_TRUE;
  }
  stCur.u32Gen = g_stLay.u32LayoutGen; stCur.bCanUndo = g_stLay.bCanUndo;
  g_stLay.stSnap = stCur; g_stLay.u64TopoHash = u64Hash; g_stLay.bHasTopoHash = DM_TRUE;
  if (bChg) { af__lay_push_ui(); }
  if (NULL != pstOut) { *pstOut = g_stLay.stSnap; }
}

static int af__lay_submit_mode(dm_in const af_mode_topology_st *topo, dm_in const af_layout_snap_st *snap,
                               dm_in bool_t bMirror, dm_in const char *pcSource, dm_out bool_t *pbNoop)
{
  af_mode_plan_st *plan = &g_stLay.modePlan;
  int iRc = DM_SUCCESS;
  if (NULL != pbNoop) { *pbNoop = DM_FALSE; }
  af__mode_validate_saved(topo, snap, bMirror);
  iRc = af_mode_prepare(topo, snap, g_stLay.modeSaved.count ? &g_stLay.modeSaved : NULL,
                        (af_mode_request_st){bMirror, (NULL != pcSource) ? pcSource : ""}, plan);
  if (DM_SUCCESS != iRc) { return iRc; }
  if (0u == plan->count) { if (NULL != pbNoop) { *pbNoop = DM_TRUE; } return DM_SUCCESS; }
  af__disp_mod_clear_sc_mirror_guard();
  iRc = af__disp_mod_submit_layout(plan->ops, plan->count, &plan->before);
  if (DM_SUCCESS == iRc) { g_stLay.modePending = DM_TRUE; g_stLay.stPreSnap = *snap; }
  return iRc;
}

static int af__lay_start_mode(dm_in bool_t bMirror, dm_in const char *pcSource,
                              dm_in af_layout_done_cb pfDone, dm_io void *pvCtx)
{
  af_mode_topology_st topo;
  af_layout_snap_st stCur;
  bool_t bNoop = DM_FALSE;
  int iRc = DM_SUCCESS;
  af__lay_read_topology(&topo);
  af__lay_describe(&topo, &stCur);
  if (stCur.u32Count < 2u) { return AF_ERR_LAYOUT_SINGLE; }
  if (af__disp_direct_is_mirror_phys())
  {
    if (!bMirror) { return af__disp_direct_exit_mirror_phys(pfDone, pvCtx); }
    if ((NULL != pcSource) && ('\0' != pcSource[0]) && (0 != strcmp(pcSource, stCur.acSourceKey)))
    { return DM_INVALID; }
    bNoop = DM_TRUE;
  }
  else if ((!bMirror) && (0 == strcmp(stCur.acDisplayMode, "extend"))) { bNoop = DM_TRUE; }
  else { iRc = af__lay_submit_mode(&topo, &stCur, bMirror, pcSource, &bNoop); }
  if (DM_SUCCESS != iRc) { return iRc; }
  if (bNoop)
  {
    af__disp_layout_save_default_mode(bMirror ? "mirror" : "extend");
    g_stLay.stSnap = stCur;
    if (NULL != pfDone) { pfDone(DM_SUCCESS, &stCur, pvCtx); }
    return DM_SUCCESS;
  }
  g_stLay.pfCb = pfDone; g_stLay.pvCtx = pvCtx;
  return DM_SUCCESS;
}

static int af__lay_start(dm_in const af_layout_apply_req_st *pstReq, dm_in bool_t bIsUser,
                         dm_in bool_t bIsUndo, dm_in af_layout_done_cb pfDone, dm_io void *pvCtx)
{
  bool_t bDraining = DM_FALSE;
  af_layout_snap_st stCur, stTarget;
  af_plat_disp_origin_st astOrigins[AF_LAYOUT_MAX];
  uint32 u32OriginCnt = 0u;
  int iRc = DM_SUCCESS;

  if ((NULL == pstReq) || (pstReq->bMirror && pstReq->bUnmirror)) { return DM_INVALID; }
  if (af__disp_mod_is_busy(&bDraining)) { return bDraining ? DM_SHUTTING_DOWN : AF_ERR_LAYOUT_BUSY; }
  if (pstReq->bMirror) { return af__lay_start_mode(DM_TRUE, pstReq->acMainKey, pfDone, pvCtx); }
  if (pstReq->bUnmirror && af__disp_direct_is_mirror_phys())
  { return af__disp_direct_exit_mirror_phys(pfDone, pvCtx); }
  af__lay_build_live(&stCur);
  if (pstReq->bUnmirror &&
      ((0 == strcmp(stCur.acDisplayMode, "extend")) ||
       (stCur.bCanExtend && ((g_stLay.modeSaved.count > 0u) || (0 != strcmp(stCur.acMode, "idle"))))))
  { return af__lay_start_mode(DM_FALSE, "", pfDone, pvCtx); }
  iRc = af_disp_layout_prepare_apply(&stCur, pstReq, &stTarget, astOrigins, &u32OriginCnt);
  if ((DM_SUCCESS != iRc) || (0u == u32OriginCnt)) { return (DM_SUCCESS != iRc) ? iRc : DM_INVALID; }
  if (pstReq->bUnmirror)
  {
    uint32 written = 0u;
    for (uint32 i = 0u; i < u32OriginCnt; ++i)
    {
      if (astOrigins[i].bUnmirror) { astOrigins[written++] = astOrigins[i]; }
    }
    u32OriginCnt = written;
  }
  iRc = af__disp_mod_submit_layout(astOrigins, u32OriginCnt, NULL);
  if (DM_SUCCESS != iRc) { return iRc; }
  g_stLay.bLayoutIsUser = bIsUser; g_stLay.bLayoutIsUndo = bIsUndo;
  g_stLay.bLayoutIsConverge = DM_FALSE; g_stLay.bConverging = DM_FALSE; g_stLay.u32ConvergeRetries = 0u;
  g_stLay.bLayoutWasUnmirror = pstReq->bUnmirror;
  g_stLay.stPreSnap = stCur; g_stLay.stTarget = stTarget;
  g_stLay.pfCb = pfDone; g_stLay.pvCtx = pvCtx;
  return DM_SUCCESS;
}

static void af__lay_save_target(void)
{
  af__disp_layout_save_snap(af_store_state_mut(), &g_stLay.stTarget);
  af__lay_save_async();
}

static bool_t af__lay_start_converge(void)
{
  af_plat_disp_origin_st astOrigins[AF_LAYOUT_MAX];
  uint32 u32OriginCnt = 0u;
  bool_t bDraining = DM_FALSE;
  if ((g_stLay.u32ConvergeRetries >= AF_LAYOUT_CONVERGE_MAX) || af__disp_mod_is_busy(&bDraining)) { return DM_FALSE; }
  af__pack_origins_main_first(&g_stLay.stTarget, astOrigins, &u32OriginCnt);
  if (0u == u32OriginCnt) { return DM_FALSE; }
  if (DM_SUCCESS != af__disp_mod_submit_layout(astOrigins, u32OriginCnt, NULL)) { return DM_FALSE; }
  g_stLay.u32ConvergeRetries++;
  g_stLay.bLayoutIsConverge = DM_TRUE;
  g_stLay.bLayoutWasUnmirror = DM_FALSE;
  return DM_TRUE;
}

static void af__mode_done(int status)
{
  af_mode_topology_st live;
  af_mode_plan_st *plan = &g_stLay.modePlan;
  af__lay_read_topology(&live);
  af__lay_describe(&live, &g_stLay.stSnap);
  const bool_t matched = af_mode_verify(plan, &live) &&
      !strcmp(g_stLay.stSnap.acDisplayMode, plan->mirror ? "mirror" : "extend");
  const bool_t stale = status == DM_CANCELED || !af_mode_same_devices(&plan->before, &live);
  if (stale) { g_stLay.modeSaved.count = 0; }
  if (status == DM_SUCCESS && !matched) { status = DM_FAILD; }
  if (plan->mirror && !g_stLay.modeSaved.count &&
      /* 从外部已有复制进入，不伪造未知的扩展布局。 */
      !strcmp(g_stLay.stPreSnap.acDisplayMode, "extend") &&
       !stale &&
      (matched || !af_mode_topology_matches(&plan->before, &live, DM_FALSE)))
  {
    g_stLay.modeSaved = plan->before;
  }
  if (!plan->mirror && matched) { g_stLay.modeSaved.count = 0; }
  g_stLay.modeRetryRestore = g_stLay.modeSaved.count && plan->restore && !matched;
  if (g_stLay.modeSaved.count) { g_stLay.modeLastRead = live; }
  g_stLay.modePending = DM_FALSE;
  g_stLay.stSnap.iModeError = status;
  g_stLay.stSnap.u32Gen = ++g_stLay.u32LayoutGen;
  g_stLay.u64TopoHash = af_disp_layout_topo_hash(&g_stLay.stSnap);
  g_stLay.bHasTopoHash = DM_TRUE;
  int32 x = 0, y = 0;
  for (uint32 i = 0; i < live.count; ++i)
  {
    if (live.screens[i].u32Id == live.vd) { x = live.screens[i].i32X; y = live.screens[i].i32Y; break; }
  }
  af__disp_mod_after_layout(DM_FALSE, DM_TRUE, x, y, g_stLay.u32LayoutGen);
  for (uint32 i = 0; i < g_stLay.stSnap.u32Count; ++i)
  {
    if (g_stLay.stSnap.astItems[i].eRole == AF_LROLE_IPAD) { g_stLay.u32AppliedIpadDispId = g_stLay.stSnap.astItems[i].u32DispId; }
  }
  snprintf(g_stLay.acAppliedComboKey, sizeof(g_stLay.acAppliedComboKey), "%s", g_stLay.stSnap.acComboKey);
  if (DM_SUCCESS == status) { af__disp_layout_save_default_mode(plan->mirror ? "mirror" : "extend"); }
  af__lay_push_ui();
  af__lay_fire_cb(status, (DM_SUCCESS == status) ? &g_stLay.stSnap : NULL);
}

void af__disp_layout_done(dm_in int iStatus)
{
  bool_t bDraining = DM_FALSE;
  uint32 u32VdId = 0u, i = 0u;
  const char *pcKey = "", *pcMode = "idle";
  const af_display_ops_st *pstOps = NULL;
  int32 i32VdX = 0, i32VdY = 0;

  (void)af__disp_mod_is_busy(&bDraining);
  if (bDraining) { af__lay_fire_cb(DM_SHUTTING_DOWN, NULL); af__disp_mod_check_drain(); return; }
  if (g_stLay.modePending) { af__mode_done(iStatus); return; }
  if (DM_SUCCESS != iStatus) { af__lay_fire_cb(iStatus, NULL); return; }
  g_stLay.u32LayoutGen++;
  if (g_stLay.bLayoutWasUnmirror)
  {
    g_stLay.bPendingPostUnmirror = DM_TRUE; g_stLay.bCanUndo = DM_FALSE;
    /* 老两阶段 API 的回调表示第一阶段已提交；排列页始终读当前系统实况。 */
    g_stLay.stTarget.u32Gen = g_stLay.u32LayoutGen; g_stLay.stTarget.bCanUndo = DM_FALSE;
    af__lay_build_live(&g_stLay.stSnap);
    g_stLay.u64TopoHash = af_disp_layout_topo_hash(&g_stLay.stSnap);
    g_stLay.bHasTopoHash = DM_TRUE;
    af__disp_mod_after_layout(DM_TRUE, DM_TRUE, 0, 0, g_stLay.u32LayoutGen);
    af__disp_layout_save_default_mode("extend");
    af__lay_push_ui();
    af__lay_fire_cb(DM_SUCCESS, (!g_stLay.stSnap.bMirrored) ? &g_stLay.stSnap : &g_stLay.stTarget);
    return;
  }
  {
    bool_t bWasConv = g_stLay.bLayoutIsConverge;
    bool_t bMatched = DM_FALSE;
    bool_t bMainChg = DM_FALSE;
    g_stLay.bLayoutIsConverge = DM_FALSE;
    if (!bWasConv)
    {
      if (g_stLay.bLayoutIsUser && (!g_stLay.bLayoutIsUndo)) { g_stLay.stUndoSnap = g_stLay.stPreSnap; g_stLay.bCanUndo = DM_TRUE; af__lay_save_target(); }
      else if (g_stLay.bLayoutIsUndo) { g_stLay.bCanUndo = DM_FALSE; af__lay_save_target(); }
    }
    af__lay_build_live(&g_stLay.stSnap);
    af__disp_mod_get_env(&u32VdId, &pcKey, &pcMode, &pstOps);
    bMatched = af_disp_layout_items_match(&g_stLay.stSnap, &g_stLay.stTarget);
    bMainChg = (0 != strcmp(af_disp_layout_main_key(&g_stLay.stPreSnap), af_disp_layout_main_key(&g_stLay.stTarget))) ? DM_TRUE : DM_FALSE;
    if ((!bMatched) || (bMainChg && (!bWasConv)))
    {
      g_stLay.bConverging = DM_TRUE; g_stLay.u64ConvergeUntilMs = pstOps->pfNowMs() + AF_LAYOUT_CONVERGE_MS;
    }
    else { g_stLay.bConverging = DM_FALSE; }
    if ((!bMatched) && (0 == strcmp(g_stLay.stSnap.acComboKey, g_stLay.stTarget.acComboKey)) &&
        (!g_stLay.stSnap.bMirrored) && (g_stLay.stSnap.u32Count == g_stLay.stTarget.u32Count) &&
        (0 == strcmp(af_disp_layout_main_key(&g_stLay.stSnap), af_disp_layout_main_key(&g_stLay.stTarget))))
    { (void)af__lay_start_converge(); }
  }
  for (i = 0u; i < g_stLay.stSnap.u32Count; i++)
  {
    if ((0u != u32VdId) && (g_stLay.stSnap.astItems[i].u32DispId == u32VdId))
    {
      i32VdX = g_stLay.stSnap.astItems[i].i32X; i32VdY = g_stLay.stSnap.astItems[i].i32Y;
    }
  }
  g_stLay.u64TopoHash = af_disp_layout_topo_hash(&g_stLay.stSnap);
  g_stLay.bHasTopoHash = DM_TRUE;
  af__disp_mod_after_layout(DM_FALSE, DM_TRUE, i32VdX, i32VdY, g_stLay.u32LayoutGen);
  af__lay_push_ui();
  af__lay_fire_cb(DM_SUCCESS, &g_stLay.stSnap);
}

static const char *af__lay_fallback_sc(dm_in const char *pcKey)
{
  uint32 i = 0u;
  if ((NULL == pcKey) || ('\0' == pcKey[0])) { return ""; }
  for (i = 0u; i < g_stLay.u32AuthBindCnt; i++)
  {
    if (0 == strcmp(g_stLay.aacAuthDevId[i], pcKey)) { return g_stLay.aacAuthScName[i]; }
  }
  return "";
}

static bool_t af__lay_sizes_changed(dm_in const af_layout_snap_st *pstOld, dm_in const af_layout_snap_st *pstNew)
{
  uint32 i = 0u;
  if ((pstOld->u32Count != pstNew->u32Count) || (0 != strcmp(pstOld->acComboKey, pstNew->acComboKey))) { return DM_FALSE; }
  for (i = 0u; i < pstNew->u32Count; i++)
  {
    if ((pstOld->astItems[i].u32W != pstNew->astItems[i].u32W) || (pstOld->astItems[i].u32H != pstNew->astItems[i].u32H)) { return DM_TRUE; }
  }
  return DM_FALSE;
}

static void af__lay_reconcile_actions(dm_in const af_layout_snap_st *pstCur, dm_in bool_t bGuard,
                                      dm_in bool_t bPendRestore, dm_in bool_t bSizeChanged,
                                      dm_in const char *pcKey)
{
  af_layout_apply_req_st stReq;
  uint32 u32IpadId = 0u, i = 0u;
  bool_t bDraining = DM_FALSE;
  const char *pcFb = af__lay_fallback_sc(pcKey);

  if ((pstCur->u32Count < 2u) || pstCur->bMirrored || bGuard || bPendRestore || af__disp_mod_is_busy(&bDraining)) { return; }
  for (i = 0u; i < pstCur->u32Count; i++)
  {
    if (AF_LROLE_IPAD == pstCur->astItems[i].eRole) { u32IpadId = pstCur->astItems[i].u32DispId; break; }
  }
  if (g_stLay.bPendingPostUnmirror)
  {
    g_stLay.bPendingPostUnmirror = DM_FALSE;
    if (!af__disp_layout_lookup_saved(af_store_state_mut(), pstCur, pcFb, &stReq)) { af__disp_layout_build_default(pstCur, &stReq); }
    g_stLay.u32AppliedIpadDispId = u32IpadId;
    snprintf(g_stLay.acAppliedComboKey, sizeof(g_stLay.acAppliedComboKey), "%s", pstCur->acComboKey);
    (void)af__lay_start(&stReq, DM_FALSE, DM_FALSE, NULL, NULL);
    return;
  }
  if ((0u != u32IpadId) && ((u32IpadId != g_stLay.u32AppliedIpadDispId) || (0 != strcmp(pstCur->acComboKey, g_stLay.acAppliedComboKey))))
  {
    g_stLay.u32AppliedIpadDispId = u32IpadId;
    snprintf(g_stLay.acAppliedComboKey, sizeof(g_stLay.acAppliedComboKey), "%s", pstCur->acComboKey);
    if (af__disp_layout_lookup_saved(af_store_state_mut(), pstCur, pcFb, &stReq)) { (void)af__lay_start(&stReq, DM_FALSE, DM_FALSE, NULL, NULL); return; }
  }
  if (bSizeChanged && af_disp_layout_needs_realign(pstCur))
  {
    memset(&stReq, 0, sizeof(stReq));
    stReq.u32Count = pstCur->u32Count;
    memcpy(stReq.astItems, pstCur->astItems, (size_t)pstCur->u32Count * sizeof(stReq.astItems[0]));
    (void)af__lay_start(&stReq, DM_FALSE, DM_FALSE, NULL, NULL);
  }
}

static bool_t af__lay_check_converge(dm_in const af_layout_snap_st *pstCur, dm_in uint64 u64Now,
                                     dm_out bool_t *pbRetry)
{
  *pbRetry = DM_FALSE;
  if ((!g_stLay.bConverging) || (u64Now >= g_stLay.u64ConvergeUntilMs))
  {
    g_stLay.bConverging = DM_FALSE;
    return DM_FALSE;
  }
  if (af_disp_layout_items_match(pstCur, &g_stLay.stTarget))
  {
    g_stLay.bConverging = DM_FALSE;
    return DM_TRUE;
  }
  if ((pstCur->u32Count == g_stLay.stTarget.u32Count) && (!pstCur->bMirrored) &&
      (0 == strcmp(pstCur->acComboKey, g_stLay.stTarget.acComboKey)))
  {
    if (af_disp_layout_items_match(pstCur, &g_stLay.stPreSnap)) { return DM_TRUE; }
    if (0 == strcmp(af_disp_layout_main_key(pstCur), af_disp_layout_main_key(&g_stLay.stTarget)))
    {
      *pbRetry = DM_TRUE;
      return DM_TRUE;
    }
  }
  g_stLay.bConverging = DM_FALSE;
  return DM_FALSE;
}

bool_t af__disp_layout_reconcile(dm_in const af_disp_info_st *pastOnline, dm_in uint32 u32OnlineCnt,
                                 dm_in bool_t bGuard, dm_in bool_t bPendRestore,
                                 dm_out uint32 *pu32GenOut)
{
  uint32 u32VdId = 0u;
  const char *pcKey = "", *pcMode = "idle";
  const af_display_ops_st *pstOps = NULL;
  af_layout_snap_st stCur;
  uint64 u64Hash = 0u;
  bool_t bSizeChg = DM_FALSE, bTopoChg = DM_FALSE, bRetryConv = DM_FALSE;

  if (af__disp_mod_is_busy(NULL)) { return DM_FALSE; }
  af__disp_mod_get_env(&u32VdId, &pcKey, &pcMode, &pstOps);
  af_mode_topology_st topo = {.count = u32OnlineCnt, .vd = u32VdId};
  memcpy(topo.screens, pastOnline, u32OnlineCnt * sizeof(*pastOnline));
  snprintf(topo.session, sizeof(topo.session), "%s", pcMode);
  snprintf(topo.device, sizeof(topo.device), "%s", pcKey);
  af__lay_describe(&topo, &stCur);
  af__mode_validate_saved(&topo, &stCur, DM_FALSE);
  u64Hash = af_disp_layout_topo_hash(&stCur);
  if (g_stLay.bHasTopoHash && (u64Hash != g_stLay.u64TopoHash))
  {
    bool_t bPrevValid = (!af_disp_layout_needs_realign(&g_stLay.stSnap)) ? DM_TRUE : DM_FALSE;
    bool_t bInConv = af__lay_check_converge(&stCur, pstOps->pfNowMs(), &bRetryConv);
    bSizeChg = (bPrevValid && af__lay_sizes_changed(&g_stLay.stSnap, &stCur)) ? DM_TRUE : DM_FALSE;
    g_stLay.u32LayoutGen++;
    if (!bInConv) { g_stLay.bCanUndo = DM_FALSE; }
    bTopoChg = DM_TRUE;
  }
  stCur.u32Gen = g_stLay.u32LayoutGen; stCur.bCanUndo = g_stLay.bCanUndo;
  g_stLay.stSnap = stCur; g_stLay.u64TopoHash = u64Hash; g_stLay.bHasTopoHash = DM_TRUE;
  if (NULL != pu32GenOut) { *pu32GenOut = g_stLay.u32LayoutGen; }
  if (bTopoChg) { af__lay_push_ui(); }
  if (bRetryConv && af__lay_start_converge()) { return bTopoChg; }
  af__lay_reconcile_actions(&stCur, bGuard, bPendRestore, bSizeChg, pcKey);
  return bTopoChg;
}

static void af__lay_parse_ui_items(dm_in yyjson_val *pstArr, dm_out af_layout_apply_req_st *pstReq)
{
  size_t uIdx = 0u, uMax = 0u;
  yyjson_val *pstIt = NULL;
  if (!yyjson_is_arr(pstArr)) { return; }
  yyjson_arr_foreach(pstArr, uIdx, uMax, pstIt)
  {
    yyjson_val *pstK = NULL, *pstX = NULL, *pstY = NULL, *pstM = NULL;
    if ((pstReq->u32Count >= AF_LAYOUT_MAX) || (!yyjson_is_obj(pstIt))) { continue; }
    pstK = yyjson_obj_get(pstIt, "key"); pstX = yyjson_obj_get(pstIt, "x");
    pstY = yyjson_obj_get(pstIt, "y"); pstM = yyjson_obj_get(pstIt, "main");
    if (yyjson_is_str(pstK) && yyjson_is_int(pstX) && yyjson_is_int(pstY))
    {
      af_layout_item_st *pstD = &pstReq->astItems[pstReq->u32Count++];
      snprintf(pstD->acKey, sizeof(pstD->acKey), "%s", yyjson_get_str(pstK));
      pstD->i32X = (int32)yyjson_get_sint(pstX); pstD->i32Y = (int32)yyjson_get_sint(pstY);
      pstD->bMain = (yyjson_is_bool(pstM) && yyjson_get_bool(pstM)) ? DM_TRUE : DM_FALSE;
    }
  }
}

static int af__lay_display_mode_mirror_phys(dm_in const af_layout_snap_st *pstSnap,
                                            dm_in const char *pcTarget, dm_in const char *pcSource,
                                            dm_out bool_t *pbAsync)
{
  *pbAsync = DM_FALSE;
  if (0 == strcmp(pcTarget, "extend"))
  {
    int iRc = af__disp_direct_exit_mirror_phys(NULL, NULL);
    if (DM_SUCCESS == iRc) { *pbAsync = DM_TRUE; }
    return iRc;
  }
  if (('\0' == pcSource[0]) || (0 == strcmp(pcSource, pstSnap->acSourceKey)))
  { af__disp_layout_save_default_mode("mirror"); return DM_SUCCESS; }
  return DM_INVALID;
}

static void af__lay_display_mode(yyjson_val *root)
{
  const char *target = yyjson_get_str(yyjson_obj_get(root, "target"));
  const char *combo = yyjson_get_str(yyjson_obj_get(root, "combo_key"));
  yyjson_val *sourceValue = yyjson_obj_get(root, "source_key");
  const char *source = sourceValue ? yyjson_get_str(sourceValue) : "";
  af_mode_topology_st topo;
  af_layout_snap_st snap;
  int rc = DM_INVALID;
  af__lay_read_topology(&topo);
  af__lay_describe(&topo, &snap);
  if (af__disp_mod_is_busy(NULL)) { rc = AF_ERR_LAYOUT_BUSY; }
  else if (combo && !strcmp(combo, snap.acComboKey) && source && target &&
           (!strcmp(target, "mirror") || !strcmp(target, "extend")))
  {
    bool_t bAsync = DM_FALSE, bNoop = DM_FALSE;
    if (af__disp_direct_is_mirror_phys())
    { rc = af__lay_display_mode_mirror_phys(&snap, target, source, &bAsync); if (bAsync) { return; } }
    else
    { rc = af__lay_submit_mode(&topo, &snap, !strcmp(target, "mirror"), source, &bNoop); if ((DM_SUCCESS == rc) && (!bNoop)) { return; } }
  }
  snap.iModeError = rc; g_stLay.stSnap = snap;
  af__lay_push_ui();
}

static int af__lay_on_ui_msg(void *pvArg)
{
  const dm_link_msg_st *pstMsg = (const dm_link_msg_st *)pvArg;
  yyjson_doc *pstDoc = NULL;
  yyjson_val *pstRoot = NULL, *pstV = NULL;
  af_layout_apply_req_st stReq;
  const char *pcCmd = NULL;

  if ((NULL == pstMsg) || (NULL == pstMsg->pu8Data) || (0u == pstMsg->u32Len)) { return DM_SUCCESS; }
  pstDoc = dm_json_read((const char *)pstMsg->pu8Data, pstMsg->u32Len, 65536u, NULL);
  if ((NULL == pstDoc) || (!yyjson_is_obj(yyjson_doc_get_root(pstDoc)))) { if (NULL != pstDoc) { yyjson_doc_free(pstDoc); } return DM_SUCCESS; }
  pstRoot = yyjson_doc_get_root(pstDoc);
  pstV = yyjson_obj_get(pstRoot, "cmd");
  pcCmd = yyjson_is_str(pstV) ? yyjson_get_str(pstV) : "";
  memset(&stReq, 0, sizeof(stReq));
  if (yyjson_is_str((pstV = yyjson_obj_get(pstRoot, "key")))) { snprintf(stReq.acMainKey, sizeof(stReq.acMainKey), "%s", yyjson_get_str(pstV)); }
  if (yyjson_is_str((pstV = yyjson_obj_get(pstRoot, "main_key")))) { snprintf(stReq.acMainKey, sizeof(stReq.acMainKey), "%s", yyjson_get_str(pstV)); }
  if (yyjson_is_bool((pstV = yyjson_obj_get(pstRoot, "unmirror"))) && yyjson_get_bool(pstV)) { stReq.bUnmirror = DM_TRUE; }
  af__lay_parse_ui_items(yyjson_obj_get(pstRoot, "items"), &stReq);
  if (0 == strcmp(pcCmd, "ready")) { af__lay_build_live(&g_stLay.stSnap); af__lay_push_ui(); }
  else if (0 == strcmp(pcCmd, "display_mode")) { af__lay_display_mode(pstRoot); }
  else if (0 == strcmp(pcCmd, "unmirror")) { stReq.bUnmirror = DM_TRUE; (void)af__lay_start(&stReq, DM_TRUE, DM_FALSE, NULL, NULL); }
  else if ((0 == strcmp(pcCmd, "apply")) || (0 == strcmp(pcCmd, "set_main"))) { (void)af__lay_start(&stReq, DM_TRUE, DM_FALSE, NULL, NULL); }
  else if ((0 == strcmp(pcCmd, "undo")) && g_stLay.bCanUndo)
  {
    memset(&stReq, 0, sizeof(stReq));
    stReq.u32Count = g_stLay.stUndoSnap.u32Count;
    memcpy(stReq.astItems, g_stLay.stUndoSnap.astItems, (size_t)stReq.u32Count * sizeof(stReq.astItems[0]));
    (void)af__lay_start(&stReq, DM_TRUE, DM_TRUE, NULL, NULL);
  }
  yyjson_doc_free(pstDoc);
  return DM_SUCCESS;
}

static int af__lay_on_auth_ev(void *pvArg)
{
  const dm_link_msg_st *pstMsg = (const dm_link_msg_st *)pvArg;
  af_ev_auth_st stEv;
  uint32 i = 0u;
  if ((NULL == pstMsg) || (NULL == pstMsg->pu8Data) || (pstMsg->u32Len < sizeof(stEv))) { return DM_SUCCESS; }
  memcpy(&stEv, pstMsg->pu8Data, sizeof(stEv));
  if (('\0' == stEv.acDevId[0]) || ('\0' == stEv.acSidecarName[0])) { return DM_SUCCESS; }
  for (i = 0u; i < g_stLay.u32AuthBindCnt; i++)
  {
    if ((0 != strcmp(g_stLay.aacAuthDevId[i], stEv.acDevId)) &&
        (0 == strcmp(g_stLay.aacAuthScName[i], stEv.acSidecarName)))
    {
      g_stLay.aacAuthScName[i][0] = '\0';
    }
  }
  for (i = 0u; i < g_stLay.u32AuthBindCnt; i++)
  {
    if (0 == strcmp(g_stLay.aacAuthDevId[i], stEv.acDevId)) { snprintf(g_stLay.aacAuthScName[i], sizeof(g_stLay.aacAuthScName[i]), "%s", stEv.acSidecarName); return DM_SUCCESS; }
  }
  if (g_stLay.u32AuthBindCnt < AF_DISP_AUTH_CACHE_MAX)
  {
    uint32 u32Idx = g_stLay.u32AuthBindCnt++;
    snprintf(g_stLay.aacAuthDevId[u32Idx], sizeof(g_stLay.aacAuthDevId[u32Idx]), "%s", stEv.acDevId);
    snprintf(g_stLay.aacAuthScName[u32Idx], sizeof(g_stLay.aacAuthScName[u32Idx]), "%s", stEv.acSidecarName);
  }
  return DM_SUCCESS;
}

int af__disp_layout_init(void)
{
  int iRc = DM_SUCCESS;
  memset(&g_stLay, 0, sizeof(g_stLay));
  iRc = dm_link_register_handler(AF_LINK_DISP_LAYOUT_MSG, af__lay_on_ui_msg, NULL, NULL);
  if (DM_SUCCESS != iRc) { return iRc; }
  return dm_event_subscribe(AF_EV_AUTH_CHANGED, af__lay_on_auth_ev, NULL, NULL);
}

bool_t af__disp_layout_drain(void) { af__lay_fire_cb(DM_SHUTTING_DOWN, NULL); return (g_stLay.u32SaveInflight > 0u) ? DM_TRUE : DM_FALSE; }
bool_t af__disp_layout_has_save(void) { return (g_stLay.u32SaveInflight > 0u) ? DM_TRUE : DM_FALSE; }
void af__disp_layout_fini(void) { (void)dm_event_unsubscribe(AF_EV_AUTH_CHANGED, af__lay_on_auth_ev); memset(&g_stLay, 0, sizeof(g_stLay)); }
void af_display_set_layout_ui_cb(dm_in af_layout_push_cb pfCb) { g_pfLayoutUiCb = pfCb; }

void af_display_get_layout_snap(dm_out af_layout_snap_st *pstOut)
{
  if (NULL == pstOut) { return; }
  if ((!g_stLay.bHasTopoHash) || af__disp_direct_is_mirror_phys()) { af__lay_build_live(&g_stLay.stSnap); }
  *pstOut = g_stLay.stSnap;
}

int af_display_apply_layout_async(dm_in const af_layout_apply_req_st *pstReq,
                                  dm_in af_layout_done_cb pfDone, dm_io void *pvCtx)
{ return af__lay_start(pstReq, DM_TRUE, DM_FALSE, pfDone, pvCtx); }
