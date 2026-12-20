/**
 * @file    af_client_vid_rx.c
 * @brief   独立 T_vid_rx 线程：纯 DM UDP 收包、ChaCha20-Poly1305 AEAD、XOR FEC 重组与限流 REQ_IDR。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "cli_vid"

#include "af_client_internal.h"
#include <string.h>

#define AF_CLI_VID_CTL_WIRE_LEN  (AF_DP_UDP_OUTER_LEN + AF_DP_VID_CTL_LEN + AF_DP_AEAD_TAG_LEN)
#define AF_CLI_VID_MIN_DATA_WIRE (AF_DP_UDP_OUTER_LEN + AF_DP_VID_CHUNK_HDR_LEN + AF_DP_AEAD_TAG_LEN)
#define AF_CLI_VID_KA_MS         1000u
#define AF_CLI_VID_IDR_MIN_NS    300000000ULL
#define AF_CLI_VID_UDP_RCVBUF_8M (8 * 1024 * 1024)
#define AF_CLI_VID_UDP_RCVBUF_4M (4 * 1024 * 1024)
#define AF_CLI_VID_UDP_RCVBUF_2M (2 * 1024 * 1024)

typedef struct af__vid_boot {
  dm_mutex_t stMtx;
  dm_cond_t stCond;
  bool_t bMtxInit, bCondInit, bDone;
  int iErr;
} af__vid_boot_st;

typedef struct af__vid_ctx {
  dm_thread_t stThread;
  dm_mutex_t stMtx;
  dm_loop_st stLoop;
  dm_udp_st stUdp;
  dm_timer_st stKaTimer;
  dm_async_st stAsync;
  bool_t bThreadStarted, bMtxInit, bLoopInit, bUdpInit, bKaInit;
  bool_t bAsyncInit, bAsyncArmed, bStop, bIsIpv6, bFirstSent;
  uint64 u64Gen, u64TxPktSeq, u64StartNs;
  int32 i32UdpRcvBuf;
  uint16 u16Width, u16Height;
  struct sockaddr_storage stPeer;
  uint8 au8SidBe[8], au8KeyVidAuth[32], au8RxScratch[AF_DP_VID_UDP_MTU + 64u];
  af_dp_replay_t stReplay;
  af_dp_vid_rx_t stRx;
  uint8 *pu8Slot0, *pu8Slot1;
  _Atomic bool_t abFirstIdrLogged;
  _Atomic uint64 a64FirstIdrMs, a64LastIdrNs, a64HotRxPkts, a64HotAeadErr;
} af__vid_ctx_st;

static af__vid_ctx_st g_stVid;

static bool_t af__vid_resolve_peer(dm_in const char *pcAddr, dm_in uint16 u16Port,
                                   dm_out struct sockaddr_storage *pstOut, dm_out bool_t *pbIpv6) {
  af_cli_http_addr_st stP;
  if ((NULL == pcAddr) || (0u == u16Port) || (NULL == pstOut) || (NULL == pbIpv6) ||
      (DM_SUCCESS != af_cli_http_parse_addr(pcAddr, &stP))) { return DM_FALSE; }
  memset(pstOut, 0, sizeof(*pstOut));
  if (0 == dm_ip4_addr(stP.acHost, (int)u16Port, (struct sockaddr_in *)pstOut)) {
    *pbIpv6 = DM_FALSE; return DM_TRUE;
  }
  if (0 == dm_ip6_addr(stP.acHost, (int)u16Port, (struct sockaddr_in6 *)pstOut)) {
    *pbIpv6 = DM_TRUE; return DM_TRUE;
  }
  return DM_FALSE;
}

static void af__vid_send_ctl(dm_in uint8 u8Type, dm_in uint32 u32Loss) {
  uint8 au8Plain[AF_DP_VID_CTL_LEN], au8Wire[AF_CLI_VID_CTL_WIRE_LEN], au8Nonce[AF_DP_AEAD_NONCE_LEN];
  af_dp_vid_ctl_t stCtl = {u8Type, (u32Loss > 1000u) ? 1000u : u32Loss};
  uint64 u64Seq = 0u;
  if ((!g_stVid.bUdpInit) || (g_stVid.u64TxPktSeq >= AF_DP_SEQ_MAX_SAFE) ||
      (AF_DP_OK != af_dp_vid_ctl_encode(au8Plain, &stCtl))) { return; }
  u64Seq = g_stVid.u64TxPktSeq++;
  if (AF_DP_OK != af_dp_udp_outer_encode(au8Wire, g_stVid.au8SidBe, u64Seq)) { return; }
  af_dp_aead_nonce(au8Nonce, AF_DP_DIR_VID_I2M, u64Seq);
  if (DM_OK == dm_crypto_chacha20_poly1305_encrypt(
                   &(dm_crypto_chachapoly_opt_st){g_stVid.au8KeyVidAuth, au8Nonce, au8Wire,
                                                  AF_DP_UDP_OUTER_LEN, au8Plain, sizeof(au8Plain)},
                   au8Wire + AF_DP_UDP_OUTER_LEN, au8Wire + AF_DP_UDP_OUTER_LEN + sizeof(au8Plain))) {
    dm_buf_st stBuf = dm_buf_init((char *)au8Wire, (unsigned int)sizeof(au8Wire));
    (void)dm_udp_try_send(&g_stVid.stUdp, &stBuf, 1u, (const struct sockaddr *)&g_stVid.stPeer);
  }
  dm_mem_zeroize(au8Plain, sizeof(au8Plain));
}

static void af__vid_on_keepalive(dm_io dm_timer_st *pstTmr) {
  uint64 u64Tot = (uint64)g_stVid.stRx.total_frames_ok + (uint64)g_stVid.stRx.total_frames_lost;
  uint32 u32Loss = (u64Tot > 0u) ? (uint32)(((uint64)g_stVid.stRx.total_frames_lost * 1000ULL) / u64Tot) : 0u;
  (void)pstTmr;
  af__vid_send_ctl(AF_DP_VID_CTL_KEEPALIVE, u32Loss);
}

static void af__vid_on_alloc(dm_io dm_handle_st *pstH, dm_in size_t uSug, dm_out dm_buf_st *pstBuf) {
  (void)pstH; (void)uSug;
  *pstBuf = dm_buf_init((char *)g_stVid.au8RxScratch, (unsigned int)sizeof(g_stVid.au8RxScratch));
}

static bool_t af__vid_check_bounds(dm_in const uint8 *pu8Plain, dm_in size_t uPlainLen) {
  af_dp_vid_chunk_hdr_t stCh;
  if (AF_DP_OK != af_dp_vid_chunk_hdr_decode(&stCh, pu8Plain, uPlainLen)) { return DM_FALSE; }
  if ((stCh.frame_len > AF_DP_VID_PAYLOAD_MAX) || (0u == stCh.data_cnt) ||
      (stCh.data_cnt > AF_DP_VID_MAX_DATA_CHUNKS) || (stCh.fec_cnt > AF_DP_VID_FEC_MAX)) { return DM_FALSE; }
  if ((AF_DP_VID_PKT_DATA == stCh.pkt_kind) && (stCh.chunk_idx >= stCh.data_cnt)) { return DM_FALSE; }
  if ((AF_DP_VID_PKT_FEC == stCh.pkt_kind) && (stCh.chunk_idx >= stCh.fec_cnt)) { return DM_FALSE; }
  return DM_TRUE;
}

static void af__vid_emit_frame(dm_in const af_dp_vid_rx_slot_t *pstS) {
  af_cli_vid_frame_st stF;
  if (0u != (pstS->flags & AF_VFLAG_CONFIG)) {
    af_dp_vid_config_t stCfg;
    if (AF_DP_OK == af_dp_vid_config_decode(&stCfg, pstS->data_buf, pstS->frame_len)) {
      g_stVid.u16Width = stCfg.width; g_stVid.u16Height = stCfg.height;
    }
  }
  memset(&stF, 0, sizeof(stF));
  stF.u64Gen = g_stVid.u64Gen; stF.u32FrameSeq = pstS->frame_seq; stF.u32Flags = pstS->flags;
  stF.u64CaptureUs = pstS->capture_us; stF.pu8Data = pstS->data_buf; stF.u32Len = pstS->frame_len;
  stF.u16Width = g_stVid.u16Width; stF.u16Height = g_stVid.u16Height;
  dm_diag_inc(&g_stAfCli.stDfx.stVidDecFrames);
  if ((0u != (pstS->flags & AF_VFLAG_KEYFRAME)) &&
      (!atomic_load_explicit(&g_stVid.abFirstIdrLogged, memory_order_relaxed))) {
    uint64 u64NowNs = dm_hrtime();
    uint64 u64FirstIdrMs = ((0ULL != g_stVid.u64StartNs) && (u64NowNs >= g_stVid.u64StartNs))
                               ? ((u64NowNs - g_stVid.u64StartNs) / 1000000ULL)
                               : 0ULL;
    atomic_store_explicit(&g_stVid.a64FirstIdrMs, u64FirstIdrMs, memory_order_relaxed);
    atomic_store_explicit(&g_stVid.abFirstIdrLogged, DM_TRUE, memory_order_release);
    DM_LOG_INFO("[cli_vid_rx] udp rcvbuf=%d first_idr_ms=%llu",
                (int)g_stVid.i32UdpRcvBuf, (unsigned long long)u64FirstIdrMs);
  }
  if (NULL != g_stAfCli.stOps.pfVideoSubmit) { (void)g_stAfCli.stOps.pfVideoSubmit(&stF); }
  if (!g_stVid.bFirstSent) {
    g_stVid.bFirstSent = DM_TRUE;
    af_cli_direct_on_first_frame(g_stVid.u64Gen);
  }
}

int af_cli_vid_rx_wire_feed(dm_in const uint8 *pu8D, dm_in size_t uLen) {
  uint8 au8Sid[8], au8Nonce[AF_DP_AEAD_NONCE_LEN], au8Plain[AF_DP_VID_PLAIN_MAX];
  uint64 u64Seq = 0u;
  size_t uPL = 0u;
  int iNew = 0, iRc = 0;
  uint32 u32PFec = 0u, u32PLost = 0u;
  af_dp_vid_rx_slot_t *pstR = NULL;
  if ((NULL == pu8D) || (uLen < AF_CLI_VID_CTL_WIRE_LEN) || (uLen > AF_DP_VID_UDP_MTU) ||
      (AF_DP_OK != af_dp_udp_outer_decode(au8Sid, &u64Seq, pu8D)) ||
      (!dm_crypto_const_eq(au8Sid, g_stVid.au8SidBe, sizeof(au8Sid))) ||
      (0u == u64Seq) || (u64Seq >= AF_DP_SEQ_MAX_SAFE)) { return AF_ERR_CLI_BAD_ARG; }
  uPL = uLen - AF_DP_UDP_OUTER_LEN - AF_DP_AEAD_TAG_LEN;
  if (uPL > sizeof(au8Plain)) { return AF_ERR_CLI_BAD_ARG; }
  af_dp_aead_nonce(au8Nonce, AF_DP_DIR_VID_M2I, u64Seq);
  if (DM_OK != dm_crypto_chacha20_poly1305_decrypt(
                   &(dm_crypto_chachapoly_opt_st){g_stVid.au8KeyVidAuth, au8Nonce, pu8D,
                                                  AF_DP_UDP_OUTER_LEN, pu8D + AF_DP_UDP_OUTER_LEN, uPL},
                   pu8D + AF_DP_UDP_OUTER_LEN + uPL, au8Plain)) {
    (void)atomic_fetch_add_explicit(&g_stVid.a64HotAeadErr, 1ULL, memory_order_relaxed);
    dm_diag_inc(&g_stAfCli.stDfx.stAeadErrCnt);
    return AF_ERR_CLI_AEAD_FAIL;
  }
  if (AF_DP_OK != af_dp_replay_check(&g_stVid.stReplay, u64Seq, &iNew)) { return AF_ERR_CLI_BAD_ARG; }
  (void)atomic_fetch_add_explicit(&g_stVid.a64HotRxPkts, 1ULL, memory_order_relaxed);
  dm_diag_inc(&g_stAfCli.stDfx.stVidRxPkts);
  if (AF_DP_VID_CTL_LEN == uPL) {
    af_dp_vid_ctl_t stCtl;
    if ((AF_DP_OK == af_dp_vid_ctl_decode(&stCtl, au8Plain, uPL)) && (AF_DP_VID_CTL_BYE == stCtl.type)) {
      af_cli_direct_on_peer_bye(g_stVid.u64Gen);
    }
    return DM_SUCCESS;
  }
  if ((uLen < AF_CLI_VID_MIN_DATA_WIRE) || (!af__vid_check_bounds(au8Plain, uPL))) { return AF_ERR_CLI_BAD_ARG; }
  u32PFec = g_stVid.stRx.total_fec_recovered; u32PLost = g_stVid.stRx.total_frames_lost;
  iRc = af_dp_vid_rx_push(&g_stVid.stRx, au8Plain, uPL, &pstR);
  if (g_stVid.stRx.total_fec_recovered > u32PFec) {
    dm_diag_add(&g_stAfCli.stDfx.stVidFecRec, (uint64)(g_stVid.stRx.total_fec_recovered - u32PFec));
  }
  if (g_stVid.stRx.total_frames_lost > u32PLost) {
    dm_diag_add(&g_stAfCli.stDfx.stVidDropFrames, (uint64)(g_stVid.stRx.total_frames_lost - u32PLost));
  }
  if (g_stVid.stRx.evicted_incomplete) { af_cli_vid_req_idr(); }
  if ((AF_DP_VID_RX_READY == iRc) && (NULL != pstR)) { af__vid_emit_frame(pstR); }
  return DM_SUCCESS;
}

static void af__vid_on_udp_recv(dm_io dm_udp_st *pstUdp, dm_in ssize_t nRead,
                                dm_in const dm_buf_st *pstBuf,
                                dm_in const struct sockaddr *pstAddr, dm_in unsigned uFlags) {
  (void)pstUdp;
  if ((nRead <= 0) || (NULL == pstAddr) || (NULL == pstBuf) || (NULL == pstBuf->base) ||
      (0u != (uFlags & DM_UDP_PARTIAL))) { return; }
  (void)af_cli_vid_rx_wire_feed((const uint8 *)pstBuf->base, (size_t)nRead);
}

static void af__vid_close_handles(void) {
  bool_t bCloseAsync = DM_FALSE;
  af__vid_send_ctl(AF_DP_VID_CTL_BYE, 0u);
  af__vid_send_ctl(AF_DP_VID_CTL_BYE, 0u);
  if (g_stVid.bUdpInit) {
    (void)dm_udp_recv_stop(&g_stVid.stUdp);
    dm_close((dm_handle_st *)&g_stVid.stUdp, NULL);
    g_stVid.bUdpInit = DM_FALSE;
  }
  if (g_stVid.bKaInit) {
    (void)dm_timer_stop(&g_stVid.stKaTimer);
    dm_close((dm_handle_st *)&g_stVid.stKaTimer, NULL);
    g_stVid.bKaInit = DM_FALSE;
  }
  if (g_stVid.bMtxInit) {
    dm_mutex_lock(&g_stVid.stMtx);
    bCloseAsync = g_stVid.bAsyncInit;
    g_stVid.bAsyncArmed = DM_FALSE; g_stVid.bAsyncInit = DM_FALSE;
    dm_mutex_unlock(&g_stVid.stMtx);
  }
  if (bCloseAsync) { dm_close((dm_handle_st *)&g_stVid.stAsync, NULL); }
}

static void af__vid_on_async(dm_io dm_async_st *pstAsync) {
  bool_t bStop = DM_FALSE;
  (void)pstAsync;
  dm_mutex_lock(&g_stVid.stMtx); bStop = g_stVid.bStop; dm_mutex_unlock(&g_stVid.stMtx);
  if (bStop) { af__vid_close_handles(); }
}

int32 af_cli_vid_tune_rcvbuf(dm_io dm_udp_st *pstUdp, dm_out int32 *pi32ReqOut) {
  static const int k_aiSteps[3] = {AF_CLI_VID_UDP_RCVBUF_8M, AF_CLI_VID_UDP_RCVBUF_4M,
                                   AF_CLI_VID_UDP_RCVBUF_2M};
  int iReq = 0, iAct = 0;
  if (NULL == pstUdp) { return 0; }
  for (size_t i = 0u; i < 3u; i++) {
    int iVal = k_aiSteps[i];
    iReq = iVal;
    if (DM_SUCCESS == dm_recv_buffer_size((dm_handle_st *)pstUdp, &iVal)) { break; }
  }
  (void)dm_recv_buffer_size((dm_handle_st *)pstUdp, &iAct);
  if (NULL != pi32ReqOut) { *pi32ReqOut = (int32)iReq; }
  return (int32)iAct;
}

int32 af_cli_vid_get_rcvbuf(void) { return g_stVid.i32UdpRcvBuf; }

bool_t af_cli_vid_first_idr_logged(dm_out uint64 *pu64Ms) {
  bool_t bLogged = atomic_load_explicit(&g_stVid.abFirstIdrLogged, memory_order_acquire);
  if ((NULL != pu64Ms) && bLogged) {
    *pu64Ms = atomic_load_explicit(&g_stVid.a64FirstIdrMs, memory_order_relaxed);
  }
  return bLogged;
}

static int af__vid_init_loop(void) {
  struct sockaddr_storage stBind;
  int iErr = dm_loop_init(&g_stVid.stLoop);
  if (DM_SUCCESS != iErr) { return iErr; }
  g_stVid.bLoopInit = DM_TRUE;
  iErr = dm_udp_init(&g_stVid.stLoop, &g_stVid.stUdp);
  if (DM_SUCCESS != iErr) { return iErr; }
  g_stVid.bUdpInit = DM_TRUE;
  memset(&stBind, 0, sizeof(stBind));
  if (g_stVid.bIsIpv6) {
    iErr = (0 == dm_ip6_addr("::", 0, (struct sockaddr_in6 *)&stBind))
               ? dm_udp_bind(&g_stVid.stUdp, (const struct sockaddr *)&stBind, 0u) : DM_FAILD;
  } else {
    iErr = (0 == dm_ip4_addr("0.0.0.0", 0, (struct sockaddr_in *)&stBind))
               ? dm_udp_bind(&g_stVid.stUdp, (const struct sockaddr *)&stBind, 0u) : DM_FAILD;
  }
  if (DM_SUCCESS == iErr) {
    int32 i32Req = 0;
    g_stVid.i32UdpRcvBuf = af_cli_vid_tune_rcvbuf(&g_stVid.stUdp, &i32Req);
    DM_LOG_INFO("[cli_vid_rx] udp rcvbuf req=%d got=%d", (int)i32Req, (int)g_stVid.i32UdpRcvBuf);
  }
  if ((DM_SUCCESS == iErr) &&
      (DM_SUCCESS == (iErr = dm_async_init(&g_stVid.stLoop, &g_stVid.stAsync, af__vid_on_async)))) {
    dm_mutex_lock(&g_stVid.stMtx);
    g_stVid.bAsyncInit = DM_TRUE; g_stVid.bAsyncArmed = DM_TRUE;
    dm_mutex_unlock(&g_stVid.stMtx);
  }
  if ((DM_SUCCESS == iErr) && (DM_SUCCESS == (iErr = dm_timer_init(&g_stVid.stLoop, &g_stVid.stKaTimer)))) {
    g_stVid.bKaInit = DM_TRUE;
  }
  if (DM_SUCCESS == iErr) { iErr = dm_udp_recv_start(&g_stVid.stUdp, af__vid_on_alloc, af__vid_on_udp_recv); }
  return iErr;
}

static void af__vid_thread_entry(dm_io void *pvArg) {
  af__vid_boot_st *pstBoot = (af__vid_boot_st *)pvArg;
  int iErr = DM_SUCCESS;
  (void)dm_thread_setname("af_cli_vid");
  iErr = af__vid_init_loop();
  if (DM_SUCCESS == iErr) {
    af__vid_send_ctl(AF_DP_VID_CTL_HELLO, 0u);
    af__vid_send_ctl(AF_DP_VID_CTL_HELLO, 0u);
    (void)dm_timer_start(&g_stVid.stKaTimer, af__vid_on_keepalive, AF_CLI_VID_KA_MS, AF_CLI_VID_KA_MS);
  } else {
    af__vid_close_handles();
    if (g_stVid.bLoopInit) { (void)dm_run(&g_stVid.stLoop, DM_RUN_DEFAULT); }
  }
  dm_mutex_lock(&pstBoot->stMtx);
  pstBoot->iErr = iErr; pstBoot->bDone = DM_TRUE;
  dm_cond_signal(&pstBoot->stCond);
  dm_mutex_unlock(&pstBoot->stMtx);
  if (DM_SUCCESS == iErr) {
    (void)dm_run(&g_stVid.stLoop, DM_RUN_DEFAULT);
    af__vid_close_handles();
    (void)dm_run(&g_stVid.stLoop, DM_RUN_DEFAULT);
  }
  if (g_stVid.bLoopInit) { (void)dm_loop_close(&g_stVid.stLoop); g_stVid.bLoopInit = DM_FALSE; }
}

void af_cli_vid_req_idr(void) {
  uint64 u64Now = dm_hrtime();
  uint64 u64Prev = atomic_load_explicit(&g_stVid.a64LastIdrNs, memory_order_relaxed);
  if ((0ULL != u64Prev) && (u64Now >= u64Prev) && ((u64Now - u64Prev) < AF_CLI_VID_IDR_MIN_NS)) { return; }
  if (atomic_compare_exchange_strong_explicit(&g_stVid.a64LastIdrNs, &u64Prev, u64Now,
                                              memory_order_relaxed, memory_order_relaxed)) {
    dm_diag_inc(&g_stAfCli.stDfx.stIdrReqCnt);
    af_cli_in_req_idr();
  }
}

int af_cli_vid_start(dm_in const af_cli_sess_st *pstSess) {
  af__vid_boot_st stBoot;
  int iErr = DM_ALLOC;
  if ((NULL == pstSess) || (0u == pstSess->u16VideoPort)) { return AF_ERR_CLI_BAD_ARG; }
  af_cli_vid_stop();
  memset(&g_stVid, 0, sizeof(g_stVid)); memset(&stBoot, 0, sizeof(stBoot));
  if (!af__vid_resolve_peer(pstSess->acPeerAddr, pstSess->u16VideoPort, &g_stVid.stPeer, &g_stVid.bIsIpv6)) {
    return AF_ERR_CLI_BAD_ARG;
  }
  g_stVid.pu8Slot0 = (uint8 *)dm_malloc_tag(AF_DP_VID_PAYLOAD_MAX, AF_TAG_CLIENT_VID);
  g_stVid.pu8Slot1 = (uint8 *)dm_malloc_tag(AF_DP_VID_PAYLOAD_MAX, AF_TAG_CLIENT_VID);
  if ((NULL == g_stVid.pu8Slot0) || (NULL == g_stVid.pu8Slot1)) { af_cli_vid_stop(); return DM_ALLOC; }
  af_dp_vid_rx_init(&g_stVid.stRx, g_stVid.pu8Slot0, g_stVid.pu8Slot1, AF_DP_VID_PAYLOAD_MAX);
  af_dp_replay_init(&g_stVid.stReplay);
  g_stVid.u64Gen = pstSess->u64Gen; g_stVid.u64TxPktSeq = 1ULL;
  g_stVid.u64StartNs = dm_hrtime();
  g_stVid.u16Width = pstSess->u16Width; g_stVid.u16Height = pstSess->u16Height;
  memcpy(g_stVid.au8SidBe, pstSess->au8SidBe, sizeof(g_stVid.au8SidBe));
  memcpy(g_stVid.au8KeyVidAuth, pstSess->au8KeyVidAuth, sizeof(g_stVid.au8KeyVidAuth));
  atomic_init(&g_stVid.abFirstIdrLogged, DM_FALSE); atomic_init(&g_stVid.a64FirstIdrMs, 0ULL);
  atomic_init(&g_stVid.a64LastIdrNs, 0ULL); atomic_init(&g_stVid.a64HotRxPkts, 0ULL);
  atomic_init(&g_stVid.a64HotAeadErr, 0ULL);
  if (DM_SUCCESS == dm_mutex_init(&g_stVid.stMtx)) { g_stVid.bMtxInit = DM_TRUE; }
  if (g_stVid.bMtxInit && (DM_SUCCESS == dm_mutex_init(&stBoot.stMtx))) { stBoot.bMtxInit = DM_TRUE; }
  if (stBoot.bMtxInit && (DM_SUCCESS == dm_cond_init(&stBoot.stCond))) { stBoot.bCondInit = DM_TRUE; }
  if (stBoot.bCondInit &&
      (DM_SUCCESS == (iErr = dm_thread_create(&g_stVid.stThread, af__vid_thread_entry, &stBoot)))) {
    g_stVid.bThreadStarted = DM_TRUE;
    dm_mutex_lock(&stBoot.stMtx);
    while (!stBoot.bDone) { dm_cond_wait(&stBoot.stCond, &stBoot.stMtx); }
    iErr = stBoot.iErr;
    dm_mutex_unlock(&stBoot.stMtx);
  }
  if (stBoot.bCondInit) { dm_cond_destroy(&stBoot.stCond); }
  if (stBoot.bMtxInit) { dm_mutex_destroy(&stBoot.stMtx); }
  if (DM_SUCCESS != iErr) { af_cli_vid_stop(); }
  return iErr;
}

void af_cli_vid_stop(void) {
  if (g_stVid.bMtxInit) {
    dm_mutex_lock(&g_stVid.stMtx);
    if (!g_stVid.bStop) {
      g_stVid.bStop = DM_TRUE;
      if (g_stVid.bAsyncArmed) { (void)dm_async_send(&g_stVid.stAsync); }
    }
    dm_mutex_unlock(&g_stVid.stMtx);
  }
  if (g_stVid.bThreadStarted) { (void)dm_thread_join(&g_stVid.stThread); g_stVid.bThreadStarted = DM_FALSE; }
  if (g_stVid.bMtxInit) { dm_mutex_destroy(&g_stVid.stMtx); g_stVid.bMtxInit = DM_FALSE; }
  if (NULL != g_stVid.pu8Slot0) { dm_free_tag(g_stVid.pu8Slot0); g_stVid.pu8Slot0 = NULL; }
  if (NULL != g_stVid.pu8Slot1) { dm_free_tag(g_stVid.pu8Slot1); g_stVid.pu8Slot1 = NULL; }
  af_dp_vid_rx_reset(&g_stVid.stRx);
  dm_mem_zeroize(g_stVid.au8SidBe, sizeof(g_stVid.au8SidBe));
  dm_mem_zeroize(g_stVid.au8KeyVidAuth, sizeof(g_stVid.au8KeyVidAuth));
  dm_mem_zeroize(g_stVid.au8RxScratch, sizeof(g_stVid.au8RxScratch));
}
