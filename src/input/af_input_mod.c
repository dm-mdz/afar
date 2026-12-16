/**
 ******************************************************************************
 * @file    af_input_mod.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   服务层 af_input（ModID 25）：T_input 高优 UDP AEAD 线程、看门狗与安全输入监控。
 ******************************************************************************
 */

#ifdef __cplusplus
extern "C"
{
#endif

#define DM_LOG_MOD "af_input"
#include "input/af_input_int.h"

#include <string.h>

typedef struct af__in_boot
{
  dm_mutex_t stMtx;
  dm_cond_t stCond;
  bool_t bMtxInited;
  bool_t bCondInited;
  bool_t bDone;
  int iErr;
  uint16 u16Port;
} af__in_boot_st;

typedef struct af__in_mod
{
  af_input_ops_st stUserOps;
  bool_t bHasUserOps;
  af_input_sess_st *pstSess;
  uint32 u32SecTimer;
  uint64 u64SessGen;
  _Atomic uint32 u32WdEvCnt;
  bool_t bInited;
} af__in_mod_st;

static af__in_mod_st g_stAfInMod;

/* ============================ Ops 解析与工具 ============================ */

static void af__in_resolve_ops(dm_in const af_input_ops_st *pstU, dm_out af_input_ops_st *pstO)
{
  memset(pstO, 0, sizeof(*pstO));
  pstO->pfGetBounds = (NULL != pstU->pfGetBounds) ? pstU->pfGetBounds : af_plat_disp_bounds;
  pstO->pfInjectMouse = (NULL != pstU->pfInjectMouse) ? pstU->pfInjectMouse : af_plat_inject_mouse;
  pstO->pfInjectScroll =
      (NULL != pstU->pfInjectScroll) ? pstU->pfInjectScroll : af_plat_inject_scroll;
  pstO->pfInjectKey = (NULL != pstU->pfInjectKey) ? pstU->pfInjectKey : af_plat_inject_key;
  pstO->pfInjectPencil =
      (NULL != pstU->pfInjectPencil) ? pstU->pfInjectPencil : af_plat_inject_pencil;
  pstO->pfInjectTouch =
      (NULL != pstU->pfInjectTouch) ? pstU->pfInjectTouch : af_plat_inject_touch;
  pstO->pfInjectUnicode =
      (NULL != pstU->pfInjectUnicode) ? pstU->pfInjectUnicode : af_plat_inject_unicode;
  pstO->pfInjectFlags = (NULL != pstU->pfInjectFlags) ? pstU->pfInjectFlags : af_plat_inject_flags;
  pstO->pfIsSecureInput =
      (NULL != pstU->pfIsSecureInput) ? pstU->pfIsSecureInput : af_plat_is_secure_input;
  pstO->pfGetCursorPos = g_stAfInMod.bHasUserOps ? pstU->pfGetCursorPos : af_plat_cursor_pos;
  pstO->u32WatchdogMs = (0u != pstU->u32WatchdogMs) ? pstU->u32WatchdogMs : AF_INPUT_WD_DEFAULT_MS;
  pstO->u32SecPollMs = (0u != pstU->u32SecPollMs) ? pstU->u32SecPollMs : AF_INPUT_SEC_DEFAULT_MS;
}

static bool_t af__in_flush_disp_upd(dm_io af_input_sess_st *pstS)
{
  af_inj_item_st stIt;

  if (!atomic_exchange_explicit(&pstS->bDispUpdPending, DM_FALSE, memory_order_acq_rel))
  {
    return DM_FALSE;
  }
  memset(&stIt, 0, sizeof(stIt));
  stIt.eKind = AF_INJ_BOUNDS_UPD;
  stIt.u.u32DispId = atomic_load_explicit(&pstS->u32PendingDispId, memory_order_acquire);
  (void)af__inj_push(&pstS->stInj, &stIt);
  return DM_TRUE;
}

/* ============================ T_input 看门狗与 UDP 接收 ============================ */

static void af__in_on_wd_timeout(dm_io dm_timer_st *pstTimer)
{
  af_input_sess_st *pstS = (af_input_sess_st *)dm_handle_get_data((const dm_handle_st *)pstTimer);
  af_inj_item_st stRel;

  if (NULL == pstS)
  {
    return;
  }
  memset(&stRel, 0, sizeof(stRel));
  stRel.eKind = AF_INJ_RELEASE_ALL;
  dm_diag_inc(&pstS->u64WdTrig);
  (void)af__inj_push(&pstS->stInj, &stRel);
  af__inj_wake(&pstS->stInj);
  (void)af_rt_post_async(AF_LINK_INPUT_WD_EV, NULL, 0u);
}

static bool_t af__in_enqueue_pkt(dm_io af_input_sess_st *pstS, dm_in const af_dp_in_pkt_t *pstPkt,
                                 dm_in int iIsNewest, dm_out bool_t *pbHasNewEv)
{
  af_dp_delta_t stDelta;
  af_inj_item_st stIt;
  af_inj_item_st astItems[AF_DP_IN_MAX_EVS];
  bool_t bPushed = DM_FALSE;
  uint8 u8ItemCnt = 0u;
  uint8 u8LeadAbs = 0u;
  uint8 i = 0u;
  uint64 epoch = atomic_load(&pstS->stInj.u64AcceptEpoch);

  *pbHasNewEv = DM_FALSE;
  af_dp_cum_step(&pstS->stCum, &pstPkt->hdr, iIsNewest, &stDelta);
  for (i = 0u; (i < pstPkt->hdr.ev_cnt) && (i < AF_DP_IN_MAX_EVS); i++)
  {
    if (!af_dp_rx_dedup_accept(&pstS->stDedup, pstPkt->evs[i].ev_seq))
    {
      continue;
    }
    *pbHasNewEv = DM_TRUE;
    if (af__inj_ev_to_item(&pstPkt->evs[i], &astItems[u8ItemCnt]))
    {
      u8ItemCnt++;
    }
  }
  while ((u8LeadAbs < u8ItemCnt) && (AF_INJ_MOUSE_ABS == astItems[u8LeadAbs].eKind))
  {
    u8LeadAbs++;
  }
  if ((0 != stDelta.dx) || (0 != stDelta.dy))
  {
    stIt = (af_inj_item_st){.eKind = AF_INJ_REL_MOVE, .u.stRel = {stDelta.dx, stDelta.dy}};
    bPushed = af__inj_push_epoch(&pstS->stInj, &stIt, epoch) ? DM_TRUE : bPushed;
  }
  for (i = 0u; i < u8LeadAbs; i++)
  {
    bPushed = af__inj_push_epoch(&pstS->stInj, &astItems[i], epoch) ? DM_TRUE : bPushed;
  }
  if ((0 != stDelta.wx) || (0 != stDelta.wy))
  {
    stIt = (af_inj_item_st){.eKind = AF_INJ_SCROLL, .u.stScroll = {stDelta.wx, stDelta.wy}};
    bPushed = af__inj_push_epoch(&pstS->stInj, &stIt, epoch) ? DM_TRUE : bPushed;
  }
  for (i = u8LeadAbs; i < u8ItemCnt; i++)
  {
    bPushed = af__inj_push_epoch(&pstS->stInj, &astItems[i], epoch) ? DM_TRUE : bPushed;
  }
  if (0u != (pstPkt->hdr.flags & AF_IN_FLAG_RELEASE_ALL))
  {
    stIt = (af_inj_item_st){.eKind = AF_INJ_RELEASE_ALL};
    bPushed = af__inj_push(&pstS->stInj, &stIt) ? DM_TRUE : bPushed;
  }
  return bPushed;
}

static void af__in_maybe_req_idr(dm_io af_input_sess_st *pstS, dm_in uint8 u8Flags)
{
  uint64 u64Now = 0u;

  if (0u == (u8Flags & AF_IN_FLAG_REQ_IDR))
  {
    return;
  }
  u64Now = dm_hrtime();
  if ((0u == pstS->u64LastIdrNs) || ((u64Now - pstS->u64LastIdrNs) >= AF_INPUT_IDR_THROTTLE_NS))
  {
    pstS->u64LastIdrNs = u64Now;
    dm_diag_inc(&pstS->u64IdrReq);
    (void)af_rt_post_async(AF_LINK_STREAM_REQ_IDR, NULL, 0u);
  }
}

static void af__in_maybe_reply(dm_io af_input_sess_st *pstS, dm_in const af_dp_in_pkt_t *pstPkt,
                               dm_in bool_t bHasNewEv)
{
  bool_t bPing = (0u != (pstPkt->hdr.flags & AF_IN_FLAG_PING_PONG)) ? DM_TRUE : DM_FALSE;
  bool_t bSecDirty = pstS->bHasPeer && atomic_exchange_explicit(&pstS->bSecSendPending, DM_FALSE,
                                                                memory_order_acq_rel);
  af_dp_in_pkt_t stReply;

  if ((!bPing) && (!bHasNewEv) && (0u == pstPkt->hdr.ev_cnt) && (!bSecDirty))
  {
    return;
  }
  memset(&stReply, 0, sizeof(stReply));
  stReply.hdr.ver = AF_DP_IN_VER;
  stReply.hdr.flags = bPing ? AF_IN_FLAG_PING_PONG : 0u;
  stReply.hdr.ack_ev_seq = pstS->stDedup.last_ev_seq;
  stReply.hdr.client_us = pstPkt->hdr.client_us;
  if (bSecDirty)
  {
    af__in_attach_sec_ev(pstS, &stReply,
                         atomic_load_explicit(&pstS->bSecState, memory_order_acquire));
  }
  af__in_send_m2i_pkt(pstS, &stReply);
}

static void af__in_on_udp_alloc(dm_io dm_handle_st *pstH, dm_in size_t uSug,
                                dm_out dm_buf_st *pstBuf)
{
  af_input_sess_st *pstS = (af_input_sess_st *)dm_handle_get_data(pstH);

  (void)uSug;
  if (NULL != pstS)
  {
    *pstBuf = dm_buf_init((char *)pstS->au8RxScratch, (unsigned int)sizeof(pstS->au8RxScratch));
  }
  else
  {
    *pstBuf = dm_buf_init(NULL, 0u);
  }
}

static void af__in_on_udp_recv(dm_io dm_udp_st *pstUdp, dm_in ssize_t nRead,
                               dm_in const dm_buf_st *pstBuf, dm_in const struct sockaddr *pstAddr,
                               dm_in unsigned uFlags)
{
  af_input_sess_st *pstS = (af_input_sess_st *)dm_handle_get_data((const dm_handle_st *)pstUdp);
  const uint8 *pu8Data = NULL;
  uint8 au8Sid[8];
  uint8 au8Nonce[AF_DP_AEAD_NONCE_LEN];
  uint8 au8Plain[AF_DP_IN_PLAIN_MAX];
  af_dp_in_pkt_t stPkt;
  uint64 u64PktSeq = 0u;
  size_t uLen = 0u;
  size_t uPlainLen = 0u;
  int iIsNewest = 0;
  bool_t bPushed = DM_FALSE;
  bool_t bHasNewEv = DM_FALSE;

  if ((nRead <= 0) || (NULL == pstAddr) || (NULL == pstBuf) || (NULL == pstBuf->base) ||
      (0u != (uFlags & DM_UDP_PARTIAL)) || (NULL == pstS) || (!pstS->bAeadReady))
  {
    return;
  }
  uLen = (size_t)nRead;
  pu8Data = (const uint8 *)pstBuf->base;
  if ((uLen < AF_INPUT_UDP_MIN_LEN) || (uLen > AF_DP_UDP_MTU_MAX) ||
      (AF_DP_OK != af_dp_udp_outer_decode(au8Sid, &u64PktSeq, pu8Data)) ||
      (!dm_crypto_const_eq(au8Sid, pstS->au8SidBe, 8u)) || (0u == u64PktSeq) ||
      (u64PktSeq >= AF_DP_SEQ_MAX_SAFE))
  {
    return;
  }
  uPlainLen = uLen - AF_DP_UDP_OUTER_LEN - AF_DP_AEAD_TAG_LEN;
  dm_diag_inc(&pstS->u64UdpRxPkts);
  af_dp_aead_nonce(au8Nonce, AF_DP_DIR_I2M, u64PktSeq);
  if (DM_OK != dm_crypto_chacha20_poly1305_decrypt(
                   &(dm_crypto_chachapoly_opt_st){pstS->au8KeyI2M, au8Nonce, pu8Data,
                                                  AF_DP_UDP_OUTER_LEN,
                                                  pu8Data + AF_DP_UDP_OUTER_LEN, uPlainLen},
                   pu8Data + AF_DP_UDP_OUTER_LEN + uPlainLen, au8Plain))
  {
    dm_diag_inc(&pstS->u64AeadFail);
    if (dm_diag_l3_enabled(&g_u64AfInTraceUntilNs) &&
        dm_diag_warn_allow(&pstS->u64WarnNs, DM_DIAG_WARN_WIN_NS))
    {
      DM_LOG_WARN("af_input aead drop (seq=%llu len=%zu)", (unsigned long long)u64PktSeq,
                  uPlainLen);
    }
    return;
  }
  if ((AF_DP_OK != af_dp_replay_check(&pstS->stReplay, u64PktSeq, &iIsNewest)) ||
      (AF_DP_OK != af_dp_in_decode(&stPkt, au8Plain, uPlainLen)))
  {
    dm_diag_inc(&pstS->u64ReplayDrop);
    if (dm_diag_l3_enabled(&g_u64AfInTraceUntilNs) &&
        dm_diag_warn_allow(&pstS->u64WarnNs, DM_DIAG_WARN_WIN_NS))
    {
      DM_LOG_WARN("af_input replay/decode drop (seq=%llu)", (unsigned long long)u64PktSeq);
    }
    dm_mem_zeroize(au8Plain, uPlainLen);
    return;
  }

  af__in_copy_addr(&pstS->stPeerAddr, pstAddr);
  pstS->bHasPeer = DM_TRUE;
  if (pstS->bWdTmrInited)
  {
    (void)dm_timer_start(&pstS->stWdTmr, af__in_on_wd_timeout, pstS->stOps.u32WatchdogMs, 0u);
  }
  bPushed = af__in_flush_disp_upd(pstS);
  bPushed = af__in_enqueue_pkt(pstS, &stPkt, iIsNewest, &bHasNewEv) ? DM_TRUE : bPushed;
  if (bPushed) { af__inj_wake(&pstS->stInj); }
  af__in_maybe_req_idr(pstS, stPkt.hdr.flags);
  af__in_maybe_reply(pstS, &stPkt, bHasNewEv);
  dm_mem_zeroize(au8Plain, uPlainLen);
}

/* ============================ T_input 异步控制与线程主入口 ============================ */

static void af__in_close_loop_handles(dm_io af_input_sess_st *pstS)
{
  bool_t bCloseAsync = DM_FALSE;

  if (pstS->bUdpInited)
  {
    (void)dm_udp_recv_stop(&pstS->stUdp);
    dm_close((dm_handle_st *)&pstS->stUdp, NULL);
    pstS->bUdpInited = DM_FALSE;
  }
  if (pstS->bWdTmrInited)
  {
    (void)dm_timer_stop(&pstS->stWdTmr);
    dm_close((dm_handle_st *)&pstS->stWdTmr, NULL);
    pstS->bWdTmrInited = DM_FALSE;
  }
  if (pstS->bCtlMtxInited)
  {
    dm_mutex_lock(&pstS->stCtlMtx);
    bCloseAsync = pstS->bAsyncInited;
    pstS->bAsyncArmed = DM_FALSE;
    pstS->bAsyncInited = DM_FALSE;
    dm_mutex_unlock(&pstS->stCtlMtx);
  }
  if (bCloseAsync)
  {
    dm_close((dm_handle_st *)&pstS->stAsync, NULL);
  }
}

static void af__in_wake_input(dm_io af_input_sess_st *pstS, dm_in bool_t bSetStop)
{
  if (!pstS->bCtlMtxInited) { return; }
  dm_mutex_lock(&pstS->stCtlMtx);
  if (bSetStop) { pstS->bStopInput = DM_TRUE; }
  if (pstS->bAsyncArmed && (bSetStop || (!pstS->bStopInput)))
  {
    (void)dm_async_send(&pstS->stAsync);
  }
  dm_mutex_unlock(&pstS->stCtlMtx);
}

static void af__in_on_async(dm_io dm_async_st *pstAsync)
{
  af_input_sess_st *pstS = (af_input_sess_st *)dm_handle_get_data((const dm_handle_st *)pstAsync);
  bool_t bStop = DM_FALSE;

  if (NULL == pstS) { return; }
  dm_mutex_lock(&pstS->stCtlMtx);
  bStop = pstS->bStopInput;
  dm_mutex_unlock(&pstS->stCtlMtx);
  if (bStop)
  {
    af__in_close_loop_handles(pstS);
    return;
  }
  if (af__in_flush_disp_upd(pstS)) { af__inj_wake(&pstS->stInj); }
  if (pstS->bHasPeer &&
      atomic_exchange_explicit(&pstS->bSecSendPending, DM_FALSE, memory_order_acq_rel))
  {
    af__in_send_sec_ev(pstS, atomic_load_explicit(&pstS->bSecState, memory_order_acquire));
  }
}

static void af__in_signal_boot(dm_io af__in_boot_st *pstB, dm_in int iErr, dm_in uint16 u16Port)
{
  dm_mutex_lock(&pstB->stMtx);
  pstB->iErr = iErr;
  pstB->u16Port = u16Port;
  pstB->bDone = DM_TRUE;
  dm_cond_signal(&pstB->stCond);
  dm_mutex_unlock(&pstB->stMtx);
}

static int af__in_init_loop_handles(dm_io af_input_sess_st *pstS, dm_out uint16 *pu16Port)
{
  int iErr = dm_loop_init(&pstS->stLoop);

  if (DM_SUCCESS != iErr) { return iErr; }
  pstS->bLoopInited = DM_TRUE;
  /* 先绑定 UDP（此时 loop 上尚无 async/timer，IPv6 回退可安全排空 close 回调） */
  iErr = af__in_bind_dual_stack(pstS, pu16Port);
  if ((DM_SUCCESS == iErr) &&
      (DM_SUCCESS == (iErr = dm_async_init(&pstS->stLoop, &pstS->stAsync, af__in_on_async))))
  {
    dm_handle_set_data((dm_handle_st *)&pstS->stAsync, pstS);
    dm_mutex_lock(&pstS->stCtlMtx);
    pstS->bAsyncInited = DM_TRUE;
    pstS->bAsyncArmed = DM_TRUE;
    dm_mutex_unlock(&pstS->stCtlMtx);
  }
  if ((DM_SUCCESS == iErr) && (DM_SUCCESS == (iErr = dm_timer_init(&pstS->stLoop, &pstS->stWdTmr))))
  {
    dm_handle_set_data((dm_handle_st *)&pstS->stWdTmr, pstS);
    pstS->bWdTmrInited = DM_TRUE;
  }
  if (DM_SUCCESS == iErr)
  {
    iErr = dm_udp_recv_start(&pstS->stUdp, af__in_on_udp_alloc, af__in_on_udp_recv);
  }
  return iErr;
}

static void af__in_thread_entry(dm_io void *pvArg)
{
  af_input_sess_st *pstS = (af_input_sess_st *)pvArg;
  af__in_boot_st *pstBoot = pstS->pstBoot;
  uint16 u16Port = 0u;
  int iErr = DM_SUCCESS;

  (void)dm_thread_setname("af_input");
  (void)dm_thread_setpriority(dm_thread_self(), DM_THREAD_PRIORITY_HIGHEST);
  iErr = af__in_init_loop_handles(pstS, &u16Port);
  if (DM_SUCCESS != iErr)
  {
    af__in_close_loop_handles(pstS);
    if (pstS->bLoopInited)
    {
      (void)dm_run(&pstS->stLoop, DM_RUN_DEFAULT);
      (void)dm_loop_close(&pstS->stLoop);
      pstS->bLoopInited = DM_FALSE;
    }
    af__in_signal_boot(pstBoot, iErr, 0u);
    return;
  }

  af__in_signal_boot(pstBoot, DM_SUCCESS, u16Port);
  (void)dm_run(&pstS->stLoop, DM_RUN_DEFAULT);
  af__in_close_loop_handles(pstS);
  (void)dm_run(&pstS->stLoop, DM_RUN_DEFAULT);
  (void)dm_loop_close(&pstS->stLoop);
  pstS->bLoopInited = DM_FALSE;
}

/* ============================ T_core 回调与模块生命周期 ============================ */

static int af__input_on_sec_tmr(dm_io af_rt_msg_st *pstMsg)
{
  af_input_sess_st *pstS = g_stAfInMod.pstSess;
  bool_t bCur = DM_FALSE;

  if ((NULL == pstS) || ((NULL != pstMsg) && (pstMsg->u64Tag != g_stAfInMod.u64SessGen)))
  {
    return DM_SUCCESS;
  }
  bCur = pstS->stOps.pfIsSecureInput();
  if (bCur != pstS->bLastSecInput)
  {
    af_ev_input_sec_st stEv;
    pstS->bLastSecInput = bCur;
    memset(&stEv, 0, sizeof(stEv));
    stEv.bSecureInput = bCur;
    (void)af_rt_ev_pub(AF_EV_INPUT_SEC_CHANGED, &stEv, (uint32)sizeof(stEv));
    atomic_store_explicit(&pstS->bSecState, bCur, memory_order_release);
    atomic_store_explicit(&pstS->bSecSendPending, DM_TRUE, memory_order_release);
    af__in_wake_input(pstS, DM_FALSE);
  }
  return DM_SUCCESS;
}

static int af__input_on_wd_ev(dm_io af_rt_msg_st *pstMsg)
{
  uint32 u32Cnt = 0u;

  (void)pstMsg;
  u32Cnt = atomic_fetch_add_explicit(&g_stAfInMod.u32WdEvCnt, 1u, memory_order_relaxed) + 1u;
  if ((NULL != g_stAfInMod.pstSess) &&
      dm_diag_warn_allow(&g_stAfInMod.pstSess->u64WarnNs, DM_DIAG_WARN_WIN_NS))
  {
    DM_LOG_WARN("af_input watchdog triggered RELEASE_ALL (cnt=%u)", (unsigned)u32Cnt);
  }
  return DM_SUCCESS;
}

static int af__input_on_disp_changed(dm_io af_rt_msg_st *pstMsg)
{
  af_input_sess_st *pstS = g_stAfInMod.pstSess;
  af_ev_display_st stEv;

  if ((NULL == pstS) || (NULL == pstMsg) || (NULL == pstMsg->pu8Data) || (pstMsg->u32Len < sizeof(stEv))) { return DM_SUCCESS; }
  memcpy(&stEv, pstMsg->pu8Data, sizeof(stEv));
  if (pstS->stInj.bFollowStream) { return DM_SUCCESS; }
  if (0u == stEv.u32VdDispId) { return DM_SUCCESS; }
  if ((stEv.u32VdDispId == pstS->u32DispId) && (0u != stEv.u32VdW) && (0u != stEv.u32VdH) &&
      (stEv.u32VdW == pstS->u32DispW) && (stEv.u32VdH == pstS->u32DispH) &&
      (stEv.i32VdX == pstS->i32DispX) && (stEv.i32VdY == pstS->i32DispY) &&
      (stEv.u32LayoutGen == pstS->u32LayoutGen))
  {
    return DM_SUCCESS;
  }
  pstS->u32DispId = stEv.u32VdDispId;
  pstS->u32DispW = stEv.u32VdW;
  pstS->u32DispH = stEv.u32VdH;
  pstS->i32DispX = stEv.i32VdX;
  pstS->i32DispY = stEv.i32VdY;
  pstS->u32LayoutGen = stEv.u32LayoutGen;
  atomic_store_explicit(&pstS->u32PendingDispId, stEv.u32VdDispId, memory_order_release);
  atomic_store_explicit(&pstS->bDispUpdPending, DM_TRUE, memory_order_release);
  af__in_wake_input(pstS, DM_FALSE);
  return DM_SUCCESS;
}

static void af__in_destroy_sess(dm_io af_input_sess_st *pstS)
{
  if (NULL == pstS)
  {
    return;
  }
  if (pstS->bInputThreadStarted)
  {
    af__in_wake_input(pstS, DM_TRUE);
    (void)dm_thread_join(&pstS->stInputThread);
    pstS->bInputThreadStarted = DM_FALSE;
  }
  af__inj_stop_and_fini(&pstS->stInj);
  af__in_diag_log_stop(pstS);
  if (pstS->bCtlMtxInited)
  {
    dm_mutex_destroy(&pstS->stCtlMtx);
    pstS->bCtlMtxInited = DM_FALSE;
  }
  pstS->bAeadReady = DM_FALSE;
  dm_mem_zeroize(pstS, sizeof(*pstS));
  dm_free_tag(pstS);
}

static int af__in_launch_input_thread(dm_io af_input_sess_st *pstS)
{
  af__in_boot_st stBoot;
  int iErr = DM_ALLOC;

  memset(&stBoot, 0, sizeof(stBoot));
  if (DM_SUCCESS != dm_mutex_init(&stBoot.stMtx)) { return DM_ALLOC; }
  stBoot.bMtxInited = DM_TRUE;
  if (DM_SUCCESS != dm_cond_init(&stBoot.stCond))
  {
    dm_mutex_destroy(&stBoot.stMtx);
    return DM_ALLOC;
  }
  stBoot.bCondInited = DM_TRUE;
  pstS->pstBoot = &stBoot;

  iErr = dm_thread_create(&pstS->stInputThread, af__in_thread_entry, pstS);
  if (DM_SUCCESS == iErr)
  {
    pstS->bInputThreadStarted = DM_TRUE;
    dm_mutex_lock(&stBoot.stMtx);
    while (!stBoot.bDone)
    {
      dm_cond_wait(&stBoot.stCond, &stBoot.stMtx);
    }
    iErr = stBoot.iErr;
    pstS->u16Port = stBoot.u16Port;
    dm_mutex_unlock(&stBoot.stMtx);
  }
  pstS->pstBoot = NULL;
  dm_cond_destroy(&stBoot.stCond);
  dm_mutex_destroy(&stBoot.stMtx);
  if ((DM_SUCCESS != iErr) && pstS->bInputThreadStarted)
  {
    (void)dm_thread_join(&pstS->stInputThread);
    pstS->bInputThreadStarted = DM_FALSE;
  }
  return iErr;
}

/* ============================ 公共 API ============================ */

void af_input_set_ops(dm_in const af_input_ops_st *pstOps)
{
  if (NULL == pstOps)
  {
    memset(&g_stAfInMod.stUserOps, 0, sizeof(g_stAfInMod.stUserOps));
    g_stAfInMod.bHasUserOps = DM_FALSE;
    return;
  }
  g_stAfInMod.stUserOps = *pstOps;
  g_stAfInMod.bHasUserOps = DM_TRUE;
}

int af_input_start(dm_in const af_input_start_req_st *pstReq, dm_out uint16 *pu16InputPort)
{
  af_input_sess_st *pstS = NULL;
  af_rect_f_st stInitB;
  int iErr = DM_SUCCESS;

  if ((NULL == pstReq) || (NULL == pu16InputPort))
  {
    return DM_INVALID;
  }
  *pu16InputPort = 0u;
  if (NULL != g_stAfInMod.pstSess)
  {
    return DM_BUSY;
  }
  pstS = (af_input_sess_st *)dm_calloc_tag(1u, sizeof(*pstS), AF_TAG_INPUT);
  if (NULL == pstS)
  {
    return DM_ALLOC;
  }
  memcpy(pstS->au8SidBe, pstReq->au8SidBe, sizeof(pstS->au8SidBe));
  memcpy(pstS->au8KeyI2M, pstReq->au8KeyI2M, sizeof(pstS->au8KeyI2M));
  memcpy(pstS->au8KeyM2I, pstReq->au8KeyM2I, sizeof(pstS->au8KeyM2I));
  pstS->bAeadReady = DM_TRUE;
  pstS->u32DispId = pstReq->u32DispId;
  pstS->u64M2iSeq = 1ull;
  af__in_resolve_ops(&g_stAfInMod.stUserOps, &pstS->stOps);
  memset(&stInitB, 0, sizeof(stInitB));
  if ((0u != pstS->u32DispId) && pstS->stOps.pfGetBounds(pstS->u32DispId, &stInitB))
  {
    pstS->i32DispX = (int32)stInitB.dX;
    pstS->i32DispY = (int32)stInitB.dY;
    pstS->u32DispW = (stInitB.dW > 0.0) ? (uint32)stInitB.dW : 0u;
    pstS->u32DispH = (stInitB.dH > 0.0) ? (uint32)stInitB.dH : 0u;
  }
  af_dp_replay_init(&pstS->stReplay);
  af_dp_cum_init(&pstS->stCum);
  af_dp_rx_dedup_init(&pstS->stDedup);
  atomic_init(&pstS->bDispUpdPending, DM_FALSE);
  atomic_init(&pstS->u32PendingDispId, 0u);
  atomic_init(&pstS->bSecSendPending, DM_FALSE);
  atomic_init(&pstS->bSecState, DM_FALSE);

  iErr = dm_mutex_init(&pstS->stCtlMtx);
  if (DM_SUCCESS == iErr) { pstS->bCtlMtxInited = DM_TRUE; }
  iErr = (DM_SUCCESS == iErr) ? af__inj_init(&pstS->stInj, &pstS->stOps, pstS->u32DispId) : iErr;
  if (DM_SUCCESS == iErr && pstReq->bFollowStream)
  {
    pstS->stInj.bFollowStream = DM_TRUE;
    atomic_store(&pstS->stInj.u64AcceptEpoch, 0);
  }
  iErr = (DM_SUCCESS == iErr) ? af__inj_start_thread(&pstS->stInj) : iErr;
  iErr = (DM_SUCCESS == iErr) ? af__in_launch_input_thread(pstS) : iErr;
  if (DM_SUCCESS != iErr)
  {
    DM_LOG_WARN("af_input start failed (rc=%d disp=%u)", iErr, (unsigned)pstS->u32DispId);
    af__in_destroy_sess(pstS);
    return iErr;
  }

  pstS->bLastSecInput = pstS->stOps.pfIsSecureInput();
  g_stAfInMod.u64SessGen++;
  g_stAfInMod.pstSess = pstS;
  if (g_stAfInMod.bInited)
  {
    (void)af_rt_timer_add(pstS->stOps.u32SecPollMs, pstS->stOps.u32SecPollMs, AF_LINK_INPUT_SEC_TMR,
                          g_stAfInMod.u64SessGen, &g_stAfInMod.u32SecTimer);
  }
  *pu16InputPort = pstS->u16Port;
  DM_LOG_INFO("af_input start ok (port=%u disp=%u follow=%d)", (unsigned)pstS->u16Port,
              (unsigned)pstS->u32DispId, pstReq->bFollowStream ? 1 : 0);
  return DM_SUCCESS;
}

void af_input_force_stop(void)
{
  af_input_sess_st *pstS = g_stAfInMod.pstSess;

  if (0u != g_stAfInMod.u32SecTimer)
  {
    (void)af_rt_timer_del(g_stAfInMod.u32SecTimer);
    g_stAfInMod.u32SecTimer = 0u;
  }
  if (NULL == pstS)
  {
    return;
  }
  g_stAfInMod.pstSess = NULL;
  af__in_destroy_sess(pstS);
}

bool_t af_input_is_active(void)
{
  return (NULL != g_stAfInMod.pstSess) ? DM_TRUE : DM_FALSE;
}

void af_input_set_stream_view(const af_video_view_st *view)
{
  af_input_sess_st *s = g_stAfInMod.pstSess;
  if (s && s->stInj.bFollowStream) { af__inj_set_view(&s->stInj, view); }
}

uint32 af__input_wd_ev_count(void)
{
  return atomic_load_explicit(&g_stAfInMod.u32WdEvCnt, memory_order_acquire);
}

void af__input_reset_wd_ev_count(void)
{
  atomic_store_explicit(&g_stAfInMod.u32WdEvCnt, 0u, memory_order_release);
}

const af_input_sess_st *af__in_get_active_sess(void)
{
  return g_stAfInMod.pstSess;
}

/* ============================ DM 模块注册 ============================ */

static int af__input_mod_init(void)
{
  int iErr = DM_SUCCESS;

  dm_mem_tag_name(AF_TAG_INPUT, "af_input");
  iErr = af_rt_queue_reg(AF_LINK_INPUT_SEC_TMR, af__input_on_sec_tmr);
  if (DM_SUCCESS != iErr)
  {
    return iErr;
  }
  iErr = af_rt_queue_reg(AF_LINK_INPUT_WD_EV, af__input_on_wd_ev);
  if (DM_SUCCESS != iErr)
  {
    return iErr;
  }
  iErr = af_rt_ev_sub(AF_EV_DISPLAY_CHANGED, af__input_on_disp_changed);
  if (DM_SUCCESS != iErr)
  {
    return iErr;
  }
  g_stAfInMod.bInited = DM_TRUE;
  return DM_SUCCESS;
}

static void af__input_mod_drain(dm_io af_rt_drain_st *pstDrain)
{
  (void)pstDrain;
  af_input_force_stop();
}

static void af__input_mod_fini(void)
{
  af_input_force_stop();
  if (g_stAfInMod.bInited)
  {
    (void)af_rt_ev_unsub(AF_EV_DISPLAY_CHANGED, af__input_on_disp_changed);
    g_stAfInMod.bInited = DM_FALSE;
  }
}

const af_rt_module_st g_stAfInputMod = {
    .u16ModID = AF_MOD_INPUT,
    .pcName = "af_input",
    .pfInit = af__input_mod_init,
    .pfDrain = af__input_mod_drain,
    .pfFini = af__input_mod_fini,
};

const af_rt_module_st *af_input_module(void)
{
  return &g_stAfInputMod;
}

#ifdef __cplusplus
}
#endif
