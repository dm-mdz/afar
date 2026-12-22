/**
 * @file    af_client_aud.c
 * @brief   独立 T_aud 线程：48kHz 双向 Opus + ChaCha20-Poly1305 AEAD、抖动缓冲与防回环门控。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "cli_aud"

#include "af_client_internal.h"
#include <opus.h>
#include <string.h>

#define AF_CLI_AUD_RATE        48000u
#define AF_CLI_AUD_FRAME_SMPS  960u
#define AF_CLI_AUD_DOWN_CH     2u
#define AF_CLI_AUD_UP_CH       1u
#define AF_CLI_AUD_JIT_SLOTS   16u
#define AF_CLI_AUD_JIT_MASK    (AF_CLI_AUD_JIT_SLOTS - 1u)
#define AF_CLI_AUD_JIT_TARGET  2u
#define AF_CLI_AUD_JIT_MAX     4u
#define AF_CLI_AUD_MIC_SLOTS   8u
#define AF_CLI_AUD_MIC_MASK    (AF_CLI_AUD_MIC_SLOTS - 1u)
#define AF_CLI_AUD_KA_MS       1000u
#define AF_CLI_AUD_CTL_WIRE    (AF_DP_UDP_OUTER_LEN + AF_DP_AUD_CTL_LEN + AF_DP_AEAD_TAG_LEN)
#define AF_CLI_AUD_PLAIN_MAX   (AF_DP_AUD_DATA_HDR_LEN + AF_DP_AUD_PAYLOAD_MAX)

typedef struct af__aud_boot { dm_mutex_t stMtx; dm_cond_t stCond; bool_t bMtxInit, bCondInit, bDone; int iErr; } af__aud_boot_st;
typedef struct af__aud_jit_slot { bool_t bUsed; af_dp_aud_data_hdr_t stHdr; size_t uOpusLen; uint8 au8Opus[AF_DP_AUD_PAYLOAD_MAX]; } af__aud_jit_slot_st;
typedef struct af__aud_mic_slot { int16 ai16Pcm[AF_CLI_AUD_FRAME_SMPS]; bool_t bDiscont; } af__aud_mic_slot_st;

typedef struct af__aud_ctx {
  dm_thread_t stThread; dm_mutex_t stMtx; dm_loop_st stLoop;
  dm_udp_st stUdp; dm_timer_st stKaTimer; dm_async_st stAsync;
  bool_t bThreadStarted, bMtxInit, bLoopInit, bUdpInit, bKaInit, bAsyncInit, bAsyncArmed;
  bool_t bStop, bStateDirty, bIsIpv6, bDownOn, bUpOn, bLoopbackGuard, bSeqInit;
  uint32 u32NextSeq, u32NewestSeq, u32UpSeq, u32CtlSeq, u32PlcRun, u32MicHead, u32MicTail, u32MicCnt;
  uint64 u64Gen, u64TxPktSeq;
  struct sockaddr_storage stPeer;
  uint8 au8SidBe[8], au8KeyM2I[32], au8KeyI2M[32], au8RxScratch[AF_DP_UDP_MTU_MAX + 64u];
  af_dp_replay_t stReplay;
  OpusDecoder *pstDec; OpusEncoder *pstEnc;
  af__aud_jit_slot_st astJit[AF_CLI_AUD_JIT_SLOTS];
  af__aud_mic_slot_st astMic[AF_CLI_AUD_MIC_SLOTS];
  _Atomic bool_t aRunning, aUpAllowed;
  _Atomic uint64 a64HotTxPkts, a64HotUnderrun;
} af__aud_ctx_st;

static af__aud_ctx_st g_stAud;

#ifdef AF_CLIENT_TEST_HOOKS
static af_cli_aud_tx_hook_fn g_pfAudTestTxHook = NULL;
static bool_t g_bAudTestBypassLoopback = DM_FALSE;

void af_cli_aud_test_set_tx_hook(dm_in af_cli_aud_tx_hook_fn pfHook,
                                 dm_in bool_t bBypassLoopbackGuard) {
  g_pfAudTestTxHook = pfHook;
  g_bAudTestBypassLoopback = bBypassLoopbackGuard;
}
#endif

static bool_t af__aud_is_local_ip(dm_in const char *pcAddr, dm_in const struct sockaddr_storage *pstPeer, dm_in bool_t bIpv6) {
  dm_interface_address_st *pstIf = NULL;
  int iCnt = 0, i = 0;
  bool_t bLocal = DM_FALSE;
  if (af_cli_is_loopback_host(pcAddr)) { return DM_TRUE; }
  if ((NULL == pstPeer) || (0 != dm_interface_addresses(&pstIf, &iCnt)) || (NULL == pstIf)) { return DM_FALSE; }
  for (i = 0; i < iCnt; i++) {
    if ((!bIpv6) && (AF_INET == pstIf[i].address.address4.sin_family)) {
      if (0 == memcmp(&pstIf[i].address.address4.sin_addr, &((const struct sockaddr_in *)pstPeer)->sin_addr, 4u)) { bLocal = DM_TRUE; break; }
    } else if (bIpv6 && (AF_INET6 == pstIf[i].address.address6.sin6_family)) {
      if (0 == memcmp(&pstIf[i].address.address6.sin6_addr, &((const struct sockaddr_in6 *)pstPeer)->sin6_addr, 16u)) { bLocal = DM_TRUE; break; }
    }
  }
  dm_free_interface_addresses(pstIf, iCnt);
  return bLocal;
}

static bool_t af__aud_resolve_peer(dm_in const char *pcAddr, dm_in uint16 u16Port,
                                   dm_out struct sockaddr_storage *pstOut, dm_out bool_t *pbIpv6) {
  af_cli_http_addr_st stP;
  if ((NULL == pcAddr) || (0u == u16Port) || (DM_SUCCESS != af_cli_http_parse_addr(pcAddr, &stP))) { return DM_FALSE; }
  memset(pstOut, 0, sizeof(*pstOut));
  if (0 == dm_ip4_addr(stP.acHost, (int)u16Port, (struct sockaddr_in *)pstOut)) { *pbIpv6 = DM_FALSE; return DM_TRUE; }
  if (0 == dm_ip6_addr(stP.acHost, (int)u16Port, (struct sockaddr_in6 *)pstOut)) { *pbIpv6 = DM_TRUE; return DM_TRUE; }
  return DM_FALSE;
}

static int af__aud_send_enc(dm_in const uint8 *pu8Plain, dm_in size_t uPL) {
  uint8 au8W[AF_DP_UDP_MTU_MAX], au8N[AF_DP_AEAD_NONCE_LEN];
  uint64 u64S = 0u;
  size_t uWL = AF_DP_UDP_OUTER_LEN + uPL + AF_DP_AEAD_TAG_LEN;
  if ((!g_stAud.bUdpInit) || (uWL > sizeof(au8W)) || (g_stAud.u64TxPktSeq >= AF_DP_SEQ_MAX_SAFE)) { return DM_INVALID; }
  u64S = g_stAud.u64TxPktSeq++;
  if (AF_DP_OK != af_dp_udp_outer_encode(au8W, g_stAud.au8SidBe, u64S)) { return DM_INVALID; }
  af_dp_aead_nonce(au8N, AF_DP_DIR_AUD_I2M, u64S);
  if (DM_OK != dm_crypto_chacha20_poly1305_encrypt(
                   &(dm_crypto_chachapoly_opt_st){g_stAud.au8KeyI2M, au8N, au8W, AF_DP_UDP_OUTER_LEN, pu8Plain, uPL},
                   au8W + AF_DP_UDP_OUTER_LEN, au8W + AF_DP_UDP_OUTER_LEN + uPL)) { return DM_FAILD; }
  {
    dm_buf_st stB = dm_buf_init((char *)au8W, (unsigned int)uWL);
    return (dm_udp_try_send(&g_stAud.stUdp, &stB, 1u, (const struct sockaddr *)&g_stAud.stPeer) >= 0) ? DM_SUCCESS : DM_EAGAIN;
  }
}

static void af__aud_send_ctl(dm_in uint8 u8Op, dm_in uint32 u32Seq) {
  uint8 au8P[AF_DP_AUD_CTL_LEN];
  uint8 u8F = (uint8)((g_stAud.bDownOn ? AF_AUD_STATE_DOWN_ON : 0u) |
                      ((g_stAud.bUpOn && (!g_stAud.bLoopbackGuard)) ? AF_AUD_STATE_UP_ON : 0u));
  af_dp_aud_ctl_t stC = {u8Op, u8F, AF_AUD_STATUS_OK, u32Seq, 0u};
  if (AF_DP_OK == af_dp_aud_ctl_encode(au8P, &stC)) { (void)af__aud_send_enc(au8P, sizeof(au8P)); dm_mem_zeroize(au8P, sizeof(au8P)); }
}

static void af__aud_clear_jitter(void) {
  dm_mem_zeroize(g_stAud.astJit, sizeof(g_stAud.astJit));
  g_stAud.bSeqInit = DM_FALSE; g_stAud.u32NextSeq = 0u; g_stAud.u32NewestSeq = 0u; g_stAud.u32PlcRun = 0u;
}

static uint32 af__aud_seq_next(dm_in uint32 u32S) { return (0u == (u32S + 1u)) ? 1u : (u32S + 1u); }

static void af__aud_emit_one(void) {
  int16 ai16Pcm[AF_CLI_AUD_FRAME_SMPS * AF_CLI_AUD_DOWN_CH];
  uint32 u32Seq = g_stAud.u32NextSeq;
  af__aud_jit_slot_st *pstS = &g_stAud.astJit[u32Seq & AF_CLI_AUD_JIT_MASK];
  int iDec = 0;
  if (pstS->bUsed && (pstS->stHdr.seq == u32Seq)) {
    pstS->bUsed = DM_FALSE; g_stAud.u32PlcRun = 0u;
    if ((0u != (pstS->stHdr.flags & AF_AUD_FLAG_SILENCE)) && (0u == pstS->uOpusLen)) {
      memset(ai16Pcm, 0, sizeof(ai16Pcm)); iDec = (int)AF_CLI_AUD_FRAME_SMPS;
    } else if (NULL != g_stAud.pstDec) {
      iDec = opus_decode(g_stAud.pstDec, pstS->au8Opus, (opus_int32)pstS->uOpusLen, ai16Pcm, (int)AF_CLI_AUD_FRAME_SMPS, 0);
    }
  } else {
    uint32 u32Pk = af__aud_seq_next(u32Seq);
    const af__aud_jit_slot_st *pstN = &g_stAud.astJit[u32Pk & AF_CLI_AUD_JIT_MASK];
    if ((NULL != g_stAud.pstDec) && pstN->bUsed && (pstN->stHdr.seq == u32Pk) && (pstN->uOpusLen > 0u)) {
      iDec = opus_decode(g_stAud.pstDec, pstN->au8Opus, (opus_int32)pstN->uOpusLen, ai16Pcm, (int)AF_CLI_AUD_FRAME_SMPS, 1);
    } else if ((NULL != g_stAud.pstDec) && (g_stAud.u32PlcRun < 3u)) {
      iDec = opus_decode(g_stAud.pstDec, NULL, 0, ai16Pcm, (int)AF_CLI_AUD_FRAME_SMPS, 0);
    }
    if (iDec <= 0) { memset(ai16Pcm, 0, sizeof(ai16Pcm)); iDec = (int)AF_CLI_AUD_FRAME_SMPS; }
    g_stAud.u32PlcRun++;
    (void)atomic_fetch_add_explicit(&g_stAud.a64HotUnderrun, 1ULL, memory_order_relaxed);
    dm_diag_inc(&g_stAfCli.stDfx.stAudRxUnderrun);
  }
  g_stAud.u32NextSeq = af__aud_seq_next(u32Seq);
  if ((iDec > 0) && g_stAud.bDownOn && (NULL != g_stAfCli.stOps.pfAudioPlay)) {
    af_cli_aud_pcm_st stO = {ai16Pcm, (uint32)iDec, AF_CLI_AUD_DOWN_CH, (g_stAud.u32PlcRun > 0u) ? DM_TRUE : DM_FALSE};
    (void)g_stAfCli.stOps.pfAudioPlay(&stO);
  }
}

static void af__aud_on_data(dm_in const uint8 *pu8P, dm_in size_t uPL) {
  af_dp_aud_data_hdr_t stH;
  const uint8 *pu8O = NULL;
  size_t uOL = 0u;
  af__aud_jit_slot_st *pstS = NULL;
  if (AF_DP_OK != af_dp_aud_data_decode(&stH, pu8P, uPL, &pu8O, &uOL)) { return; }
  if ((!g_stAud.bSeqInit) || (0u != (stH.flags & AF_AUD_FLAG_DISCONTINUITY)) || ((int32)(stH.seq - g_stAud.u32NextSeq) >= 32)) {
    af__aud_clear_jitter();
    g_stAud.u32NextSeq = stH.seq; g_stAud.u32NewestSeq = stH.seq; g_stAud.bSeqInit = DM_TRUE;
  } else if ((int32)(stH.seq - g_stAud.u32NextSeq) < 0) { return; }
  while ((int32)(stH.seq - g_stAud.u32NextSeq) >= (int32)AF_CLI_AUD_JIT_SLOTS) { af__aud_emit_one(); }
  pstS = &g_stAud.astJit[stH.seq & AF_CLI_AUD_JIT_MASK];
  pstS->bUsed = DM_TRUE; pstS->stHdr = stH; pstS->uOpusLen = uOL;
  if ((uOL > 0u) && (NULL != pu8O)) { memcpy(pstS->au8Opus, pu8O, uOL); }
  if ((int32)(stH.seq - g_stAud.u32NewestSeq) > 0) { g_stAud.u32NewestSeq = stH.seq; }
  while (g_stAud.bSeqInit) {
    int32 iSp = (int32)(g_stAud.u32NewestSeq - g_stAud.u32NextSeq) + 1;
    uint32 u32I = g_stAud.u32NextSeq & AF_CLI_AUD_JIT_MASK;
    bool_t bR = g_stAud.astJit[u32I].bUsed && (g_stAud.astJit[u32I].stHdr.seq == g_stAud.u32NextSeq);
    if ((iSp < (int32)AF_CLI_AUD_JIT_TARGET) || ((!bR) && (iSp < (int32)AF_CLI_AUD_JIT_MAX))) { break; }
    af__aud_emit_one();
  }
}

static void af__aud_on_alloc(dm_io dm_handle_st *pstH, dm_in size_t uS, dm_out dm_buf_st *pstB) {
  (void)pstH; (void)uS;
  *pstB = dm_buf_init((char *)g_stAud.au8RxScratch, (unsigned int)sizeof(g_stAud.au8RxScratch));
}

static void af__aud_on_ctl(dm_in const uint8 *pu8P, dm_in size_t uPL) {
  af_dp_aud_ctl_t stCtl;
  if (AF_DP_OK != af_dp_aud_ctl_decode(&stCtl, pu8P, uPL)) { return; }
  if ((AF_AUD_CTL_ACK == stCtl.op) || (AF_AUD_CTL_BYE == stCtl.op)) {
    af_cli_direct_on_aud_ctl(g_stAud.u64Gen, stCtl.op, stCtl.state_flags, stCtl.status_code);
  }
}

int af_cli_aud_rx_wire_feed(dm_in const uint8 *pu8D, dm_in size_t uL) {
  uint8 au8Sid[8], au8N[AF_DP_AEAD_NONCE_LEN], au8P[AF_CLI_AUD_PLAIN_MAX];
  uint64 u64S = 0u;
  size_t uPL = 0u;
  int iNew = 0;
  uint8 u8Type = 0u;
  if ((NULL == pu8D) || (uL < AF_CLI_AUD_CTL_WIRE) || (uL > AF_DP_UDP_MTU_MAX) ||
      (AF_DP_OK != af_dp_udp_outer_decode(au8Sid, &u64S, pu8D)) ||
      (!dm_crypto_const_eq(au8Sid, g_stAud.au8SidBe, sizeof(au8Sid))) || (0u == u64S) || (u64S >= AF_DP_SEQ_MAX_SAFE)) { return AF_ERR_CLI_BAD_ARG; }
  uPL = uL - AF_DP_UDP_OUTER_LEN - AF_DP_AEAD_TAG_LEN;
  if (uPL > sizeof(au8P)) { return AF_ERR_CLI_BAD_ARG; }
  af_dp_aead_nonce(au8N, AF_DP_DIR_AUD_M2I, u64S);
  if (DM_OK != dm_crypto_chacha20_poly1305_decrypt(
                   &(dm_crypto_chachapoly_opt_st){g_stAud.au8KeyM2I, au8N, pu8D, AF_DP_UDP_OUTER_LEN, pu8D + AF_DP_UDP_OUTER_LEN, uPL},
                   pu8D + AF_DP_UDP_OUTER_LEN + uPL, au8P)) { dm_diag_inc(&g_stAfCli.stDfx.stAeadErrCnt); return AF_ERR_CLI_AEAD_FAIL; }
  if (AF_DP_OK != af_dp_replay_check(&g_stAud.stReplay, u64S, &iNew)) { return AF_ERR_CLI_BAD_ARG; }
  u8Type = af_dp_aud_peek_type(au8P, uPL);
  if (AF_AUD_PKT_DATA == u8Type) { af__aud_on_data(au8P, uPL); }
  else if (AF_AUD_PKT_CTL == u8Type) { af__aud_on_ctl(au8P, uPL); }
  return DM_SUCCESS;
}

static void af__aud_on_udp_recv(dm_io dm_udp_st *pstUdp, dm_in ssize_t nRead, dm_in const dm_buf_st *pstBuf,
                                dm_in const struct sockaddr *pstAddr, dm_in unsigned uFlags) {
  (void)pstUdp;
  if ((nRead <= 0) || (NULL == pstAddr) || (NULL == pstBuf) || (NULL == pstBuf->base) || (0u != (uFlags & DM_UDP_PARTIAL))) { return; }
  (void)af_cli_aud_rx_wire_feed((const uint8 *)pstBuf->base, (size_t)nRead);
}

static void af__aud_drain_mic(void) {
  af__aud_mic_slot_st stS;
  uint8 au8O[AF_DP_AUD_PAYLOAD_MAX], au8P[AF_CLI_AUD_PLAIN_MAX];
  for (;;) {
    size_t uPL = sizeof(au8P);
    int iEnc = 0;
    af_dp_aud_data_hdr_t stH;
    dm_mutex_lock(&g_stAud.stMtx);
    if (g_stAud.bStop || (0u == g_stAud.u32MicCnt) || (!g_stAud.bUpOn) || g_stAud.bLoopbackGuard) {
      dm_mutex_unlock(&g_stAud.stMtx); return;
    }
    stS = g_stAud.astMic[g_stAud.u32MicHead];
    g_stAud.u32MicHead = (g_stAud.u32MicHead + 1u) & AF_CLI_AUD_MIC_MASK; g_stAud.u32MicCnt--;
    dm_mutex_unlock(&g_stAud.stMtx);
    if (NULL == g_stAud.pstEnc) { continue; }
    iEnc = opus_encode(g_stAud.pstEnc, stS.ai16Pcm, (int)AF_CLI_AUD_FRAME_SMPS, au8O, (opus_int32)sizeof(au8O));
    if (iEnc <= 0) { continue; }
#ifdef AF_CLIENT_TEST_HOOKS
    if (NULL != g_pfAudTestTxHook) { g_pfAudTestTxHook(au8O, (size_t)iEnc); }
#endif
    g_stAud.u32UpSeq = af__aud_seq_next(g_stAud.u32UpSeq);
    stH.flags = (uint8)(AF_AUD_FLAG_MONO | (stS.bDiscont ? AF_AUD_FLAG_DISCONTINUITY : 0u));
    stH.channels = AF_CLI_AUD_UP_CH; stH.sample_count = AF_CLI_AUD_FRAME_SMPS;
    stH.seq = g_stAud.u32UpSeq; stH.capture_us = dm_hrtime() / 1000ULL;
    if ((AF_DP_OK == af_dp_aud_data_encode(&stH, au8O, (size_t)iEnc, au8P, &uPL)) && (DM_SUCCESS == af__aud_send_enc(au8P, uPL))) {
      (void)atomic_fetch_add_explicit(&g_stAud.a64HotTxPkts, 1ULL, memory_order_relaxed);
      dm_diag_inc(&g_stAfCli.stDfx.stAudTxPkts);
    }
  }
}

static void af__aud_close_handles(void) {
  bool_t bCloseAsync = DM_FALSE;
  af__aud_send_ctl(AF_AUD_CTL_BYE, 0u); af__aud_send_ctl(AF_AUD_CTL_BYE, 0u);
  if (g_stAud.bUdpInit) { (void)dm_udp_recv_stop(&g_stAud.stUdp); dm_close((dm_handle_st *)&g_stAud.stUdp, NULL); g_stAud.bUdpInit = DM_FALSE; }
  if (g_stAud.bKaInit) { (void)dm_timer_stop(&g_stAud.stKaTimer); dm_close((dm_handle_st *)&g_stAud.stKaTimer, NULL); g_stAud.bKaInit = DM_FALSE; }
  if (g_stAud.bMtxInit) {
    dm_mutex_lock(&g_stAud.stMtx);
    bCloseAsync = g_stAud.bAsyncInit; g_stAud.bAsyncArmed = DM_FALSE; g_stAud.bAsyncInit = DM_FALSE;
    dm_mutex_unlock(&g_stAud.stMtx);
  }
  if (bCloseAsync) { dm_close((dm_handle_st *)&g_stAud.stAsync, NULL); }
}

static void af__aud_on_ka(dm_io dm_timer_st *pstT) { (void)pstT; af__aud_send_ctl(AF_AUD_CTL_KEEPALIVE, 0u); }

static void af__aud_on_async(dm_io dm_async_st *pstA) {
  bool_t bStop = DM_FALSE, bDirty = DM_FALSE;
  (void)pstA;
  dm_mutex_lock(&g_stAud.stMtx);
  bStop = g_stAud.bStop; bDirty = g_stAud.bStateDirty; g_stAud.bStateDirty = DM_FALSE;
  dm_mutex_unlock(&g_stAud.stMtx);
  if (bStop) { af__aud_close_handles(); return; }
  if (bDirty) { g_stAud.u32CtlSeq++; af__aud_send_ctl(AF_AUD_CTL_SET_STATE, g_stAud.u32CtlSeq); }
  af__aud_drain_mic();
}

static int af__aud_init_loop(void) {
  struct sockaddr_storage stBind;
  int iErr = dm_loop_init(&g_stAud.stLoop);
  if (DM_SUCCESS != iErr) { return iErr; }
  g_stAud.bLoopInit = DM_TRUE;
  if (DM_SUCCESS != (iErr = dm_udp_init(&g_stAud.stLoop, &g_stAud.stUdp))) { return iErr; }
  g_stAud.bUdpInit = DM_TRUE;
  memset(&stBind, 0, sizeof(stBind));
  if (g_stAud.bIsIpv6) {
    iErr = (0 == dm_ip6_addr("::", 0, (struct sockaddr_in6 *)&stBind)) ? dm_udp_bind(&g_stAud.stUdp, (const struct sockaddr *)&stBind, 0u) : DM_FAILD;
  } else {
    iErr = (0 == dm_ip4_addr("0.0.0.0", 0, (struct sockaddr_in *)&stBind)) ? dm_udp_bind(&g_stAud.stUdp, (const struct sockaddr *)&stBind, 0u) : DM_FAILD;
  }
  if ((DM_SUCCESS == iErr) && (DM_SUCCESS == (iErr = dm_async_init(&g_stAud.stLoop, &g_stAud.stAsync, af__aud_on_async)))) {
    dm_mutex_lock(&g_stAud.stMtx); g_stAud.bAsyncInit = DM_TRUE; g_stAud.bAsyncArmed = DM_TRUE; dm_mutex_unlock(&g_stAud.stMtx);
  }
  if ((DM_SUCCESS == iErr) && (DM_SUCCESS == (iErr = dm_timer_init(&g_stAud.stLoop, &g_stAud.stKaTimer)))) { g_stAud.bKaInit = DM_TRUE; }
  if (DM_SUCCESS == iErr) { iErr = dm_udp_recv_start(&g_stAud.stUdp, af__aud_on_alloc, af__aud_on_udp_recv); }
  return iErr;
}

static void af__aud_thread_entry(dm_io void *pvArg) {
  af__aud_boot_st *pstB = (af__aud_boot_st *)pvArg;
  int iErr = DM_SUCCESS;
  (void)dm_thread_setname("af_cli_aud");
  iErr = af__aud_init_loop();
  if (DM_SUCCESS == iErr) {
    g_stAud.u32CtlSeq++; af__aud_send_ctl(AF_AUD_CTL_HELLO, g_stAud.u32CtlSeq);
    (void)dm_timer_start(&g_stAud.stKaTimer, af__aud_on_ka, AF_CLI_AUD_KA_MS, AF_CLI_AUD_KA_MS);
  } else {
    af__aud_close_handles();
    if (g_stAud.bLoopInit) { (void)dm_run(&g_stAud.stLoop, DM_RUN_DEFAULT); }
  }
  dm_mutex_lock(&pstB->stMtx); pstB->iErr = iErr; pstB->bDone = DM_TRUE; dm_cond_signal(&pstB->stCond); dm_mutex_unlock(&pstB->stMtx);
  if (DM_SUCCESS == iErr) {
    (void)dm_run(&g_stAud.stLoop, DM_RUN_DEFAULT); af__aud_close_handles(); (void)dm_run(&g_stAud.stLoop, DM_RUN_DEFAULT);
  }
  if (g_stAud.bLoopInit) { (void)dm_loop_close(&g_stAud.stLoop); g_stAud.bLoopInit = DM_FALSE; }
}

static int af__aud_init_codecs(void) {
  int iDecSz = opus_decoder_get_size((int)AF_CLI_AUD_DOWN_CH), iEncSz = opus_encoder_get_size((int)AF_CLI_AUD_UP_CH);
  if ((iDecSz <= 0) || (iEncSz <= 0)) { return DM_FAILD; }
  g_stAud.pstDec = (OpusDecoder *)dm_malloc_tag((size_t)iDecSz, AF_TAG_CLIENT_AUD);
  g_stAud.pstEnc = (OpusEncoder *)dm_malloc_tag((size_t)iEncSz, AF_TAG_CLIENT_AUD);
  if ((NULL == g_stAud.pstDec) || (NULL == g_stAud.pstEnc)) { return DM_ALLOC; }
  if ((OPUS_OK != opus_decoder_init(g_stAud.pstDec, (opus_int32)AF_CLI_AUD_RATE, (int)AF_CLI_AUD_DOWN_CH)) ||
      (OPUS_OK != opus_encoder_init(g_stAud.pstEnc, (opus_int32)AF_CLI_AUD_RATE, (int)AF_CLI_AUD_UP_CH, OPUS_APPLICATION_AUDIO))) { return DM_FAILD; }
  (void)opus_encoder_ctl(g_stAud.pstEnc, OPUS_SET_BITRATE(64000));
  (void)opus_encoder_ctl(g_stAud.pstEnc, OPUS_SET_SIGNAL(OPUS_AUTO));
  (void)opus_encoder_ctl(g_stAud.pstEnc, OPUS_SET_MAX_BANDWIDTH(OPUS_BANDWIDTH_FULLBAND));
  (void)opus_encoder_ctl(g_stAud.pstEnc, OPUS_SET_COMPLEXITY(8));
  (void)opus_encoder_ctl(g_stAud.pstEnc, OPUS_SET_DTX(0));
  (void)opus_encoder_ctl(g_stAud.pstEnc, OPUS_SET_INBAND_FEC(0));
  (void)opus_encoder_ctl(g_stAud.pstEnc, OPUS_SET_PACKET_LOSS_PERC(0));
  return DM_SUCCESS;
}

int af_cli_aud_start(dm_in const af_cli_sess_st *pstSess) {
  af__aud_boot_st stB;
  int iErr = DM_ALLOC;
  if ((NULL == pstSess) || (0u == pstSess->u16AudioPort)) { return AF_ERR_CLI_BAD_ARG; }
  af_cli_aud_stop();
  memset(&g_stAud, 0, sizeof(g_stAud)); memset(&stB, 0, sizeof(stB));
  if (!af__aud_resolve_peer(pstSess->acPeerAddr, pstSess->u16AudioPort, &g_stAud.stPeer, &g_stAud.bIsIpv6)) { return AF_ERR_CLI_BAD_ARG; }
  g_stAud.bLoopbackGuard = (pstSess->bLoopbackGuard || af__aud_is_local_ip(pstSess->acPeerAddr, &g_stAud.stPeer, g_stAud.bIsIpv6)) ? DM_TRUE : DM_FALSE;
#ifdef AF_CLIENT_TEST_HOOKS
  if (g_bAudTestBypassLoopback) { g_stAud.bLoopbackGuard = DM_FALSE; }
#endif
  g_stAud.bDownOn = pstSess->bAudioDown; g_stAud.bUpOn = g_stAud.bLoopbackGuard ? DM_FALSE : pstSess->bMicOn;
  g_stAud.u64Gen = pstSess->u64Gen; g_stAud.u64TxPktSeq = 1ULL;
  memcpy(g_stAud.au8SidBe, pstSess->au8SidBe, sizeof(g_stAud.au8SidBe));
  memcpy(g_stAud.au8KeyM2I, pstSess->au8KeyAudM2I, sizeof(g_stAud.au8KeyM2I));
  memcpy(g_stAud.au8KeyI2M, pstSess->au8KeyAudI2M, sizeof(g_stAud.au8KeyI2M));
  af_dp_replay_init(&g_stAud.stReplay);
  atomic_init(&g_stAud.aRunning, DM_FALSE); atomic_init(&g_stAud.aUpAllowed, g_stAud.bUpOn);
  atomic_init(&g_stAud.a64HotTxPkts, 0ULL); atomic_init(&g_stAud.a64HotUnderrun, 0ULL);
  if (DM_SUCCESS != (iErr = af__aud_init_codecs())) { af_cli_aud_stop(); return iErr; }
  if (DM_SUCCESS == dm_mutex_init(&g_stAud.stMtx)) { g_stAud.bMtxInit = DM_TRUE; }
  if (g_stAud.bMtxInit && (DM_SUCCESS == dm_mutex_init(&stB.stMtx))) { stB.bMtxInit = DM_TRUE; }
  if (stB.bMtxInit && (DM_SUCCESS == dm_cond_init(&stB.stCond))) { stB.bCondInit = DM_TRUE; }
  if (stB.bCondInit && (DM_SUCCESS == (iErr = dm_thread_create(&g_stAud.stThread, af__aud_thread_entry, &stB)))) {
    g_stAud.bThreadStarted = DM_TRUE;
    dm_mutex_lock(&stB.stMtx); while (!stB.bDone) { dm_cond_wait(&stB.stCond, &stB.stMtx); } iErr = stB.iErr; dm_mutex_unlock(&stB.stMtx);
  }
  if (stB.bCondInit) { dm_cond_destroy(&stB.stCond); }
  if (stB.bMtxInit) { dm_mutex_destroy(&stB.stMtx); }
  if (DM_SUCCESS != iErr) { af_cli_aud_stop(); return iErr; }
  atomic_store_explicit(&g_stAud.aRunning, DM_TRUE, memory_order_release);
  if (NULL != g_stAfCli.stOps.pfAudioMicCtrl) { (void)g_stAfCli.stOps.pfAudioMicCtrl(g_stAud.bUpOn, g_stAud.bLoopbackGuard); }
  return DM_SUCCESS;
}

void af_cli_aud_stop(void) {
  atomic_store_explicit(&g_stAud.aRunning, DM_FALSE, memory_order_release);
  atomic_store_explicit(&g_stAud.aUpAllowed, DM_FALSE, memory_order_release);
  if (g_stAud.bMtxInit) {
    dm_mutex_lock(&g_stAud.stMtx);
    if (!g_stAud.bStop) { g_stAud.bStop = DM_TRUE; if (g_stAud.bAsyncArmed) { (void)dm_async_send(&g_stAud.stAsync); } }
    dm_mutex_unlock(&g_stAud.stMtx);
  }
  if (g_stAud.bThreadStarted) { (void)dm_thread_join(&g_stAud.stThread); g_stAud.bThreadStarted = DM_FALSE; }
  if (NULL != g_stAfCli.stOps.pfAudioMicCtrl) { (void)g_stAfCli.stOps.pfAudioMicCtrl(DM_FALSE, g_stAud.bLoopbackGuard); }
  if (g_stAud.bMtxInit) { dm_mutex_destroy(&g_stAud.stMtx); g_stAud.bMtxInit = DM_FALSE; }
  if (NULL != g_stAud.pstDec) { dm_free_tag(g_stAud.pstDec); g_stAud.pstDec = NULL; }
  if (NULL != g_stAud.pstEnc) { dm_free_tag(g_stAud.pstEnc); g_stAud.pstEnc = NULL; }
  af__aud_clear_jitter();
  dm_mem_zeroize(g_stAud.astMic, sizeof(g_stAud.astMic)); dm_mem_zeroize(g_stAud.au8SidBe, sizeof(g_stAud.au8SidBe));
  dm_mem_zeroize(g_stAud.au8KeyM2I, sizeof(g_stAud.au8KeyM2I)); dm_mem_zeroize(g_stAud.au8KeyI2M, sizeof(g_stAud.au8KeyI2M));
  dm_mem_zeroize(g_stAud.au8RxScratch, sizeof(g_stAud.au8RxScratch));
}

int af_cli_aud_set_state(dm_in bool_t bDownOn, dm_in bool_t bUpOn) {
  bool_t bEffUp = g_stAud.bLoopbackGuard ? DM_FALSE : bUpOn;
  if (!atomic_load_explicit(&g_stAud.aRunning, memory_order_acquire)) { return AF_ERR_CLI_STATE; }
  dm_mutex_lock(&g_stAud.stMtx);
  g_stAud.bDownOn = bDownOn; g_stAud.bUpOn = bEffUp; g_stAud.bStateDirty = DM_TRUE;
  atomic_store_explicit(&g_stAud.aUpAllowed, bEffUp, memory_order_release);
  if (g_stAud.bAsyncArmed) { (void)dm_async_send(&g_stAud.stAsync); }
  dm_mutex_unlock(&g_stAud.stMtx);
  if (NULL != g_stAfCli.stOps.pfAudioMicCtrl) { (void)g_stAfCli.stOps.pfAudioMicCtrl(bEffUp, g_stAud.bLoopbackGuard); }
  return DM_SUCCESS;
}

int af_cli_aud_push_mic(dm_in const af_cli_aud_pcm_st *pstPcm) {
  af__aud_mic_slot_st *pstSlot = NULL;
  if ((NULL == pstPcm) || (NULL == pstPcm->pi16Samples) ||
      (AF_CLI_AUD_FRAME_SMPS != pstPcm->u32Frames) || (AF_CLI_AUD_UP_CH != pstPcm->u8Channels)) { return AF_ERR_CLI_BAD_ARG; }
  if ((!atomic_load_explicit(&g_stAud.aRunning, memory_order_acquire)) ||
      (!atomic_load_explicit(&g_stAud.aUpAllowed, memory_order_acquire))) { return DM_SUCCESS; }
  dm_mutex_lock(&g_stAud.stMtx);
  if (g_stAud.bStop || (!g_stAud.bUpOn) || g_stAud.bLoopbackGuard || (!g_stAud.bAsyncArmed)) {
    dm_mutex_unlock(&g_stAud.stMtx); return DM_SUCCESS;
  }
  if (g_stAud.u32MicCnt >= AF_CLI_AUD_MIC_SLOTS) {
    g_stAud.u32MicHead = (g_stAud.u32MicHead + 1u) & AF_CLI_AUD_MIC_MASK; g_stAud.u32MicCnt--;
  }
  pstSlot = &g_stAud.astMic[g_stAud.u32MicTail];
  memcpy(pstSlot->ai16Pcm, pstPcm->pi16Samples, sizeof(pstSlot->ai16Pcm));
  pstSlot->bDiscont = pstPcm->bDiscontinuity;
  g_stAud.u32MicTail = (g_stAud.u32MicTail + 1u) & AF_CLI_AUD_MIC_MASK; g_stAud.u32MicCnt++;
  (void)dm_async_send(&g_stAud.stAsync);
  dm_mutex_unlock(&g_stAud.stMtx);
  return DM_SUCCESS;
}

int af_client_push_mic_pcm(dm_in const af_cli_aud_pcm_st *pstPcm) { return af_cli_aud_push_mic(pstPcm); }

void af_client_on_audio_dev_changed(dm_in bool_t bOutputLost, dm_in bool_t bMicLost) {
  if ((!bOutputLost) && (!bMicLost)) { return; }
  if (!atomic_load_explicit(&g_stAud.aRunning, memory_order_acquire)) { return; }
  af_cli_direct_on_aud_dev_lost(bOutputLost, bMicLost);
}
