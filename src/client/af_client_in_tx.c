/**
 * @file    af_client_in_tx.c
 * @brief   桌面控端 UDP 加密输入通道、120Hz 鼠标准周期合包、剪贴板图文同步与三端 106 键 HID 查表。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "cli_in"

#include "af_client_internal.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define AF_CLI_IN_TICK_MS 8u
#define AF_CLI_IN_RTX_MS 25u
#define AF_CLI_IN_PING_MS 1000u
#define AF_CLI_IN_REL_GAP_MS 5u
#define AF_CLI_IN_REL_DEFAULT 3u
#define AF_CLI_CLIP_PNG_MIN 24u
typedef struct af__in_hid_row { uint8 u8Hid, u8WinVk, u8WinExt; int16 i16MacVk; uint16 u16Evdev; uint32 u32Xkb; } af__in_hid_row_st;
typedef struct af__in_coalesce { uint32 u32CumDx, u32CumDy, u32CumWx, u32CumWy; bool_t bDirtyRel, bHasAbs; float fAbsNx, fAbsNy; } af__in_coalesce_st;
typedef struct af__clip_png_job {
  uint64 u64Gen; char acDevId[AF_CLI_ID_MAX], acAddr[AF_CLI_ADDR_MAX], acPeerFp[AF_CLI_FP_HEX_LEN + 1u], acToken[AF_CLI_TOKEN_MAX];
  uint8 *pu8Png; uint32 u32Len;
} af__clip_png_job_st;
typedef struct af__in_tx_ctx {
  dm_mutex_t stMtx; bool_t bMtxInit, bActive, bThreadRun, bLoopReady, bPendingIdr; _Atomic bool_t bStopReq;
  uint64 u64Gen, u64TxSeq, u64LastPingMs; uint32 u32PendingRelAll;
  uint8 au8SidBe[8], au8KeyI2M[32], au8KeyM2I[32], au8RxScratch[AF_DP_UDP_MTU_MAX + 64u];
  struct sockaddr_storage stPeerSa; af_dp_txq_t stTxq; af_dp_replay_t stRxReplay; af_dp_rx_dedup_t stRxDedup; af__in_coalesce_st stCoal;
  dm_thread_t stThread; dm_loop_st stLoop; dm_udp_st stUdp; dm_async_st stWake; dm_timer_st stTick;
} af__in_tx_ctx_st;

static af__in_tx_ctx_st g_stAfInTx;
static const uint8 k_au8PngSig[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};

/* ---- 1. 三端 106+ 键 -> USB HID Usage Page 0x07 查表（对齐 LLD-03 §5.1） ---- */
static const af__in_hid_row_st k_astHidMap[] = {
  {0x04u,0x41u,0u,0x00,30u,0x0061u},{0x05u,0x42u,0u,0x0B,48u,0x0062u},{0x06u,0x43u,0u,0x08,46u,0x0063u},{0x07u,0x44u,0u,0x02,32u,0x0064u},{0x08u,0x45u,0u,0x0E,18u,0x0065u},{0x09u,0x46u,0u,0x03,33u,0x0066u},
  {0x0Au,0x47u,0u,0x05,34u,0x0067u},{0x0Bu,0x48u,0u,0x04,35u,0x0068u},{0x0Cu,0x49u,0u,0x22,23u,0x0069u},{0x0Du,0x4Au,0u,0x26,36u,0x006Au},{0x0Eu,0x4Bu,0u,0x28,37u,0x006Bu},{0x0Fu,0x4Cu,0u,0x25,38u,0x006Cu},
  {0x10u,0x4Du,0u,0x2E,50u,0x006Du},{0x11u,0x4Eu,0u,0x2D,49u,0x006Eu},{0x12u,0x4Fu,0u,0x1F,24u,0x006Fu},{0x13u,0x50u,0u,0x23,25u,0x0070u},{0x14u,0x51u,0u,0x0C,16u,0x0071u},{0x15u,0x52u,0u,0x0F,19u,0x0072u},
  {0x16u,0x53u,0u,0x01,31u,0x0073u},{0x17u,0x54u,0u,0x11,20u,0x0074u},{0x18u,0x55u,0u,0x20,22u,0x0075u},{0x19u,0x56u,0u,0x09,47u,0x0076u},{0x1Au,0x57u,0u,0x0D,17u,0x0077u},{0x1Bu,0x58u,0u,0x07,45u,0x0078u},
  {0x1Cu,0x59u,0u,0x10,21u,0x0079u},{0x1Du,0x5Au,0u,0x06,44u,0x007Au},{0x1Eu,0x31u,0u,0x12,2u,0x0031u},{0x1Fu,0x32u,0u,0x13,3u,0x0032u},{0x20u,0x33u,0u,0x14,4u,0x0033u},{0x21u,0x34u,0u,0x15,5u,0x0034u},
  {0x22u,0x35u,0u,0x17,6u,0x0035u},{0x23u,0x36u,0u,0x16,7u,0x0036u},{0x24u,0x37u,0u,0x1A,8u,0x0037u},{0x25u,0x38u,0u,0x1C,9u,0x0038u},{0x26u,0x39u,0u,0x19,10u,0x0039u},{0x27u,0x30u,0u,0x1D,11u,0x0030u},
  {0x28u,0x0Du,0u,0x24,28u,0xFF0Du},{0x29u,0x1Bu,0u,0x35,1u,0xFF1Bu},{0x2Au,0x08u,0u,0x33,14u,0xFF08u},{0x2Bu,0x09u,0u,0x30,15u,0xFF09u},{0x2Cu,0x20u,0u,0x31,57u,0x0020u},{0x2Du,0xBDu,0u,0x1B,12u,0x002Du},
  {0x2Eu,0xBBu,0u,0x18,13u,0x003Du},{0x2Fu,0xDBu,0u,0x21,26u,0x005Bu},{0x30u,0xDDu,0u,0x1E,27u,0x005Du},{0x31u,0xDCu,0u,0x2A,43u,0x005Cu},{0x33u,0xBAu,0u,0x29,39u,0x003Bu},{0x34u,0xDEu,0u,0x27,40u,0x0027u},
  {0x35u,0xC0u,0u,0x32,41u,0x0060u},{0x36u,0xBCu,0u,0x2B,51u,0x002Cu},{0x37u,0xBEu,0u,0x2F,52u,0x002Eu},{0x38u,0xBFu,0u,0x2C,53u,0x002Fu},{0x39u,0x14u,0u,0x39,58u,0xFFE5u},{0x3Au,0x70u,0u,0x7A,59u,0xFFBEu},
  {0x3Bu,0x71u,0u,0x78,60u,0xFFBFu},{0x3Cu,0x72u,0u,0x63,61u,0xFFC0u},{0x3Du,0x73u,0u,0x76,62u,0xFFC1u},{0x3Eu,0x74u,0u,0x60,63u,0xFFC2u},{0x3Fu,0x75u,0u,0x61,64u,0xFFC3u},{0x40u,0x76u,0u,0x62,65u,0xFFC4u},
  {0x41u,0x77u,0u,0x64,66u,0xFFC5u},{0x42u,0x78u,0u,0x65,67u,0xFFC6u},{0x43u,0x79u,0u,0x6D,68u,0xFFC7u},{0x44u,0x7Au,0u,0x67,87u,0xFFC8u},{0x45u,0x7Bu,0u,0x6F,88u,0xFFC9u},{0x46u,0x2Cu,0u,-1,99u,0xFF61u},
  {0x47u,0x91u,0u,-1,70u,0xFF14u},{0x48u,0x13u,0u,-1,119u,0xFF13u},{0x49u,0x2Du,1u,0x72,110u,0xFF63u},{0x4Au,0x24u,1u,0x73,102u,0xFF50u},{0x4Bu,0x21u,1u,0x74,104u,0xFF55u},{0x4Cu,0x2Eu,1u,0x75,111u,0xFFFFu},
  {0x4Du,0x23u,1u,0x77,107u,0xFF57u},{0x4Eu,0x22u,1u,0x79,109u,0xFF56u},{0x4Fu,0x27u,1u,0x7C,106u,0xFF53u},{0x50u,0x25u,1u,0x7B,105u,0xFF51u},{0x51u,0x28u,1u,0x7D,108u,0xFF54u},{0x52u,0x26u,1u,0x7E,103u,0xFF52u},
  {0x53u,0x90u,0u,0x47,69u,0xFF7Fu},{0x54u,0x6Fu,1u,0x4B,98u,0xFFAFu},{0x55u,0x6Au,0u,0x43,55u,0xFFAAu},{0x56u,0x6Du,0u,0x4E,74u,0xFFADu},{0x57u,0x6Bu,0u,0x45,78u,0xFFABu},{0x58u,0x0Du,1u,0x4C,96u,0xFF8Du},
  {0x59u,0x61u,0u,0x53,79u,0xFFB1u},{0x5Au,0x62u,0u,0x54,80u,0xFFB2u},{0x5Bu,0x63u,0u,0x55,81u,0xFFB3u},{0x5Cu,0x64u,0u,0x56,75u,0xFFB4u},{0x5Du,0x65u,0u,0x57,76u,0xFFB5u},{0x5Eu,0x66u,0u,0x58,77u,0xFFB6u},
  {0x5Fu,0x67u,0u,0x59,71u,0xFFB7u},{0x60u,0x68u,0u,0x5B,72u,0xFFB8u},{0x61u,0x69u,0u,0x5C,73u,0xFFB9u},{0x62u,0x60u,0u,0x52,82u,0xFFB0u},{0x63u,0x6Eu,0u,0x41,83u,0xFFAEu},{0x64u,0xE2u,0u,0x0A,86u,0x003Cu},
  {0x65u,0x5Du,1u,-1,127u,0xFF67u},{0x67u,0x00u,0u,0x51,117u,0xFFBDu},{0x68u,0x7Cu,0u,0x69,183u,0xFFCAu},{0x69u,0x7Du,0u,0x6B,184u,0xFFCBu},{0x6Au,0x7Eu,0u,0x71,185u,0xFFCCu},{0x6Bu,0x7Fu,0u,0x6A,186u,0xFFCDu},
  {0x6Cu,0x80u,0u,0x40,187u,0xFFCEu},{0x6Du,0x81u,0u,0x4F,188u,0xFFCFu},{0x6Eu,0x82u,0u,0x50,189u,0xFFD0u},{0x6Fu,0x83u,0u,0x5A,190u,0xFFD1u},{0x70u,0x84u,0u,-1,191u,0xFFD2u},{0x71u,0x85u,0u,-1,192u,0xFFD3u},
  {0x72u,0x86u,0u,-1,193u,0xFFD4u},{0x73u,0x87u,0u,-1,194u,0xFFD5u},{0xE0u,0xA2u,0u,0x3B,29u,0xFFE3u},{0xE1u,0xA0u,0u,0x38,42u,0xFFE1u},{0xE2u,0xA4u,0u,0x3A,56u,0xFFE9u},{0xE3u,0x5Bu,1u,0x37,125u,0xFFEBu},
  {0xE4u,0xA3u,1u,0x3E,97u,0xFFE4u},{0xE5u,0xA1u,0u,0x3C,54u,0xFFE2u},{0xE6u,0xA5u,1u,0x3D,100u,0xFFEAu},{0xE7u,0x5Cu,1u,0x36,126u,0xFFECu}
};

/* ---- 2. 纯算法辅助（零 INFO 日志，供三端壳与单测复用） ---- */
uint16 af_cli_in_win_vk_to_hid(dm_in uint16 u16Vk, dm_in bool_t bExtended) {
  uint8 u8Ext = bExtended ? 1u : 0u;
  size_t i = 0u, uN = sizeof(k_astHidMap) / sizeof(k_astHidMap[0]);
  if ((0u == u16Vk) || (u16Vk > 0xFFu)) { return 0u; }
  for (i = 0u; i < uN; i++) { if ((k_astHidMap[i].u8WinVk == (uint8)u16Vk) && (k_astHidMap[i].u8WinExt == u8Ext)) { return k_astHidMap[i].u8Hid; } }
  if (0x0Du != u16Vk) { for (i = 0u; i < uN; i++) { if (k_astHidMap[i].u8WinVk == (uint8)u16Vk) { return k_astHidMap[i].u8Hid; } } }
  return 0u;
}
uint16 af_cli_in_mac_vk_to_hid(dm_in uint16 u16CgKey) {
  size_t i = 0u, uN = sizeof(k_astHidMap) / sizeof(k_astHidMap[0]);
  if (u16CgKey > 0x7Fu) { return 0u; }
  for (i = 0u; i < uN; i++) { if (k_astHidMap[i].i16MacVk == (int16)u16CgKey) { return k_astHidMap[i].u8Hid; } }
  return 0u;
}
uint16 af_cli_in_evdev_to_hid(dm_in uint16 u16Evdev) {
  size_t i = 0u, uN = sizeof(k_astHidMap) / sizeof(k_astHidMap[0]);
  if (0u == u16Evdev) { return 0u; }
  for (i = 0u; i < uN; i++) { if (k_astHidMap[i].u16Evdev == u16Evdev) { return k_astHidMap[i].u8Hid; } }
  return 0u;
}
uint16 af_cli_in_xkb_to_hid(dm_in uint32 u32Keysym) {
  uint32 u32Norm = ((u32Keysym >= (uint32)'A') && (u32Keysym <= (uint32)'Z')) ? (u32Keysym + 0x20u) : u32Keysym;
  size_t i = 0u, uN = sizeof(k_astHidMap) / sizeof(k_astHidMap[0]);
  if (0xFE03u == u32Norm) { return AF_HID_KEY_RALT; }
  for (i = 0u; i < uN; i++) { if (k_astHidMap[i].u32Xkb == u32Norm) { return k_astHidMap[i].u8Hid; } }
  return 0u;
}
float af_cli_in_clamp_norm(dm_in float fVal) { return ((!isfinite(fVal)) || (fVal < 0.0f)) ? 0.0f : ((fVal > 1.0f) ? 1.0f : fVal); }
int af_cli_in_map_letterbox(dm_in float fPx, dm_in float fPy, dm_in const af_cli_hit_rect_st *pstC, dm_out float *pfNx, dm_out float *pfNy) {
  if ((NULL == pstC) || (NULL == pfNx) || (NULL == pfNy) || (pstC->i32W <= 0) || (pstC->i32H <= 0) || (!isfinite(fPx)) || (!isfinite(fPy))) {
    return AF_ERR_CLI_BAD_ARG;
  }
  *pfNx = af_cli_in_clamp_norm((fPx - (float)pstC->i32X) / (float)pstC->i32W);
  *pfNy = af_cli_in_clamp_norm((fPy - (float)pstC->i32Y) / (float)pstC->i32H);
  return DM_SUCCESS;
}
uint32 af_cli_in_utf8_chunk_len(dm_in const char *pcUtf8, dm_in uint32 u32Rem, dm_in uint32 u32MaxChunk) {
  uint32 u32End = u32MaxChunk;
  if ((NULL == pcUtf8) || (0u == u32Rem) || (0u == u32MaxChunk)) { return 0u; }
  if (u32Rem <= u32MaxChunk) { return u32Rem; }
  while ((u32End > 0u) && (0x80u == (((uint8)pcUtf8[u32End]) & 0xC0u))) { u32End--; }
  return (u32End > 0u) ? u32End : u32MaxChunk;
}
int af_cli_in_validate_text(dm_in const char *pcUtf8, dm_in uint32 u32Len) {
  if ((NULL == pcUtf8) || (0u == u32Len)) { return AF_ERR_CLI_BAD_ARG; }
  if (u32Len > AF_CLI_CLIP_TEXT_MAX) { return AF_ERR_CLI_CLIP_TOO_BIG; }
  return (NULL != memchr(pcUtf8, '\0', (size_t)u32Len)) ? AF_ERR_CLI_BAD_ARG : DM_SUCCESS;
}
int af_cli_in_validate_png(dm_in const uint8 *pu8Png, dm_in uint32 u32Len) {
  if (NULL == pu8Png) { return AF_ERR_CLI_BAD_ARG; }
  if (u32Len > AF_CLI_CLIP_PNG_MAX) { return AF_ERR_CLI_CLIP_TOO_BIG; }
  return ((u32Len < AF_CLI_CLIP_PNG_MIN) || (0 != memcmp(pu8Png, k_au8PngSig, 8u))) ? AF_ERR_CLI_CLIP_UNSUP : DM_SUCCESS;
}
void af_cli_in_coalesce_acc(dm_io uint32 au32Cum[4], dm_in const af_cli_in_ev_st *pstEv) {
  if ((NULL == au32Cum) || (NULL == pstEv)) { return; }
  au32Cum[0] += (uint32)pstEv->i32RelDx; au32Cum[1] += (uint32)pstEv->i32RelDy;
  au32Cum[2] += (uint32)pstEv->i32WheelX; au32Cum[3] += (uint32)pstEv->i32WheelY;
}

/* ---- 3. 加密发包与下行 M2I 验签解析 ---- */
static void af__in_push_banner(dm_in const char *pcZh, dm_in const char *pcEn, dm_in uint32 u32Ms) {
  af_cli_cards_push_hud_banner(af_cli_loc(pcZh, pcEn), u32Ms);
}
static int af__in_seal_send_locked(dm_io af__in_tx_ctx_st *pstC, dm_in const af_dp_in_pkt_t *pstPkt) {
  uint8 au8Plain[AF_DP_IN_PLAIN_MAX], au8Wire[AF_DP_UDP_MTU_MAX], au8Nonce[AF_DP_AEAD_NONCE_LEN];
  size_t uPlain = 0u;
  uint64 u64Seq = 0u;
  int iRc = DM_FAILD;
  if ((!pstC->bActive) || (!pstC->bLoopReady) || (pstC->u64TxSeq >= AF_DP_SEQ_MAX_SAFE)) { return AF_ERR_CLI_STATE; }
  if (AF_DP_OK != af_dp_in_encode(pstPkt, au8Plain, sizeof(au8Plain), &uPlain)) { return AF_ERR_CLI_BAD_ARG; }
  u64Seq = ++pstC->u64TxSeq;
  if (AF_DP_OK == af_dp_udp_outer_encode(au8Wire, pstC->au8SidBe, u64Seq)) {
    dm_crypto_chachapoly_opt_st stOpt;
    af_dp_aead_nonce(au8Nonce, AF_DP_DIR_I2M, u64Seq);
    stOpt = (dm_crypto_chachapoly_opt_st){pstC->au8KeyI2M, au8Nonce, au8Wire, AF_DP_UDP_OUTER_LEN, au8Plain, uPlain};
    if (DM_OK == dm_crypto_chacha20_poly1305_encrypt(&stOpt, au8Wire + AF_DP_UDP_OUTER_LEN, au8Wire + AF_DP_UDP_OUTER_LEN + uPlain)) {
      dm_buf_st stBuf = dm_buf_init((char *)au8Wire, (unsigned int)(AF_DP_UDP_OUTER_LEN + uPlain + AF_DP_AEAD_TAG_LEN));
      (void)dm_udp_try_send(&pstC->stUdp, &stBuf, 1u, (const struct sockaddr *)&pstC->stPeerSa);
      dm_diag_inc(&g_stAfCli.stDfx.stInTxPkts);
      iRc = DM_SUCCESS;
    }
  }
  dm_mem_zeroize(au8Plain, sizeof(au8Plain)); dm_mem_zeroize(au8Nonce, sizeof(au8Nonce));
  return iRc;
}

int af_cli_in_rx_feed(dm_in const uint8 *pu8Wire, dm_in size_t uLen) {
  uint8 au8Sid[8], au8Nonce[AF_DP_AEAD_NONCE_LEN], au8Plain[AF_DP_IN_PLAIN_MAX], i = 0u;
  uint64 u64Seq = 0u, u64NowUs = 0u;
  size_t uPlain = 0u;
  int iNewest = 0, iRc = AF_ERR_CLI_BAD_ARG;
  bool_t bSecChanged = DM_FALSE, bSecActive = DM_FALSE;
  af_dp_replay_t stTmp;
  af_dp_in_pkt_t stPkt;
  dm_crypto_chachapoly_opt_st stOpt;
  if ((NULL == pu8Wire) || (!g_stAfInTx.bMtxInit) ||
      (uLen < (AF_DP_UDP_OUTER_LEN + AF_DP_IN_HDR_LEN + AF_DP_AEAD_TAG_LEN)) || (uLen > AF_DP_UDP_MTU_MAX)) { return AF_ERR_CLI_BAD_ARG; }
  if (AF_DP_OK != af_dp_udp_outer_decode(au8Sid, &u64Seq, pu8Wire)) { return AF_ERR_CLI_BAD_ARG; }
  dm_mutex_lock(&g_stAfInTx.stMtx);
  if ((!g_stAfInTx.bActive) || (!dm_crypto_const_eq(au8Sid, g_stAfInTx.au8SidBe, 8u))) { dm_mutex_unlock(&g_stAfInTx.stMtx); return AF_ERR_CLI_STATE; }
  stTmp = g_stAfInTx.stRxReplay;
  if (AF_DP_OK != af_dp_replay_check(&stTmp, u64Seq, &iNewest)) { dm_mutex_unlock(&g_stAfInTx.stMtx); return AF_ERR_CLI_BAD_ARG; }
  uPlain = uLen - AF_DP_UDP_OUTER_LEN - AF_DP_AEAD_TAG_LEN;
  af_dp_aead_nonce(au8Nonce, AF_DP_DIR_M2I, u64Seq);
  stOpt = (dm_crypto_chachapoly_opt_st){g_stAfInTx.au8KeyM2I, au8Nonce, pu8Wire, AF_DP_UDP_OUTER_LEN, pu8Wire + AF_DP_UDP_OUTER_LEN, uPlain};
  if (DM_OK != dm_crypto_chacha20_poly1305_decrypt(&stOpt, pu8Wire + AF_DP_UDP_OUTER_LEN + uPlain, au8Plain)) {
    dm_diag_inc(&g_stAfCli.stDfx.stAeadErrCnt);
    dm_mem_zeroize(au8Plain, sizeof(au8Plain)); dm_mem_zeroize(au8Nonce, sizeof(au8Nonce));
    dm_mutex_unlock(&g_stAfInTx.stMtx);
    return AF_ERR_CLI_AEAD_FAIL;
  }
  g_stAfInTx.stRxReplay = stTmp;
  if (AF_DP_OK == af_dp_in_decode(&stPkt, au8Plain, uPlain)) {
    af_dp_txq_ack(&g_stAfInTx.stTxq, stPkt.hdr.ack_ev_seq);
    if ((0u != (stPkt.hdr.flags & AF_IN_FLAG_PING_PONG)) && (stPkt.hdr.client_us > 0ULL)) {
      u64NowUs = dm_hrtime() / 1000ULL;
      if (u64NowUs >= stPkt.hdr.client_us) { dm_diag_store(&g_stAfCli.stDfx.stRttMs, (u64NowUs - stPkt.hdr.client_us) / 1000ULL); }
    }
    for (i = 0u; i < stPkt.hdr.ev_cnt; i++) {
      if ((AF_EV_SEC_INPUT == stPkt.evs[i].kind) && af_dp_rx_dedup_accept(&g_stAfInTx.stRxDedup, stPkt.evs[i].ev_seq)) {
        bSecChanged = DM_TRUE;
        bSecActive = (0u != stPkt.evs[i].u.sec_input.active) ? DM_TRUE : DM_FALSE;
      }
    }
    iRc = DM_SUCCESS;
  }
  dm_mem_zeroize(au8Plain, sizeof(au8Plain)); dm_mem_zeroize(au8Nonce, sizeof(au8Nonce));
  dm_mutex_unlock(&g_stAfInTx.stMtx);
  if (DM_SUCCESS == iRc) { af_cli_direct_touch_hb(); }
  if (bSecChanged) {
    if (bSecActive) {
      af__in_push_banner("远端处于安全密码输入态，请用英文直输",
                         "Remote Secure Input active — type directly in English", 0u);
    } else {
      af_cli_cards_push_hud_banner("", 0u);
    }
  }
  return iRc;
}

static void af__in_fill_hdr(dm_in const af__in_tx_ctx_st *pstC, dm_in uint8 u8Flags, dm_out af_dp_in_pkt_t *pstPkt) {
  memset(pstPkt, 0, sizeof(*pstPkt));
  pstPkt->hdr.ver = AF_DP_IN_VER; pstPkt->hdr.flags = u8Flags;
  pstPkt->hdr.cum_dx = pstC->stCoal.u32CumDx; pstPkt->hdr.cum_dy = pstC->stCoal.u32CumDy;
  pstPkt->hdr.cum_wx = pstC->stCoal.u32CumWx; pstPkt->hdr.cum_wy = pstC->stCoal.u32CumWy;
}
static void af__in_flush_locked(dm_io af__in_tx_ctx_st *pstC, dm_in bool_t bAllowPing) {
  af_dp_in_pkt_t stPkt;
  uint64 u64NowMs = dm_hrtime() / 1000000ULL;
  uint8 u8Flags = 0u;
  uint32 u32Rel = pstC->u32PendingRelAll;
  pstC->u32PendingRelAll = 0u;
  while (u32Rel > 0u) {
    af__in_fill_hdr(pstC, AF_IN_FLAG_RELEASE_ALL, &stPkt);
    (void)af__in_seal_send_locked(pstC, &stPkt);
    if (--u32Rel > 0u) { dm_sleep(AF_CLI_IN_REL_GAP_MS); }
  }
  if (pstC->stCoal.bHasAbs) {
    af_dp_ev_t stAbs = {.kind = AF_EV_MOUSE_ABS, .u.abs = {pstC->stCoal.fAbsNx, pstC->stCoal.fAbsNy}};
    (void)af_dp_txq_push(&pstC->stTxq, &stAbs, NULL);
    pstC->stCoal.bHasAbs = DM_FALSE; u8Flags |= AF_IN_FLAG_HAS_ABS;
  }
  if (pstC->bPendingIdr) { pstC->bPendingIdr = DM_FALSE; u8Flags |= AF_IN_FLAG_REQ_IDR; }
  if (bAllowPing && ((0ULL == pstC->u64LastPingMs) || ((u64NowMs - pstC->u64LastPingMs) >= AF_CLI_IN_PING_MS))) {
    pstC->u64LastPingMs = u64NowMs; u8Flags |= AF_IN_FLAG_PING_PONG;
  }
  af__in_fill_hdr(pstC, u8Flags, &stPkt);
  stPkt.hdr.client_us = (0u != (u8Flags & AF_IN_FLAG_PING_PONG)) ? (dm_hrtime() / 1000ULL) : 0ULL;
  if ((af_dp_txq_pack(&pstC->stTxq, u64NowMs, AF_CLI_IN_RTX_MS, &stPkt) > 0u) || pstC->stCoal.bDirtyRel || (0u != u8Flags)) {
    pstC->stCoal.bDirtyRel = DM_FALSE;
    (void)af__in_seal_send_locked(pstC, &stPkt);
  }
}

static void af__in_on_alloc(dm_io dm_handle_st *pstH, dm_in size_t uSug, dm_out dm_buf_st *pstB) {
  (void)uSug; *pstB = dm_buf_init((char *)((af__in_tx_ctx_st *)pstH->data)->au8RxScratch, AF_DP_UDP_MTU_MAX + 64u);
}
static void af__in_on_recv(dm_io dm_udp_st *pstU, dm_in ssize_t nRead, dm_in const dm_buf_st *pstB, dm_in const struct sockaddr *pstA, dm_in unsigned uFlags) {
  (void)pstU; (void)pstA; (void)uFlags;
  if ((nRead > 0) && (NULL != pstB) && (NULL != pstB->base)) { (void)af_cli_in_rx_feed((const uint8 *)pstB->base, (size_t)nRead); }
}
static void af__in_on_tick(dm_io dm_timer_st *pstT) {
  af__in_tx_ctx_st *pstC = (af__in_tx_ctx_st *)pstT->data;
  dm_mutex_lock(&pstC->stMtx); if (pstC->bActive) { af__in_flush_locked(pstC, DM_TRUE); } dm_mutex_unlock(&pstC->stMtx);
}
static void af__in_close_handles(dm_io af__in_tx_ctx_st *pstC) {
  pstC->bLoopReady = DM_FALSE;
  (void)dm_timer_stop(&pstC->stTick); (void)dm_udp_recv_stop(&pstC->stUdp);
  if (!dm_is_closing((dm_handle_st *)&pstC->stTick)) { dm_close((dm_handle_st *)&pstC->stTick, NULL); }
  if (!dm_is_closing((dm_handle_st *)&pstC->stUdp)) { dm_close((dm_handle_st *)&pstC->stUdp, NULL); }
  if (!dm_is_closing((dm_handle_st *)&pstC->stWake)) { dm_close((dm_handle_st *)&pstC->stWake, NULL); }
}
static void af__in_on_wake(dm_io dm_async_st *pstA) {
  af__in_tx_ctx_st *pstC = (af__in_tx_ctx_st *)pstA->data;
  dm_mutex_lock(&pstC->stMtx);
  if (pstC->bActive) { af__in_flush_locked(pstC, DM_FALSE); }
  if (atomic_load_explicit(&pstC->bStopReq, memory_order_acquire)) { af__in_close_handles(pstC); }
  dm_mutex_unlock(&pstC->stMtx);
}
static void af__in_thread_entry(dm_io void *pvArg) {
  af__in_tx_ctx_st *pstC = (af__in_tx_ctx_st *)pvArg;
  (void)dm_thread_setname("af_cli_in"); (void)dm_run(&pstC->stLoop, DM_RUN_DEFAULT); (void)dm_loop_close(&pstC->stLoop);
}

static int af__in_init_loop_locked(dm_io af__in_tx_ctx_st *pstC) {
  bool_t bLoop = DM_FALSE, bUdp = DM_FALSE, bWake = DM_FALSE, bTick = DM_FALSE;
  if (0 == dm_loop_init(&pstC->stLoop)) { bLoop = DM_TRUE; }
  if (bLoop && (0 == dm_udp_init(&pstC->stLoop, &pstC->stUdp))) { bUdp = DM_TRUE; }
  if (bUdp && (0 == dm_async_init(&pstC->stLoop, &pstC->stWake, af__in_on_wake))) { bWake = DM_TRUE; }
  if (bWake && (0 == dm_timer_init(&pstC->stLoop, &pstC->stTick))) { bTick = DM_TRUE; }
  if (bTick) { return DM_SUCCESS; }
  if (bWake) { dm_close((dm_handle_st *)&pstC->stWake, NULL); }
  if (bUdp) { dm_close((dm_handle_st *)&pstC->stUdp, NULL); }
  if (bLoop) { (void)dm_run(&pstC->stLoop, DM_RUN_DEFAULT); (void)dm_loop_close(&pstC->stLoop); }
  return DM_ALLOC;
}

/* ---- 4. 生命周期、输入上行与剪贴板异步通道 ---- */
int af_cli_in_start(dm_in const af_cli_sess_st *pstSess) {
  af_cli_http_addr_st stAddr;
  struct sockaddr_storage stBind;
  int iRc = DM_SUCCESS;
  if ((NULL == pstSess) || ('\0' == pstSess->acPeerAddr[0]) || (0u == pstSess->u16InputPort)) { return AF_ERR_CLI_BAD_ARG; }
  af_cli_in_stop();
  if (!g_stAfInTx.bMtxInit) { if (0 != dm_mutex_init(&g_stAfInTx.stMtx)) { return DM_ALLOC; } g_stAfInTx.bMtxInit = DM_TRUE; }
  if (DM_SUCCESS != af_cli_http_parse_addr(pstSess->acPeerAddr, &stAddr)) { return AF_ERR_CLI_BAD_ARG; }
  memset(&g_stAfInTx.stPeerSa, 0, sizeof(g_stAfInTx.stPeerSa));
  if ((0 != dm_ip4_addr(stAddr.acHost, (int)pstSess->u16InputPort, (struct sockaddr_in *)&g_stAfInTx.stPeerSa)) &&
      (0 != dm_ip6_addr(stAddr.acHost, (int)pstSess->u16InputPort, (struct sockaddr_in6 *)&g_stAfInTx.stPeerSa))) { return AF_ERR_CLI_BAD_ARG; }
  dm_mutex_lock(&g_stAfInTx.stMtx);
  g_stAfInTx.u64Gen = pstSess->u64Gen; g_stAfInTx.u64TxSeq = 0ULL; g_stAfInTx.u64LastPingMs = 0ULL;
  g_stAfInTx.bPendingIdr = DM_FALSE; g_stAfInTx.u32PendingRelAll = 0u;
  memset(&g_stAfInTx.stCoal, 0, sizeof(g_stAfInTx.stCoal));
  memcpy(g_stAfInTx.au8SidBe, pstSess->au8SidBe, 8u); memcpy(g_stAfInTx.au8KeyI2M, pstSess->au8KeyInI2M, 32u); memcpy(g_stAfInTx.au8KeyM2I, pstSess->au8KeyCtlM2I, 32u);
  af_dp_txq_init(&g_stAfInTx.stTxq); af_dp_replay_init(&g_stAfInTx.stRxReplay); af_dp_rx_dedup_init(&g_stAfInTx.stRxDedup);
  atomic_store_explicit(&g_stAfInTx.bStopReq, DM_FALSE, memory_order_release);
  iRc = af__in_init_loop_locked(&g_stAfInTx);
  if (DM_SUCCESS == iRc) {
    g_stAfInTx.stUdp.data = &g_stAfInTx; g_stAfInTx.stWake.data = &g_stAfInTx; g_stAfInTx.stTick.data = &g_stAfInTx;
    memset(&stBind, 0, sizeof(stBind));
    if (AF_INET6 == g_stAfInTx.stPeerSa.ss_family) { (void)dm_ip6_addr("::", 0, (struct sockaddr_in6 *)&stBind); }
    else { (void)dm_ip4_addr("0.0.0.0", 0, (struct sockaddr_in *)&stBind); }
    (void)dm_udp_bind(&g_stAfInTx.stUdp, (const struct sockaddr *)&stBind, 0u);
    (void)dm_udp_recv_start(&g_stAfInTx.stUdp, af__in_on_alloc, af__in_on_recv);
    (void)dm_timer_start(&g_stAfInTx.stTick, af__in_on_tick, AF_CLI_IN_TICK_MS, AF_CLI_IN_TICK_MS);
    g_stAfInTx.bActive = DM_TRUE; g_stAfInTx.bLoopReady = DM_TRUE;
    iRc = dm_thread_create(&g_stAfInTx.stThread, af__in_thread_entry, &g_stAfInTx);
    if (DM_SUCCESS == iRc) { g_stAfInTx.bThreadRun = DM_TRUE; }
    else { g_stAfInTx.bActive = DM_FALSE; af__in_close_handles(&g_stAfInTx); (void)dm_run(&g_stAfInTx.stLoop, DM_RUN_DEFAULT); (void)dm_loop_close(&g_stAfInTx.stLoop); }
  }
  dm_mutex_unlock(&g_stAfInTx.stMtx);
  if (DM_SUCCESS == iRc) { (void)dm_async_send(&g_stAfInTx.stWake); }
  return iRc;
}

void af_cli_in_stop(void) {
  if (!g_stAfInTx.bMtxInit) { return; }
  if (g_stAfInTx.bActive) { af_cli_in_send_release_all(AF_CLI_IN_REL_DEFAULT); }
  if (g_stAfInTx.bThreadRun) {
    atomic_store_explicit(&g_stAfInTx.bStopReq, DM_TRUE, memory_order_release);
    (void)dm_async_send(&g_stAfInTx.stWake); (void)dm_thread_join(&g_stAfInTx.stThread);
    g_stAfInTx.bThreadRun = DM_FALSE;
  }
  dm_mutex_lock(&g_stAfInTx.stMtx);
  g_stAfInTx.bActive = DM_FALSE; g_stAfInTx.bLoopReady = DM_FALSE;
  dm_mem_zeroize(g_stAfInTx.au8SidBe, sizeof(g_stAfInTx.au8SidBe)); dm_mem_zeroize(g_stAfInTx.au8KeyI2M, sizeof(g_stAfInTx.au8KeyI2M));
  dm_mem_zeroize(g_stAfInTx.au8KeyM2I, sizeof(g_stAfInTx.au8KeyM2I)); dm_mem_zeroize(&g_stAfInTx.stTxq, sizeof(g_stAfInTx.stTxq));
  dm_mem_zeroize(&g_stAfInTx.stCoal, sizeof(g_stAfInTx.stCoal));
  dm_mutex_unlock(&g_stAfInTx.stMtx);
}

void af_cli_in_fini(void) {
  af_cli_in_stop();
  if (g_stAfInTx.bMtxInit) {
    dm_mutex_destroy(&g_stAfInTx.stMtx);
    g_stAfInTx.bMtxInit = DM_FALSE;
  }
}

void af_cli_in_send_release_all(dm_in uint32 u32Repeat) {
  uint32 u32Cnt = (0u == u32Repeat) ? AF_CLI_IN_REL_DEFAULT : u32Repeat;
  if (!g_stAfInTx.bMtxInit) { return; }
  dm_mutex_lock(&g_stAfInTx.stMtx);
  if (g_stAfInTx.bActive) { if (g_stAfInTx.u32PendingRelAll < u32Cnt) { g_stAfInTx.u32PendingRelAll = u32Cnt; } (void)dm_async_send(&g_stAfInTx.stWake); }
  dm_mutex_unlock(&g_stAfInTx.stMtx);
}
void af_cli_in_req_idr(void) {
  if (!g_stAfInTx.bMtxInit) { return; }
  dm_mutex_lock(&g_stAfInTx.stMtx);
  if (g_stAfInTx.bActive) { g_stAfInTx.bPendingIdr = DM_TRUE; (void)dm_async_send(&g_stAfInTx.stWake); }
  dm_mutex_unlock(&g_stAfInTx.stMtx);
}

int af_cli_in_send_text_chunks(dm_in const char *pcUtf8, dm_in uint32 u32Len) {
  uint32 u32Off = 0u;
  int iRc = af_cli_in_validate_text(pcUtf8, u32Len);
  if (DM_SUCCESS != iRc) {
    if (AF_ERR_CLI_CLIP_TOO_BIG == iRc) {
      af__in_push_banner("剪贴板文本超过 64 KB 单次同步上限，请分段粘贴",
                         "Clipboard text exceeds 64 KB single-sync limit — paste in parts", 3000u);
    }
    return iRc;
  }
  if ((!g_stAfInTx.bMtxInit) || (!g_stAfInTx.bActive)) { return AF_ERR_CLI_STATE; }
  while (u32Off < u32Len) {
    af_dp_ev_t stEv;
    uint32 u32Take = af_cli_in_utf8_chunk_len(pcUtf8 + u32Off, u32Len - u32Off, AF_DP_TEXT_MAX_BYTES);
    memset(&stEv, 0, sizeof(stEv)); stEv.kind = AF_EV_TEXT_COMMIT; stEv.u.text.utf8_len = (uint16)u32Take;
    memcpy(stEv.u.text.utf8, pcUtf8 + u32Off, (size_t)u32Take);
    dm_mutex_lock(&g_stAfInTx.stMtx);
    iRc = (!g_stAfInTx.bActive) ? AF_ERR_CLI_STATE : ((AF_DP_OK == af_dp_txq_push(&g_stAfInTx.stTxq, &stEv, NULL)) ? DM_SUCCESS : DM_BUSY);
    dm_mutex_unlock(&g_stAfInTx.stMtx);
    dm_mem_zeroize(&stEv, sizeof(stEv));
    if (DM_SUCCESS != iRc) { return iRc; }
    (void)dm_async_send(&g_stAfInTx.stWake);
    u32Off += u32Take;
  }
  return DM_SUCCESS;
}

int af_cli_in_push(dm_in const af_cli_in_ev_st *pstEv) {
  af_dp_ev_t stDp;
  bool_t bWake = DM_FALSE;
  int iRc = DM_SUCCESS;
  if (NULL == pstEv) { return AF_ERR_CLI_BAD_ARG; }
  if (0u != (pstEv->u8Flags & AF_IN_FLAG_RELEASE_ALL)) { af_cli_in_send_release_all(AF_CLI_IN_REL_DEFAULT); return DM_SUCCESS; }
  if (AF_EV_TEXT_COMMIT == pstEv->u8Kind) { return af_cli_in_send_text_chunks((const char *)pstEv->pu8Utf8, pstEv->u32Utf8Len); }
  if ((!g_stAfInTx.bMtxInit) || (!g_stAfInTx.bActive)) { return AF_ERR_CLI_STATE; }
  dm_mutex_lock(&g_stAfInTx.stMtx);
  if (!g_stAfInTx.bActive) { dm_mutex_unlock(&g_stAfInTx.stMtx); return AF_ERR_CLI_STATE; }
  if ((0 != pstEv->i32RelDx) || (0 != pstEv->i32RelDy) || (0 != pstEv->i32WheelX) || (0 != pstEv->i32WheelY)) {
    uint32 au32Cum[4] = {g_stAfInTx.stCoal.u32CumDx, g_stAfInTx.stCoal.u32CumDy, g_stAfInTx.stCoal.u32CumWx, g_stAfInTx.stCoal.u32CumWy};
    af_cli_in_coalesce_acc(au32Cum, pstEv);
    g_stAfInTx.stCoal.u32CumDx = au32Cum[0]; g_stAfInTx.stCoal.u32CumDy = au32Cum[1];
    g_stAfInTx.stCoal.u32CumWx = au32Cum[2]; g_stAfInTx.stCoal.u32CumWy = au32Cum[3];
    g_stAfInTx.stCoal.bDirtyRel = DM_TRUE;
  }
  if (AF_EV_MOUSE_ABS == pstEv->u8Kind) {
    if ((!isfinite(pstEv->fNx)) || (!isfinite(pstEv->fNy))) { iRc = AF_ERR_CLI_BAD_ARG; }
    else { g_stAfInTx.stCoal.fAbsNx = af_cli_in_clamp_norm(pstEv->fNx); g_stAfInTx.stCoal.fAbsNy = af_cli_in_clamp_norm(pstEv->fNy); g_stAfInTx.stCoal.bHasAbs = DM_TRUE; }
  } else if ((AF_EV_MOUSE_BTN == pstEv->u8Kind) || (AF_EV_KEY == pstEv->u8Kind)) {
    memset(&stDp, 0, sizeof(stDp)); stDp.kind = pstEv->u8Kind;
    if (AF_EV_MOUSE_BTN == pstEv->u8Kind) {
      stDp.u.btn.btn = pstEv->u8Btn; stDp.u.btn.down = pstEv->bDown ? 1u : 0u;
      stDp.u.btn.has_abs = (0u != (pstEv->u8Flags & AF_IN_FLAG_HAS_ABS)) ? 1u : 0u;
      stDp.u.btn.nx = af_cli_in_clamp_norm(pstEv->fNx); stDp.u.btn.ny = af_cli_in_clamp_norm(pstEv->fNy);
    } else { stDp.u.key.hid_usage = pstEv->u16HidUsage; stDp.u.key.down = pstEv->bDown ? 1u : 0u; }
    iRc = (AF_DP_OK == af_dp_txq_push(&g_stAfInTx.stTxq, &stDp, NULL)) ? DM_SUCCESS : DM_BUSY;
    bWake = (DM_SUCCESS == iRc) ? DM_TRUE : DM_FALSE;
  }
  dm_mutex_unlock(&g_stAfInTx.stMtx);
  if (bWake) { (void)dm_async_send(&g_stAfInTx.stWake); }
  return iRc;
}

static void af__clip_png_free(dm_io af__clip_png_job_st *pstJob) {
  if (NULL == pstJob) { return; }
  if (NULL != pstJob->pu8Png) { dm_free_tag(pstJob->pu8Png); }
  dm_mem_zeroize(pstJob, sizeof(*pstJob)); dm_free_tag(pstJob);
}
static void af__clip_png_http_work(dm_io void *pvArg) {
  af__clip_png_job_st *pstJob = (af__clip_png_job_st *)pvArg;
  af_cli_http_req_st stReq;
  af_cli_http_resp_st stResp;
  if (NULL == pstJob) { return; }
  memset(&stReq, 0, sizeof(stReq));
  stReq.pcMethod = "POST"; stReq.pcAddr = pstJob->acAddr; stReq.pcPath = "/clipboard/image";
  stReq.pcBearer = ('\0' != pstJob->acToken[0]) ? pstJob->acToken : NULL;
  stReq.pcContentType = "image/png"; stReq.pu8Body = pstJob->pu8Png; stReq.u32BodyLen = pstJob->u32Len;
  stReq.pcPinFp = ('\0' != pstJob->acPeerFp[0]) ? pstJob->acPeerFp : NULL;
  if (DM_SUCCESS == af_cli_http_req_raw(&stReq, &stResp)) { af_cli_http_resp_free(&stResp); }
  dm_mem_zeroize(pstJob->acToken, sizeof(pstJob->acToken));
}
static void af__clip_png_http_after(dm_io void *pvArg, dm_in int iStatus) { (void)iStatus; af__clip_png_free((af__clip_png_job_st *)pvArg); }
static void af__clip_png_db_work(dm_io void *pvArg) {
  af__clip_png_job_st *pstJob = (af__clip_png_job_st *)pvArg;
  if (NULL == pstJob) { return; }
  (void)af_cli_secret_get_token_on_db(pstJob->acDevId, pstJob->acToken, sizeof(pstJob->acToken));
}
static void af__clip_png_db_after(dm_io void *pvArg, dm_in int iStatus) {
  af__clip_png_job_st *pstJob = (af__clip_png_job_st *)pvArg;
  af_cli_sess_snap_st stSnap;
  af_cli_sess_snapshot(&stSnap);
  if ((NULL == pstJob) || (DM_SUCCESS != iStatus) || (pstJob->u64Gen != stSnap.u64Gen) ||
      (DM_SUCCESS != af_rt_pool_submit(AF_LANE_DEFAULT, af__clip_png_http_work, af__clip_png_http_after, pstJob))) { af__clip_png_free(pstJob); }
}

int af_client_push_input(dm_in const af_cli_in_ev_st *pstEv) { return af_cli_in_push(pstEv); }
int af_client_push_clip_text(dm_in const char *pcUtf8, dm_in uint32 u32Len) { return af_cli_in_send_text_chunks(pcUtf8, u32Len); }
void af_client_push_text_commit(dm_in const char *pcUtf8) {
  size_t uLen = 0u;
  if ((NULL == pcUtf8) || ('\0' == pcUtf8[0])) { return; }
  uLen = strlen(pcUtf8);
  if (uLen > AF_CLI_CLIP_TEXT_MAX) { uLen = AF_CLI_CLIP_TEXT_MAX; }
  (void)af_cli_in_send_text_chunks(pcUtf8, (uint32)uLen);
}
int af_client_push_clip_png(dm_in const uint8 *pu8Png, dm_in uint32 u32Len) {
  af__clip_png_job_st *pstJob = NULL;
  af_cli_sess_snap_st stSnap;
  af_cli_http_addr_st stAddr;
  int iRc = af_cli_in_validate_png(pu8Png, u32Len);
  if (DM_SUCCESS != iRc) {
    if (AF_ERR_CLI_CLIP_TOO_BIG == iRc) {
      af__in_push_banner("图片超过 10 MB 上限，请压缩后再试",
                         "Image exceeds 10 MB limit — compress and try again", 3000u);
    } else if (AF_ERR_CLI_CLIP_UNSUP == iRc) {
      af__in_push_banner("当前仅支持同步文字与 PNG 图片，暂不支持直接粘贴文件",
                         "Only plain text and PNG images are supported for clipboard sync", 3000u);
    }
    return iRc;
  }
  af_cli_sess_snapshot(&stSnap);
  if (((AF_CLI_ST_STREAMING != stSnap.eState) && (AF_CLI_ST_HUD_OPEN != stSnap.eState)) || ('\0' == stSnap.acPeerAddr[0])) { return AF_ERR_CLI_STATE; }
  pstJob = (af__clip_png_job_st *)dm_calloc_tag(1u, sizeof(*pstJob), AF_TAG_CLIENT_NET);
  if (NULL == pstJob) { return DM_ALLOC; }
  pstJob->pu8Png = (uint8 *)dm_malloc_tag(u32Len, AF_TAG_CLIENT_NET);
  if (NULL == pstJob->pu8Png) { af__clip_png_free(pstJob); return DM_ALLOC; }
  memcpy(pstJob->pu8Png, pu8Png, u32Len); pstJob->u32Len = u32Len; pstJob->u64Gen = stSnap.u64Gen;
  (void)snprintf(pstJob->acDevId, sizeof(pstJob->acDevId), "%s", stSnap.acDevId);
  (void)snprintf(pstJob->acPeerFp, sizeof(pstJob->acPeerFp), "%s", stSnap.acPeerFp);
  if ((stSnap.u16HttpPort > 0u) && (DM_SUCCESS == af_cli_http_parse_addr(stSnap.acPeerAddr, &stAddr))) {
    (void)snprintf(pstJob->acAddr, sizeof(pstJob->acAddr), stAddr.bIsIpv6 ? "[%s]:%u" : "%s:%u", stAddr.acHost, (unsigned)stSnap.u16HttpPort);
  } else { (void)snprintf(pstJob->acAddr, sizeof(pstJob->acAddr), "%s", stSnap.acPeerAddr); }
  if (DM_SUCCESS != af_rt_pool_submit(AF_LANE_DB, af__clip_png_db_work, af__clip_png_db_after, pstJob)) { af__clip_png_free(pstJob); return AF_ERR_CLI_STATE; }
  return DM_SUCCESS;
}
