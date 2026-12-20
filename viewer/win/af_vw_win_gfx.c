/**
 * @file    af_vw_win_gfx.c
 * @brief   Windows 控端独立 MTA 解码渲染线程主循环、低延迟有界帧队列与串流窗生命周期管理。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "vw_win_gfx"

#include "af_vw_win_gfx_internal.h"

#include <process.h>
#include <stdio.h>
#include <string.h>

static af_vw_win_gfx_ctx_st g_stGfx = {.stQLock = SRWLOCK_INIT, .stHitLock = SRWLOCK_INIT};

af_vw_win_gfx_ctx_st *af_vw_win_gfx_ctx(void) { return &g_stGfx; }

void af_vw_win_gfx_signal_wake(void) {
  AcquireSRWLockShared(&g_stGfx.stQLock);
  if (NULL != g_stGfx.hWakeEv) { (void)SetEvent(g_stGfx.hWakeEv); }
  ReleaseSRWLockShared(&g_stGfx.stQLock);
}

/* ---- 1. Annex-B 拼包、CONFIG 解析、送帧与独立 MTA 解码线程主循环 ---- */

static void af__append_annexb(dm_io uint8 *pu8Dst, dm_io uint32 *pu32Pos, dm_in uint32 u32Cap,
                              dm_in const uint8 *pu8Nalu, dm_in uint32 u32Len) {
  if ((NULL == pu8Nalu) || (0u == u32Len) || ((*pu32Pos + 4u + u32Len) > u32Cap)) { return; }
  pu8Dst[(*pu32Pos)++] = 0u;
  pu8Dst[(*pu32Pos)++] = 0u;
  pu8Dst[(*pu32Pos)++] = 0u;
  pu8Dst[(*pu32Pos)++] = 1u;
  memcpy(pu8Dst + *pu32Pos, pu8Nalu, (size_t)u32Len);
  *pu32Pos += u32Len;
}

static bool_t af__is_annexb_prefix(dm_in const uint8 *pu8Data, dm_in uint32 u32Len) {
  if ((NULL == pu8Data) || (u32Len < 4u)) { return DM_FALSE; }
  if ((0u == pu8Data[0]) && (0u == pu8Data[1])) {
    if ((1u == pu8Data[2]) || ((0u == pu8Data[2]) && (1u == pu8Data[3]))) { return DM_TRUE; }
  }
  return DM_FALSE;
}

static void af__dec_handle_config(dm_io af_vw_dec_rt_st *pstRt, dm_in const uint8 *pu8Data, dm_in uint32 u32Len) {
  af_dp_vid_config_t stCfg;
  bool_t bSizeChg = DM_FALSE;
  if (AF_DP_OK != af_dp_vid_config_decode(&stCfg, pu8Data, (size_t)u32Len)) { return; }
  bSizeChg = ((stCfg.width != pstRt->u16SrcW) || (stCfg.height != pstRt->u16SrcH)) ? DM_TRUE : DM_FALSE;
  pstRt->u16SrcW = stCfg.width;
  pstRt->u16SrcH = stCfg.height;
  atomic_store_explicit(&g_stGfx.a32SrcW, (uint32)stCfg.width, memory_order_relaxed);
  atomic_store_explicit(&g_stGfx.a32SrcH, (uint32)stCfg.height, memory_order_relaxed);
  pstRt->u32PsLen = 0u;
  af__append_annexb(pstRt->au8PsAnnexB, &pstRt->u32PsLen, AF_VW_PS_CACHE_MAX, stCfg.vps, stCfg.vps_len);
  af__append_annexb(pstRt->au8PsAnnexB, &pstRt->u32PsLen, AF_VW_PS_CACHE_MAX, stCfg.sps, stCfg.sps_len);
  af__append_annexb(pstRt->au8PsAnnexB, &pstRt->u32PsLen, AF_VW_PS_CACHE_MAX, stCfg.pps, stCfg.pps_len);
  pstRt->bHasConfig = (pstRt->u32PsLen > 0u) ? DM_TRUE : DM_FALSE;
  pstRt->bSentPsOnce = DM_FALSE;
  (void)af_vw_win_gfx_parse_sps_vui(stCfg.sps, (uint32)stCfg.sps_len, &pstRt->u32SpsNomRange,
                                    &pstRt->bSpsHasMatrix, &pstRt->bSpsMatrixBt601);
  if ((!pstRt->bLoggedConfig) || bSizeChg) {
    UINT32 u32Nom = 0u;
    bool_t bBt601 = DM_FALSE;
    af_vw_win_gfx_dec_resolve_cs(pstRt, &u32Nom, &bBt601);
    pstRt->bLoggedConfig = DM_TRUE;
    DM_LOG_INFO("[vw_win_gfx] hevc config: %ux%u vps=%u sps=%u pps=%u annexb=%u range=%s matrix=%s",
                (unsigned)stCfg.width, (unsigned)stCfg.height, (unsigned)stCfg.vps_len,
                (unsigned)stCfg.sps_len, (unsigned)stCfg.pps_len, (unsigned)pstRt->u32PsLen,
                af_vw_win_gfx_nom_range_name(u32Nom), bBt601 ? "bt601" : "bt709");
  }
}

static void af__dec_feed_frame(dm_io af_vw_dec_rt_st *pstRt, dm_in const af_vw_vid_q_item_st *pstItem) {
  IMFSample *pSample = NULL;
  IMFMediaBuffer *pBuf = NULL;
  BYTE *pDst = NULL;
  bool_t bKey = (0u != (pstItem->u32Flags & AF_VFLAG_KEYFRAME)) ? DM_TRUE : DM_FALSE;
  bool_t bNeedPs = (bKey || (!pstRt->bSentPsOnce)) && (pstRt->u32PsLen > 0u);
  bool_t bHvcc = DM_FALSE;
  bool_t bAnnexB = DM_FALSE;
  uint32 u32Need = 0u, u32Pos = 0u, u32Off = 0u;
  HRESULT hr = S_OK;

  if (NULL == pstRt->pDec) { return; }
  if ((!pstRt->bHasKeyframe) && (!bKey)) {
    if (dm_diag_warn_allow(&pstRt->stIdrReqNs, AF_VW_IDR_REQ_WIN_NS)) {
      DM_LOG_WARN("[vw_win_gfx] drop non-keyframe before first IDR gen=%llu, requesting IDR",
                  (unsigned long long)pstRt->u64Gen);
      af_client_req_idr();
    }
    return;
  }
  bHvcc = (AF_DP_OK == af_dp_hvcc_validate(pstItem->pu8Data, (size_t)pstItem->u32Len)) ? DM_TRUE : DM_FALSE;
  if (!bHvcc) { bAnnexB = af__is_annexb_prefix(pstItem->pu8Data, pstItem->u32Len); }
  if ((!bHvcc) && (!bAnnexB)) {
    af_vw_win_gfx_dec_warn_hr(pstRt, "InvalidHevcPayload", E_INVALIDARG);
    return;
  }
  u32Need = pstItem->u32Len + (bNeedPs ? pstRt->u32PsLen : 0u) + 16u;
  if (FAILED(MFCreateSample(&pSample)) || FAILED(MFCreateMemoryBuffer(u32Need, &pBuf)) ||
      FAILED(IMFMediaBuffer_Lock(pBuf, &pDst, NULL, NULL))) {
    af_vw_win_gfx_rel((void **)&pBuf);
    af_vw_win_gfx_rel((void **)&pSample);
    return;
  }
  if (bNeedPs) {
    memcpy(pDst, pstRt->au8PsAnnexB, (size_t)pstRt->u32PsLen);
    u32Pos += pstRt->u32PsLen;
  }
  if (bHvcc) {
    while ((u32Off + 4u) <= pstItem->u32Len) {
      uint32 u32Nl = (((uint32)pstItem->pu8Data[u32Off]) << 24u) |
                     (((uint32)pstItem->pu8Data[u32Off + 1u]) << 16u) |
                     (((uint32)pstItem->pu8Data[u32Off + 2u]) << 8u) |
                     (uint32)pstItem->pu8Data[u32Off + 3u];
      u32Off += 4u;
      if ((0u == u32Nl) || ((u32Off + u32Nl) > pstItem->u32Len)) { break; }
      af__append_annexb(pDst, &u32Pos, u32Need, pstItem->pu8Data + u32Off, u32Nl);
      u32Off += u32Nl;
    }
  } else {
    memcpy(pDst + u32Pos, pstItem->pu8Data, (size_t)pstItem->u32Len);
    u32Pos += pstItem->u32Len;
  }
  (void)IMFMediaBuffer_Unlock(pBuf);
  (void)IMFMediaBuffer_SetCurrentLength(pBuf, u32Pos);
  (void)IMFSample_AddBuffer(pSample, pBuf);
  (void)IMFSample_SetSampleTime(pSample, (LONGLONG)(pstItem->u64CaptureUs * 10ULL));
  if (bKey) { (void)IMFSample_SetUINT32(pSample, &MFSampleExtension_CleanPoint, 1u); }

  if (u32Pos > 0u) {
    if (pstRt->bIsAsync && (NULL != pstRt->pstAsyncCb)) {
      (void)atomic_fetch_sub_explicit(&pstRt->pstAsyncCb->a32NeedInput, 1u, memory_order_acq_rel);
    }
    hr = IMFTransform_ProcessInput(pstRt->pDec, 0u, pSample, 0u);
    if ((MF_E_NOTACCEPTING == hr) && (!pstRt->bIsAsync)) {
      af_vw_win_gfx_dec_drain_output(pstRt, DM_FALSE);
      hr = IMFTransform_ProcessInput(pstRt->pDec, 0u, pSample, 0u);
    }
    if (SUCCEEDED(hr)) {
      if (bKey) { pstRt->bHasKeyframe = DM_TRUE; }
      if (bNeedPs) { pstRt->bSentPsOnce = DM_TRUE; }
      if (!pstRt->bIsAsync) { af_vw_win_gfx_dec_drain_output(pstRt, DM_FALSE); }
    } else {
      af_vw_win_gfx_dec_warn_hr(pstRt, "ProcessInput", hr);
      if (pstRt->u64DecErrCnt >= 3u) { af_vw_win_gfx_dec_report_444_fallback(pstRt, "ProcessInput", hr); }
    }
  }
  af_vw_win_gfx_rel((void **)&pBuf);
  af_vw_win_gfx_rel((void **)&pSample);
}

static bool_t af__dec_pop_frame(dm_in uint64 u64Gen, dm_in bool_t bAllowVideo,
                                dm_out af_vw_vid_q_item_st *pstOut) {
  bool_t bGot = DM_FALSE;
  uint32 i = 0u;
  AcquireSRWLockExclusive(&g_stGfx.stQLock);
  if ((g_stGfx.u64QGen == u64Gen) && (g_stGfx.u32QCnt > 0u)) {
    bool_t bHeadIsCfg = (0u != (g_stGfx.astQ[0].u32Flags & AF_VFLAG_CONFIG)) ? DM_TRUE : DM_FALSE;
    if (bHeadIsCfg || bAllowVideo) {
      *pstOut = g_stGfx.astQ[0];
      for (i = 1u; i < g_stGfx.u32QCnt; i++) { g_stGfx.astQ[i - 1u] = g_stGfx.astQ[i]; }
      g_stGfx.u32QCnt--;
      memset(&g_stGfx.astQ[g_stGfx.u32QCnt], 0, sizeof(g_stGfx.astQ[0]));
      bGot = DM_TRUE;
    }
  }
  ReleaseSRWLockExclusive(&g_stGfx.stQLock);
  return bGot;
}

static unsigned __stdcall af__dec_thread_proc(void *pvArg) {
  HRESULT hrCo = CoInitializeEx(NULL, COINIT_MULTITHREADED);
  bool_t bMfUp = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE)) ? DM_TRUE : DM_FALSE;
  af_vw_dec_rt_st stRt;
  (void)pvArg;

  memset(&stRt, 0, sizeof(stRt));
  stRt.u64Gen = g_stGfx.u64UiGen;
  stRt.u16SrcW = g_stGfx.u16InitSrcW;
  stRt.u16SrcH = g_stGfx.u16InitSrcH;
  stRt.u32CurWinW = (g_stGfx.u32InitWinW > 0u) ? g_stGfx.u32InitWinW : 1280u;
  stRt.u32CurWinH = (g_stGfx.u32InitWinH > 0u) ? g_stGfx.u32InitWinH : 720u;
  stRt.bWant444 = g_stGfx.bWant444;

  if (bMfUp) { af_vw_win_gfx_dec_open_mft(&stRt); }

  while (!atomic_load_explicit(&g_stGfx.abStopDec, memory_order_acquire)) {
    bool_t bDidWork = DM_FALSE;
    bool_t bAllowVideo = DM_TRUE;
    af_vw_vid_q_item_st stItem;

    if (atomic_load_explicit(&g_stGfx.abResizeDirty, memory_order_acquire)) {
      bool_t bReblit = DM_FALSE;
      if (stRt.bHasLastFrame && (NULL != stRt.pLastTex)) {
        af_vw_win_gfx_dec_blit_and_present(&stRt, stRt.pLastTex, 0u, "resize_reblit");
        bReblit = DM_TRUE;
      } else {
        af_vw_win_gfx_dec_apply_resize_if_dirty(&stRt);
        af_client_req_idr();
      }
      DM_LOG_INFO("[vw_win_gfx] resize_reblit cur_win=%ux%u reblit=%d",
                  (unsigned)stRt.u32CurWinW, (unsigned)stRt.u32CurWinH, bReblit ? 1 : 0);
      bDidWork = DM_TRUE;
    }

    if (stRt.bIsAsync && (NULL != stRt.pDec) && (NULL != stRt.pstAsyncCb)) {
      while ((!atomic_load_explicit(&g_stGfx.abStopDec, memory_order_acquire)) &&
             (atomic_load_explicit(&stRt.pstAsyncCb->a32HaveOutput, memory_order_acquire) > 0u)) {
        (void)atomic_fetch_sub_explicit(&stRt.pstAsyncCb->a32HaveOutput, 1u, memory_order_acq_rel);
        af_vw_win_gfx_dec_drain_output(&stRt, DM_TRUE);
        bDidWork = DM_TRUE;
      }
      bAllowVideo = (atomic_load_explicit(&stRt.pstAsyncCb->a32NeedInput, memory_order_acquire) > 0u)
                        ? DM_TRUE
                        : DM_FALSE;
    }

    if (af__dec_pop_frame(stRt.u64Gen, bAllowVideo, &stItem)) {
      bDidWork = DM_TRUE;
      if (0u != (stItem.u32Flags & AF_VFLAG_CONFIG)) {
        af__dec_handle_config(&stRt, stItem.pu8Data, stItem.u32Len);
      } else {
        af__dec_feed_frame(&stRt, &stItem);
      }
      if (NULL != stItem.pu8Data) { dm_free_tag(stItem.pu8Data); }
    }

    if (!bDidWork) {
      if (NULL != g_stGfx.hWakeEv) {
        (void)WaitForSingleObject(g_stGfx.hWakeEv, AF_VW_DEC_WAIT_MS);
      } else {
        Sleep(10u);
      }
    }
  }

  af_vw_win_gfx_dec_close_mft(&stRt);
  if (bMfUp) { (void)MFShutdown(); }
  if (SUCCEEDED(hrCo)) { CoUninitialize(); }
  return 0u;
}

/* ---- 2. 低延迟有界帧入队（<50us 绝不阻塞收包线程） ---- */

static void af__free_buf_list(dm_io uint8 **ppu8List, dm_in uint32 u32Cnt) {
  uint32 i = 0u;
  for (i = 0u; i < u32Cnt; i++) {
    if (NULL != ppu8List[i]) { dm_free_tag(ppu8List[i]); }
  }
}

static uint32 af__q_take_all_locked(dm_out uint8 **ppu8Out) {
  uint32 u32Cnt = g_stGfx.u32QCnt;
  uint32 i = 0u;
  for (i = 0u; i < u32Cnt; i++) { ppu8Out[i] = g_stGfx.astQ[i].pu8Data; }
  memset(g_stGfx.astQ, 0, sizeof(g_stGfx.astQ));
  g_stGfx.u32QCnt = 0u;
  return u32Cnt;
}

static void af__q_evict_slot_locked(dm_in uint32 u32Idx, dm_out uint8 **ppu8Drop) {
  uint32 i = 0u;
  *ppu8Drop = g_stGfx.astQ[u32Idx].pu8Data;
  for (i = u32Idx + 1u; i < g_stGfx.u32QCnt; i++) { g_stGfx.astQ[i - 1u] = g_stGfx.astQ[i]; }
  g_stGfx.u32QCnt--;
  memset(&g_stGfx.astQ[g_stGfx.u32QCnt], 0, sizeof(g_stGfx.astQ[0]));
}

static void af__q_evict_for_key_locked(dm_out uint8 **ppu8Drop, dm_io uint32 *pu32DropCnt) {
  uint32 u32Keep = 0u, i = 0u;
  for (i = 0u; i < g_stGfx.u32QCnt; i++) {
    if (0u != (g_stGfx.astQ[i].u32Flags & AF_VFLAG_CONFIG)) {
      if (u32Keep != i) { g_stGfx.astQ[u32Keep] = g_stGfx.astQ[i]; }
      u32Keep++;
    } else if (*pu32DropCnt < AF_VW_DEC_Q_CAP) {
      ppu8Drop[(*pu32DropCnt)++] = g_stGfx.astQ[i].pu8Data;
    }
  }
  g_stGfx.u32QCnt = u32Keep;
  if (g_stGfx.u32QCnt >= AF_VW_DEC_Q_CAP) {
    af__q_evict_slot_locked(0u, &ppu8Drop[(*pu32DropCnt)++]);
  }
}

static void af__q_evict_for_delta_locked(dm_io uint8 **ppu8Copy, dm_out uint8 **ppu8Drop,
                                         dm_io uint32 *pu32DropCnt) {
  int iEv = -1;
  uint32 i = 0u;
  for (i = 0u; i < g_stGfx.u32QCnt; i++) {
    if (0u == (g_stGfx.astQ[i].u32Flags & (AF_VFLAG_CONFIG | AF_VFLAG_KEYFRAME))) {
      iEv = (int)i;
      break;
    }
  }
  if (iEv < 0) {
    for (i = 0u; i < g_stGfx.u32QCnt; i++) {
      if (0u == (g_stGfx.astQ[i].u32Flags & AF_VFLAG_CONFIG)) { iEv = (int)i; break; }
    }
  }
  if (iEv >= 0) {
    af__q_evict_slot_locked((uint32)iEv, &ppu8Drop[(*pu32DropCnt)++]);
  } else {
    ppu8Drop[(*pu32DropCnt)++] = *ppu8Copy;
    *ppu8Copy = NULL;
  }
}

static void af__q_make_room_locked(dm_in bool_t bInKey, dm_in bool_t bInCfg, dm_io uint8 **ppu8Copy,
                                   dm_out uint8 **ppu8Drop, dm_io uint32 *pu32DropCnt) {
  if (bInKey) {
    /* 满队来新关键帧：保留所有 CONFIG，丢弃旧非配置帧立刻追最新 IDR */
    af__q_evict_for_key_locked(ppu8Drop, pu32DropCnt);
  } else if (bInCfg) {
    /* 满队来 CONFIG：优先驱逐最早非 CONFIG 槽，否则驱逐最早旧 CONFIG */
    uint32 u32Ev = 0u, i = 0u;
    for (i = 0u; i < g_stGfx.u32QCnt; i++) {
      if (0u == (g_stGfx.astQ[i].u32Flags & AF_VFLAG_CONFIG)) { u32Ev = i; break; }
    }
    af__q_evict_slot_locked(u32Ev, &ppu8Drop[(*pu32DropCnt)++]);
  } else {
    /* 满队来普通帧：先丢最早非 CONFIG 普通帧，其次最早非 CONFIG 槽，绝不丢 CONFIG */
    af__q_evict_for_delta_locked(ppu8Copy, ppu8Drop, pu32DropCnt);
  }
}

int af_vw_win_gfx_submit(dm_in const af_cli_vid_frame_st *pstFrame) {
  uint8 *pu8Copy = NULL;
  uint8 *apu8Drop[AF_VW_DEC_Q_CAP];
  uint32 u32DropCnt = 0u;
  bool_t bInCfg = DM_FALSE;
  bool_t bInKey = DM_FALSE;

  if ((NULL == pstFrame) || (NULL == pstFrame->pu8Data) || (0u == pstFrame->u32Len)) { return DM_INVALID; }
  if ((!atomic_load_explicit(&g_stGfx.abAccepting, memory_order_acquire)) ||
      (pstFrame->u64Gen != atomic_load_explicit(&g_stGfx.a64ActiveGen, memory_order_acquire))) {
    return DM_SUCCESS;
  }
  af_vw_win_gfx_update_remote_cursor_flag(pstFrame->u32Flags);
  pu8Copy = (uint8 *)dm_malloc_tag((size_t)pstFrame->u32Len, AF_TAG_VIEWER_GFX);
  if (NULL == pu8Copy) { return DM_ALLOC; }
  memcpy(pu8Copy, pstFrame->pu8Data, (size_t)pstFrame->u32Len);

  bInCfg = (0u != (pstFrame->u32Flags & AF_VFLAG_CONFIG)) ? DM_TRUE : DM_FALSE;
  bInKey = (0u != (pstFrame->u32Flags & AF_VFLAG_KEYFRAME)) ? DM_TRUE : DM_FALSE;

  AcquireSRWLockExclusive(&g_stGfx.stQLock);
  if ((!g_stGfx.bQAccept) || (pstFrame->u64Gen != g_stGfx.u64QGen)) {
    ReleaseSRWLockExclusive(&g_stGfx.stQLock);
    dm_free_tag(pu8Copy);
    return DM_SUCCESS;
  }
  if (g_stGfx.u32QCnt >= AF_VW_DEC_Q_CAP) {
    af__q_make_room_locked(bInKey, bInCfg, &pu8Copy, apu8Drop, &u32DropCnt);
  }
  if ((NULL != pu8Copy) && (g_stGfx.u32QCnt < AF_VW_DEC_Q_CAP)) {
    af_vw_vid_q_item_st *pstSlot = &g_stGfx.astQ[g_stGfx.u32QCnt++];
    pstSlot->pu8Data = pu8Copy;
    pstSlot->u32Len = pstFrame->u32Len;
    pstSlot->u32Flags = pstFrame->u32Flags;
    pstSlot->u64CaptureUs = pstFrame->u64CaptureUs;
    pstSlot->u16W = pstFrame->u16Width;
    pstSlot->u16H = pstFrame->u16Height;
    pu8Copy = NULL;
  }
  if (NULL != g_stGfx.hWakeEv) { (void)SetEvent(g_stGfx.hWakeEv); }
  ReleaseSRWLockExclusive(&g_stGfx.stQLock);

  af__free_buf_list(apu8Drop, u32DropCnt);
  if (NULL != pu8Copy) { dm_free_tag(pu8Copy); }
  return DM_SUCCESS;
}

/* ---- 3. 串流窗生命周期（打开/关闭/预缓冲衔接与对外入口） ---- */

static bool_t af__q_should_keep_locked(dm_in uint64 u64Gen, dm_in uint64 u64PreserveGen) {
  return (((0u != u64PreserveGen) && (g_stGfx.u64QGen == u64PreserveGen)) ||
          ((0u != u64Gen) && (0u != g_stGfx.u64QGen) && (g_stGfx.u64QGen != u64Gen)))
             ? DM_TRUE
             : DM_FALSE;
}

static void af__q_abort_gen(dm_in uint64 u64Gen, dm_in bool_t bClearGen) {
  uint8 *apu8Drop[AF_VW_DEC_Q_CAP];
  uint32 u32DropCnt = 0u;
  AcquireSRWLockExclusive(&g_stGfx.stQLock);
  if (g_stGfx.u64QGen == u64Gen) {
    g_stGfx.bQAccept = DM_FALSE;
    if (bClearGen) {
      g_stGfx.u64QGen = 0ULL;
      atomic_store_explicit(&g_stGfx.a64ActiveGen, 0ULL, memory_order_release);
    }
    atomic_store_explicit(&g_stGfx.abAccepting, DM_FALSE, memory_order_release);
    u32DropCnt = af__q_take_all_locked(apu8Drop);
  }
  ReleaseSRWLockExclusive(&g_stGfx.stQLock);
  af__free_buf_list(apu8Drop, u32DropCnt);
}

static void af__close_on_ui_impl(dm_in uint64 u64Gen, dm_in uint64 u64PreserveGen) {
  HWND hOld = NULL;
  HANDLE hEv = NULL;
  uint8 *apu8Rem[AF_VW_DEC_Q_CAP];
  uint32 u32Rem = 0u;
  bool_t bWasOpen = DM_FALSE;
  bool_t bDecExited = DM_TRUE;

  if ((0u != u64Gen) && (u64Gen != g_stGfx.u64UiGen)) {
    af__q_abort_gen(u64Gen, DM_TRUE);
    return;
  }
  af_vw_win_input_on_focus_lost();
  af_vw_win_input_set_stream_hwnd(NULL);
  af_vw_win_bind_hud_wv(NULL, NULL, NULL);
  atomic_store_explicit(&g_stGfx.abRemoteCursorBaked, DM_FALSE, memory_order_release);
  if (g_stGfx.bSleepInhibited) {
    (void)SetThreadExecutionState(ES_CONTINUOUS);
    g_stGfx.bSleepInhibited = DM_FALSE;
  }
  g_stGfx.pHudComp = NULL;
  g_stGfx.pHudCtrl = NULL;

  bWasOpen = g_stGfx.bStreamOpen;
  g_stGfx.bStreamOpen = DM_FALSE;
  g_stGfx.bFullscreen = DM_FALSE;
  g_stGfx.bHasSavedPlace = DM_FALSE;
  g_stGfx.dwSavedStyle = 0u;
  g_stGfx.dwSavedExStyle = 0u;
  memset(&g_stGfx.stSavedPlace, 0, sizeof(g_stGfx.stSavedPlace));
  g_stGfx.u64UiGen = 0u;
  atomic_store_explicit(&g_stGfx.abStopDec, DM_TRUE, memory_order_release);

  /* 1. 置停机标志并唤醒解码线程（仅持微秒级队列锁，绝不清空已预缓冲的新世代帧） */
  AcquireSRWLockExclusive(&g_stGfx.stQLock);
  if (!af__q_should_keep_locked(u64Gen, u64PreserveGen)) {
    g_stGfx.bQAccept = DM_FALSE;
    g_stGfx.u64QGen = 0ULL;
    atomic_store_explicit(&g_stGfx.abAccepting, DM_FALSE, memory_order_release);
    atomic_store_explicit(&g_stGfx.a64ActiveGen, 0ULL, memory_order_release);
  }
  if (NULL != g_stGfx.hWakeEv) { (void)SetEvent(g_stGfx.hWakeEv); }
  ReleaseSRWLockExclusive(&g_stGfx.stQLock);

  /* 2. 等待独立 MTA 解码线程退出（无同步 SendMessage，数毫秒内退出） */
  if (NULL != g_stGfx.hDecThread) {
    DWORD dwW = WaitForSingleObject(g_stGfx.hDecThread, AF_VW_DEC_JOIN_MS);
    if (WAIT_OBJECT_0 != dwW) {
      bDecExited = DM_FALSE;
      DM_LOG_WARN("[vw_win_gfx] decode thread join timeout dw=%lu", (unsigned long)dwW);
    }
    (void)CloseHandle(g_stGfx.hDecThread);
    g_stGfx.hDecThread = NULL;
  }

  /* 3. 解码线程退出后回收残留队列（保留新世代预缓冲）、关闭事件、释放 D3D11/DComp 并销毁窗口 */
  AcquireSRWLockExclusive(&g_stGfx.stQLock);
  if (!af__q_should_keep_locked(u64Gen, u64PreserveGen)) { u32Rem = af__q_take_all_locked(apu8Rem); }
  if (bDecExited) {
    hEv = g_stGfx.hWakeEv;
    g_stGfx.hWakeEv = NULL;
  }
  ReleaseSRWLockExclusive(&g_stGfx.stQLock);

  af__free_buf_list(apu8Rem, u32Rem);
  if (NULL != hEv) { (void)CloseHandle(hEv); }
  if (bDecExited) { af_vw_win_gfx_release_d3d_dcomp_on_ui(); }

  hOld = g_stGfx.hStreamWnd;
  g_stGfx.hStreamWnd = NULL;
  if (NULL != hOld) { (void)DestroyWindow(hOld); }
  if (bWasOpen) { af_vw_win_win_cnt_delta(-1); }
}

static void af__ensure_stream_class_reg(dm_in HINSTANCE hInst) {
  WNDCLASSEXW stWc;
  if (g_stGfx.bClassReg) { return; }
  memset(&stWc, 0, sizeof(stWc));
  stWc.cbSize = (UINT)sizeof(stWc);
  stWc.lpfnWndProc = af_vw_win_gfx_stream_wnd_proc;
  stWc.hInstance = hInst;
  stWc.hIcon = af_vw_win_load_app_icon(hInst, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
  stWc.hIconSm = af_vw_win_load_app_icon(hInst, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON));
  stWc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
  stWc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
  stWc.lpszClassName = AF_VW_STRM_CLASS;
  (void)RegisterClassExW(&stWc);
  g_stGfx.bClassReg = DM_TRUE;
}

static void af__init_stream_ui_state(dm_in HINSTANCE hInst, dm_in const af_vw_win_open_req_st *pstReq) {
  RECT stRc;
  HICON hIconBig = af_vw_win_load_app_icon(hInst, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
  HICON hIconSm = af_vw_win_load_app_icon(hInst, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON));
  if (NULL != hIconBig) { (void)SendMessageW(g_stGfx.hStreamWnd, WM_SETICON, ICON_BIG, (LPARAM)hIconBig); }
  if (NULL != hIconSm) { (void)SendMessageW(g_stGfx.hStreamWnd, WM_SETICON, ICON_SMALL, (LPARAM)hIconSm); }
  GetClientRect(g_stGfx.hStreamWnd, &stRc);
  g_stGfx.u64UiGen = pstReq->u64Gen;
  g_stGfx.u16InitSrcW = pstReq->u16W;
  g_stGfx.u16InitSrcH = pstReq->u16H;
  g_stGfx.bWant444 = pstReq->bChroma444;
  g_stGfx.u32InitWinW = (stRc.right > stRc.left) ? (uint32)(stRc.right - stRc.left) : 1280u;
  g_stGfx.u32InitWinH = (stRc.bottom > stRc.top) ? (uint32)(stRc.bottom - stRc.top) : 720u;
  g_stGfx.bStreamOpen = DM_TRUE;
  g_stGfx.bFullscreen = DM_FALSE;
  g_stGfx.bHasSavedPlace = DM_FALSE;
  g_stGfx.dwSavedStyle = 0u;
  g_stGfx.dwSavedExStyle = 0u;
  g_stGfx.u64LastFsToggleMs = 0ULL;
  memset(&g_stGfx.stSavedPlace, 0, sizeof(g_stGfx.stSavedPlace));
  atomic_store_explicit(&g_stGfx.a32SrcW, (uint32)pstReq->u16W, memory_order_relaxed);
  atomic_store_explicit(&g_stGfx.a32SrcH, (uint32)pstReq->u16H, memory_order_relaxed);
  atomic_store_explicit(&g_stGfx.a32TargetWinW, g_stGfx.u32InitWinW, memory_order_relaxed);
  atomic_store_explicit(&g_stGfx.a32TargetWinH, g_stGfx.u32InitWinH, memory_order_relaxed);
  atomic_store_explicit(&g_stGfx.abResizeDirty, DM_FALSE, memory_order_relaxed);
  atomic_store_explicit(&g_stGfx.abStopDec, DM_FALSE, memory_order_release);
  (void)af_vw_win_gfx_init_d3d_dcomp(g_stGfx.hStreamWnd, g_stGfx.u32InitWinW, g_stGfx.u32InitWinH);
}

static void af__start_dec_thread_on_ui(dm_in uint64 u64Gen) {
  HANDLE hWake = CreateEventW(NULL, FALSE, FALSE, NULL);
  uint8 *apu8Old[AF_VW_DEC_Q_CAP];
  uint32 u32OldCnt = 0u, u32Kept = 0u;

  AcquireSRWLockExclusive(&g_stGfx.stQLock);
  g_stGfx.hWakeEv = hWake;
  if (g_stGfx.u64QGen != u64Gen) {
    u32OldCnt = af__q_take_all_locked(apu8Old);
    g_stGfx.u64QGen = u64Gen;
  }
  if (NULL == hWake) {
    uint32 i = 0u;
    for (i = 0u; (i < g_stGfx.u32QCnt) && (u32OldCnt < AF_VW_DEC_Q_CAP); i++) {
      apu8Old[u32OldCnt++] = g_stGfx.astQ[i].pu8Data;
    }
    memset(g_stGfx.astQ, 0, sizeof(g_stGfx.astQ));
    g_stGfx.u32QCnt = 0u;
  } else {
    u32Kept = g_stGfx.u32QCnt;
  }
  g_stGfx.bQAccept = (NULL != hWake) ? DM_TRUE : DM_FALSE;
  atomic_store_explicit(&g_stGfx.a64ActiveGen, u64Gen, memory_order_release);
  atomic_store_explicit(&g_stGfx.abAccepting, (NULL != hWake) ? DM_TRUE : DM_FALSE, memory_order_release);
  atomic_store_explicit(&g_stGfx.a32LastPrebufKept, u32Kept, memory_order_release);
  if ((NULL != hWake) && (g_stGfx.u32QCnt > 0u)) { (void)SetEvent(hWake); }
  ReleaseSRWLockExclusive(&g_stGfx.stQLock);

  af__free_buf_list(apu8Old, u32OldCnt);
  if (NULL == hWake) { return; }
  {
    uintptr_t uThr = _beginthreadex(NULL, 0u, af__dec_thread_proc, NULL, 0u, NULL);
    if (0u != uThr) {
      g_stGfx.hDecThread = (HANDLE)uThr;
      return;
    }
  }
  DM_LOG_WARN("[vw_win_gfx] failed to spawn decode thread");
  {
    uint8 *apu8Drop[AF_VW_DEC_Q_CAP];
    uint32 u32DropCnt = 0u;
    AcquireSRWLockExclusive(&g_stGfx.stQLock);
    g_stGfx.bQAccept = DM_FALSE;
    g_stGfx.hWakeEv = NULL;
    u32DropCnt = af__q_take_all_locked(apu8Drop);
    atomic_store_explicit(&g_stGfx.abAccepting, DM_FALSE, memory_order_release);
    ReleaseSRWLockExclusive(&g_stGfx.stQLock);
    af__free_buf_list(apu8Drop, u32DropCnt);
    (void)CloseHandle(hWake);
  }
}

void af_vw_win_gfx_open_on_ui(dm_io af_vw_win_open_req_st *pstReq) {
  HINSTANCE hInst = GetModuleHandleW(NULL);
  wchar_t awcTitle[128];
  RECT stWinRc;
  if (NULL == pstReq) { return; }
  if (g_stGfx.bStreamOpen || (NULL != g_stGfx.hDecThread) || (NULL != g_stGfx.hStreamWnd)) {
    af__close_on_ui_impl(0u, pstReq->u64Gen);
  }
  af__ensure_stream_class_reg(hInst);
  if (DM_SUCCESS != af_vw_win_u8_to_w(pstReq->acTitle, awcTitle, 128u)) {
    (void)wcscpy_s(awcTitle, 128u, L"Afar");
  }
  af_vw_win_gfx_calc_initial_rect(pstReq->u16W, pstReq->u16H, &stWinRc);
  g_stGfx.hStreamWnd = CreateWindowExW(
      WS_EX_NOREDIRECTIONBITMAP, AF_VW_STRM_CLASS, awcTitle, WS_OVERLAPPEDWINDOW, stWinRc.left,
      stWinRc.top, stWinRc.right - stWinRc.left, stWinRc.bottom - stWinRc.top, NULL, NULL, hInst, NULL);
  if (NULL != g_stGfx.hStreamWnd) {
    af__init_stream_ui_state(hInst, pstReq);
    af__start_dec_thread_on_ui(pstReq->u64Gen);
    atomic_store_explicit(&g_stGfx.abRemoteCursorBaked, DM_FALSE, memory_order_release);
    (void)SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
    g_stGfx.bSleepInhibited = DM_TRUE;
    af_vw_win_input_set_stream_hwnd(g_stGfx.hStreamWnd);
    af_vw_win_win_cnt_delta(1);
    (void)ShowWindow(g_stGfx.hStreamWnd, SW_SHOW);
    (void)SetForegroundWindow(g_stGfx.hStreamWnd);
    af_vw_win_gfx_attach_hud_wv(af_vw_win_wv2_env());
  } else {
    af__q_abort_gen(pstReq->u64Gen, DM_FALSE);
  }
  dm_free_tag(pstReq);
}

void af_vw_win_gfx_close_on_ui(dm_in uint64 u64Gen) { af__close_on_ui_impl(u64Gen, 0u); }

void af_vw_win_gfx_present_on_ui(void) {
  if (NULL != g_stGfx.pDcomp) { (void)g_stGfx.pDcomp->lpVtbl->Commit(g_stGfx.pDcomp); }
}

int af_vw_win_gfx_open(dm_in uint64 u64Gen, dm_in const char *pcTitle, dm_in uint16 u16W,
                       dm_in uint16 u16H, dm_in bool_t bChroma444) {
  HWND hMsg = af_vw_win_msg_hwnd();
  af_vw_win_open_req_st *pstReq = NULL;
  uint8 *apu8Old[AF_VW_DEC_Q_CAP];
  uint32 u32OldCnt = 0u;
  if (NULL == hMsg) { return DM_FAILD; }
  pstReq = (af_vw_win_open_req_st *)dm_calloc_tag(1u, sizeof(*pstReq), AF_TAG_VIEWER_GFX);
  if (NULL == pstReq) { return DM_ALLOC; }
  pstReq->u64Gen = u64Gen;
  pstReq->u16W = u16W;
  pstReq->u16H = u16H;
  pstReq->bChroma444 = bChroma444;
  (void)snprintf(pstReq->acTitle, sizeof(pstReq->acTitle), "%s",
                 ((NULL != pcTitle) && ('\0' != pcTitle[0])) ? pcTitle : "Afar");

  /* 同步开启新世代预缓冲：避免 UI 线程建窗/D3D 初始化耗时内首批 CONFIG + IDR 被丢 */
  AcquireSRWLockExclusive(&g_stGfx.stQLock);
  if (g_stGfx.u64QGen != u64Gen) { u32OldCnt = af__q_take_all_locked(apu8Old); }
  g_stGfx.u64QGen = u64Gen;
  g_stGfx.bQAccept = DM_TRUE;
  atomic_store_explicit(&g_stGfx.a64ActiveGen, u64Gen, memory_order_release);
  atomic_store_explicit(&g_stGfx.abAccepting, DM_TRUE, memory_order_release);
  ReleaseSRWLockExclusive(&g_stGfx.stQLock);
  af__free_buf_list(apu8Old, u32OldCnt);

  if (!PostMessageW(hMsg, WM_AF_VW_STREAM_OPEN, 0u, (LPARAM)pstReq)) {
    af__q_abort_gen(u64Gen, DM_FALSE);
    dm_free_tag(pstReq);
    return DM_FAILD;
  }
  return DM_SUCCESS;
}

void af_vw_win_gfx_close(dm_in uint64 u64Gen) {
  HWND hMsg = af_vw_win_msg_hwnd();
  if (NULL != hMsg) { (void)PostMessageW(hMsg, WM_AF_VW_STREAM_CLOSE, (WPARAM)u64Gen, 0); }
}

void af_vw_win_gfx_fini(void) {
  af_vw_win_gfx_close_on_ui(0u);
  if (g_stGfx.bClassReg) {
    (void)UnregisterClassW(AF_VW_STRM_CLASS, GetModuleHandleW(NULL));
    g_stGfx.bClassReg = DM_FALSE;
  }
}

HWND af_vw_win_gfx_hwnd(void) { return g_stGfx.hStreamWnd; }

uint32 af_vw_win_gfx_queued_count(void) {
  uint32 u32Cnt = 0u;
  AcquireSRWLockShared(&g_stGfx.stQLock);
  u32Cnt = g_stGfx.u32QCnt;
  ReleaseSRWLockShared(&g_stGfx.stQLock);
  return u32Cnt;
}

uint32 af_vw_win_gfx_prebuf_kept(void) {
  return atomic_load_explicit(&g_stGfx.a32LastPrebufKept, memory_order_acquire);
}
