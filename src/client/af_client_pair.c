/**
 * @file    af_client_pair.c
 * @brief   EC-JPAKE v2 客户端两步配对握手、HMAC-SHA256 双向确认、防自环与同指纹去重。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "cli_pair"

#include "af_client_internal.h"
#include <mbedtls/base64.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecjpake.h>
#include <mbedtls/entropy.h>
#include <mbedtls/md.h>
#include <mbedtls/ssl.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define AF_PAIR_CODE_LEN   6u
#define AF_PAIR_JPAKE_MAX  512u
#define AF_PAIR_B64_MAX    768u
#define AF_PAIR_SECRET_LEN 32u
#define AF_PAIR_CONN_MS    5000u
#define AF_PAIR_READ_MS    10000u

typedef struct af__pair_ctx {
  mbedtls_ecjpake_context stJpake;
  mbedtls_entropy_context stEnt;
  mbedtls_ctr_drbg_context stDrbg;
  uint8 au8ExpectedS[AF_PAIR_SECRET_LEN];
  bool_t bInited;
} af__pair_ctx_st;

typedef struct af__pair_s1_out {
  char acPairId[65], acPeerFp[AF_CLI_FP_HEX_LEN + 1u];
  uint8 au8PeerFp[32], au8SR1[AF_PAIR_JPAKE_MAX], au8SR2[AF_PAIR_JPAKE_MAX];
  size_t uSR1Len, uSR2Len;
} af__pair_s1_out_st;

typedef struct af__pair_s2_out {
  char acDevId[AF_CLI_ID_MAX];
  char acToken[AF_CLI_TOKEN_MAX];
} af__pair_s2_out_st;

static void af__cp(dm_out char *pcD, dm_in size_t uC, dm_in const char *pcS) {
  if ((NULL != pcD) && (uC > 0u)) { (void)snprintf(pcD, uC, "%s", (NULL != pcS) ? pcS : ""); }
}
static void af__set_err(dm_out char *pcE, dm_in size_t uC, dm_in const char *pcCode) {
  af__cp(pcE, uC, (NULL != pcCode) ? pcCode : "internal");
}

static bool_t af__is_valid_code6(dm_in const char *pcCode) {
  size_t i = 0u;
  if (NULL == pcCode) { return DM_FALSE; }
  for (i = 0u; i < AF_PAIR_CODE_LEN; i++) {
    if ((pcCode[i] < '0') || (pcCode[i] > '9')) { return DM_FALSE; }
  }
  return ('\0' == pcCode[AF_PAIR_CODE_LEN]) ? DM_TRUE : DM_FALSE;
}

static int af__hex_nib(dm_in char cCh) {
  if ((cCh >= '0') && (cCh <= '9')) { return (int)(cCh - '0'); }
  if ((cCh >= 'a') && (cCh <= 'f')) { return 10 + (int)(cCh - 'a'); }
  if ((cCh >= 'A') && (cCh <= 'F')) { return 10 + (int)(cCh - 'A'); }
  return -1;
}

static bool_t af__hex_to_32(dm_in const char *pcHex, dm_out uint8 au8Out[32]) {
  size_t i = 0u;
  if ((NULL == pcHex) || (NULL == au8Out)) { return DM_FALSE; }
  for (i = 0u; i < 32u; i++) {
    int iHi = af__hex_nib(pcHex[i * 2u]), iLo = af__hex_nib(pcHex[(i * 2u) + 1u]);
    if ((iHi < 0) || (iLo < 0)) { dm_mem_zeroize(au8Out, 32u); return DM_FALSE; }
    au8Out[i] = (uint8)(((uint32)iHi << 4u) | (uint32)iLo);
  }
  return ('\0' == pcHex[64u]) ? DM_TRUE : DM_FALSE;
}

static int af__hmac_confirm(dm_in const uint8 *pu8Key, dm_in size_t uKeyLen, dm_in const char *pcRole,
                            dm_in const uint8 au8Fp[32], dm_out uint8 au8Out[32]) {
  const mbedtls_md_info_t *pstMd = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  uint8 au8Msg[38];
  int iRc = DM_FAILD;
  if ((NULL == pstMd) || (NULL == pcRole) || (6u != strlen(pcRole))) { return DM_FAILD; }
  memcpy(au8Msg, pcRole, 6u);
  memcpy(au8Msg + 6u, au8Fp, 32u);
  if (0 == mbedtls_md_hmac(pstMd, pu8Key, uKeyLen, au8Msg, sizeof(au8Msg), au8Out)) { iRc = DM_SUCCESS; }
  dm_mem_zeroize(au8Msg, sizeof(au8Msg));
  return iRc;
}

static void af__pair_ctx_fini(dm_io af__pair_ctx_st *pstC) {
  if ((NULL == pstC) || (!pstC->bInited)) { return; }
  mbedtls_ecjpake_free(&pstC->stJpake); mbedtls_ctr_drbg_free(&pstC->stDrbg);
  mbedtls_entropy_free(&pstC->stEnt); dm_mem_zeroize(pstC, sizeof(*pstC));
}

static int af__pair_ctx_init(dm_out af__pair_ctx_st *pstC, dm_in const char *pcCode) {
  static const unsigned char s_aucPers[] = "af_cli_pair_v2";
  memset(pstC, 0, sizeof(*pstC));
  (void)psa_crypto_init();
  mbedtls_ecjpake_init(&pstC->stJpake); mbedtls_entropy_init(&pstC->stEnt);
  mbedtls_ctr_drbg_init(&pstC->stDrbg); pstC->bInited = DM_TRUE;
  if (0 != mbedtls_ctr_drbg_seed(&pstC->stDrbg, mbedtls_entropy_func, &pstC->stEnt, s_aucPers, sizeof(s_aucPers) - 1u)) {
    af__pair_ctx_fini(pstC); return DM_FAILD;
  }
  if (0 != mbedtls_ecjpake_setup(&pstC->stJpake, MBEDTLS_ECJPAKE_CLIENT, MBEDTLS_MD_SHA256,
                                 MBEDTLS_ECP_DP_SECP256R1, (const unsigned char *)pcCode, AF_PAIR_CODE_LEN)) {
    af__pair_ctx_fini(pstC); return AF_ERR_CLI_BAD_ARG;
  }
  return DM_SUCCESS;
}

static int af__code_to_err(dm_in const char *pcCode) {
  if (0 == strcmp(pcCode, "wrong_code")) { return AF_ERR_CLI_WRONG_CODE; }
  if (0 == strcmp(pcCode, "pairing_closed")) { return AF_ERR_CLI_PAIR_CLOSED; }
  if (0 == strcmp(pcCode, "locked")) { return AF_ERR_CLI_LOCKED; }
  if (0 == strcmp(pcCode, "upgrade_required")) { return AF_ERR_CLI_UNSUPPORTED; }
  return AF_ERR_CLI_BAD_ARG;
}

static int af__map_http_err(dm_in int iHttpRc, dm_in const af_cli_http_resp_st *pstResp,
                            dm_out char *pcErr, dm_in size_t uCap) {
  yyjson_doc *pstD = NULL;
  const char *pcC = NULL;
  if (AF_ERR_CLI_MITM == iHttpRc) { af__set_err(pcErr, uCap, "mitm"); return AF_ERR_CLI_MITM; }
  if (AF_ERR_CLI_TIMEOUT == iHttpRc) { af__set_err(pcErr, uCap, "timeout"); return AF_ERR_CLI_TIMEOUT; }
  if (DM_SUCCESS != iHttpRc) { af__set_err(pcErr, uCap, "offline"); return AF_ERR_CLI_OFFLINE; }
  if ((NULL != pstResp->pu8Body) && (pstResp->u32BodyLen > 0u)) {
    pstD = af_json_read((const char *)pstResp->pu8Body, pstResp->u32BodyLen, 65536u, NULL);
    if ((NULL != pstD) && yyjson_is_obj(yyjson_doc_get_root(pstD))) {
      pcC = yyjson_get_str(yyjson_obj_get(yyjson_doc_get_root(pstD), "code"));
    }
  }
  if ((NULL != pcC) && ('\0' != pcC[0])) {
    int iOut = af__code_to_err(pcC);
    af__set_err(pcErr, uCap, pcC);
    if (NULL != pstD) { yyjson_doc_free(pstD); }
    return iOut;
  }
  if (NULL != pstD) { yyjson_doc_free(pstD); }
  if (403u == pstResp->u32Status) { af__set_err(pcErr, uCap, "wrong_code"); return AF_ERR_CLI_WRONG_CODE; }
  if (429u == pstResp->u32Status) { af__set_err(pcErr, uCap, "locked"); return AF_ERR_CLI_LOCKED; }
  af__set_err(pcErr, uCap, (426u == pstResp->u32Status) ? "upgrade_required" : "bad_request");
  return (426u == pstResp->u32Status) ? AF_ERR_CLI_UNSUPPORTED : AF_ERR_CLI_BAD_ARG;
}

static int af__parse_start_resp(dm_in const af_cli_http_resp_st *pstResp,
                                dm_out af__pair_s1_out_st *pstOut) {
  yyjson_doc *pstD = af_json_read_sensitive((const char *)pstResp->pu8Body, pstResp->u32BodyLen, 65536u, NULL);
  yyjson_val *pstR = (NULL != pstD) ? yyjson_doc_get_root(pstD) : NULL;
  const char *pcPid = yyjson_is_obj(pstR) ? yyjson_get_str(yyjson_obj_get(pstR, "pair_id")) : NULL;
  const char *pcSR1 = yyjson_is_obj(pstR) ? yyjson_get_str(yyjson_obj_get(pstR, "s_r1")) : NULL;
  const char *pcSR2 = yyjson_is_obj(pstR) ? yyjson_get_str(yyjson_obj_get(pstR, "s_r2")) : NULL;
  int iRc = DM_INVALID;
  if ((NULL != pcPid) && ('\0' != pcPid[0]) && (NULL != pcSR1) && (NULL != pcSR2) &&
      (0 == mbedtls_base64_decode(pstOut->au8SR1, sizeof(pstOut->au8SR1), &pstOut->uSR1Len,
                                  (const unsigned char *)pcSR1, strlen(pcSR1))) && (pstOut->uSR1Len > 0u) &&
      (0 == mbedtls_base64_decode(pstOut->au8SR2, sizeof(pstOut->au8SR2), &pstOut->uSR2Len,
                                  (const unsigned char *)pcSR2, strlen(pcSR2))) && (pstOut->uSR2Len > 0u)) {
    af__cp(pstOut->acPairId, sizeof(pstOut->acPairId), pcPid);
    iRc = DM_SUCCESS;
  }
  if (NULL != pstD) { yyjson_doc_free(pstD); }
  return iRc;
}

static int af__pair_step1(dm_io af__pair_ctx_st *pstC, dm_in const char *pcAddr,
                          dm_out af__pair_s1_out_st *pstOut, dm_out char *pcErr, dm_in size_t uCap) {
  uint8 au8CR1[AF_PAIR_JPAKE_MAX]; char acCR1B64[AF_PAIR_B64_MAX];
  size_t uCR1Len = 0u, uB64Len = 0u, uBodyLen = 0u;
  char *pcBody = NULL; af_cli_http_req_st stReq; af_cli_http_resp_st stResp;
  const char *pcNm = ('\0' != g_stAfCli.acDeviceName[0]) ? g_stAfCli.acDeviceName : "Afar";
  int iRc = DM_FAILD;

  memset(pstOut, 0, sizeof(*pstOut)); memset(&stResp, 0, sizeof(stResp));
  if ((0 == mbedtls_ecjpake_write_round_one(&pstC->stJpake, au8CR1, sizeof(au8CR1), &uCR1Len,
                                            mbedtls_ctr_drbg_random, &pstC->stDrbg)) &&
      (0 == mbedtls_base64_encode((unsigned char *)acCR1B64, sizeof(acCR1B64), &uB64Len, au8CR1, uCR1Len))) {
    yyjson_mut_doc *pstD = yyjson_mut_doc_new(af_json_alc_sensitive());
    if (NULL != pstD) {
      yyjson_mut_val *pstR = yyjson_mut_obj(pstD); yyjson_mut_doc_set_root(pstD, pstR);
      (void)yyjson_mut_obj_add_int(pstD, pstR, "v", 2);
      (void)yyjson_mut_obj_add_str(pstD, pstR, "device_name", pcNm);
      (void)yyjson_mut_obj_add_str(pstD, pstR, "c_r1", acCR1B64);
      pcBody = af_json_write_mut_sensitive(pstD, &uBodyLen); yyjson_mut_doc_free(pstD);
    }
  }
  dm_mem_zeroize(au8CR1, sizeof(au8CR1)); dm_mem_zeroize(acCR1B64, sizeof(acCR1B64));
  if (NULL == pcBody) { af__set_err(pcErr, uCap, "internal"); return DM_ALLOC; }
  memset(&stReq, 0, sizeof(stReq));
  stReq.pcMethod = "POST"; stReq.pcAddr = pcAddr; stReq.pcPath = "/pair/start";
  stReq.pu8Body = (const uint8 *)pcBody; stReq.u32BodyLen = (uint32)uBodyLen;
  stReq.bCaptureFp = DM_TRUE; stReq.bSensitiveResp = DM_TRUE;
  stReq.u32ConnMs = AF_PAIR_CONN_MS; stReq.u32ReadMs = AF_PAIR_READ_MS;
  iRc = af_cli_http_req(&stReq, &stResp); af_json_free_str_sensitive(pcBody);
  if ((DM_SUCCESS != iRc) || (200u != stResp.u32Status)) {
    iRc = af__map_http_err(iRc, &stResp, pcErr, uCap); af_cli_http_resp_free(&stResp); return iRc;
  }
  if (af_cli_is_self_fp(stResp.acPeerFp)) {
    af_cli_http_resp_free(&stResp); af__set_err(pcErr, uCap, "self_loop"); return AF_ERR_CLI_SELF_LOOP;
  }
  af__cp(pstOut->acPeerFp, sizeof(pstOut->acPeerFp), stResp.acPeerFp);
  if ((!af__hex_to_32(pstOut->acPeerFp, pstOut->au8PeerFp)) || (DM_SUCCESS != af__parse_start_resp(&stResp, pstOut))) {
    af_cli_http_resp_free(&stResp); af__set_err(pcErr, uCap, "internal"); return DM_INVALID;
  }
  af_cli_http_resp_free(&stResp);
  return DM_SUCCESS;
}

static char *af__build_finish_body(dm_io af__pair_ctx_st *pstC, dm_in const af__pair_s1_out_st *pstS1,
                                   dm_out size_t *puBodyLen) {
  uint8 au8CR2[AF_PAIR_JPAKE_MAX], au8Sec[64], au8CConf[32];
  char acCR2B64[AF_PAIR_B64_MAX], acCConfB64[64];
  size_t uCR2Len = 0u, uSecLen = 0u, uB64Len = 0u;
  char *pcBody = NULL;

  *puBodyLen = 0u;
  if ((0 == mbedtls_ecjpake_read_round_one(&pstC->stJpake, pstS1->au8SR1, pstS1->uSR1Len)) &&
      (0 == mbedtls_ecjpake_read_round_two(&pstC->stJpake, pstS1->au8SR2, pstS1->uSR2Len)) &&
      (0 == mbedtls_ecjpake_write_round_two(&pstC->stJpake, au8CR2, sizeof(au8CR2), &uCR2Len, mbedtls_ctr_drbg_random, &pstC->stDrbg)) &&
      (0 == mbedtls_ecjpake_derive_secret(&pstC->stJpake, au8Sec, sizeof(au8Sec), &uSecLen, mbedtls_ctr_drbg_random, &pstC->stDrbg)) &&
      (AF_PAIR_SECRET_LEN == uSecLen) &&
      (DM_SUCCESS == af__hmac_confirm(au8Sec, uSecLen, "client", pstS1->au8PeerFp, au8CConf)) &&
      (DM_SUCCESS == af__hmac_confirm(au8Sec, uSecLen, "server", pstS1->au8PeerFp, pstC->au8ExpectedS)) &&
      (0 == mbedtls_base64_encode((unsigned char *)acCR2B64, sizeof(acCR2B64), &uB64Len, au8CR2, uCR2Len)) &&
      (0 == mbedtls_base64_encode((unsigned char *)acCConfB64, sizeof(acCConfB64), &uB64Len, au8CConf, 32u))) {
    yyjson_mut_doc *pstD = yyjson_mut_doc_new(af_json_alc_sensitive());
    if (NULL != pstD) {
      yyjson_mut_val *pstR = yyjson_mut_obj(pstD); yyjson_mut_doc_set_root(pstD, pstR);
      (void)yyjson_mut_obj_add_str(pstD, pstR, "pair_id", pstS1->acPairId);
      (void)yyjson_mut_obj_add_str(pstD, pstR, "c_r2", acCR2B64);
      (void)yyjson_mut_obj_add_str(pstD, pstR, "c_confirm", acCConfB64);
      pcBody = af_json_write_mut_sensitive(pstD, puBodyLen); yyjson_mut_doc_free(pstD);
    }
  }
  dm_mem_zeroize(au8CR2, sizeof(au8CR2)); dm_mem_zeroize(au8Sec, sizeof(au8Sec));
  dm_mem_zeroize(au8CConf, sizeof(au8CConf)); dm_mem_zeroize(acCR2B64, sizeof(acCR2B64));
  dm_mem_zeroize(acCConfB64, sizeof(acCConfB64));
  return pcBody;
}

static int af__pair_step2(dm_io af__pair_ctx_st *pstC, dm_in const char *pcAddr,
                          dm_in const af__pair_s1_out_st *pstS1, dm_out af__pair_s2_out_st *pstOut,
                          dm_out char *pcErr, dm_in size_t uCap) {
  size_t uBodyLen = 0u, uSConfLen = 0u;
  char *pcBody = af__build_finish_body(pstC, pstS1, &uBodyLen);
  af_cli_http_req_st stReq; af_cli_http_resp_st stResp;
  yyjson_doc *pstD = NULL; uint8 au8SConf[32]; int iRc = AF_ERR_CLI_MITM;

  memset(pstOut, 0, sizeof(*pstOut)); memset(&stResp, 0, sizeof(stResp));
  if (NULL == pcBody) { af__set_err(pcErr, uCap, "wrong_code"); return AF_ERR_CLI_WRONG_CODE; }
  memset(&stReq, 0, sizeof(stReq));
  stReq.pcMethod = "POST"; stReq.pcAddr = pcAddr; stReq.pcPath = "/pair/finish";
  stReq.pu8Body = (const uint8 *)pcBody; stReq.u32BodyLen = (uint32)uBodyLen;
  stReq.pcPinFp = pstS1->acPeerFp; stReq.bSensitiveResp = DM_TRUE;
  stReq.u32ConnMs = AF_PAIR_CONN_MS; stReq.u32ReadMs = AF_PAIR_READ_MS;
  iRc = af_cli_http_req(&stReq, &stResp); af_json_free_str_sensitive(pcBody);
  if ((DM_SUCCESS != iRc) || (200u != stResp.u32Status)) {
    iRc = af__map_http_err(iRc, &stResp, pcErr, uCap); af_cli_http_resp_free(&stResp); return iRc;
  }
  pstD = af_json_read_sensitive((const char *)stResp.pu8Body, stResp.u32BodyLen, 65536u, NULL);
  af_cli_http_resp_free(&stResp); iRc = AF_ERR_CLI_MITM;
  if ((NULL != pstD) && yyjson_is_obj(yyjson_doc_get_root(pstD))) {
    yyjson_val *pstR = yyjson_doc_get_root(pstD);
    const char *pcId = yyjson_get_str(yyjson_obj_get(pstR, "device_id"));
    const char *pcTok = yyjson_get_str(yyjson_obj_get(pstR, "token"));
    const char *pcSC = yyjson_get_str(yyjson_obj_get(pstR, "s_confirm"));
    if ((NULL != pcId) && ('\0' != pcId[0]) && (NULL != pcTok) && ('\0' != pcTok[0]) && (NULL != pcSC) &&
        (0 == mbedtls_base64_decode(au8SConf, 32u, &uSConfLen, (const unsigned char *)pcSC, strlen(pcSC))) &&
        (32u == uSConfLen) && dm_crypto_const_eq(pstC->au8ExpectedS, au8SConf, 32u)) {
      af__cp(pstOut->acDevId, sizeof(pstOut->acDevId), pcId);
      af__cp(pstOut->acToken, sizeof(pstOut->acToken), pcTok);
      iRc = DM_SUCCESS;
    }
    dm_mem_zeroize(au8SConf, sizeof(au8SConf));
  }
  if (NULL != pstD) { yyjson_doc_free(pstD); }
  if (DM_SUCCESS != iRc) { af__set_err(pcErr, uCap, "mitm"); }
  return iRc;
}

int af_cli_pair_cleanup_stale(dm_in const char *pcFp, dm_in const char *pcKeepId) {
  af_cli_dev_st *pastDevs = NULL; uint32 u32Cnt = 0u, i = 0u;
  if ((NULL == pcFp) || (AF_CLI_FP_HEX_LEN != strlen(pcFp))) { return AF_ERR_CLI_BAD_ARG; }
  pastDevs = (af_cli_dev_st *)dm_calloc_tag(AF_CLI_MAX_DEVS, sizeof(*pastDevs), AF_TAG_CLIENT_CORE);
  if (NULL == pastDevs) { return DM_ALLOC; }
  u32Cnt = af_cli_store_snapshot(pastDevs, AF_CLI_MAX_DEVS);
  for (i = 0u; i < u32Cnt; i++) {
    bool_t bKeep = ((NULL != pcKeepId) && (0 == strcmp(pastDevs[i].acId, pcKeepId))) ? DM_TRUE : DM_FALSE;
    if (bKeep || ('\0' == pastDevs[i].acFp[0])) { continue; }
    if (dm_crypto_const_eq(pastDevs[i].acFp, pcFp, AF_CLI_FP_HEX_LEN)) {
      af_cli_secret_del_dev(pastDevs[i].acId);
      (void)af_cli_store_remove(pastDevs[i].acId, NULL);
    }
  }
  dm_mem_zeroize(pastDevs, AF_CLI_MAX_DEVS * sizeof(*pastDevs)); dm_free_tag(pastDevs);
  return DM_SUCCESS;
}

static int af__commit_paired(dm_in const char *pcAddr, dm_in const char *pcFp,
                             dm_in const af__pair_s2_out_st *pstS2, dm_out af_cli_dev_st *pstOut,
                             dm_out char *pcErr, dm_in size_t uCap) {
  af_cli_dev_st stOld, stNew; af_cli_http_req_st stReq; af_cli_http_resp_st stResp;
  uint64 u64Now = dm_hrtime() / 1000000ULL; int iRc = DM_SUCCESS;
  bool_t bCap444 = DM_FALSE;
  if (NULL == g_stAfCli.stOps.pfSecretSet) { af__set_err(pcErr, uCap, "keyring_unavailable"); return AF_ERR_CLI_KEYRING_UNAVAIL; }
  iRc = af_cli_secret_set_token(pstS2->acDevId, pstS2->acToken);
  if (DM_SUCCESS != iRc) { af__set_err(pcErr, uCap, "keyring_unavailable"); return AF_ERR_CLI_KEYRING_UNAVAIL; }
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_lock(&g_stAfCli.stStoreMtx); }
  bCap444 = g_stAfCli.stCaps.bCodec444;
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_unlock(&g_stAfCli.stStoreMtx); }
  memset(&stNew, 0, sizeof(stNew));
  af__cp(stNew.acId, sizeof(stNew.acId), pstS2->acDevId); af__cp(stNew.acName, sizeof(stNew.acName), "Computer");
  af__cp(stNew.acFp, sizeof(stNew.acFp), pcFp); af__cp(stNew.aacAddrs[0], sizeof(stNew.aacAddrs[0]), pcAddr);
  stNew.u32AddrCnt = 1u; af__cp(stNew.acLastAddr, sizeof(stNew.acLastAddr), pcAddr);
  af__cp(stNew.acMode, sizeof(stNew.acMode), "daily");
  stNew.bChroma444 = bCap444; af__cp(stNew.acChroma444Src, sizeof(stNew.acChroma444Src), "auto");
  stNew.bAudioDown = DM_FALSE; stNew.bMicEnabled = DM_TRUE;
  stNew.bSupportsDirect = DM_TRUE; stNew.bDirectCapSet = DM_TRUE;
  stNew.u64PairedAtMs = u64Now; stNew.u64LastUsedMs = u64Now;
  af__cp(stNew.acLastState, sizeof(stNew.acLastState), "online");
  if (DM_SUCCESS == af_cli_store_find_by_fp(pcFp, &stOld)) {
    if ('\0' != stOld.acName[0]) { af__cp(stNew.acName, sizeof(stNew.acName), stOld.acName); }
    if ('\0' != stOld.acHostOs[0]) { af__cp(stNew.acHostOs, sizeof(stNew.acHostOs), stOld.acHostOs); }
    stNew.bChroma444 = stOld.bChroma444;
    if ('\0' != stOld.acChroma444Src[0]) { af__cp(stNew.acChroma444Src, sizeof(stNew.acChroma444Src), stOld.acChroma444Src); }
    stNew.bMicEnabled = stOld.bMicEnabled;
    stNew.bAudioDown = stOld.bAudioDown; stNew.bFileVault = stOld.bFileVault;
  }
  memset(&stReq, 0, sizeof(stReq)); memset(&stResp, 0, sizeof(stResp));
  stReq.pcMethod = "GET"; stReq.pcAddr = pcAddr; stReq.pcPath = "/status";
  stReq.pcBearer = pstS2->acToken; stReq.pcPinFp = pcFp; stReq.u32ConnMs = 2000u; stReq.u32ReadMs = 2000u;
  if ((DM_SUCCESS == af_cli_http_req(&stReq, &stResp)) && (200u == stResp.u32Status) && (NULL != stResp.pu8Body)) {
    yyjson_doc *pstD = af_json_read((const char *)stResp.pu8Body, stResp.u32BodyLen, 65536u, NULL);
    yyjson_val *pstR = (NULL != pstD) ? yyjson_doc_get_root(pstD) : NULL;
    if (yyjson_is_obj(pstR)) {
      const char *pcNm = yyjson_get_str(yyjson_obj_get(pstR, "name")), *pcOs = yyjson_get_str(yyjson_obj_get(pstR, "host_os"));
      if ((NULL != pcNm) && ('\0' != pcNm[0])) { af__cp(stNew.acName, sizeof(stNew.acName), pcNm); }
      if ((NULL != pcOs) && ('\0' != pcOs[0])) { af__cp(stNew.acHostOs, sizeof(stNew.acHostOs), pcOs); }
      stNew.bFileVault = yyjson_get_bool(yyjson_obj_get(pstR, "filevault")) ? DM_TRUE : DM_FALSE;
      af_cli_store_apply_status(&stNew, pstR);
    }
    if (NULL != pstD) { yyjson_doc_free(pstD); }
  }
  af_cli_http_resp_free(&stResp);
  (void)af_cli_pair_cleanup_stale(pcFp, stNew.acId);
  iRc = af_cli_store_upsert(&stNew, NULL);
  if (DM_SUCCESS != iRc) { af__set_err(pcErr, uCap, "internal"); return iRc; }
  (void)af_cli_store_save_async(); *pstOut = stNew;
  return DM_SUCCESS;
}

int af_cli_pair_exec(dm_in const char *pcAddr, dm_in const char *pcCode,
                     dm_out af_cli_dev_st *pstOutDev, dm_out char *pcErrCode, dm_in size_t uErrCap) {
  af_cli_http_addr_st stAddr; char acNorm[AF_CLI_ADDR_MAX];
  af__pair_ctx_st stCtx; af__pair_s1_out_st stS1; af__pair_s2_out_st stS2; int iRc = DM_SUCCESS;
  if ((NULL != pcErrCode) && (uErrCap > 0u)) { pcErrCode[0] = '\0'; }
  if ((NULL == pcAddr) || (NULL == pcCode) || (NULL == pstOutDev) || (!af__is_valid_code6(pcCode)) ||
      (DM_SUCCESS != af_cli_http_parse_addr(pcAddr, &stAddr))) {
    af__set_err(pcErrCode, uErrCap, "bad_request"); return AF_ERR_CLI_BAD_ARG;
  }
  if (stAddr.bIsLoopback || af_cli_is_loopback_host(pcAddr)) {
    af__set_err(pcErrCode, uErrCap, "self_loop"); return AF_ERR_CLI_SELF_LOOP;
  }
  (void)af_cli_store_refresh_self_fp(NULL, 0u);
  (void)snprintf(acNorm, sizeof(acNorm), stAddr.bIsIpv6 ? "[%s]:%u" : "%s:%u", stAddr.acHost, (unsigned)stAddr.u16Port);
  memset(&stCtx, 0, sizeof(stCtx)); memset(&stS1, 0, sizeof(stS1)); memset(&stS2, 0, sizeof(stS2));
  iRc = af__pair_ctx_init(&stCtx, pcCode);
  if (DM_SUCCESS == iRc) { iRc = af__pair_step1(&stCtx, acNorm, &stS1, pcErrCode, uErrCap); }
  if (DM_SUCCESS == iRc) { iRc = af__pair_step2(&stCtx, acNorm, &stS1, &stS2, pcErrCode, uErrCap); }
  if (DM_SUCCESS == iRc) { iRc = af__commit_paired(acNorm, stS1.acPeerFp, &stS2, pstOutDev, pcErrCode, uErrCap); }
  af__pair_ctx_fini(&stCtx); dm_mem_zeroize(&stS1, sizeof(stS1)); dm_mem_zeroize(&stS2, sizeof(stS2));
  return iRc;
}
