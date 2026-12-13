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
