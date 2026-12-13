/**
 ******************************************************************************
 * @file    af_audio_tx.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   独立音频线程 T_audio（双栈 UDP AEAD、AUDIO_CTL 状态机、Opus 与 DTX）。
 ******************************************************************************
 */

#ifdef __cplusplus
extern "C"
{
#endif

#include "audio/af_audio_int.h"

#include <string.h>

static void af__aud_on_peer_timeout(dm_io dm_loop_timer_st *pstTmr, dm_io void *pvUser);
static void af__aud_on_dtx_keepalive(dm_io dm_loop_timer_st *pstTmr, dm_io void *pvUser);

/* ============================ 基础辅助与发送 ============================ */

static bool_t af__aud_peer_eq(dm_in const dm_sockaddr_st *pstA, dm_in const dm_sockaddr_st *pstB)
{
  if ((pstA->eFamily != pstB->eFamily) || (pstA->u16Port != pstB->u16Port)) { return DM_FALSE; }
  if (DM_AF_IPV4 == pstA->eFamily)
  {
    return (0 == memcmp(pstA->au8Addr, pstB->au8Addr, 4u)) ? DM_TRUE : DM_FALSE;
  }
  return ((pstA->u32ScopeId == pstB->u32ScopeId) &&
          (0 == memcmp(pstA->au8Addr, pstB->au8Addr, 16u)))
             ? DM_TRUE
             : DM_FALSE;
}

static uint32 af__aud_next_seq(void)
{
  g_stAfAud.u32AudSeq++;
  if (0u == g_stAfAud.u32AudSeq) { g_stAfAud.u32AudSeq = 1u; }
  return g_stAfAud.u32AudSeq;
}

static void af__aud_sync_state(dm_in bool_t bPostEv)
{
  af_ev_audio_st stEv;

  atomic_store(&g_stAfAud.bPeerLockedAtomic, g_stAfAud.bHasPeer);
  atomic_store(&g_stAfAud.bWantDownAtomic, g_stAfAud.bWantDown);
  atomic_store(&g_stAfAud.bCapRunningAtomic, g_stAfAud.bCapRunning);
  atomic_store(&g_stAfAud.bInDtxAtomic, g_stAfAud.bInDtx);
  atomic_store(&g_stAfAud.bEncAliveAtomic, (NULL != g_stAfAud.pstEnc) ? DM_TRUE : DM_FALSE);
  atomic_store(&g_stAfAud.u8LastStatusAtomic, g_stAfAud.u8LastStatus);
  if (!bPostEv) { return; }
  memset(&stEv, 0, sizeof(stEv));
  stEv.bBound = DM_TRUE;
  stEv.bDownOn = g_stAfAud.bWantDown;
  stEv.bCapRunning = g_stAfAud.bCapRunning;
  stEv.u8StatusCode = g_stAfAud.u8LastStatus;
  stEv.u16AudioPort = g_stAfAud.u16AudioPort;
  af__audio_mod_post_ev(&stEv);
}

static int af__aud_send_encrypted(dm_in const uint8 *pu8Plain, dm_in size_t uPlainLen)
{
  uint8 au8Wire[AF_AUDIO_UDP_WIRE_MAX];
  uint8 au8Nonce[AF_DP_AEAD_NONCE_LEN];
  uint64 u64Seq = 0u;
  size_t uWireLen = AF_DP_UDP_OUTER_LEN + uPlainLen + AF_DP_AEAD_TAG_LEN;

  if ((!g_stAfAud.bHasPeer) || (!g_stAfAud.bAeadReady) || (NULL == g_stAfAud.pstUdp) ||
      (uWireLen > sizeof(au8Wire)) || (g_stAfAud.u64TxPktSeq >= AF_DP_SEQ_MAX_SAFE))
  {
    return DM_INVALID;
  }
  u64Seq = g_stAfAud.u64TxPktSeq++;
  if (AF_DP_OK != af_dp_udp_outer_encode(au8Wire, g_stAfAud.au8SidBe, u64Seq))
  {
    return DM_INVALID;
  }
  af_dp_aead_nonce(au8Nonce, AF_DP_DIR_AUD_M2I, u64Seq);
  if (0 != mbedtls_chachapoly_encrypt_and_tag(
               &g_stAfAud.stTxAead, uPlainLen, au8Nonce, au8Wire, AF_DP_UDP_OUTER_LEN, pu8Plain,
               au8Wire + AF_DP_UDP_OUTER_LEN, au8Wire + AF_DP_UDP_OUTER_LEN + uPlainLen))
  {
    return DM_FAILD;
  }
  return dm_udp_try_send(g_stAfAud.pstUdp, au8Wire, uWireLen, &g_stAfAud.stPeerAddr);
}

static uint8 af__aud_eff_flags(void)
{
  return (uint8)((g_stAfAud.bCapRunning ? AF_AUD_STATE_DOWN_ON : 0u) |
                 (g_stAfAud.stRx.bUpRunning ? AF_AUD_STATE_UP_ON : 0u));
}

static void af__aud_send_ctl(dm_in uint8 u8Op, dm_in uint8 u8StateFlags, dm_in uint8 u8Status,
                             dm_in uint32 u32CtlSeq)
{
  uint8 au8Plain[AF_DP_AUD_CTL_LEN];
  af_dp_aud_ctl_t stCtl = {u8Op,
                           (uint8)(u8StateFlags & (AF_AUD_STATE_DOWN_ON | AF_AUD_STATE_UP_ON)),
                           u8Status, u32CtlSeq, 0u};
  _Atomic uint32 *pu32Cnt = NULL;

  if (AF_DP_OK != af_dp_aud_ctl_encode(au8Plain, &stCtl)) { return; }
  if (AF_AUD_CTL_ACK == u8Op) { pu32Cnt = &g_stAfAud.u32TxAckPkts; }
  else if (AF_AUD_CTL_KEEPALIVE == u8Op) { pu32Cnt = &g_stAfAud.u32TxKeepalivePkts; }
  else if (AF_AUD_CTL_BYE == u8Op) { pu32Cnt = &g_stAfAud.u32TxByePkts; }
  if (NULL != pu32Cnt) { atomic_fetch_add(pu32Cnt, 1u); }
  if (DM_SUCCESS != af__aud_send_encrypted(au8Plain, sizeof(au8Plain)))
  {
    if (NULL != pu32Cnt) { atomic_fetch_sub(pu32Cnt, 1u); }
  }
}

/* ============================ 平台回调（跨线程写入邮箱） ============================ */

static void af__aud_on_plat_pcm(dm_in const af_plat_aud_frame_st *pstFrame, dm_io void *pvUser)
{
  af__audio_pcm_slot_st *pstSlot = NULL;

  (void)pvUser;
  if ((NULL == pstFrame) || (AF_AUDIO_FRAME_SAMPLES != pstFrame->u32Frames) ||
      ((!pstFrame->bSilent) && (NULL == pstFrame->pi16Pcm)) || (NULL == g_stAfAud.pstMtx))
  {
    return;
  }
  dm_mutex_lock(g_stAfAud.pstMtx);
  if ((!g_stAfAud.bRunning) || g_stAfAud.bStop || (NULL == g_stAfAud.pstAsync))
  {
    dm_mutex_unlock(g_stAfAud.pstMtx);
    return;
  }
  if (g_stAfAud.u32RingCnt >= AF_AUDIO_PCM_RING_SLOTS)
  {
    g_stAfAud.u32RingHead = (g_stAfAud.u32RingHead + 1u) & AF_AUDIO_PCM_RING_MASK;
    g_stAfAud.u32RingCnt--;
    atomic_fetch_add(&g_stAfAud.u32PcmDrops, 1u);
  }
  pstSlot = &g_stAfAud.astRing[g_stAfAud.u32RingTail];
  if (pstFrame->bSilent || (NULL == pstFrame->pi16Pcm))
  {
    memset(pstSlot->ai16Pcm, 0, sizeof(pstSlot->ai16Pcm));
    pstSlot->bSilent = DM_TRUE;
  }
  else
  {
    memcpy(pstSlot->ai16Pcm, pstFrame->pi16Pcm, sizeof(pstSlot->ai16Pcm));
    pstSlot->bSilent = DM_FALSE;
  }
  pstSlot->u64CaptureUs = pstFrame->u64CaptureUs;
  pstSlot->bDiscontinuity = pstFrame->bDiscontinuity;
  g_stAfAud.u32RingTail = (g_stAfAud.u32RingTail + 1u) & AF_AUDIO_PCM_RING_MASK;
  g_stAfAud.u32RingCnt++;
  (void)dm_async_send(g_stAfAud.pstAsync);
  dm_mutex_unlock(g_stAfAud.pstMtx);
}

static void af__aud_on_plat_ev(dm_in af_plat_aud_ev_et eEv, dm_io void *pvUser)
{
  (void)pvUser;
  if (NULL == g_stAfAud.pstMtx) { return; }
  dm_mutex_lock(g_stAfAud.pstMtx);
  if ((!g_stAfAud.bRunning) || g_stAfAud.bStop || (NULL == g_stAfAud.pstAsync))
  {
    dm_mutex_unlock(g_stAfAud.pstMtx);
    return;
  }
  if (AF_PLAT_AUD_EV_DEV_READY == eEv) { g_stAfAud.bEvDevReady = DM_TRUE; }
  else if (AF_PLAT_AUD_EV_DEV_LOST == eEv) { g_stAfAud.bEvDevLost = DM_TRUE; }
  else if (AF_PLAT_AUD_EV_DISCONTINUITY == eEv) { g_stAfAud.bEvDiscont = DM_TRUE; }
  (void)dm_async_send(g_stAfAud.pstAsync);
  dm_mutex_unlock(g_stAfAud.pstMtx);
}

/* ============================ Opus 编码器与采集生命周期 ============================ */

static void af__aud_clear_ring(void)
{
  if (NULL == g_stAfAud.pstMtx) { return; }
  dm_mutex_lock(g_stAfAud.pstMtx);
  g_stAfAud.u32RingHead = 0u;
  g_stAfAud.u32RingTail = 0u;
  g_stAfAud.u32RingCnt = 0u;
  dm_mutex_unlock(g_stAfAud.pstMtx);
}

static void af__aud_enc_free(void)
{
  if (NULL != g_stAfAud.pstEnc)
  {
    dm_free_tag(g_stAfAud.pstEnc);
    g_stAfAud.pstEnc = NULL;
  }
  atomic_store(&g_stAfAud.bEncAliveAtomic, DM_FALSE);
}

static int af__aud_enc_alloc_init(void)
{
  int iSz = opus_encoder_get_size((int)AF_AUDIO_CHANNELS);
  OpusEncoder *pstEnc = NULL;

  af__aud_enc_free();
  if (iSz <= 0) { return DM_FAILD; }
  pstEnc = (OpusEncoder *)dm_malloc_tag((size_t)iSz, AF_TAG_AUDIO);
  if (NULL == pstEnc) { return DM_ALLOC; }
  if ((OPUS_OK != opus_encoder_init(pstEnc, (opus_int32)AF_AUDIO_SAMPLE_RATE,
                                    (int)AF_AUDIO_CHANNELS, OPUS_APPLICATION_AUDIO)) ||
      (OPUS_OK != opus_encoder_ctl(pstEnc, OPUS_SET_BITRATE(AF_AUDIO_BITRATE_BPS))) ||
      (OPUS_OK != opus_encoder_ctl(pstEnc, OPUS_SET_COMPLEXITY(AF_AUDIO_COMPLEXITY))) ||
      (OPUS_OK != opus_encoder_ctl(pstEnc, OPUS_SET_INBAND_FEC(1))) ||
      (OPUS_OK != opus_encoder_ctl(pstEnc, OPUS_SET_PACKET_LOSS_PERC(AF_AUDIO_FEC_LOSS_PERC))) ||
      (OPUS_OK != opus_encoder_ctl(pstEnc, OPUS_SET_DTX(0))))
  {
    dm_free_tag(pstEnc);
    return DM_FAILD;
  }
  g_stAfAud.pstEnc = pstEnc;
  atomic_store(&g_stAfAud.bEncAliveAtomic, DM_TRUE);
  return DM_SUCCESS;
}

static void af__aud_watch_ensure(dm_in bool_t bWant)
{
  if (bWant && (!g_stAfAud.bWatching) && (NULL != g_stAfAud.stOps.pfWatchStart))
  {
    if (DM_SUCCESS == g_stAfAud.stOps.pfWatchStart(af__aud_on_plat_ev, &g_stAfAud))
    {
      g_stAfAud.bWatching = DM_TRUE;
    }
  }
  else if ((!bWant) && g_stAfAud.bWatching)
  {
    if (NULL != g_stAfAud.stOps.pfWatchStop) { g_stAfAud.stOps.pfWatchStop(); }
    g_stAfAud.bWatching = DM_FALSE;
  }
}

static void af__aud_stop_capture(dm_in bool_t bStopWatch)
{
  if (NULL != g_stAfAud.pstDtxTimer) { (void)dm_loop_timer_stop(g_stAfAud.pstDtxTimer); }
  if (NULL != g_stAfAud.pstPeerTimer) { (void)dm_loop_timer_stop(g_stAfAud.pstPeerTimer); }
  if (g_stAfAud.bCapRunning)
  {
    DM_LOG_INFO("af_audio stop summary tx_data=%u tx_sil=%u pcm_drops=%u",
                (unsigned)atomic_load(&g_stAfAud.u32TxDataPkts),
                (unsigned)atomic_load(&g_stAfAud.u32TxSilencePkts),
                (unsigned)atomic_load(&g_stAfAud.u32PcmDrops));
    if (NULL != g_stAfAud.stOps.pfCapStop) { g_stAfAud.stOps.pfCapStop(); }
    g_stAfAud.bCapRunning = DM_FALSE;
  }
  if (bStopWatch) { af__aud_watch_ensure(DM_FALSE); }
  af__aud_enc_free();
  g_stAfAud.bInDtx = DM_FALSE;
  g_stAfAud.u32SilentRun = 0u;
  g_stAfAud.bPendingDiscont = DM_FALSE;
  af__aud_clear_ring();
}

static int af__aud_start_capture(dm_out uint8 *pu8Status)
{
  af_plat_aud_cfg_st stCap = {AF_AUDIO_SAMPLE_RATE, AF_AUDIO_CHANNELS, AF_AUDIO_FRAME_SAMPLES,
                              af__aud_on_plat_pcm, af__aud_on_plat_ev, &g_stAfAud};
  int iErr = af__aud_enc_alloc_init();

  *pu8Status = AF_AUD_STATUS_CAPTURE_ERR;
  if (DM_SUCCESS != iErr) { return iErr; }
  iErr = (NULL != g_stAfAud.stOps.pfCapStart) ? g_stAfAud.stOps.pfCapStart(&stCap) : DM_UNSUPPORTED;
  if (DM_SUCCESS == iErr)
  {
    af__aud_watch_ensure(DM_FALSE);
    g_stAfAud.bCapRunning = DM_TRUE;
    g_stAfAud.bInDtx = DM_FALSE;
    g_stAfAud.u32SilentRun = 0u;
    g_stAfAud.bPendingDiscont = DM_FALSE;
    g_stAfAud.bLoggedFirstTx = DM_FALSE;
    if (NULL != g_stAfAud.pstPeerTimer)
    {
      (void)dm_loop_timer_start(g_stAfAud.pstPeerTimer, g_stAfAud.u32PeerTimeoutMs, 0u,
                                af__aud_on_peer_timeout, NULL);
    }
    *pu8Status = AF_AUD_STATUS_OK;
    return DM_SUCCESS;
  }
  af__aud_enc_free();
  if (AF_ERR_AUDIO_NO_DEV == iErr)
  {
    af__aud_watch_ensure(DM_TRUE);
    *pu8Status = AF_AUD_STATUS_NO_OUTPUT_DEVICE;
  }
  return iErr;
}

static uint8 af__aud_apply_down(dm_in bool_t bReqDown)
{
  uint8 u8Status = AF_AUD_STATUS_OK;
  int iRc = DM_SUCCESS;

  if (bReqDown)
  {
    g_stAfAud.bWantDown = DM_TRUE;
    if (!g_stAfAud.bCapRunning) { iRc = af__aud_start_capture(&u8Status); }
    DM_LOG_INFO("af_audio apply_down req=1 running=%d rc=%d st=%u", g_stAfAud.bCapRunning ? 1 : 0, iRc, (unsigned)u8Status);
    g_stAfAud.u8LastStatus = u8Status;
    af__aud_sync_state(DM_TRUE);
    return u8Status;
  }
  g_stAfAud.bWantDown = DM_FALSE;
  af__aud_stop_capture(DM_TRUE);
  DM_LOG_INFO("af_audio apply_down req=0 running=0");
  g_stAfAud.u8LastStatus = AF_AUD_STATUS_OK;
  af__aud_sync_state(DM_TRUE);
  return AF_AUD_STATUS_OK;
}

/* ============================ AUDIO_CTL 状态机与超时 ============================ */

static void af__aud_on_peer_timeout(dm_io dm_loop_timer_st *pstTmr, dm_io void *pvUser)
{
  (void)pstTmr;
  (void)pvUser;
  if ((!g_stAfAud.bCapRunning) && (!g_stAfAud.stRx.bUpRunning)) { return; }
  DM_LOG_INFO("af_audio peer timeout (%ums): stopping audio, keeping port bound",
              g_stAfAud.u32PeerTimeoutMs);
  af__aud_stop_capture(DM_TRUE);
  af__audio_rx_stop();
  g_stAfAud.bWantDown = DM_FALSE;
  g_stAfAud.bLastCtlValid = DM_FALSE;
  g_stAfAud.u8LastStatus = AF_AUD_STATUS_OK;
  af__aud_sync_state(DM_TRUE);
}

static void af__aud_on_dtx_keepalive(dm_io dm_loop_timer_st *pstTmr, dm_io void *pvUser)
{
  (void)pstTmr;
  (void)pvUser;
  if (g_stAfAud.bInDtx && g_stAfAud.bCapRunning && g_stAfAud.bHasPeer)
  {
    af__aud_send_ctl(AF_AUD_CTL_KEEPALIVE, af__aud_eff_flags(), AF_AUD_STATUS_OK, 0u);
  }
}

static void af__aud_update_fec_loss(dm_in uint32 u32LossPermille)
{
  int iPerc = AF_AUDIO_FEC_LOSS_PERC;

  atomic_store(&g_stAfAud.u32LastLossPermille, u32LossPermille);
  if (NULL == g_stAfAud.pstEnc) { return; }
  if (u32LossPermille > 0u)
  {
    iPerc = (int)((u32LossPermille + 9u) / 10u);
    if (iPerc < AF_AUDIO_FEC_LOSS_PERC) { iPerc = AF_AUDIO_FEC_LOSS_PERC; }
    if (iPerc > AF_AUDIO_FEC_LOSS_MAX_PERC) { iPerc = AF_AUDIO_FEC_LOSS_MAX_PERC; }
  }
  (void)opus_encoder_ctl(g_stAfAud.pstEnc, OPUS_SET_PACKET_LOSS_PERC(iPerc));
}

static void af__aud_refresh_peer_timer(void)
{
  if (NULL == g_stAfAud.pstPeerTimer) { return; }
  if (g_stAfAud.bCapRunning || g_stAfAud.stRx.bUpRunning)
  {
    (void)dm_loop_timer_start(g_stAfAud.pstPeerTimer, g_stAfAud.u32PeerTimeoutMs, 0u,
                              af__aud_on_peer_timeout, NULL);
  }
  else { (void)dm_loop_timer_stop(g_stAfAud.pstPeerTimer); }
}

static void af__aud_handle_ctl_state_req(dm_in const af_dp_aud_ctl_t *pstCtl)
{
  bool_t bReqDown = (0u != (pstCtl->state_flags & AF_AUD_STATE_DOWN_ON)) ? DM_TRUE : DM_FALSE;
  bool_t bReqUp = (0u != (pstCtl->state_flags & AF_AUD_STATE_UP_ON)) ? DM_TRUE : DM_FALSE;
  uint8 u8DownSt = AF_AUD_STATUS_OK;
  uint8 u8UpSt = AF_AUD_STATUS_OK;
  uint8 u8Status = AF_AUD_STATUS_OK;

  if (g_stAfAud.bLastCtlValid && (g_stAfAud.u8LastCtlOp == pstCtl->op) &&
      (0u != pstCtl->ctl_seq) && (g_stAfAud.u32LastCtlSeq == pstCtl->ctl_seq))
  {
    af__aud_send_ctl(AF_AUD_CTL_ACK, af__aud_eff_flags(), g_stAfAud.u8LastStatus, pstCtl->ctl_seq);
    return;
  }
  g_stAfAud.bLastCtlValid = DM_TRUE;
  g_stAfAud.u8LastCtlOp = pstCtl->op;
  g_stAfAud.u32LastCtlSeq = pstCtl->ctl_seq;
  if (!((bReqDown && g_stAfAud.bWantDown && g_stAfAud.bCapRunning) ||
        ((!bReqDown) && (!g_stAfAud.bWantDown) && (!g_stAfAud.bCapRunning))))
  {
    u8DownSt = af__aud_apply_down(bReqDown);
  }
  u8UpSt = af__audio_rx_apply_up(bReqUp);
  if (AF_AUD_STATUS_OK != u8DownSt) { u8Status = u8DownSt; }
  else if (bReqUp && (AF_AUD_STATUS_OK != u8UpSt)) { u8Status = u8UpSt; }
  g_stAfAud.u8LastStatus = u8Status;
  af__aud_sync_state(DM_FALSE);
  af__aud_refresh_peer_timer();
  af__aud_send_ctl(AF_AUD_CTL_ACK, af__aud_eff_flags(), u8Status, pstCtl->ctl_seq);
}

static void af__aud_handle_ctl(dm_in const af_dp_aud_ctl_t *pstCtl,
                               dm_in const dm_sockaddr_st *pstPeer)
{
  if (!g_stAfAud.bHasPeer)
  {
    if (AF_AUD_CTL_HELLO != pstCtl->op) { return; }
    g_stAfAud.stPeerAddr = *pstPeer;
    g_stAfAud.bHasPeer = DM_TRUE;
    atomic_store(&g_stAfAud.bPeerLockedAtomic, DM_TRUE);
  }
  af__aud_update_fec_loss(pstCtl->loss_permille);
  if (AF_AUD_CTL_BYE == pstCtl->op)
  {
    af__aud_stop_capture(DM_TRUE);
    af__audio_rx_stop();
    g_stAfAud.bWantDown = DM_FALSE;
    g_stAfAud.bLastCtlValid = DM_FALSE;
    g_stAfAud.u8LastStatus = AF_AUD_STATUS_OK;
    af__aud_sync_state(DM_TRUE);
    return;
  }
  af__aud_refresh_peer_timer();
  if ((AF_AUD_CTL_HELLO == pstCtl->op) || (AF_AUD_CTL_SET_STATE == pstCtl->op))
  {
    af__aud_handle_ctl_state_req(pstCtl);
  }
  else if (AF_AUD_CTL_KEEPALIVE == pstCtl->op)
  {
    uint8 u8Peer = (uint8)(pstCtl->state_flags & (AF_AUD_STATE_DOWN_ON | AF_AUD_STATE_UP_ON));
    if (u8Peer != af__aud_eff_flags())
    {
      af__aud_send_ctl(AF_AUD_CTL_ACK, af__aud_eff_flags(), g_stAfAud.u8LastStatus, 0u);
    }
  }
}

static void af__aud_on_udp_recv(dm_io dm_udp_st *pstUdp, dm_in int iErr,
                                dm_in const dm_udp_rx_st *pstRx, dm_io void *pvUser)
{
  uint8 au8Sid[8];
  uint8 au8Nonce[AF_DP_AEAD_NONCE_LEN];
  uint8 au8Plain[AF_AUDIO_DATA_PLAIN_MAX];
  af_dp_aud_ctl_t stCtl;
  uint64 u64PktSeq = 0u;
  size_t uPlainLen = 0u;
  int iIsNewest = 0;

  (void)pstUdp;
  (void)pvUser;
  if ((DM_SUCCESS != iErr) || (NULL == pstRx) || (!g_stAfAud.bAeadReady) ||
      (pstRx->uLen < AF_AUDIO_CTL_WIRE_LEN) || (pstRx->uLen > AF_AUDIO_UDP_WIRE_MAX) ||
      (AF_DP_OK != af_dp_udp_outer_decode(au8Sid, &u64PktSeq, pstRx->pu8Data)) ||
      (!dm_crypto_const_eq(au8Sid, g_stAfAud.au8SidBe, sizeof(au8Sid))) ||
      (0u == u64PktSeq) || (u64PktSeq >= AF_DP_SEQ_MAX_SAFE))
  {
    return;
  }
  if (g_stAfAud.bHasPeer && (!af__aud_peer_eq(&g_stAfAud.stPeerAddr, &pstRx->stPeer))) { return; }
  uPlainLen = pstRx->uLen - AF_DP_UDP_OUTER_LEN - AF_DP_AEAD_TAG_LEN;
  af_dp_aead_nonce(au8Nonce, AF_DP_DIR_AUD_I2M, u64PktSeq);
  if (0 != mbedtls_chachapoly_auth_decrypt(
               &g_stAfAud.stRxAead, uPlainLen, au8Nonce, pstRx->pu8Data, AF_DP_UDP_OUTER_LEN,
               pstRx->pu8Data + AF_DP_UDP_OUTER_LEN + uPlainLen,
               pstRx->pu8Data + AF_DP_UDP_OUTER_LEN, au8Plain))
  {
    atomic_fetch_add(&g_stAfAud.u32RxAuthFails, 1u);
    return;
  }
  if (AF_DP_OK != af_dp_replay_check(&g_stAfAud.stRxReplay, u64PktSeq, &iIsNewest))
  {
    atomic_fetch_add(&g_stAfAud.u32RxReplayDrops, 1u);
    return;
  }
  {
    uint8 u8Type = af_dp_aud_peek_type(au8Plain, uPlainLen);
    if (AF_AUD_PKT_DATA == u8Type)
    {
      af__aud_refresh_peer_timer();
      af__audio_rx_on_data(au8Plain, uPlainLen);
      return;
    }
    if ((AF_AUD_PKT_CTL != u8Type) ||
        (AF_DP_OK != af_dp_aud_ctl_decode(&stCtl, au8Plain, uPlainLen)))
    {
      return;
    }
  }
  atomic_fetch_add(&g_stAfAud.u32RxCtlPkts, 1u);
  af__aud_handle_ctl(&stCtl, &pstRx->stPeer);
}

/* ============================ DTX 静音检测与 Opus 推流 ============================ */

static bool_t af__aud_is_slot_silent(dm_in const af__audio_pcm_slot_st *pstSlot)
{
  uint32 i = 0u;

  if (pstSlot->bSilent) { return DM_TRUE; }
  for (i = 0u; i < AF_AUDIO_FRAME_PCM_LEN; i++)
  {
    int32 iVal = (int32)pstSlot->ai16Pcm[i];
    uint32 uAbs = (iVal < 0) ? (uint32)(-iVal) : (uint32)iVal;
    if (uAbs >= AF_AUDIO_DTX_PEAK_THRESH) { return DM_FALSE; }
  }
  return DM_TRUE;
}

static void af__aud_send_data(dm_in uint8 u8Flags, dm_in uint64 u64CapUs,
                              dm_in const uint8 *pu8Opus, dm_in size_t uOpusLen)
{
  uint8 au8Plain[AF_AUDIO_DATA_PLAIN_MAX];
  af_dp_aud_data_hdr_t stHdr = {u8Flags, AF_AUDIO_CHANNELS, AF_AUDIO_FRAME_SAMPLES,
                                af__aud_next_seq(), u64CapUs};
  size_t uPlainLen = sizeof(au8Plain);
  _Atomic uint32 *pu32Cnt = (0u != (u8Flags & AF_AUD_FLAG_SILENCE))
                                ? &g_stAfAud.u32TxSilencePkts
                                : &g_stAfAud.u32TxDataPkts;

  if (AF_DP_OK != af_dp_aud_data_encode(&stHdr, pu8Opus, uOpusLen, au8Plain, &uPlainLen))
  {
    return;
  }
  atomic_fetch_add(pu32Cnt, 1u);
  if (DM_SUCCESS != af__aud_send_encrypted(au8Plain, uPlainLen))
  {
    atomic_fetch_sub(pu32Cnt, 1u);
  }
}

static bool_t af__aud_dtx_step(dm_in const af__audio_pcm_slot_st *pstSlot)
{
  uint8 u8Flags = AF_AUD_FLAG_SILENCE;

  if (af__aud_is_slot_silent(pstSlot))
  {
    if (g_stAfAud.bInDtx) { return DM_TRUE; }
    g_stAfAud.u32SilentRun++;
    if (g_stAfAud.u32SilentRun < AF_AUDIO_DTX_SILENT_FRAMES) { return DM_FALSE; }
    g_stAfAud.bInDtx = DM_TRUE;
    atomic_store(&g_stAfAud.bInDtxAtomic, DM_TRUE);
    if (g_stAfAud.bPendingDiscont)
    {
      u8Flags = (uint8)(u8Flags | AF_AUD_FLAG_DISCONTINUITY);
      g_stAfAud.bPendingDiscont = DM_FALSE;
    }
    af__aud_send_data(u8Flags, pstSlot->u64CaptureUs, NULL, 0u);
    if (NULL != g_stAfAud.pstDtxTimer)
    {
      (void)dm_loop_timer_start(g_stAfAud.pstDtxTimer, g_stAfAud.u32DtxKeepaliveMs,
                                g_stAfAud.u32DtxKeepaliveMs, af__aud_on_dtx_keepalive, NULL);
    }
    return DM_TRUE;
  }
  g_stAfAud.u32SilentRun = 0u;
  if (g_stAfAud.bInDtx)
  {
    g_stAfAud.bInDtx = DM_FALSE;
    atomic_store(&g_stAfAud.bInDtxAtomic, DM_FALSE);
    g_stAfAud.bPendingDiscont = DM_TRUE;
    if (NULL != g_stAfAud.pstDtxTimer) { (void)dm_loop_timer_stop(g_stAfAud.pstDtxTimer); }
  }
  return DM_FALSE;
}

static void af__aud_process_slot(dm_in const af__audio_pcm_slot_st *pstSlot)
{
  uint8 au8Opus[AF_DP_AUD_PAYLOAD_MAX];
  uint8 u8Flags = 0u;
  int iEncLen = 0;

  if ((!g_stAfAud.bCapRunning) || (!g_stAfAud.bHasPeer) || (NULL == g_stAfAud.pstEnc)) { return; }
  if (pstSlot->bDiscontinuity) { g_stAfAud.bPendingDiscont = DM_TRUE; }
  if (af__aud_dtx_step(pstSlot)) { return; }
  iEncLen = opus_encode(g_stAfAud.pstEnc, pstSlot->ai16Pcm, (int)AF_AUDIO_FRAME_SAMPLES, au8Opus,
                        (opus_int32)sizeof(au8Opus));
  if (iEncLen <= 0) { return; }
  u8Flags = g_stAfAud.bPendingDiscont ? AF_AUD_FLAG_DISCONTINUITY : 0u;
  g_stAfAud.bPendingDiscont = DM_FALSE;
  if (!g_stAfAud.bLoggedFirstTx) { g_stAfAud.bLoggedFirstTx = DM_TRUE; DM_LOG_INFO("af_audio first down tx opus=%dB flags=0x%x", iEncLen, (unsigned)u8Flags); }
  af__aud_send_data(u8Flags, pstSlot->u64CaptureUs, au8Opus, (size_t)iEncLen);
}

static void af__aud_drain_ring(void)
{
  af__audio_pcm_slot_st stSlot;

  for (;;)
  {
    dm_mutex_lock(g_stAfAud.pstMtx);
    if (g_stAfAud.bStop || (0u == g_stAfAud.u32RingCnt))
    {
      dm_mutex_unlock(g_stAfAud.pstMtx);
      return;
    }
    stSlot = g_stAfAud.astRing[g_stAfAud.u32RingHead];
    g_stAfAud.u32RingHead = (g_stAfAud.u32RingHead + 1u) & AF_AUDIO_PCM_RING_MASK;
    g_stAfAud.u32RingCnt--;
    dm_mutex_unlock(g_stAfAud.pstMtx);
    af__aud_process_slot(&stSlot);
  }
}

/* ============================ 平台热插拔事件与停机关闭 ============================ */

static void af__aud_handle_plat_events(dm_in bool_t bDevReady, dm_in bool_t bDevLost,
                                       dm_in bool_t bDiscont)
{
  uint8 u8Status = AF_AUD_STATUS_OK;

  if (bDiscont) { g_stAfAud.bPendingDiscont = DM_TRUE; }
  if (bDevLost && g_stAfAud.bCapRunning)
  {
    af__aud_stop_capture(DM_FALSE);
    if (g_stAfAud.bWantDown)
    {
      af__aud_watch_ensure(DM_TRUE);
      g_stAfAud.u8LastStatus = AF_AUD_STATUS_NO_OUTPUT_DEVICE;
      af__aud_sync_state(DM_TRUE);
      if (g_stAfAud.bHasPeer)
      {
        af__aud_send_ctl(AF_AUD_CTL_ACK, af__aud_eff_flags(), AF_AUD_STATUS_NO_OUTPUT_DEVICE, 0u);
      }
    }
  }
  if (bDevReady && g_stAfAud.bWantDown && (!g_stAfAud.bCapRunning))
  {
    if (DM_SUCCESS == af__aud_start_capture(&u8Status))
    {
      g_stAfAud.u8LastStatus = AF_AUD_STATUS_OK;
      af__aud_sync_state(DM_TRUE);
      if (g_stAfAud.bHasPeer)
      {
        af__aud_send_ctl(AF_AUD_CTL_ACK, af__aud_eff_flags(), AF_AUD_STATUS_OK, 0u);
      }
    }
  }
}

static void af__aud_close_loop_handles(void)
{
  dm_async_st *pstClose = NULL;
  uint32 i = 0u;

  af__aud_stop_capture(DM_TRUE);
  af__audio_rx_stop();
  if (g_stAfAud.bHasPeer && g_stAfAud.bAeadReady && (NULL != g_stAfAud.pstUdp))
  {
    for (i = 0u; i < 2u; i++) { af__aud_send_ctl(AF_AUD_CTL_BYE, 0u, AF_AUD_STATUS_OK, 0u); }
  }
  if (NULL != g_stAfAud.pstUdp)
  { (void)dm_udp_recv_stop(g_stAfAud.pstUdp); (void)dm_udp_close(g_stAfAud.pstUdp, NULL, NULL); g_stAfAud.pstUdp = NULL; }
  if (NULL != g_stAfAud.pstPeerTimer)
  { (void)dm_loop_timer_close(g_stAfAud.pstPeerTimer, NULL, NULL); g_stAfAud.pstPeerTimer = NULL; }
  if (NULL != g_stAfAud.pstDtxTimer)
  { (void)dm_loop_timer_close(g_stAfAud.pstDtxTimer, NULL, NULL); g_stAfAud.pstDtxTimer = NULL; }
  dm_mutex_lock(g_stAfAud.pstMtx);
  pstClose = g_stAfAud.pstAsync;
  g_stAfAud.pstAsync = NULL;
  dm_mutex_unlock(g_stAfAud.pstMtx);
  if (NULL != pstClose) { (void)dm_async_close(pstClose, NULL, NULL); }
}

static void af__aud_on_async(dm_io dm_async_st *pstAsync, dm_io void *pvUser)
{
  bool_t bStop = DM_FALSE;
  bool_t bDevReady = DM_FALSE;
  bool_t bDevLost = DM_FALSE;
  bool_t bDiscont = DM_FALSE;

  (void)pstAsync;
  (void)pvUser;
  dm_mutex_lock(g_stAfAud.pstMtx);
  bStop = g_stAfAud.bStop;
  bDevReady = g_stAfAud.bEvDevReady;
  bDevLost = g_stAfAud.bEvDevLost;
  bDiscont = g_stAfAud.bEvDiscont;
  g_stAfAud.bEvDevReady = DM_FALSE;
  g_stAfAud.bEvDevLost = DM_FALSE;
  g_stAfAud.bEvDiscont = DM_FALSE;
  dm_mutex_unlock(g_stAfAud.pstMtx);
  if (bStop)
  {
    af__aud_close_loop_handles();
    return;
  }
  if (bDevReady || bDevLost || bDiscont)
  {
    af__aud_handle_plat_events(bDevReady, bDevLost, bDiscont);
  }
  af__aud_drain_ring();
}

/* ============================ 双栈绑定与线程入口 ============================ */

static int af__aud_bind_udp(dm_out uint16 *pu16Port)
{
  dm_sockaddr_st stBind;
  dm_sockaddr_st stLocal;
  int iErr = dm_udp_create(g_stAfAud.pstLoop, &g_stAfAud.pstUdp);

  if (DM_SUCCESS != iErr) { return iErr; }
  iErr = (DM_SUCCESS == dm_sockaddr_ip6("::", 0u, &stBind))
             ? dm_udp_bind(g_stAfAud.pstUdp, &stBind, DM_UDP_F_NONE)
             : DM_FAILD;
  if (DM_SUCCESS != iErr)
  {
    (void)dm_udp_close(g_stAfAud.pstUdp, NULL, NULL);
    g_stAfAud.pstUdp = NULL;
    iErr = dm_udp_create(g_stAfAud.pstLoop, &g_stAfAud.pstUdp);
    if ((DM_SUCCESS == iErr) && (DM_SUCCESS == dm_sockaddr_ip4("0.0.0.0", 0u, &stBind)))
    {
      iErr = dm_udp_bind(g_stAfAud.pstUdp, &stBind, DM_UDP_F_NONE);
    }
  }
  if (DM_SUCCESS != iErr) { return iErr; }
  memset(&stLocal, 0, sizeof(stLocal));
  iErr = dm_udp_getsockname(g_stAfAud.pstUdp, &stLocal);
  if (DM_SUCCESS == iErr) { *pu16Port = stLocal.u16Port; }
  return iErr;
}

static int af__aud_init_loop_and_crypto(dm_out uint16 *pu16Port)
{
  int iErr = DM_SUCCESS;

  mbedtls_chachapoly_init(&g_stAfAud.stTxAead);
  mbedtls_chachapoly_init(&g_stAfAud.stRxAead);
  g_stAfAud.bAeadReady = DM_TRUE;
  if ((0 != mbedtls_chachapoly_setkey(&g_stAfAud.stTxAead, g_stAfAud.au8KeyM2I)) ||
      (0 != mbedtls_chachapoly_setkey(&g_stAfAud.stRxAead, g_stAfAud.au8KeyI2M)))
  {
    return DM_FAILD;
  }
  iErr = dm_loop_create(&g_stAfAud.pstLoop);
  iErr = (DM_SUCCESS == iErr)
             ? dm_async_create(g_stAfAud.pstLoop, af__aud_on_async, NULL, &g_stAfAud.pstAsync)
             : iErr;
  iErr = (DM_SUCCESS == iErr) ? dm_loop_timer_create(g_stAfAud.pstLoop, &g_stAfAud.pstPeerTimer)
                              : iErr;
  iErr = (DM_SUCCESS == iErr) ? dm_loop_timer_create(g_stAfAud.pstLoop, &g_stAfAud.pstDtxTimer)
                              : iErr;
  iErr = (DM_SUCCESS == iErr) ? af__aud_bind_udp(pu16Port) : iErr;
  iErr = (DM_SUCCESS == iErr) ? dm_udp_recv_start(g_stAfAud.pstUdp, af__aud_on_udp_recv, NULL)
                              : iErr;
  return iErr;
}

void af__audio_tx_thread_entry(dm_io void *pvArg)
{
  af__audio_boot_st *pstBoot = (af__audio_boot_st *)pvArg;
  uint16 u16Port = 0u;
  int iErr = af__aud_init_loop_and_crypto(&u16Port);

  if (DM_SUCCESS == iErr)
  {
    g_stAfAud.u16AudioPort = u16Port;
    atomic_store(&g_stAfAud.u16AudioPortAtomic, u16Port);
  }
  else
  {
    af__aud_close_loop_handles();
    if (NULL != g_stAfAud.pstLoop) { (void)dm_loop_run(g_stAfAud.pstLoop, DM_LOOP_RUN_DEFAULT); }
  }
  dm_mutex_lock(pstBoot->pstMtx);
  pstBoot->iErr = iErr;
  pstBoot->u16Port = u16Port;
  pstBoot->bDone = DM_TRUE;
  dm_cond_signal(pstBoot->pstCond);
  dm_mutex_unlock(pstBoot->pstMtx);

  if (DM_SUCCESS == iErr)
  {
    (void)dm_loop_run(g_stAfAud.pstLoop, DM_LOOP_RUN_DEFAULT);
    af__aud_stop_capture(DM_TRUE);
    af__audio_rx_stop();
  }
  if (g_stAfAud.bAeadReady)
  {
    mbedtls_chachapoly_free(&g_stAfAud.stTxAead);
    mbedtls_chachapoly_free(&g_stAfAud.stRxAead);
    g_stAfAud.bAeadReady = DM_FALSE;
  }
  if (NULL != g_stAfAud.pstLoop)
  {
    (void)dm_loop_destroy(g_stAfAud.pstLoop);
    g_stAfAud.pstLoop = NULL;
  }
}

#ifdef __cplusplus
}
#endif
