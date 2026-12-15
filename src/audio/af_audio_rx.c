/**
 ******************************************************************************
 * @file    af_audio_rx.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-015 主机音频上行接收（AUD_I2M Opus 解码、16 槽抖动环、FEC/PLC 与虚拟麦写入）。
 ******************************************************************************
 */

#ifdef __cplusplus
extern "C"
{
#endif

#include "audio/af_audio_int.h"

#include <string.h>

#define AF_AUDIO_UP_JUMP_MAX 32

static uint32 af__rx_seq_next(dm_in uint32 u32Seq)
{
  uint32 u32Next = u32Seq + 1u;

  if (0u == u32Next) { u32Next = 1u; }
  return u32Next;
}

void af__audio_rx_init_default_ops(dm_out af_audio_mic_ops_st *pstOps)
{
  memset(pstOps, 0, sizeof(*pstOps));
  pstOps->pfIsAvailable = af_plat_mic_available;
  pstOps->pfOpen = af_plat_mic_open;
  pstOps->pfWrite = af_plat_mic_write;
  pstOps->pfClose = af_plat_mic_close;
}

void af__audio_rx_sync_atomics(void)
{
  atomic_store(&g_stAfAud.stRx.bWantUpAtomic, g_stAfAud.stRx.bWantUp);
  atomic_store(&g_stAfAud.stRx.bUpRunningAtomic, g_stAfAud.stRx.bUpRunning);
  atomic_store(&g_stAfAud.stRx.bDecAliveAtomic,
               (NULL != g_stAfAud.stRx.pstDec) ? DM_TRUE : DM_FALSE);
}

static void af__rx_clear_jitter(void)
{
  memset(g_stAfAud.stRx.astJit, 0, sizeof(g_stAfAud.stRx.astJit));
  g_stAfAud.stRx.bSeqInited = DM_FALSE;
  g_stAfAud.stRx.u32NextSeq = 0u;
  g_stAfAud.stRx.u32NewestSeq = 0u;
  g_stAfAud.stRx.u32PlcRun = 0u;
}

static void af__rx_dec_free(void)
{
  if (NULL != g_stAfAud.stRx.pstDec)
  {
    dm_free_tag(g_stAfAud.stRx.pstDec);
    g_stAfAud.stRx.pstDec = NULL;
  }
  atomic_store(&g_stAfAud.stRx.bDecAliveAtomic, DM_FALSE);
}

static int af__rx_dec_alloc_init(void)
{
  int iSz = opus_decoder_get_size((int)AF_AUDIO_UP_CHANNELS);
  OpusDecoder *pstDec = NULL;

  af__rx_dec_free();
  if (iSz <= 0) { return DM_FAILD; }
  pstDec = (OpusDecoder *)dm_malloc_tag((size_t)iSz, AF_TAG_AUDIO);
  if (NULL == pstDec) { return DM_ALLOC; }
  if (OPUS_OK != opus_decoder_init(pstDec, (opus_int32)AF_AUDIO_SAMPLE_RATE,
                                   (int)AF_AUDIO_UP_CHANNELS))
  {
    dm_free_tag(pstDec);
    return DM_FAILD;
  }
  g_stAfAud.stRx.pstDec = pstDec;
  atomic_store(&g_stAfAud.stRx.bDecAliveAtomic, DM_TRUE);
  return DM_SUCCESS;
}

void af__audio_rx_stop(void)
{
  bool_t bWasActive = g_stAfAud.stRx.bUpRunning || g_stAfAud.stRx.bMicOpened;

  if (g_stAfAud.stRx.bMicOpened)
  {
    if (NULL != g_stAfAud.stRx.stMicOps.pfClose) { g_stAfAud.stRx.stMicOps.pfClose(); }
    g_stAfAud.stRx.bMicOpened = DM_FALSE;
  }
  if (bWasActive)
  {
    DM_LOG_INFO("af_audio uplink RX stopped: rx_pkts=%u mic_writes=%u plc=%u jitter_drops=%u",
                (unsigned)atomic_load(&g_stAfAud.stRx.u32RxDataPkts),
                (unsigned)atomic_load(&g_stAfAud.stRx.u32RxMicWrites),
                (unsigned)atomic_load(&g_stAfAud.stRx.u32RxPlcFrames),
                (unsigned)atomic_load(&g_stAfAud.stRx.u32RxJitterDrops));
  }
  af__rx_dec_free();
  af__rx_clear_jitter();
  g_stAfAud.stRx.bUpRunning = DM_FALSE;
  g_stAfAud.stRx.bWantUp = DM_FALSE;
  af__audio_rx_sync_atomics();
}

uint8 af__audio_rx_apply_up(dm_in bool_t bReqUp)
{
  int iErr = DM_SUCCESS;

  if (!bReqUp)
  {
    af__audio_rx_stop();
    return AF_AUD_STATUS_OK;
  }
  if (g_stAfAud.stRx.bUpRunning)
  {
    g_stAfAud.stRx.bWantUp = DM_TRUE;
    af__audio_rx_sync_atomics();
    return AF_AUD_STATUS_OK;
  }
  if ((NULL == g_stAfAud.stRx.stMicOps.pfIsAvailable) ||
      (NULL == g_stAfAud.stRx.stMicOps.pfOpen) ||
      (NULL == g_stAfAud.stRx.stMicOps.pfWrite) ||
      (!g_stAfAud.stRx.stMicOps.pfIsAvailable()))
  {
    g_stAfAud.stRx.bWantUp = DM_FALSE;
    af__audio_rx_sync_atomics();
    return AF_AUD_STATUS_UNSUPPORTED;
  }
  iErr = af__rx_dec_alloc_init();
  if (DM_SUCCESS != iErr)
  {
    g_stAfAud.stRx.bWantUp = DM_FALSE;
    af__audio_rx_sync_atomics();
    return AF_AUD_STATUS_CAPTURE_ERR;
  }
  iErr = g_stAfAud.stRx.stMicOps.pfOpen(AF_AUDIO_SAMPLE_RATE, AF_AUDIO_UP_CHANNELS);
  if (DM_SUCCESS != iErr)
  {
    af__rx_dec_free();
    g_stAfAud.stRx.bWantUp = DM_FALSE;
    af__audio_rx_sync_atomics();
    return (AF_ERR_AUDIO_NO_DEV == iErr) ? AF_AUD_STATUS_UNSUPPORTED : AF_AUD_STATUS_CAPTURE_ERR;
  }
  af__rx_clear_jitter();
  g_stAfAud.stRx.bMicOpened = DM_TRUE;
  g_stAfAud.stRx.bUpRunning = DM_TRUE;
  g_stAfAud.stRx.bWantUp = DM_TRUE;
  af__audio_rx_sync_atomics();
  return AF_AUD_STATUS_OK;
}

static void af__rx_write_mic(dm_in const int16 *pi16Pcm, dm_in uint32 u32Frames)
{
  int iRc = DM_SUCCESS;

  if ((NULL == g_stAfAud.stRx.stMicOps.pfWrite) || (0u == u32Frames)) { return; }
  iRc = g_stAfAud.stRx.stMicOps.pfWrite(pi16Pcm, u32Frames);
  if (DM_SUCCESS == iRc)
  {
    atomic_fetch_add(&g_stAfAud.stRx.u32RxMicWrites, 1u);
    return;
  }
  if (AF_ERR_AUDIO_NO_DEV == iRc)
  {
    DM_LOG_WARN("af_audio uplink mic sink lost; stopping uplink RX");
    af__audio_rx_stop();
  }
}

static void af__rx_decode_missing(dm_out int16 ai16Pcm[AF_AUDIO_FRAME_SAMPLES])
{
  uint32 u32PeekSeq = af__rx_seq_next(g_stAfAud.stRx.u32NextSeq);
  const af__audio_rx_slot_st *pstNext =
      &g_stAfAud.stRx.astJit[u32PeekSeq & AF_AUDIO_UP_JITTER_MASK];
  int iDec = 0;

  if (pstNext->bOccupied && (pstNext->stHdr.seq == u32PeekSeq) && (pstNext->uOpusLen > 0u))
  {
    iDec = opus_decode(g_stAfAud.stRx.pstDec, pstNext->au8Opus, (opus_int32)pstNext->uOpusLen,
                       ai16Pcm, (int)AF_AUDIO_FRAME_SAMPLES, 1);
  }
  else if (g_stAfAud.stRx.u32PlcRun < AF_AUDIO_UP_MAX_PLC_RUN)
  {
    iDec = opus_decode(g_stAfAud.stRx.pstDec, NULL, 0, ai16Pcm, (int)AF_AUDIO_FRAME_SAMPLES, 0);
  }
  if (iDec <= 0)
  {
    memset(ai16Pcm, 0, sizeof(int16) * AF_AUDIO_FRAME_SAMPLES);
  }
  g_stAfAud.stRx.u32PlcRun++;
  atomic_fetch_add(&g_stAfAud.stRx.u32RxPlcFrames, 1u);
}

static void af__rx_emit_one(void)
{
  int16 ai16Pcm[AF_AUDIO_FRAME_SAMPLES];
  uint32 u32Seq = g_stAfAud.stRx.u32NextSeq;
  af__audio_rx_slot_st *pstSlot = &g_stAfAud.stRx.astJit[u32Seq & AF_AUDIO_UP_JITTER_MASK];
  int iDec = 0;

  if (pstSlot->bOccupied && (pstSlot->stHdr.seq == u32Seq))
  {
    pstSlot->bOccupied = DM_FALSE;
    g_stAfAud.stRx.u32PlcRun = 0u;
    if ((0u != (pstSlot->stHdr.flags & AF_AUD_FLAG_SILENCE)) && (0u == pstSlot->uOpusLen))
    {
      memset(ai16Pcm, 0, sizeof(ai16Pcm));
      atomic_fetch_add(&g_stAfAud.stRx.u32RxSilenceFrames, 1u);
      af__rx_write_mic(ai16Pcm, AF_AUDIO_FRAME_SAMPLES);
    }
    else
    {
      iDec = opus_decode(g_stAfAud.stRx.pstDec, pstSlot->au8Opus, (opus_int32)pstSlot->uOpusLen,
                         ai16Pcm, (int)AF_AUDIO_FRAME_SAMPLES, 0);
      if (iDec > 0) { af__rx_write_mic(ai16Pcm, (uint32)iDec); }
    }
  }
  else
  {
    af__rx_decode_missing(ai16Pcm);
    af__rx_write_mic(ai16Pcm, AF_AUDIO_FRAME_SAMPLES);
  }
  g_stAfAud.stRx.u32NextSeq = af__rx_seq_next(u32Seq);
}

static void af__rx_drain_jitter(void)
{
  while (g_stAfAud.stRx.bUpRunning && g_stAfAud.stRx.bSeqInited)
  {
    int32 iSpan = (int32)(g_stAfAud.stRx.u32NewestSeq - g_stAfAud.stRx.u32NextSeq) + 1;
    uint32 u32Idx = g_stAfAud.stRx.u32NextSeq & AF_AUDIO_UP_JITTER_MASK;
    bool_t bReady = g_stAfAud.stRx.astJit[u32Idx].bOccupied &&
                    (g_stAfAud.stRx.astJit[u32Idx].stHdr.seq == g_stAfAud.stRx.u32NextSeq);

    if (iSpan < (int32)AF_AUDIO_UP_TARGET_DEPTH) { break; }
    if ((!bReady) && (iSpan < (int32)AF_AUDIO_UP_MAX_DEPTH)) { break; }
    af__rx_emit_one();
  }
}

void af__audio_rx_on_data(dm_in const uint8 *pu8Plain, dm_in size_t uPlainLen)
{
  af_dp_aud_data_hdr_t stHdr;
  const uint8 *pu8Opus = NULL;
  size_t uOpusLen = 0u;
  int32 iDiff = 0;
  af__audio_rx_slot_st *pstSlot = NULL;

  if ((!g_stAfAud.bHasPeer) || (!g_stAfAud.stRx.bUpRunning) || (NULL == g_stAfAud.stRx.pstDec))
  {
    return;
  }
  if (AF_DP_OK != af_dp_aud_data_decode(&stHdr, pu8Plain, uPlainLen, &pu8Opus, &uOpusLen))
  {
    return;
  }
  atomic_fetch_add(&g_stAfAud.stRx.u32RxDataPkts, 1u);
  if ((!g_stAfAud.stRx.bSeqInited) || (0u != (stHdr.flags & AF_AUD_FLAG_DISCONTINUITY)))
  {
    af__rx_clear_jitter();
    g_stAfAud.stRx.u32NextSeq = stHdr.seq;
    g_stAfAud.stRx.u32NewestSeq = stHdr.seq;
    g_stAfAud.stRx.bSeqInited = DM_TRUE;
  }
  else
  {
    iDiff = (int32)(stHdr.seq - g_stAfAud.stRx.u32NextSeq);
    if (iDiff < 0)
    {
      atomic_fetch_add(&g_stAfAud.stRx.u32RxJitterDrops, 1u);
      return;
    }
    if (iDiff >= AF_AUDIO_UP_JUMP_MAX)
    {
      af__rx_clear_jitter();
      g_stAfAud.stRx.u32NextSeq = stHdr.seq;
      g_stAfAud.stRx.u32NewestSeq = stHdr.seq;
      g_stAfAud.stRx.bSeqInited = DM_TRUE;
    }
    while (g_stAfAud.stRx.bUpRunning &&
           ((int32)(stHdr.seq - g_stAfAud.stRx.u32NextSeq) >= (int32)AF_AUDIO_UP_JITTER_SLOTS))
    {
      af__rx_emit_one();
    }
  }
  if (!g_stAfAud.stRx.bUpRunning) { return; }
  pstSlot = &g_stAfAud.stRx.astJit[stHdr.seq & AF_AUDIO_UP_JITTER_MASK];
  if (pstSlot->bOccupied && (pstSlot->stHdr.seq == stHdr.seq))
  {
    atomic_fetch_add(&g_stAfAud.stRx.u32RxJitterDrops, 1u);
    return;
  }
  pstSlot->bOccupied = DM_TRUE;
  pstSlot->stHdr = stHdr;
  pstSlot->uOpusLen = uOpusLen;
  if ((uOpusLen > 0u) && (NULL != pu8Opus)) { memcpy(pstSlot->au8Opus, pu8Opus, uOpusLen); }
  if ((int32)(stHdr.seq - g_stAfAud.stRx.u32NewestSeq) > 0)
  {
    g_stAfAud.stRx.u32NewestSeq = stHdr.seq;
  }
  af__rx_drain_jitter();
}

#ifdef __cplusplus
}
#endif
