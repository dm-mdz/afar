/**
 * @file    af_client_direct.c
 * @brief   libaf_client 生命周期、单真源直连状态机、HKDF-SHA256 5 密钥派生与 DFX 诊断。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "cli_direct"

#include "af_client_internal.h"
#include <mbedtls/base64.h>
#include <stdio.h>
#include <string.h>

#define AF_CLI_TICK_MS         500u
#define AF_CLI_CONN_TIMEOUT_MS 10000u
#define AF_CLI_HUD_AUTO_MS     8000u
#define AF_CLI_HB_LOST_MS      3000u
#define AF_CLI_RECONN_MAX      2u

typedef enum af__plat_ev_kind {
  AF_CLI_PEV_ESCAPE = 1, AF_CLI_PEV_WIN_CLOSED = 2, AF_CLI_PEV_DEC_444 = 3,
  AF_CLI_PEV_FIRST_FRAME = 4, AF_CLI_PEV_HUD_SYNC = 5, AF_CLI_PEV_PEER_BYE = 6,
  AF_CLI_PEV_POWER_SLEEP = 7, AF_CLI_PEV_POWER_WAKE = 8, AF_CLI_PEV_AUD_CTL_STATUS = 9,
  AF_CLI_PEV_AUD_DEV_LOST = 10
} af__plat_ev_kind_et;
typedef struct af__plat_ev_msg { af__plat_ev_kind_et eKind; uint64 u64Gen; uint8 u8P0, u8P1, u8P2; } af__plat_ev_msg_st;
typedef struct af__dir_start_job {
  uint64 u64Gen, u64ReqId; af_cli_dev_st stDev;
  char acScale[16], acErrCode[32], acErrMsg[128];
  uint32 u32ScrW, u32ScrH; uint16 u16Fps;
  bool_t bChroma444, bAudioDown, bMicOn, bTakeover;
  bool_t bHasPerm, bPermSc, bPermAx;
  int iRc; af_cli_sess_st stSess;
} af__dir_start_job_st;
typedef struct af__dir_stop_job { char acDevId[AF_CLI_ID_MAX], acPeerAddr[AF_CLI_ADDR_MAX], acPeerFp[AF_CLI_FP_HEX_LEN + 1u]; } af__dir_stop_job_st;
typedef struct af__dir_rt {
  dm_thread_t stCoreTid; bool_t bCoreTidValid, bHudPopoverOpen;
  uint64 u64HudOpenMs, u64LastVidPkts, u64LastDecFrames, u64LastFpsMs, u64SeenHbSeq;
  dm_diag_u64_st stHbTouchSeq;
  dm_diag_u64_st stHbTouchMs;
} af__dir_rt_st;
static af__dir_rt_st g_stDirRt;
static uint64 af__now_ms(void) { return dm_hrtime() / 1000000ULL; }
static void af__cp(dm_out char *pcD, dm_in size_t uC, dm_in const char *pcS) {
  if ((NULL != pcD) && (uC > 0u)) { (void)snprintf(pcD, uC, "%s", (NULL != pcS) ? pcS : ""); }
}
static const char *af__state_name(dm_in af_cli_state_et eSt) {
  static const char *const kN[6] = {"IDLE", "CONNECTING", "STREAMING", "HUD_OPEN", "RECONNECTING", "STOPPING"};
  return (((int)eSt >= 0) && ((int)eSt < 6)) ? kN[(int)eSt] : "UNKNOWN";
}
static const char *af__end_reason_name(dm_in af_cli_end_reason_et eR) {
  static const char *const kN[7] = {"user_exit", "prodraw", "switch_dev", "net_lost", "sec_fail", "error", "fallback_420"};
  return (((int)eR >= 0) && ((int)eR < 7)) ? kN[(int)eR] : "unknown";
}
static bool_t af__is_core_thread(void) {
  dm_thread_t stSelf;
  if ((NULL == af_rt_loop()) || (!g_stDirRt.bCoreTidValid)) { return DM_TRUE; }
  stSelf = dm_thread_self();
  return (0 != dm_thread_equal(&stSelf, &g_stDirRt.stCoreTid)) ? DM_TRUE : DM_FALSE;
}
static void af__reply_doc(dm_in uint64 u64ReqId, dm_io yyjson_mut_doc *pstD) {
  char *pcJ = af_json_write_mut(pstD, NULL);
  yyjson_mut_doc_free(pstD);
  if (NULL != g_stAfCli.stOps.pfCmdReply) {
    g_stAfCli.stOps.pfCmdReply(u64ReqId, (NULL != pcJ) ? pcJ : "{\"ok\":false,\"err\":{\"code\":\"internal\"}}");
  }
  if (NULL != pcJ) { af_json_free_str(pcJ); }
}
static void af__reply_err_ex(dm_in uint64 u64ReqId, dm_in const char *pcCode, dm_in const char *pcMsg,
                             dm_in bool_t bHasPerm, dm_in bool_t bPermSc, dm_in bool_t bPermAx) {
  yyjson_mut_doc *pstD = NULL;
  yyjson_mut_val *pstR = NULL, *pstE = NULL;
  if ((0u == u64ReqId) || (NULL == g_stAfCli.stOps.pfCmdReply)) { return; }
  pstD = yyjson_mut_doc_new(af_json_alc());
  if (NULL == pstD) { g_stAfCli.stOps.pfCmdReply(u64ReqId, "{\"ok\":false,\"err\":{\"code\":\"internal\"}}"); return; }
  pstR = yyjson_mut_obj(pstD); pstE = yyjson_mut_obj(pstD);
  yyjson_mut_doc_set_root(pstD, pstR);
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "ok", false);
  (void)yyjson_mut_obj_add_str(pstD, pstE, "code", (NULL != pcCode) ? pcCode : "internal");
  (void)yyjson_mut_obj_add_str(pstD, pstE, "message", (NULL != pcMsg) ? pcMsg : "operation failed");
  if (bHasPerm) {
    (void)yyjson_mut_obj_add_bool(pstD, pstE, "perm_sc", bPermSc ? true : false);
    (void)yyjson_mut_obj_add_bool(pstD, pstE, "perm_ax", bPermAx ? true : false);
  }
  (void)yyjson_mut_obj_add_val(pstD, pstR, "err", pstE);
  af__reply_doc(u64ReqId, pstD);
}
static void af__reply_err(dm_in uint64 u64ReqId, dm_in const char *pcCode, dm_in const char *pcMsg) {
  af__reply_err_ex(u64ReqId, pcCode, pcMsg, DM_FALSE, DM_FALSE, DM_FALSE);
}
static void af__reply_start_ok(dm_in uint64 u64ReqId, dm_in const af_cli_sess_st *pstS) {
  yyjson_mut_doc *pstD = NULL;
  yyjson_mut_val *pstR = NULL, *pstData = NULL;
  if ((0u == u64ReqId) || (NULL == pstS) || (NULL == g_stAfCli.stOps.pfCmdReply)) { return; }
  pstD = yyjson_mut_doc_new(af_json_alc());
  if (NULL == pstD) { g_stAfCli.stOps.pfCmdReply(u64ReqId, "{\"ok\":true,\"data\":{\"ok\":true}}"); return; }
  pstR = yyjson_mut_obj(pstD); pstData = yyjson_mut_obj(pstD);
  yyjson_mut_doc_set_root(pstD, pstR);
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "ok", true);
  (void)yyjson_mut_obj_add_bool(pstD, pstData, "ok", true);
  (void)yyjson_mut_obj_add_str(pstD, pstData, "session_id", pstS->acSessionId);
  (void)yyjson_mut_obj_add_uint(pstD, pstData, "width", pstS->u16Width);
  (void)yyjson_mut_obj_add_uint(pstD, pstData, "height", pstS->u16Height);
  (void)yyjson_mut_obj_add_uint(pstD, pstData, "fps", pstS->u16Fps);
  (void)yyjson_mut_obj_add_bool(pstD, pstData, "chroma444", pstS->bChroma444 ? true : false);
  (void)yyjson_mut_obj_add_str(pstD, pstData, "transport", pstS->bWiredTransport ? "wired" : "wifi");
  (void)yyjson_mut_obj_add_real(pstD, pstData, "probe_rtt_ms",
                                (pstS->u32ProbeRttUs > 0u) ? ((double)pstS->u32ProbeRttUs / 1000.0)
                                                           : (double)pstS->u32ProbeRttMs);
  (void)yyjson_mut_obj_add_val(pstD, pstR, "data", pstData);
  af__reply_doc(u64ReqId, pstD);
}
static void af__zeroize_sess_keys(dm_io af_cli_sess_st *pstS) {
  if (NULL == pstS) { return; }
  dm_mem_zeroize(pstS->au8SidBe, sizeof(pstS->au8SidBe)); dm_mem_zeroize(pstS->au8KeyVidAuth, sizeof(pstS->au8KeyVidAuth));
  dm_mem_zeroize(pstS->au8KeyInI2M, sizeof(pstS->au8KeyInI2M)); dm_mem_zeroize(pstS->au8KeyCtlM2I, sizeof(pstS->au8KeyCtlM2I));
  dm_mem_zeroize(pstS->au8KeyAudM2I, sizeof(pstS->au8KeyAudM2I)); dm_mem_zeroize(pstS->au8KeyAudI2M, sizeof(pstS->au8KeyAudI2M));
}

/* ---- 1. HKDF-SHA256 5 把子密钥派生（严格对齐 af_session_direct_aux.c） ---- */

int af_cli_direct_derive_keys(dm_in const uint8 *pu8Master, dm_in size_t uMasterLen,
                              dm_out af_cli_sess_st *pstSess) {
  static const char *const apcInfo[5] = {AF_DP_HKDF_INFO_VID_AUTH, AF_DP_HKDF_INFO_IN_I2M,
                                         AF_DP_HKDF_INFO_CTL_M2I, AF_DP_HKDF_INFO_AUD_M2I,
                                         AF_DP_HKDF_INFO_AUD_I2M};
  uint8 *apu8Out[5];
  uint32 i = 0u;
  if ((NULL == pu8Master) || (32u != uMasterLen) || (NULL == pstSess)) { return AF_ERR_CLI_BAD_ARG; }
  apu8Out[0] = pstSess->au8KeyVidAuth; apu8Out[1] = pstSess->au8KeyInI2M;
  apu8Out[2] = pstSess->au8KeyCtlM2I; apu8Out[3] = pstSess->au8KeyAudM2I;
  apu8Out[4] = pstSess->au8KeyAudI2M;
  for (i = 0u; i < 5u; i++) {
    dm_crypto_hkdf_opt_st stOpt = {pu8Master, uMasterLen, pstSess->au8SidBe,
                                   sizeof(pstSess->au8SidBe), (const uint8 *)apcInfo[i], strlen(apcInfo[i])};
    if (DM_OK != dm_crypto_hkdf_sha256(&stOpt, apu8Out[i], 32u)) {
      af__zeroize_sess_keys(pstSess); return DM_FAILD;
    }
  }
  return DM_SUCCESS;
}

/* ---- 2. 单真源状态机跃迁、20 槽环形日志与单行 session_summary ---- */

void af_cli_direct_set_state(dm_in af_cli_state_et eNext, dm_in const char *pcReason) {
  af_cli_state_et ePrev = AF_CLI_ST_IDLE;
  uint64 u64Gen = 0u;
  const char *pcR = ((NULL != pcReason) && ('\0' != pcReason[0])) ? pcReason : "none";
  af_cli_sess_lock();
  ePrev = g_stAfCli.eState;
  u64Gen = g_stAfCli.stSess.u64Gen;
  g_stAfCli.eState = eNext;
  if (AF_CLI_ST_HUD_OPEN == eNext) {
    af__cp(g_stAfCli.acHudMode, sizeof(g_stAfCli.acHudMode), "expanded");
  } else if (AF_CLI_ST_STREAMING == eNext) {
    af__cp(g_stAfCli.acHudMode, sizeof(g_stAfCli.acHudMode), "collapsed");
  } else if (AF_CLI_ST_IDLE == eNext) {
    af__cp(g_stAfCli.acHudMode, sizeof(g_stAfCli.acHudMode), "hidden");
  }
  af_cli_sess_unlock();
  if (AF_CLI_ST_HUD_OPEN == eNext) {
    g_stDirRt.u64HudOpenMs = af__now_ms();
    if (NULL != g_stAfCli.stOps.pfSetHotkeyInhibit) { g_stAfCli.stOps.pfSetHotkeyInhibit(DM_FALSE); }
  } else if (AF_CLI_ST_STREAMING == eNext) {
    g_stDirRt.bHudPopoverOpen = DM_FALSE;
    if (NULL != g_stAfCli.stOps.pfSetHotkeyInhibit) { g_stAfCli.stOps.pfSetHotkeyInhibit(DM_TRUE); }
  } else if (AF_CLI_ST_IDLE == eNext) {
    g_stDirRt.bHudPopoverOpen = DM_FALSE;
    if (NULL != g_stAfCli.stOps.pfSetHotkeyInhibit) { g_stAfCli.stOps.pfSetHotkeyInhibit(DM_FALSE); }
  }
  if (g_stAfCli.stDfx.bRingMtxInit) { dm_mutex_lock(&g_stAfCli.stDfx.stRingMtx); }
  {
    uint32 u32Idx = g_stAfCli.stDfx.u32TransHead;
    af_cli_diag_trans_st *pstT = &g_stAfCli.stDfx.astTrans[u32Idx];
    pstT->u64TsMs = af__now_ms(); pstT->u64Gen = u64Gen;
    pstT->ePrev = ePrev; pstT->eCur = eNext; af__cp(pstT->acReason, sizeof(pstT->acReason), pcR);
    g_stAfCli.stDfx.u32TransHead = (u32Idx + 1u) % AF_CLI_DIAG_RING_MAX;
    if (g_stAfCli.stDfx.u32TransCnt < AF_CLI_DIAG_RING_MAX) { g_stAfCli.stDfx.u32TransCnt++; }
  }
  if (g_stAfCli.stDfx.bRingMtxInit) { dm_mutex_unlock(&g_stAfCli.stDfx.stRingMtx); }
  DM_LOG_INFO("[client] gen=%llu %s->%s reason=%s",
              (unsigned long long)u64Gen, af__state_name(ePrev),
              af__state_name(eNext), pcR);
}

/* ---- 3. /direct/start 握手工作线程与回主线程收口 ---- */

static void af__parse_start_args(dm_in const char *pcArgs, dm_io af__dir_start_job_st *pstJob) {
  yyjson_doc *pstDoc = NULL;
  yyjson_val *pstR = NULL, *pstV = NULL;
  if ((NULL == pcArgs) || ('\0' == pcArgs[0])) { return; }
  pstDoc = af_json_read(pcArgs, strlen(pcArgs), 4096u, NULL);
  if ((NULL == pstDoc) || (!yyjson_is_obj((pstR = yyjson_doc_get_root(pstDoc))))) {
    if (NULL != pstDoc) { yyjson_doc_free(pstDoc); }
    return;
  }
  pstV = yyjson_obj_get(pstR, "chroma444");
  if (yyjson_is_bool(pstV)) { pstJob->bChroma444 = yyjson_get_bool(pstV) ? DM_TRUE : DM_FALSE; }
  pstV = yyjson_obj_get(pstR, "mic_enabled");
  if (yyjson_is_bool(pstV)) { pstJob->bMicOn = yyjson_get_bool(pstV) ? DM_TRUE : DM_FALSE; }
  pstV = yyjson_obj_get(pstR, "audio_down");
  if (yyjson_is_bool(pstV)) { pstJob->bAudioDown = yyjson_get_bool(pstV) ? DM_TRUE : DM_FALSE; }
  pstV = yyjson_obj_get(pstR, "takeover");
  if (yyjson_is_bool(pstV)) { pstJob->bTakeover = yyjson_get_bool(pstV) ? DM_TRUE : DM_FALSE; }
  pstV = yyjson_obj_get(pstR, "fps");
  if (yyjson_is_uint(pstV)) {
    uint64 u64F = yyjson_get_uint(pstV);
    if ((u64F >= 15u) && (u64F <= 120u)) { pstJob->u16Fps = (uint16)u64F; }
  }
  pstV = yyjson_obj_get(pstR, "scale");
  if (yyjson_is_str(pstV)) { af__cp(pstJob->acScale, sizeof(pstJob->acScale), yyjson_get_str(pstV)); }
  pstV = yyjson_obj_get(pstR, "wired_addrs");
  if (yyjson_is_arr(pstV)) { af_cli_store_apply_status(&pstJob->stDev, pstR); }
  yyjson_doc_free(pstDoc);
}

static int af__parse_start_resp_ok(dm_in const af_cli_http_resp_st *pstResp,
                                   dm_io af__dir_start_job_st *pstJob) {
  yyjson_doc *pstDoc = af_json_read_sensitive((const char *)pstResp->pu8Body, pstResp->u32BodyLen,
                                              AF_CLI_HTTP_JSON_MAX, NULL);
  yyjson_val *pstR = NULL;
  const char *pcSid = NULL, *pcB64 = NULL, *pcCert = NULL;
  uint8 au8Master[32];
  size_t uOutLen = 0u;
  int iRc = DM_FAILD;
  if ((NULL == pstDoc) || (!yyjson_is_obj((pstR = yyjson_doc_get_root(pstDoc))))) {
    if (NULL != pstDoc) { yyjson_doc_free(pstDoc); }
    af__cp(pstJob->acErrCode, sizeof(pstJob->acErrCode), "internal"); return DM_INVALID;
  }
  pcCert = yyjson_get_str(yyjson_obj_get(pstR, "tls_cert_sha256"));
  if ((NULL != pcCert) && ('\0' != pcCert[0])) {
    if (af_cli_is_self_fp(pcCert)) {
      af__cp(pstJob->acErrCode, sizeof(pstJob->acErrCode), "self_loop");
      yyjson_doc_free(pstDoc); return AF_ERR_CLI_SELF_LOOP;
    }
    if (DM_SUCCESS != af_cli_http_verify_fp(pcCert, pstJob->stDev.acFp, DM_FALSE)) {
      af__cp(pstJob->acErrCode, sizeof(pstJob->acErrCode), "mitm");
      yyjson_doc_free(pstDoc); return AF_ERR_CLI_MITM;
    }
  }
  pcSid = yyjson_get_str(yyjson_obj_get(pstR, "session_id"));
  pcB64 = yyjson_get_str(yyjson_obj_get(pstR, "master_key_b64"));
  memset(au8Master, 0, sizeof(au8Master));
  if ((NULL != pcSid) && (NULL != pcB64) &&
      (AF_DP_OK == af_dp_sid_from_hex(pcSid, pstJob->stSess.au8SidBe)) &&
      (0 == mbedtls_base64_decode(au8Master, sizeof(au8Master), &uOutLen,
                                  (const unsigned char *)pcB64, strlen(pcB64))) && (32u == uOutLen)) {
    af__cp(pstJob->stSess.acSessionId, sizeof(pstJob->stSess.acSessionId), pcSid);
    pstJob->stSess.u16VideoPort = (uint16)yyjson_get_uint(yyjson_obj_get(pstR, "video_port"));
    pstJob->stSess.u16InputPort = (uint16)yyjson_get_uint(yyjson_obj_get(pstR, "input_port"));
    pstJob->stSess.u16AudioPort = (uint16)yyjson_get_uint(yyjson_obj_get(pstR, "audio_port"));
    pstJob->stSess.u16Width = (uint16)yyjson_get_uint(yyjson_obj_get(pstR, "width"));
    pstJob->stSess.u16Height = (uint16)yyjson_get_uint(yyjson_obj_get(pstR, "height"));
    pstJob->stSess.u16Fps = (uint16)yyjson_get_uint(yyjson_obj_get(pstR, "fps"));
    pstJob->stSess.bChroma444 = yyjson_get_bool(yyjson_obj_get(pstR, "chroma444")) ? DM_TRUE : DM_FALSE;
    pstJob->stSess.bNoCursor = yyjson_get_bool(yyjson_obj_get(pstR, "no_cursor")) ? DM_TRUE : DM_FALSE;
    pstJob->stSess.bAudioDown = yyjson_get_bool(yyjson_obj_get(pstR, "audio_down")) ? DM_TRUE : DM_FALSE;
    {
      yyjson_val *pstAu = yyjson_obj_get(pstR, "audio_up_available");
      bool_t bIsMac = (0 == strcmp(pstJob->stDev.acHostOs, "macos")) ? DM_TRUE : DM_FALSE;
      pstJob->stSess.bAudioUpAvailable = yyjson_is_bool(pstAu) ? (yyjson_get_bool(pstAu) ? DM_TRUE : DM_FALSE) : bIsMac;
      if (!pstJob->stSess.bAudioUpAvailable) { pstJob->stSess.bMicOn = DM_FALSE; }
    }
    iRc = af_cli_direct_derive_keys(au8Master, sizeof(au8Master), &pstJob->stSess);
    if (DM_SUCCESS == iRc) {
      DM_LOG_INFO("[client] gen=%llu direct_start negotiated: %ux%u@%ufps chroma444=%d no_cursor=%d",
                  (unsigned long long)pstJob->u64Gen, (unsigned)pstJob->stSess.u16Width,
                  (unsigned)pstJob->stSess.u16Height, (unsigned)pstJob->stSess.u16Fps,
                  pstJob->stSess.bChroma444 ? 1 : 0, pstJob->stSess.bNoCursor ? 1 : 0);
    }
  }
  dm_mem_zeroize(au8Master, sizeof(au8Master));
  yyjson_doc_free(pstDoc);
  return iRc;
}

static void af__map_start_http_err(dm_in const af_cli_http_resp_st *pstResp,
                                   dm_io af__dir_start_job_st *pstJob) {
  yyjson_doc *pstDoc = ((NULL != pstResp->pu8Body) && (pstResp->u32BodyLen > 0u))
                           ? af_json_read((const char *)pstResp->pu8Body, pstResp->u32BodyLen, 4096u, NULL)
                           : NULL;
  yyjson_val *pstRoot = (NULL != pstDoc) ? yyjson_doc_get_root(pstDoc) : NULL;
  const char *pcC = yyjson_is_obj(pstRoot) ? yyjson_get_str(yyjson_obj_get(pstRoot, "code")) : NULL;
  const char *pcM = yyjson_is_obj(pstRoot) ? yyjson_get_str(yyjson_obj_get(pstRoot, "error")) : NULL;
  if ((NULL == pcM) && yyjson_is_obj(pstRoot)) { pcM = yyjson_get_str(yyjson_obj_get(pstRoot, "message")); }
  af__cp(pstJob->acErrCode, sizeof(pstJob->acErrCode), (NULL != pcC) ? pcC : ((401u == pstResp->u32Status) ? "unauthorized" : "internal"));
  af__cp(pstJob->acErrMsg, sizeof(pstJob->acErrMsg), (NULL != pcM) ? pcM : "直连启动失败");
  if ((412u == pstResp->u32Status) || ((NULL != pcC) && (0 == strcmp(pcC, "perm_missing")))) {
    pstJob->iRc = AF_ERR_CLI_PERM_MISSING;
    pstJob->bHasPerm = DM_TRUE;
    pstJob->bPermSc = (yyjson_is_obj(pstRoot) && yyjson_get_bool(yyjson_obj_get(pstRoot, "perm_sc"))) ? DM_TRUE : DM_FALSE;
    pstJob->bPermAx = (yyjson_is_obj(pstRoot) && yyjson_get_bool(yyjson_obj_get(pstRoot, "perm_ax"))) ? DM_TRUE : DM_FALSE;
  } else if (401u == pstResp->u32Status) { pstJob->iRc = AF_ERR_CLI_UNAUTH; }
  else if (503u == pstResp->u32Status) { pstJob->iRc = AF_ERR_CLI_STREAM_STOPPING; }
  else if ((NULL != pcC) && (0 == strcmp(pcC, "screen_locked"))) { pstJob->iRc = AF_ERR_CLI_LOCKED; }
  else if (409u == pstResp->u32Status) { pstJob->iRc = AF_ERR_CLI_STREAM_BUSY; }
  else { pstJob->iRc = AF_ERR_CLI_OFFLINE; }
  if (NULL != pstDoc) { yyjson_doc_free(pstDoc); }
}

static char *af__build_start_body(dm_in const af__dir_start_job_st *pstJ, dm_out size_t *puLen) {
  yyjson_mut_doc *pstD = yyjson_mut_doc_new(af_json_alc());
  yyjson_mut_val *pstR = NULL, *pstScr = NULL;
  char *pcBody = NULL;
  *puLen = 0u;
  if (NULL == pstD) { return NULL; }
  pstR = yyjson_mut_obj(pstD); pstScr = yyjson_mut_arr(pstD);
  yyjson_mut_doc_set_root(pstD, pstR);
  (void)yyjson_mut_arr_add_uint(pstD, pstScr, pstJ->u32ScrW);
  (void)yyjson_mut_arr_add_uint(pstD, pstScr, pstJ->u32ScrH);
  (void)yyjson_mut_obj_add_val(pstD, pstR, "screen", pstScr);
  (void)yyjson_mut_obj_add_uint(pstD, pstR, "fps", pstJ->u16Fps);
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "chroma444", pstJ->bChroma444 ? true : false);
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "no_cursor", true);
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "audio_down", pstJ->bAudioDown ? true : false);
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "takeover", pstJ->bTakeover ? true : false);
  if (pstJ->stSess.bWiredLowJitter) { (void)yyjson_mut_obj_add_str(pstD, pstR, "transport", "wired"); }
  if ('\0' != pstJ->acScale[0]) { (void)yyjson_mut_obj_add_str(pstD, pstR, "scale", pstJ->acScale); }
  pcBody = af_json_write_mut(pstD, puLen);
  yyjson_mut_doc_free(pstD);
  return pcBody;
}

static void af__start_work(dm_io void *pvArg) {
  af__dir_start_job_st *pstJ = (af__dir_start_job_st *)pvArg;
  char acTok[AF_CLI_TOKEN_MAX], *pcBody = NULL;
  af_cli_http_req_st stReq; af_cli_http_resp_st stResp;
  uint32 u32Try = 0u; size_t uBodyLen = 0u;
  if (NULL == pstJ) { return; }
  memset(acTok, 0, sizeof(acTok)); memset(&stResp, 0, sizeof(stResp));
  (void)af_cli_store_refresh_self_fp(NULL, 0u);
  if (af_cli_is_self_fp(pstJ->stDev.acFp)) { pstJ->iRc = AF_ERR_CLI_SELF_LOOP; af__cp(pstJ->acErrCode, sizeof(pstJ->acErrCode), "self_loop"); return; }
  af_cli_direct_select_route(&pstJ->stDev, NULL, &pstJ->stSess);
  if (af_cli_is_loopback_host(pstJ->stSess.acPeerAddr)) { pstJ->iRc = AF_ERR_CLI_SELF_LOOP; af__cp(pstJ->acErrCode, sizeof(pstJ->acErrCode), "self_loop"); return; }
  (void)af_cli_secret_get_token(pstJ->stDev.acId, acTok, sizeof(acTok));
  pcBody = af__build_start_body(pstJ, &uBodyLen);
  if (NULL == pcBody) { dm_mem_zeroize(acTok, sizeof(acTok)); pstJ->iRc = DM_ALLOC; af__cp(pstJ->acErrCode, sizeof(pstJ->acErrCode), "internal"); return; }
  memset(&stReq, 0, sizeof(stReq));
  stReq.pcMethod = "POST"; stReq.pcAddr = pstJ->stSess.acPeerAddr; stReq.pcPath = "/direct/start";
  stReq.pcBearer = ('\0' != acTok[0]) ? acTok : NULL; stReq.pu8Body = (const uint8 *)pcBody; stReq.u32BodyLen = (uint32)uBodyLen;
  stReq.pcPinFp = pstJ->stDev.acFp; stReq.bSensitiveResp = DM_TRUE;
  for (u32Try = 0u; u32Try <= 3u; u32Try++) {
    pstJ->iRc = af_cli_http_req(&stReq, &stResp);
    if ((DM_SUCCESS != pstJ->iRc) || (503u != stResp.u32Status) || (u32Try >= 3u)) { break; }
    af_cli_http_resp_free(&stResp);
    if (atomic_load(&g_stAfCli.bStopping)) { pstJ->iRc = AF_ERR_CLI_STATE; af__cp(pstJ->acErrCode, sizeof(pstJ->acErrCode), "canceled"); break; }
    {
      af_cli_sess_snap_st stSnap; af_cli_sess_snapshot(&stSnap);
      if (pstJ->u64Gen != stSnap.u64Gen) { pstJ->iRc = AF_ERR_CLI_STATE; af__cp(pstJ->acErrCode, sizeof(pstJ->acErrCode), "canceled"); break; }
    }
    dm_sleep(250u);
  }
  af_json_free_str(pcBody);
  dm_mem_zeroize(acTok, sizeof(acTok));
  if (DM_SUCCESS != pstJ->iRc) {
    if ('\0' == pstJ->acErrCode[0]) { af__cp(pstJ->acErrCode, sizeof(pstJ->acErrCode), (AF_ERR_CLI_MITM == pstJ->iRc) ? "mitm" : "offline"); }
    return;
  }
  if (200u == stResp.u32Status) { pstJ->iRc = af__parse_start_resp_ok(&stResp, pstJ); } else { af__map_start_http_err(&stResp, pstJ); }
  af_cli_http_resp_free(&stResp);
}
static void af__start_after(dm_io void *pvArg, dm_in int iStatus) {
  af__dir_start_job_st *pstJ = (af__dir_start_job_st *)pvArg;
  af_cli_end_reason_et eR = AF_CLI_END_ERROR;
  (void)iStatus;
  if (NULL == pstJ) { return; }
  if ((pstJ->u64Gen != g_stAfCli.stSess.u64Gen) || ((AF_CLI_ST_CONNECTING != g_stAfCli.eState) && (AF_CLI_ST_RECONNECTING != g_stAfCli.eState))) {
    af__reply_err(pstJ->u64ReqId, "canceled", "连接已取消");
    af__zeroize_sess_keys(&pstJ->stSess); dm_mem_zeroize(pstJ, sizeof(*pstJ)); dm_free_tag(pstJ); return;
  }
  if (DM_SUCCESS != pstJ->iRc) {
    if (dm_diag_warn_allow(&g_stAfCli.stDfx.stWarnNetNs, DM_DIAG_SLOW_WARN_WIN_NS)) {
      DM_LOG_WARN("[client] gen=%llu direct_start failed rc=%d code=%s", (unsigned long long)pstJ->u64Gen, pstJ->iRc, pstJ->acErrCode);
    }
    af__reply_err_ex(pstJ->u64ReqId, pstJ->acErrCode, pstJ->acErrMsg, pstJ->bHasPerm, pstJ->bPermSc, pstJ->bPermAx);
    eR = (AF_ERR_CLI_MITM == pstJ->iRc) ? AF_CLI_END_SEC_FAIL : AF_CLI_END_ERROR;
    af__zeroize_sess_keys(&pstJ->stSess); dm_mem_zeroize(pstJ, sizeof(*pstJ)); dm_free_tag(pstJ);
    af_cli_direct_stop(eR, af_cli_loc("直连启动失败", "Failed to start direct stream")); return;
  }
  af_cli_sess_lock();
  g_stAfCli.stSess = pstJ->stSess; g_stAfCli.stSess.u64LastHbMs = af__now_ms();
  af_cli_sess_unlock();
  dm_diag_store(&g_stAfCli.stDfx.stRttMs, g_stAfCli.stSess.u32ProbeRttMs);
  af__zeroize_sess_keys(&pstJ->stSess);
  if (NULL != g_stAfCli.stOps.pfStreamOpen) {
    (void)g_stAfCli.stOps.pfStreamOpen(g_stAfCli.stSess.u64Gen, g_stAfCli.stSess.acDevName, g_stAfCli.stSess.u16Width, g_stAfCli.stSess.u16Height, g_stAfCli.stSess.bChroma444);
  }
  (void)af_cli_in_start(&g_stAfCli.stSess); (void)af_cli_vid_start(&g_stAfCli.stSess);
  if (g_stAfCli.stSess.u16AudioPort > 0u) { (void)af_cli_aud_start(&g_stAfCli.stSess); }
  af__reply_start_ok(pstJ->u64ReqId, &g_stAfCli.stSess);
  dm_mem_zeroize(pstJ, sizeof(*pstJ)); dm_free_tag(pstJ);
}
static void af__stop_http_work(dm_io void *pvArg) {
  af__dir_stop_job_st *pstJ = (af__dir_stop_job_st *)pvArg;
  char acTok[AF_CLI_TOKEN_MAX];
  af_cli_http_req_st stReq; af_cli_http_resp_st stResp;
  if ((NULL == pstJ) || ('\0' == pstJ->acPeerAddr[0])) { return; }
  memset(acTok, 0, sizeof(acTok));
  (void)af_cli_secret_get_token(pstJ->acDevId, acTok, sizeof(acTok));
  memset(&stReq, 0, sizeof(stReq));
  stReq.pcMethod = "POST"; stReq.pcAddr = pstJ->acPeerAddr; stReq.pcPath = "/direct/stop";
  stReq.pcBearer = ('\0' != acTok[0]) ? acTok : NULL; stReq.pcPinFp = ('\0' != pstJ->acPeerFp[0]) ? pstJ->acPeerFp : NULL;
  stReq.bCaptureFp = ('\0' == pstJ->acPeerFp[0]) ? DM_TRUE : DM_FALSE; stReq.u32ConnMs = 1500u; stReq.u32ReadMs = 2000u;
  (void)af_cli_http_req(&stReq, &stResp); dm_mem_zeroize(acTok, sizeof(acTok)); af_cli_http_resp_free(&stResp);
}
static void af__stop_http_after(dm_io void *pvArg, dm_in int iStatus) {
  af__dir_stop_job_st *pstJ = (af__dir_stop_job_st *)pvArg;
  (void)iStatus;
  if (NULL != pstJ) { dm_mem_zeroize(pstJ, sizeof(*pstJ)); dm_free_tag(pstJ); }
}

/* ---- 4. 直连启停、切机、首帧与定时器驱动 ---- */

int af_cli_direct_start(dm_in const char *pcDevId, dm_in const char *pcArgsJson, dm_in uint64 u64ReqId) {
  af_cli_dev_st stDev;
  af__dir_start_job_st *pstJ = NULL;
  bool_t bCap444 = DM_FALSE;
  if (((!g_stAfCli.bInited) && (!g_stAfCli.bStoreMtxInit)) || (NULL == pcDevId) || ('\0' == pcDevId[0])) {
    af__reply_err(u64ReqId, "bad_request", "缺少设备 ID"); return AF_ERR_CLI_BAD_ARG;
  }
  if (AF_CLI_ST_IDLE != g_stAfCli.eState) {
    af__reply_err(u64ReqId, "local_busy", af_cli_loc("已有活动直连会话", "A direct session is already active"));
    return AF_ERR_CLI_STATE;
  }
  if (DM_SUCCESS != af_cli_store_find(pcDevId, &stDev)) {
    af__reply_err(u64ReqId, "not_found", "未找到目标设备"); return AF_ERR_CLI_NOT_FOUND;
  }
  (void)af_cli_store_refresh_self_fp(NULL, 0u);
  if (af_cli_is_self_fp(stDev.acFp) || af_cli_is_loopback_host(stDev.acLastAddr)) {
    if (dm_diag_warn_allow(&g_stAfCli.stDfx.stWarnSecNs, DM_DIAG_SLOW_WARN_WIN_NS)) {
      DM_LOG_WARN("[client] blocked self-loop direct_start target=%s", stDev.acName);
    }
    af__reply_err(u64ReqId, "self_loop", "检测到目标为本机设备，已拦截自环连接"); return AF_ERR_CLI_SELF_LOOP;
  }
  uint16 u16CapFps = 60u;
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_lock(&g_stAfCli.stStoreMtx); }
  bCap444 = g_stAfCli.stCaps.bCodec444;
  u16CapFps = g_stAfCli.stCaps.u16MaxFps;
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_unlock(&g_stAfCli.stStoreMtx); }
  pstJ = (af__dir_start_job_st *)dm_calloc_tag(1u, sizeof(*pstJ), AF_TAG_CLIENT_CORE);
  if (NULL == pstJ) { af__reply_err(u64ReqId, "internal", "内存不足"); return DM_ALLOC; }
  af_cli_sess_lock();
  g_stAfCli.u64NextGen++;
  memset(&g_stAfCli.stSess, 0, sizeof(g_stAfCli.stSess));
  g_stAfCli.stSess.u64Gen = g_stAfCli.u64NextGen;
  af__cp(g_stAfCli.stSess.acDevId, sizeof(g_stAfCli.stSess.acDevId), stDev.acId);
  af__cp(g_stAfCli.stSess.acDevName, sizeof(g_stAfCli.stSess.acDevName), stDev.acName);
  af__cp(g_stAfCli.stSess.acPeerFp, sizeof(g_stAfCli.stSess.acPeerFp), stDev.acFp);
  g_stAfCli.stSess.u64StartMs = af__now_ms(); g_stAfCli.stSess.u64LastHbMs = g_stAfCli.stSess.u64StartMs;
  pstJ->u64Gen = g_stAfCli.stSess.u64Gen; pstJ->u64ReqId = u64ReqId; pstJ->stDev = stDev;
  pstJ->u32ScrW = (g_stAfCli.u32ScreenW > 0u) ? g_stAfCli.u32ScreenW : AF_CLI_DEFAULT_SCREEN_W;
  pstJ->u32ScrH = (g_stAfCli.u32ScreenH > 0u) ? g_stAfCli.u32ScreenH : AF_CLI_DEFAULT_SCREEN_H;
  pstJ->u16Fps = (u16CapFps >= 110u) ? 120u : 60u;
  pstJ->bChroma444 = af_cli_store_effective_chroma444(&stDev, bCap444);
  pstJ->bAudioDown = stDev.bAudioDown; pstJ->bMicOn = stDev.bMicEnabled;
  af__parse_start_args(pcArgsJson, pstJ);
  pstJ->stSess = g_stAfCli.stSess; pstJ->stSess.bChroma444 = pstJ->bChroma444;
  pstJ->stSess.bAudioDown = pstJ->bAudioDown; pstJ->stSess.bMicOn = pstJ->bMicOn; pstJ->stSess.u16Fps = pstJ->u16Fps;
  g_stAfCli.stSess.bChroma444 = pstJ->bChroma444;
  af_cli_sess_unlock();
  g_stDirRt.u64LastVidPkts = dm_diag_load(&g_stAfCli.stDfx.stVidRxPkts);
  g_stDirRt.u64LastDecFrames = dm_diag_load(&g_stAfCli.stDfx.stVidDecFrames);
  g_stDirRt.u64LastFpsMs = g_stAfCli.stSess.u64StartMs;
  g_stDirRt.u64SeenHbSeq = dm_diag_load(&g_stDirRt.stHbTouchSeq);
  af_cli_direct_set_state(AF_CLI_ST_CONNECTING, "direct_start");
  if ((NULL != af_rt_loop()) &&
      (DM_SUCCESS == af_rt_pool_submit(AF_LANE_DEFAULT, af__start_work, af__start_after, pstJ))) {
    return DM_SUCCESS;
  }
  if (0u != u64ReqId) { af__start_work(pstJ); af__start_after(pstJ, DM_SUCCESS); return DM_SUCCESS; }
  dm_mem_zeroize(pstJ, sizeof(*pstJ)); dm_free_tag(pstJ);
  return DM_SUCCESS;
}

void af_cli_direct_stop(dm_in af_cli_end_reason_et eReason, dm_in const char *pcMsg) {
  uint64 u64Gen = 0u;
  char acId[AF_CLI_ID_MAX], acAddr[AF_CLI_ADDR_MAX], acFp[AF_CLI_FP_HEX_LEN + 1u];
  if ((AF_CLI_ST_IDLE == g_stAfCli.eState) || (AF_CLI_ST_STOPPING == g_stAfCli.eState)) { return; }
  af_cli_sess_lock();
  u64Gen = g_stAfCli.stSess.u64Gen;
  af__cp(acId, sizeof(acId), g_stAfCli.stSess.acDevId);
  af__cp(acAddr, sizeof(acAddr), g_stAfCli.stSess.acPeerAddr);
  af__cp(acFp, sizeof(acFp), g_stAfCli.stSess.acPeerFp);
  g_stAfCli.stSess.eEndReason = eReason;
  af_cli_sess_unlock();
  af_cli_direct_set_state(AF_CLI_ST_STOPPING, af__end_reason_name(eReason));
  af_cli_in_send_release_all(3u);
  af_cli_vid_stop(); af_cli_aud_stop(); af_cli_in_stop();
  if (('\0' != acAddr[0]) && (NULL != af_rt_loop())) {
    af__dir_stop_job_st *pstS = (af__dir_stop_job_st *)dm_calloc_tag(1u, sizeof(*pstS), AF_TAG_CLIENT_CORE);
    if (NULL != pstS) {
      af__cp(pstS->acDevId, sizeof(pstS->acDevId), acId);
      af__cp(pstS->acPeerAddr, sizeof(pstS->acPeerAddr), acAddr);
      af__cp(pstS->acPeerFp, sizeof(pstS->acPeerFp), acFp);
      if (DM_SUCCESS != af_rt_pool_submit(AF_LANE_DEFAULT, af__stop_http_work, af__stop_http_after, pstS)) {
        dm_mem_zeroize(pstS, sizeof(*pstS)); dm_free_tag(pstS);
      }
    }
  }
  af_cli_sess_lock();
  af__zeroize_sess_keys(&g_stAfCli.stSess);
  af_cli_sess_unlock();
  if (NULL != g_stAfCli.stOps.pfStreamClose) { g_stAfCli.stOps.pfStreamClose(u64Gen); }
  af_cli_direct_log_summary(eReason);
  af_cli_direct_set_state(AF_CLI_ST_IDLE, "all_handles_closed");
  af_cli_sess_lock();
  memset(&g_stAfCli.stSess, 0, sizeof(g_stAfCli.stSess));
  g_stAfCli.u64HudDispGen = 0u; g_stAfCli.bHudDispMirrored = DM_FALSE; g_stAfCli.acHudDispsJson[0] = '\0';
  af_cli_sess_unlock();
  af_cli_cards_push_direct_ended(acId, eReason, pcMsg);
}

int af_cli_direct_switch(dm_in const char *pcTargetId, dm_in uint64 u64ReqId) {
  af_cli_dev_st stDev;
  if (((!g_stAfCli.bInited) && (!g_stAfCli.bStoreMtxInit)) || (NULL == pcTargetId) || ('\0' == pcTargetId[0])) {
    af__reply_err(u64ReqId, "bad_request", "缺少目标设备"); return AF_ERR_CLI_BAD_ARG;
  }
  if (DM_SUCCESS != af_cli_store_find(pcTargetId, &stDev)) {
    af__reply_err(u64ReqId, "not_found", "未找到目标设备"); return AF_ERR_CLI_NOT_FOUND;
  }
  (void)af_cli_store_refresh_self_fp(NULL, 0u);
  if (af_cli_is_self_fp(stDev.acFp) || af_cli_is_loopback_host(stDev.acLastAddr)) {
    af__reply_err(u64ReqId, "self_loop", "检测到目标为本机设备，已拦截自环连接"); return AF_ERR_CLI_SELF_LOOP;
  }
  if (AF_CLI_ST_IDLE != g_stAfCli.eState) { af_cli_direct_stop(AF_CLI_END_SWITCH_DEV, NULL); }
  return af_cli_direct_start(pcTargetId, "{\"takeover\":true}", u64ReqId);
}

static void af__handle_first_frame(dm_in uint64 u64Gen) {
  if ((u64Gen != g_stAfCli.stSess.u64Gen) || (0u == u64Gen)) { return; }
  g_stAfCli.stSess.u64LastHbMs = af__now_ms();
  if (AF_CLI_ST_CONNECTING == g_stAfCli.eState) {
    g_stAfCli.stSess.bFirstFrameSeen = DM_TRUE;
    af_cli_direct_set_state(AF_CLI_ST_STREAMING, "first_frame");
    af_cli_cards_push_hud_sync();
    af_cli_cards_push_hud_banner(af_cli_loc("按 Ctrl+Alt+Shift+Q 展开菜单或释放键鼠",
                                            "Press Ctrl+Alt+Shift+Q to open menu or release input"), 2000u);
  } else if (AF_CLI_ST_RECONNECTING == g_stAfCli.eState) {
    g_stAfCli.stSess.u32ReconnAttempt = 0u;
    af_cli_direct_set_state(AF_CLI_ST_STREAMING, "recovered");
    af_cli_cards_push_hud_sync();
  }
}

void af_cli_direct_touch_hb(void) {
  dm_diag_store(&g_stDirRt.stHbTouchMs, af__now_ms());
  dm_diag_inc(&g_stDirRt.stHbTouchSeq);
}

static void af__on_hb_lost(dm_in uint64 u64Now) {
  if (g_stAfCli.stSess.u32ReconnAttempt < AF_CLI_RECONN_MAX) {
    g_stAfCli.stSess.u32ReconnAttempt++; g_stAfCli.stSess.u64LastHbMs = u64Now;
    af_cli_in_send_release_all(1u);
    af_cli_vid_req_idr();
    af_cli_direct_set_state(AF_CLI_ST_RECONNECTING, "hb_lost");
    af_cli_cards_push_hud_banner(af_cli_loc("连接中断，正在重连...", "Connection interrupted, reconnecting..."), 3000u);
    if (dm_diag_warn_allow(&g_stAfCli.stDfx.stWarnNetNs, DM_DIAG_SLOW_WARN_WIN_NS)) {
      DM_LOG_WARN("[client] gen=%llu udp heartbeat lost attempt=%u",
                  (unsigned long long)g_stAfCli.stSess.u64Gen, (unsigned)g_stAfCli.stSess.u32ReconnAttempt);
    }
  } else { af_cli_direct_stop(AF_CLI_END_NET_LOST, af_cli_loc("心跳超时，连接已断开", "Heartbeat timed out — disconnected")); }
}

void af_cli_direct_set_hud_popover(dm_in bool_t bOpen) {
  af_cli_sess_lock();
  g_stDirRt.bHudPopoverOpen = bOpen ? DM_TRUE : DM_FALSE;
  if (!bOpen) { g_stDirRt.u64HudOpenMs = af__now_ms(); }
  af_cli_sess_unlock();
}

void af_cli_direct_on_timer_at(dm_in uint64 u64Now) {
  uint64 u64Vid = dm_diag_load(&g_stAfCli.stDfx.stVidRxPkts), u64Dec = dm_diag_load(&g_stAfCli.stDfx.stVidDecFrames);
  uint64 u64HbSeq = dm_diag_load(&g_stDirRt.stHbTouchSeq);
  if (AF_CLI_ST_IDLE == g_stAfCli.eState) { return; }
  if (g_stAfCli.stSess.bHostSuspended) { g_stAfCli.stSess.u64LastHbMs = u64Now; return; }
  if (u64Vid > g_stDirRt.u64LastVidPkts) { g_stDirRt.u64LastVidPkts = u64Vid; g_stAfCli.stSess.u64LastHbMs = u64Now; }
  if (u64HbSeq != g_stDirRt.u64SeenHbSeq) {
    uint64 u64HbMs = dm_diag_load(&g_stDirRt.stHbTouchMs);
    g_stDirRt.u64SeenHbSeq = u64HbSeq;
    if (u64HbMs > g_stAfCli.stSess.u64LastHbMs) { g_stAfCli.stSess.u64LastHbMs = u64HbMs; }
    else if (0ULL == g_stAfCli.stSess.u64LastHbMs) { g_stAfCli.stSess.u64LastHbMs = u64Now; }
  }
  if ((u64Now > g_stDirRt.u64LastFpsMs) && ((u64Now - g_stDirRt.u64LastFpsMs) >= 1000ULL)) {
    dm_diag_store(&g_stAfCli.stDfx.stFpsAvg, ((u64Dec - g_stDirRt.u64LastDecFrames) * 1000ULL) / (u64Now - g_stDirRt.u64LastFpsMs));
    g_stDirRt.u64LastDecFrames = u64Dec; g_stDirRt.u64LastFpsMs = u64Now;
  }
  if (AF_CLI_ST_CONNECTING == g_stAfCli.eState) {
    if ((u64Now >= g_stAfCli.stSess.u64StartMs) && ((u64Now - g_stAfCli.stSess.u64StartMs) >= AF_CLI_CONN_TIMEOUT_MS)) {
      af_cli_direct_stop(AF_CLI_END_NET_LOST, af_cli_loc("直连握手超时", "Direct connection timed out"));
    }
    return;
  }
  if ((AF_CLI_ST_HUD_OPEN == g_stAfCli.eState) && (!g_stDirRt.bHudPopoverOpen) &&
      (u64Now >= g_stDirRt.u64HudOpenMs) && ((u64Now - g_stDirRt.u64HudOpenMs) >= AF_CLI_HUD_AUTO_MS)) {
    af_cli_direct_set_state(AF_CLI_ST_STREAMING, "hud_auto_collapse"); af_cli_cards_push_hud_sync();
  }
  if ((AF_CLI_ST_STREAMING == g_stAfCli.eState) || (AF_CLI_ST_HUD_OPEN == g_stAfCli.eState)) {
    if ((g_stAfCli.stSess.u64LastHbMs > 0u) && (u64Now >= g_stAfCli.stSess.u64LastHbMs) && ((u64Now - g_stAfCli.stSess.u64LastHbMs) >= AF_CLI_HB_LOST_MS)) { af__on_hb_lost(u64Now); }
    return;
  }
  if ((AF_CLI_ST_RECONNECTING == g_stAfCli.eState) && (u64Now >= g_stAfCli.stSess.u64LastHbMs) && ((u64Now - g_stAfCli.stSess.u64LastHbMs) >= AF_CLI_HB_LOST_MS)) {
    if (g_stAfCli.stSess.u32ReconnAttempt < AF_CLI_RECONN_MAX) {
      g_stAfCli.stSess.u32ReconnAttempt++; g_stAfCli.stSess.u64LastHbMs = u64Now; af_cli_vid_req_idr();
    } else { af_cli_direct_stop(AF_CLI_END_NET_LOST, af_cli_loc("重连次数耗尽", "Reconnection attempts exhausted")); }
  }
}

void af_cli_direct_on_timer(void) { af_cli_direct_on_timer_at(af__now_ms()); }

/* ---- 5. 平台事件回调、DFX 查询与生命周期 API ---- */

static void af__handle_escape(void) {
  if ((AF_CLI_ST_STREAMING != g_stAfCli.eState) && (AF_CLI_ST_HUD_OPEN != g_stAfCli.eState)) { return; }
  af_cli_in_send_release_all(1u);
  if (AF_CLI_ST_STREAMING == g_stAfCli.eState) { af_cli_direct_set_state(AF_CLI_ST_HUD_OPEN, "escape_hotkey"); }
  else {
    g_stDirRt.u64HudOpenMs = af__now_ms();
    if (NULL != g_stAfCli.stOps.pfSetHotkeyInhibit) { g_stAfCli.stOps.pfSetHotkeyInhibit(DM_FALSE); }
  }
  af_cli_cards_push_hud_sync();
}

static void af__handle_win_closed(dm_in uint64 u64Gen) {
  if ((AF_CLI_ST_IDLE == g_stAfCli.eState) || (u64Gen != g_stAfCli.stSess.u64Gen)) { return; }
  af_cli_direct_stop(AF_CLI_END_USER, NULL);
}

static void af__handle_dec_444(dm_in uint64 u64Gen) {
  char acId[AF_CLI_ID_MAX];
  af_cli_dev_st stDev;
  if ((AF_CLI_ST_IDLE == g_stAfCli.eState) || (u64Gen != g_stAfCli.stSess.u64Gen) || (!g_stAfCli.stSess.bChroma444)) { return; }
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_lock(&g_stAfCli.stStoreMtx); }
  g_stAfCli.bCodec444RuntimeBlocked = DM_TRUE;
  g_stAfCli.stCaps.bCodec444 = DM_FALSE;
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_unlock(&g_stAfCli.stStoreMtx); }
  af__cp(acId, sizeof(acId), g_stAfCli.stSess.acDevId);
  DM_LOG_WARN("[client] gen=%llu decoder 4:4:4 unsupported, fallback to 4:2:0 dev=%s",
              (unsigned long long)u64Gen, acId);
  if (DM_SUCCESS == af_cli_store_find(acId, &stDev)) {
    stDev.bChroma444 = DM_FALSE;
    af__cp(stDev.acChroma444Src, sizeof(stDev.acChroma444Src), "fallback");
    (void)af_cli_store_upsert(&stDev, NULL); (void)af_cli_store_save_async();
  }
  af_cli_cards_push_hud_banner(af_cli_loc("当前设备硬件解码不支持 4:4:4，已自动切换为 4:2:0",
                                          "Hardware decoder does not support 4:4:4 — switched to 4:2:0"), 3000u);
  af_cli_direct_stop(AF_CLI_END_FALLBACK_420, NULL);
  (void)af_cli_direct_start(acId, "{\"chroma444\":false,\"takeover\":true}", 0u);
}

static void af__handle_peer_bye(dm_in uint64 u64Gen) {
  if ((AF_CLI_ST_IDLE == g_stAfCli.eState) || (u64Gen != g_stAfCli.stSess.u64Gen)) { return; }
  af_cli_direct_stop(AF_CLI_END_USER, af_cli_loc("远端已结束串流", "Remote host ended the stream"));
}

static void af__dispatch_plat_ev_ex(dm_in af__plat_ev_kind_et eKind, dm_in uint64 u64Gen,
                                    dm_in uint8 u8P0, dm_in uint8 u8P1, dm_in uint8 u8P2) {
  if ((!af__is_core_thread()) && af_rt_queue_has(AF_LINK_CLI_PLAT_EV)) {
    af__plat_ev_msg_st stM = {eKind, u64Gen, u8P0, u8P1, u8P2};
    (void)af_rt_post_async(AF_LINK_CLI_PLAT_EV, &stM, (uint32)sizeof(stM)); return;
  }
  if (AF_CLI_PEV_ESCAPE == eKind) { af__handle_escape(); }
  else if (AF_CLI_PEV_WIN_CLOSED == eKind) { af__handle_win_closed(u64Gen); }
  else if (AF_CLI_PEV_DEC_444 == eKind) { af__handle_dec_444(u64Gen); }
  else if (AF_CLI_PEV_FIRST_FRAME == eKind) { af__handle_first_frame(u64Gen); }
  else if (AF_CLI_PEV_HUD_SYNC == eKind) { af_cli_cards_push_hud_sync(); }
  else if (AF_CLI_PEV_PEER_BYE == eKind) { af__handle_peer_bye(u64Gen); }
  else if (AF_CLI_PEV_POWER_SLEEP == eKind) { af_cli_switch_handle_power(DM_TRUE); }
  else if (AF_CLI_PEV_POWER_WAKE == eKind) { af_cli_switch_handle_power(DM_FALSE); }
  else if (AF_CLI_PEV_AUD_CTL_STATUS == eKind) { af_cli_switch_handle_aud_ctl(u64Gen, u8P0, u8P1, u8P2); }
  else if (AF_CLI_PEV_AUD_DEV_LOST == eKind) { af_cli_switch_handle_aud_dev_lost(u8P0 ? DM_TRUE : DM_FALSE, u8P1 ? DM_TRUE : DM_FALSE); }
}

static int af__on_rt_timer(dm_io af_rt_msg_st *pstM) {
  if ((NULL != pstM) && (0u != pstM->u64Tag) && (pstM->u64Tag != g_stAfCli.stSess.u64Gen)) { return DM_SUCCESS; }
  af_cli_direct_on_timer();
  return DM_SUCCESS;
}

static int af__on_rt_plat_ev(dm_io af_rt_msg_st *pstM) {
  const af__plat_ev_msg_st *pstE = NULL;
  if ((NULL == pstM) || (NULL == pstM->pu8Data) || (pstM->u32Len < sizeof(*pstE))) { return DM_SUCCESS; }
  pstE = (const af__plat_ev_msg_st *)pstM->pu8Data;
  af__dispatch_plat_ev_ex(pstE->eKind, pstE->u64Gen, pstE->u8P0, pstE->u8P1, pstE->u8P2);
  return DM_SUCCESS;
}

void af_cli_direct_on_first_frame(dm_in uint64 u64Gen) { af__dispatch_plat_ev_ex(AF_CLI_PEV_FIRST_FRAME, u64Gen, 0u, 0u, 0u); }
void af_cli_direct_on_peer_bye(dm_in uint64 u64Gen) { af__dispatch_plat_ev_ex(AF_CLI_PEV_PEER_BYE, u64Gen, 0u, 0u, 0u); }
void af_cli_direct_on_aud_ctl(dm_in uint64 u64Gen, dm_in uint8 u8Op, dm_in uint8 u8Flags, dm_in uint8 u8Status) {
  af__dispatch_plat_ev_ex(AF_CLI_PEV_AUD_CTL_STATUS, u64Gen, u8Op, u8Flags, u8Status);
}
void af_cli_direct_on_aud_dev_lost(dm_in bool_t bOutputLost, dm_in bool_t bMicLost) {
  if (af_rt_queue_has(AF_LINK_CLI_PLAT_EV)) {
    af__plat_ev_msg_st stM = {AF_CLI_PEV_AUD_DEV_LOST, 0u, bOutputLost ? 1u : 0u, bMicLost ? 1u : 0u, 0u};
    (void)af_rt_post_async(AF_LINK_CLI_PLAT_EV, &stM, (uint32)sizeof(stM));
    return;
  }
  af__dispatch_plat_ev_ex(AF_CLI_PEV_AUD_DEV_LOST, 0u, bOutputLost ? 1u : 0u, bMicLost ? 1u : 0u, 0u);
}
void af_cli_direct_trigger_paste_local(void) {
  if (NULL != g_stAfCli.stOps.pfRequestPasteLocal) { g_stAfCli.stOps.pfRequestPasteLocal(); }
}
void af_cli_direct_req_hud_sync(void) { af__dispatch_plat_ev_ex(AF_CLI_PEV_HUD_SYNC, 0u, 0u, 0u, 0u); }
void af_client_on_escape_hotkey(void) { af__dispatch_plat_ev_ex(AF_CLI_PEV_ESCAPE, 0u, 0u, 0u, 0u); }
void af_client_on_stream_win_closed(dm_in uint64 u64Gen) { af__dispatch_plat_ev_ex(AF_CLI_PEV_WIN_CLOSED, u64Gen, 0u, 0u, 0u); }
void af_client_on_decoder_444_unsupported(dm_in uint64 u64Gen) { af__dispatch_plat_ev_ex(AF_CLI_PEV_DEC_444, u64Gen, 0u, 0u, 0u); }
void af_client_on_power_event(dm_in bool_t bWillSleep) {
  af__dispatch_plat_ev_ex(bWillSleep ? AF_CLI_PEV_POWER_SLEEP : AF_CLI_PEV_POWER_WAKE, 0u, 0u, 0u, 0u);
}
void af_client_req_idr(void) { af_cli_vid_req_idr(); }

static void af__reg_queues(void) {
  if (NULL == af_rt_loop()) { return; }
  if (!af_rt_queue_has(AF_LINK_CLI_CMD_REQ)) { (void)af_rt_queue_reg(AF_LINK_CLI_CMD_REQ, af_cli_on_rt_cmd); }
  if (!af_rt_queue_has(AF_LINK_CLI_TIMER)) { (void)af_rt_queue_reg(AF_LINK_CLI_TIMER, af__on_rt_timer); }
  if (!af_rt_queue_has(AF_LINK_CLI_PLAT_EV)) { (void)af_rt_queue_reg(AF_LINK_CLI_PLAT_EV, af__on_rt_plat_ev); }
}

int af_client_init(dm_in const af_cli_cfg_st *pstCfg) {
  int iRc = DM_SUCCESS;
  if ((NULL == pstCfg) || (NULL == pstCfg->pcDataDir) || ('\0' == pstCfg->pcDataDir[0])) { return AF_ERR_CLI_BAD_ARG; }
  if (g_stAfCli.bInited) { return AF_ERR_CLI_STATE; }
  memset(&g_stAfCli, 0, sizeof(g_stAfCli)); memset(&g_stDirRt, 0, sizeof(g_stDirRt));
  atomic_init(&g_stAfCli.bStopping, DM_FALSE);
  if (0 != dm_mutex_init(&g_stAfCli.stDfx.stRingMtx)) { return DM_ALLOC; }
  g_stAfCli.stDfx.bRingMtxInit = DM_TRUE;
  af__cp(g_stAfCli.acDeviceName, sizeof(g_stAfCli.acDeviceName),
         ((NULL != pstCfg->pcDeviceName) && ('\0' != pstCfg->pcDeviceName[0])) ? pstCfg->pcDeviceName : "Afar-Desktop");
  g_stAfCli.stOps = pstCfg->stOps;
  g_stAfCli.stCaps.bIsDesktop = DM_TRUE; g_stAfCli.stCaps.bSidecar = DM_FALSE;
  g_stAfCli.stCaps.bBtKbd = DM_FALSE; g_stAfCli.stCaps.i32BatteryPct = -1;
  g_stAfCli.stCaps.u16MaxFps = 60u;
  af__cp(g_stAfCli.stCaps.acEscapeHotkey, sizeof(g_stAfCli.stCaps.acEscapeHotkey), "Ctrl+Alt+Shift+Q");
  if (NULL != g_stAfCli.stOps.pfProbeCaps) {
    g_stAfCli.stOps.pfProbeCaps(&g_stAfCli.stCaps);
    g_stAfCli.stCaps.bIsDesktop = DM_TRUE; g_stAfCli.stCaps.bSidecar = DM_FALSE; g_stAfCli.stCaps.bBtKbd = DM_FALSE;
    g_stAfCli.stCaps.u16MaxFps = (g_stAfCli.stCaps.u16MaxFps >= 110u) ? 120u : 60u;
    if ('\0' == g_stAfCli.stCaps.acEscapeHotkey[0]) {
      af__cp(g_stAfCli.stCaps.acEscapeHotkey, sizeof(g_stAfCli.stCaps.acEscapeHotkey), "Ctrl+Alt+Shift+Q");
    }
  }
  g_stAfCli.u32ScreenW = AF_CLI_DEFAULT_SCREEN_W; g_stAfCli.u32ScreenH = AF_CLI_DEFAULT_SCREEN_H;
  g_stAfCli.eState = AF_CLI_ST_IDLE; af__cp(g_stAfCli.acHudMode, sizeof(g_stAfCli.acHudMode), "hidden");
  iRc = af_cli_store_init(pstCfg->pcDataDir);
  if (DM_SUCCESS != iRc) { dm_mutex_destroy(&g_stAfCli.stDfx.stRingMtx); g_stAfCli.stDfx.bRingMtxInit = DM_FALSE; return iRc; }
  g_stDirRt.stCoreTid = dm_thread_self(); g_stDirRt.bCoreTidValid = DM_TRUE; g_stAfCli.bInited = DM_TRUE;
  return DM_SUCCESS;
}

int af_client_start(void) {
  if (!g_stAfCli.bInited) { return AF_ERR_CLI_STATE; }
  if (g_stAfCli.bStarted) { return DM_SUCCESS; }
  atomic_store(&g_stAfCli.bStopping, DM_FALSE);
  g_stDirRt.stCoreTid = dm_thread_self(); g_stDirRt.bCoreTidValid = DM_TRUE;
  af__reg_queues();
  if (NULL != af_rt_loop()) {
    (void)af_rt_timer_add(AF_CLI_TICK_MS, AF_CLI_TICK_MS, AF_LINK_CLI_TIMER, 0u, &g_stAfCli.u32TickTimer);
  }
  g_stAfCli.bStarted = DM_TRUE;
  return DM_SUCCESS;
}

void af_client_stop(void) {
  if (!g_stAfCli.bInited) { return; }
  atomic_store(&g_stAfCli.bStopping, DM_TRUE);
  if (0u != g_stAfCli.u32TickTimer) { (void)af_rt_timer_del(g_stAfCli.u32TickTimer); g_stAfCli.u32TickTimer = 0u; }
  if (AF_CLI_ST_IDLE != g_stAfCli.eState) { af_cli_direct_stop(AF_CLI_END_USER, NULL); }
  g_stAfCli.bStarted = DM_FALSE;
}

void af_client_fini(void) {
  if (!g_stAfCli.bInited) { return; }
  af_client_stop();
  af_cli_in_fini();
  af__zeroize_sess_keys(&g_stAfCli.stSess);
  af_cli_store_fini();
  if (g_stAfCli.stDfx.bRingMtxInit) { dm_mutex_destroy(&g_stAfCli.stDfx.stRingMtx); g_stAfCli.stDfx.bRingMtxInit = DM_FALSE; }
  dm_mem_zeroize(&g_stAfCli, sizeof(g_stAfCli)); memset(&g_stDirRt, 0, sizeof(g_stDirRt));
}

static int af__mod_init(void) { af__reg_queues(); return DM_SUCCESS; }

const af_rt_module_st *af_client_module(void) {
  static const af_rt_module_st s_stMod = {AF_MOD_CLIENT, "client", af__mod_init, af_client_start,
                                          NULL, af_client_stop, af_client_fini};
  return &s_stMod;
}
