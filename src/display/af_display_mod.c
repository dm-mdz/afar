/**
 ******************************************************************************
 * @file    af_display_mod.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   服务层 af_display（ModID 17）DM 模块装配、1s 纠偏、主线程异步虚屏与双路径 pfDrain。
 ******************************************************************************
 */

#define DM_LOG_MOD "display"

#include "af_display.h"
#include "af_display_jobs.h"
#include "../af_modules.h"
#include "../af_store.h"

#include <dm.h>
#include <dm/event.h>
#include <dm/link.h>
#include <dm/log.h>
#include <dm/timer.h>

#include <stdio.h>
#include <string.h>

#define AF_DISP_MEMTAG            DM_MOD_MEMTAG(AF_MOD_DISPLAY, 0u)
#define AF_DISP_TIMER_TAG         0xD1590001ULL
#define AF_DISP_VD_WAIT_TAG       0xD1590002ULL
#define AF_FOLLOW_ESC_COOLDOWN_MS 5000ULL

extern void af__disp_algo_sync_scale(dm_in const af_disp_info_st *pstVdInfo,
                                     dm_in const char *pcName, dm_out char *pcActual,
                                     dm_in size_t uCap);
extern int af__disp_layout_init(void);
extern bool_t af__disp_layout_drain(void);
extern bool_t af__disp_layout_has_save(void);
extern void af__disp_layout_fini(void);
extern void af__disp_layout_done(dm_in int iStatus);
extern bool_t af__disp_mode_active(void);
extern bool_t af__disp_layout_reconcile(dm_in const af_disp_info_st *pastOnline,
                                        dm_in uint32 u32OnlineCnt, dm_in bool_t bGuard,
                                        dm_in bool_t bPendRestore, dm_out uint32 *pu32GenOut);
extern void af__disp_direct_reset(void);
extern void af__disp_cancel_vd_wait(void);
extern void af__disp_begin_vd_wait(void);
extern bool_t af__disp_direct_is_streaming(void);
extern bool_t af__disp_direct_is_phys_fallback(void);
extern bool_t af__disp_direct_is_mirror_phys(void);
extern void af__disp_layout_refresh_live(dm_out af_layout_snap_st *pstOut);
extern bool_t af__disp_direct_is_waiting(void);
extern bool_t af__disp_direct_has_cb(void);
extern const char *af__disp_direct_key(void);
extern uint32 af__disp_direct_read_source(void);
extern void af__disp_fire_direct_cb(dm_in int iErr);
extern void af__disp_direct_on_vd_done(dm_in int iStatus);
extern int af__disp_direct_poll_wait(void);
extern bool_t af__disp_direct_check_phys_loss(void);
extern void af__disp_direct_reconcile_phys(void);
extern af_vd_state_et af__disp_vd_eval_for_mod(dm_in const af_vd_eval_in_st *pstIn, dm_in bool_t bRealPlat, dm_out bool_t *pbWantVd);
extern bool_t af__disp_vd_backoff_ctl(dm_in int iOp, dm_in int iStatus, dm_in uint64 u64NowMs);

typedef struct af__disp_ctx
{
  af_vd_state_et eVdState;
  uint32 u32PhysCount;
  uint32 u32VdDispId;
  uint64 u64VdHandle;
  uint32 u32VdSerial;
  bool_t bVdCreateInflight;
  bool_t bVdDestroyInflight;
  bool_t bSidecarShowing;
  bool_t bHasSidecarSince;
  uint64 u64SidecarSinceMs;
  char acShowingName[65];
  bool_t bCalibrated;
  char acCalibratedName[65];
  bool_t bHoldSet;
  uint64 u64HoldUntilMs;
  bool_t bScaleBusy;
  bool_t bLayoutBusy;
  char acScaleError[128];
  char acActualScale[16];
  af_vd_plan_st stPlan;
  af_phys_guard_st stGuard;
  af_desk_st stDesk;
  uint32 u32TimerId;
  bool_t bDraining;
  int iDrainHold;
  bool_t bEvPublishedOnce;
  uint32 u32PublishedSource;
  bool_t bHasScDisp;
  uint32 u32VdW;
  uint32 u32VdH;
  int32 i32VdX;
  int32 i32VdY;
  uint32 u32LayoutGen;
  uint64 u64FollowEscMs;
} af__disp_ctx_st;

static af__disp_ctx_st g_stDisp;
static af_display_ops_st g_stDispOps;
static bool_t g_bDispOpsInited = DM_FALSE;
static uint32 g_u32DispTickMs = 1000u;

static uint64 af__disp_default_now_ms(void) { return dm_hrtime() / 1000000ULL; }

static void af__disp_init_default_ops(dm_out af_display_ops_st *pstOps)
{
  static const af_display_ops_st stDef = {
      .pfRunOnMain = af_plat_run_on_main, .pfDispOnline = af_plat_disp_online,
      .pfDispModes = af_plat_disp_modes, .pfDispSetMode = af_plat_disp_set_mode,
      .pfDispSetHidpiUnmirrored = af_plat_disp_set_hidpi_unmirrored,
      .pfDispMirror = af_plat_disp_mirror, .pfDispApplyLayout = af_plat_disp_apply_layout,
      .pfDispWatchStart = af_plat_disp_watch_start, .pfDispWatchStop = af_plat_disp_watch_stop,
      .pfVdCreate = af_plat_vd_create, .pfVdApply = af_plat_vd_apply,
      .pfVdDestroy = af_plat_vd_destroy, .pfVdDestroyAll = af_plat_vd_destroy_all,
      .pfNowMs = af__disp_default_now_ms};
  *pstOps = stDef;
}

static const af_display_ops_st *af__disp_ops(void)
{
  if (!g_bDispOpsInited) { af__disp_init_default_ops(&g_stDispOps); g_bDispOpsInited = DM_TRUE; }
  return &g_stDispOps;
}

#define AF_DISP_SET_OP(f) if (NULL != pstOps->f) { g_stDispOps.f = pstOps->f; }

void af_display_set_ops(dm_in const af_display_ops_st *pstOps)
{
  af__disp_init_default_ops(&g_stDispOps);
  g_bDispOpsInited = DM_TRUE;
  if (NULL == pstOps) { return; }
  AF_DISP_SET_OP(pfRunOnMain); AF_DISP_SET_OP(pfDispOnline); AF_DISP_SET_OP(pfDispModes);
  AF_DISP_SET_OP(pfDispSetMode); AF_DISP_SET_OP(pfDispSetHidpiUnmirrored); AF_DISP_SET_OP(pfDispMirror);
  AF_DISP_SET_OP(pfDispApplyLayout); AF_DISP_SET_OP(pfDispWatchStart); AF_DISP_SET_OP(pfDispWatchStop);
  AF_DISP_SET_OP(pfVdCreate); AF_DISP_SET_OP(pfVdApply); AF_DISP_SET_OP(pfVdDestroy);
  AF_DISP_SET_OP(pfVdDestroyAll); AF_DISP_SET_OP(pfNowMs);
}

void af_display_set_tick_ms(dm_in uint32 u32TickMs) { g_u32DispTickMs = (u32TickMs > 0u) ? u32TickMs : 1000u; }

static const char *af__disp_active_key(void)
{
  const char *pcDirKey = af__disp_direct_key();
  if (af__disp_direct_is_streaming() && ('\0' != pcDirKey[0])) { return pcDirKey; }
  return g_stDisp.bSidecarShowing ? g_stDisp.acShowingName : "";
}

static const char *af__disp_active_mode(void)
{
  if (af__disp_direct_is_streaming()) { return "direct"; }
  return g_stDisp.bSidecarShowing ? "sidecar" : "idle";
}

static void af__disp_start_destroy(dm_in uint64 u64Handle, dm_in bool_t bDestroyAll);
static void af__disp_start_create(void);
static void af__disp_reconcile(void);

static void af__disp_release_drain(void)
{
  if (g_stDisp.iDrainHold > 0)
  {
    int iH = g_stDisp.iDrainHold;
    g_stDisp.iDrainHold = 0;
    dm_drain_release(iH);
  }
}

void af__disp_mod_check_drain(void)
{
  if (!g_stDisp.bDraining) { return; }
  if (g_stDisp.bVdCreateInflight || g_stDisp.bVdDestroyInflight || g_stDisp.bScaleBusy || g_stDisp.bLayoutBusy) { return; }
  if (0u != g_stDisp.u64VdHandle) { af__disp_start_destroy(g_stDisp.u64VdHandle, DM_TRUE); return; }
  if (af__disp_layout_has_save()) { return; }
  af__disp_release_drain();
}

static void af__disp_publish_source(uint32 source)
{
  af_ev_display_st stEv;
  if (g_stDisp.bDraining || (af__disp_direct_is_streaming() && (0u == source) &&
                             (g_stDisp.bVdCreateInflight || g_stDisp.bVdDestroyInflight ||
                              g_stDisp.bLayoutBusy || g_stDisp.bScaleBusy ||
                              af__disp_direct_is_waiting())))
  { return; }
  memset(&stEv, 0, sizeof(stEv));
  stEv.u32PhysCount = g_stDisp.u32PhysCount; stEv.eVdState = g_stDisp.eVdState;
  stEv.bHasVd = (0u != g_stDisp.u64VdHandle) ? DM_TRUE : DM_FALSE;
  stEv.u32VdDispId = g_stDisp.u32VdDispId; stEv.bHasScDisp = g_stDisp.bHasScDisp;
  stEv.u32VdW = g_stDisp.u32VdW; stEv.u32VdH = g_stDisp.u32VdH;
  stEv.i32VdX = g_stDisp.i32VdX; stEv.i32VdY = g_stDisp.i32VdY;
  stEv.u32LayoutGen = g_stDisp.u32LayoutGen; stEv.u32DirectSourceId = source;
  stEv.u64EmitNs = dm_hrtime(); g_stDisp.u32PublishedSource = source;
  (void)dm_event_publish(AF_EV_DISPLAY_CHANGED, &stEv, (uint32)sizeof(stEv));
  g_stDisp.bEvPublishedOnce = DM_TRUE;
}

static uint32 af__disp_eval_source(dm_in const af_disp_info_st *pastOnline, dm_in uint32 u32Cnt)
{
  uint32 u32Src = af__disp_direct_is_streaming()
                      ? af_mode_direct_source(pastOnline, u32Cnt, g_stDisp.u32VdDispId)
                      : 0u;
  if (af__disp_direct_is_streaming() && (0u == u32Src) &&
      (g_stDisp.bVdCreateInflight || g_stDisp.bVdDestroyInflight || g_stDisp.bLayoutBusy ||
       g_stDisp.bScaleBusy || af__disp_direct_is_waiting()))
  {
    return g_stDisp.u32PublishedSource;
  }
  return u32Src;
}

static void af__disp_publish_changed(void) { af__disp_publish_source(af__disp_direct_read_source()); }

/* ============================ 主线程异步任务与跨文件桥接 ============================ */

const af_display_ops_st *af__disp_mod_ops(void) { return af__disp_ops(); }
bool_t af__disp_mod_is_draining(void) { return g_stDisp.bDraining; }
uint32 af__disp_mod_vd_id(void) { return g_stDisp.u32VdDispId; }
uint64 af__disp_mod_vd_handle(void) { return g_stDisp.u64VdHandle; }
void af__disp_mod_set_vd_id(dm_in uint32 u32VdId) { g_stDisp.u32VdDispId = u32VdId; }
bool_t af__disp_mod_is_scale_busy(void) { return g_stDisp.bScaleBusy; }
const char *af__disp_mod_actual_scale(void) { return g_stDisp.acActualScale; }
void af__disp_mod_clear_follow_esc(void) { g_stDisp.u64FollowEscMs = 0u; }
void af__disp_mod_start_create(void) { af__disp_start_create(); }
void af__disp_mod_start_destroy(dm_in uint64 u64Handle, dm_in bool_t bDestroyAll) { af__disp_start_destroy(u64Handle, bDestroyAll); }
void af__disp_mod_publish_source(dm_in uint32 u32Source) { af__disp_publish_source(u32Source); }
void af__disp_mod_reconcile(void) { af__disp_reconcile(); }

void af__disp_mod_apply_phys_snap(dm_in uint32 u32PhysCnt, dm_in uint32 u32DispId,
                                  dm_in uint32 u32W, dm_in uint32 u32H)
{
  bool_t bChg = ((!g_stDisp.bEvPublishedOnce) || (u32PhysCnt != g_stDisp.u32PhysCount) ||
                 (u32DispId != g_stDisp.u32VdDispId) || (u32W != g_stDisp.u32VdW) ||
                 (u32H != g_stDisp.u32VdH)) ? DM_TRUE : DM_FALSE;
  g_stDisp.u32PhysCount = u32PhysCnt; g_stDisp.u32VdDispId = u32DispId;
  g_stDisp.u32VdW = u32W; g_stDisp.u32VdH = u32H;
  if (bChg) { af__disp_publish_changed(); }
}

bool_t af__disp_mod_has_inflight_jobs(void)
{
  return (g_stDisp.bVdCreateInflight || g_stDisp.bVdDestroyInflight || g_stDisp.bScaleBusy ||
          g_stDisp.bLayoutBusy) ? DM_TRUE : DM_FALSE;
}

void af__disp_mod_arm_sc_mirror_guard(void)
{
  const af_display_ops_st *pstOps = af__disp_ops();
  if (g_stDisp.bHoldSet && (pstOps->pfNowMs() < g_stDisp.u64HoldUntilMs))
  {
    af_disp_info_st astPre[AF_DISP_MAX];
    af_phys_guard_arm_sc_mirror(&g_stDisp.stGuard, astPre, pstOps->pfDispOnline(astPre, AF_DISP_MAX),
                                g_stDisp.u32VdDispId, pstOps->pfNowMs());
  }
}

void af__disp_mod_sync_vd_geom(dm_in const af_disp_info_st *pastOnline, dm_in uint32 u32Cnt)
{
  uint32 i = 0u;
  for (i = 0u; (0u != g_stDisp.u32VdDispId) && (i < u32Cnt); i++)
  {
    if (pastOnline[i].u32Id == g_stDisp.u32VdDispId)
    {
      g_stDisp.i32VdX = pastOnline[i].i32X; g_stDisp.i32VdY = pastOnline[i].i32Y;
      if (pastOnline[i].bHasCur) { g_stDisp.u32VdW = pastOnline[i].stCur.u32W; g_stDisp.u32VdH = pastOnline[i].stCur.u32H; }
      if (g_stDisp.bSidecarShowing || af__disp_direct_is_streaming())
      { af__disp_algo_sync_scale(&pastOnline[i], af__disp_active_key(), g_stDisp.acActualScale, sizeof(g_stDisp.acActualScale)); }
      else { g_stDisp.acActualScale[0] = '\0'; }
      return;
    }
  }
}

bool_t af__disp_mod_is_busy(dm_out bool_t *pbDraining)
{
  if (NULL != pbDraining) { *pbDraining = g_stDisp.bDraining; }
  return (g_stDisp.bDraining || g_stDisp.bScaleBusy || g_stDisp.bVdCreateInflight ||
          g_stDisp.bVdDestroyInflight || g_stDisp.bLayoutBusy || af__disp_direct_is_waiting())
             ? DM_TRUE
             : DM_FALSE;
}

int af__disp_mod_submit_layout(dm_in const af_plat_disp_origin_st *pastOrigins, dm_in uint32 u32Count,
                               dm_in const af_mode_topology_st *before)
{
  const af_display_ops_st *pstOps = af__disp_ops();
  af__disp_layout_job_st *pstJob = (af__disp_layout_job_st *)dm_calloc_tag(1u, sizeof(*pstJob), AF_DISP_MEMTAG);
  if (NULL == pstJob) { return DM_ALLOC; }
  pstJob->pfDispApplyLayout = pstOps->pfDispApplyLayout;
  pstJob->pfDispOnline = pstOps->pfDispOnline;
  if (before) { pstJob->before = *before; }
  pstJob->u32Count = u32Count;
  memcpy(pstJob->astOrigins, pastOrigins, (size_t)u32Count * sizeof(pastOrigins[0]));
  g_stDisp.bLayoutBusy = DM_TRUE;
  pstOps->pfRunOnMain(af__disp_main_layout_job, pstJob);
  return DM_SUCCESS;
}

void af__disp_mod_get_env(dm_out uint32 *pu32VdId, dm_out const char **ppcKey,
                          dm_out const char **ppcMode, dm_out const af_display_ops_st **ppstOps)
{
  *pu32VdId = g_stDisp.u32VdDispId;
  *ppcKey = af__disp_active_key();
  *ppcMode = af__disp_active_mode();
  *ppstOps = af__disp_ops();
}

void af__disp_mod_after_layout(dm_in bool_t bArmGuard, dm_in bool_t bPublish, dm_in int32 i32VdX,
                               dm_in int32 i32VdY, dm_in uint32 u32Gen)
{
  if (bArmGuard) { af_phys_guard_arm_restore(&g_stDisp.stGuard); }
  if (0u != g_stDisp.u32VdDispId) { g_stDisp.i32VdX = i32VdX; g_stDisp.i32VdY = i32VdY; }
  g_stDisp.u32LayoutGen = u32Gen;
  if (bPublish) { af__disp_publish_changed(); }
}

void af__disp_mod_clear_sc_mirror_guard(void) { af_phys_guard_clear_sc_mirror(&g_stDisp.stGuard); }

static void af__disp_start_create(void)
{
  const af_display_ops_st *pstOps = af__disp_ops();
  const af_config_st *pstCfg = af_store_cfg();
  af_scale_preset_st astP[AF_SCALE_COUNT];
  af__disp_create_job_st *pstJob = NULL;
  const char *pcName = af__disp_active_key();
  const char *pcWant = af_disp_store_target_scale(pcName);

  if (af__disp_mod_is_busy(NULL) || (!af__disp_vd_backoff_ctl(1, 0, pstOps->pfNowMs()))) { return; }
  pstJob = (af__disp_create_job_st *)dm_calloc_tag(1u, sizeof(*pstJob), AF_DISP_MEMTAG);
  if (NULL == pstJob) { af__disp_fire_direct_cb(DM_ALLOC); return; }
  af_disp_store_resolve_presets(pcName, astP);
  pstJob->pfVdCreate = pstOps->pfVdCreate;
  pstJob->u32Serial = (1u == g_stDisp.u32VdSerial) ? 2u : 1u;
  pstJob->u32Count = af_vd_build_modes(astP, pcWant, pstCfg->aau32Extra, pstCfg->u32ExtraCnt, 0u,
                                       pstJob->astModes, AF_VD_MODES_MAX, &pstJob->u32MaxPw, &pstJob->u32MaxPh);
  if (0u == pstJob->u32Count) { dm_free_tag(pstJob); af__disp_fire_direct_cb(DM_FAILD); return; }
  g_stDisp.bVdCreateInflight = DM_TRUE;
  pstOps->pfRunOnMain(af__disp_main_create_job, pstJob);
}

static void af__disp_start_destroy(dm_in uint64 u64Handle, dm_in bool_t bDestroyAll)
{
  const af_display_ops_st *pstOps = af__disp_ops();
  af__disp_destroy_job_st *pstJob = NULL;
  if (g_stDisp.bVdDestroyInflight || g_stDisp.bScaleBusy || g_stDisp.bLayoutBusy) { return; }
  pstJob = (af__disp_destroy_job_st *)dm_calloc_tag(1u, sizeof(*pstJob), AF_DISP_MEMTAG);
  if (NULL == pstJob) { af__disp_release_drain(); return; }
  pstJob->pfVdDestroy = pstOps->pfVdDestroy; pstJob->pfVdDestroyAll = pstOps->pfVdDestroyAll;
  pstJob->u64Handle = u64Handle; pstJob->bDestroyAll = bDestroyAll;
  g_stDisp.bVdDestroyInflight = DM_TRUE;
  pstOps->pfRunOnMain(af__disp_main_destroy_job, pstJob);
}

/* ============================ 核心纠偏 ============================ */

static void af__disp_follow_vd(dm_in const af_disp_info_st *pstVdInfo, dm_in const char *pcKey)
{
  const af_display_ops_st *pstOps = af__disp_ops();
  af_disp_mode_st astVdModes[AF_DISP_MODES_MAX], stTarget;
  af_scale_preset_st astP[AF_SCALE_COUNT];
  af_follow_res_et eEval = AF_FOLLOW_OK;
  uint32 u32MCnt = 0u;
  const char *pcWant = NULL;
  int iSetRet = DM_SUCCESS;

  if ((0u == g_stDisp.u32VdDispId) || (NULL == pstVdInfo) || (NULL == pcKey) || ('\0' == pcKey[0])) { return; }
  u32MCnt = pstOps->pfDispModes(g_stDisp.u32VdDispId, astVdModes, AF_DISP_MODES_MAX);
  pcWant = af_disp_store_target_scale(pcKey);
  af_disp_store_resolve_presets(pcKey, astP);
  eEval = af_disp_follow_eval(&pstVdInfo->stCur, pstVdInfo->bHasCur, astVdModes, u32MCnt, astP, pcWant, &stTarget);
  if (AF_FOLLOW_OK == eEval) { g_stDisp.u64FollowEscMs = 0u; return; }
  if (AF_FOLLOW_SWITCH == eEval)
  {
    iSetRet = pstOps->pfDispSetMode(g_stDisp.u32VdDispId, &stTarget, DM_TRUE);
    if (DM_SUCCESS == iSetRet)
    {
      g_stDisp.u32VdW = stTarget.u32W; g_stDisp.u32VdH = stTarget.u32H;
      g_stDisp.u64FollowEscMs = 0u;
      af__disp_publish_changed();
      return;
    }
  }
  if (pstOps->pfNowMs() >= g_stDisp.u64FollowEscMs)
  {
    g_stDisp.u64FollowEscMs = pstOps->pfNowMs() + AF_FOLLOW_ESC_COOLDOWN_MS;
    DM_LOG_WARN("follow escalate eval=%d rc=%d vd=%u want=%s", (int)eEval, iSetRet, g_stDisp.u32VdDispId, pcWant);
    (void)af_display_set_scale(pcKey, pcWant);
  }
}

static void af__disp_handle_ipad_vd(dm_in const af_disp_info_st *pstVdInfo,
                                    dm_in const af_disp_info_st *pstScInfo)
{
  const af_display_ops_st *pstOps = af__disp_ops();
  const af_config_st *pstCfg = af_store_cfg();

  if (0u == g_stDisp.u32VdDispId) { return; }
  if (NULL != pstScInfo)
  {
    if (pstCfg->bMirror && (pstScInfo->u32MirrorOf != g_stDisp.u32VdDispId))
    {
      af_disp_info_st astPre[AF_DISP_MAX];
      uint32 u32PreCnt = pstOps->pfDispOnline(astPre, AF_DISP_MAX);
      af_phys_guard_arm_sc_mirror(&g_stDisp.stGuard, astPre, u32PreCnt, g_stDisp.u32VdDispId, pstOps->pfNowMs());
      int iMir = pstOps->pfDispMirror(pstScInfo->u32Id, g_stDisp.u32VdDispId);
      if (DM_SUCCESS != iMir) { DM_LOG_WARN("sidecar mirror(%u->%u) failed rc=%d", pstScInfo->u32Id, g_stDisp.u32VdDispId, iMir); }
    }
    if (g_stDisp.bSidecarShowing && ('\0' != g_stDisp.acShowingName[0]) &&
        ((!g_stDisp.bCalibrated) || (0 != strcmp(g_stDisp.acCalibratedName, g_stDisp.acShowingName))))
    {
      af_disp_mode_st astScModes[AF_DISP_MODES_MAX];
      af_scale_preset_st astCal[AF_SCALE_COUNT];
      uint32 u32PxW = 0u, u32PxH = 0u, u32Cnt = pstOps->pfDispModes(pstScInfo->u32Id, astScModes, AF_DISP_MODES_MAX);
      af_disp_store_ipad_pixels(g_stDisp.acShowingName, &u32PxW, &u32PxH);
      if (af_disp_from_sidecar(u32PxW, u32PxH, astScModes, u32Cnt, astCal)) { af_disp_store_save_sizes(g_stDisp.acShowingName, astCal); }
      g_stDisp.bCalibrated = DM_TRUE;
      snprintf(g_stDisp.acCalibratedName, sizeof(g_stDisp.acCalibratedName), "%s", g_stDisp.acShowingName);
    }
  }
  if ((NULL != pstScInfo) && g_stDisp.bSidecarShowing) { af__disp_follow_vd(pstVdInfo, g_stDisp.acShowingName); }
}

static void af__disp_handle_desk_and_ipad(dm_in const af_disp_info_st *pstVdInfo,
                                          dm_in const af_disp_info_st *pstScInfo,
                                          dm_in bool_t bHold, dm_in uint64 u64Now)
{
  const af_display_ops_st *pstOps = af__disp_ops();
  if (AF_VD_HEADLESS_DESK == g_stDisp.eVdState)
  {
    af_disp_mode_st stRestore;
    if (bHold || (NULL != pstScInfo) || ((NULL != pstVdInfo) && (0u != pstVdInfo->u32MirrorOf))) { return; }
    if ((NULL != pstVdInfo) && pstVdInfo->bHasCur)
    {
      af_desk_act_et eAct = af_desk_step(&g_stDisp.stDesk, &pstVdInfo->stCur, u64Now, &stRestore);
      if (AF_DESK_REMEMBER == eAct)
      {
        af_state_st *pstS = af_store_state_mut();
        pstS->bHasDeskMode = DM_TRUE;
        pstS->au32DeskMode[0] = pstVdInfo->stCur.u32W; pstS->au32DeskMode[1] = pstVdInfo->stCur.u32H;
        pstS->au32DeskMode[2] = pstVdInfo->stCur.u32Pw; pstS->au32DeskMode[3] = pstVdInfo->stCur.u32Ph;
        (void)af_store_save_async(NULL, NULL);
      }
      else if (AF_DESK_RESTORE == eAct) { (void)pstOps->pfDispSetMode(g_stDisp.u32VdDispId, &stRestore, DM_TRUE); }
    }
    return;
  }
  if (AF_VD_DIRECT_STREAM == g_stDisp.eVdState) { af__disp_follow_vd(pstVdInfo, af__disp_direct_key()); return; }
  af__disp_handle_ipad_vd(pstVdInfo, pstScInfo);
}

static void af__disp_reconcile_plan(dm_in const af_disp_info_st *pstVdInfo,
                                    dm_in const af_disp_info_st *pstScInfo,
                                    dm_in bool_t bWantVd, dm_in bool_t bHold, dm_in uint64 u64Now)
{
  bool_t bHasVd = (0u != g_stDisp.u64VdHandle) ? DM_TRUE : DM_FALSE;
  if (g_stDisp.bLayoutBusy || af__disp_direct_is_waiting()) { return; }
  if (pstVdInfo && af__disp_mode_active() && (pstVdInfo->u32MirrorOf || pstVdInfo->bInMirrorSet)) { bHold = DM_TRUE; }
  switch (af_vd_plan_step(&g_stDisp.stPlan, bWantVd, bHasVd, bHold, u64Now))
  {
    case AF_VD_PLAN_CREATE: af__disp_start_create(); break;
    case AF_VD_PLAN_DESTROY: af__disp_start_destroy(g_stDisp.u64VdHandle, DM_FALSE); break;
    case AF_VD_PLAN_KEEP:
      if (!g_stDisp.bScaleBusy && !g_stDisp.bLayoutBusy && !af__disp_mode_active() &&
          (!pstVdInfo || !pstVdInfo->u32MirrorOf))
      { af__disp_handle_desk_and_ipad(pstVdInfo, pstScInfo, bHold, u64Now); }
      break;
    default: break;
  }
}

static void af__disp_reconcile(void)
{
  const af_display_ops_st *pstOps = af__disp_ops();
  const af_config_st *pstCfg = af_store_cfg();
  const af_state_st *pstSt = af_store_state();
  af_disp_info_st astOnline[AF_DISP_MAX];
  af_vd_eval_in_st stIn;
  uint32 u32OnlineCnt = 0u, u32PrevPhys = g_stDisp.u32PhysCount, u32PrevVdId = g_stDisp.u32VdDispId;
  uint32 u32PrevW = g_stDisp.u32VdW, u32PrevH = g_stDisp.u32VdH, i = 0u, source = 0u;
  int32 i32PrevX = g_stDisp.i32VdX, i32PrevY = g_stDisp.i32VdY;
  uint64 u64Now = pstOps->pfNowMs();
  af_vd_state_et ePrevState = g_stDisp.eVdState;
  bool_t bPrevScDisp = g_stDisp.bHasScDisp, bWantVd = DM_FALSE, bGuard = DM_FALSE, bTopoChg = DM_FALSE;
  bool_t bHasVd = (0u != g_stDisp.u64VdHandle) ? DM_TRUE : DM_FALSE;
  bool_t bHold = g_stDisp.bHoldSet && (u64Now < g_stDisp.u64HoldUntilMs);
  bool_t bStable2s = g_stDisp.bSidecarShowing && g_stDisp.bHasSidecarSince &&
                     (u64Now >= g_stDisp.u64SidecarSinceMs) && ((u64Now - g_stDisp.u64SidecarSinceMs) >= AF_VD_STABLE_MS);
  bool_t bDirect = af__disp_direct_is_streaming();
  bool_t bHasVdCap = (af_plat_has_virtual_display() || (pstOps->pfVdCreate != af_plat_vd_create)) ? DM_TRUE : DM_FALSE;
  const af_disp_info_st *pstVdInfo = NULL, *pstScInfo = NULL;

  if (g_stDisp.bDraining) { return; }
  if (af__disp_direct_is_waiting()) { (void)af__disp_direct_poll_wait(); return; }
  if (!bHasVdCap) { af__disp_direct_reconcile_phys(); return; }
  if (af__disp_direct_is_phys_fallback() && (!af__disp_direct_check_phys_loss())) { af__disp_direct_reconcile_phys(); return; }
  u32OnlineCnt = pstOps->pfDispOnline(astOnline, AF_DISP_MAX);
  if (af_phys_guard_fix_sc_mirror(&g_stDisp.stGuard, astOnline, u32OnlineCnt, g_stDisp.u32VdDispId, pstOps)) { u32OnlineCnt = pstOps->pfDispOnline(astOnline, AF_DISP_MAX); }
  g_stDisp.u32PhysCount = af_phys_guard_update(&g_stDisp.stGuard, astOnline, u32OnlineCnt, g_stDisp.u32VdDispId, u64Now);
  for (i = 0u; i < u32OnlineCnt; i++)
  {
    bool_t bOurs = (0u != g_stDisp.u32VdDispId) && (astOnline[i].u32Id == g_stDisp.u32VdDispId);
    af_disp_kind_et eK = af_disp_classify(bOurs, astOnline[i].u32Vendor, astOnline[i].u32Model);
    if (AF_DISP_OURS == eK) { pstVdInfo = &astOnline[i]; }
    else if (AF_DISP_SIDECAR == eK) { pstScInfo = &astOnline[i]; }
  }
  g_stDisp.bHasScDisp = (NULL != pstScInfo) ? DM_TRUE : DM_FALSE;
  if (bPrevScDisp && (!g_stDisp.bHasScDisp)) { af_phys_guard_arm_restore(&g_stDisp.stGuard); }
  if (NULL != pstVdInfo)
  {
    g_stDisp.i32VdX = pstVdInfo->i32X; g_stDisp.i32VdY = pstVdInfo->i32Y;
    if (pstVdInfo->bHasCur) { g_stDisp.u32VdW = pstVdInfo->stCur.u32W; g_stDisp.u32VdH = pstVdInfo->stCur.u32H; }
  }
  else if (0u == g_stDisp.u32VdDispId) { g_stDisp.u32VdW = 0u; g_stDisp.u32VdH = 0u; g_stDisp.i32VdX = 0; g_stDisp.i32VdY = 0; }
  if (g_stDisp.bSidecarShowing || bDirect)
  { af__disp_algo_sync_scale(pstVdInfo, af__disp_active_key(), g_stDisp.acActualScale, sizeof(g_stDisp.acActualScale)); }
  else { g_stDisp.acActualScale[0] = '\0'; }
  stIn = (af_vd_eval_in_st){g_stDisp.u32PhysCount, g_stDisp.bSidecarShowing, bStable2s, pstSt->bAntiUnplug, pstCfg->bMirror, bHold, bHasVd, bDirect};
  g_stDisp.eVdState = af__disp_vd_eval_for_mod(&stIn, (pstOps->pfVdCreate == af_plat_vd_create) ? DM_TRUE : DM_FALSE, &bWantVd);
  bGuard = af_phys_guard_is_active(&g_stDisp.stGuard, u64Now);
  bTopoChg = af__disp_layout_reconcile(astOnline, u32OnlineCnt, bGuard, af_phys_guard_has_pending_restore(&g_stDisp.stGuard), &g_stDisp.u32LayoutGen);
  source = af__disp_eval_source(astOnline, u32OnlineCnt);
  if ((!g_stDisp.bEvPublishedOnce) || bTopoChg || (source != g_stDisp.u32PublishedSource) || (u32PrevPhys != g_stDisp.u32PhysCount) ||
      (ePrevState != g_stDisp.eVdState) || (u32PrevVdId != g_stDisp.u32VdDispId) || (bPrevScDisp != g_stDisp.bHasScDisp) ||
      (u32PrevW != g_stDisp.u32VdW) || (u32PrevH != g_stDisp.u32VdH) || (i32PrevX != g_stDisp.i32VdX) || (i32PrevY != g_stDisp.i32VdY))
  {
    if ((AF_VD_HEADLESS_DESK == g_stDisp.eVdState) && (AF_VD_HEADLESS_DESK != ePrevState)) { af_desk_on_enter_desk(&g_stDisp.stDesk); }
    else if ((AF_VD_HEADLESS_IPAD == g_stDisp.eVdState) || (AF_VD_DIRECT_STREAM == g_stDisp.eVdState)) { af_desk_on_ipad(&g_stDisp.stDesk); }
    af__disp_publish_source(source);
  }
  if (bGuard && (!bDirect)) { return; }
  if ((!bGuard) && (!g_stDisp.bLayoutBusy) && (!af__disp_mode_active()) &&
      af_phys_guard_recover(&g_stDisp.stGuard, astOnline, u32OnlineCnt, g_stDisp.u32VdDispId, u64Now, pstOps))
  { (void)af_store_save_async(NULL, NULL); }
  af__disp_reconcile_plan(pstVdInfo, pstScInfo, bWantVd, bHold, u64Now);
}

/* ============================ DM 回调与生命周期 ============================ */

static void af__disp_done_create(dm_in const af__disp_main_done_st *pstDone)
{
  g_stDisp.bVdCreateInflight = DM_FALSE;
  (void)af__disp_vd_backoff_ctl(2, pstDone->iStatus, af__disp_ops()->pfNowMs());
  if (DM_SUCCESS == pstDone->iStatus)
  {
    g_stDisp.u32VdSerial = pstDone->u32Serial; g_stDisp.u32VdDispId = pstDone->u32DispId; g_stDisp.u64VdHandle = pstDone->u64Handle;
    af_desk_on_vd_rebuilt(&g_stDisp.stDesk);
  }
  if (g_stDisp.bDraining) { af__disp_mod_check_drain(); return; }
  if (af__disp_direct_is_streaming() && (af__disp_direct_has_cb() || (DM_SUCCESS == pstDone->iStatus)))
  {
    af__disp_direct_on_vd_done(pstDone->iStatus);
    return;
  }
  af__disp_publish_changed();
}

static void af__disp_done_destroy(void)
{
  g_stDisp.bVdDestroyInflight = DM_FALSE;
  if (!af__disp_direct_is_phys_fallback()) { g_stDisp.u32VdDispId = 0u; }
  g_stDisp.u64VdHandle = 0u; g_stDisp.u32VdW = 0u; g_stDisp.u32VdH = 0u; g_stDisp.i32VdX = 0; g_stDisp.i32VdY = 0;
  if (g_stDisp.bDraining) { af__disp_mod_check_drain(); return; }
  af_phys_guard_arm_restore(&g_stDisp.stGuard);
  if (af__disp_direct_is_mirror_phys()) { af__disp_layout_refresh_live(NULL); }
  af__disp_publish_changed();
  if (af__disp_direct_is_streaming() && af__disp_direct_has_cb()) { af__disp_start_create(); }
}

static void af__disp_done_scale(dm_in const af__disp_main_done_st *pstDone)
{
  uint32 u32OldVdId = g_stDisp.u32VdDispId;
  g_stDisp.bScaleBusy = DM_FALSE;
  g_stDisp.u32VdDispId = pstDone->u32DispId; g_stDisp.u64VdHandle = pstDone->u64Handle; g_stDisp.u32VdSerial = pstDone->u32Serial;
  snprintf(g_stDisp.acScaleError, sizeof(g_stDisp.acScaleError), "%s", pstDone->acErr);
  if (DM_SUCCESS == pstDone->iStatus)
  {
    af_scale_preset_st astP[AF_SCALE_COUNT];
    int iIdx = af_scale_key_index(pstDone->acKey);
    if (g_stDisp.bSidecarShowing || af__disp_direct_is_streaming())
    { snprintf(g_stDisp.acActualScale, sizeof(g_stDisp.acActualScale), "%s", pstDone->acKey); }
    af_disp_store_resolve_presets(pstDone->acSidecarName, astP);
    if ((iIdx >= 0) && (iIdx < (int)AF_SCALE_COUNT)) { g_stDisp.u32VdW = astP[iIdx].u32W; g_stDisp.u32VdH = astP[iIdx].u32H; }
    else { g_stDisp.u32VdW = 0u; g_stDisp.u32VdH = 0u; }
  }
  else { af_disp_store_save_scale(pstDone->acSidecarName, "default"); g_stDisp.u32VdW = 0u; g_stDisp.u32VdH = 0u; }
  if (g_stDisp.bDraining) { af__disp_mod_check_drain(); return; }
  if (af__disp_direct_is_streaming() && af__disp_direct_has_cb())
  {
    if ((0u != g_stDisp.u32VdDispId) && (0u != g_stDisp.u64VdHandle)) { af__disp_direct_on_vd_done(pstDone->iStatus); }
    else { af__disp_start_create(); }
    return;
  }
  if (af__disp_direct_is_streaming() && (DM_SUCCESS == pstDone->iStatus) &&
      (0u != g_stDisp.u32VdDispId) && (g_stDisp.u32VdDispId != u32OldVdId) &&
      (0u == af__disp_direct_read_source()))
  {
    af__disp_begin_vd_wait();
    return;
  }
  af__disp_publish_changed();
}

static int af__disp_on_main_done(void *pvArg)
{
  const dm_link_msg_st *pstMsg = (const dm_link_msg_st *)pvArg;
  af__disp_main_done_st stDone;

  if ((NULL == pstMsg) || (pstMsg->u32Len < sizeof(stDone)) || (NULL == pstMsg->pu8Data)) { return DM_SUCCESS; }
  memcpy(&stDone, pstMsg->pu8Data, sizeof(stDone));
  if (AF_DISP_OP_CREATE == stDone.eOp) { af__disp_done_create(&stDone); }
  else if (AF_DISP_OP_DESTROY == stDone.eOp) { af__disp_done_destroy(); }
  else if (AF_DISP_OP_SCALE == stDone.eOp) { af__disp_done_scale(&stDone); }
  else if (AF_DISP_OP_LAYOUT == stDone.eOp)
  {
    g_stDisp.bLayoutBusy = DM_FALSE;
    af__disp_layout_done(stDone.iStatus);
    if (af__disp_direct_has_cb() && (0u != g_stDisp.u64VdHandle)) { af__disp_direct_on_vd_done(DM_SUCCESS); }
  }
  return DM_SUCCESS;
}

static int af__disp_on_reconf(void *pvArg)
{
  const dm_link_msg_st *pstMsg = (const dm_link_msg_st *)pvArg;
  if (af__disp_direct_is_waiting())
  {
    (void)af__disp_direct_poll_wait();
    return DM_SUCCESS;
  }
  if ((NULL != pstMsg) && (AF_DISP_VD_WAIT_TAG == pstMsg->u64Tag)) { return DM_SUCCESS; }
  if ((NULL == pstMsg) || (AF_DISP_TIMER_TAG != pstMsg->u64Tag)) { (void)af__disp_vd_backoff_ctl(0, 0, 0u); }
  af__disp_reconcile();
  return DM_SUCCESS;
}

static int af__disp_on_sidecar_ev(void *pvArg)
{
  const dm_link_msg_st *pstMsg = (const dm_link_msg_st *)pvArg;
  af_ev_sidecar_st stEv;
  uint64 u64Now = af__disp_ops()->pfNowMs();

  if ((NULL == pstMsg) || (pstMsg->u32Len < sizeof(stEv)) || (NULL == pstMsg->pu8Data)) { return DM_SUCCESS; }
  memcpy(&stEv, pstMsg->pu8Data, sizeof(stEv));
  if (AF_SC_SHOWING == stEv.eCur)
  {
    if (!g_stDisp.bSidecarShowing) { g_stDisp.bHasSidecarSince = DM_TRUE; g_stDisp.u64SidecarSinceMs = u64Now; }
    g_stDisp.bSidecarShowing = DM_TRUE;
    snprintf(g_stDisp.acShowingName, sizeof(g_stDisp.acShowingName), "%s", stEv.acShowing);
  }
  else
  {
    if (g_stDisp.bSidecarShowing) { af_phys_guard_arm_restore(&g_stDisp.stGuard); }
    g_stDisp.bSidecarShowing = DM_FALSE; g_stDisp.bHasSidecarSince = DM_FALSE;
    g_stDisp.u64SidecarSinceMs = 0u; g_stDisp.acShowingName[0] = '\0'; g_stDisp.u64FollowEscMs = 0u;
  }
  af__disp_reconcile();
  return DM_SUCCESS;
}

static int af__disp_on_ready(void *pvArg)
{
  const af_state_st *pstS = af_store_state();
  const af_display_ops_st *pstOps = af__disp_ops();
  (void)pvArg;

  if (pstS->bHasDeskMode)
  {
    af_desk_load_saved(&g_stDisp.stDesk, pstS->au32DeskMode[0], pstS->au32DeskMode[1],
                       pstS->au32DeskMode[2], pstS->au32DeskMode[3]);
  }
  pstOps->pfDispWatchStart(AF_LINK_DISP_RECONF);
  (void)dm_timer_add(g_u32DispTickMs, g_u32DispTickMs, AF_LINK_DISP_RECONF, AF_DISP_TIMER_TAG, &g_stDisp.u32TimerId);
  af__disp_reconcile();
  return DM_SUCCESS;
}

static int af__disp_init(void)
{
  int iRc = DM_SUCCESS;
  memset(&g_stDisp, 0, sizeof(g_stDisp));
  af__disp_direct_reset();
  af_display_phys_reset();
  af_phys_guard_init(&g_stDisp.stGuard);
  af_desk_init(&g_stDisp.stDesk);
  dm_mem_tag_name(AF_DISP_MEMTAG, "af_display");
  iRc = dm_link_register_handler(AF_LINK_DISP_MAIN_DONE, af__disp_on_main_done, NULL, NULL);
  if (DM_SUCCESS != iRc) { return iRc; }
  iRc = dm_link_register_handler(AF_LINK_DISP_RECONF, af__disp_on_reconf, NULL, NULL);
  if (DM_SUCCESS != iRc) { return iRc; }
  iRc = af_phys_ui_register(&g_stDisp.stGuard);
  if (DM_SUCCESS != iRc) { return iRc; }
  iRc = af__disp_layout_init();
  if (DM_SUCCESS != iRc) { return iRc; }
  iRc = dm_event_subscribe(DM_EV_READY, af__disp_on_ready, NULL, NULL);
  if (DM_SUCCESS != iRc) { return iRc; }
  return dm_event_subscribe(AF_EV_SIDECAR_CHANGED, af__disp_on_sidecar_ev, NULL, NULL);
}

static void af__disp_drain(dm_io dm_drain_st *pstDrain)
{
  const af_display_ops_st *pstOps = af__disp_ops();
  bool_t bLaySave = DM_FALSE;

  g_stDisp.bDraining = DM_TRUE;
  af__disp_cancel_vd_wait();
  af__disp_fire_direct_cb(DM_SHUTTING_DOWN);
  bLaySave = af__disp_layout_drain();
  if (0u != g_stDisp.u32TimerId) { (void)dm_timer_cancel(g_stDisp.u32TimerId); g_stDisp.u32TimerId = 0u; }
  pstOps->pfDispWatchStop();
  if ((0u != g_stDisp.u64VdHandle) || g_stDisp.bVdCreateInflight || g_stDisp.bVdDestroyInflight ||
      g_stDisp.bScaleBusy || g_stDisp.bLayoutBusy || bLaySave)
  {
    g_stDisp.iDrainHold = dm_drain_hold(pstDrain);
    if ((!g_stDisp.bVdCreateInflight) && (!g_stDisp.bVdDestroyInflight) && (!g_stDisp.bScaleBusy) &&
        (!g_stDisp.bLayoutBusy) && (0u != g_stDisp.u64VdHandle))
    {
      af__disp_start_destroy(g_stDisp.u64VdHandle, DM_TRUE);
    }
  }
}

static void af__disp_fini(void)
{
  af__disp_layout_fini();
  (void)dm_event_unsubscribe(AF_EV_SIDECAR_CHANGED, af__disp_on_sidecar_ev);
  (void)dm_event_unsubscribe(DM_EV_READY, af__disp_on_ready);
  af__disp_direct_reset();
  memset(&g_stDisp, 0, sizeof(g_stDisp));
  af_display_phys_reset();
}

/* ============================ DM 线程公共 API ============================ */

void af_display_get_snap(dm_in const char *pcSidecarName, dm_out af_disp_snap_st *pstOut)
{
  if (NULL == pstOut) { return; }
  memset(pstOut, 0, sizeof(*pstOut));
  pstOut->eVdState = g_stDisp.eVdState; pstOut->u32PhysCount = g_stDisp.u32PhysCount;
  snprintf(pstOut->acActualScale, sizeof(pstOut->acActualScale), "%s", g_stDisp.acActualScale);
  af_disp_store_resolve_presets(pcSidecarName, pstOut->astScales);
  pstOut->bScaleBusy = g_stDisp.bScaleBusy;
  snprintf(pstOut->acScaleError, sizeof(pstOut->acScaleError), "%s", g_stDisp.acScaleError);
}

int af_display_set_scale(dm_in const char *pcSidecarName, dm_in const char *pcKey)
{
  const af_display_ops_st *pstOps = af__disp_ops();
  const af_config_st *pstCfg = af_store_cfg();
  af_disp_info_st astOnline[AF_DISP_MAX];
  af__disp_scale_job_st *pstJob = NULL;
  uint32 u32ScId = 0u, u32Cnt = 0u, i = 0u;
  bool_t bDirect = af__disp_direct_is_streaming();

  if (af_scale_key_index(pcKey) < 0) { return DM_INVALID; }
  if (g_stDisp.bDraining || g_stDisp.bScaleBusy || g_stDisp.bVdCreateInflight ||
      g_stDisp.bVdDestroyInflight || g_stDisp.bLayoutBusy || af__disp_direct_is_waiting())
  { return DM_BUSY; }
  if (af__disp_mode_active()) { return DM_BUSY; }
  af_disp_store_save_scale(pcSidecarName, pcKey);
  if (((!bDirect) && (!g_stDisp.bSidecarShowing)) ||
      ((!bDirect) && af_phys_guard_is_active(&g_stDisp.stGuard, pstOps->pfNowMs())) ||
      af__disp_direct_is_phys_fallback() || (0u == g_stDisp.u64VdHandle) || (0u == g_stDisp.u32VdDispId))
  { return DM_SUCCESS; }
  pstJob = (af__disp_scale_job_st *)dm_calloc_tag(1u, sizeof(*pstJob), AF_DISP_MEMTAG);
  if (NULL == pstJob) { return DM_ALLOC; }
  u32Cnt = pstOps->pfDispOnline(astOnline, AF_DISP_MAX);
  for (i = 0u; i < u32Cnt; i++)
  {
    if (AF_DISP_SIDECAR == af_disp_classify(DM_FALSE, astOnline[i].u32Vendor, astOnline[i].u32Model))
    {
      u32ScId = astOnline[i].u32Id; break;
    }
  }
  pstJob->stOps = *pstOps;
  af_disp_store_resolve_presets(pcSidecarName, pstJob->astP);
  snprintf(pstJob->acSidecarName, sizeof(pstJob->acSidecarName), "%s", (NULL != pcSidecarName) ? pcSidecarName : "");
  snprintf(pstJob->acKey, sizeof(pstJob->acKey), "%s", pcKey);
  pstJob->u32ExtraCnt = (pstCfg->u32ExtraCnt < 16u) ? pstCfg->u32ExtraCnt : 16u;
  if (pstJob->u32ExtraCnt > 0u) { memcpy(pstJob->aau32Extra, pstCfg->aau32Extra, pstJob->u32ExtraCnt * sizeof(pstJob->aau32Extra[0])); }
  pstJob->u32ScId = u32ScId; pstJob->bMirror = pstCfg->bMirror;
  pstJob->u32VdDispId = g_stDisp.u32VdDispId; pstJob->u64VdHandle = g_stDisp.u64VdHandle; pstJob->u32VdSerial = g_stDisp.u32VdSerial;
  g_stDisp.bScaleBusy = DM_TRUE; g_stDisp.acScaleError[0] = '\0';
  pstOps->pfRunOnMain(af__disp_main_scale_job, pstJob);
  return DM_SUCCESS;
}

uint32 af_display_get_vd_id(void) { return g_stDisp.u32VdDispId; }
bool_t af_display_has_sidecar_disp(void) { return g_stDisp.bHasScDisp; }
void af_display_set_anti_unplug(dm_in bool_t bEnable) { af_store_state_mut()->bAntiUnplug = bEnable ? DM_TRUE : DM_FALSE; (void)af_store_save_async(NULL, NULL); af__disp_reconcile(); }
void af_display_hold(dm_in uint64 u64UntilMs) { g_stDisp.bHoldSet = (0u != u64UntilMs) ? DM_TRUE : DM_FALSE; g_stDisp.u64HoldUntilMs = u64UntilMs; }
void af_display_reconcile_now(void) { af__disp_reconcile(); }

const dm_module_st g_stAfDisplayMod = {.u16ModID = AF_MOD_DISPLAY, .pcName = "af_display",
                                       .pfInit = af__disp_init,    .pfDrain = af__disp_drain,
                                       .pfFini = af__disp_fini,    .pastErrMap = NULL};

const dm_module_st *af_display_module(void) { return &g_stAfDisplayMod; }
