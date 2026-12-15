/**
 ******************************************************************************
 * @file    af_win_stream.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows 抓帧编码主循环、120Hz 节拍门控、150ms 静止补帧、事务提交与公开 af_plat 串流接口。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_stream"

#include "af_win_int.h"
#include <dm/module.h>
#include "af_direct_proto.h"
#include "af_modules.h"

#include <mfapi.h>
#include <process.h>
#include <roapi.h>
#include <timeapi.h>

#include <stdatomic.h>
#include <string.h>

#define AF_WIN_START_WAIT_MS       6000u
#define AF_WIN_ACCESS_RETRY_MS     250u
#define AF_WIN_TDR_RETRY_MS        300u
#define AF_WIN_TDR_MAX_FAILS       5u
#define AF_WIN_PHYS_MOUSE_GUARD_NS 180000000ULL

typedef struct af__win_stream_ctl
{
  af_plat_stream_cfg_st stCfg;
  HANDLE hThread; HANDLE hWakeEv; HANDLE hStopEv; HANDLE hStartEv;
  int iStartRc; bool_t bStartEff444; bool_t bStartEffNoCursor;
  _Atomic uint64 u64Gen; _Atomic bool_t bActive; _Atomic bool_t bStop; _Atomic bool_t bForceIdr;
  _Atomic uint32 u32PendingBps; _Atomic uint32 u32PendingDisp; _Atomic uint64 u64PendingRev;
  SRWLOCK stCbLock;
  af_plat_vid_stop_cb pfStopDone; void *pvStopUser;
  uint64 u64StopGen; uint64 u64DoneNotifiedGen;
} af__win_stream_ctl_st;

static af__win_stream_ctl_st g_stCtl = {.stCbLock = SRWLOCK_INIT};
static _Atomic int32 g_i32TimerRef = 0;
static _Atomic bool_t g_bForceWgc = DM_FALSE;
static _Atomic bool_t g_bForce420 = DM_FALSE;
static _Atomic bool_t g_bPauseCap = DM_FALSE;
static _Atomic uint64 g_u64WinRemoteInNs = 0u;
static _Atomic bool_t g_bWinHostCurVis = DM_FALSE;

/* ============================ 退避等待、事务提交与光标协同 ============================ */

bool_t af_win_stream_backoff_wait(dm_in HANDLE hStopEv, dm_in uint32 u32Ms)
{
  if (NULL == hStopEv)
  {
    Sleep(u32Ms);
    return DM_FALSE;
  }
  return (WAIT_OBJECT_0 == WaitForSingleObject(hStopEv, u32Ms)) ? DM_TRUE : DM_FALSE;
}

void af_win_stream_commit_encode_res(dm_io bool_t *pbDirty, dm_io _Atomic bool_t *pbForceIdr,
                                     dm_in bool_t bSentKey, dm_in int iSubmitRc)
{
  if (DM_SUCCESS != iSubmitRc) { return; }
  if (NULL != pbDirty) { *pbDirty = DM_FALSE; }
  if (bSentKey && (NULL != pbForceIdr)) { atomic_store(pbForceIdr, DM_FALSE); }
}

void af_plat_stream_note_remote_input(void)
{
  atomic_store(&g_u64WinRemoteInNs, dm_hrtime());
  if (atomic_exchange(&g_bWinHostCurVis, DM_FALSE))
  {
    AcquireSRWLockShared(&g_stCtl.stCbLock);
    if (NULL != g_stCtl.hWakeEv) { (void)SetEvent(g_stCtl.hWakeEv); }
    ReleaseSRWLockShared(&g_stCtl.stCbLock);
  }
}

bool_t af_win_stream_host_cur_visible(void)
{
  return atomic_load(&g_bWinHostCurVis) ? DM_TRUE : DM_FALSE;
}

bool_t af_win_stream_eval_cursor_step(dm_io af_win_pipe_st *pstP, dm_in int32 i32CurX,
                                      dm_in int32 i32CurY, dm_in uint64 u64NowNs,
                                      dm_out uint32 *pu32CurFlags)
{
  bool_t bDraw = DM_TRUE;
  bool_t bToggled = DM_FALSE;

  if (NULL == pstP) { return DM_FALSE; }
  if (pstP->stCap.bUseWgc) { bDraw = pstP->stCur.bEffNoCursor ? DM_FALSE : DM_TRUE; }
  else if (pstP->stCur.bNoCursor)
  {
    if (!pstP->stCur.bHasCurPt)
    {
      pstP->stCur.stLastCurPt.x = i32CurX;
      pstP->stCur.stLastCurPt.y = i32CurY;
      pstP->stCur.bHasCurPt = DM_TRUE;
    }
    else if ((i32CurX != pstP->stCur.stLastCurPt.x) || (i32CurY != pstP->stCur.stLastCurPt.y))
    {
      uint64 u64LastRem = atomic_load(&g_u64WinRemoteInNs);
      pstP->stCur.stLastCurPt.x = i32CurX;
      pstP->stCur.stLastCurPt.y = i32CurY;
      if ((u64NowNs >= u64LastRem) && ((u64NowNs - u64LastRem) > AF_WIN_PHYS_MOUSE_GUARD_NS))
      {
        atomic_store(&g_bWinHostCurVis, DM_TRUE);
        if (atomic_load(&g_u64WinRemoteInNs) != u64LastRem)
        {
          atomic_store(&g_bWinHostCurVis, DM_FALSE);
        }
      }
    }
    bDraw = atomic_load(&g_bWinHostCurVis) ? DM_TRUE : DM_FALSE;
  }
  if (NULL != pu32CurFlags)
  {
    *pu32CurFlags = AF_VFLAG_CURSOR_VALID | (bDraw ? 0u : AF_VFLAG_NO_CURSOR);
  }
  bToggled = (bDraw != pstP->stCur.bLastDrawCur) ? DM_TRUE : DM_FALSE;
  pstP->stCur.bLastDrawCur = bDraw;
  return bToggled;
}

bool_t af_win_stream_poll_cursor_now(dm_io af_win_pipe_st *pstP)
{
  POINT stPt;

  if ((NULL == pstP) || (!pstP->stCur.bNoCursor) || pstP->stCap.bUseWgc) { return DM_FALSE; }
  if (!GetCursorPos(&stPt)) { return DM_FALSE; }
  return af_win_stream_eval_cursor_step(pstP, (int32)stPt.x, (int32)stPt.y, dm_hrtime(), NULL);
}

static void af__pipe_sync_cursor(dm_io af_win_pipe_st *pstP)
{
  if (af_win_stream_poll_cursor_now(pstP) && (NULL != pstP->stCap.pstCapWk))
  {
    af_win_cap_worker_set_cursor_draw(pstP->stCap.pstCapWk, pstP->stCur.bLastDrawCur, DM_TRUE);
  }
}

void af_win_stream_set_force_wgc(dm_in bool_t bForce) { atomic_store(&g_bForceWgc, bForce); }
void af_win_stream_set_force_420(dm_in bool_t bForce) { atomic_store(&g_bForce420, bForce); }

void af_win_stream_set_pause_capture(dm_in bool_t bPause)
{
  atomic_store(&g_bPauseCap, bPause);
  if ((!bPause) && (NULL != g_stCtl.hWakeEv)) { (void)SetEvent(g_stCtl.hWakeEv); }
}

int32 af_win_stream_timer_refcount(void) { return atomic_load(&g_i32TimerRef); }

static void af__strm_timer_acquire(void)
{
  if (0 == atomic_fetch_add(&g_i32TimerRef, 1)) { (void)timeBeginPeriod(1u); }
}

static void af__strm_timer_release(void)
{
  int32 i32Prev = atomic_fetch_sub(&g_i32TimerRef, 1);

  if (1 == i32Prev) { (void)timeEndPeriod(1u); }
  else if (i32Prev <= 0) { atomic_store(&g_i32TimerRef, 0); }
}

/* ============================ 异步排空线程与管线初始化包装 ============================ */

static unsigned __stdcall af__win_drain_thread(void *pvArg)
{
  af_win_pipe_st *pstP = (af_win_pipe_st *)pvArg;
  HRESULT hrCo = CoInitializeEx(NULL, COINIT_MULTITHREADED);
  HANDLE ahWait[2] = {pstP->stEnc.hDrainStopEv, af_win_mf_out_event(pstP->stEnc.pstMf)};

  (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
  while ((WAIT_OBJECT_0 + 1u) == WaitForMultipleObjects(2u, ahWait, FALSE, INFINITE))
  {
    int iDr = af_win_mf_drain(pstP->stEnc.pstMf, g_stCtl.stCfg.pfOnFrame, g_stCtl.stCfg.u64Gen,
                              g_stCtl.stCfg.pvUser);
    if (iDr < 0)
    {
      DM_LOG_WARN("drain thread fatal rc=%d, waking main loop", iDr);
      if (NULL != g_stCtl.hWakeEv) { (void)SetEvent(g_stCtl.hWakeEv); }
      break;
    }
  }
  if (SUCCEEDED(hrCo)) { CoUninitialize(); }
  return 0u;
}

static int af__strm_init_pipe(dm_io af_win_pipe_st *pstP, dm_in uint32 u32DispId,
                              dm_in bool_t bRecomputeEnc)
{
  af_win_pipe_init_st stInit;

  memset(&stInit, 0, sizeof(stInit));
  stInit.u32DispId = u32DispId;
  stInit.pstCfg = &g_stCtl.stCfg;
  stInit.bRecomputeEnc = bRecomputeEnc;
  stInit.bForceWgc = atomic_load(&g_bForceWgc);
  stInit.bForce420 = atomic_load(&g_bForce420);
  stInit.pfDrainFn = af__win_drain_thread;
  stInit.hMainWakeEv = g_stCtl.hWakeEv;
  stInit.pbPauseCap = &g_bPauseCap;
  stInit.pu16OutEncW = &g_stCtl.stCfg.u16EncW;
  stInit.pu16OutEncH = &g_stCtl.stCfg.u16EncH;
  return af_win_pipe_init_all(pstP, &stInit);
}

/* ============================ 抓帧编码事务提交、节拍门控与分层恢复 ============================ */

static int af__pipe_submit_yuv(dm_io af_win_pipe_st *pstP, dm_in uint32 u32Slot,
                               dm_in bool_t bForceKey, dm_in uint32 u32ExtraFlags)
{
  uint64 u64CapUs = dm_hrtime() / 1000ULL;
  uint64 u64Gen = g_stCtl.stCfg.u64Gen;
  HANDLE hInEv = af_win_mf_in_event(pstP->stEnc.pstMf);
  bool_t bSync = (NULL == pstP->stEnc.hDrainTh) ? DM_TRUE : DM_FALSE;
  uint32 u32Try = 0u;
  int iRc = DM_BUSY;

  for (u32Try = 0u; u32Try < 5u; u32Try++)
  {
    if (bSync && (af_win_mf_drain(pstP->stEnc.pstMf, g_stCtl.stCfg.pfOnFrame, u64Gen,
                                  g_stCtl.stCfg.pvUser) < 0))
    {
      return DM_IO;
    }
    iRc = af_win_mf_submit(pstP->stEnc.pstMf, pstP->stEnc.apYuvTex[u32Slot], u64CapUs, bForceKey,
                           u32ExtraFlags);
    if (DM_BUSY != iRc) { break; }
    if (NULL != hInEv) { (void)WaitForSingleObject(hInEv, 8u); }
  }
  if ((DM_SUCCESS == iRc) && bSync &&
      (af_win_mf_drain(pstP->stEnc.pstMf, g_stCtl.stCfg.pfOnFrame, u64Gen, g_stCtl.stCfg.pvUser) <
       0))
  {
    return DM_IO;
  }
  return iRc;
}

static int af__pipe_try_encode(dm_io af_win_pipe_st *pstP, dm_in bool_t bFreshFrame)
{
  uint32 u32Slot = pstP->stEnc.u32YuvIdx;
  uint64 u64NowUs = dm_hrtime() / 1000ULL;
  uint64 u64MinUs = af_win_pipe_min_us(pstP);
  uint64 u64ElapsedUs = (pstP->stEnc.bHasYuv && (u64NowUs >= pstP->stPace.u64LastEncUs))
                            ? (u64NowUs - pstP->stPace.u64LastEncUs)
                            : u64MinUs;
  bool_t bWantIdr = atomic_load(&g_stCtl.bForceIdr);
  bool_t bTinyDirty = af_win_cap_worker_last_tiny_dirty(pstP->stCap.pstCapWk);
  bool_t bKeepSharp = af_win_stream_should_keep_sharp(pstP, bWantIdr, bTinyDirty);
  uint32 u32CurFlags = 0u;
  uint32 u32SubmitFlags = 0u;
  int iRc = DM_SUCCESS;

  if (!pstP->stPace.bDirtyPending) { return DM_SUCCESS; }
  if ((!bWantIdr) && pstP->stEnc.bHasYuv)
  {
    uint64 u64ThreshUs =
        bFreshFrame ? af_win_pipe_gate_us(pstP) : (u64MinUs + af_win_pipe_flush_delay_us(pstP));
    if (u64ElapsedUs < u64ThreshUs) { return DM_SUCCESS; }
  }
  if (!af_win_pipe_blt_yuv(pstP, u32Slot)) { return DM_BUSY; }
  u32CurFlags = AF_VFLAG_CURSOR_VALID |
                ((pstP->stCap.bUseWgc ? pstP->stCur.bEffNoCursor : (!pstP->stCur.bLastDrawCur))
                     ? AF_VFLAG_NO_CURSOR
                     : 0u);
  u32SubmitFlags = bKeepSharp ? (u32CurFlags | AF_WIN_MF_FLAG_KEEP_SHARP) : u32CurFlags;
  iRc = af__pipe_submit_yuv(pstP, u32Slot, bWantIdr, u32SubmitFlags);
  af_win_stream_commit_encode_res(&pstP->stPace.bDirtyPending, &g_stCtl.bForceIdr, bWantIdr, iRc);
  if (DM_SUCCESS != iRc) { return iRc; }
  pstP->stEnc.u32LastYuv = u32Slot;
  pstP->stEnc.u32YuvIdx = (u32Slot + 1u) % AF_WIN_YUV_RING;
  if ((!bFreshFrame) && pstP->stEnc.bHasYuv && (u64NowUs >= (pstP->stPace.u64LastEncUs + u64MinUs)) &&
      ((u64NowUs - (pstP->stPace.u64LastEncUs + u64MinUs)) < 4000ULL))
  {
    pstP->stPace.u64LastEncUs += u64MinUs;
  }
  else { pstP->stPace.u64LastEncUs = u64NowUs; }
  pstP->stEnc.bHasYuv = DM_TRUE;
  pstP->stCur.u32LastCurFlags = u32CurFlags;
  af_win_stream_on_encode_pace(pstP, bKeepSharp, bTinyDirty, bWantIdr, dm_hrtime() / 1000ULL);
  return DM_SUCCESS;
}

static void af__win_notify_source(dm_in uint32 u32DispId, dm_in uint64 u64Rev, dm_in int iStatus)
{
  af_rect_f_st stBounds;
  af_video_view_st stView;

  if (NULL == g_stCtl.stCfg.pfOnSource) { return; }
  if ((DM_SUCCESS == iStatus) && af_plat_disp_bounds(u32DispId, &stBounds) &&
      af_plat_video_view(u32DispId, &stBounds, g_stCtl.stCfg.u16EncW, g_stCtl.stCfg.u16EncH,
                         &stView))
  {
    g_stCtl.stCfg.pfOnSource(g_stCtl.stCfg.u64Gen, u64Rev, DM_SUCCESS, &stView,
                             g_stCtl.stCfg.pvUser);
    return;
  }
  g_stCtl.stCfg.pfOnSource(g_stCtl.stCfg.u64Gen, u64Rev,
                           (DM_SUCCESS == iStatus) ? DM_NOT_FOUND : iStatus, NULL,
                           g_stCtl.stCfg.pvUser);
}

static bool_t af__pipe_rebuild_all(dm_io af_win_pipe_st *pstP, dm_in bool_t bIsTdr)
{
  af_win_pipe_release_all(pstP);
  pstP->stCap.bLastTdr = bIsTdr;
  if (atomic_load(&g_stCtl.bStop)) { return DM_TRUE; }
  (void)af_win_stream_backoff_wait(g_stCtl.hStopEv,
                                   bIsTdr ? AF_WIN_TDR_RETRY_MS : AF_WIN_ACCESS_RETRY_MS);
  if (atomic_load(&g_stCtl.bStop) || (0u != atomic_load(&g_stCtl.u32PendingDisp)))
  {
    return DM_TRUE;
  }
  atomic_store(&g_stCtl.bForceIdr, DM_TRUE);
  if (DM_SUCCESS == af__strm_init_pipe(pstP, pstP->stCap.u32DispId, DM_TRUE))
  {
    pstP->stCap.u32TdrFails = 0u;
    pstP->stCap.stFsm.u32TdrFails = 0u;
    pstP->stCap.bLastTdr = DM_FALSE;
    af__win_notify_source(pstP->stCap.u32DispId, g_stCtl.stCfg.u64Revision, DM_SUCCESS);
    return DM_TRUE;
  }
  if (bIsTdr && (++pstP->stCap.u32TdrFails >= AF_WIN_TDR_MAX_FAILS)) { return DM_FALSE; }
  return DM_TRUE;
}

/* L-04: 保活编码器，仅重启纯净抓屏 Worker；仅尺寸变化/TDR 才升级全管线重建 */
static bool_t af__pipe_restart_worker_only(dm_io af_win_pipe_st *pstP, dm_in bool_t bDeskChg)
{
  af_win_cap_event_et eEv = AF_CAP_EV_NONE;
  uint32 u32Retries = pstP->stCap.u32WorkerRetryStreak;
  uint32 u32DelayMs = af_win_stream_retry_delay_ms(u32Retries);
  bool_t bEffDeskChg = (bDeskChg || pstP->stPace.bDeskChgPending) ? DM_TRUE : DM_FALSE;
  int iRc = DM_FAILD;

  if (bEffDeskChg)
  {
    af_win_stream_diag_note_desk_sw_start(pstP, dm_hrtime() / 1000ULL);
  }
  af_win_pipe_release_wgc(pstP);
  af_win_cap_worker_stop(pstP);
  if (atomic_load(&g_stCtl.bStop)) { return DM_TRUE; }
  (void)af_win_stream_backoff_wait(g_stCtl.hStopEv, u32DelayMs);
  if (atomic_load(&g_stCtl.bStop) || (0u != atomic_load(&g_stCtl.u32PendingDisp)))
  {
    return DM_TRUE;
  }
  atomic_store(&g_stCtl.bForceIdr, DM_TRUE);
  iRc = af_win_pipe_restart_cap_worker(pstP, &eEv);
  if (DM_SUCCESS == iRc)
  {
    if (bEffDeskChg && (NULL != pstP->stEnc.pstMf))
    {
      uint64 u64FlushT0 = dm_hrtime() / 1000ULL;
      int iFlushRc = af_win_mf_flush(pstP->stEnc.pstMf);
      uint64 u64FlushT1 = dm_hrtime() / 1000ULL;
      uint64 u64FlushMs =
          (u64FlushT1 >= u64FlushT0) ? ((u64FlushT1 - u64FlushT0) / 1000ULL) : 0ULL;
      af_win_stream_diag_on_desk_recovery(pstP, u32Retries, iFlushRc, u64FlushMs);
      if (DM_SUCCESS != iFlushRc)
      {
        DM_LOG_WARN("mf flush failed on desk switch, upgrading to full pipe rebuild");
        return af__pipe_rebuild_all(pstP, DM_FALSE);
      }
    }
    else if (bEffDeskChg)
    {
      atomic_fetch_add(&pstP->stDiag.u64DeskSwitches, 1ULL);
    }
    af_win_stream_on_worker_restarted(pstP, bEffDeskChg, dm_hrtime() / 1000ULL);
    return DM_TRUE;
  }
  pstP->stCap.u32WorkerRetryStreak++;
  if (bEffDeskChg) { pstP->stPace.bDeskChgPending = DM_TRUE; }
  if ((AF_CAP_EV_SIZE_CHG == eEv) || (AF_CAP_EV_WGC_FALLBACK == eEv))
  {
    return af__pipe_rebuild_all(pstP, DM_FALSE);
  }
  if (AF_CAP_EV_TDR == eEv)
  {
    af_win_cap_action_et eAct =
        af_win_cap_fsm_step(&pstP->stCap.stFsm, AF_CAP_EV_TDR, DXGI_ERROR_DEVICE_REMOVED, DM_FALSE);
    if (AF_CAP_ACT_FATAL_STOP == eAct) { return DM_FALSE; }
    return af__pipe_rebuild_all(pstP, DM_TRUE);
  }
  return DM_TRUE;
}

static bool_t af__pipe_apply_action(dm_io af_win_pipe_st *pstP, dm_in af_win_cap_action_et eAct,
                                    dm_in bool_t bIsTdr, dm_in bool_t bDeskChg)
{
  if (AF_CAP_ACT_CONTINUE == eAct) { return DM_TRUE; }
  if (AF_CAP_ACT_FATAL_STOP == eAct) { return DM_FALSE; }
  if (AF_CAP_ACT_RESTART_WORKER == eAct) { return af__pipe_restart_worker_only(pstP, bDeskChg); }
  return af__pipe_rebuild_all(pstP, bIsTdr);
}

static bool_t af__pipe_handle_mf_fatal(dm_io af_win_pipe_st *pstP)
{
  af_win_cap_action_et eAct =
      af_win_cap_fsm_step(&pstP->stCap.stFsm, AF_CAP_EV_MF_FATAL, E_FAIL, DM_FALSE);

  DM_LOG_WARN("mf encoder fatal detected, fsm action=%d", (int)eAct);
  return af__pipe_apply_action(pstP, eAct, DM_TRUE, DM_FALSE);
}

static bool_t af__pipe_handle_pending_ctrl(dm_io af_win_pipe_st *pstP)
{
  uint32 u32Bps = atomic_exchange(&g_stCtl.u32PendingBps, 0u);
  uint32 u32NewDisp = atomic_exchange(&g_stCtl.u32PendingDisp, 0u);

  if (0u != u32Bps)
  {
    pstP->stEnc.u32CurBps = u32Bps;
    af_win_mf_set_bitrate(pstP->stEnc.pstMf, u32Bps);
  }
  if (0u != u32NewDisp)
  {
    uint64 u64Rev = atomic_exchange(&g_stCtl.u64PendingRev, 0u);
    int iSwRc = DM_SUCCESS;
    if (0u == u64Rev) { u64Rev = g_stCtl.stCfg.u64Revision + 1u; }
    g_stCtl.stCfg.u64Revision = u64Rev;
    atomic_store(&g_stCtl.bForceIdr, DM_TRUE);
    iSwRc = af__strm_init_pipe(pstP, u32NewDisp, DM_TRUE);
    af__win_notify_source(u32NewDisp, u64Rev, iSwRc);
    if (DM_SUCCESS != iSwRc) { return DM_FALSE; }
  }
  return DM_TRUE;
}

static bool_t af__pipe_step_idle_idr(dm_io af_win_pipe_st *pstP)
{
  af_win_sharp_trigger_et eTrig = AF_WIN_SHARP_NONE;

  if ((!pstP->stPace.bDirtyPending) && pstP->stEnc.bHasYuv && (NULL != pstP->stEnc.pstMf) &&
      atomic_load(&g_stCtl.bForceIdr))
  {
    int iIdrRc =
        af__pipe_submit_yuv(pstP, pstP->stEnc.u32LastYuv, DM_TRUE, pstP->stCur.u32LastCurFlags);
    af_win_stream_commit_encode_res(NULL, &g_stCtl.bForceIdr, DM_TRUE, iIdrRc);
    if (DM_SUCCESS == iIdrRc)
    {
      af_win_stream_on_encode_pace(pstP, DM_FALSE, DM_FALSE, DM_TRUE, dm_hrtime() / 1000ULL);
    }
    else if (DM_IO == iIdrRc) { return af__pipe_handle_mf_fatal(pstP); }
  }
  if ((!pstP->stEnc.bHasYuv) || (NULL == pstP->stEnc.pstMf))
  {
    return DM_TRUE;
  }
  eTrig = af_win_stream_eval_sharp_trigger(
      pstP, dm_hrtime() / 1000ULL, af_win_cap_worker_last_tiny_dirty(pstP->stCap.pstCapWk));
  if (AF_WIN_SHARP_NONE != eTrig)
  {
    uint32 u32Slot = pstP->stEnc.u32LastYuv;
    bool_t bBounded = (AF_WIN_SHARP_BOUNDED == eTrig) ? DM_TRUE : DM_FALSE;
    bool_t bReblt = DM_FALSE;
    int iIdleRc = DM_BUSY;

    if ((pstP->stPace.bDeskSettlePending || bBounded) && (NULL != pstP->stEnc.pEncSharedTex))
    {
      uint32 u32Next = pstP->stEnc.u32YuvIdx;
      if (!af_win_pipe_blt_yuv(pstP, u32Next)) { return DM_TRUE; }
      u32Slot = u32Next;
      bReblt = DM_TRUE;
    }
    iIdleRc = af__pipe_submit_yuv(pstP, u32Slot, DM_TRUE,
                                  AF_VFLAG_IDLE_SHARP | pstP->stCur.u32LastCurFlags);
    if (DM_SUCCESS == iIdleRc)
    {
      uint64 u64DoneUs = dm_hrtime() / 1000ULL;
      if (bReblt)
      {
        pstP->stEnc.u32LastYuv = u32Slot;
        pstP->stEnc.u32YuvIdx = (u32Slot + 1u) % AF_WIN_YUV_RING;
      }
      if (bBounded)
      {
        pstP->stPace.bDirtyPending = DM_FALSE;
        pstP->stPace.u64LastEncUs = u64DoneUs;
      }
      af_win_stream_commit_sharp_ex(pstP, iIdleRc, bBounded, u64DoneUs);
    }
    else if (DM_IO == iIdleRc) { return af__pipe_handle_mf_fatal(pstP); }
  }
  return DM_TRUE;
}

static bool_t af__pipe_step_once(dm_io af_win_pipe_st *pstP)
{
  uint32 u32WaitMs = 16u;

  if (!af__pipe_handle_pending_ctrl(pstP)) { return DM_FALSE; }
  if ((NULL != pstP->stEnc.pstMf) && af_win_mf_is_fatal(pstP->stEnc.pstMf))
  {
    return af__pipe_handle_mf_fatal(pstP);
  }
  if ((NULL == pstP->stCap.pstCapWk) && (NULL == pstP->stCap.pstWgc))
  {
    return (NULL == pstP->stEnc.pstMf)
               ? af__pipe_rebuild_all(pstP, pstP->stCap.bLastTdr)
               : af__pipe_restart_worker_only(pstP, pstP->stPace.bDeskChgPending);
  }
  af__pipe_sync_cursor(pstP);
  if (pstP->stPace.bDirtyPending && (DM_IO == af__pipe_try_encode(pstP, DM_FALSE)))
  {
    return af__pipe_handle_mf_fatal(pstP);
  }
  if (!af__pipe_step_idle_idr(pstP)) { return DM_FALSE; }
  u32WaitMs = af_win_pipe_wait_ms(pstP);
  if (atomic_load(&g_bPauseCap))
  {
    if (NULL != g_stCtl.hWakeEv) { (void)WaitForSingleObject(g_stCtl.hWakeEv, u32WaitMs); }
  }
  else
  {
    af_win_cap_step_res_st stStep;
    af_win_cap_step(pstP, u32WaitMs, &stStep);
    if (stStep.bGotFrame)
    {
      pstP->stPace.bDirtyPending = DM_TRUE;
      if (DM_IO == af__pipe_try_encode(pstP, DM_TRUE)) { return af__pipe_handle_mf_fatal(pstP); }
    }
    if ((AF_CAP_ACT_CONTINUE != stStep.eAct) &&
        (!af__pipe_apply_action(pstP, stStep.eAct, stStep.bIsTdr, stStep.bDeskChg)))
    {
      return DM_FALSE;
    }
  }
  if ((NULL != pstP->stEnc.pstMf) && (NULL == pstP->stEnc.hDrainTh) &&
      (af_win_mf_drain(pstP->stEnc.pstMf, g_stCtl.stCfg.pfOnFrame, g_stCtl.stCfg.u64Gen,
                       g_stCtl.stCfg.pvUser) < 0))
  {
    return af__pipe_handle_mf_fatal(pstP);
  }
  return DM_TRUE;
}

bool_t af_win_stream_test_null_dupl_guard(void)
{
  af_win_pipe_st stEmpty;
  bool_t bStepOk = DM_FALSE;
  bool_t bPrevStop = atomic_load(&g_stCtl.bStop);

  memset(&stEmpty, 0, sizeof(stEmpty));
  atomic_store(&g_stCtl.bStop, DM_TRUE);
  bStepOk = af__pipe_step_once(&stEmpty);
  atomic_store(&g_stCtl.bStop, bPrevStop);
  return bStepOk;
}

static unsigned __stdcall af__win_cap_thread(void *pvArg)
{
  HRESULT hrRo = RoInitialize(RO_INIT_MULTITHREADED);
  HRESULT hrCo = FAILED(hrRo) ? CoInitializeEx(NULL, COINIT_MULTITHREADED) : S_FALSE;
  HRESULT hrMf = MFStartup(MF_VERSION, MFSTARTUP_LITE);
  af_win_pipe_st stPipe;
  int iRc = DM_SUCCESS;
  bool_t bFatal = DM_FALSE;

  (void)pvArg;
  (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
  memset(&stPipe, 0, sizeof(stPipe));
  iRc = SUCCEEDED(hrMf) ? af__strm_init_pipe(&stPipe, g_stCtl.stCfg.u32DispId, DM_FALSE) : DM_FAILD;
  g_stCtl.iStartRc = iRc;
  g_stCtl.bStartEff444 = stPipe.stEnc.bEff444;
  g_stCtl.bStartEffNoCursor = stPipe.stCur.bEffNoCursor;
  (void)SetEvent(g_stCtl.hStartEv);
  while ((DM_SUCCESS == iRc) && (!atomic_load(&g_stCtl.bStop)))
  {
    if (!af__pipe_step_once(&stPipe)) { bFatal = DM_TRUE; break; }
  }
  af_win_pipe_release_all(&stPipe);
  if (DM_SUCCESS == iRc)
  {
    af_win_stream_diag_log_stop(&stPipe);
  }
  if (SUCCEEDED(hrMf)) { (void)MFShutdown(); }
  if (SUCCEEDED(hrRo)) { RoUninitialize(); }
  else if (S_OK == hrCo) { CoUninitialize(); }
  if (DM_SUCCESS == iRc)
  {
    af_plat_vid_stop_cb pfDone = NULL;
    void *pvUser = NULL;
    uint64 u64DoneGen = 0u;
    AcquireSRWLockExclusive(&g_stCtl.stCbLock);
    atomic_store(&g_stCtl.bActive, DM_FALSE);
    pfDone = g_stCtl.pfStopDone;
    pvUser = g_stCtl.pvStopUser;
    u64DoneGen = g_stCtl.u64StopGen;
    g_stCtl.pfStopDone = NULL;
    g_stCtl.pvStopUser = NULL;
    if (NULL != pfDone) { g_stCtl.u64DoneNotifiedGen = u64DoneGen; }
    ReleaseSRWLockExclusive(&g_stCtl.stCbLock);
    af__strm_timer_release();
    if (NULL != pfDone) { pfDone(u64DoneGen, DM_SUCCESS, pvUser); }
    else if (bFatal && (NULL != g_stCtl.stCfg.pfOnStopped))
    {
      g_stCtl.stCfg.pfOnStopped(g_stCtl.stCfg.u64Gen, DM_IO, g_stCtl.stCfg.pvUser);
    }
  }
  return 0u;
}

/* ============================ 公开 af_plat.h 串流接口 ============================ */

static void af__strm_reap_thread(void)
{
  HANDLE hWake = NULL;
  HANDLE hStop = NULL;

  if (NULL != g_stCtl.hThread)
  {
    (void)WaitForSingleObject(g_stCtl.hThread, INFINITE);
    (void)CloseHandle(g_stCtl.hThread);
    g_stCtl.hThread = NULL;
  }
  AcquireSRWLockExclusive(&g_stCtl.stCbLock);
  hWake = g_stCtl.hWakeEv; hStop = g_stCtl.hStopEv;
  g_stCtl.hWakeEv = NULL; g_stCtl.hStopEv = NULL;
  ReleaseSRWLockExclusive(&g_stCtl.stCbLock);
  if (NULL != hWake) { (void)CloseHandle(hWake); }
  if (NULL != hStop) { (void)CloseHandle(hStop); }
  if (NULL != g_stCtl.hStartEv) { (void)CloseHandle(g_stCtl.hStartEv); g_stCtl.hStartEv = NULL; }
}

static bool_t af__strm_prepare_ctl(dm_in const af_plat_stream_cfg_st *pstCfg)
{
  HANDLE hWake = NULL;
  HANDLE hStop = NULL;

  g_stCtl.stCfg = *pstCfg;
  g_stCtl.iStartRc = DM_TIMEOUT; g_stCtl.bStartEff444 = DM_FALSE; g_stCtl.bStartEffNoCursor = DM_FALSE;
  atomic_store(&g_stCtl.u64Gen, pstCfg->u64Gen);
  atomic_store(&g_stCtl.bStop, DM_FALSE); atomic_store(&g_stCtl.bForceIdr, DM_TRUE);
  atomic_store(&g_stCtl.u32PendingBps, 0u); atomic_store(&g_stCtl.u32PendingDisp, 0u);
  atomic_store(&g_stCtl.u64PendingRev, 0u);
  atomic_store(&g_u64WinRemoteInNs, 0u); atomic_store(&g_bWinHostCurVis, DM_FALSE);
  hWake = CreateEventW(NULL, FALSE, FALSE, NULL);
  hStop = CreateEventW(NULL, TRUE, FALSE, NULL);
  g_stCtl.hStartEv = CreateEventW(NULL, FALSE, FALSE, NULL);
  if ((NULL == hWake) || (NULL == hStop) || (NULL == g_stCtl.hStartEv))
  {
    if (NULL != hWake) { (void)CloseHandle(hWake); }
    if (NULL != hStop) { (void)CloseHandle(hStop); }
    af__strm_reap_thread();
    return DM_FALSE;
  }
  AcquireSRWLockExclusive(&g_stCtl.stCbLock);
  g_stCtl.hWakeEv = hWake; g_stCtl.hStopEv = hStop;
  g_stCtl.pfStopDone = NULL; g_stCtl.pvStopUser = NULL;
  g_stCtl.u64StopGen = 0u; g_stCtl.u64DoneNotifiedGen = 0u;
  atomic_store(&g_stCtl.bActive, DM_TRUE);
  ReleaseSRWLockExclusive(&g_stCtl.stCbLock);
  return DM_TRUE;
}

bool_t af_plat_perm_screen_capture(void) { return DM_TRUE; }

int af_plat_stream_start(dm_in const af_plat_stream_cfg_st *pstCfg, dm_out bool_t *pbEff444,
                         dm_out bool_t *pbEffNoCursor)
{
  uintptr_t uTh = 0u;

  if ((NULL == pstCfg) || (NULL == pbEff444) || (0u == pstCfg->u16EncW) ||
      (0u == pstCfg->u16EncH) || (NULL == pstCfg->pfOnFrame))
  {
    return DM_INVALID;
  }
  *pbEff444 = DM_FALSE;
  if (NULL != pbEffNoCursor) { *pbEffNoCursor = DM_FALSE; }
  if (atomic_load(&g_stCtl.bActive)) { return AF_ERR_STREAM_BUSY; }
  af_win_disable_power_throttling();
  af__strm_reap_thread();
  if (!af__strm_prepare_ctl(pstCfg)) { return DM_FAILD; }
  af__strm_timer_acquire();
  uTh = _beginthreadex(NULL, 0u, af__win_cap_thread, NULL, 0u, NULL);
  if (0u == uTh)
  {
    AcquireSRWLockExclusive(&g_stCtl.stCbLock);
    atomic_store(&g_stCtl.bActive, DM_FALSE);
    ReleaseSRWLockExclusive(&g_stCtl.stCbLock);
    af__strm_timer_release();
    af__strm_reap_thread();
    return DM_FAILD;
  }
  g_stCtl.hThread = (HANDLE)uTh;
  if ((WAIT_OBJECT_0 != WaitForSingleObject(g_stCtl.hStartEv, AF_WIN_START_WAIT_MS)) ||
      (DM_SUCCESS != g_stCtl.iStartRc))
  {
    int iErr = (DM_SUCCESS != g_stCtl.iStartRc) ? g_stCtl.iStartRc : DM_TIMEOUT;
    atomic_store(&g_stCtl.bStop, DM_TRUE);
    if (NULL != g_stCtl.hStopEv) { (void)SetEvent(g_stCtl.hStopEv); }
    if (NULL != g_stCtl.hWakeEv) { (void)SetEvent(g_stCtl.hWakeEv); }
    af__strm_reap_thread();
    AcquireSRWLockExclusive(&g_stCtl.stCbLock);
    atomic_store(&g_stCtl.bActive, DM_FALSE);
    g_stCtl.pfStopDone = NULL;
    g_stCtl.pvStopUser = NULL;
    ReleaseSRWLockExclusive(&g_stCtl.stCbLock);
    if (DM_SUCCESS != g_stCtl.iStartRc) { af__strm_timer_release(); }
    return iErr;
  }
  *pbEff444 = g_stCtl.bStartEff444;
  if (NULL != pbEffNoCursor) { *pbEffNoCursor = g_stCtl.bStartEffNoCursor; }
  af__win_notify_source(g_stCtl.stCfg.u32DispId, g_stCtl.stCfg.u64Revision, DM_SUCCESS);
  return DM_SUCCESS;
}

void af_plat_stream_stop_async(dm_in uint64 u64Gen, dm_in af_plat_vid_stop_cb pfOnDone,
                               dm_io void *pvUser)
{
  bool_t bCallNow = DM_FALSE;

  AcquireSRWLockExclusive(&g_stCtl.stCbLock);
  if ((0u == u64Gen) || (u64Gen != atomic_load(&g_stCtl.u64Gen)) ||
      (u64Gen == g_stCtl.u64DoneNotifiedGen))
  {
    ReleaseSRWLockExclusive(&g_stCtl.stCbLock);
    return;
  }
  if (!atomic_load(&g_stCtl.bActive))
  {
    g_stCtl.u64DoneNotifiedGen = u64Gen;
    bCallNow = DM_TRUE;
  }
  else
  {
    g_stCtl.pfStopDone = pfOnDone;
    g_stCtl.pvStopUser = pvUser;
    g_stCtl.u64StopGen = u64Gen;
    atomic_store(&g_stCtl.bStop, DM_TRUE);
    if (NULL != g_stCtl.hStopEv) { (void)SetEvent(g_stCtl.hStopEv); }
    if (NULL != g_stCtl.hWakeEv) { (void)SetEvent(g_stCtl.hWakeEv); }
  }
  ReleaseSRWLockExclusive(&g_stCtl.stCbLock);
  if (bCallNow && (NULL != pfOnDone)) { pfOnDone(u64Gen, DM_SUCCESS, pvUser); }
}

void af_plat_stream_stop_sync(void)
{
  atomic_store(&g_stCtl.bStop, DM_TRUE);
  if (NULL != g_stCtl.hStopEv) { (void)SetEvent(g_stCtl.hStopEv); }
  if (NULL != g_stCtl.hWakeEv) { (void)SetEvent(g_stCtl.hWakeEv); }
  af__strm_reap_thread();
  AcquireSRWLockExclusive(&g_stCtl.stCbLock);
  atomic_store(&g_stCtl.bActive, DM_FALSE);
  g_stCtl.pfStopDone = NULL;
  g_stCtl.pvStopUser = NULL;
  ReleaseSRWLockExclusive(&g_stCtl.stCbLock);
}

void af_plat_stream_force_idr(dm_in uint64 u64Gen)
{
  if (atomic_load(&g_stCtl.bActive) && (u64Gen == atomic_load(&g_stCtl.u64Gen)))
  {
    atomic_store(&g_stCtl.bForceIdr, DM_TRUE);
    if (NULL != g_stCtl.hWakeEv) { (void)SetEvent(g_stCtl.hWakeEv); }
  }
}

void af_plat_stream_switch_source(dm_in uint64 u64Gen, dm_in uint32 u32NewDispId,
                                  dm_in uint64 u64Revision)
{
  if (atomic_load(&g_stCtl.bActive) && (u64Gen == atomic_load(&g_stCtl.u64Gen)) &&
      (0u != u32NewDispId))
  {
    atomic_store(&g_stCtl.u64PendingRev, u64Revision);
    atomic_store(&g_stCtl.u32PendingDisp, u32NewDispId);
    if (NULL != g_stCtl.hWakeEv) { (void)SetEvent(g_stCtl.hWakeEv); }
  }
}

void af_plat_stream_switch_disp(dm_in uint64 u64Gen, dm_in uint32 u32NewDispId)
{
  af_plat_stream_switch_source(u64Gen, u32NewDispId, 0u);
}

void af_plat_stream_set_bitrate(dm_in uint64 u64Gen, dm_in uint32 u32AvgBps)
{
  if (atomic_load(&g_stCtl.bActive) && (u64Gen == atomic_load(&g_stCtl.u64Gen)) &&
      (0u != u32AvgBps))
  {
    atomic_store(&g_stCtl.u32PendingBps, u32AvgBps);
    if (NULL != g_stCtl.hWakeEv) { (void)SetEvent(g_stCtl.hWakeEv); }
  }
}
