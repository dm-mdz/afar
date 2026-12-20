/**
 ******************************************************************************
 * @file    af_stream_tx.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   独立视频推流线程 T_video（UDP ChaCha20-Poly1305 + 交错 XOR FEC + 平滑 Pacing）。
 ******************************************************************************
 */

#ifdef __cplusplus
extern "C"
{
#endif

#include "stream/af_stream_int.h"

#include <string.h>

typedef struct af__tx_boot
{
  dm_mutex_t stMtx;
  dm_cond_t stCond;
  bool_t bMtxInited;
  bool_t bCondInited;
  bool_t bDone;
  int iErr;
  uint16 u16Port;
} af__tx_boot_st;

af__stream_tx_st g_stAfTx;

static void af__tx_pump(void);

void af__tx_post_core(dm_in af__stream_cb_kind_et eKind, dm_in int iReason)
{
  af__stream_cb_msg_st stMsg = {.eKind = eKind, .u64Gen = g_stAfTx.u64Gen, .iReason = iReason};
  (void)af_rt_post_async(AF_LINK_STREAM_STATE_CB, &stMsg, (uint32)sizeof(stMsg));
}

static void af__tx_free_cur(void)
{
  dm_free_tag(g_stAfTx.stCur.pu8Payload);
  memset(&g_stAfTx.stCur, 0, sizeof(g_stAfTx.stCur));
  atomic_store(&g_stAfTx.bCurActive, DM_FALSE);
}

static void af__tx_free_all_pending(void)
{
  af__tx_frame_st astDump[AF_STREAM_PENDING_SLOTS];
  uint32 u32Cnt = 0u;

  if (!g_stAfTx.bMtxInited)
  {
    return;
  }
  dm_mutex_lock(&g_stAfTx.stMtx);
  u32Cnt = g_stAfTx.u32PendingCnt;
  memcpy(astDump, g_stAfTx.astPending, sizeof(astDump));
  memset(g_stAfTx.astPending, 0, sizeof(g_stAfTx.astPending));
  g_stAfTx.u32PendingCnt = 0u;
  dm_mutex_unlock(&g_stAfTx.stMtx);
  for (uint32 i = 0u; i < u32Cnt; i++) { dm_free_tag(astDump[i].pu8Data); }
}

static void af__tx_drop_peer(dm_in int iReason)
{
  if (g_stAfTx.bPeerTmrInited) { (void)dm_timer_stop(&g_stAfTx.stPeerTimer); }
  if (g_stAfTx.bPaceTmrInited)
  {
    (void)dm_timer_stop(&g_stAfTx.stPaceTimer);
    g_stAfTx.bPaceArmed = DM_FALSE;
  }
  g_stAfTx.bHasPeer = DM_FALSE;
  atomic_store(&g_stAfTx.bHasPeerAtomic, DM_FALSE);
  af__tx_free_cur();
  /* 严守 AUD-V21-P1-10：绝不自关 stAsync，由 T_core 排空采集后统一停机 */
  if (!g_stAfTx.bDroppedNotified)
  {
    g_stAfTx.bDroppedNotified = DM_TRUE;
    af__tx_post_core(AF_ST_EV_TX_DROPPED, iReason);
  }
}

/* ============================ UDP 认证与控制收包 ============================ */

static void af__tx_on_sess_timeout(dm_io dm_timer_st *pstTmr)
{
  (void)pstTmr;
  if (!g_stAfTx.bHasPeer)
  {
    DM_LOG_WARN("af_stream_tx auth timeout (%ums, no HELLO)", (unsigned)g_stAfTx.u32AuthTimeoutMs);
    af__tx_drop_peer(DM_TIMEOUT);
  }
}

static void af__tx_on_peer_timeout(dm_io dm_timer_st *pstTmr)
{
  (void)pstTmr;
  if (g_stAfTx.bHasPeer)
  {
    DM_LOG_WARN("af_stream_tx peer timeout (%ums)", (unsigned)g_stAfTx.u32PeerTimeoutMs);
    af__tx_drop_peer(DM_TIMEOUT);
  }
}

static void af__tx_on_udp_alloc(dm_io dm_handle_st *pstH, dm_in size_t uSug,
                                dm_out dm_buf_st *pstBuf)
{
  (void)pstH;
  (void)uSug;
  *pstBuf = dm_buf_init((char *)g_stAfTx.au8RxScratch,
                        (unsigned int)sizeof(g_stAfTx.au8RxScratch));
}

static void af__tx_on_udp_recv(dm_io dm_udp_st *pstUdp, dm_in ssize_t nRead,
                               dm_in const dm_buf_st *pstBuf, dm_in const struct sockaddr *pstAddr,
                               dm_in unsigned uFlags)
{
  const uint8 *pu8Data = NULL;
  uint8 au8Sid[8];
  uint8 au8Nonce[AF_DP_AEAD_NONCE_LEN];
  uint8 au8Plain[AF_DP_VID_CTL_LEN];
  af_dp_vid_ctl_t stCtl;
  uint64 u64PktSeq = 0u;
  int iIsNewest = 0;

  (void)pstUdp;
  if ((nRead <= 0) || (NULL == pstAddr) || (NULL == pstBuf) || (NULL == pstBuf->base) ||
      (0u != (uFlags & DM_UDP_PARTIAL)) || (!g_stAfTx.bAeadReady) ||
      (AF_STREAM_CTL_WIRE_LEN != (size_t)nRead))
  {
    return;
  }
  pu8Data = (const uint8 *)pstBuf->base;
  if ((AF_DP_OK != af_dp_udp_outer_decode(au8Sid, &u64PktSeq, pu8Data)) ||
      (!dm_crypto_const_eq(au8Sid, g_stAfTx.au8SidBe, sizeof(au8Sid))))
  {
    return;
  }
  if (g_stAfTx.bHasPeer &&
      (!af__tx_peer_eq((const struct sockaddr *)&g_stAfTx.stPeerAddr, pstAddr)))
  {
    return;
  }
  af_dp_aead_nonce(au8Nonce, AF_DP_DIR_VID_I2M, u64PktSeq);
  if (DM_OK != dm_crypto_chacha20_poly1305_decrypt(
                   &(dm_crypto_chachapoly_opt_st){g_stAfTx.au8VidAuthKey, au8Nonce, pu8Data,
                                                  AF_DP_UDP_OUTER_LEN,
                                                  pu8Data + AF_DP_UDP_OUTER_LEN, AF_DP_VID_CTL_LEN},
                   pu8Data + AF_DP_UDP_OUTER_LEN + AF_DP_VID_CTL_LEN, au8Plain))
  {
    dm_diag_inc(&g_stAfTx.u64AeadFailCnt);
    return;
  }
  if ((AF_DP_OK != af_dp_replay_check(&g_stAfTx.stRxReplay, u64PktSeq, &iIsNewest)) ||
      (AF_DP_OK != af_dp_vid_ctl_decode(&stCtl, au8Plain, sizeof(au8Plain))))
  {
    dm_diag_inc(&g_stAfTx.u64ReplayDropCnt);
    return;
  }
  if (!g_stAfTx.bHasPeer)
  {
    if (AF_DP_VID_CTL_HELLO != stCtl.type) { return; }
    af__tx_copy_addr(&g_stAfTx.stPeerAddr, pstAddr);
    g_stAfTx.bHasPeer = DM_TRUE;
    atomic_store(&g_stAfTx.bHasPeerAtomic, DM_TRUE);
    DM_LOG_INFO("af_stream_tx peer HELLO authed (gen=%llu)", (unsigned long long)g_stAfTx.u64Gen);
    if (g_stAfTx.bSessTmrInited) { (void)dm_timer_stop(&g_stAfTx.stSessTimer); }
    if (g_stAfTx.bPeerTmrInited)
    {
      (void)dm_timer_start(&g_stAfTx.stPeerTimer, af__tx_on_peer_timeout,
                           g_stAfTx.u32PeerTimeoutMs, 0u);
    }
    af__tx_br_reset_on_auth();
    af__tx_post_core(AF_ST_EV_CLIENT_AUTHED, DM_SUCCESS);
    af__tx_pump();
    return;
  }
  if (AF_DP_VID_CTL_BYE == stCtl.type)
  {
    DM_LOG_INFO("af_stream_tx peer BYE received (gen=%llu)", (unsigned long long)g_stAfTx.u64Gen);
    af__tx_drop_peer(DM_EOF);
    return;
  }
  if (g_stAfTx.bPeerTmrInited)
  {
    (void)dm_timer_start(&g_stAfTx.stPeerTimer, af__tx_on_peer_timeout,
                         g_stAfTx.u32PeerTimeoutMs, 0u);
  }
  af__tx_br_eval(stCtl.loss_permille);
}

/* ============================ 分片、XOR FEC 与 1ms Pacing 泵 ============================ */

uint16 af__tx_calc_batch(dm_in uint16 u16Total)
{
  uint32 u32Batch = 0u;
  if (u16Total <= AF_STREAM_TX_BURST_MAX) { return u16Total; }
  u32Batch = ((uint32)u16Total + 2u) / 3u;
  if (u32Batch < AF_STREAM_TX_BURST_MAX) { u32Batch = AF_STREAM_TX_BURST_MAX; }
  if (u32Batch > AF_STREAM_TX_BATCH_CAP) { u32Batch = AF_STREAM_TX_BATCH_CAP; }
  return (uint16)u32Batch;
}

static bool_t af__tx_pull_next(void)
{
  for (;;)
  {
    af__tx_frame_st stF;
    af_dp_vid_tx_plan_t stPlan;
    bool_t bGot = DM_FALSE;

    dm_mutex_lock(&g_stAfTx.stMtx);
    if (g_stAfTx.bStop || (!g_stAfTx.bGenValid) || (0u == g_stAfTx.u32PendingCnt))
    {
      dm_mutex_unlock(&g_stAfTx.stMtx);
      return DM_FALSE;
    }
    stF = g_stAfTx.astPending[0];
    g_stAfTx.u32PendingCnt--;
    if (g_stAfTx.u32PendingCnt > 0u)
    {
      memmove(&g_stAfTx.astPending[0], &g_stAfTx.astPending[1],
              (size_t)g_stAfTx.u32PendingCnt * sizeof(af__tx_frame_st));
    }
    memset(&g_stAfTx.astPending[g_stAfTx.u32PendingCnt], 0, sizeof(af__tx_frame_st));
    bGot = (stF.u64Gen == g_stAfTx.u64Gen) ? DM_TRUE : DM_FALSE;
    dm_mutex_unlock(&g_stAfTx.stMtx);
    if (!bGot)
    {
      dm_free_tag(stF.pu8Data);
      continue;
    }
    g_stAfTx.u32FrameSeq = (0u == (++g_stAfTx.u32FrameSeq)) ? 1u : g_stAfTx.u32FrameSeq;
    af_dp_vid_tx_plan(stF.u32Len, stF.u32Flags, &stPlan);
    g_stAfTx.stCur.bActive = DM_TRUE;
    g_stAfTx.stCur.stHdr = (af_dp_vid_hdr_t){AF_DP_VID_MAGIC, g_stAfTx.u32FrameSeq, stF.u32Flags,
                                             stF.u32Len, stF.u64CaptureUs};
    g_stAfTx.stCur.pu8Payload = stF.pu8Data;
    g_stAfTx.stCur.u16TotalPkts = stPlan.total_cnt;
    g_stAfTx.stCur.u16NextPkt = 0u;
    g_stAfTx.stCur.u16BatchPkts = af__tx_calc_batch(stPlan.total_cnt);
    atomic_store(&g_stAfTx.bCurActive, DM_TRUE);
    return DM_TRUE;
  }
}

static int af__tx_send_one_chunk(dm_in uint16 u16PktIdx)
{
  uint8 au8Plain[AF_DP_VID_PLAIN_MAX];
  uint8 au8Wire[AF_DP_VID_UDP_MTU];
  uint8 au8Nonce[AF_DP_AEAD_NONCE_LEN];
  dm_buf_st stBuf;
  size_t uPlainLen = 0u;
  uint64 u64Seq = 0u;
  int iErr = DM_SUCCESS;

  if (!g_stAfTx.bAeadReady) { return DM_INVALID; }
  if (g_stAfTx.u64TxPktSeq >= AF_DP_SEQ_MAX_SAFE) { return AF_ERR_TOO_BIG; }
  if (AF_DP_OK != af_dp_vid_tx_build_chunk(&g_stAfTx.stCur.stHdr, g_stAfTx.stCur.pu8Payload,
                                           u16PktIdx, au8Plain, &uPlainLen))
  { return DM_INVALID; }
  u64Seq = g_stAfTx.u64TxPktSeq;
  if (AF_DP_OK != af_dp_udp_outer_encode(au8Wire, g_stAfTx.au8SidBe, u64Seq)) { return DM_INVALID; }
  af_dp_aead_nonce(au8Nonce, AF_DP_DIR_VID_M2I, u64Seq);
  if (DM_OK != dm_crypto_chacha20_poly1305_encrypt(
                   &(dm_crypto_chachapoly_opt_st){g_stAfTx.au8VidAuthKey, au8Nonce, au8Wire,
                                                  AF_DP_UDP_OUTER_LEN, au8Plain, uPlainLen},
                   au8Wire + AF_DP_UDP_OUTER_LEN, au8Wire + AF_DP_UDP_OUTER_LEN + uPlainLen))
  { return DM_FAILD; }
  stBuf = dm_buf_init((char *)au8Wire,
                      (unsigned int)(AF_DP_UDP_OUTER_LEN + uPlainLen + AF_DP_AEAD_TAG_LEN));
  iErr = dm_udp_try_send(&g_stAfTx.stUdp, &stBuf, 1u,
                         (const struct sockaddr *)&g_stAfTx.stPeerAddr);
  if (iErr >= 0)
  {
    g_stAfTx.u64TxPktSeq++;
    dm_diag_inc(&g_stAfTx.u64TxPktCnt);
    return DM_SUCCESS;
  }
  return iErr;
}

static void af__tx_on_pace(dm_io dm_timer_st *pstTmr)
{
  (void)pstTmr;
  g_stAfTx.bPaceArmed = DM_FALSE;
  af__tx_pump();
}

static void af__tx_arm_pace(void)
{
  if ((!g_stAfTx.bPaceArmed) && g_stAfTx.bPaceTmrInited)
  {
    g_stAfTx.bPaceArmed = DM_TRUE;
    (void)dm_timer_start(&g_stAfTx.stPaceTimer, af__tx_on_pace, 1u, 0u);
  }
}

static void af__tx_pump(void)
{
  while (g_stAfTx.bHasPeer && g_stAfTx.bUdpInited)
  {
    uint16 u16Sent = 0u;

    if ((!g_stAfTx.stCur.bActive) && (!af__tx_pull_next()))
    {
      return;
    }
    while ((g_stAfTx.stCur.u16NextPkt < g_stAfTx.stCur.u16TotalPkts) &&
           (u16Sent < g_stAfTx.stCur.u16BatchPkts))
    {
      int iErr = af__tx_send_one_chunk(g_stAfTx.stCur.u16NextPkt);
      if (AF_ERR_AGAIN == iErr)
      {
        dm_diag_inc(&g_stAfTx.u64SendAgainCnt);
        af__tx_arm_pace();
        return;
      }
      if (AF_ERR_TOO_BIG == iErr)
      {
        af__tx_drop_peer(AF_ERR_TOO_BIG);
        return;
      }
      g_stAfTx.stCur.u16NextPkt++;
      u16Sent++;
    }
    if (g_stAfTx.stCur.u16NextPkt < g_stAfTx.stCur.u16TotalPkts)
    {
      af__tx_arm_pace();
      return;
    }
    af__tx_free_cur();
  }
}

/* ============================ 循环句柄与线程生命周期 ============================ */

static void af__tx_send_bye(void)
{
  uint8 au8Plain[AF_DP_VID_CTL_LEN];
  uint8 au8Wire[AF_STREAM_CTL_WIRE_LEN];
  uint8 au8Nonce[AF_DP_AEAD_NONCE_LEN];
  af_dp_vid_ctl_t stBye = {AF_DP_VID_CTL_BYE, 0u};

  if ((!g_stAfTx.bHasPeer) || (!g_stAfTx.bAeadReady) || (!g_stAfTx.bUdpInited) ||
      (g_stAfTx.u64TxPktSeq >= AF_DP_SEQ_MAX_SAFE))
  {
    return;
  }
  if (AF_DP_OK != af_dp_vid_ctl_encode(au8Plain, &stBye))
  {
    return;
  }
  for (uint32 i = 0u; i < 2u; i++)
  {
    uint64 u64Seq = g_stAfTx.u64TxPktSeq++;
    if (AF_DP_OK != af_dp_udp_outer_encode(au8Wire, g_stAfTx.au8SidBe, u64Seq))
    {
      return;
    }
    af_dp_aead_nonce(au8Nonce, AF_DP_DIR_VID_M2I, u64Seq);
    if (DM_OK == dm_crypto_chacha20_poly1305_encrypt(
                     &(dm_crypto_chachapoly_opt_st){g_stAfTx.au8VidAuthKey, au8Nonce, au8Wire,
                                                    AF_DP_UDP_OUTER_LEN, au8Plain,
                                                    sizeof(au8Plain)},
                     au8Wire + AF_DP_UDP_OUTER_LEN,
                     au8Wire + AF_DP_UDP_OUTER_LEN + sizeof(au8Plain)))
    {
      dm_buf_st stBuf = dm_buf_init((char *)au8Wire, (unsigned int)sizeof(au8Wire));
      (void)dm_udp_try_send(&g_stAfTx.stUdp, &stBuf, 1u,
                            (const struct sockaddr *)&g_stAfTx.stPeerAddr);
    }
  }
}

static void af__tx_close_timer(dm_io dm_timer_st *pstTmr, dm_io bool_t *pbInited)
{
  if (*pbInited)
  {
    (void)dm_timer_stop(pstTmr);
    dm_close((dm_handle_st *)pstTmr, NULL);
    *pbInited = DM_FALSE;
  }
}

static void af__tx_close_loop_handles(void)
{
  bool_t bCloseAsync = DM_FALSE;

  af__tx_send_bye();
  if (g_stAfTx.bUdpInited)
  {
    (void)dm_udp_recv_stop(&g_stAfTx.stUdp);
    dm_close((dm_handle_st *)&g_stAfTx.stUdp, NULL);
    g_stAfTx.bUdpInited = DM_FALSE;
  }
  af__tx_close_timer(&g_stAfTx.stSessTimer, &g_stAfTx.bSessTmrInited);
  af__tx_close_timer(&g_stAfTx.stPeerTimer, &g_stAfTx.bPeerTmrInited);
  af__tx_close_timer(&g_stAfTx.stPaceTimer, &g_stAfTx.bPaceTmrInited);
  g_stAfTx.bPaceArmed = DM_FALSE;
  af__tx_free_cur();
  af__tx_free_all_pending();
  if (g_stAfTx.bMtxInited)
  {
    dm_mutex_lock(&g_stAfTx.stMtx);
    bCloseAsync = g_stAfTx.bAsyncInited;
    g_stAfTx.bAsyncArmed = DM_FALSE;
    g_stAfTx.bAsyncInited = DM_FALSE;
    dm_mutex_unlock(&g_stAfTx.stMtx);
  }
  if (bCloseAsync) { dm_close((dm_handle_st *)&g_stAfTx.stAsync, NULL); }
}

static void af__tx_on_async(dm_io dm_async_st *pstAsync)
{
  bool_t bStop = DM_FALSE;

  (void)pstAsync;
  dm_mutex_lock(&g_stAfTx.stMtx);
  bStop = g_stAfTx.bStop;
  dm_mutex_unlock(&g_stAfTx.stMtx);
  if (bStop) { af__tx_close_loop_handles(); return; }
  if (g_stAfTx.bHasPeer)
  {
    af__tx_br_eval(0u);
    if (!g_stAfTx.bPaceArmed) { af__tx_pump(); }
  }
}

static void af__tx_tune_udp_bufs(dm_io dm_udp_st *pstUdp) {
  static const int k_aiSnd[3] = {(int)AF_STREAM_UDP_SNDBUF, (int)(AF_STREAM_UDP_SNDBUF / 2u),
                                 (int)(AF_STREAM_UDP_SNDBUF / 4u)};
  int iReq = 0, iSnd = 0, iRcv = (int)AF_STREAM_UDP_RCVBUF;
  for (size_t i = 0u; i < 3u; i++) {
    iReq = k_aiSnd[i];
    if (DM_SUCCESS == dm_send_buffer_size((dm_handle_st *)pstUdp, &iReq)) { break; }
  }
  (void)dm_send_buffer_size((dm_handle_st *)pstUdp, &iSnd);
  (void)dm_recv_buffer_size((dm_handle_st *)pstUdp, &iRcv);
  iRcv = 0; (void)dm_recv_buffer_size((dm_handle_st *)pstUdp, &iRcv);
  atomic_store(&g_stAfTx.i32UdpSndBuf, (int32)iSnd); atomic_store(&g_stAfTx.i32UdpRcvBuf, (int32)iRcv);
  DM_LOG_INFO("[stream_tx] udp sndbuf req=%d got=%d rcvbuf=%d", iReq, iSnd, iRcv);
}

static int af__tx_bind_udp(dm_out uint16 *pu16Port)
{
  struct sockaddr_in6 stBind6;
  struct sockaddr_in stBind4;
  struct sockaddr_storage stLocal;
  int iNameLen = (int)sizeof(stLocal);
  int iErr = dm_udp_init(&g_stAfTx.stLoop, &g_stAfTx.stUdp);

  if (DM_SUCCESS != iErr) { return iErr; }
  g_stAfTx.bUdpInited = DM_TRUE;
  iErr = (DM_SUCCESS == dm_ip6_addr("::", 0, &stBind6))
             ? dm_udp_bind(&g_stAfTx.stUdp, (const struct sockaddr *)&stBind6, 0u)
             : DM_FAILD;
  if (DM_SUCCESS != iErr)
  {
    dm_close((dm_handle_st *)&g_stAfTx.stUdp, NULL);
    g_stAfTx.bUdpInited = DM_FALSE;
    (void)dm_run(&g_stAfTx.stLoop, DM_RUN_DEFAULT);
    iErr = dm_udp_init(&g_stAfTx.stLoop, &g_stAfTx.stUdp);
    if (DM_SUCCESS == iErr)
    {
      g_stAfTx.bUdpInited = DM_TRUE;
      iErr = (DM_SUCCESS == dm_ip4_addr("0.0.0.0", 0, &stBind4))
                 ? dm_udp_bind(&g_stAfTx.stUdp, (const struct sockaddr *)&stBind4, 0u)
                 : DM_FAILD;
    }
  }
  if (DM_SUCCESS != iErr) { return iErr; }
  af__tx_tune_udp_bufs(&g_stAfTx.stUdp);
  memset(&stLocal, 0, sizeof(stLocal));
  iErr = dm_udp_getsockname(&g_stAfTx.stUdp, (struct sockaddr *)&stLocal, &iNameLen);
  if (DM_SUCCESS == iErr) { *pu16Port = af__tx_addr_port((const struct sockaddr *)&stLocal); }
  return iErr;
}

static int af__tx_init_handles(dm_out uint16 *pu16Port)
{
  int iErr = dm_loop_init(&g_stAfTx.stLoop);

  if (DM_SUCCESS != iErr) { return iErr; }
  g_stAfTx.bLoopInited = DM_TRUE;
  /* 先绑定 UDP（此时 loop 上尚无 async/timer，IPv6 回退可安全排空 close 回调） */
  iErr = af__tx_bind_udp(pu16Port);
  if ((DM_SUCCESS == iErr) &&
      (DM_SUCCESS == (iErr = dm_async_init(&g_stAfTx.stLoop, &g_stAfTx.stAsync, af__tx_on_async))))
  {
    dm_mutex_lock(&g_stAfTx.stMtx);
    g_stAfTx.bAsyncInited = DM_TRUE;
    g_stAfTx.bAsyncArmed = DM_TRUE;
    dm_mutex_unlock(&g_stAfTx.stMtx);
  }
  if ((DM_SUCCESS == iErr) && (DM_SUCCESS == (iErr = dm_timer_init(&g_stAfTx.stLoop, &g_stAfTx.stSessTimer))))
  { g_stAfTx.bSessTmrInited = DM_TRUE; }
  if ((DM_SUCCESS == iErr) && (DM_SUCCESS == (iErr = dm_timer_init(&g_stAfTx.stLoop, &g_stAfTx.stPeerTimer))))
  { g_stAfTx.bPeerTmrInited = DM_TRUE; }
  if ((DM_SUCCESS == iErr) && (DM_SUCCESS == (iErr = dm_timer_init(&g_stAfTx.stLoop, &g_stAfTx.stPaceTimer))))
  { g_stAfTx.bPaceTmrInited = DM_TRUE; }
  if (DM_SUCCESS == iErr)
  { iErr = dm_udp_recv_start(&g_stAfTx.stUdp, af__tx_on_udp_alloc, af__tx_on_udp_recv); }
  return iErr;
}

static void af__tx_thread_entry(dm_io void *pvArg)
{
  af__tx_boot_st *pstBoot = (af__tx_boot_st *)pvArg;
  uint16 u16Port = 0u;
  int iErr = DM_SUCCESS;

  (void)dm_thread_setname("af_video");
  (void)dm_thread_setpriority(dm_thread_self(), DM_THREAD_PRIORITY_ABOVE_NORMAL);
  g_stAfTx.bAeadReady = DM_TRUE;
  iErr = af__tx_init_handles(&u16Port);
  if (DM_SUCCESS == iErr)
  {
    (void)dm_timer_start(&g_stAfTx.stSessTimer, af__tx_on_sess_timeout, g_stAfTx.u32AuthTimeoutMs, 0u);
    atomic_store(&g_stAfTx.bLoopAlive, DM_TRUE);
  }
  else
  {
    af__tx_close_loop_handles();
    if (g_stAfTx.bLoopInited) { (void)dm_run(&g_stAfTx.stLoop, DM_RUN_DEFAULT); }
  }
  dm_mutex_lock(&pstBoot->stMtx);
  pstBoot->iErr = iErr;
  pstBoot->u16Port = u16Port;
  pstBoot->bDone = DM_TRUE;
  dm_cond_signal(&pstBoot->stCond);
  dm_mutex_unlock(&pstBoot->stMtx);
  if (DM_SUCCESS == iErr)
  {
    (void)dm_run(&g_stAfTx.stLoop, DM_RUN_DEFAULT);
    atomic_store(&g_stAfTx.bLoopAlive, DM_FALSE);
    af__tx_close_loop_handles();
    (void)dm_run(&g_stAfTx.stLoop, DM_RUN_DEFAULT);
    af__tx_free_cur();
    af__tx_free_all_pending();
  }
  g_stAfTx.bAeadReady = DM_FALSE;
  dm_mem_zeroize(g_stAfTx.au8SidBe, sizeof(g_stAfTx.au8SidBe));
  dm_mem_zeroize(g_stAfTx.au8VidAuthKey, sizeof(g_stAfTx.au8VidAuthKey));
  if (g_stAfTx.bLoopInited) { (void)dm_loop_close(&g_stAfTx.stLoop); g_stAfTx.bLoopInited = DM_FALSE; }
}

/* ============================ 8 槽邮箱投递与停机 API ============================ */

static bool_t af__tx_is_p(dm_in uint32 u32Flags)
{
  return (0u == (u32Flags & (AF_VFLAG_KEYFRAME | AF_VFLAG_CONFIG))) ? DM_TRUE : DM_FALSE;
}

static void af__tx_evict_for_idr(dm_in af__tx_frame_st stIn, dm_in bool_t bHasPeer,
                                 dm_out uint8 **ppu8Drop)
{
  uint32 u32Idx = AF_STREAM_PENDING_SLOTS - 1u;

  for (uint32 i = 0u; i < AF_STREAM_PENDING_SLOTS; i++)
  {
    if (af__tx_is_p(g_stAfTx.astPending[i].u32Flags)) { u32Idx = i; break; }
  }
  *ppu8Drop = g_stAfTx.astPending[u32Idx].pu8Data;
  if (bHasPeer && af__tx_is_p(g_stAfTx.astPending[u32Idx].u32Flags))
  {
    dm_diag_inc(&g_stAfTx.u64DroppedPCnt);
  }
  if ((u32Idx + 1u) < AF_STREAM_PENDING_SLOTS)
  {
    memmove(&g_stAfTx.astPending[u32Idx], &g_stAfTx.astPending[u32Idx + 1u],
            (size_t)(AF_STREAM_PENDING_SLOTS - 1u - u32Idx) * sizeof(af__tx_frame_st));
  }
  g_stAfTx.astPending[AF_STREAM_PENDING_SLOTS - 1u] = stIn;
}

static void af__tx_enqueue_locked(dm_in const af_stream_enc_frame_st *pstFrame,
                                  dm_out uint8 *apu8Drop[AF_STREAM_PENDING_SLOTS],
                                  dm_out bool_t *pbTriggerIdr)
{
  af__tx_frame_st stIn = {pstFrame->u64Gen, pstFrame->u32Flags, pstFrame->u64CaptureUs,
                          pstFrame->pu8Data, pstFrame->u32Len};
  bool_t bIsP = af__tx_is_p(stIn.u32Flags);
  bool_t bHasPeer = atomic_load(&g_stAfTx.bHasPeerAtomic);

  memset(apu8Drop, 0, sizeof(uint8 *) * AF_STREAM_PENDING_SLOTS);
  *pbTriggerIdr = DM_FALSE;
  if (bIsP && g_stAfTx.bWaitIdr)
  {
    apu8Drop[0] = stIn.pu8Data;
    if (bHasPeer)
    {
      *pbTriggerIdr = DM_TRUE;
      dm_diag_inc(&g_stAfTx.u64DroppedPCnt);
    }
    return;
  }
  if (0u != (stIn.u32Flags & AF_VFLAG_CONFIG))
  {
    /* 配置和紧随其后的 IDR 必须成对入箱，先清空旧帧 */
    for (uint32 i = 0u; i < g_stAfTx.u32PendingCnt; ++i)
    {
      apu8Drop[i] = g_stAfTx.astPending[i].pu8Data;
      if (bHasPeer && af__tx_is_p(g_stAfTx.astPending[i].u32Flags))
      {
        dm_diag_inc(&g_stAfTx.u64DroppedPCnt);
      }
    }
    memset(g_stAfTx.astPending, 0, sizeof(g_stAfTx.astPending));
    g_stAfTx.u32PendingCnt = 0u;
    g_stAfTx.bWaitIdr = DM_TRUE;
  }
  else if (0u != (stIn.u32Flags & AF_VFLAG_KEYFRAME)) { g_stAfTx.bWaitIdr = DM_FALSE; }
  if (g_stAfTx.u32PendingCnt < AF_STREAM_PENDING_SLOTS)
  {
    g_stAfTx.astPending[g_stAfTx.u32PendingCnt++] = stIn;
    return;
  }
  if (bIsP)
  {
    apu8Drop[0] = stIn.pu8Data;
    g_stAfTx.bWaitIdr = DM_TRUE;
    if (bHasPeer)
    {
      *pbTriggerIdr = DM_TRUE;
      dm_diag_inc(&g_stAfTx.u64DroppedPCnt);
    }
    return;
  }
  af__tx_evict_for_idr(stIn, bHasPeer, &apu8Drop[0]);
}

void af__stream_tx_submit(dm_in const af_stream_enc_frame_st *pstFrame)
{
  uint8 *apu8Drop[AF_STREAM_PENDING_SLOTS] = {0};
  bool_t bTriggerIdr = DM_FALSE;
  uint64 u64Gen = 0u;

  if ((NULL == pstFrame) || (!g_stAfTx.bMtxInited))
  {
    if (NULL != pstFrame) { dm_free_tag(pstFrame->pu8Data); }
    return;
  }
  dm_mutex_lock(&g_stAfTx.stMtx);
  if ((!g_stAfTx.bRunning) || g_stAfTx.bStop || (!g_stAfTx.bGenValid) ||
      (pstFrame->u64Gen != g_stAfTx.u64Gen) || (!g_stAfTx.bAsyncArmed))
  {
    apu8Drop[0] = pstFrame->pu8Data;
  }
  else
  {
    u64Gen = g_stAfTx.u64Gen;
    af__tx_enqueue_locked(pstFrame, apu8Drop, &bTriggerIdr);
    (void)dm_async_send(&g_stAfTx.stAsync);
  }
  dm_mutex_unlock(&g_stAfTx.stMtx);
  for (uint32 i = 0u; i < AF_STREAM_PENDING_SLOTS; i++) { dm_free_tag(apu8Drop[i]); }
  if (bTriggerIdr) { (void)af_rt_post_async(AF_LINK_STREAM_REQ_IDR, &u64Gen, (uint32)sizeof(u64Gen)); }
}

int af__stream_tx_start(dm_in const af__stream_tx_cfg_st *pstCfg, dm_out uint16 *pu16Port)
{
  af__tx_boot_st stBoot = {0};
  int iErr = DM_ALLOC;

  memset(&g_stAfTx, 0, sizeof(g_stAfTx));
  g_stAfTx.u64Gen = pstCfg->u64Gen;
  g_stAfTx.u32AuthTimeoutMs = pstCfg->u32AuthTimeoutMs;
  g_stAfTx.u32PeerTimeoutMs = (pstCfg->u32AuthTimeoutMs < AF_STREAM_AUTH_TIMEOUT_MS)
                                  ? ((pstCfg->u32AuthTimeoutMs * 3u > 600u)
                                         ? (pstCfg->u32AuthTimeoutMs * 3u)
                                         : 600u)
                                  : AF_STREAM_PEER_TIMEOUT_MS;
  g_stAfTx.u64TxPktSeq = 1ull;
  af__tx_br_init(pstCfg->u16EffFps, pstCfg->bChroma444);
  g_stAfTx.bGenValid = DM_TRUE;
  g_stAfTx.bRunning = DM_TRUE;
  af_dp_replay_init(&g_stAfTx.stRxReplay);
  memcpy(g_stAfTx.au8SidBe, pstCfg->au8SidBe, sizeof(g_stAfTx.au8SidBe));
  memcpy(g_stAfTx.au8VidAuthKey, pstCfg->au8VidAuthKey, sizeof(g_stAfTx.au8VidAuthKey));

  if (DM_SUCCESS == dm_mutex_init(&g_stAfTx.stMtx)) { g_stAfTx.bMtxInited = DM_TRUE; }
  if (g_stAfTx.bMtxInited && (DM_SUCCESS == dm_mutex_init(&stBoot.stMtx)))
  {
    stBoot.bMtxInited = DM_TRUE;
  }
  if (stBoot.bMtxInited && (DM_SUCCESS == dm_cond_init(&stBoot.stCond)))
  {
    stBoot.bCondInited = DM_TRUE;
  }
  if (stBoot.bCondInited &&
      (DM_SUCCESS == (iErr = dm_thread_create(&g_stAfTx.stThread, af__tx_thread_entry, &stBoot))))
  {
    g_stAfTx.bThreadStarted = DM_TRUE;
    dm_mutex_lock(&stBoot.stMtx);
    while (!stBoot.bDone)
    {
      dm_cond_wait(&stBoot.stCond, &stBoot.stMtx);
    }
    iErr = stBoot.iErr;
    *pu16Port = stBoot.u16Port;
    dm_mutex_unlock(&stBoot.stMtx);
  }
  if (stBoot.bCondInited) { dm_cond_destroy(&stBoot.stCond); }
  if (stBoot.bMtxInited) { dm_mutex_destroy(&stBoot.stMtx); }
  if (DM_SUCCESS != iErr)
  {
    af__stream_tx_stop_join();
  }
  return iErr;
}

void af__stream_tx_invalidate_gen(void)
{
  if (g_stAfTx.bMtxInited)
  {
    dm_mutex_lock(&g_stAfTx.stMtx);
    g_stAfTx.bGenValid = DM_FALSE;
    dm_mutex_unlock(&g_stAfTx.stMtx);
  }
}

void af__stream_tx_stop_join(void)
{
  if (g_stAfTx.bMtxInited)
  {
    dm_mutex_lock(&g_stAfTx.stMtx);
    g_stAfTx.bGenValid = DM_FALSE;
    g_stAfTx.bRunning = DM_FALSE;
    if (!g_stAfTx.bStop)
    {
      g_stAfTx.bStop = DM_TRUE;
      if (g_stAfTx.bAsyncArmed) { (void)dm_async_send(&g_stAfTx.stAsync); }
    }
    dm_mutex_unlock(&g_stAfTx.stMtx);
  }
  if (g_stAfTx.bThreadStarted)
  {
    (void)dm_thread_join(&g_stAfTx.stThread);
    g_stAfTx.bThreadStarted = DM_FALSE;
  }
  {
    uint64 u64Pkts = dm_diag_load(&g_stAfTx.u64TxPktCnt);
    uint64 u64Drop = dm_diag_load(&g_stAfTx.u64DroppedPCnt);
    uint64 u64Again = dm_diag_load(&g_stAfTx.u64SendAgainCnt);
    uint64 u64Aead = dm_diag_load(&g_stAfTx.u64AeadFailCnt);
    uint64 u64Replay = dm_diag_load(&g_stAfTx.u64ReplayDropCnt);
    if ((u64Pkts > 0u) || (u64Drop > 0u) || (u64Again > 0u) || (u64Aead > 0u) || (u64Replay > 0u))
    {
      DM_LOG_INFO("af_stream_tx stop (pkts=%llu dropped_p=%llu send_again=%llu aead_fail=%llu "
                  "replay_drop=%llu br=%u)",
                  (unsigned long long)u64Pkts, (unsigned long long)u64Drop,
                  (unsigned long long)u64Again, (unsigned long long)u64Aead,
                  (unsigned long long)u64Replay, g_stAfTx.u32CurBitrateBps);
    }
  }
  if (g_stAfTx.bMtxInited)
  {
    dm_mutex_destroy(&g_stAfTx.stMtx);
    g_stAfTx.bMtxInited = DM_FALSE;
  }
  g_stAfTx.bAeadReady = DM_FALSE;
  dm_mem_zeroize(g_stAfTx.au8SidBe, sizeof(g_stAfTx.au8SidBe));
  dm_mem_zeroize(g_stAfTx.au8VidAuthKey, sizeof(g_stAfTx.au8VidAuthKey));
}

void af__stream_tx_get_stats(dm_out af__stream_tx_stats_st *pstOut)
{
  static const uint8 kZero[32] = {0};

  if (NULL != pstOut)
  {
    pstOut->u64SendAgainCnt = dm_diag_load(&g_stAfTx.u64SendAgainCnt);
    pstOut->u64DroppedPCnt = dm_diag_load(&g_stAfTx.u64DroppedPCnt);
    pstOut->u64TxPktCnt = dm_diag_load(&g_stAfTx.u64TxPktCnt);
    pstOut->bLoopAlive = atomic_load(&g_stAfTx.bLoopAlive);
    pstOut->bCurActive = atomic_load(&g_stAfTx.bCurActive);
    pstOut->bHasPeer = atomic_load(&g_stAfTx.bHasPeerAtomic);
    pstOut->bKeysZeroed =
        (dm_crypto_const_eq(g_stAfTx.au8SidBe, kZero, sizeof(g_stAfTx.au8SidBe)) &&
         dm_crypto_const_eq(g_stAfTx.au8VidAuthKey, kZero, sizeof(g_stAfTx.au8VidAuthKey)))
            ? DM_TRUE
            : DM_FALSE;
    pstOut->i32UdpSndBuf = atomic_load(&g_stAfTx.i32UdpSndBuf); pstOut->i32UdpRcvBuf = atomic_load(&g_stAfTx.i32UdpRcvBuf);
  }
}

#ifdef __cplusplus
}
#endif
