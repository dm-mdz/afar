/**
 ******************************************************************************
 * @file    af_input_udp.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   服务层 af_input（ModID 25）：T_input UDP 双栈绑定与加密下行回包辅函数。
 ******************************************************************************
 */

#ifdef __cplusplus
extern "C"
{
#endif

#define DM_LOG_MOD "af_input"
#include "input/af_input_int.h"

#include <string.h>

dm_diag_u64_st g_u64AfInTraceUntilNs = DM_DIAG_INIT;

void af__in_copy_addr(dm_out struct sockaddr_storage *pstDst, dm_in const struct sockaddr *pstSrc)
{
  memset(pstDst, 0, sizeof(*pstDst));
  if (NULL == pstSrc) { return; }
  if (AF_INET == pstSrc->sa_family)
  {
    memcpy(pstDst, pstSrc, sizeof(struct sockaddr_in));
  }
  else if (AF_INET6 == pstSrc->sa_family)
  {
    memcpy(pstDst, pstSrc, sizeof(struct sockaddr_in6));
  }
}

static uint16 af__in_addr_port(dm_in const struct sockaddr *pstAddr)
{
  if (NULL == pstAddr) { return 0u; }
  if (AF_INET == pstAddr->sa_family)
  {
    return (uint16)ntohs(((const struct sockaddr_in *)pstAddr)->sin_port);
  }
  if (AF_INET6 == pstAddr->sa_family)
  {
    return (uint16)ntohs(((const struct sockaddr_in6 *)pstAddr)->sin6_port);
  }
  return 0u;
}

void af__in_send_m2i_pkt(dm_io af_input_sess_st *pstS, dm_in const af_dp_in_pkt_t *pstPkt)
{
  uint8 au8Plain[AF_DP_IN_PLAIN_MAX];
  uint8 au8Wire[AF_DP_UDP_MTU_MAX];
  uint8 au8Nonce[AF_DP_AEAD_NONCE_LEN];
  size_t uPlainLen = 0u;
  uint64 u64Seq = 0u;

  if ((!pstS->bHasPeer) || (!pstS->bAeadReady) || (!pstS->bUdpInited) ||
      (pstS->u64M2iSeq >= AF_DP_SEQ_MAX_SAFE))
  {
    return;
  }
  if (AF_DP_OK != af_dp_in_encode(pstPkt, au8Plain, sizeof(au8Plain), &uPlainLen))
  {
    return;
  }
  u64Seq = pstS->u64M2iSeq++;
  if (AF_DP_OK != af_dp_udp_outer_encode(au8Wire, pstS->au8SidBe, u64Seq))
  {
    dm_mem_zeroize(au8Plain, sizeof(au8Plain));
    return;
  }
  af_dp_aead_nonce(au8Nonce, AF_DP_DIR_M2I, u64Seq);
  if (DM_OK == dm_crypto_chacha20_poly1305_encrypt(
                   &(dm_crypto_chachapoly_opt_st){pstS->au8KeyM2I, au8Nonce, au8Wire,
                                                  AF_DP_UDP_OUTER_LEN, au8Plain, uPlainLen},
                   au8Wire + AF_DP_UDP_OUTER_LEN, au8Wire + AF_DP_UDP_OUTER_LEN + uPlainLen))
  {
    size_t uWireLen = AF_DP_UDP_OUTER_LEN + uPlainLen + AF_DP_AEAD_TAG_LEN;
    dm_buf_st stBuf = dm_buf_init((char *)au8Wire, (unsigned int)uWireLen);
    (void)dm_udp_try_send(&pstS->stUdp, &stBuf, 1u, (const struct sockaddr *)&pstS->stPeerAddr);
  }
  dm_mem_zeroize(au8Plain, sizeof(au8Plain));
}

void af__in_attach_sec_ev(dm_io af_input_sess_st *pstS, dm_io af_dp_in_pkt_t *pstPkt,
                          dm_in bool_t bActive)
{
  pstS->u32M2iEvSeq = (0xFFFFFFFFu == pstS->u32M2iEvSeq) ? 1u : (pstS->u32M2iEvSeq + 1u);
  pstPkt->hdr.ev_cnt = 1u;
  pstPkt->evs[0].ev_seq = pstS->u32M2iEvSeq;
  pstPkt->evs[0].kind = AF_EV_SEC_INPUT;
  pstPkt->evs[0].u.sec_input.active = bActive ? 1u : 0u;
}

void af__in_send_sec_ev(dm_io af_input_sess_st *pstS, dm_in bool_t bActive)
{
  af_dp_in_pkt_t stPkt;

  if (!pstS->bHasPeer)
  {
    return;
  }
  memset(&stPkt, 0, sizeof(stPkt));
  stPkt.hdr.ver = AF_DP_IN_VER;
  stPkt.hdr.ack_ev_seq = pstS->stDedup.last_ev_seq;
  af__in_attach_sec_ev(pstS, &stPkt, bActive);
  af__in_send_m2i_pkt(pstS, &stPkt);
}

int af__in_bind_dual_stack(dm_io af_input_sess_st *pstS, dm_out uint16 *pu16Port)
{
  struct sockaddr_in6 stBind6;
  struct sockaddr_in stBind4;
  struct sockaddr_storage stLocal;
  int iNameLen = (int)sizeof(stLocal);
  int iErr = dm_udp_init(&pstS->stLoop, &pstS->stUdp);

  if (DM_SUCCESS != iErr) { return iErr; }
  pstS->bUdpInited = DM_TRUE;
  dm_handle_set_data((dm_handle_st *)&pstS->stUdp, pstS);
  iErr = (DM_SUCCESS == dm_ip6_addr("::", 0, &stBind6))
             ? dm_udp_bind(&pstS->stUdp, (const struct sockaddr *)&stBind6, 0u)
             : DM_FAILD;
  if (DM_SUCCESS != iErr)
  {
    dm_close((dm_handle_st *)&pstS->stUdp, NULL);
    pstS->bUdpInited = DM_FALSE;
    (void)dm_run(&pstS->stLoop, DM_RUN_DEFAULT);
    iErr = dm_udp_init(&pstS->stLoop, &pstS->stUdp);
    if (DM_SUCCESS == iErr)
    {
      pstS->bUdpInited = DM_TRUE;
      dm_handle_set_data((dm_handle_st *)&pstS->stUdp, pstS);
      iErr = (DM_SUCCESS == dm_ip4_addr("0.0.0.0", 0, &stBind4))
                 ? dm_udp_bind(&pstS->stUdp, (const struct sockaddr *)&stBind4, 0u)
                 : DM_FAILD;
    }
  }
  if (DM_SUCCESS != iErr) { return iErr; }
  memset(&stLocal, 0, sizeof(stLocal));
  iErr = dm_udp_getsockname(&pstS->stUdp, (struct sockaddr *)&stLocal, &iNameLen);
  if (DM_SUCCESS == iErr) { *pu16Port = af__in_addr_port((const struct sockaddr *)&stLocal); }
  return iErr;
}

static void af__in_diag_fill(dm_in const af_input_sess_st *pstS,
                             dm_out af_input_diag_snap_st *pstOut)
{
  memset(pstOut, 0, sizeof(*pstOut));
  pstOut->bTraceActive = dm_diag_l3_enabled(&g_u64AfInTraceUntilNs);
  if (NULL == pstS)
  {
    return;
  }
  pstOut->bActive = DM_TRUE;
  pstOut->u64UdpRxPkts = dm_diag_load(&pstS->u64UdpRxPkts);
  pstOut->u64AeadFail = dm_diag_load(&pstS->u64AeadFail);
  pstOut->u64ReplayDrop = dm_diag_load(&pstS->u64ReplayDrop);
  pstOut->u64SpscFull = dm_diag_load(&pstS->stInj.u64SpscFull);
  pstOut->u64EpochDrop = dm_diag_load(&pstS->stInj.u64EpochDrop);
  pstOut->u64IdrReq = dm_diag_load(&pstS->u64IdrReq);
  pstOut->u64WdTrig = dm_diag_load(&pstS->u64WdTrig);
  pstOut->u64DispatchEv = dm_diag_load(&pstS->stInj.u64DispatchEv);
}

void af__in_diag_log_stop(dm_in const af_input_sess_st *pstS)
{
  af_input_diag_snap_st stSnap;

  if (NULL == pstS)
  {
    return;
  }
  af__in_diag_fill(pstS, &stSnap);
  DM_LOG_INFO("af_input stop (rx=%llu disp_ev=%llu aead_fail=%llu replay_drop=%llu "
              "spsc_full=%llu epoch_drop=%llu idr=%llu wd=%llu)",
              (unsigned long long)stSnap.u64UdpRxPkts, (unsigned long long)stSnap.u64DispatchEv,
              (unsigned long long)stSnap.u64AeadFail, (unsigned long long)stSnap.u64ReplayDrop,
              (unsigned long long)stSnap.u64SpscFull, (unsigned long long)stSnap.u64EpochDrop,
              (unsigned long long)stSnap.u64IdrReq, (unsigned long long)stSnap.u64WdTrig);
}

void af_input_get_diag_snap(dm_out af_input_diag_snap_st *pstOut)
{
  if (NULL == pstOut)
  {
    return;
  }
  af__in_diag_fill(af__in_get_active_sess(), pstOut);
}

int af_input_trace_set(dm_in uint32 u32Sec)
{
  uint32 u32Eff = (u32Sec > DM_DIAG_L3_MAX_SEC) ? DM_DIAG_L3_MAX_SEC : u32Sec;

  dm_diag_l3_arm(&g_u64AfInTraceUntilNs, u32Eff);
  DM_LOG_INFO("af_input L3 trace %s (sec=%u)", (0u != u32Eff) ? "armed" : "off",
              (unsigned)u32Eff);
  return DM_SUCCESS;
}

#ifdef __cplusplus
}
#endif
