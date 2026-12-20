/**
 * @file    af_client_cards.c
 * @brief   30 项同步命令路由、卡片聚合刷新（43 字段）、HUD 控制与 WebView 反向回调组装。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "cli_cards"

#include "af_client_internal.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define AF_HUD_RECT_MAX 32u

typedef struct af__cmd_job { uint64 u64ReqId; char acCmd[64], acDevId[AF_CLI_ID_MAX]; char *pcArgs; size_t uArgsLen; } af__cmd_job_st;
static void af__cp(dm_out char *pcD, dm_in size_t uC, dm_in const char *pcS) {
  if ((NULL != pcD) && (uC > 0u)) { (void)snprintf(pcD, uC, "%s", (NULL != pcS) ? pcS : ""); }
}
static bool_t af__cap_codec444(void) {
  bool_t bCap = DM_FALSE;
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_lock(&g_stAfCli.stStoreMtx); }
  bCap = g_stAfCli.stCaps.bCodec444;
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_unlock(&g_stAfCli.stStoreMtx); }
  return bCap;
}
static bool_t af__ieq(dm_in const char *pcA, dm_in const char *pcB) {
  size_t i = 0u;
  if ((NULL == pcA) || (NULL == pcB)) { return DM_FALSE; }
  for (i = 0u; ('\0' != pcA[i]) && ('\0' != pcB[i]); i++) {
    if (tolower((unsigned char)pcA[i]) != tolower((unsigned char)pcB[i])) { return DM_FALSE; }
  }
  return (pcA[i] == pcB[i]) ? DM_TRUE : DM_FALSE;
}
static bool_t af__jb(dm_in yyjson_val *pstO, dm_in const char *pcK, dm_in bool_t bDef) {
  yyjson_val *pstV = (NULL != pstO) ? yyjson_obj_get(pstO, pcK) : NULL;
  return yyjson_is_bool(pstV) ? (yyjson_get_bool(pstV) ? DM_TRUE : DM_FALSE) : bDef;
}
static const char *af__js(dm_in yyjson_val *pstO, dm_in const char *pcK) {
  return (NULL != pstO) ? yyjson_get_str(yyjson_obj_get(pstO, pcK)) : NULL;
}
static void af__add_opt_s(dm_io yyjson_mut_doc *pstD, dm_io yyjson_mut_val *pstO, dm_in const char *pcK, dm_in const char *pcV) {
  if ((NULL != pcV) && ('\0' != pcV[0])) { (void)yyjson_mut_obj_add_strcpy(pstD, pstO, pcK, pcV); }
  else { (void)yyjson_mut_obj_add_null(pstD, pstO, pcK); }
}
static void af__add_cp(dm_io yyjson_mut_doc *pstD, dm_io yyjson_mut_val *pstO, dm_in yyjson_val *pstSt, dm_in const char *pcK, dm_in bool_t bArr) {
  yyjson_val *pstV = (NULL != pstSt) ? yyjson_obj_get(pstSt, pcK) : NULL;
  yyjson_mut_val *pstC = ((NULL != pstV) && (bArr ? yyjson_is_arr(pstV) : yyjson_is_obj(pstV))) ? yyjson_val_mut_copy(pstD, pstV) : NULL;
  if (NULL != pstC) { (void)yyjson_mut_obj_add_val(pstD, pstO, pcK, pstC); }
  else if (bArr) { (void)yyjson_mut_obj_add_val(pstD, pstO, pcK, yyjson_mut_arr(pstD)); }
  else { (void)yyjson_mut_obj_add_null(pstD, pstO, pcK); }
}
static bool_t af__has_pw(dm_in const char *pcId, dm_in bool_t bFallback) {
  char acTmp[260]; bool_t bOk = DM_FALSE;
  if (NULL == g_stAfCli.stOps.pfSecretGet) { return bFallback; }
  memset(acTmp, 0, sizeof(acTmp));
  if ((DM_SUCCESS == af_cli_secret_get_pw(pcId, acTmp, sizeof(acTmp))) && ('\0' != acTmp[0])) { bOk = DM_TRUE; }
  dm_mem_zeroize(acTmp, sizeof(acTmp));
  return bOk;
}
static void af__reply_raw(dm_in uint64 u64Id, dm_in const char *pcJ) {
  if (NULL != g_stAfCli.stOps.pfCmdReply) { g_stAfCli.stOps.pfCmdReply(u64Id, (NULL != pcJ) ? pcJ : "{\"ok\":false}"); }
}
static void af__reply_doc(dm_in uint64 u64Id, dm_io yyjson_mut_doc *pstD) {
  char *pcJ = af_json_write_mut(pstD, NULL); yyjson_mut_doc_free(pstD);
  af__reply_raw(u64Id, (NULL != pcJ) ? pcJ : "{\"ok\":false,\"err\":{\"code\":\"internal\"}}");
  if (NULL != pcJ) { af_json_free_str(pcJ); }
}
static void af__reply_ok_null(dm_in uint64 u64Id) { af__reply_raw(u64Id, "{\"ok\":true,\"data\":null}"); }
static void af__reply_err(dm_in uint64 u64Id, dm_in const char *pcCode, dm_in const char *pcMsg) {
  yyjson_mut_doc *pstD = yyjson_mut_doc_new(af_json_alc()); yyjson_mut_val *pstR = NULL, *pstE = NULL;
  if (NULL == pstD) { af__reply_raw(u64Id, "{\"ok\":false,\"err\":{\"code\":\"internal\"}}"); return; }
  pstR = yyjson_mut_obj(pstD); pstE = yyjson_mut_obj(pstD); yyjson_mut_doc_set_root(pstD, pstR);
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "ok", false);
  (void)yyjson_mut_obj_add_str(pstD, pstE, "code", (NULL != pcCode) ? pcCode : "internal");
  (void)yyjson_mut_obj_add_str(pstD, pstE, "message", (NULL != pcMsg) ? pcMsg : "操作失败");
  (void)yyjson_mut_obj_add_val(pstD, pstR, "err", pstE);
  af__reply_doc(u64Id, pstD);
}
static bool_t af__new_ok_doc(dm_in uint64 u64Id, dm_out yyjson_mut_doc **ppD, dm_out yyjson_mut_val **ppR) {
  *ppD = yyjson_mut_doc_new(af_json_alc());
  if (NULL == *ppD) { af__reply_err(u64Id, "internal", "内存不足"); return DM_FALSE; }
  *ppR = yyjson_mut_obj(*ppD); yyjson_mut_doc_set_root(*ppD, *ppR);
  (void)yyjson_mut_obj_add_bool(*ppD, *ppR, "ok", true);
  return DM_TRUE;
}
static af_cli_dev_st *af__snap_devs(dm_out uint32 *pu32N) {
  af_cli_dev_st *pastD = (af_cli_dev_st *)dm_calloc_tag(AF_CLI_MAX_DEVS, sizeof(*pastD), AF_TAG_CLIENT_CORE);
  *pu32N = (NULL != pastD) ? af_cli_store_snapshot(pastD, AF_CLI_MAX_DEVS) : 0u;
  return pastD;
}
static void af__free_devs(dm_io af_cli_dev_st *pastD) {
  if (NULL != pastD) { dm_mem_zeroize(pastD, AF_CLI_MAX_DEVS * sizeof(*pastD)); dm_free_tag(pastD); }
}
static void af__reply_http_err(dm_in uint64 u64Id, dm_in int iRc, dm_in const af_cli_http_resp_st *pstResp, dm_in const char *pcDef) {
  if (AF_ERR_CLI_MITM == iRc) { af__reply_err(u64Id, "mitm", "证书指纹校验失败"); return; }
  if (AF_ERR_CLI_TIMEOUT == iRc) { af__reply_err(u64Id, "timeout", "操作超时，请重试"); return; }
  if (DM_SUCCESS != iRc) { af__reply_err(u64Id, "offline", "目标电脑离线或不可达"); return; }
  if ((NULL != pstResp) && (NULL != pstResp->pu8Body) && (pstResp->u32BodyLen > 0u)) {
    yyjson_doc *pstD = af_json_read((const char *)pstResp->pu8Body, pstResp->u32BodyLen, 65536u, NULL);
    yyjson_val *pstR = (NULL != pstD) ? yyjson_doc_get_root(pstD) : NULL;
    const char *pcC = yyjson_is_obj(pstR) ? af__js(pstR, "code") : NULL;
    const char *pcM = yyjson_is_obj(pstR) ? af__js(pstR, "error") : NULL;
    if ((NULL == pcM) && yyjson_is_obj(pstR)) { pcM = af__js(pstR, "message"); }
    if ((NULL != pcC) && ('\0' != pcC[0])) { af__reply_err(u64Id, pcC, (NULL != pcM) ? pcM : pcDef); yyjson_doc_free(pstD); return; }
    if (NULL != pstD) { yyjson_doc_free(pstD); }
  }
  if ((NULL != pstResp) && (401u == pstResp->u32Status)) { af__reply_err(u64Id, "unauthorized", "配对已失效"); return; }
  af__reply_err(u64Id, "internal", pcDef);
}
static int af__dev_http_req(dm_io af_cli_dev_st *pstDev, dm_in const char *pcM, dm_in const char *pcPath,
                            dm_in const char *pcBody, dm_out af_cli_http_resp_st *pstResp) {
  char acTok[AF_CLI_TOKEN_MAX]; const char *apcTry[AF_CLI_MAX_ADDRS + 1u];
  uint32 u32Try = 0u, i = 0u; int iLast = AF_ERR_CLI_OFFLINE;
  memset(pstResp, 0, sizeof(*pstResp)); memset(acTok, 0, sizeof(acTok));
  (void)af_cli_secret_get_token(pstDev->acId, acTok, sizeof(acTok));
  if ('\0' != pstDev->acLastAddr[0]) { apcTry[u32Try++] = pstDev->acLastAddr; }
  for (i = 0u; (i < pstDev->u32AddrCnt) && (i < AF_CLI_MAX_ADDRS); i++) {
    if (('\0' != pstDev->aacAddrs[i][0]) && (0 != strcmp(pstDev->aacAddrs[i], pstDev->acLastAddr))) { apcTry[u32Try++] = pstDev->aacAddrs[i]; }
  }
  for (i = 0u; i < u32Try; i++) {
    af_cli_http_req_st stReq; memset(&stReq, 0, sizeof(stReq));
    stReq.pcMethod = pcM; stReq.pcAddr = apcTry[i]; stReq.pcPath = pcPath;
    stReq.pcBearer = ('\0' != acTok[0]) ? acTok : NULL;
    stReq.pu8Body = (NULL != pcBody) ? (const uint8 *)pcBody : NULL;
    stReq.u32BodyLen = (NULL != pcBody) ? (uint32)strlen(pcBody) : 0u;
    stReq.pcPinFp = pstDev->acFp; stReq.u32ConnMs = 2000u; stReq.u32ReadMs = 5000u;
    iLast = af_cli_http_req(&stReq, pstResp);
    if (DM_SUCCESS == iLast) {
      if (0 != strcmp(pstDev->acLastAddr, apcTry[i])) { af__cp(pstDev->acLastAddr, sizeof(pstDev->acLastAddr), apcTry[i]); (void)af_cli_store_upsert(pstDev, NULL); }
      break;
    }
    af_cli_http_resp_free(pstResp);
  }
  dm_mem_zeroize(acTok, sizeof(acTok));
  return iLast;
}
static void af__card_tail(dm_io yyjson_mut_doc *pstD, dm_io yyjson_mut_val *pstO, dm_in const af_cli_dev_st *pstDev, dm_in yyjson_val *pstSt) {
  const char *pcOs = af__js(pstSt, "host_os"), *pcDm = af__js(pstSt, "default_display_mode");
  const char *pcRole = af__js(pstSt, "display_main_role"), *pcSide = af__js(pstSt, "ipad_side");
  yyjson_val *pstC = (NULL != pstSt) ? yyjson_obj_get(pstSt, "capabilities") : NULL;
  bool_t bWL = DM_FALSE, bVd = DM_FALSE, bNt = DM_FALSE, bRem = DM_FALSE;
  if ((NULL == pcOs) || ('\0' == pcOs[0])) { pcOs = pstDev->acHostOs; }
  bWL = (af__ieq(pcOs, "windows") || af__ieq(pcOs, "linux")) ? DM_TRUE : DM_FALSE;
  bVd = (yyjson_is_obj(pstC) && yyjson_is_bool(yyjson_obj_get(pstC, "virtual_display")))
            ? (yyjson_get_bool(yyjson_obj_get(pstC, "virtual_display")) ? DM_TRUE : DM_FALSE) : (!bWL);
  bNt = (yyjson_is_obj(pstC) && af__jb(pstC, "native_touch", DM_FALSE)) ? DM_TRUE : DM_FALSE;
  bRem = (pstDev->bCanRemote || af__ieq(pcOs, "linux")) ? DM_TRUE : DM_FALSE;
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "can_remote", bRem ? true : false);
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "password_saved", af__has_pw(pstDev->acId, pstDev->bPasswordSaved) ? true : false);
  af__add_cp(pstD, pstO, pstSt, "keyboard", DM_FALSE); af__add_cp(pstD, pstO, pstSt, "keyboard_pair", DM_FALSE);
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "keyboard_auto", af__jb(pstSt, "keyboard_auto", DM_FALSE) ? true : false);
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "keyboard_taking", af__jb(pstSt, "keyboard_taking", DM_FALSE) ? true : false);
  af__add_opt_s(pstD, pstO, "keyboard_error", af__js(pstSt, "keyboard_error"));
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "keyboard_released", af__jb(pstSt, "keyboard_released", DM_FALSE) ? true : false);
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "chroma444",
                                af_cli_store_effective_chroma444(pstDev, af__cap_codec444()) ? true : false);
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "mic_enabled", pstDev->bMicEnabled ? true : false);
  (void)yyjson_mut_obj_add_str(pstD, pstO, "mode", "daily"); af__add_opt_s(pstD, pstO, "host_os", pcOs);
  af__add_cp(pstD, pstO, pstSt, "capabilities", DM_FALSE);
  (void)yyjson_mut_obj_add_str(pstD, pstO, "default_display_mode", ((NULL != pcDm) && (0 == strcmp(pcDm, "mirror"))) ? "mirror" : "extend");
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "supportsVirtualDisplay", bVd ? true : false);
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "nativeTouch", bNt ? true : false);
  af__add_opt_s(pstD, pstO, "active_mode", af__js(pstSt, "active_mode")); af__add_opt_s(pstD, pstO, "active_device_id", af__js(pstSt, "active_device_id"));
  (void)yyjson_mut_obj_add_uint(pstD, pstO, "display_count", (NULL != pstSt) ? yyjson_get_uint(yyjson_obj_get(pstSt, "display_count")) : 0u);
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "display_mirrored", af__jb(pstSt, "display_mirrored", DM_FALSE) ? true : false);
  (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "display_main_role", (NULL != pcRole) ? pcRole : "");
  (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "ipad_side", (NULL != pcSide) ? pcSide : "");
  (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "fingerprint", pstDev->acFp);
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "is_self", af_cli_is_self_fp(pstDev->acFp) ? true : false);
}
yyjson_mut_val *af_cli_cards_build_card(dm_io yyjson_mut_doc *pstD, dm_in const af_cli_dev_st *pstDev,
                                        dm_in const af_cli_card_meta_st *pstMeta, dm_in yyjson_val *pstSt) {
  yyjson_mut_val *pstO = yyjson_mut_obj(pstD);
  const char *pcState = ((NULL != pstMeta) && (NULL != pstMeta->pcState)) ? pstMeta->pcState : "offline";
  const char *pcRsn = ((NULL != pstMeta) && (NULL != pstMeta->pcReason)) ? pstMeta->pcReason : "";
  const char *pcDet = ((NULL != pstMeta) && (NULL != pstMeta->pcDetail)) ? pstMeta->pcDetail : "";
  const char *pcAddr = ('\0' != pstDev->acLastAddr[0]) ? pstDev->acLastAddr : ((pstDev->u32AddrCnt > 0u) ? pstDev->aacAddrs[0] : "");
  if (NULL == pstO) { return NULL; }
  if (0 != strcmp(pcState, "probing")) { af_cli_store_set_state(pstDev->acId, pcState); }
  (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "id", pstDev->acId); (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "name", pstDev->acName);
  (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "addr", pcAddr); (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "state", pcState);
  (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "reason", pcRsn); (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "detail", pcDet);
  af__add_opt_s(pstD, pstO, "showing", af__js(pstSt, "showing"));
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "showing_me", af__jb(pstSt, "showing_me", DM_FALSE) ? true : false);
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "showing_other", af__jb(pstSt, "showing_other", DM_FALSE) ? true : false);
  af__add_opt_s(pstD, pstO, "version", af__js(pstSt, "version")); af__add_opt_s(pstD, pstO, "scale", af__js(pstSt, "scale"));
  af__add_cp(pstD, pstO, pstSt, "scales", DM_TRUE);
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "scale_busy", af__jb(pstSt, "scale_busy", DM_FALSE) ? true : false);
  af__add_opt_s(pstD, pstO, "scale_error", af__js(pstSt, "scale_error")); af__add_opt_s(pstD, pstO, "restart_error", af__js(pstSt, "restart_error"));
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "filevault", af__jb(pstSt, "filevault", pstDev->bFileVault) ? true : false);
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "auto_login", af__jb(pstSt, "auto_login", DM_FALSE) ? true : false);
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "auto_restart", af__jb(pstSt, "auto_restart", DM_FALSE) ? true : false);
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "remote_login", af__jb(pstSt, "remote_login", DM_FALSE) ? true : false);
  af__card_tail(pstD, pstO, pstDev, pstSt);
  return pstO;
}
static af_cli_card_meta_st af__cached_meta(dm_in const char *pcState) {
  af_cli_card_meta_st stM = {pcState, "", "设备离线或不在同一局域网"};
  if (0 == strcmp(pcState, "unlock")) { stM.pcReason = "screen_locked"; stM.pcDetail = "电脑已锁屏，点击解锁"; }
  else if (0 == strcmp(pcState, "attention")) { stM.pcReason = "unpaired"; stM.pcDetail = "配对已失效，请重新配对"; }
  else if (0 == strcmp(pcState, "showing")) { stM.pcDetail = "正在显示"; }
  else if (0 == strcmp(pcState, "connecting")) { stM.pcDetail = "正在连接"; }
  else if (0 == strcmp(pcState, "online")) { stM.pcDetail = "点一下开始使用"; }
  else if (0 == strcmp(pcState, "probing")) { stM.pcDetail = "正在检测设备状态"; }
  return stM;
}
static void af__cmd_cards_cached(dm_in uint64 u64Id) {
  uint32 u32N = 0u, i = 0u; af_cli_dev_st *pastD = af__snap_devs(&u32N);
  yyjson_mut_doc *pstD = NULL; yyjson_mut_val *pstR = NULL, *pstA = NULL;
  if ((NULL == pastD) || (!af__new_ok_doc(u64Id, &pstD, &pstR))) { af__free_devs(pastD); return; }
  pstA = yyjson_mut_arr(pstD);
  for (i = 0u; i < u32N; i++) {
    char acSt[16], *pcJson = NULL; yyjson_doc *pstRD = NULL; yyjson_val *pstSt = NULL;
    bool_t bHit = af_cli_cards_cache_get(pastD[i].acId, acSt, sizeof(acSt), &pcJson);
    const char *pcS = bHit ? (('\0' != acSt[0]) ? acSt : "offline") : (af_cli_is_self_fp(pastD[i].acFp) ? "online" : "probing");
    af_cli_card_meta_st stM = af__cached_meta(pcS); yyjson_mut_val *pstC = NULL;
    if (NULL != pcJson) { pstRD = af_json_read(pcJson, strlen(pcJson), 65536u, NULL); dm_free_tag(pcJson); }
    else if (!bHit) {
      const char *pcSyn = ((!pastD[i].bDirectCapSet) || pastD[i].bSupportsDirect) ? "{\"capabilities\":{\"direct\":true}}" : "{\"capabilities\":{\"direct\":false}}";
      pstRD = af_json_read(pcSyn, strlen(pcSyn), 256u, NULL);
    }
    pstSt = (NULL != pstRD) ? yyjson_doc_get_root(pstRD) : NULL;
    pstC = af_cli_cards_build_card(pstD, &pastD[i], &stM, yyjson_is_obj(pstSt) ? pstSt : NULL);
    if (NULL != pstRD) { yyjson_doc_free(pstRD); }
    if (NULL != pstC) { (void)yyjson_mut_arr_append(pstA, pstC); }
  }
  (void)yyjson_mut_obj_add_val(pstD, pstR, "data", pstA); af__free_devs(pastD); af__reply_doc(u64Id, pstD);
}
static void af__cmd_cards(dm_in uint64 u64Id) {
  uint32 u32N = 0u, i = 0u; af_cli_dev_st *pastD = af__snap_devs(&u32N);
  af_cli_cards_probe_res_st *pastRes = NULL; yyjson_mut_doc *pstD = NULL; yyjson_mut_val *pstR = NULL, *pstA = NULL;
  if ((NULL == pastD) || (!af__new_ok_doc(u64Id, &pstD, &pstR))) { af__free_devs(pastD); return; }
  if (u32N > 0u) {
    pastRes = (af_cli_cards_probe_res_st *)dm_calloc_tag(u32N, sizeof(*pastRes), AF_TAG_CLIENT_CORE);
    if (NULL == pastRes) { yyjson_mut_doc_free(pstD); af__free_devs(pastD); af__reply_err(u64Id, "internal", "内存不足"); return; }
    af_cli_cards_probe_parallel(pastD, u32N, pastRes);
  }
  pstA = yyjson_mut_arr(pstD);
  for (i = 0u; i < u32N; i++) {
    yyjson_mut_val *pstC = af_cli_cards_eval_card(pstD, &pastD[i], pastRes[i].iRc, &pastRes[i].stResp);
    af_cli_http_resp_free(&pastRes[i].stResp);
    if (NULL != pstC) { (void)yyjson_mut_arr_append(pstA, pstC); }
  }
  if (NULL != pastRes) { dm_free_tag(pastRes); }
  (void)yyjson_mut_obj_add_val(pstD, pstR, "data", pstA); af__free_devs(pastD); af__reply_doc(u64Id, pstD);
}
static void af__cmd_card(dm_in uint64 u64Id, dm_in yyjson_val *pstArgs) {
  af_cli_dev_st stDev; af_cli_http_resp_st stResp; yyjson_mut_doc *pstD = NULL; yyjson_mut_val *pstR = NULL; int iRc = 0;
  if (DM_SUCCESS != af_cli_store_find(af__js(pstArgs, "id"), &stDev)) { af__reply_err(u64Id, "not_found", "找不到这台设备"); return; }
  if (!af__new_ok_doc(u64Id, &pstD, &pstR)) { return; }
  iRc = af__dev_http_req(&stDev, "GET", "/status", NULL, &stResp);
  (void)yyjson_mut_obj_add_val(pstD, pstR, "data", af_cli_cards_eval_card(pstD, &stDev, iRc, &stResp));
  af_cli_http_resp_free(&stResp); af__reply_doc(u64Id, pstD);
}
static void af__cmd_discover(dm_in uint64 u64Id) {
  af_cli_mdns_item_st *pastIt = (af_cli_mdns_item_st *)dm_calloc_tag(AF_CLI_MAX_DEVS, sizeof(*pastIt), AF_TAG_CLIENT_CORE);
  yyjson_mut_doc *pstD = NULL; yyjson_mut_val *pstR = NULL, *pstA = NULL; uint32 u32Cnt = 0u, i = 0u;
  if ((NULL == pastIt) || (!af__new_ok_doc(u64Id, &pstD, &pstR))) { if (NULL != pastIt) { dm_free_tag(pastIt); } return; }
  (void)af_cli_store_refresh_self_fp(NULL, 0u);
  if (NULL != g_stAfCli.stOps.pfMdnsBrowse) { (void)g_stAfCli.stOps.pfMdnsBrowse(1500u, pastIt, AF_CLI_MAX_DEVS, &u32Cnt); }
  pstA = yyjson_mut_arr(pstD);
  for (i = 0u; (i < u32Cnt) && (i < AF_CLI_MAX_DEVS); i++) {
    yyjson_mut_val *pstO = NULL, *pstAs = NULL;
    const char *pcP = (pastIt[i].u32AddrCnt > 0u) ? pastIt[i].aacAddrs[0] : "";
    uint32 j = 0u;
    if (af_cli_is_self_mdns_item(&pastIt[i])) { continue; }
    pstO = yyjson_mut_obj(pstD);
    pstAs = yyjson_mut_arr(pstD);
    if ((NULL == pstO) || (NULL == pstAs)) { continue; }
    (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "name", pastIt[i].acName); (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "addr", pcP);
    for (j = 0u; (j < pastIt[i].u32AddrCnt) && (j < AF_CLI_MAX_ADDRS); j++) { (void)yyjson_mut_arr_add_strcpy(pstD, pstAs, pastIt[i].aacAddrs[j]); }
    (void)yyjson_mut_obj_add_val(pstD, pstO, "addrs", pstAs); (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "host_os", pastIt[i].acHostOs);
    (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "fingerprint", pastIt[i].acFpHint);
    (void)yyjson_mut_obj_add_bool(pstD, pstO, "is_self", false); (void)yyjson_mut_arr_append(pstA, pstO);
  }
  (void)yyjson_mut_obj_add_val(pstD, pstR, "data", pstA); dm_free_tag(pastIt); af__reply_doc(u64Id, pstD);
}
static void af__cmd_pair(dm_in uint64 u64Id, dm_in const char *pcArgsJson) {
  yyjson_doc *pstD = (NULL != pcArgsJson) ? af_json_read_sensitive(pcArgsJson, strlen(pcArgsJson), 65536u, NULL) : NULL;
  yyjson_val *pstR = (NULL != pstD) ? yyjson_doc_get_root(pstD) : NULL;
  af_cli_dev_st stDev; char acErr[48]; int iRc = AF_ERR_CLI_BAD_ARG;
  yyjson_mut_doc *pstO = NULL; yyjson_mut_val *pstOR = NULL;
  memset(&stDev, 0, sizeof(stDev)); memset(acErr, 0, sizeof(acErr));
  if (yyjson_is_obj(pstR)) { iRc = af_cli_pair_exec(af__js(pstR, "addr"), af__js(pstR, "code"), &stDev, acErr, sizeof(acErr)); }
  else { af__cp(acErr, sizeof(acErr), "bad_request"); }
  if (NULL != pstD) { yyjson_doc_free(pstD); }
  if (DM_SUCCESS != iRc) { af__reply_err(u64Id, ('\0' != acErr[0]) ? acErr : "internal", "配对失败"); return; }
  if (!af__new_ok_doc(u64Id, &pstO, &pstOR)) { return; }
  {
    af_cli_card_meta_st stM = {"online", "", "点一下开始使用"};
    (void)yyjson_mut_obj_add_val(pstO, pstOR, "data", af_cli_cards_build_card(pstO, &stDev, &stM, NULL));
  }
  af__reply_doc(u64Id, pstO);
}
static void af__cmd_simple_post(dm_in uint64 u64Id, dm_in yyjson_val *pstArgs, dm_in const char *pcPath, dm_in const char *pcBody) {
  af_cli_dev_st stDev; af_cli_http_resp_st stResp; int iRc = DM_SUCCESS;
  if (DM_SUCCESS != af_cli_store_find(af__js(pstArgs, "id"), &stDev)) { af__reply_err(u64Id, "not_found", "找不到这台设备"); return; }
  iRc = af__dev_http_req(&stDev, "POST", pcPath, pcBody, &stResp);
  if ((DM_SUCCESS != iRc) || (200u != stResp.u32Status)) { af__reply_http_err(u64Id, iRc, &stResp, "操作失败"); af_cli_http_resp_free(&stResp); return; }
  af_cli_http_resp_free(&stResp); af__reply_ok_null(u64Id);
}
static void af__cmd_rename(dm_in uint64 u64Id, dm_in yyjson_val *pstArgs) {
  const char *pcRaw = af__js(pstArgs, "name"); char acName[AF_CLI_NAME_MAX], *pcBody = NULL;
  af_cli_dev_st stDev; af_cli_http_resp_st stResp; size_t uLen = 0u; int iRc = DM_SUCCESS;
  if (NULL == pcRaw) { af__reply_err(u64Id, "bad_request", "名称不能为空"); return; }
  while (('\0' != *pcRaw) && isspace((unsigned char)*pcRaw)) { pcRaw++; }
  uLen = strlen(pcRaw);
  while ((uLen > 0u) && isspace((unsigned char)pcRaw[uLen - 1u])) { uLen--; }
  if ((0u == uLen) || (uLen >= sizeof(acName))) { af__reply_err(u64Id, "bad_request", "名称长度无效"); return; }
  memcpy(acName, pcRaw, uLen); acName[uLen] = '\0';
  if (DM_SUCCESS != af_cli_store_find(af__js(pstArgs, "id"), &stDev)) { af__reply_err(u64Id, "not_found", "找不到这台设备"); return; }
  {
    yyjson_mut_doc *pstB = yyjson_mut_doc_new(af_json_alc());
    if (NULL != pstB) {
      yyjson_mut_val *pstR = yyjson_mut_obj(pstB); yyjson_mut_doc_set_root(pstB, pstR);
      (void)yyjson_mut_obj_add_str(pstB, pstR, "name", acName); pcBody = af_json_write_mut(pstB, NULL); yyjson_mut_doc_free(pstB);
    }
  }
  iRc = af__dev_http_req(&stDev, "POST", "/settings", (NULL != pcBody) ? pcBody : "{}", &stResp);
  if (NULL != pcBody) { af_json_free_str(pcBody); }
  if ((DM_SUCCESS != iRc) || (200u != stResp.u32Status)) { af__reply_http_err(u64Id, iRc, &stResp, "重命名失败"); af_cli_http_resp_free(&stResp); return; }
  af_cli_http_resp_free(&stResp); af__cp(stDev.acName, sizeof(stDev.acName), acName);
  (void)af_cli_store_upsert(&stDev, NULL); (void)af_cli_store_save_async(); af__reply_ok_null(u64Id);
}
static void af__cmd_remove(dm_in uint64 u64Id, dm_in yyjson_val *pstArgs) {
  af_cli_dev_st stDev; af_cli_http_resp_st stResp;
  if (DM_SUCCESS != af_cli_store_find(af__js(pstArgs, "id"), &stDev)) { af__reply_err(u64Id, "not_found", "找不到这台设备"); return; }
  (void)af__dev_http_req(&stDev, "POST", "/unpair", "{}", &stResp); af_cli_http_resp_free(&stResp);
  af_cli_secret_del_dev(stDev.acId);
  (void)af_cli_store_remove(stDev.acId, NULL); (void)af_cli_store_save_async(); af__reply_ok_null(u64Id);
}
static void af__cmd_list_macs(dm_in uint64 u64Id) {
  uint32 u32N = 0u, i = 0u; af_cli_dev_st *pastD = af__snap_devs(&u32N);
  yyjson_mut_doc *pstD = NULL; yyjson_mut_val *pstR = NULL, *pstA = NULL;
  if ((NULL == pastD) || (!af__new_ok_doc(u64Id, &pstD, &pstR))) { af__free_devs(pastD); return; }
  pstA = yyjson_mut_arr(pstD);
  for (i = 0u; i < u32N; i++) {
    yyjson_mut_val *pstO = yyjson_mut_obj(pstD), *pstAs = yyjson_mut_arr(pstD); uint32 j = 0u;
    (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "id", pastD[i].acId); (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "name", pastD[i].acName);
    for (j = 0u; (j < pastD[i].u32AddrCnt) && (j < AF_CLI_MAX_ADDRS); j++) { (void)yyjson_mut_arr_add_strcpy(pstD, pstAs, pastD[i].aacAddrs[j]); }
    (void)yyjson_mut_obj_add_val(pstD, pstO, "addrs", pstAs); (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "fingerprint", pastD[i].acFp);
    (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "host_os", pastD[i].acHostOs); (void)yyjson_mut_obj_add_str(pstD, pstO, "mode", "daily");
    (void)yyjson_mut_obj_add_bool(pstD, pstO, "chroma444",
                                  af_cli_store_effective_chroma444(&pastD[i], af__cap_codec444()) ? true : false);
    (void)yyjson_mut_obj_add_bool(pstD, pstO, "mic_enabled", pastD[i].bMicEnabled ? true : false);
    (void)yyjson_mut_obj_add_uint(pstD, pstO, "last_used", pastD[i].u64LastUsedMs / 1000ULL);
    (void)yyjson_mut_arr_append(pstA, pstO);
  }
  (void)yyjson_mut_obj_add_val(pstD, pstR, "data", pstA); af__free_devs(pastD); af__reply_doc(u64Id, pstD);
}
static void af__cmd_reorder(dm_in uint64 u64Id, dm_in yyjson_val *pstArgs) {
  yyjson_val *pstIds = yyjson_obj_get(pstArgs, "ids"), *pstIt = NULL; const char *apcIds[AF_CLI_MAX_DEVS];
  uint32 u32Cnt = 0u; size_t uI = 0u, uM = 0u;
  af_cli_dev_st *pastD = NULL; yyjson_mut_doc *pstD = NULL; yyjson_mut_val *pstR = NULL, *pstData = NULL, *pstA = NULL;
  if (!yyjson_is_arr(pstIds)) { af__reply_err(u64Id, "bad_request", "缺少设备排序列表"); return; }
  yyjson_arr_foreach(pstIds, uI, uM, pstIt) {
    const char *pcS = yyjson_get_str(pstIt);
    if ((NULL != pcS) && ('\0' != pcS[0]) && (u32Cnt < AF_CLI_MAX_DEVS)) { apcIds[u32Cnt++] = pcS; }
  }
  if (DM_SUCCESS != af_cli_store_reorder(apcIds, u32Cnt, NULL)) { af__reply_err(u64Id, "internal", "保存排序失败"); return; }
  (void)af_cli_store_save_async(); pastD = af__snap_devs(&u32Cnt);
  if ((NULL == pastD) || (!af__new_ok_doc(u64Id, &pstD, &pstR))) { af__free_devs(pastD); return; }
  pstData = yyjson_mut_obj(pstD); pstA = yyjson_mut_arr(pstD);
  for (uI = 0u; uI < u32Cnt; uI++) { (void)yyjson_mut_arr_add_strcpy(pstD, pstA, pastD[uI].acId); }
  (void)yyjson_mut_obj_add_val(pstD, pstData, "ids", pstA); (void)yyjson_mut_obj_add_val(pstD, pstR, "data", pstData);
  af__free_devs(pastD); af__reply_doc(u64Id, pstD);
}
static void af__cmd_proxy_json(dm_in uint64 u64Id, dm_in const char *pcDevId, dm_in const char *pcM, dm_in const char *pcPath, dm_in const char *pcBody) {
  af_cli_dev_st stDev; af_cli_http_resp_st stResp; yyjson_doc *pstRD = NULL;
  yyjson_mut_doc *pstD = NULL; yyjson_mut_val *pstR = NULL; int iRc = DM_SUCCESS;
  if (DM_SUCCESS != af_cli_store_find(pcDevId, &stDev)) { af__reply_err(u64Id, "not_found", "找不到这台设备"); return; }
  iRc = af__dev_http_req(&stDev, pcM, pcPath, pcBody, &stResp);
  if ((DM_SUCCESS != iRc) || (200u != stResp.u32Status)) { af__reply_http_err(u64Id, iRc, &stResp, "请求失败"); af_cli_http_resp_free(&stResp); return; }
  pstRD = (NULL != stResp.pu8Body) ? af_json_read((const char *)stResp.pu8Body, stResp.u32BodyLen, 65536u, NULL) : NULL;
  af_cli_http_resp_free(&stResp);
  if ((NULL == pstRD) || (!yyjson_is_obj(yyjson_doc_get_root(pstRD)))) {
    if (NULL != pstRD) { yyjson_doc_free(pstRD); }
    af__reply_err(u64Id, "internal", "响应格式异常"); return;
  }
  if (!af__new_ok_doc(u64Id, &pstD, &pstR)) { yyjson_doc_free(pstRD); return; }
  (void)yyjson_mut_obj_add_val(pstD, pstR, "data", yyjson_val_mut_copy(pstD, yyjson_doc_get_root(pstRD)));
  yyjson_doc_free(pstRD); af__reply_doc(u64Id, pstD);
}
static void af__cmd_apply_layout(dm_in uint64 u64Id, dm_in yyjson_val *pstArgs) {
  yyjson_val *pstMir = yyjson_obj_get(pstArgs, "mirror"), *pstUnm = yyjson_obj_get(pstArgs, "unmirror");
  yyjson_val *pstMain = yyjson_obj_get(pstArgs, "main_key"), *pstIts = yyjson_obj_get(pstArgs, "items");
  yyjson_mut_doc *pstB = yyjson_mut_doc_new(af_json_alc()); yyjson_mut_val *pstR = NULL; char *pcBody = NULL;
  if (((NULL == pstMir) && (NULL == pstUnm) && (NULL == pstMain) && (NULL == pstIts)) || (NULL == pstB)) {
    if (NULL != pstB) { yyjson_mut_doc_free(pstB); }
    af__reply_err(u64Id, "bad_request", "缺少布局参数"); return;
  }
  pstR = yyjson_mut_obj(pstB); yyjson_mut_doc_set_root(pstB, pstR);
  if (yyjson_is_bool(pstMir)) { (void)yyjson_mut_obj_add_bool(pstB, pstR, "mirror", yyjson_get_bool(pstMir)); }
  if (yyjson_is_bool(pstUnm)) { (void)yyjson_mut_obj_add_bool(pstB, pstR, "unmirror", yyjson_get_bool(pstUnm)); }
  if (yyjson_is_str(pstMain)) { (void)yyjson_mut_obj_add_strcpy(pstB, pstR, "main_key", yyjson_get_str(pstMain)); }
  if (yyjson_is_arr(pstIts)) { (void)yyjson_mut_obj_add_val(pstB, pstR, "items", yyjson_val_mut_copy(pstB, pstIts)); }
  pcBody = af_json_write_mut(pstB, NULL); yyjson_mut_doc_free(pstB);
  af__cmd_proxy_json(u64Id, af__js(pstArgs, "id"), "POST", "/displays/layout", (NULL != pcBody) ? pcBody : "{}");
  if (NULL != pcBody) { af_json_free_str(pcBody); }
}
static char *af__make_pw_body(dm_in const char *pcPw) {
  yyjson_mut_doc *pstB = yyjson_mut_doc_new(af_json_alc_sensitive()); char *pcBody = NULL;
  if (NULL != pstB) {
    yyjson_mut_val *pstR = yyjson_mut_obj(pstB); yyjson_mut_doc_set_root(pstB, pstR);
    (void)yyjson_mut_obj_add_str(pstB, pstR, "password", pcPw);
    pcBody = af_json_write_mut_sensitive(pstB, NULL); yyjson_mut_doc_free(pstB);
  }
  return pcBody;
}
static void af__cmd_set_password(dm_in uint64 u64Id, dm_in const char *pcArgsJson) {
  yyjson_doc *pstD = (NULL != pcArgsJson) ? af_json_read_sensitive(pcArgsJson, strlen(pcArgsJson), 65536u, NULL) : NULL;
  yyjson_val *pstR = (NULL != pstD) ? yyjson_doc_get_root(pstD) : NULL;
  const char *pcPw = yyjson_is_obj(pstR) ? af__js(pstR, "password") : NULL;
  af_cli_dev_st stDev; af_cli_http_resp_st stResp; char *pcBody = NULL; int iRc = DM_SUCCESS;
  if ((NULL == pcPw) || ('\0' == pcPw[0])) {
    if (NULL != pstD) { yyjson_doc_free(pstD); }
    af__reply_err(u64Id, "bad_request", "密码不能为空"); return;
  }
  if (DM_SUCCESS != af_cli_store_find(af__js(pstR, "id"), &stDev)) { yyjson_doc_free(pstD); af__reply_err(u64Id, "not_found", "找不到这台设备"); return; }
  pcBody = af__make_pw_body(pcPw);
  iRc = af__dev_http_req(&stDev, "POST", "/password", (NULL != pcBody) ? pcBody : "{}", &stResp);
  if (NULL != pcBody) { af_json_free_str_sensitive(pcBody); }
  if ((DM_SUCCESS != iRc) || (200u != stResp.u32Status)) { af__reply_http_err(u64Id, iRc, &stResp, "密码验证失败"); af_cli_http_resp_free(&stResp); yyjson_doc_free(pstD); return; }
  af_cli_http_resp_free(&stResp);
  iRc = af_cli_secret_set_pw(stDev.acId, pcPw);
  yyjson_doc_free(pstD);
  if (DM_SUCCESS != iRc) { af__reply_err(u64Id, "keyring_unavailable", "系统密钥环不可用"); return; }
  stDev.bPasswordSaved = DM_TRUE; (void)af_cli_store_upsert(&stDev, NULL); (void)af_cli_store_save_async(); af__reply_ok_null(u64Id);
}
static void af__cmd_unlock(dm_in uint64 u64Id, dm_in const char *pcArgsJson) {
  yyjson_doc *pstD = (NULL != pcArgsJson) ? af_json_read_sensitive(pcArgsJson, strlen(pcArgsJson), 65536u, NULL) : NULL;
  yyjson_val *pstR = (NULL != pstD) ? yyjson_doc_get_root(pstD) : NULL;
  const char *pcSup = yyjson_is_obj(pstR) ? af__js(pstR, "password") : NULL;
  char acPw[260], *pcBody = NULL; bool_t bNew = DM_FALSE;
  af_cli_dev_st stDev; af_cli_http_resp_st stResp; int iRc = DM_SUCCESS;
  memset(acPw, 0, sizeof(acPw));
  if (DM_SUCCESS != af_cli_store_find(yyjson_is_obj(pstR) ? af__js(pstR, "id") : NULL, &stDev)) {
    if (NULL != pstD) { yyjson_doc_free(pstD); } af__reply_err(u64Id, "not_found", "找不到这台设备"); return;
  }
  if (af__ieq(stDev.acHostOs, "macos") || (('\0' == stDev.acHostOs[0]) && stDev.bFileVault)) {
    if (NULL != pstD) { yyjson_doc_free(pstD); } af__reply_err(u64Id, "mac_locked_local_only", "桌面端不含 SSH 通道，请在目标电脑本机解锁后重试"); return;
  }
  if (af__ieq(stDev.acHostOs, "windows")) {
    if (NULL != pstD) { yyjson_doc_free(pstD); } af__reply_err(u64Id, "unsupported", "当前平台不支持远程解锁"); return;
  }
  if ((NULL != pcSup) && ('\0' != pcSup[0])) { af__cp(acPw, sizeof(acPw), pcSup); bNew = DM_TRUE; }
  else { (void)af_cli_secret_get_pw(stDev.acId, acPw, sizeof(acPw)); }
  if (NULL != pstD) { yyjson_doc_free(pstD); }
  if ('\0' == acPw[0]) { af__reply_err(u64Id, "no_password", "还没保存这台电脑的登录密码"); return; }
  pcBody = af__make_pw_body(acPw);
  iRc = af__dev_http_req(&stDev, "POST", "/unlock", (NULL != pcBody) ? pcBody : "{}", &stResp);
  if (NULL != pcBody) { af_json_free_str_sensitive(pcBody); }
  if ((DM_SUCCESS == iRc) && (200u == stResp.u32Status)) {
    if (bNew && (DM_SUCCESS == af_cli_secret_set_pw(stDev.acId, acPw))) {
      stDev.bPasswordSaved = DM_TRUE; (void)af_cli_store_upsert(&stDev, NULL); (void)af_cli_store_save_async();
    }
    dm_mem_zeroize(acPw, sizeof(acPw)); af_cli_http_resp_free(&stResp);
    af__reply_raw(u64Id, "{\"ok\":true,\"data\":{\"stage\":\"started\",\"message\":\"已发送解锁请求\"}}"); return;
  }
  dm_mem_zeroize(acPw, sizeof(acPw)); af__reply_http_err(u64Id, iRc, &stResp, "远程解锁失败"); af_cli_http_resp_free(&stResp);
}
static void af__cmd_get_caps(dm_in uint64 u64Id) {
  yyjson_mut_doc *pstD = NULL; yyjson_mut_val *pstR = NULL, *pstC = NULL; af_cli_caps_st stCaps;
  if (NULL != g_stAfCli.stOps.pfProbeCaps) {
    if (g_stAfCli.bStoreMtxInit) { dm_mutex_lock(&g_stAfCli.stStoreMtx); }
    g_stAfCli.stOps.pfProbeCaps(&g_stAfCli.stCaps);
    if (g_stAfCli.bCodec444RuntimeBlocked) { g_stAfCli.stCaps.bCodec444 = DM_FALSE; }
    if (g_stAfCli.bStoreMtxInit) { dm_mutex_unlock(&g_stAfCli.stStoreMtx); }
  }
  if ('\0' == g_stAfCli.acSelfFp[0]) { (void)af_cli_store_refresh_self_fp(NULL, 0u); }
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_lock(&g_stAfCli.stStoreMtx); }
  stCaps = g_stAfCli.stCaps;
  if ('\0' != g_stAfCli.acSelfFp[0]) { af__cp(stCaps.acSelfFp, sizeof(stCaps.acSelfFp), g_stAfCli.acSelfFp); }
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_unlock(&g_stAfCli.stStoreMtx); }
  if ('\0' == stCaps.acPlatform[0]) {
#if defined(_WIN32)
    af__cp(stCaps.acPlatform, sizeof(stCaps.acPlatform), "windows");
#elif defined(__APPLE__)
    af__cp(stCaps.acPlatform, sizeof(stCaps.acPlatform), "macos");
#else
    af__cp(stCaps.acPlatform, sizeof(stCaps.acPlatform), "linux");
#endif
  }
  if ('\0' == stCaps.acEscapeHotkey[0]) { af__cp(stCaps.acEscapeHotkey, sizeof(stCaps.acEscapeHotkey), "Ctrl+Alt+Shift+Q"); }
  if (!af__new_ok_doc(u64Id, &pstD, &pstR)) { return; }
  pstC = yyjson_mut_obj(pstD);
  (void)yyjson_mut_obj_add_strcpy(pstD, pstC, "platform", stCaps.acPlatform);
  (void)yyjson_mut_obj_add_bool(pstD, pstC, "is_desktop", true); (void)yyjson_mut_obj_add_bool(pstD, pstC, "sidecar", false);
  (void)yyjson_mut_obj_add_bool(pstD, pstC, "ssh_unlock", false); (void)yyjson_mut_obj_add_bool(pstD, pstC, "bt_kbd", false);
  (void)yyjson_mut_obj_add_bool(pstD, pstC, "hevc_444", stCaps.bCodec444 ? true : false);
  (void)yyjson_mut_obj_add_bool(pstD, pstC, "codec444", stCaps.bCodec444 ? true : false);
  (void)yyjson_mut_obj_add_uint(pstD, pstC, "max_fps", (stCaps.u16MaxFps >= 110u) ? 120u : 60u);
  (void)yyjson_mut_obj_add_bool(pstD, pstC, "has_battery", stCaps.bHasBattery ? true : false);
  (void)yyjson_mut_obj_add_sint(pstD, pstC, "battery_pct", stCaps.bHasBattery ? stCaps.i32BatteryPct : -1);
  (void)yyjson_mut_obj_add_bool(pstD, pstC, "battery_charging", stCaps.bBatteryCharging ? true : false);
  (void)yyjson_mut_obj_add_strcpy(pstD, pstC, "escape_hotkey", stCaps.acEscapeHotkey);
  (void)yyjson_mut_obj_add_strcpy(pstD, pstC, "self_id", stCaps.acSelfFp);
  (void)yyjson_mut_obj_add_val(pstD, pstR, "data", pstC); af__reply_doc(u64Id, pstD);
}
static void af__hud_hit_rects(dm_in uint64 u64Id, dm_in yyjson_val *pstArgs) {
  yyjson_val *pstArr = yyjson_obj_get(pstArgs, "rects"), *pstIt = NULL;
  af_cli_hit_rect_st astR[AF_HUD_RECT_MAX]; uint32 u32Cnt = 0u; size_t uI = 0u, uM = 0u; char acResp[96];
  if (yyjson_is_arr(pstArr)) {
    yyjson_arr_foreach(pstArr, uI, uM, pstIt) {
      if (yyjson_is_obj(pstIt) && (u32Cnt < AF_HUD_RECT_MAX)) {
        astR[u32Cnt].i32X = (int32)yyjson_get_sint(yyjson_obj_get(pstIt, "x")); astR[u32Cnt].i32Y = (int32)yyjson_get_sint(yyjson_obj_get(pstIt, "y"));
        astR[u32Cnt].i32W = (int32)yyjson_get_sint(yyjson_obj_get(pstIt, "w")); astR[u32Cnt].i32H = (int32)yyjson_get_sint(yyjson_obj_get(pstIt, "h"));
        u32Cnt++;
      }
    }
  }
  if (NULL != g_stAfCli.stOps.pfSetHudHitRects) { g_stAfCli.stOps.pfSetHudHitRects(astR, u32Cnt); }
  (void)snprintf(acResp, sizeof(acResp), "{\"ok\":true,\"data\":{\"ok\":true,\"count\":%u}}", (unsigned)u32Cnt);
  af__reply_raw(u64Id, acResp);
}
static void af__hud_audio(dm_in uint64 u64Id, dm_in yyjson_val *pstArgs, dm_in bool_t bMicOnly) {
  yyjson_val *pstA = yyjson_obj_get(pstArgs, "audio_down"), *pstM = yyjson_obj_get(pstArgs, "mic_on");
  af_cli_dev_st stDev; af_cli_sess_snap_st stSnap; char acResp[128];
  if (NULL == pstM) { pstM = yyjson_obj_get(pstArgs, "enabled"); }
  af_cli_sess_lock();
  if ((!bMicOnly) && yyjson_is_bool(pstA)) { g_stAfCli.stSess.bAudioDown = yyjson_get_bool(pstA) ? DM_TRUE : DM_FALSE; }
  if (yyjson_is_bool(pstM)) {
    bool_t bMicOk = ((!g_stAfCli.stSess.bLoopbackGuard) &&
                     ((AF_CLI_ST_IDLE == g_stAfCli.eState) || g_stAfCli.stSess.bAudioUpAvailable))
                        ? DM_TRUE
                        : DM_FALSE;
    g_stAfCli.stSess.bMicOn = (yyjson_get_bool(pstM) && bMicOk) ? DM_TRUE : DM_FALSE;
  }
  af_cli_sess_unlock();
  af_cli_sess_snapshot(&stSnap);
  if (('\0' != stSnap.acDevId[0]) && (DM_SUCCESS == af_cli_store_find(stSnap.acDevId, &stDev))) {
    stDev.bAudioDown = stSnap.bAudioDown; stDev.bMicEnabled = stSnap.bMicOn;
    (void)af_cli_store_upsert(&stDev, NULL); (void)af_cli_store_save_async();
  }
  if ((AF_CLI_ST_STREAMING == stSnap.eState) || (AF_CLI_ST_HUD_OPEN == stSnap.eState)) { (void)af_cli_aud_set_state(stSnap.bAudioDown, stSnap.bMicOn); }
  if (NULL != g_stAfCli.stOps.pfAudioMicCtrl) { (void)g_stAfCli.stOps.pfAudioMicCtrl(stSnap.bMicOn, stSnap.bLoopbackGuard); }
  af_cli_cards_push_hud_sync();
  (void)snprintf(acResp, sizeof(acResp), "{\"ok\":true,\"data\":{\"ok\":true,\"audio_down\":%s,\"mic_on\":%s}}",
                 stSnap.bAudioDown ? "true" : "false", stSnap.bMicOn ? "true" : "false");
  af__reply_raw(u64Id, acResp);
}
static void af__hud_switch_disp_work(dm_in uint64 u64Id, dm_in const char *pcDevId, dm_in yyjson_val *pstArgs) {
  const char *pcK = af__js(pstArgs, "main_key");
  yyjson_mut_doc *pstB = NULL; char *pcBody = NULL;
  if ((NULL == pcK) || ('\0' == pcK[0])) { af__reply_err(u64Id, "bad_request", "缺少目标显示器 key"); return; }
  pstB = yyjson_mut_doc_new(af_json_alc());
  if (NULL == pstB) { af__reply_err(u64Id, "internal", "内存不足"); return; }
  {
    yyjson_mut_val *pstR = yyjson_mut_obj(pstB); yyjson_mut_doc_set_root(pstB, pstR);
    (void)yyjson_mut_obj_add_str(pstB, pstR, "main_key", pcK);
    pcBody = af_json_write_mut(pstB, NULL); yyjson_mut_doc_free(pstB);
  }
  af__cmd_proxy_json(u64Id, pcDevId, "POST", "/displays/layout", (NULL != pcBody) ? pcBody : "{}");
  if (NULL != pcBody) { af_json_free_str(pcBody); }
}
static void af__hud_open_arrange(dm_in uint64 u64Id, dm_in const char *pcDevId) {
  yyjson_mut_doc *pstD = yyjson_mut_doc_new(af_json_alc());
  char *pcS = NULL;
  if (NULL != pstD) {
    yyjson_mut_doc_set_root(pstD, yyjson_mut_str(pstD, (NULL != pcDevId) ? pcDevId : ""));
    pcS = af_json_write_mut(pstD, NULL); yyjson_mut_doc_free(pstD);
  }
  if (NULL != pcS) { af_cli_eval_js("console", "window.__afarOpenArrange", pcS); af_json_free_str(pcS); }
  af__reply_raw(u64Id, "{\"ok\":true,\"data\":{\"ok\":true}}");
}
static void af__cmd_job_free(dm_io af__cmd_job_st *pstJ) {
  if (NULL == pstJ) { return; }
  if (NULL != pstJ->pcArgs) { dm_mem_zeroize(pstJ->pcArgs, pstJ->uArgsLen); dm_free_tag(pstJ->pcArgs); }
  dm_mem_zeroize(pstJ, sizeof(*pstJ)); dm_free_tag(pstJ);
}
static void af__net_work(dm_io void *pvArg) {
  af__cmd_job_st *pstJ = (af__cmd_job_st *)pvArg;
  yyjson_doc *pstDoc = NULL; yyjson_val *pstArgs = NULL;
  if (NULL == pstJ) { return; }
  if (0 == strcmp(pstJ->acCmd, "pair")) { af__cmd_pair(pstJ->u64ReqId, pstJ->pcArgs); return; }
  if (0 == strcmp(pstJ->acCmd, "set_password")) { af__cmd_set_password(pstJ->u64ReqId, pstJ->pcArgs); return; }
  if (0 == strcmp(pstJ->acCmd, "unlock")) { af__cmd_unlock(pstJ->u64ReqId, pstJ->pcArgs); return; }
  if ((NULL != pstJ->pcArgs) && ('\0' != pstJ->pcArgs[0])) {
    pstDoc = af_json_read(pstJ->pcArgs, pstJ->uArgsLen, 65536u, NULL);
    pstArgs = (NULL != pstDoc) ? yyjson_doc_get_root(pstDoc) : NULL;
  }
  if (0 == strcmp(pstJ->acCmd, "cards")) { af__cmd_cards(pstJ->u64ReqId); }
  else if (0 == strcmp(pstJ->acCmd, "cards_cached")) { af__cmd_cards_cached(pstJ->u64ReqId); }
  else if (0 == strcmp(pstJ->acCmd, "card")) { af__cmd_card(pstJ->u64ReqId, pstArgs); }
  else if (0 == strcmp(pstJ->acCmd, "discover")) { af__cmd_discover(pstJ->u64ReqId); }
  else if (0 == strcmp(pstJ->acCmd, "disconnect")) { af__cmd_simple_post(pstJ->u64ReqId, pstArgs, "/disconnect", "{}"); }
  else if (0 == strcmp(pstJ->acCmd, "front")) { af__cmd_simple_post(pstJ->u64ReqId, pstArgs, "/front", "{}"); }
  else if (0 == strcmp(pstJ->acCmd, "restart")) { af__cmd_simple_post(pstJ->u64ReqId, pstArgs, "/restart", af__jb(pstArgs, "reopen", DM_FALSE) ? "{\"reopen\":true}" : "{\"reopen\":false}"); }
  else if (0 == strcmp(pstJ->acCmd, "rename")) { af__cmd_rename(pstJ->u64ReqId, pstArgs); }
  else if (0 == strcmp(pstJ->acCmd, "set_scale")) {
    const char *pcK = af__js(pstArgs, "key"); char acB[64];
    if ((NULL == pcK) || ((0 != strcmp(pcK, "larger")) && (0 != strcmp(pcK, "default")) && (0 != strcmp(pcK, "more")))) { af__reply_err(pstJ->u64ReqId, "bad_request", "无效的显示档位"); }
    else { (void)snprintf(acB, sizeof(acB), "{\"scale\":\"%s\"}", pcK); af__cmd_simple_post(pstJ->u64ReqId, pstArgs, "/settings", acB); }
  } else if (0 == strcmp(pstJ->acCmd, "remove")) { af__cmd_remove(pstJ->u64ReqId, pstArgs); }
  else if (0 == strcmp(pstJ->acCmd, "get_displays")) { af__cmd_proxy_json(pstJ->u64ReqId, af__js(pstArgs, "id"), "GET", "/displays", NULL); }
  else if (0 == strcmp(pstJ->acCmd, "apply_display_layout")) { af__cmd_apply_layout(pstJ->u64ReqId, pstArgs); }
  else if (0 == strcmp(pstJ->acCmd, "set_default_display_mode")) {
    const char *pcM = af__js(pstArgs, "mode"); char acB[64];
    if ((NULL == pcM) || ((0 != strcmp(pcM, "extend")) && (0 != strcmp(pcM, "mirror")))) { af__reply_err(pstJ->u64ReqId, "bad_request", "显示方式参数无效"); }
    else { (void)snprintf(acB, sizeof(acB), "{\"mode\":\"%s\"}", pcM); af__cmd_proxy_json(pstJ->u64ReqId, af__js(pstArgs, "id"), "POST", "/display/default-mode", acB); }
  } else if (0 == strcmp(pstJ->acCmd, "hud_switch_display")) { af__hud_switch_disp_work(pstJ->u64ReqId, pstJ->acDevId, pstArgs); }
  else if (0 == strcmp(pstJ->acCmd, "plugin:biometric|authenticate")) {
    char acErr[48]; const char *pcRsn = af__js(pstArgs, "reason"); memset(acErr, 0, sizeof(acErr));
    if (NULL == g_stAfCli.stOps.pfBiometricAuth) { af__reply_err(pstJ->u64ReqId, "not_available", "当前设备不支持生物识别"); }
    else if (DM_SUCCESS == g_stAfCli.stOps.pfBiometricAuth((NULL != pcRsn) ? pcRsn : "", acErr, sizeof(acErr))) { af__reply_ok_null(pstJ->u64ReqId); }
    else { af__reply_err(pstJ->u64ReqId, ('\0' != acErr[0]) ? acErr : "biometric_cancelled", "生物识别未通过"); }
  } else { af__reply_err(pstJ->u64ReqId, "unknown_command", "未知命令"); }
  if (NULL != pstDoc) { yyjson_doc_free(pstDoc); }
}
static void af__net_after(dm_io void *pvArg, dm_in int iStatus) { (void)iStatus; af__cmd_job_free((af__cmd_job_st *)pvArg); }
static void af__submit_net(dm_io af__cmd_job_st *pstJ) {
  if ((NULL == af_rt_loop()) || (DM_SUCCESS != af_rt_pool_submit(AF_LANE_DEFAULT, af__net_work, af__net_after, pstJ))) {
    af__net_work(pstJ); af__net_after(pstJ, DM_SUCCESS);
  }
}
static bool_t af__hud_action_core(dm_io af__cmd_job_st *pstJ, dm_in yyjson_val *pstArgs) {
  const char *pcAct = af__js(pstArgs, "action");
  if ((NULL == pcAct) || ('\0' == pcAct[0])) { af__reply_err(pstJ->u64ReqId, "bad_request", "缺少 HUD 动作"); return DM_TRUE; }
  if (0 == strcmp(pcAct, "hit_rects")) { af__hud_hit_rects(pstJ->u64ReqId, pstArgs); return DM_TRUE; }
  if (0 == strcmp(pcAct, "popover_state")) {
    bool_t bOpen = af__jb(pstArgs, "open", DM_FALSE);
    af_cli_direct_set_hud_popover(bOpen);
    af__reply_raw(pstJ->u64ReqId, bOpen ? "{\"ok\":true,\"data\":{\"ok\":true,\"open\":true}}"
                                        : "{\"ok\":true,\"data\":{\"ok\":true,\"open\":false}}");
    return DM_TRUE;
  }
  if ((0 == strcmp(pcAct, "expand")) || (0 == strcmp(pcAct, "collapse"))) {
    bool_t bE = (0 == strcmp(pcAct, "expand")) ? DM_TRUE : DM_FALSE;
    af_cli_sess_lock(); af__cp(g_stAfCli.acHudMode, sizeof(g_stAfCli.acHudMode), bE ? "expanded" : "collapsed"); af_cli_sess_unlock();
    if (NULL != g_stAfCli.stOps.pfSetHotkeyInhibit) { g_stAfCli.stOps.pfSetHotkeyInhibit(bE ? DM_FALSE : DM_TRUE); }
    if (bE && (AF_CLI_ST_STREAMING == g_stAfCli.eState)) { af_cli_direct_set_state(AF_CLI_ST_HUD_OPEN, "hud_expand"); }
    else if ((!bE) && (AF_CLI_ST_HUD_OPEN == g_stAfCli.eState)) { af_cli_direct_set_state(AF_CLI_ST_STREAMING, "hud_collapse"); }
    af_cli_cards_push_hud_sync();
    af__reply_raw(pstJ->u64ReqId, bE ? "{\"ok\":true,\"data\":{\"ok\":true,\"mode\":\"expanded\"}}" : "{\"ok\":true,\"data\":{\"ok\":true,\"mode\":\"collapsed\"}}");
    return DM_TRUE;
  }
  if ((0 == strcmp(pcAct, "set_audio")) || (0 == strcmp(pcAct, "set_mic"))) { af__hud_audio(pstJ->u64ReqId, pstArgs, (0 == strcmp(pcAct, "set_mic")) ? DM_TRUE : DM_FALSE); return DM_TRUE; }
  if (0 == strcmp(pcAct, "switch_device")) { (void)af_cli_direct_switch(af__js(pstArgs, "target_id"), pstJ->u64ReqId); return DM_TRUE; }
  if (0 == strcmp(pcAct, "open_arrange")) { af__hud_open_arrange(pstJ->u64ReqId, g_stAfCli.stSess.acDevId); return DM_TRUE; }
  if (0 == strcmp(pcAct, "exit")) {
    if (AF_CLI_ST_IDLE != g_stAfCli.eState) { af_cli_direct_stop(AF_CLI_END_USER, NULL); }
    af_cli_sess_lock(); af__cp(g_stAfCli.acHudMode, sizeof(g_stAfCli.acHudMode), "hidden"); af_cli_sess_unlock();
    af__reply_raw(pstJ->u64ReqId, "{\"ok\":true,\"data\":{\"ok\":true}}"); return DM_TRUE;
  }
  if (0 == strcmp(pcAct, "switch_display")) {
    const char *pcD = af__js(pstArgs, "id");
    af__cp(pstJ->acCmd, sizeof(pstJ->acCmd), "hud_switch_display");
    af__cp(pstJ->acDevId, sizeof(pstJ->acDevId), ((NULL != pcD) && ('\0' != pcD[0])) ? pcD : g_stAfCli.stSess.acDevId);
    af__submit_net(pstJ); return DM_FALSE;
  }
  if (0 == strcmp(pcAct, "paste_local")) {
    af_cli_direct_trigger_paste_local();
    af__reply_raw(pstJ->u64ReqId, "{\"ok\":true,\"data\":{\"ok\":true}}");
    return DM_TRUE;
  }
  if (0 == strcmp(pcAct, "open_switch")) {
    af_cli_switch_open_async(pstJ->u64ReqId);
    return DM_TRUE;
  }
  af__reply_err(pstJ->u64ReqId, "bad_request", "未知 HUD 动作"); return DM_TRUE;
}
static bool_t af__dispatch_local(dm_in uint64 u64Id, dm_in const char *pcCmd, dm_in yyjson_val *pstArgs) {
  if ((0 == strcmp(pcCmd, "connect")) || (0 == strcmp(pcCmd, "keyboards")) || (0 == strcmp(pcCmd, "keyboard"))) { af__reply_err(u64Id, "unsupported", "桌面端不支持此功能"); return DM_TRUE; }
  if (0 == strcmp(pcCmd, "get_capabilities")) { af__cmd_get_caps(u64Id); return DM_TRUE; }
  if ((0 == strcmp(pcCmd, "get_global_mode")) || (0 == strcmp(pcCmd, "set_global_mode"))) { af__reply_raw(u64Id, "{\"ok\":true,\"data\":{\"mode\":\"daily\"}}"); return DM_TRUE; }
  if (0 == strcmp(pcCmd, "list_macs")) { af__cmd_list_macs(u64Id); return DM_TRUE; }
  if ((0 == strcmp(pcCmd, "reorderCards")) || (0 == strcmp(pcCmd, "reorder_cards"))) { af__cmd_reorder(u64Id, pstArgs); return DM_TRUE; }
  if (0 == strcmp(pcCmd, "set_language")) {
    bool_t bZh = af__jb(pstArgs, "use_zh", af_client_is_use_zh());
    atomic_store_explicit(&g_stAfCli.bUseZh, bZh, memory_order_relaxed);
    if (AF_CLI_ST_IDLE != g_stAfCli.eState) { af_cli_cards_push_hud_sync(); }
    af__reply_raw(u64Id, bZh ? "{\"ok\":true,\"data\":{\"use_zh\":true}}" : "{\"ok\":true,\"data\":{\"use_zh\":false}}");
    return DM_TRUE;
  }
  if (0 == strcmp(pcCmd, "set_screen")) {
    yyjson_val *pstPx = yyjson_obj_get(pstArgs, "px");
    if ((!yyjson_is_arr(pstPx)) || (yyjson_arr_size(pstPx) < 2u)) { af__reply_err(u64Id, "bad_request", "屏幕参数无效"); return DM_TRUE; }
    g_stAfCli.u32ScreenW = (uint32)yyjson_get_uint(yyjson_arr_get(pstPx, 0u)); g_stAfCli.u32ScreenH = (uint32)yyjson_get_uint(yyjson_arr_get(pstPx, 1u));
    af__reply_ok_null(u64Id); return DM_TRUE;
  }
  return DM_FALSE;
}
static bool_t af__dispatch_prefs(dm_in uint64 u64Id, dm_in const char *pcCmd, dm_in yyjson_val *pstArgs) {
  af_cli_dev_st stDev; char acResp[160];
  bool_t bM = (0 == strcmp(pcCmd, "set_mac_mode")) ? DM_TRUE : DM_FALSE;
  bool_t b4 = (0 == strcmp(pcCmd, "set_mac_chroma444")) ? DM_TRUE : DM_FALSE;
  bool_t bMic = (0 == strcmp(pcCmd, "set_mac_mic")) ? DM_TRUE : DM_FALSE;
  if ((!bM) && (!b4) && (!bMic)) { return DM_FALSE; }
  if (DM_SUCCESS != af_cli_store_find(af__js(pstArgs, "id"), &stDev)) { af__reply_err(u64Id, "not_found", "找不到这台设备"); return DM_TRUE; }
  if (bM) { (void)snprintf(acResp, sizeof(acResp), "{\"ok\":true,\"data\":{\"id\":\"%s\",\"mode\":\"daily\"}}", stDev.acId); }
  else if (b4) {
    stDev.bChroma444 = af__jb(pstArgs, "chroma444", DM_FALSE);
    af__cp(stDev.acChroma444Src, sizeof(stDev.acChroma444Src), "user");
    (void)af_cli_store_upsert(&stDev, NULL); (void)af_cli_store_save_async();
    (void)snprintf(acResp, sizeof(acResp), "{\"ok\":true,\"data\":{\"id\":\"%s\",\"chroma444\":%s}}", stDev.acId, stDev.bChroma444 ? "true" : "false");
  } else {
    stDev.bMicEnabled = af__jb(pstArgs, "mic_enabled", DM_TRUE); (void)af_cli_store_upsert(&stDev, NULL); (void)af_cli_store_save_async();
    (void)snprintf(acResp, sizeof(acResp), "{\"ok\":true,\"data\":{\"id\":\"%s\",\"mic_enabled\":%s}}", stDev.acId, stDev.bMicEnabled ? "true" : "false");
  }
  af__reply_raw(u64Id, acResp); return DM_TRUE;
}
static void af__cmd_on_core(dm_io af__cmd_job_st *pstJ) {
  yyjson_doc *pstDoc = NULL; yyjson_val *pstArgs = NULL, *pstZh = NULL;
  bool_t bFree = DM_TRUE;
  if ((NULL == pstJ) || ('\0' == pstJ->acCmd[0])) {
    if (NULL != pstJ) { af__reply_err(pstJ->u64ReqId, "bad_request", "缺少命令名"); af__cmd_job_free(pstJ); }
    return;
  }
  if ((0 == strcmp(pstJ->acCmd, "pair")) || (0 == strcmp(pstJ->acCmd, "set_password")) || (0 == strcmp(pstJ->acCmd, "unlock"))) {
    af__submit_net(pstJ); return;
  }
  if ((NULL != pstJ->pcArgs) && ('\0' != pstJ->pcArgs[0])) {
    pstDoc = af_json_read(pstJ->pcArgs, pstJ->uArgsLen, 65536u, NULL);
    pstArgs = (NULL != pstDoc) ? yyjson_doc_get_root(pstDoc) : NULL;
  }
  pstZh = yyjson_is_obj(pstArgs) ? yyjson_obj_get(pstArgs, "use_zh") : NULL;
  if (yyjson_is_bool(pstZh)) {
    bool_t bNewZh = yyjson_get_bool(pstZh) ? DM_TRUE : DM_FALSE;
    bool_t bOldZh = atomic_exchange_explicit(&g_stAfCli.bUseZh, bNewZh, memory_order_relaxed);
    if ((bNewZh != bOldZh) && (AF_CLI_ST_IDLE != g_stAfCli.eState) && (0 != strcmp(pstJ->acCmd, "set_language"))) {
      af_cli_cards_push_hud_sync();
    }
  }
  if (0 == strcmp(pstJ->acCmd, "direct_start")) {
    (void)af_cli_direct_start(af__js(pstArgs, "id"), (NULL != pstJ->pcArgs) ? pstJ->pcArgs : "{}", pstJ->u64ReqId);
  } else if (0 == strcmp(pstJ->acCmd, "hud_action")) {
    bFree = af__hud_action_core(pstJ, pstArgs);
  } else if ((!af__dispatch_local(pstJ->u64ReqId, pstJ->acCmd, pstArgs)) &&
             (!af__dispatch_prefs(pstJ->u64ReqId, pstJ->acCmd, pstArgs))) {
    if ((0 == strcmp(pstJ->acCmd, "disconnect")) || (0 == strcmp(pstJ->acCmd, "restart")) || (0 == strcmp(pstJ->acCmd, "remove"))) {
      const char *pcId = af__js(pstArgs, "id");
      if ((AF_CLI_ST_IDLE != g_stAfCli.eState) && (NULL != pcId) && (0 == strcmp(g_stAfCli.stSess.acDevId, pcId))) {
        af_cli_direct_stop(AF_CLI_END_USER, NULL);
      }
    }
    af__submit_net(pstJ); bFree = DM_FALSE;
  }
  if (NULL != pstDoc) { yyjson_doc_free(pstDoc); }
  if (bFree) { af__cmd_job_free(pstJ); }
}
static af__cmd_job_st *af__cmd_job_new(dm_in uint64 u64ReqId, dm_in const char *pcCmd, dm_in const char *pcArgsJson) {
  af__cmd_job_st *pstJ = (af__cmd_job_st *)dm_calloc_tag(1u, sizeof(*pstJ), AF_TAG_CLIENT_CORE);
  if (NULL == pstJ) { return NULL; }
  pstJ->u64ReqId = u64ReqId; af__cp(pstJ->acCmd, sizeof(pstJ->acCmd), pcCmd);
  if ((NULL != pcArgsJson) && ('\0' != pcArgsJson[0])) {
    size_t uLen = strlen(pcArgsJson);
    pstJ->pcArgs = (char *)dm_malloc_tag(uLen + 1u, AF_TAG_CLIENT_CORE);
    if (NULL == pstJ->pcArgs) { dm_free_tag(pstJ); return NULL; }
    memcpy(pstJ->pcArgs, pcArgsJson, uLen + 1u); pstJ->uArgsLen = uLen;
  }
  return pstJ;
}

int af_cli_on_rt_cmd(dm_io af_rt_msg_st *pstMsg) {
  af__cmd_job_st *pstJ = NULL;
  if ((NULL == pstMsg) || (NULL == pstMsg->pu8Data) || (pstMsg->u32Len < sizeof(pstJ))) { return DM_SUCCESS; }
  memcpy(&pstJ, pstMsg->pu8Data, sizeof(pstJ));
  af__cmd_on_core(pstJ);
  return DM_SUCCESS;
}

int af_client_invoke_async(dm_in uint64 u64ReqId, dm_in const char *pcCmd, dm_in const char *pcArgsJson) {
  af__cmd_job_st *pstJ = NULL;
  if ((NULL == pcCmd) || ('\0' == pcCmd[0])) { return AF_ERR_CLI_BAD_ARG; }
  pstJ = af__cmd_job_new(u64ReqId, pcCmd, pcArgsJson);
  if (NULL == pstJ) { return DM_ALLOC; }
  if ((NULL != af_rt_loop()) && af_rt_queue_has(AF_LINK_CLI_CMD_REQ)) {
    int iRc = af_rt_post_async(AF_LINK_CLI_CMD_REQ, &pstJ, (uint32)sizeof(pstJ));
    if (DM_SUCCESS != iRc) { af__cmd_job_free(pstJ); return iRc; }
    return DM_SUCCESS;
  }
  af__cmd_on_core(pstJ);
  return DM_SUCCESS;
}
