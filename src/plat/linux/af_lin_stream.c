/**
 ******************************************************************************
 * @file    af_lin_stream.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux 视频串流主控（PipeWire/虚屏采集、硬编、HVCC 封装、节拍与优雅停机）。
 ******************************************************************************
 */

#define DM_LOG_MOD "lin_stream"

#include "af_lin_int.h"
#include "af_direct_proto.h"
#include <dm/diag.h>

#include <errno.h>
#include <string.h>
#include <time.h>

#define AF_LIN_IDLE_SHARP_US  150000ULL
#define AF_LIN_START_WAIT_SEC 15

typedef struct af__lin_frame_slot
{
  uint8 *pu8Buf;
  size_t uCap;
  af_lin_cap_frame_st stMeta;
  bool_t bValid;
} af__lin_frame_slot_st;

typedef struct af__lin_pipe
{
  af_lin_pw_cap_st *pstCap;
  af_lin_enc_st *pstEnc;
  af_lin_hevc_ps_cache_st stPs;
  uint32 u32DispId;
  uint16 u16EncW;
  uint16 u16EncH;
  uint16 u16Fps;
  uint32 u32CurBps;
  bool_t bEff444;
  bool_t bEffNoCursor;
  bool_t bHasEncoded;
  bool_t bIdleArmed;
  uint64 u64LastEncUs;
  uint64 u64IdleAtUs;
  af__lin_frame_slot_st stLastFrm;
} af__lin_pipe_st;

typedef struct af__lin_stream_ctl
{
  af_plat_stream_cfg_st stCfg;
  pthread_t stThread;
  bool_t bThreadValid;
  pthread_mutex_t stStartMtx;
  pthread_cond_t stStartCond;
  bool_t bStartDone;
  int iStartRc;
  bool_t bStartEff444;
  bool_t bStartEffNoCursor;

  pthread_mutex_t stFrmMtx;
  pthread_cond_t stFrmCond;
  af__lin_frame_slot_st stInbox;
  bool_t bInboxDirty;

  pthread_mutex_t stCbMtx;
  af_plat_vid_stop_cb pfStopDone;
  void *pvStopUser;
  uint64 u64StopGen;
  uint64 u64DoneNotifiedGen;

  _Atomic uint64 u64Gen;
  _Atomic bool_t bActive;
  _Atomic bool_t bStop;
  _Atomic bool_t bForceIdr;
  _Atomic uint32 u32PendingBps;
  _Atomic uint32 u32PendingDisp;
  _Atomic uint64 u64PendingRev;
  _Atomic uint64 u64RemoteInNs;
} af__lin_stream_ctl_st;

typedef struct af__lin_stream_diag
{
  dm_diag_u64_st u64FramesCap;
  dm_diag_u64_st u64FramesEnc;
  dm_diag_u64_st u64FramesDrop;
  dm_diag_u64_st u64IdrReq;
  dm_diag_u64_st u64IdrOut;
  dm_diag_u64_st u64IdleSharp;
  dm_diag_u64_st u64SwitchCnt;
  dm_diag_u64_st u64ErrCnt;
  dm_diag_u64_st u64WarnNs;
  _Atomic uint32 u32EncW;
  _Atomic uint32 u32EncH;
  _Atomic bool_t bChroma444;
} af__lin_stream_diag_st;

static af__lin_stream_ctl_st g_stCtl = {
    .stStartMtx = PTHREAD_MUTEX_INITIALIZER,
    .stStartCond = PTHREAD_COND_INITIALIZER,
    .stFrmMtx = PTHREAD_MUTEX_INITIALIZER,
    .stFrmCond = PTHREAD_COND_INITIALIZER,
    .stCbMtx = PTHREAD_MUTEX_INITIALIZER,
};
static af__lin_stream_diag_st g_stDiag;

uint32 af_lin_stream_portal_src(dm_in bool_t bIsVd)
{
  return bIsVd ? 0u : AF_LIN_PORTAL_SRC_MONITOR;
}

void af_plat_stream_diag_get(dm_out af_plat_stream_diag_st *pstOut)
{
  if (NULL == pstOut) { return; }
  memset(pstOut, 0, sizeof(*pstOut));
  pstOut->u64FramesCap = dm_diag_load(&g_stDiag.u64FramesCap);
  pstOut->u64FramesEnc = dm_diag_load(&g_stDiag.u64FramesEnc);
  pstOut->u64FramesDrop = dm_diag_load(&g_stDiag.u64FramesDrop);
  pstOut->u64IdrReq = dm_diag_load(&g_stDiag.u64IdrReq);
  pstOut->u64IdrOut = dm_diag_load(&g_stDiag.u64IdrOut);
  pstOut->u64IdleSharp = dm_diag_load(&g_stDiag.u64IdleSharp);
  pstOut->u64SwitchCnt = dm_diag_load(&g_stDiag.u64SwitchCnt);
  pstOut->u64ErrCnt = dm_diag_load(&g_stDiag.u64ErrCnt);
  pstOut->u32EncW = atomic_load_explicit(&g_stDiag.u32EncW, memory_order_relaxed);
  pstOut->u32EncH = atomic_load_explicit(&g_stDiag.u32EncH, memory_order_relaxed);
  pstOut->bActive = atomic_load_explicit(&g_stCtl.bActive, memory_order_relaxed);
  pstOut->bChroma444 = atomic_load_explicit(&g_stDiag.bChroma444, memory_order_relaxed);
}

/* ============================ 帧缓冲槽与 PipeWire 实时回调 ============================ */

static size_t af__lin_frame_bytes(dm_in const af_lin_cap_frame_st *pstF, dm_out uint32 *pu32DstStride)
{
  *pu32DstStride = 0u;
  if ((NULL == pstF) || (0u == pstF->u32W) || (0u == pstF->u32H) || (0u == pstF->u32Stride)) { return 0u; }
  if (AF_LIN_PIX_NV12 == pstF->eFmt)
  {
    if (pstF->u32Stride < pstF->u32W) { return 0u; }
    *pu32DstStride = pstF->u32Stride;
    return ((size_t)pstF->u32Stride * (size_t)pstF->u32H * 3u) / 2u;
  }
  if ((uint64)pstF->u32Stride < ((uint64)pstF->u32W * 4ULL)) { return 0u; }
  *pu32DstStride = pstF->u32W * 4u;
  return (size_t)(*pu32DstStride) * (size_t)pstF->u32H;
}

static bool_t af__lin_slot_copy(dm_io af__lin_frame_slot_st *pstDst,
                                dm_in const af_lin_cap_frame_st *pstSrc)
{
  uint32 u32DstStride = 0u;
  size_t uNeed = af__lin_frame_bytes(pstSrc, &u32DstStride);

  if ((NULL == pstSrc->pu8Data) || (0u == uNeed)) { return DM_FALSE; }
  if (uNeed > pstDst->uCap)
  {
    uint8 *pu8New = (uint8 *)dm_malloc_tag(uNeed, AF_TAG_STREAM);
    if (NULL == pu8New) { return DM_FALSE; }
    if (NULL != pstDst->pu8Buf) { dm_free_tag(pstDst->pu8Buf); }
    pstDst->pu8Buf = pu8New;
    pstDst->uCap = uNeed;
  }
  if (AF_LIN_PIX_NV12 == pstSrc->eFmt) { memcpy(pstDst->pu8Buf, pstSrc->pu8Data, uNeed); }
  else
  {
    uint32 u32Y = 0u;
    for (u32Y = 0u; u32Y < pstSrc->u32H; u32Y++)
    {
      memcpy(pstDst->pu8Buf + ((size_t)u32Y * (size_t)u32DstStride),
             pstSrc->pu8Data + ((size_t)u32Y * (size_t)pstSrc->u32Stride), (size_t)u32DstStride);
    }
  }
  pstDst->stMeta = *pstSrc;
  pstDst->stMeta.u32Stride = u32DstStride;
  pstDst->stMeta.pu8Data = pstDst->pu8Buf;
  pstDst->stMeta.bIsDmabuf = DM_FALSE;
  pstDst->stMeta.iDmaFd = -1;
  pstDst->bValid = DM_TRUE;
  return DM_TRUE;
}

static void af__lin_slot_free(dm_io af__lin_frame_slot_st *pstSlot)
{
  if (NULL != pstSlot->pu8Buf) { dm_free_tag(pstSlot->pu8Buf); pstSlot->pu8Buf = NULL; }
  pstSlot->uCap = 0u;
  pstSlot->bValid = DM_FALSE;
}

static void af__lin_on_cap_frame(dm_in const af_lin_cap_frame_st *pstFrame, dm_io void *pvUser)
{
  (void)pvUser;
  if ((NULL == pstFrame) || atomic_load(&g_stCtl.bStop)) { return; }
  dm_diag_inc(&g_stDiag.u64FramesCap);
  pthread_mutex_lock(&g_stCtl.stFrmMtx);
  if (af__lin_slot_copy(&g_stCtl.stInbox, pstFrame))
  {
    g_stCtl.bInboxDirty = DM_TRUE;
    pthread_cond_signal(&g_stCtl.stFrmCond);
  }
  else { dm_diag_inc(&g_stDiag.u64FramesDrop); }
  pthread_mutex_unlock(&g_stCtl.stFrmMtx);
}

static void af__lin_wake_loop(void)
{
  pthread_mutex_lock(&g_stCtl.stFrmMtx);
  pthread_cond_signal(&g_stCtl.stFrmCond);
  pthread_mutex_unlock(&g_stCtl.stFrmMtx);
}

/* ============================ 管线装配、通知与单帧编码交付 ============================ */

static void af__lin_notify_source(dm_in uint32 u32DispId, dm_in uint64 u64Rev, dm_in int iStatus,
                                  dm_in uint16 u16EncW, dm_in uint16 u16EncH)
{
  af_rect_f_st stBounds;
  af_video_view_st stView;
  uint32 u32Vw = 0u;
  uint32 u32Vh = 0u;

  if (NULL == g_stCtl.stCfg.pfOnSource) { return; }
  if (DM_SUCCESS != iStatus)
  {
    g_stCtl.stCfg.pfOnSource(g_stCtl.stCfg.u64Gen, u64Rev, iStatus, NULL, g_stCtl.stCfg.pvUser);
    return;
  }
  memset(&stBounds, 0, sizeof(stBounds));
  if (!af_plat_disp_bounds(u32DispId, &stBounds))
  {
    if (af_lin_vd_get_size(u32DispId, &u32Vw, &u32Vh) && (u32Vw > 0u) && (u32Vh > 0u))
    {
      stBounds.dW = (double)u32Vw; stBounds.dH = (double)u32Vh;
    }
    else { stBounds.dW = (double)u16EncW; stBounds.dH = (double)u16EncH; }
  }
  if (af_plat_video_view(u32DispId, &stBounds, u16EncW, u16EncH, &stView))
  {
    af_lin_inject_set_region(&stBounds);
    g_stCtl.stCfg.pfOnSource(g_stCtl.stCfg.u64Gen, u64Rev, DM_SUCCESS, &stView, g_stCtl.stCfg.pvUser);
    return;
  }
  g_stCtl.stCfg.pfOnSource(g_stCtl.stCfg.u64Gen, u64Rev, DM_NOT_FOUND, NULL, g_stCtl.stCfg.pvUser);
}

static void af__lin_pipe_close(dm_io af__lin_pipe_st *pstP)
{
  if (NULL != pstP->pstCap) { af_lin_pw_cap_close(pstP->pstCap); pstP->pstCap = NULL; }
  if (NULL != pstP->pstEnc) { af_lin_enc_close(pstP->pstEnc); pstP->pstEnc = NULL; }
  af__lin_slot_free(&pstP->stLastFrm);
  memset(&pstP->stPs, 0, sizeof(pstP->stPs));
  pstP->bHasEncoded = DM_FALSE;
  pstP->bIdleArmed = DM_FALSE;
}

static uint32 af__lin_default_bps(dm_in uint16 u16Fps, dm_in bool_t b444)
{
  if (u16Fps > 60u) { return b444 ? 28000000u : 18000000u; }
  return b444 ? 18000000u : AF_LIN_DEFAULT_BPS;
}

static int af__lin_fill_cap_cfg(dm_in uint32 u32DispId, dm_in bool_t bIsVd,
                                dm_io af__lin_pipe_st *pstP, dm_out af_lin_pw_cap_cfg_st *pstCap)
{
  af_lin_portal_info_st stPortal;
  int iRc = DM_SUCCESS;

  memset(pstCap, 0, sizeof(*pstCap));
  pstCap->iPwFd = -1;
  pstCap->u32DispId = u32DispId;
  pstCap->bNoCursor = g_stCtl.stCfg.bNoCursor;
  pstCap->pfOnFrame = af__lin_on_cap_frame;
  pstCap->pvUser = pstP;
  memset(&stPortal, 0, sizeof(stPortal));
  stPortal.iPwFd = -1;
  stPortal.iEisFd = -1;
  if (bIsVd)
  {
    pstCap->bUseVdSink = DM_TRUE;
    if ((!af_lin_portal_get_info(&stPortal)) || (0u != stPortal.u32PwNodeId))
    {
      (void)af_lin_portal_session_open(af_lin_stream_portal_src(DM_TRUE), g_stCtl.stCfg.bNoCursor,
                                       &stPortal);
    }
    return DM_SUCCESS;
  }
  if ((!af_lin_portal_get_info(&stPortal)) || (0u == stPortal.u32PwNodeId))
  {
    iRc = af_lin_portal_session_open(af_lin_stream_portal_src(DM_FALSE), g_stCtl.stCfg.bNoCursor,
                                     &stPortal);
    if (DM_SUCCESS != iRc) { return (DM_UNSUPPORTED == iRc) ? AF_ERR_PERM_SC : iRc; }
  }
  pstCap->iPwFd = stPortal.iPwFd;
  pstCap->u32NodeId = stPortal.u32PwNodeId;
  return DM_SUCCESS;
}

static int af__lin_pipe_open(dm_io af__lin_pipe_st *pstP, dm_in uint32 u32DispId,
                             dm_in bool_t bRecompute)
{
  af_lin_pw_cap_cfg_st stCapCfg;
  af_lin_enc_cfg_st stEncCfg;
  bool_t bIsVd = af_lin_vd_is_virtual_id(u32DispId);
  int iRc = DM_SUCCESS;

  af__lin_pipe_close(pstP);
  pstP->u32DispId = u32DispId;
  pstP->u16EncW = g_stCtl.stCfg.u16EncW;
  pstP->u16EncH = g_stCtl.stCfg.u16EncH;
  pstP->u16Fps = (0u != g_stCtl.stCfg.u16Fps) ? g_stCtl.stCfg.u16Fps : 60u;
  pstP->bEffNoCursor = g_stCtl.stCfg.bNoCursor;
  if (bRecompute)
  {
    uint32 u32Vw = 0u;
    uint32 u32Vh = 0u;
    af_rect_f_st stB;
    if (bIsVd && af_lin_vd_get_size(u32DispId, &u32Vw, &u32Vh) && (u32Vw > 0u) && (u32Vh > 0u))
    {
      af_lin_calc_enc_size(u32Vw, u32Vh, &pstP->u16EncW, &pstP->u16EncH);
      g_stCtl.stCfg.u16EncW = pstP->u16EncW;
      g_stCtl.stCfg.u16EncH = pstP->u16EncH;
    }
    else if (af_plat_disp_bounds(u32DispId, &stB) && (stB.dW > 0.0) && (stB.dH > 0.0))
    {
      af_lin_calc_enc_size((uint32)stB.dW, (uint32)stB.dH, &pstP->u16EncW, &pstP->u16EncH);
      g_stCtl.stCfg.u16EncW = pstP->u16EncW;
      g_stCtl.stCfg.u16EncH = pstP->u16EncH;
    }
  }
  memset(&stEncCfg, 0, sizeof(stEncCfg));
  stEncCfg.u16EncW = pstP->u16EncW;
  stEncCfg.u16EncH = pstP->u16EncH;
  stEncCfg.u16Fps = pstP->u16Fps;
  stEncCfg.bTry444 = g_stCtl.stCfg.bChroma444;
  stEncCfg.u32AvgBps =
      (0u != pstP->u32CurBps) ? pstP->u32CurBps : af__lin_default_bps(pstP->u16Fps, stEncCfg.bTry444);
  iRc = af_lin_enc_open(&stEncCfg, &pstP->pstEnc, &pstP->bEff444);
  if (DM_SUCCESS != iRc)
  {
    dm_diag_inc(&g_stDiag.u64ErrCnt);
    DM_LOG_WARN("lin_stream enc_open failed disp=%u %ux%u rc=%d", (unsigned)u32DispId,
                (unsigned)pstP->u16EncW, (unsigned)pstP->u16EncH, iRc);
    return iRc;
  }
  if (0u == pstP->u32CurBps) { pstP->u32CurBps = af__lin_default_bps(pstP->u16Fps, pstP->bEff444); }
  iRc = af__lin_fill_cap_cfg(u32DispId, bIsVd, pstP, &stCapCfg);
  if (DM_SUCCESS != iRc)
  {
    dm_diag_inc(&g_stDiag.u64ErrCnt);
    DM_LOG_WARN("lin_stream portal/cap cfg failed disp=%u vd=%d rc=%d", (unsigned)u32DispId,
                (int)bIsVd, iRc);
    af__lin_pipe_close(pstP);
    return iRc;
  }
  iRc = af_lin_pw_cap_open(&stCapCfg, &pstP->pstCap);
  if (DM_SUCCESS != iRc)
  {
    dm_diag_inc(&g_stDiag.u64ErrCnt);
    DM_LOG_WARN("lin_stream pw_cap_open failed disp=%u vd=%d rc=%d", (unsigned)u32DispId,
                (int)bIsVd, iRc);
    af__lin_pipe_close(pstP);
    return iRc;
  }
  atomic_store_explicit(&g_stDiag.u32EncW, pstP->u16EncW, memory_order_relaxed);
  atomic_store_explicit(&g_stDiag.u32EncH, pstP->u16EncH, memory_order_relaxed);
  atomic_store_explicit(&g_stDiag.bChroma444, pstP->bEff444 ? DM_TRUE : DM_FALSE,
                        memory_order_relaxed);
  DM_LOG_INFO("lin_stream pipe open disp=%u vd=%d %ux%u@%u enc=%s 444=%d", (unsigned)u32DispId,
              (int)bIsVd, (unsigned)pstP->u16EncW, (unsigned)pstP->u16EncH,
              (unsigned)pstP->u16Fps,
              (NULL != pstP->pstEnc->pstOps) ? pstP->pstEnc->pstOps->pcName : "unknown",
              (int)pstP->bEff444);
  return DM_SUCCESS;
}

static void af__lin_deliver_vid(dm_in uint64 u64Gen, dm_in uint32 u32Flags, dm_in uint64 u64CapUs,
                                dm_io uint8 *pu8Data, dm_in uint32 u32Len)
{
  af_plat_vid_frame_st stOut;

  if (NULL == pu8Data) { return; }
  if (atomic_load(&g_stCtl.bStop) || (u64Gen != atomic_load(&g_stCtl.u64Gen)) ||
      (NULL == g_stCtl.stCfg.pfOnFrame))
  {
    dm_free_tag(pu8Data);
    return;
  }
  stOut.u64Gen = u64Gen; stOut.u32Flags = u32Flags; stOut.u64CaptureUs = u64CapUs;
  stOut.pu8Data = pu8Data; stOut.u32Len = u32Len;
  g_stCtl.stCfg.pfOnFrame(&stOut, g_stCtl.stCfg.pvUser);
}

static int af__lin_encode_and_emit(dm_io af__lin_pipe_st *pstP, dm_in bool_t bForceIdr,
                                   dm_in uint32 u32ExtraFlags)
{
  af_lin_enc_pkt_st stPkt;
  af_lin_hevc_conv_in_st stIn;
  af_lin_hevc_conv_out_st stOut;
  uint64 u64Gen = g_stCtl.stCfg.u64Gen;
  uint32 u32CurFlags = AF_VFLAG_CURSOR_VALID | (pstP->bEffNoCursor ? AF_VFLAG_NO_CURSOR : 0u);
  int iRc = DM_SUCCESS;

  if ((!pstP->stLastFrm.bValid) || (NULL == pstP->pstEnc)) { return DM_SUCCESS; }
  dm_diag_inc(&g_stDiag.u64FramesEnc);
  if (bForceIdr) { dm_diag_inc(&g_stDiag.u64IdrReq); }
  if (0u != (u32ExtraFlags & AF_VFLAG_IDLE_SHARP)) { dm_diag_inc(&g_stDiag.u64IdleSharp); }
  memset(&stPkt, 0, sizeof(stPkt));
  iRc = af_lin_enc_encode(pstP->pstEnc, &pstP->stLastFrm.stMeta, bForceIdr, &stPkt);
  if (DM_SUCCESS != iRc)
  {
    dm_diag_inc(&g_stDiag.u64ErrCnt);
    if (dm_diag_warn_allow(&g_stDiag.u64WarnNs, DM_DIAG_WARN_WIN_NS))
    {
      DM_LOG_WARN("lin_stream encode failed rc=%d (err=%llu)", iRc,
                  (unsigned long long)dm_diag_load(&g_stDiag.u64ErrCnt));
    }
    return iRc;
  }
  memset(&stIn, 0, sizeof(stIn));
  stIn.pu8AnnexB = stPkt.pu8AnnexB; stIn.uLen = stPkt.u32Len;
  stIn.u16EncW = pstP->u16EncW; stIn.u16EncH = pstP->u16EncH;
  stIn.bCleanPoint = stPkt.bIsKey; stIn.bChroma444 = pstP->bEff444;
  stIn.u32ExtraFlags = u32ExtraFlags | u32CurFlags;
  iRc = af_lin_hevc_convert_annexb(&pstP->stPs, &stIn, &stOut);
  dm_free_tag(stPkt.pu8AnnexB);
  if (DM_SUCCESS != iRc)
  {
    dm_diag_inc(&g_stDiag.u64ErrCnt);
    if (dm_diag_warn_allow(&g_stDiag.u64WarnNs, DM_DIAG_WARN_WIN_NS))
    {
      DM_LOG_WARN("lin_stream annexb convert failed rc=%d", iRc);
    }
    return iRc;
  }
  if (stOut.bIsKey) { dm_diag_inc(&g_stDiag.u64IdrOut); }
  if (NULL != stOut.pu8Config)
  {
    af__lin_deliver_vid(u64Gen, stOut.u32ConfigFlags, stPkt.u64CaptureUs, stOut.pu8Config,
                        stOut.u32ConfigLen);
  }
  af__lin_deliver_vid(u64Gen, stOut.u32FrameFlags, stPkt.u64CaptureUs, stOut.pu8Hvcc,
                      stOut.u32HvccLen);
  if (bForceIdr) { atomic_store(&g_stCtl.bForceIdr, DM_FALSE); }
  pstP->bHasEncoded = DM_TRUE;
  pstP->u64LastEncUs = dm_hrtime() / 1000ULL;
  if (0u != (u32ExtraFlags & AF_VFLAG_IDLE_SHARP)) { pstP->bIdleArmed = DM_FALSE; }
  else
  {
    pstP->bIdleArmed = DM_TRUE;
    pstP->u64IdleAtUs = pstP->u64LastEncUs + AF_LIN_IDLE_SHARP_US;
  }
  return DM_SUCCESS;
}

static bool_t af__lin_handle_ctrl(dm_io af__lin_pipe_st *pstP)
{
  uint32 u32Bps = atomic_exchange(&g_stCtl.u32PendingBps, 0u);
  uint32 u32NewDisp = atomic_exchange(&g_stCtl.u32PendingDisp, 0u);

  if ((0u != u32Bps) && (NULL != pstP->pstEnc))
  {
    pstP->u32CurBps = u32Bps;
    (void)af_lin_enc_set_bitrate(pstP->pstEnc, u32Bps);
  }
  if (0u != u32NewDisp)
  {
    uint64 u64Rev = atomic_exchange(&g_stCtl.u64PendingRev, 0u);
    int iSwRc = DM_SUCCESS;
    if (0u == u64Rev) { u64Rev = g_stCtl.stCfg.u64Revision + 1u; }
    g_stCtl.stCfg.u64Revision = u64Rev;
    atomic_store(&g_stCtl.bForceIdr, DM_TRUE);
    dm_diag_inc(&g_stDiag.u64SwitchCnt);
    iSwRc = af__lin_pipe_open(pstP, u32NewDisp, DM_TRUE);
    DM_LOG_INFO("lin_stream switch disp=%u rev=%llu rc=%d", (unsigned)u32NewDisp,
                (unsigned long long)u64Rev, iSwRc);
    af__lin_notify_source(u32NewDisp, u64Rev, iSwRc, pstP->u16EncW, pstP->u16EncH);
    if (DM_SUCCESS != iSwRc) { return DM_FALSE; }
  }
  return DM_TRUE;
}

static bool_t af__lin_wait_next_frame(dm_io af__lin_pipe_st *pstP, dm_in uint32 u32WaitMs)
{
  struct timespec stTs;
  bool_t bGotNew = DM_FALSE;

  (void)clock_gettime(CLOCK_REALTIME, &stTs);
  stTs.tv_sec += (time_t)(u32WaitMs / 1000u);
  stTs.tv_nsec += (long)((u32WaitMs % 1000u) * 1000000u);
  if (stTs.tv_nsec >= 1000000000L) { stTs.tv_sec += 1; stTs.tv_nsec -= 1000000000L; }
  pthread_mutex_lock(&g_stCtl.stFrmMtx);
  if ((!g_stCtl.bInboxDirty) && (!atomic_load(&g_stCtl.bStop)) &&
      (!atomic_load(&g_stCtl.bForceIdr)) && (0u == atomic_load(&g_stCtl.u32PendingDisp)) &&
      (0u == atomic_load(&g_stCtl.u32PendingBps)))
  {
    (void)pthread_cond_timedwait(&g_stCtl.stFrmCond, &g_stCtl.stFrmMtx, &stTs);
  }
  if (g_stCtl.bInboxDirty)
  {
    if (af__lin_slot_copy(&pstP->stLastFrm, &g_stCtl.stInbox.stMeta)) { bGotNew = DM_TRUE; }
    g_stCtl.bInboxDirty = DM_FALSE;
  }
  pthread_mutex_unlock(&g_stCtl.stFrmMtx);
  return bGotNew;
}

static bool_t af__lin_stream_step(dm_io af__lin_pipe_st *pstPipe)
{
  uint64 u64NowUs = 0u;
  uint64 u64MinUs = (pstPipe->u16Fps > 0u) ? (1000000ULL / (uint64)pstPipe->u16Fps) : 16666ULL;
  bool_t bGotNew = DM_FALSE;

  if (!af__lin_handle_ctrl(pstPipe)) { return DM_FALSE; }
  bGotNew = af__lin_wait_next_frame(pstPipe, 16u);
  if (atomic_load(&g_stCtl.bStop)) { return DM_TRUE; }
  u64NowUs = dm_hrtime() / 1000ULL;
  if (bGotNew && ((!pstPipe->bHasEncoded) || atomic_load(&g_stCtl.bForceIdr) ||
                  ((u64NowUs - pstPipe->u64LastEncUs) >= ((u64MinUs * 84ULL) / 100ULL))))
  {
    return (DM_SUCCESS == af__lin_encode_and_emit(pstPipe, atomic_load(&g_stCtl.bForceIdr), 0u))
               ? DM_TRUE
               : DM_FALSE;
  }
  if (pstPipe->bHasEncoded && atomic_load(&g_stCtl.bForceIdr))
  {
    return (DM_SUCCESS == af__lin_encode_and_emit(pstPipe, DM_TRUE, 0u)) ? DM_TRUE : DM_FALSE;
  }
  if (pstPipe->bIdleArmed && pstPipe->bHasEncoded && (u64NowUs >= pstPipe->u64IdleAtUs))
  {
    return (DM_SUCCESS == af__lin_encode_and_emit(pstPipe, DM_FALSE, AF_VFLAG_IDLE_SHARP))
               ? DM_TRUE
               : DM_FALSE;
  }
  return DM_TRUE;
}

static void af__lin_notify_exit(dm_in bool_t bFatal)
{
  af_plat_vid_stop_cb pfDone = NULL;
  void *pvUser = NULL;
  uint64 u64DoneGen = 0u;

  pthread_mutex_lock(&g_stCtl.stCbMtx);
  atomic_store(&g_stCtl.bActive, DM_FALSE);
  pfDone = g_stCtl.pfStopDone; pvUser = g_stCtl.pvStopUser; u64DoneGen = g_stCtl.u64StopGen;
  g_stCtl.pfStopDone = NULL; g_stCtl.pvStopUser = NULL;
  if (NULL != pfDone) { g_stCtl.u64DoneNotifiedGen = u64DoneGen; }
  pthread_mutex_unlock(&g_stCtl.stCbMtx);
  if (NULL != pfDone) { pfDone(u64DoneGen, DM_SUCCESS, pvUser); }
  else if (bFatal && (NULL != g_stCtl.stCfg.pfOnStopped))
  {
    g_stCtl.stCfg.pfOnStopped(g_stCtl.stCfg.u64Gen, DM_IO, g_stCtl.stCfg.pvUser);
  }
}

static void *af__lin_stream_thread(dm_io void *pvArg)
{
  af__lin_pipe_st stPipe;
  int iRc = DM_SUCCESS;
  bool_t bFatal = DM_FALSE;

  (void)pvArg;
  memset(&stPipe, 0, sizeof(stPipe));
  iRc = af__lin_pipe_open(&stPipe, g_stCtl.stCfg.u32DispId, DM_FALSE);
  pthread_mutex_lock(&g_stCtl.stStartMtx);
  g_stCtl.iStartRc = iRc;
  g_stCtl.bStartEff444 = stPipe.bEff444;
  g_stCtl.bStartEffNoCursor = stPipe.bEffNoCursor;
  g_stCtl.bStartDone = DM_TRUE;
  pthread_cond_signal(&g_stCtl.stStartCond);
  pthread_mutex_unlock(&g_stCtl.stStartMtx);

  while ((DM_SUCCESS == iRc) && (!atomic_load(&g_stCtl.bStop)))
  {
    if (!af__lin_stream_step(&stPipe)) { bFatal = DM_TRUE; break; }
  }
  af__lin_pipe_close(&stPipe);
  af_lin_portal_session_close();
  pthread_mutex_lock(&g_stCtl.stFrmMtx);
  af__lin_slot_free(&g_stCtl.stInbox);
  g_stCtl.bInboxDirty = DM_FALSE;
  pthread_mutex_unlock(&g_stCtl.stFrmMtx);
  if (DM_SUCCESS == iRc)
  {
    af_plat_stream_diag_st stS;
    af_plat_stream_diag_get(&stS);
    DM_LOG_INFO("lin_stream stop summary: cap=%llu enc=%llu drop=%llu idr=%llu/%llu sharp=%llu "
                "sw=%llu err=%llu fatal=%d",
                (unsigned long long)stS.u64FramesCap, (unsigned long long)stS.u64FramesEnc,
                (unsigned long long)stS.u64FramesDrop, (unsigned long long)stS.u64IdrReq,
                (unsigned long long)stS.u64IdrOut, (unsigned long long)stS.u64IdleSharp,
                (unsigned long long)stS.u64SwitchCnt, (unsigned long long)stS.u64ErrCnt,
                (int)bFatal);
    af__lin_notify_exit(bFatal);
  }
  return NULL;
}

/* ============================ 公开 af_plat.h 串流接口 ============================ */

static bool_t af__lin_is_cur_gen(dm_in uint64 u64Gen)
{
  return (atomic_load(&g_stCtl.bActive) && (u64Gen == atomic_load(&g_stCtl.u64Gen))) ? DM_TRUE
                                                                                      : DM_FALSE;
}

static void af__lin_reap_thread(void)
{
  if (g_stCtl.bThreadValid) { (void)pthread_join(g_stCtl.stThread, NULL); g_stCtl.bThreadValid = DM_FALSE; }
}

int af_plat_stream_start(dm_in const af_plat_stream_cfg_st *pstCfg, dm_out bool_t *pbEff444,
                         dm_out bool_t *pbEffNoCursor)
{
  struct timespec stTs;
  int iRc = DM_SUCCESS;

  if (NULL != pbEff444) { *pbEff444 = DM_FALSE; }
  if (NULL != pbEffNoCursor) { *pbEffNoCursor = DM_FALSE; }
  if ((NULL == pstCfg) || (NULL == pbEff444) || (0u == pstCfg->u16EncW) ||
      (0u == pstCfg->u16EncH) || (NULL == pstCfg->pfOnFrame))
  {
    return DM_INVALID;
  }
  if (atomic_load(&g_stCtl.bActive)) { return AF_ERR_STREAM_BUSY; }
  af__lin_reap_thread();
  g_stCtl.stCfg = *pstCfg;
  memset(&g_stDiag, 0, sizeof(g_stDiag));
  g_stCtl.bStartDone = DM_FALSE; g_stCtl.iStartRc = DM_TIMEOUT;
  g_stCtl.bStartEff444 = DM_FALSE; g_stCtl.bStartEffNoCursor = DM_FALSE;
  atomic_store(&g_stCtl.u64Gen, pstCfg->u64Gen);
  atomic_store(&g_stCtl.bStop, DM_FALSE);
  atomic_store(&g_stCtl.bForceIdr, DM_TRUE);
  atomic_store(&g_stCtl.u32PendingBps, 0u);
  atomic_store(&g_stCtl.u32PendingDisp, 0u);
  atomic_store(&g_stCtl.u64PendingRev, 0u);
  pthread_mutex_lock(&g_stCtl.stCbMtx);
  g_stCtl.pfStopDone = NULL; g_stCtl.pvStopUser = NULL;
  g_stCtl.u64StopGen = 0u; g_stCtl.u64DoneNotifiedGen = 0u;
  atomic_store(&g_stCtl.bActive, DM_TRUE);
  pthread_mutex_unlock(&g_stCtl.stCbMtx);

  if (0 != pthread_create(&g_stCtl.stThread, NULL, af__lin_stream_thread, NULL))
  {
    atomic_store(&g_stCtl.bActive, DM_FALSE);
    return DM_FAILD;
  }
  g_stCtl.bThreadValid = DM_TRUE;
  (void)clock_gettime(CLOCK_REALTIME, &stTs);
  stTs.tv_sec += AF_LIN_START_WAIT_SEC;
  pthread_mutex_lock(&g_stCtl.stStartMtx);
  while (!g_stCtl.bStartDone)
  {
    if (ETIMEDOUT == pthread_cond_timedwait(&g_stCtl.stStartCond, &g_stCtl.stStartMtx, &stTs)) { break; }
  }
  iRc = g_stCtl.bStartDone ? g_stCtl.iStartRc : DM_TIMEOUT;
  pthread_mutex_unlock(&g_stCtl.stStartMtx);
  if (DM_SUCCESS != iRc)
  {
    af_lin_portal_session_cancel();
    atomic_store(&g_stCtl.bStop, DM_TRUE);
    af__lin_wake_loop();
    af__lin_reap_thread();
    atomic_store(&g_stCtl.bActive, DM_FALSE);
    return iRc;
  }
  *pbEff444 = g_stCtl.bStartEff444;
  if (NULL != pbEffNoCursor) { *pbEffNoCursor = g_stCtl.bStartEffNoCursor; }
  af__lin_notify_source(g_stCtl.stCfg.u32DispId, g_stCtl.stCfg.u64Revision, DM_SUCCESS,
                        g_stCtl.stCfg.u16EncW, g_stCtl.stCfg.u16EncH);
  return DM_SUCCESS;
}

void af_plat_stream_stop_async(dm_in uint64 u64Gen, dm_in af_plat_vid_stop_cb pfOnDone,
                               dm_io void *pvUser)
{
  bool_t bCallNow = DM_FALSE;

  af_lin_portal_session_cancel();
  pthread_mutex_lock(&g_stCtl.stCbMtx);
  if ((0u == u64Gen) || (u64Gen != atomic_load(&g_stCtl.u64Gen)) ||
      (u64Gen == g_stCtl.u64DoneNotifiedGen))
  {
    pthread_mutex_unlock(&g_stCtl.stCbMtx);
    return;
  }
  if (!atomic_load(&g_stCtl.bActive))
  {
    g_stCtl.u64DoneNotifiedGen = u64Gen;
    bCallNow = DM_TRUE;
  }
  else
  {
    g_stCtl.pfStopDone = pfOnDone; g_stCtl.pvStopUser = pvUser; g_stCtl.u64StopGen = u64Gen;
    atomic_store(&g_stCtl.bStop, DM_TRUE);
    af__lin_wake_loop();
  }
  pthread_mutex_unlock(&g_stCtl.stCbMtx);
  if (bCallNow && (NULL != pfOnDone)) { pfOnDone(u64Gen, DM_SUCCESS, pvUser); }
}

void af_plat_stream_stop_sync(void)
{
  af_lin_portal_session_cancel();
  atomic_store(&g_stCtl.bStop, DM_TRUE);
  af__lin_wake_loop();
  af__lin_reap_thread();
  pthread_mutex_lock(&g_stCtl.stCbMtx);
  atomic_store(&g_stCtl.bActive, DM_FALSE);
  g_stCtl.pfStopDone = NULL; g_stCtl.pvStopUser = NULL;
  pthread_mutex_unlock(&g_stCtl.stCbMtx);
  af_lin_portal_session_close();
}

void af_plat_stream_force_idr(dm_in uint64 u64Gen)
{
  if (af__lin_is_cur_gen(u64Gen)) { atomic_store(&g_stCtl.bForceIdr, DM_TRUE); af__lin_wake_loop(); }
}

void af_plat_stream_switch_source(dm_in uint64 u64Gen, dm_in uint32 u32NewDispId,
                                  dm_in uint64 u64Revision)
{
  if (af__lin_is_cur_gen(u64Gen) && (0u != u32NewDispId))
  {
    atomic_store(&g_stCtl.u64PendingRev, u64Revision);
    atomic_store(&g_stCtl.u32PendingDisp, u32NewDispId);
    af__lin_wake_loop();
  }
}

void af_plat_stream_switch_disp(dm_in uint64 u64Gen, dm_in uint32 u32NewDispId)
{
  af_plat_stream_switch_source(u64Gen, u32NewDispId, 0u);
}

void af_plat_stream_set_bitrate(dm_in uint64 u64Gen, dm_in uint32 u32AvgBps)
{
  if (af__lin_is_cur_gen(u64Gen) && (0u != u32AvgBps))
  {
    atomic_store(&g_stCtl.u32PendingBps, u32AvgBps);
    af__lin_wake_loop();
  }
}

void af_plat_stream_note_remote_input(void) { atomic_store(&g_stCtl.u64RemoteInNs, dm_hrtime()); }
