/**
 ******************************************************************************
 * @file    af_display_direct.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   af_display 直连虚屏异步等待上线、超时兜底、无头回收与默认显示方式。
 ******************************************************************************
 */

#define DM_LOG_MOD "display"

#include "af_display.h"
#include "af_display_mode.h"
#include "../af_modules.h"
#include "../af_store.h"

#include <dm.h>
#include <dm/log.h>

#include <stdio.h>
#include <string.h>

#define AF_DISP_VD_WAIT_TAG     0xD1590002ULL
#define AF_VD_WAIT_POLL_MS      50u
#define AF_VD_WAIT_TIMEOUT_MS   2000ULL

extern void af__disp_algo_calc_enc_size(dm_in const char *pcKey, dm_out uint16 *pu16W,
                                        dm_out uint16 *pu16H);
extern bool_t af__disp_mode_active(void);
extern void af__disp_layout_refresh_live(dm_out af_layout_snap_st *pstOut);
extern void af__disp_layout_save_default_mode(dm_in const char *pcMode);
extern const af_display_ops_st *af__disp_mod_ops(void);
extern bool_t af__disp_mod_is_draining(void);
extern bool_t af__disp_mod_is_busy(dm_out bool_t *pbDraining);
extern uint32 af__disp_mod_vd_id(void);
extern uint64 af__disp_mod_vd_handle(void);
extern void af__disp_mod_set_vd_id(dm_in uint32 u32VdId);
extern bool_t af__disp_mod_has_inflight_jobs(void);
extern bool_t af__disp_mod_is_scale_busy(void);
extern const char *af__disp_mod_actual_scale(void);
extern void af__disp_mod_arm_sc_mirror_guard(void);
extern void af__disp_mod_clear_follow_esc(void);
extern void af__disp_mod_start_create(void);
extern void af__disp_mod_start_destroy(dm_in uint64 u64Handle, dm_in bool_t bDestroyAll);
extern void af__disp_mod_publish_source(dm_in uint32 u32Source);
extern void af__disp_mod_sync_vd_geom(dm_in const af_disp_info_st *pastOnline, dm_in uint32 u32Cnt);
extern void af__disp_mod_apply_phys_snap(dm_in uint32 u32PhysCnt, dm_in uint32 u32DispId,
                                         dm_in uint32 u32W, dm_in uint32 u32H);
extern void af__disp_mod_reconcile(void);
extern bool_t af__disp_vd_backoff_ctl(dm_in int iOp, dm_in int iStatus, dm_in uint64 u64NowMs);

typedef struct af__disp_direct_ctx
{
  bool_t bDirectStreaming;
  bool_t bDirectPhysFallback;
  bool_t bDirectMirrorPhys;
  char acDirectKey[65];
  af_vd_ready_cb pfDirectCb;
  void *pvDirectCtx;
  bool_t bVdWaitOnline;
  uint64 u64VdWaitDeadlineMs;
  uint32 u32VdWaitTimerId;
  bool_t bExitingMirrorPhys;
  af_layout_done_cb pfExitCb;
  void *pvExitCtx;
} af__disp_direct_ctx_st;

static af__disp_direct_ctx_st g_stDir;

void af__disp_cancel_vd_wait(void)
{
  if (0u != g_stDir.u32VdWaitTimerId)
  {
    (void)af_rt_timer_del(g_stDir.u32VdWaitTimerId);
    g_stDir.u32VdWaitTimerId = 0u;
  }
  g_stDir.bVdWaitOnline = DM_FALSE;
  g_stDir.u64VdWaitDeadlineMs = 0u;
}

void af__disp_direct_reset(void)
{
  if (g_stDir.bDirectStreaming)
  {
    DM_LOG_INFO("direct display stop (phys_fb=%d mirror_phys=%d vd=%u)",
                g_stDir.bDirectPhysFallback ? 1 : 0, g_stDir.bDirectMirrorPhys ? 1 : 0,
                (unsigned)af__disp_mod_vd_id());
  }
  af__disp_cancel_vd_wait();
  (void)af__disp_vd_backoff_ctl(0, 0, 0u);
  memset(&g_stDir, 0, sizeof(g_stDir));
}

bool_t af__disp_direct_is_streaming(void) { return g_stDir.bDirectStreaming; }
bool_t af__disp_direct_is_phys_fallback(void) { return g_stDir.bDirectPhysFallback; }
bool_t af__disp_direct_is_waiting(void) { return g_stDir.bVdWaitOnline; }
bool_t af__disp_direct_has_cb(void)
{
  return ((NULL != g_stDir.pfDirectCb) || g_stDir.bExitingMirrorPhys) ? DM_TRUE : DM_FALSE;
}
const char *af__disp_direct_key(void) { return g_stDir.acDirectKey; }

bool_t af__disp_direct_is_mirror_phys(void)
{
  return (g_stDir.bDirectStreaming && g_stDir.bDirectMirrorPhys &&
          (0u == af__disp_mod_vd_handle()))
             ? DM_TRUE
             : DM_FALSE;
}

static uint32 af__disp_find_online_phys(dm_in const af_display_ops_st *pstOps,
                                        dm_in uint32 u32OurVdId, dm_out uint32 *pu32PhysCount)
{
  af_disp_info_st astOnline[AF_DISP_MAX];
  uint32 u32Cnt = 0u, u32PhysCnt = 0u, u32First = 0u, u32Main = 0u, i = 0u;

  if ((NULL == pstOps) || (NULL == pstOps->pfDispOnline))
  {
    if (NULL != pu32PhysCount) { *pu32PhysCount = 0u; }
    return 0u;
  }
  u32Cnt = pstOps->pfDispOnline(astOnline, AF_DISP_MAX);
  for (i = 0u; i < u32Cnt; i++)
  {
    bool_t bOurs = (0u != u32OurVdId) && (astOnline[i].u32Id == u32OurVdId);
    if (astOnline[i].bInactive) { continue; }
    if (AF_DISP_PHYSICAL != af_disp_classify(bOurs, astOnline[i].u32Vendor, astOnline[i].u32Model))
    { continue; }
    u32PhysCnt++;
    if (0u == u32First) { u32First = astOnline[i].u32Id; }
    if (astOnline[i].bMain && (0u == u32Main)) { u32Main = astOnline[i].u32Id; }
  }
  if (NULL != pu32PhysCount) { *pu32PhysCount = u32PhysCnt; }
  return (0u != u32Main) ? u32Main : u32First;
}

uint32 af__disp_direct_read_source(void)
{
  af_disp_info_st astScreens[AF_DISP_MAX];
  uint32 u32Cnt = 0u;

  if (!g_stDir.bDirectStreaming) { return 0u; }
  u32Cnt = af__disp_mod_ops()->pfDispOnline(astScreens, AF_DISP_MAX);
  return af_mode_direct_source(astScreens, u32Cnt, af__disp_mod_vd_id());
}

static bool_t af__disp_try_phys_fallback(dm_in int iErr, dm_in af_vd_ready_cb pfCb, dm_io void *pvCtx)
{
  const af_display_ops_st *pstOps = af__disp_mod_ops();
  uint32 u32PhysCnt = 0u, u32PhysId = 0u, u32SelId = 0u;
  uint32 u32CurVd = af__disp_mod_vd_id();
  uint64 u64VdHandle = af__disp_mod_vd_handle();

  if ((!g_stDir.bDirectStreaming) || af__disp_mod_is_draining() || (AF_ERR_CANCELED == iErr) ||
      (AF_ERR_SHUTTING_DOWN == iErr) || (NULL == pstOps->pfDispOnline))
  {
    return DM_FALSE;
  }
  u32PhysId = af__disp_find_online_phys(pstOps, u32CurVd, &u32PhysCnt);
  if ((0u == u32PhysCnt) || (0u == u32PhysId)) { return DM_FALSE; }
  DM_LOG_WARN("direct VD unavailable (err=%d vd=%u); degrading to physical disp=%u",
              iErr, (unsigned)u32CurVd, (unsigned)u32PhysId);
  (void)af_display_select_phys(u32PhysId);
  g_stDir.bDirectPhysFallback = DM_TRUE;
  if (DM_SUCCESS != af_display_phys_ensure_direct(pstOps, pfCb, pvCtx, &u32SelId))
  {
    g_stDir.bDirectPhysFallback = DM_FALSE;
    g_stDir.bDirectMirrorPhys = DM_FALSE;
    return DM_FALSE;
  }
  if (g_stDir.bDirectStreaming)
  {
    af__disp_mod_set_vd_id(u32SelId);
    af__disp_mod_publish_source(u32SelId);
  }
  if (0u != u64VdHandle) { af__disp_mod_start_destroy(u64VdHandle, DM_FALSE); }
  return DM_TRUE;
}

static void af__disp_complete_exit_cb(void)
{
  af_layout_done_cb pfCb = g_stDir.pfExitCb;
  void *pvCtx = g_stDir.pvExitCtx;
  af_layout_snap_st stSnap;

  if (!g_stDir.bExitingMirrorPhys) { return; }
  g_stDir.bExitingMirrorPhys = DM_FALSE;
  g_stDir.pfExitCb = NULL;
  g_stDir.pvExitCtx = NULL;
  af__disp_layout_refresh_live(&stSnap);
  if (NULL != pfCb) { pfCb(DM_SUCCESS, &stSnap, pvCtx); }
}

static void af__disp_restore_mirror_phys(void)
{
  const af_display_ops_st *pstOps = af__disp_mod_ops();
  uint32 u32PhysCnt = 0u, u32PhysId = 0u;

  if ((!g_stDir.bDirectStreaming) || af__disp_mod_is_draining()) { return; }
  u32PhysId = af__disp_find_online_phys(pstOps, 0u, &u32PhysCnt);
  if (0u == u32PhysId) { return; }
  g_stDir.bDirectPhysFallback = DM_TRUE;
  g_stDir.bDirectMirrorPhys = DM_TRUE;
  af__disp_mod_set_vd_id(u32PhysId);
  af__disp_mod_publish_source(u32PhysId);
  af__disp_layout_refresh_live(NULL);
}

static void af__disp_fail_exit_cb(dm_in int iErr, dm_in bool_t bRestoreFallback)
{
  af_layout_done_cb pfCb = g_stDir.pfExitCb;
  void *pvCtx = g_stDir.pvExitCtx;

  if (!g_stDir.bExitingMirrorPhys) { return; }
  g_stDir.bExitingMirrorPhys = DM_FALSE;
  g_stDir.pfExitCb = NULL;
  g_stDir.pvExitCtx = NULL;
  if (bRestoreFallback) { af__disp_restore_mirror_phys(); }
  if (NULL != pfCb) { pfCb(iErr, NULL, pvCtx); }
}

int af__disp_direct_exit_mirror_phys(dm_in af_layout_done_cb pfDone, dm_io void *pvCtx)
{
  bool_t bDraining = DM_FALSE;

  if (!af__disp_direct_is_mirror_phys()) { return DM_INVALID; }
  if (af__disp_mod_is_busy(&bDraining)) { return bDraining ? AF_ERR_SHUTTING_DOWN : AF_ERR_LAYOUT_BUSY; }
  af__disp_layout_save_default_mode("extend");
  DM_LOG_INFO("direct display exit mirror_phys -> creating VD");
  g_stDir.bDirectPhysFallback = DM_FALSE;
  g_stDir.bDirectMirrorPhys = DM_FALSE;
  g_stDir.bExitingMirrorPhys = DM_TRUE;
  g_stDir.pfExitCb = pfDone;
  g_stDir.pvExitCtx = pvCtx;
  af__disp_mod_set_vd_id(0u);
  (void)af__disp_vd_backoff_ctl(0, 0, 0u);
  af__disp_mod_start_create();
  return DM_SUCCESS;
}

void af__disp_fire_direct_cb(dm_in int iErr)
{
  af_vd_ready_cb pfCb = g_stDir.pfDirectCb;
  void *pvCtx = g_stDir.pvDirectCtx;
  uint16 u16W = 0u, u16H = 0u;
  uint32 u32Src = 0u;

  if ((DM_SUCCESS != iErr) && g_stDir.bExitingMirrorPhys)
  {
    bool_t bRestore = ((AF_ERR_CANCELED != iErr) && (AF_ERR_SHUTTING_DOWN != iErr)) ? DM_TRUE : DM_FALSE;
    af__disp_fail_exit_cb(iErr, bRestore);
  }
  if (NULL == pfCb) { return; }
  g_stDir.pfDirectCb = NULL;
  g_stDir.pvDirectCtx = NULL;
  if (DM_SUCCESS == iErr)
  {
    u32Src = af__disp_direct_read_source();
    if (0u != u32Src) { af__disp_algo_calc_enc_size(g_stDir.acDirectKey, &u16W, &u16H); }
    else { iErr = DM_FAILD; }
  }
  if ((DM_SUCCESS != iErr) && af__disp_try_phys_fallback(iErr, pfCb, pvCtx)) { return; }
  if ((DM_SUCCESS != iErr) && (AF_ERR_CANCELED != iErr))
  {
    g_stDir.bDirectStreaming = DM_FALSE;
    g_stDir.acDirectKey[0] = '\0';
  }
  pfCb(iErr, u32Src, u16W, u16H, pvCtx);
}

void af__disp_begin_vd_wait(void)
{
  const af_display_ops_st *pstOps = af__disp_mod_ops();

  af__disp_cancel_vd_wait();
  g_stDir.bVdWaitOnline = DM_TRUE;
  g_stDir.u64VdWaitDeadlineMs = pstOps->pfNowMs() + AF_VD_WAIT_TIMEOUT_MS;
  (void)af_rt_timer_add(AF_VD_WAIT_POLL_MS, AF_VD_WAIT_POLL_MS, AF_LINK_DISP_RECONF,
                        AF_DISP_VD_WAIT_TAG, &g_stDir.u32VdWaitTimerId);
}

void af__disp_direct_on_vd_done(dm_in int iStatus)
{
  uint32 u32VdId = af__disp_mod_vd_id();

  if ((DM_SUCCESS == iStatus) && (0u != u32VdId))
  {
    af_disp_info_st astScreens[AF_DISP_MAX];
    uint32 u32Cnt = af__disp_mod_ops()->pfDispOnline(astScreens, AF_DISP_MAX);
    uint32 u32Src = af_mode_direct_source(astScreens, u32Cnt, u32VdId);
    if (0u != u32Src)
    {
      DM_LOG_INFO("direct display VD ready (vd=%u src=%u)", (unsigned)u32VdId, (unsigned)u32Src);
      af__disp_mod_sync_vd_geom(astScreens, u32Cnt);
      af__disp_mod_publish_source(u32Src);
      af__disp_fire_direct_cb(DM_SUCCESS);
      af__disp_complete_exit_cb();
      return;
    }
    af__disp_begin_vd_wait();
    return;
  }
  DM_LOG_WARN("direct display VD done failed (status=%d vd=%u)", iStatus, (unsigned)u32VdId);
  if (g_stDir.bExitingMirrorPhys)
  {
    af__disp_fail_exit_cb((DM_SUCCESS != iStatus) ? iStatus : DM_FAILD, DM_TRUE);
    return;
  }
  if (NULL != g_stDir.pfDirectCb)
  {
    af__disp_fire_direct_cb((DM_SUCCESS != iStatus) ? iStatus : DM_FAILD);
    return;
  }
  af__disp_mod_publish_source(af__disp_direct_read_source());
}

static void af__disp_handle_vd_timeout(void)
{
  af_vd_ready_cb pfCb = g_stDir.pfDirectCb;
  void *pvCtx = g_stDir.pvDirectCtx;
  uint64 u64VdHandle = af__disp_mod_vd_handle();

  DM_LOG_WARN("direct VD online wait timed out after %ums (vd=%u)",
              (unsigned)AF_VD_WAIT_TIMEOUT_MS, (unsigned)af__disp_mod_vd_id());
  if (g_stDir.bExitingMirrorPhys)
  {
    af__disp_restore_mirror_phys();
    if (0u != u64VdHandle) { af__disp_mod_start_destroy(u64VdHandle, DM_FALSE); }
    af__disp_fail_exit_cb(DM_TIMEOUT, DM_FALSE);
    return;
  }
  g_stDir.pfDirectCb = NULL;
  g_stDir.pvDirectCtx = NULL;
  if ((NULL != pfCb) && af__disp_try_phys_fallback(DM_TIMEOUT, pfCb, pvCtx))
  {
    return;
  }
  if (0u != u64VdHandle)
  {
    af__disp_mod_start_destroy(u64VdHandle, DM_FALSE);
  }
  if (NULL != pfCb)
  {
    g_stDir.bDirectStreaming = DM_FALSE;
    g_stDir.acDirectKey[0] = '\0';
    pfCb(DM_TIMEOUT, 0u, 0u, 0u, pvCtx);
  }
}

int af__disp_direct_poll_wait(void)
{
  const af_display_ops_st *pstOps = af__disp_mod_ops();
  af_disp_info_st astScreens[AF_DISP_MAX];
  uint32 u32Cnt = 0u, u32Src = 0u;

  if (!g_stDir.bVdWaitOnline) { return 0; }
  u32Cnt = pstOps->pfDispOnline(astScreens, AF_DISP_MAX);
  u32Src = af_mode_direct_source(astScreens, u32Cnt, af__disp_mod_vd_id());
  if (0u != u32Src)
  {
    af__disp_cancel_vd_wait();
    af__disp_mod_sync_vd_geom(astScreens, u32Cnt);
    af__disp_mod_publish_source(u32Src);
    af__disp_fire_direct_cb(DM_SUCCESS);
    af__disp_complete_exit_cb();
    return 2;
  }
  if (pstOps->pfNowMs() >= g_stDir.u64VdWaitDeadlineMs)
  {
    af__disp_cancel_vd_wait();
    af__disp_handle_vd_timeout();
    return 3;
  }
  return 1;
}

bool_t af__disp_direct_check_phys_loss(void)
{
  const af_display_ops_st *pstOps = af__disp_mod_ops();
  uint32 u32PhysCnt = 0u;

  if ((!g_stDir.bDirectStreaming) || (!g_stDir.bDirectPhysFallback))
  {
    return DM_FALSE;
  }
  (void)af__disp_find_online_phys(pstOps, 0u, &u32PhysCnt);
  if (u32PhysCnt > 0u) { return DM_FALSE; }
  DM_LOG_WARN("physical display lost during direct stream; switching to virtual display");
  g_stDir.bDirectPhysFallback = DM_FALSE;
  g_stDir.bDirectMirrorPhys = DM_FALSE;
  if (0u == af__disp_mod_vd_handle()) { af__disp_mod_set_vd_id(0u); }
  af_display_phys_reset();
  (void)af__disp_vd_backoff_ctl(0, 0, 0u);
  af__disp_mod_start_create();
  return DM_TRUE;
}

void af__disp_direct_reconcile_phys(void)
{
  uint32 u32PhysCnt = 0u, u32DispId = 0u, u32W = 0u, u32H = 0u;
  af_display_phys_reconcile(af__disp_mod_ops(), &u32PhysCnt, &u32DispId, &u32W, &u32H);
  af__disp_mod_apply_phys_snap(u32PhysCnt, u32DispId, u32W, u32H);
  if (af__disp_direct_is_mirror_phys()) { af__disp_layout_refresh_live(NULL); }
}

typedef struct af__disp_mirror_cb_ctx
{
  af_vd_ready_cb pfCb;
  void *pvCtx;
  uint16 u16EncW;
  uint16 u16EncH;
} af__disp_mirror_cb_ctx_st;

static void af__disp_mirror_phys_cb(dm_in int iErr, dm_in uint32 u32DispId, dm_in uint16 u16PhysW,
                                    dm_in uint16 u16PhysH, dm_io void *pvCtx)
{
  af__disp_mirror_cb_ctx_st *pstWrap = (af__disp_mirror_cb_ctx_st *)pvCtx;
  bool_t bUseIpad = ((0u != pstWrap->u16EncW) && (0u != pstWrap->u16EncH)) ? DM_TRUE : DM_FALSE;

  pstWrap->pfCb(iErr, u32DispId, bUseIpad ? pstWrap->u16EncW : u16PhysW,
                bUseIpad ? pstWrap->u16EncH : u16PhysH, pstWrap->pvCtx);
}

static bool_t af__disp_try_mirror_phys_start(dm_in const af_direct_vd_req_st *pstReq,
                                             dm_in af_vd_ready_cb pfCb, dm_io void *pvCtx)
{
  const af_display_ops_st *pstOps = af__disp_mod_ops();
  af__disp_mirror_cb_ctx_st stWrap = {pfCb, pvCtx, 0u, 0u};
  uint32 u32PhysCnt = 0u, u32PhysId = 0u, u32SelId = 0u;
  uint64 u64VdHandle = af__disp_mod_vd_handle();

  if (0 != strcmp(af_store_default_display_mode(), "mirror")) { return DM_FALSE; }
  u32PhysId = af__disp_find_online_phys(pstOps, af__disp_mod_vd_id(), &u32PhysCnt);
  if ((0u == u32PhysCnt) || (0u == u32PhysId)) { return DM_FALSE; }
  g_stDir.bDirectStreaming = DM_TRUE;
  g_stDir.bDirectPhysFallback = DM_TRUE;
  g_stDir.bDirectMirrorPhys = DM_TRUE;
  snprintf(g_stDir.acDirectKey, sizeof(g_stDir.acDirectKey), "%s", pstReq->pcKeyId);
  if ((pstReq->u32PxW > 0u) && (pstReq->u32PxH > 0u))
  {
    af_display_set_ipad_screen(g_stDir.acDirectKey, pstReq->u32PxW, pstReq->u32PxH);
  }
  if ((NULL != pstReq->pcScale) && ('\0' != pstReq->pcScale[0]) &&
      (af_scale_key_index(pstReq->pcScale) >= 0))
  {
    af_disp_store_save_scale(g_stDir.acDirectKey, pstReq->pcScale);
  }
  af__disp_algo_calc_enc_size(g_stDir.acDirectKey, &stWrap.u16EncW, &stWrap.u16EncH);
  (void)af_display_select_phys(u32PhysId);
  if (DM_SUCCESS !=
      af_display_phys_ensure_direct(pstOps, af__disp_mirror_phys_cb, &stWrap, &u32SelId))
  {
    DM_LOG_WARN("direct display mirror_phys start failed (phys=%u)", (unsigned)u32PhysId);
    g_stDir.bDirectPhysFallback = DM_FALSE;
    g_stDir.bDirectMirrorPhys = DM_FALSE;
    return DM_FALSE;
  }
  if (g_stDir.bDirectStreaming)
  {
    DM_LOG_INFO("direct display mirror_phys active (src=%u)", (unsigned)u32SelId);
    af__disp_mod_set_vd_id(u32SelId);
    if (0u != u64VdHandle) { af__disp_mod_start_destroy(u64VdHandle, DM_FALSE); }
    af__disp_mod_publish_source(u32SelId);
    if (af__disp_direct_is_mirror_phys()) { af__disp_layout_refresh_live(NULL); }
  }
  return DM_TRUE;
}

int af_display_ensure_direct_vd(dm_in const af_direct_vd_req_st *pstReq,
                                dm_in af_vd_ready_cb pfCb, dm_io void *pvCtx)
{
  const af_display_ops_st *pstOps = af__disp_mod_ops();
  uint32 u32SelId = 0u;

  if ((NULL == pstReq) || (NULL == pstReq->pcKeyId) || ('\0' == pstReq->pcKeyId[0]) ||
      (NULL == pfCb))
  { return DM_INVALID; }
  if (af__disp_mod_is_draining()) { return AF_ERR_SHUTTING_DOWN; }
  af__disp_cancel_vd_wait();
  (void)af__disp_vd_backoff_ctl(0, 0, 0u);
  if ((!af_plat_has_virtual_display()) && (pstOps->pfVdCreate == af_plat_vd_create))
  {
    int iRc = DM_SUCCESS;
    g_stDir.bDirectStreaming = DM_TRUE;
    snprintf(g_stDir.acDirectKey, sizeof(g_stDir.acDirectKey), "%s", pstReq->pcKeyId);
    iRc = af_display_phys_ensure_direct(pstOps, pfCb, pvCtx, &u32SelId);
    if ((DM_SUCCESS == iRc) && g_stDir.bDirectStreaming) { af__disp_mod_set_vd_id(u32SelId); }
    return iRc;
  }
  if (g_stDir.bExitingMirrorPhys) { af__disp_fail_exit_cb(AF_ERR_CANCELED, DM_FALSE); }
  if (NULL != g_stDir.pfDirectCb) { af__disp_fire_direct_cb(AF_ERR_CANCELED); }
  if (af__disp_try_mirror_phys_start(pstReq, pfCb, pvCtx)) { return DM_SUCCESS; }
  g_stDir.bDirectPhysFallback = DM_FALSE;
  g_stDir.bDirectMirrorPhys = DM_FALSE;
  g_stDir.bDirectStreaming = DM_TRUE;
  if (0u == af__disp_mod_vd_handle()) { af__disp_mod_set_vd_id(0u); }
  snprintf(g_stDir.acDirectKey, sizeof(g_stDir.acDirectKey), "%s", pstReq->pcKeyId);
  if ((pstReq->u32PxW > 0u) && (pstReq->u32PxH > 0u))
  { af_display_set_ipad_screen(g_stDir.acDirectKey, pstReq->u32PxW, pstReq->u32PxH); }
  if ((NULL != pstReq->pcScale) && ('\0' != pstReq->pcScale[0]) &&
      (af_scale_key_index(pstReq->pcScale) >= 0))
  { af_disp_store_save_scale(g_stDir.acDirectKey, pstReq->pcScale); }
  g_stDir.pfDirectCb = pfCb;
  g_stDir.pvDirectCtx = pvCtx;
  af__disp_mod_reconcile();
  if ((0u != af__disp_mod_vd_id()) && (0u != af__disp_mod_vd_handle()) &&
      (!af__disp_mod_has_inflight_jobs()))
  {
    const char *pcWant = af_disp_store_target_scale(g_stDir.acDirectKey);
    const char *pcActual = af__disp_mod_actual_scale();
    if (af__disp_mode_active() || (('\0' != pcActual[0]) && (0 == strcmp(pcActual, pcWant))))
    { af__disp_direct_on_vd_done(DM_SUCCESS); }
    else
    {
      int iScaleRc = af_display_set_scale(g_stDir.acDirectKey, pcWant);
      if (DM_SUCCESS != iScaleRc) { af__disp_fire_direct_cb(iScaleRc); }
      else if (!af__disp_mod_is_scale_busy()) { af__disp_direct_on_vd_done(DM_SUCCESS); }
    }
  }
  return DM_SUCCESS;
}

void af_display_direct_stop(void)
{
  if (g_stDir.bDirectStreaming)
  {
    DM_LOG_INFO("direct display stop (phys_fb=%d mirror_phys=%d vd=%u)",
                g_stDir.bDirectPhysFallback ? 1 : 0, g_stDir.bDirectMirrorPhys ? 1 : 0,
                (unsigned)af__disp_mod_vd_id());
  }
  af__disp_cancel_vd_wait();
  af__disp_mod_arm_sc_mirror_guard();
  g_stDir.bDirectStreaming = DM_FALSE;
  g_stDir.bDirectPhysFallback = DM_FALSE;
  g_stDir.bDirectMirrorPhys = DM_FALSE;
  g_stDir.acDirectKey[0] = '\0';
  af__disp_mod_clear_follow_esc();
  if (0u == af__disp_mod_vd_handle()) { af__disp_mod_set_vd_id(0u); }
  if (g_stDir.bExitingMirrorPhys) { af__disp_fail_exit_cb(AF_ERR_CANCELED, DM_FALSE); }
  if (NULL != g_stDir.pfDirectCb) { af__disp_fire_direct_cb(AF_ERR_CANCELED); }
  af__disp_mod_reconcile();
}
