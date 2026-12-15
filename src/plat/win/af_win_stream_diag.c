/**
 ******************************************************************************
 * @file    af_win_stream_diag.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows 串流 DFX 原子统计、冷路径状态跃迁汇总、清晰补帧防饿死状态机与 MF 辅助函数。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_stream"

#include "af_win_int.h"
#include "af_direct_proto.h"
#include "base/af_diag.h"

#include <mferror.h>

#include <stdatomic.h>
#include <string.h>

#define AF_WIN_DIAG_WARN_INT_MS 2000ULL
#define AF_WIN_ACCESS_RETRY_MS  250u

typedef struct af__win_stream_live
{
  _Atomic bool_t bActive;
  _Atomic bool_t bChroma444;
  _Atomic uint32 u32EncW;
  _Atomic uint32 u32EncH;
  _Atomic uint64 u64FramesCap;
  _Atomic uint64 u64FramesEnc;
  _Atomic uint64 u64FramesDrop;
  _Atomic uint64 u64IdrReq;
  _Atomic uint64 u64IdrOut;
  _Atomic uint64 u64IdleSharp;
  _Atomic uint64 u64SwitchCnt;
  _Atomic uint64 u64ErrCnt;
} af__win_stream_live_st;

static af__win_stream_live_st g_stWinStreamLive;

static void af__win_stream_sync_live_hot(dm_in const af_win_pipe_st *pstP)
{
  uint64 u64Enc = af_diag_load(&pstP->stDiag.u64FramesEnc);

  atomic_store_explicit(&g_stWinStreamLive.bActive, DM_TRUE, memory_order_relaxed);
  atomic_store_explicit(&g_stWinStreamLive.bChroma444, pstP->stEnc.bEff444, memory_order_relaxed);
  atomic_store_explicit(&g_stWinStreamLive.u32EncW, (uint32)pstP->stEnc.u16EncW,
                        memory_order_relaxed);
  atomic_store_explicit(&g_stWinStreamLive.u32EncH, (uint32)pstP->stEnc.u16EncH,
                        memory_order_relaxed);
  atomic_store_explicit(&g_stWinStreamLive.u64FramesCap, u64Enc, memory_order_relaxed);
  atomic_store_explicit(&g_stWinStreamLive.u64FramesEnc, u64Enc, memory_order_relaxed);
  atomic_store_explicit(&g_stWinStreamLive.u64IdrReq, af_diag_load(&pstP->stDiag.u64IdrReq),
                        memory_order_relaxed);
  atomic_store_explicit(&g_stWinStreamLive.u64IdleSharp, af_diag_load(&pstP->stDiag.u64IdleSharp),
                        memory_order_relaxed);
  atomic_store_explicit(&g_stWinStreamLive.u64SwitchCnt,
                        af_diag_load(&pstP->stDiag.u64DeskSwitches), memory_order_relaxed);
  if (1ULL == u64Enc)
  {
    atomic_store_explicit(&g_stWinStreamLive.u64FramesDrop, 0ULL, memory_order_relaxed);
    atomic_store_explicit(&g_stWinStreamLive.u64IdrOut, 0ULL, memory_order_relaxed);
    atomic_store_explicit(&g_stWinStreamLive.u64ErrCnt, 0ULL, memory_order_relaxed);
  }
}

bool_t af_win_warn_allow(dm_io _Atomic uint64 *pu64LastMs)
{
  uint64 u64Now = GetTickCount64();
  uint64 u64Prev = 0ULL;

  if (NULL == pu64LastMs)
  {
    return DM_FALSE;
  }
  u64Prev = atomic_load(pu64LastMs);
  if ((0u != u64Prev) && (u64Now >= u64Prev) && ((u64Now - u64Prev) < AF_WIN_DIAG_WARN_INT_MS))
  {
    return DM_FALSE;
  }
  return atomic_compare_exchange_strong(pu64LastMs, &u64Prev, (0u == u64Now) ? 1u : u64Now)
             ? DM_TRUE
             : DM_FALSE;
}

/* ============================ 清晰补帧防饿死状态机与恢复辅助 ============================ */

uint32 af_win_stream_retry_delay_ms(dm_in uint32 u32FailStreak)
{
  static const uint32 kDelays[4] = {20u, 60u, 150u, AF_WIN_ACCESS_RETRY_MS};

  return kDelays[(u32FailStreak < 3u) ? u32FailStreak : 3u];
}

bool_t af_win_stream_should_keep_sharp(dm_in const af_win_pipe_st *pstP, dm_in bool_t bWantIdr,
                                       dm_in bool_t bTinyDirty)
{
  if (NULL == pstP)
  {
    return DM_FALSE;
  }
  if (bWantIdr || pstP->stCap.bUseWgc || pstP->stPace.bDeskSettlePending)
  {
    return DM_FALSE;
  }
  return (pstP->stPace.bSharpActive && bTinyDirty) ? DM_TRUE : DM_FALSE;
}

void af_win_stream_on_encode_pace(dm_io af_win_pipe_st *pstP, dm_in bool_t bKeepSharp,
                                  dm_in bool_t bTinyDirty, dm_in bool_t bWantIdr,
                                  dm_in uint64 u64NowUs)
{
  bool_t bWasArmed = DM_FALSE;

  if (NULL == pstP)
  {
    return;
  }
  atomic_fetch_add(&pstP->stDiag.u64FramesEnc, 1ULL);
  if (bWantIdr)
  {
    atomic_fetch_add(&pstP->stDiag.u64IdrReq, 1ULL);
  }
  af__win_stream_sync_live_hot(pstP);
  if (bKeepSharp)
  {
    atomic_fetch_add(&pstP->stDiag.u64KeepSharpTiny, 1ULL);
    pstP->stPace.bSharpActive = DM_TRUE;
    pstP->stPace.bIdleArmed = DM_FALSE;
    pstP->stPace.u64SharpDeadlineUs = 0u;
    return;
  }
  bWasArmed = pstP->stPace.bIdleArmed;
  pstP->stPace.bSharpActive = DM_FALSE;
  pstP->stPace.bIdleArmed = DM_TRUE;
  pstP->stPace.u64IdleAtUs = u64NowUs + AF_WIN_IDLE_SHARP_US;
  if ((!bTinyDirty) || (!bWasArmed) || (0u == pstP->stPace.u64SharpDeadlineUs))
  {
    pstP->stPace.u64SharpDeadlineUs = u64NowUs + AF_WIN_SHARP_MAX_WAIT_US;
  }
}

af_win_sharp_trigger_et af_win_stream_eval_sharp_trigger(dm_in const af_win_pipe_st *pstP,
                                                         dm_in uint64 u64NowUs,
                                                         dm_in bool_t bCurTinyDirty)
{
  if ((NULL == pstP) || (!pstP->stPace.bIdleArmed))
  {
    return AF_WIN_SHARP_NONE;
  }
  if ((!pstP->stPace.bDirtyPending) && (u64NowUs >= pstP->stPace.u64IdleAtUs))
  {
    return AF_WIN_SHARP_IDLE;
  }
  if ((0u != pstP->stPace.u64SharpDeadlineUs) &&
      (u64NowUs >= pstP->stPace.u64SharpDeadlineUs) &&
      ((!pstP->stPace.bDirtyPending) || bCurTinyDirty))
  {
    return AF_WIN_SHARP_BOUNDED;
  }
  return AF_WIN_SHARP_NONE;
}

void af_win_stream_commit_sharp_ex(dm_io af_win_pipe_st *pstP, dm_in int iIdleRc,
                                   dm_in bool_t bBounded, dm_in uint64 u64NowUs)
{
  bool_t bWasSettle = DM_FALSE;

  if ((NULL == pstP) || (DM_SUCCESS != iIdleRc))
  {
    return;
  }
  bWasSettle = pstP->stPace.bDeskSettlePending;
  pstP->stPace.bIdleArmed = DM_FALSE;
  pstP->stPace.u64SharpDeadlineUs = 0u;
  pstP->stPace.bSharpActive = DM_TRUE;
  pstP->stPace.bDeskSettlePending = DM_FALSE;
  atomic_fetch_add(&pstP->stDiag.u64FramesEnc, 1ULL);
  atomic_fetch_add(&pstP->stDiag.u64IdrReq, 1ULL);
  atomic_fetch_add(&pstP->stDiag.u64IdleSharp, 1ULL);
  af__win_stream_sync_live_hot(pstP);
  if (bBounded)
  {
    atomic_fetch_add(&pstP->stDiag.u64SharpBounded, 1ULL);
  }
  if (bWasSettle)
  {
    uint64 u64Start = atomic_exchange(&pstP->stDiag.u64DeskSwStartUs, 0ULL);
    uint64 u64ElMs =
        ((0u != u64Start) && (u64NowUs >= u64Start)) ? ((u64NowUs - u64Start) / 1000ULL) : 0ULL;
    atomic_fetch_add(&pstP->stDiag.u64DeskSettles, 1ULL);
    DM_LOG_INFO("desk settle committed: elapsed_ms=%llu bounded=%d",
                (unsigned long long)u64ElMs, (int)bBounded);
  }
}

void af_win_stream_commit_idle_sharp(dm_io af_win_pipe_st *pstP, dm_in int iIdleRc)
{
  af_win_stream_commit_sharp_ex(pstP, iIdleRc, DM_FALSE, dm_hrtime() / 1000ULL);
}

void af_win_stream_on_worker_restarted(dm_io af_win_pipe_st *pstP, dm_in bool_t bDeskChg,
                                       dm_in uint64 u64NowUs)
{
  if (NULL == pstP)
  {
    return;
  }
  pstP->stCap.u32WorkerRetryStreak = 0u;
  pstP->stEnc.bHasYuv = DM_FALSE;
  pstP->stPace.bDirtyPending = DM_FALSE;
  pstP->stPace.bIdleArmed = DM_FALSE;
  pstP->stPace.bSharpActive = DM_FALSE;
  pstP->stPace.bDeskChgPending = DM_FALSE;
  pstP->stPace.u64SharpDeadlineUs = 0u;
  if (bDeskChg)
  {
    pstP->stPace.bDeskSettlePending = DM_TRUE;
    af_win_stream_diag_note_desk_sw_start(pstP, u64NowUs);
  }
}

/* ============================ DFX 冷路径统计与停流总账 ============================ */

void af_win_stream_diag_note_desk_sw_start(dm_io af_win_pipe_st *pstP, dm_in uint64 u64NowUs)
{
  uint64 u64Zero = 0ULL;
  uint64 u64Val = (0u != u64NowUs) ? u64NowUs : 1ULL;

  if (NULL == pstP)
  {
    return;
  }
  (void)atomic_compare_exchange_strong(&pstP->stDiag.u64DeskSwStartUs, &u64Zero, u64Val);
}

void af_win_stream_diag_on_desk_recovery(dm_io af_win_pipe_st *pstP, dm_in uint32 u32Retries,
                                         dm_in int iFlushRc, dm_in uint64 u64FlushMs)
{
  if (NULL == pstP)
  {
    return;
  }
  atomic_fetch_add(&pstP->stDiag.u64DeskSwitches, 1ULL);
  atomic_fetch_add(&pstP->stDiag.u64MfFlushes, 1ULL);
  atomic_store_explicit(&g_stWinStreamLive.u64SwitchCnt,
                        af_diag_load(&pstP->stDiag.u64DeskSwitches), memory_order_relaxed);
  if (DM_SUCCESS != iFlushRc)
  {
    atomic_fetch_add(&pstP->stDiag.u64MfFlushFails, 1ULL);
    af_diag_inc(&g_stWinStreamLive.u64ErrCnt);
  }
  DM_LOG_INFO("desk switch recovery: retries=%u flush_rc=%d flush_ms=%llu", u32Retries, iFlushRc,
              (unsigned long long)u64FlushMs);
}

void af_win_stream_diag_harvest_mf(dm_io af_win_pipe_st *pstP)
{
  uint64 u64Out = 0ULL;
  uint64 u64Miss = 0ULL;

  if ((NULL == pstP) || (NULL == pstP->stEnc.pstMf))
  {
    return;
  }
  af_win_mf_get_stats(pstP->stEnc.pstMf, &u64Out, &u64Miss);
  atomic_fetch_add(&pstP->stDiag.u64IdrOut, u64Out);
  atomic_fetch_add(&pstP->stDiag.u64IdrMiss, u64Miss);
}

void af_win_stream_diag_snapshot(dm_in const af_win_pipe_st *pstP,
                                 dm_out af_win_stream_diag_snap_st *pstOut)
{
  uint64 u64LiveOut = 0ULL;
  uint64 u64LiveMiss = 0ULL;

  if (NULL == pstOut)
  {
    return;
  }
  memset(pstOut, 0, sizeof(*pstOut));
  if (NULL == pstP)
  {
    return;
  }
  if (NULL != pstP->stEnc.pstMf)
  {
    af_win_mf_get_stats(pstP->stEnc.pstMf, &u64LiveOut, &u64LiveMiss);
  }
  pstOut->u64FramesEnc = atomic_load(&pstP->stDiag.u64FramesEnc);
  pstOut->u64IdrReq = atomic_load(&pstP->stDiag.u64IdrReq);
  pstOut->u64IdrOut = atomic_load(&pstP->stDiag.u64IdrOut) + u64LiveOut;
  pstOut->u64IdrMiss = atomic_load(&pstP->stDiag.u64IdrMiss) + u64LiveMiss;
  pstOut->u64IdleSharp = atomic_load(&pstP->stDiag.u64IdleSharp);
  pstOut->u64SharpBounded = atomic_load(&pstP->stDiag.u64SharpBounded);
  pstOut->u64KeepSharpTiny = atomic_load(&pstP->stDiag.u64KeepSharpTiny);
  pstOut->u64DeskSwitches = atomic_load(&pstP->stDiag.u64DeskSwitches);
  pstOut->u64DeskSettles = atomic_load(&pstP->stDiag.u64DeskSettles);
  pstOut->u64MfFlushes = atomic_load(&pstP->stDiag.u64MfFlushes);
  pstOut->u64MfFlushFails = atomic_load(&pstP->stDiag.u64MfFlushFails);
}

void af_win_stream_diag_log_stop(dm_in const af_win_pipe_st *pstP)
{
  af_win_stream_diag_snap_st stS;

  if (NULL == pstP)
  {
    return;
  }
  af_win_stream_diag_snapshot(pstP, &stS);
  atomic_store_explicit(&g_stWinStreamLive.bActive, DM_FALSE, memory_order_relaxed);
  atomic_store_explicit(&g_stWinStreamLive.u64FramesCap, stS.u64FramesEnc, memory_order_relaxed);
  atomic_store_explicit(&g_stWinStreamLive.u64FramesEnc, stS.u64FramesEnc, memory_order_relaxed);
  atomic_store_explicit(&g_stWinStreamLive.u64IdrReq, stS.u64IdrReq, memory_order_relaxed);
  atomic_store_explicit(&g_stWinStreamLive.u64IdrOut, stS.u64IdrOut, memory_order_relaxed);
  atomic_store_explicit(&g_stWinStreamLive.u64IdleSharp, stS.u64IdleSharp, memory_order_relaxed);
  atomic_store_explicit(&g_stWinStreamLive.u64SwitchCnt, stS.u64DeskSwitches, memory_order_relaxed);
  atomic_store_explicit(&g_stWinStreamLive.u64ErrCnt, stS.u64MfFlushFails + stS.u64IdrMiss,
                        memory_order_relaxed);
  DM_LOG_INFO("win_stream stop summary: frames=%llu idr_req=%llu idr_out=%llu idr_miss=%llu "
              "sharp=%llu bounded=%llu keep_tiny=%llu desk_sw=%llu mf_flush=%llu/%llu",
              (unsigned long long)stS.u64FramesEnc, (unsigned long long)stS.u64IdrReq,
              (unsigned long long)stS.u64IdrOut, (unsigned long long)stS.u64IdrMiss,
              (unsigned long long)stS.u64IdleSharp, (unsigned long long)stS.u64SharpBounded,
              (unsigned long long)stS.u64KeepSharpTiny, (unsigned long long)stS.u64DeskSwitches,
              (unsigned long long)stS.u64MfFlushes, (unsigned long long)stS.u64MfFlushFails);
}

/* ============================ 无状态 MF 编码器 DFX / QP / 令牌辅助 ============================ */

void af_win_mf_record_idr_outcome(dm_in bool_t bWantIdr, dm_in uint32 u32FrameFlags,
                                  dm_io _Atomic uint64 *pu64IdrOut,
                                  dm_io _Atomic uint64 *pu64IdrMiss,
                                  dm_io _Atomic uint64 *pu64WarnMs)
{
  bool_t bIsKey = (0u != (u32FrameFlags & AF_VFLAG_KEYFRAME)) ? DM_TRUE : DM_FALSE;

  if (bIsKey)
  {
    af_diag_inc(&g_stWinStreamLive.u64IdrOut);
    if (NULL != pu64IdrOut)
    {
      atomic_fetch_add(pu64IdrOut, 1ULL);
    }
    return;
  }
  if (bWantIdr)
  {
    uint64 u64Miss = (NULL != pu64IdrMiss) ? (atomic_fetch_add(pu64IdrMiss, 1ULL) + 1ULL) : 1ULL;
    af_diag_inc(&g_stWinStreamLive.u64ErrCnt);
    if (af_win_warn_allow(pu64WarnMs))
    {
      DM_LOG_WARN("mf encoder missed forced IDR (flags=0x%08x total_miss=%llu)", u32FrameFlags,
                  (unsigned long long)u64Miss);
    }
  }
}

void af_win_mf_emit_out(dm_in const af_win_hevc_conv_out_st *pstOut, dm_in uint64 u64Gen,
                        dm_in uint64 u64CapUs, dm_in af_plat_vid_frame_cb pfOnFrame,
                        dm_io void *pvUser)
{
  if ((NULL == pstOut) || (NULL == pfOnFrame))
  {
    return;
  }
  if (NULL != pstOut->pu8Config)
  {
    af_plat_vid_frame_st stC = {
        u64Gen, pstOut->u32ConfigFlags, u64CapUs, pstOut->pu8Config, pstOut->u32ConfigLen};
    pfOnFrame(&stC, pvUser);
  }
  if (NULL != pstOut->pu8Hvcc)
  {
    af_plat_vid_frame_st stV = {
        u64Gen, pstOut->u32FrameFlags, u64CapUs, pstOut->pu8Hvcc, pstOut->u32HvccLen};
    pfOnFrame(&stV, pvUser);
  }
}

void af_win_mf_test_motion_params(dm_out uint32 au32Out[5])
{
  if (NULL == au32Out)
  {
    return;
  }
  au32Out[0] = AF_WIN_MF_ABS_MAX_BPS;
  au32Out[1] = AF_WIN_DEFAULT_BPS;
  au32Out[2] = AF_WIN_MF_NORM_MAX_QP;
  au32Out[3] = AF_WIN_MF_NORM_QUALITY;
  au32Out[4] = AF_WIN_MF_QUALITY_VS_SPEED;
}

uint32 af_win_mf_cqp_for_bps(dm_in uint32 u32BaseAvgBps)
{
  uint32 u32Bps = (0u != u32BaseAvgBps) ? u32BaseAvgBps : AF_WIN_DEFAULT_BPS;

  if (u32Bps >= 20000000u)
  {
    return 24u;
  }
  if (u32Bps >= AF_WIN_DEFAULT_BPS)
  {
    return 26u;
  }
  if (u32Bps >= 8000000u)
  {
    return 28u;
  }
  if (u32Bps >= 5000000u)
  {
    return 30u;
  }
  return 33u;
}

uint64 af_win_mf_pack_qp(dm_in uint32 u32Qp)
{
  uint64 u64Q = (u32Qp < 10u) ? 10ULL : ((u32Qp > 45u) ? 45ULL : (uint64)u32Qp);

  return u64Q | (u64Q << 16) | (u64Q << 32);
}

int af_win_mf_token_commit(dm_io _Atomic uint32 *pu32Need, dm_in uint32 u32Prev, dm_in HRESULT hr)
{
  if (SUCCEEDED(hr))
  {
    if ((NULL != pu32Need) && (u32Prev > 0u))
    {
      atomic_fetch_sub(pu32Need, 1u);
    }
    return DM_SUCCESS;
  }
  if (MF_E_NOTACCEPTING == hr)
  {
    if (NULL != pu32Need)
    {
      uint32 u32Exp = u32Prev;
      (void)atomic_compare_exchange_strong(pu32Need, &u32Exp, 0u);
    }
    return DM_BUSY;
  }
  return DM_IO;
}

void af_plat_stream_diag_get(dm_out af_plat_stream_diag_st *pstOut)
{
  if (NULL == pstOut)
  {
    return;
  }
  memset(pstOut, 0, sizeof(*pstOut));
  pstOut->bActive = atomic_load_explicit(&g_stWinStreamLive.bActive, memory_order_relaxed);
  pstOut->bChroma444 = atomic_load_explicit(&g_stWinStreamLive.bChroma444, memory_order_relaxed);
  pstOut->u32EncW = atomic_load_explicit(&g_stWinStreamLive.u32EncW, memory_order_relaxed);
  pstOut->u32EncH = atomic_load_explicit(&g_stWinStreamLive.u32EncH, memory_order_relaxed);
  pstOut->u64FramesCap = af_diag_load(&g_stWinStreamLive.u64FramesCap);
  pstOut->u64FramesEnc = af_diag_load(&g_stWinStreamLive.u64FramesEnc);
  pstOut->u64FramesDrop = af_diag_load(&g_stWinStreamLive.u64FramesDrop);
  pstOut->u64IdrReq = af_diag_load(&g_stWinStreamLive.u64IdrReq);
  pstOut->u64IdrOut = af_diag_load(&g_stWinStreamLive.u64IdrOut);
  pstOut->u64IdleSharp = af_diag_load(&g_stWinStreamLive.u64IdleSharp);
  pstOut->u64SwitchCnt = af_diag_load(&g_stWinStreamLive.u64SwitchCnt);
  pstOut->u64ErrCnt = af_diag_load(&g_stWinStreamLive.u64ErrCnt);
}
