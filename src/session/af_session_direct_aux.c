/**
 ******************************************************************************
 * @file    af_session_direct_aux.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   af_session 直连辅助：5 密钥 HKDF 派生、音频服务启停降级与敏感 JSON 应答。
 ******************************************************************************
 */

#define DM_LOG_MOD "session"

#include "af_session_internal.h"
#include "../input/af_input_int.h"
#include "../stream/af_stream_int.h"

#include <af_direct_proto.h>
#include <dm/crypto.h>
#include <mbedtls/hkdf.h>
#include <mbedtls/md.h>

#include <stdio.h>
#include <string.h>

int af__sess_derive_direct_keys(dm_out af_ses_direct_keys_st *pstK)
{
  static const char *const apcInfo[5] = {AF_DP_HKDF_INFO_VID_AUTH, AF_DP_HKDF_INFO_IN_I2M,
                                         AF_DP_HKDF_INFO_CTL_M2I, AF_DP_HKDF_INFO_AUD_M2I,
                                         AF_DP_HKDF_INFO_AUD_I2M};
  uint8 *apu8Out[5];
  const mbedtls_md_info_t *pstMd = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  uint32 i = 0u;

  if ((NULL == pstK) || (NULL == pstMd) || (DM_SUCCESS != dm_crypto_random(pstK->au8SidBe, 8u)) ||
      (DM_SUCCESS != dm_crypto_random(pstK->au8Master, 32u)))
  {
    return DM_FAILD;
  }
  apu8Out[0] = pstK->au8VidAuth;
  apu8Out[1] = pstK->au8KeyI2M;
  apu8Out[2] = pstK->au8KeyM2I;
  apu8Out[3] = pstK->au8AudM2I;
  apu8Out[4] = pstK->au8AudI2M;
  for (i = 0u; i < 5u; i++)
  {
    if (0 != mbedtls_hkdf(pstMd, pstK->au8SidBe, 8u, pstK->au8Master, 32u,
                          (const unsigned char *)apcInfo[i], strlen(apcInfo[i]), apu8Out[i], 32u))
    {
      return DM_FAILD;
    }
  }
  return DM_SUCCESS;
}

void af__sess_audio_start(dm_in const af_ses_direct_keys_st *pstK, dm_in bool_t bWantDown,
                          dm_io af_ses_direct_ok_resp_st *pstResp)
{
  af_audio_start_req_st stReq;
  af_audio_start_res_st stRes;
  int iRc = DM_FAILD;

  if ((NULL == pstK) || (NULL == pstResp))
  {
    return;
  }
  pstResp->u16AudioPort = 0u;
  pstResp->bAudioDown = DM_FALSE;
  pstResp->bAudioUp = DM_FALSE;
  pstResp->acAudioErr[0] = '\0';

  memset(&stReq, 0, sizeof(stReq));
  memset(&stRes, 0, sizeof(stRes));
  memcpy(stReq.au8SidBe, pstK->au8SidBe, sizeof(stReq.au8SidBe));
  memcpy(stReq.au8KeyM2I, pstK->au8AudM2I, sizeof(stReq.au8KeyM2I));
  memcpy(stReq.au8KeyI2M, pstK->au8AudI2M, sizeof(stReq.au8KeyI2M));
  stReq.bInitDownOn = bWantDown;

  iRc = af_audio_start(&stReq, &stRes);
  dm_secure_zero(&stReq, sizeof(stReq));
  if (DM_SUCCESS != iRc)
  {
    DM_LOG_WARN("af_audio_start degraded (rc=%d), continuing without audio", iRc);
    snprintf(pstResp->acAudioErr, sizeof(pstResp->acAudioErr), "audio_init_failed");
    return;
  }
  pstResp->u16AudioPort = stRes.u16AudioPort;
  pstResp->bAudioDown = stRes.bDownAvailable;
  pstResp->bAudioUp = af_audio_is_mic_sink_available();
  if ('\0' != stRes.acErr[0])
  {
    snprintf(pstResp->acAudioErr, sizeof(pstResp->acAudioErr), "%s", stRes.acErr);
  }
  else if (!stRes.bDownAvailable)
  {
    snprintf(pstResp->acAudioErr, sizeof(pstResp->acAudioErr), "no_output_device");
  }
}

void af__sess_audio_stop(void)
{
  af_audio_force_stop();
}

void af__sess_send_start_ok(dm_in uint64 u64ReplyId, dm_in const af_ses_direct_ok_resp_st *pstResp)
{
  yyjson_mut_doc *pstDoc = yyjson_mut_doc_new(dm_json_alc_sensitive());
  yyjson_mut_val *pstRoot = NULL;
  char *pcJson = NULL;
  size_t uLen = 0u;

  if (NULL == pstDoc)
  {
    af_https_send_err(u64ReplyId, 500u, "internal", "内存不足");
    return;
  }
  pstRoot = yyjson_mut_obj(pstDoc);
  yyjson_mut_doc_set_root(pstDoc, pstRoot);
  yyjson_mut_obj_add_bool(pstDoc, pstRoot, "ok", true);
  yyjson_mut_obj_add_strcpy(pstDoc, pstRoot, "session_id", pstResp->acSidHex);
  yyjson_mut_obj_add_uint(pstDoc, pstRoot, "video_port", pstResp->u16VideoPort);
  yyjson_mut_obj_add_uint(pstDoc, pstRoot, "input_port", pstResp->u16InputPort);
  yyjson_mut_obj_add_uint(pstDoc, pstRoot, "audio_port", pstResp->u16AudioPort);
  yyjson_mut_obj_add_bool(pstDoc, pstRoot, "audio_down", pstResp->bAudioDown ? true : false);
  yyjson_mut_obj_add_bool(pstDoc, pstRoot, "audio_up_available", pstResp->bAudioUp ? true : false);
  yyjson_mut_obj_add_strcpy(pstDoc, pstRoot, "audio_err", pstResp->acAudioErr);
  yyjson_mut_obj_add_strcpy(pstDoc, pstRoot, "master_key_b64", pstResp->acMasterB64);
  yyjson_mut_obj_add_uint(pstDoc, pstRoot, "width", pstResp->u16EncW);
  yyjson_mut_obj_add_uint(pstDoc, pstRoot, "height", pstResp->u16EncH);
  yyjson_mut_obj_add_uint(pstDoc, pstRoot, "fps", pstResp->u16Fps);
  yyjson_mut_obj_add_bool(pstDoc, pstRoot, "chroma444", pstResp->bChroma444 ? true : false);
  yyjson_mut_obj_add_bool(pstDoc, pstRoot, "no_cursor", pstResp->bNoCursor ? true : false);
  yyjson_mut_obj_add_strcpy(pstDoc, pstRoot, "tls_cert_sha256", pstResp->acCertSha);
  yyjson_mut_obj_add_str(pstDoc, pstRoot, "host_os", af_plat_host_os());

  pcJson = dm_json_write_mut_sensitive(pstDoc, &uLen);
  yyjson_mut_doc_free(pstDoc);
  if (NULL != pcJson)
  {
    (void)af_https_reply(u64ReplyId, 200u, pcJson, (uint32)uLen);
    dm_json_free_str_sensitive(pcJson);
  }
  else
  {
    af_https_send_err(u64ReplyId, 500u, "internal", "序列化应答失败");
  }
}

void af__sess_status_add_wired(dm_io yyjson_mut_doc *pstDoc, dm_io yyjson_mut_val *pstRoot)
{
  af_wired_addr_st astWired[AF_WIRED_ADDR_MAX];
  yyjson_mut_val *pstArr = yyjson_mut_arr(pstDoc);
  uint32 u32Cnt = af_plat_wired_addrs(astWired, AF_WIRED_ADDR_MAX);
  uint32 i = 0u;

  for (i = 0u; (i < u32Cnt) && (i < AF_WIRED_ADDR_MAX); i++)
  {
    yyjson_mut_val *pstO = yyjson_mut_obj(pstDoc);
    yyjson_mut_obj_add_strcpy(pstDoc, pstO, "ip", astWired[i].acIp);
    yyjson_mut_obj_add_strcpy(pstDoc, pstO, "if", astWired[i].acIfName);
    yyjson_mut_obj_add_str(pstDoc, pstO, "kind", af_plat_wired_kind_str(astWired[i].eKind));
    yyjson_mut_obj_add_uint(pstDoc, pstO, "rank", astWired[i].u32Rank);
    yyjson_mut_obj_add_bool(pstDoc, pstO, "ipv6", astWired[i].bIpv6 ? true : false);
    yyjson_mut_obj_add_bool(pstDoc, pstO, "link_local", astWired[i].bLinkLocal ? true : false);
    yyjson_mut_arr_add_val(pstArr, pstO);
  }
  yyjson_mut_obj_add_val(pstDoc, pstRoot, "wired_addrs", pstArr);
}

/* ============================ AF-094 只读诊断与受控 L3 追踪 RPC ============================ */

static void af__diag_add_stream(dm_io yyjson_mut_doc *pstDoc, dm_io yyjson_mut_val *pstRoot)
{
  af_stream_diag_snap_st stS;
  yyjson_mut_val *pstO = yyjson_mut_obj(pstDoc);

  af_stream_get_diag_snap(&stS);
  yyjson_mut_obj_add_int(pstDoc, pstO, "state", (int)stS.eState);
  yyjson_mut_obj_add_uint(pstDoc, pstO, "gen", stS.u64Gen);
  yyjson_mut_obj_add_uint(pstDoc, pstO, "disp_id", stS.u32DispId);
  yyjson_mut_obj_add_uint(pstDoc, pstO, "port", stS.u16VideoPort);
  yyjson_mut_obj_add_uint(pstDoc, pstO, "fps", stS.u16EffFps);
  yyjson_mut_obj_add_bool(pstDoc, pstO, "chroma444", stS.bChroma444 ? true : false);
  yyjson_mut_obj_add_bool(pstDoc, pstO, "peer", stS.bHasPeer ? true : false);
  yyjson_mut_obj_add_uint(pstDoc, pstO, "bitrate_bps", stS.u32CurBitrateBps);
  yyjson_mut_obj_add_uint(pstDoc, pstO, "tx_pkts", stS.u64TxPktCnt);
  yyjson_mut_obj_add_uint(pstDoc, pstO, "dropped_p", stS.u64DroppedPCnt);
  yyjson_mut_obj_add_uint(pstDoc, pstO, "send_again", stS.u64SendAgainCnt);
  yyjson_mut_obj_add_uint(pstDoc, pstO, "aead_fail", stS.u64AeadFailCnt);
  yyjson_mut_obj_add_uint(pstDoc, pstO, "replay_drop", stS.u64ReplayDropCnt);
  yyjson_mut_obj_add_uint(pstDoc, pstO, "idr_req", stS.u64IdrReqCnt);
  yyjson_mut_obj_add_val(pstDoc, pstRoot, "stream", pstO);
}

static void af__diag_add_input_audio(dm_io yyjson_mut_doc *pstDoc, dm_io yyjson_mut_val *pstRoot)
{
  af_input_diag_snap_st stIn;
  af_audio_stats_st stAud;
  yyjson_mut_val *pstIn = yyjson_mut_obj(pstDoc);
  yyjson_mut_val *pstAud = yyjson_mut_obj(pstDoc);

  af_input_get_diag_snap(&stIn);
  yyjson_mut_obj_add_bool(pstDoc, pstIn, "active", stIn.bActive ? true : false);
  yyjson_mut_obj_add_bool(pstDoc, pstIn, "trace", stIn.bTraceActive ? true : false);
  yyjson_mut_obj_add_uint(pstDoc, pstIn, "udp_rx", stIn.u64UdpRxPkts);
  yyjson_mut_obj_add_uint(pstDoc, pstIn, "dispatch_ev", stIn.u64DispatchEv);
  yyjson_mut_obj_add_uint(pstDoc, pstIn, "aead_fail", stIn.u64AeadFail);
  yyjson_mut_obj_add_uint(pstDoc, pstIn, "replay_drop", stIn.u64ReplayDrop);
  yyjson_mut_obj_add_uint(pstDoc, pstIn, "spsc_full", stIn.u64SpscFull);
  yyjson_mut_obj_add_uint(pstDoc, pstIn, "epoch_drop", stIn.u64EpochDrop);
  yyjson_mut_obj_add_uint(pstDoc, pstIn, "idr_req", stIn.u64IdrReq);
  yyjson_mut_obj_add_uint(pstDoc, pstIn, "wd_trig", stIn.u64WdTrig);
  yyjson_mut_obj_add_val(pstDoc, pstRoot, "input", pstIn);

  af_audio_get_stats(&stAud);
  yyjson_mut_obj_add_bool(pstDoc, pstAud, "active", stAud.bActive ? true : false);
  yyjson_mut_obj_add_bool(pstDoc, pstAud, "peer", stAud.bPeerLocked ? true : false);
  yyjson_mut_obj_add_uint(pstDoc, pstAud, "port", stAud.u16AudioPort);
  yyjson_mut_obj_add_bool(pstDoc, pstAud, "down_on", stAud.bWantDown ? true : false);
  yyjson_mut_obj_add_bool(pstDoc, pstAud, "cap_run", stAud.bCapRunning ? true : false);
  yyjson_mut_obj_add_bool(pstDoc, pstAud, "in_dtx", stAud.bInDtx ? true : false);
  yyjson_mut_obj_add_bool(pstDoc, pstAud, "up_on", stAud.bWantUp ? true : false);
  yyjson_mut_obj_add_bool(pstDoc, pstAud, "up_run", stAud.bUpRunning ? true : false);
  yyjson_mut_obj_add_uint(pstDoc, pstAud, "tx_data", stAud.u32TxDataPkts);
  yyjson_mut_obj_add_uint(pstDoc, pstAud, "pcm_drop", stAud.u32PcmDrops);
  yyjson_mut_obj_add_uint(pstDoc, pstAud, "rx_ctl", stAud.u32RxCtlPkts);
  yyjson_mut_obj_add_uint(pstDoc, pstAud, "auth_fail", stAud.u32RxAuthFails);
  yyjson_mut_obj_add_uint(pstDoc, pstAud, "replay_drop", stAud.u32RxReplayDrops);
  yyjson_mut_obj_add_uint(pstDoc, pstAud, "up_rx", stAud.u32RxDataPkts);
  yyjson_mut_obj_add_uint(pstDoc, pstAud, "up_plc", stAud.u32RxPlcFrames);
  yyjson_mut_obj_add_uint(pstDoc, pstAud, "up_jdrop", stAud.u32RxJitterDrops);
  yyjson_mut_obj_add_val(pstDoc, pstRoot, "audio", pstAud);
}

static void af__diag_add_plat(dm_io yyjson_mut_doc *pstDoc, dm_io yyjson_mut_val *pstRoot)
{
  af_plat_input_diag_st stPIn;
  af_plat_stream_diag_st stPStrm;
  yyjson_mut_val *pstIn = yyjson_mut_obj(pstDoc);
  yyjson_mut_val *pstSt = yyjson_mut_obj(pstDoc);

  memset(&stPIn, 0, sizeof(stPIn));
  memset(&stPStrm, 0, sizeof(stPStrm));
  af_plat_input_diag_get(&stPIn);
  af_plat_stream_diag_get(&stPStrm);

  yyjson_mut_obj_add_uint(pstDoc, pstIn, "mouse", stPIn.u64MouseEv);
  yyjson_mut_obj_add_uint(pstDoc, pstIn, "drag", stPIn.u64DragEv);
  yyjson_mut_obj_add_uint(pstDoc, pstIn, "scroll", stPIn.u64ScrollEv);
  yyjson_mut_obj_add_uint(pstDoc, pstIn, "key", stPIn.u64KeyEv);
  yyjson_mut_obj_add_uint(pstDoc, pstIn, "touch", stPIn.u64TouchEv);
  yyjson_mut_obj_add_uint(pstDoc, pstIn, "fail", stPIn.u64InjectFail);
  yyjson_mut_obj_add_uint(pstDoc, pstIn, "overlay_skip", stPIn.u64OverlaySkip);
  yyjson_mut_obj_add_uint(pstDoc, pstIn, "ax_penetrate", stPIn.u64AxPenetrate);
  yyjson_mut_obj_add_bool(pstDoc, pstIn, "trace", stPIn.bTraceActive ? true : false);
  yyjson_mut_obj_add_val(pstDoc, pstRoot, "plat_input", pstIn);

  yyjson_mut_obj_add_bool(pstDoc, pstSt, "active", stPStrm.bActive ? true : false);
  yyjson_mut_obj_add_uint(pstDoc, pstSt, "enc_w", stPStrm.u32EncW);
  yyjson_mut_obj_add_uint(pstDoc, pstSt, "enc_h", stPStrm.u32EncH);
  yyjson_mut_obj_add_bool(pstDoc, pstSt, "chroma444", stPStrm.bChroma444 ? true : false);
  yyjson_mut_obj_add_uint(pstDoc, pstSt, "cap", stPStrm.u64FramesCap);
  yyjson_mut_obj_add_uint(pstDoc, pstSt, "enc", stPStrm.u64FramesEnc);
  yyjson_mut_obj_add_uint(pstDoc, pstSt, "drop", stPStrm.u64FramesDrop);
  yyjson_mut_obj_add_uint(pstDoc, pstSt, "idr_req", stPStrm.u64IdrReq);
  yyjson_mut_obj_add_uint(pstDoc, pstSt, "idr_out", stPStrm.u64IdrOut);
  yyjson_mut_obj_add_uint(pstDoc, pstSt, "idle_sharp", stPStrm.u64IdleSharp);
  yyjson_mut_obj_add_uint(pstDoc, pstSt, "switch_cnt", stPStrm.u64SwitchCnt);
  yyjson_mut_obj_add_uint(pstDoc, pstSt, "err_cnt", stPStrm.u64ErrCnt);
  yyjson_mut_obj_add_val(pstDoc, pstRoot, "plat_stream", pstSt);
}

static int af__on_cli_diag(dm_io void *pvArg)
{
  dm_link_msg_st *pstMsg = (dm_link_msg_st *)pvArg;
  dm_reply_st stReply;
  yyjson_mut_doc *pstDoc = NULL;
  yyjson_mut_val *pstRoot = NULL;
  char *pcJson = NULL;
  size_t uLen = 0u;

  if (DM_SUCCESS != dm_reply_take(pstMsg, &stReply))
  {
    return DM_SUCCESS;
  }
  pstDoc = yyjson_mut_doc_new(dm_json_alc());
  if (NULL == pstDoc)
  {
    static const char kOom[] = "{\"ok\":false,\"error\":\"oom\"}";
    (void)dm_reply_send(&stReply, DM_ALLOC, kOom, (uint32)(sizeof(kOom) - 1u));
    return DM_SUCCESS;
  }
  pstRoot = yyjson_mut_obj(pstDoc);
  yyjson_mut_doc_set_root(pstDoc, pstRoot);
  yyjson_mut_obj_add_str(pstDoc, pstRoot, "host_os", af_plat_host_os());
  yyjson_mut_obj_add_str(pstDoc, pstRoot, "version", AF_VERSION);
  yyjson_mut_obj_add_bool(pstDoc, pstRoot, "direct_active",
                          af_ses_direct_is_active() ? true : false);
  af__diag_add_stream(pstDoc, pstRoot);
  af__diag_add_input_audio(pstDoc, pstRoot);
  af__diag_add_plat(pstDoc, pstRoot);
  pcJson = dm_json_write_mut(pstDoc, &uLen);
  yyjson_mut_doc_free(pstDoc);
  if (NULL != pcJson)
  {
    (void)dm_reply_send(&stReply, DM_SUCCESS, pcJson, (uint32)uLen);
    dm_json_free_str(pcJson);
  }
  else
  {
    static const char kFail[] = "{\"ok\":false,\"error\":\"serialize\"}";
    (void)dm_reply_send(&stReply, DM_FAILD, kFail, (uint32)(sizeof(kFail) - 1u));
  }
  return DM_SUCCESS;
}

static int af__apply_trace_target(dm_in const char *pcMod, dm_in uint32 u32Sec,
                                  dm_out int *piPlatRc)
{
  *piPlatRc = DM_SUCCESS;
  if (0 == strcmp(pcMod, "off"))
  {
    (void)af_input_trace_set(0u);
    *piPlatRc = af_plat_trace_set("off", 0u);
    return DM_SUCCESS;
  }
  if (0 == strcmp(pcMod, "input"))
  {
    return af_input_trace_set(u32Sec);
  }
  if ((0 == strcmp(pcMod, "mac_touch")) || (0 == strcmp(pcMod, "win_inject")))
  {
    *piPlatRc = af_plat_trace_set(pcMod, u32Sec);
    return *piPlatRc;
  }
  if (0 == strcmp(pcMod, "all"))
  {
    (void)af_input_trace_set(u32Sec);
    *piPlatRc = af_plat_trace_set("all", u32Sec);
    return DM_SUCCESS;
  }
  return DM_INVALID;
}

static int af__on_cli_trace(dm_io void *pvArg)
{
  dm_link_msg_st *pstMsg = (dm_link_msg_st *)pvArg;
  dm_reply_st stReply;
  yyjson_doc *pstDoc = NULL;
  char acMod[24] = "off";
  uint32 u32Sec = 60u;
  int iErr = 0;
  int iRc = DM_SUCCESS;
  int iPlatRc = DM_SUCCESS;
  char acResp[160];
  int iN = 0;

  if (DM_SUCCESS != dm_reply_take(pstMsg, &stReply))
  {
    return DM_SUCCESS;
  }
  if ((NULL != pstMsg->pu8Data) && (pstMsg->u32Len > 0u))
  {
    pstDoc = dm_json_read((const char *)pstMsg->pu8Data, pstMsg->u32Len, 4096u, &iErr);
  }
  if ((NULL != pstDoc) && yyjson_is_obj(yyjson_doc_get_root(pstDoc)))
  {
    yyjson_val *pstRoot = yyjson_doc_get_root(pstDoc);
    const char *pcM = yyjson_get_str(yyjson_obj_get(pstRoot, "mod"));
    yyjson_val *pstS = yyjson_obj_get(pstRoot, "sec");
    if ((NULL != pcM) && ('\0' != pcM[0]))
    {
      snprintf(acMod, sizeof(acMod), "%s", pcM);
    }
    if ((NULL != pstS) && yyjson_is_uint(pstS))
    {
      uint64 u64V = yyjson_get_uint(pstS);
      u32Sec = (u64V > (uint64)AF_DIAG_L3_MAX_SEC) ? AF_DIAG_L3_MAX_SEC : (uint32)u64V;
    }
  }
  if (NULL != pstDoc)
  {
    yyjson_doc_free(pstDoc);
  }
  if (0 == strcmp(acMod, "off"))
  {
    u32Sec = 0u;
  }
  iRc = af__apply_trace_target(acMod, u32Sec, &iPlatRc);
  DM_LOG_INFO("session.trace set (mod=%s sec=%u rc=%d plat_rc=%d)", acMod, (unsigned)u32Sec, iRc,
              iPlatRc);
  iN = snprintf(acResp, sizeof(acResp),
                "{\"ok\":%s,\"mod\":\"%s\",\"sec\":%u,\"rc\":%d,\"plat_rc\":%d}",
                (DM_SUCCESS == iRc) ? "true" : "false", acMod, (unsigned)u32Sec, iRc, iPlatRc);
  if (iN > 0)
  {
    (void)dm_reply_send(&stReply, iRc, acResp, (uint32)iN);
  }
  return DM_SUCCESS;
}

int af__sess_diag_register(void)
{
  static const dm_iface_st stCliDiag = {
      .uiLinkID = AF_LINK_CLI_DIAG,
      .pcName = "session.diag",
      .u32Roles = AF_ROLE_CLI | DM_ROLE_DIAG,
      .u32Flags = DM_IFACE_DIAG,
      .pcDesc = "Read-only direct session, stream, input, audio and platform DFX snapshot",
      .pcArgs = NULL};
  static const dm_iface_st stCliTrace = {
      .uiLinkID = AF_LINK_CLI_TRACE,
      .pcName = "session.trace",
      .u32Roles = AF_ROLE_CLI | DM_ROLE_DIAG,
      .u32Flags = DM_IFACE_MUTATE | DM_IFACE_DIAG,
      .pcDesc = "Toggle auto-expiring L3 diagnostic trace (<=300s)",
      .pcArgs = "{\"mod\":\"input|mac_touch|win_inject|all|off\",\"sec\":60}"};

  return ((DM_SUCCESS == dm_link_register_handler(AF_LINK_CLI_DIAG, af__on_cli_diag, NULL, NULL)) &&
          (DM_SUCCESS == dm_iface_register(&stCliDiag)) &&
          (DM_SUCCESS ==
           dm_link_register_handler(AF_LINK_CLI_TRACE, af__on_cli_trace, NULL, NULL)) &&
          (DM_SUCCESS == dm_iface_register(&stCliTrace)))
             ? DM_SUCCESS
             : DM_FAILD;
}
