/**
 * @file    af_client_switch.c
 * @brief   G10 有线探测选路、G11 音频控制/热插拔回调、G13 并行切机探测与 G14 双语 HUD 同步。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "cli_switch"

#include "af_client_internal.h"
#include <stdio.h>
#include <string.h>

#define AF_SW_PROBE_CONN_MS    800u
#define AF_SW_PROBE_READ_MS    1500u
#define AF_SW_WIRED_PACING_US  2000u

typedef struct af__sw_batch {
  uint64 u64ProbeGen;
  uint64 u64ReqId;
  uint32 u32Remaining;
  bool_t bReplied;
} af__sw_batch_st;

typedef struct af__sw_task {
  af__sw_batch_st *pstBatch;
  bool_t bDisplaysTask;
  uint64 u64ProbeGen;
  uint64 u64SessGen;
  af_cli_dev_st stDev;
  char acNewState[16];
  bool_t bGotStatus;
  bool_t bSupportsDirect;
  char aacWired[AF_CLI_MAX_ADDRS][AF_CLI_ADDR_MAX];
  uint32 u32WiredCnt;
  bool_t bMirrored;
  char acDispsJson[AF_CLI_HUD_DISPS_MAX];
} af__sw_task_st;

static void af__cp(dm_out char *pcD, dm_in size_t uC, dm_in const char *pcS) {
  if ((NULL != pcD) && (uC > 0u)) { (void)snprintf(pcD, uC, "%s", (NULL != pcS) ? pcS : ""); }
}

/* ---- 1. G14 双语查询与辅助 ---- */

bool_t af_client_is_use_zh(void) {
  return atomic_load_explicit(&g_stAfCli.bUseZh, memory_order_relaxed) ? DM_TRUE : DM_FALSE;
}

const char *af_cli_loc(dm_in const char *pcZh, dm_in const char *pcEn) {
  return af_client_is_use_zh() ? ((NULL != pcZh) ? pcZh : "") : ((NULL != pcEn) ? pcEn : "");
}

/* ---- 2. G10/G13 /status 元数据抽取（wired_addrs + capabilities.direct） ---- */

static void af__add_wired_str(dm_io af_cli_dev_st *pstDev, dm_in const char *pcAddr) {
  uint32 i = 0u;
  if ((NULL == pstDev) || (NULL == pcAddr) || ('\0' == pcAddr[0])) { return; }
  for (i = 0u; i < pstDev->u32WiredAddrCnt; i++) {
    if (0 == strcmp(pstDev->aacWiredAddrs[i], pcAddr)) { return; }
  }
  if (pstDev->u32WiredAddrCnt < AF_CLI_MAX_ADDRS) {
    af__cp(pstDev->aacWiredAddrs[pstDev->u32WiredAddrCnt++], AF_CLI_ADDR_MAX, pcAddr);
  }
}

void af_cli_store_apply_status(dm_io af_cli_dev_st *pstDev, dm_in yyjson_val *pstSt) {
  yyjson_val *pstCaps = NULL, *pstDir = NULL, *pstWired = NULL;
  if ((NULL == pstDev) || (!yyjson_is_obj(pstSt))) { return; }
  pstCaps = yyjson_obj_get(pstSt, "capabilities");
  if (yyjson_is_obj(pstCaps)) {
    pstDir = yyjson_obj_get(pstCaps, "direct");
    if (yyjson_is_bool(pstDir)) {
      pstDev->bSupportsDirect = yyjson_get_bool(pstDir) ? DM_TRUE : DM_FALSE;
      pstDev->bDirectCapSet = DM_TRUE;
    }
  }
  pstWired = yyjson_obj_get(pstSt, "wired_addrs");
  if (yyjson_is_arr(pstWired)) {
    size_t uI = 0u, uM = 0u;
    yyjson_val *pstIt = NULL;
    pstDev->u32WiredAddrCnt = 0u;
    yyjson_arr_foreach(pstWired, uI, uM, pstIt) {
      const char *pcIp = yyjson_is_str(pstIt)
                             ? yyjson_get_str(pstIt)
                             : (yyjson_is_obj(pstIt) ? yyjson_get_str(yyjson_obj_get(pstIt, "ip")) : NULL);
      af__add_wired_str(pstDev, pcIp);
    }
  }
}

/* ---- 3. G10 有线快速并行 TCP 探测选路 ---- */

static bool_t af__is_wired_subnet(dm_in const char *pcHost) {
  if ((NULL == pcHost) || ('\0' == pcHost[0])) { return DM_FALSE; }
  return ((0 == strncmp(pcHost, "169.254.", 8u)) || (0 == strncmp(pcHost, "172.20.10.", 10u)) ||
          (0 == strncmp(pcHost, "fe80:", 5u)) || (0 == strncmp(pcHost, "FE80:", 5u)))
             ? DM_TRUE
             : DM_FALSE;
}

static void af__add_cand(dm_io char aacBuf[AF_CLI_MAX_ADDRS][AF_CLI_ADDR_MAX], dm_io uint32 *pu32Cnt,
                         dm_in const char *pcRaw, dm_in uint16 u16DefPort) {
  af_cli_http_addr_st stA;
  char acFmt[AF_CLI_ADDR_MAX];
  uint32 i = 0u;
  bool_t bHasPort = DM_FALSE;
  if ((NULL == pcRaw) || ('\0' == pcRaw[0]) || (*pu32Cnt >= AF_CLI_MAX_ADDRS)) { return; }
  if (DM_SUCCESS != af_cli_http_parse_addr(pcRaw, &stA)) { return; }
  if ('[' == pcRaw[0]) {
    const char *pcBrk = strchr(pcRaw, ']');
    bHasPort = ((NULL != pcBrk) && (':' == pcBrk[1])) ? DM_TRUE : DM_FALSE;
  } else {
    const char *pcCol = strchr(pcRaw, ':');
    bHasPort = ((NULL != pcCol) && (pcCol == strrchr(pcRaw, ':'))) ? DM_TRUE : DM_FALSE;
  }
  if (!bHasPort) { stA.u16Port = u16DefPort; }
  (void)snprintf(acFmt, sizeof(acFmt), stA.bIsIpv6 ? "[%s]:%u" : "%s:%u", stA.acHost, (unsigned)stA.u16Port);
  for (i = 0u; i < *pu32Cnt; i++) {
    if (0 == strcmp(aacBuf[i], acFmt)) { return; }
  }
  af__cp(aacBuf[(*pu32Cnt)++], AF_CLI_ADDR_MAX, acFmt);
}

static uint32 af__collect_wired_cands(dm_in const af_cli_dev_st *pstDev, dm_in const char *pcArgsJson,
                                      dm_out char aacOut[AF_CLI_MAX_ADDRS][AF_CLI_ADDR_MAX]) {
  af_cli_http_addr_st stA;
  uint16 u16DefPort = AF_DEFAULT_PORT;
  uint32 u32Cnt = 0u, i = 0u;
  if (('\0' != pstDev->acLastAddr[0]) && (DM_SUCCESS == af_cli_http_parse_addr(pstDev->acLastAddr, &stA))) {
    u16DefPort = stA.u16Port;
  } else if ((pstDev->u32AddrCnt > 0u) && (DM_SUCCESS == af_cli_http_parse_addr(pstDev->aacAddrs[0], &stA))) {
    u16DefPort = stA.u16Port;
  }
  if ((NULL != pcArgsJson) && ('\0' != pcArgsJson[0])) {
    yyjson_doc *pstD = af_json_read(pcArgsJson, strlen(pcArgsJson), 4096u, NULL);
    yyjson_val *pstR = (NULL != pstD) ? yyjson_doc_get_root(pstD) : NULL;
    yyjson_val *pstArr = yyjson_is_obj(pstR) ? yyjson_obj_get(pstR, "wired_addrs") : NULL;
    if (yyjson_is_arr(pstArr)) {
      size_t uI = 0u, uM = 0u; yyjson_val *pstIt = NULL;
      yyjson_arr_foreach(pstArr, uI, uM, pstIt) { af__add_cand(aacOut, &u32Cnt, yyjson_get_str(pstIt), u16DefPort); }
    }
    if (NULL != pstD) { yyjson_doc_free(pstD); }
  }
  for (i = 0u; (i < pstDev->u32WiredAddrCnt) && (i < AF_CLI_MAX_ADDRS); i++) {
    af__add_cand(aacOut, &u32Cnt, pstDev->aacWiredAddrs[i], u16DefPort);
  }
  for (i = 0u; (i < pstDev->u32AddrCnt) && (i < AF_CLI_MAX_ADDRS); i++) {
    if ((DM_SUCCESS == af_cli_http_parse_addr(pstDev->aacAddrs[i], &stA)) && af__is_wired_subnet(stA.acHost)) {
      af__add_cand(aacOut, &u32Cnt, pstDev->aacAddrs[i], u16DefPort);
    }
  }
  return u32Cnt;
}

void af_cli_direct_select_route(dm_in const af_cli_dev_st *pstDev, dm_in const char *pcArgsJson,
                                dm_io af_cli_sess_st *pstSess) {
  char aacWired[AF_CLI_MAX_ADDRS][AF_CLI_ADDR_MAX], acWin[AF_CLI_ADDR_MAX];
  const char *apcW[AF_CLI_MAX_ADDRS], *apcA[AF_CLI_MAX_ADDRS];
  uint32 u32WCnt = 0u, u32ACnt = 0u, u32RttUs = 0xFFFFFFFFu, i = 0u;
  if ((NULL == pstDev) || (NULL == pstSess)) { return; }
  u32WCnt = af__collect_wired_cands(pstDev, pcArgsJson, aacWired);
  for (i = 0u; i < u32WCnt; i++) { apcW[i] = aacWired[i]; }
  if ((u32WCnt > 0u) && (DM_SUCCESS == af_cli_http_probe_wired_fast(apcW, u32WCnt, acWin, &u32RttUs))) {
    af__cp(pstSess->acPeerAddr, sizeof(pstSess->acPeerAddr), acWin);
    pstSess->bWiredTransport = DM_TRUE;
    pstSess->u32ProbeRttUs = u32RttUs;
    pstSess->u32ProbeRttMs = (u32RttUs + 500u) / 1000u;
    pstSess->bWiredLowJitter = (u32RttUs < AF_SW_WIRED_PACING_US) ? DM_TRUE : DM_FALSE;
    return;
  }
  if ('\0' != pstDev->acLastAddr[0]) {
    af__cp(pstSess->acPeerAddr, sizeof(pstSess->acPeerAddr), pstDev->acLastAddr);
    return;
  }
  for (i = 0u; (i < pstDev->u32AddrCnt) && (i < AF_CLI_MAX_ADDRS); i++) {
    if ('\0' != pstDev->aacAddrs[i][0]) { apcA[u32ACnt++] = pstDev->aacAddrs[i]; }
  }
  if (u32ACnt > 0u) {
    af_cli_probe_res_st stPr;
    if (DM_SUCCESS == af_cli_http_probe_wired(apcA, u32ACnt, pstDev->acFp, &stPr)) {
      af__cp(pstSess->acPeerAddr, sizeof(pstSess->acPeerAddr), stPr.acBestAddr);
      pstSess->bWiredTransport = stPr.bIsWired;
      pstSess->u32ProbeRttMs = stPr.u32RttMs;
      pstSess->u32ProbeRttUs = stPr.u32RttMs * 1000u;
      pstSess->bWiredLowJitter = (stPr.bIsWired && (pstSess->u32ProbeRttUs < AF_SW_WIRED_PACING_US)) ? DM_TRUE : DM_FALSE;
    } else {
      af__cp(pstSess->acPeerAddr, sizeof(pstSess->acPeerAddr), apcA[0]);
    }
  }
}

/* ---- 4. G11 音频控制 ACK/BYE 与热插拔设备丢失 T_core 异步处理 ---- */

void af_cli_switch_handle_aud_ctl(dm_in uint64 u64Gen, dm_in uint8 u8Op, dm_in uint8 u8Flags,
                                  dm_in uint8 u8Status) {
  bool_t bDown = DM_FALSE, bMic = DM_FALSE, bSync = DM_FALSE;
  const char *pcBanner = NULL;
  af_cli_sess_lock();
  if ((AF_CLI_ST_IDLE == g_stAfCli.eState) || (u64Gen != g_stAfCli.stSess.u64Gen)) {
    af_cli_sess_unlock();
    return;
  }
  bDown = g_stAfCli.stSess.bAudioDown; bMic = g_stAfCli.stSess.bMicOn;
  if (AF_AUD_CTL_BYE == u8Op) {
    g_stAfCli.stSess.bAudioDown = DM_FALSE; g_stAfCli.stSess.bMicOn = DM_FALSE;
    bDown = DM_FALSE; bMic = DM_FALSE; bSync = DM_TRUE;
  } else if (AF_AUD_CTL_ACK == u8Op) {
    if ((0u == (u8Flags & AF_AUD_STATE_UP_ON)) &&
        ((AF_AUD_STATUS_CAPTURE_ERR == u8Status) || (AF_AUD_STATUS_UNSUPPORTED == u8Status))) {
      g_stAfCli.stSess.bMicOn = DM_FALSE; bMic = DM_FALSE; bSync = DM_TRUE;
      if (AF_AUD_STATUS_UNSUPPORTED == u8Status) { g_stAfCli.stSess.bAudioUpAvailable = DM_FALSE; }
      pcBanner = af_cli_loc("远端麦克风通道不可用，已自动关闭麦克风",
                            "Remote microphone unavailable — mic muted");
    }
    if ((0u == (u8Flags & AF_AUD_STATE_DOWN_ON)) && (AF_AUD_STATUS_NO_OUTPUT_DEVICE == u8Status)) {
      g_stAfCli.stSess.bAudioDown = DM_FALSE; bDown = DM_FALSE; bSync = DM_TRUE;
      pcBanner = af_cli_loc("远端无可用音频输出，已自动关闭电脑声音",
                            "Remote audio output unavailable — audio muted");
    }
  }
  af_cli_sess_unlock();
  if (bSync) {
    (void)af_cli_aud_set_state(bDown, bMic);
    if (NULL != pcBanner) { af_cli_cards_push_hud_banner(pcBanner, 3000u); }
    af_cli_cards_push_hud_sync();
  }
}

void af_cli_switch_handle_aud_dev_lost(dm_in bool_t bOutputLost, dm_in bool_t bMicLost) {
  bool_t bDown = DM_FALSE, bMic = DM_FALSE;
  const char *pcBanner = NULL;
  af_cli_sess_lock();
  if (AF_CLI_ST_IDLE == g_stAfCli.eState) { af_cli_sess_unlock(); return; }
  if (bOutputLost) { g_stAfCli.stSess.bAudioDown = DM_FALSE; }
  if (bMicLost) { g_stAfCli.stSess.bMicOn = DM_FALSE; }
  bDown = g_stAfCli.stSess.bAudioDown; bMic = g_stAfCli.stSess.bMicOn;
  af_cli_sess_unlock();
  (void)af_cli_aud_set_state(bDown, bMic);
  if (bOutputLost && bMicLost) {
    pcBanner = af_cli_loc("音频输入与输出设备已断开，已自动关闭声音和麦克风",
                          "Audio output and mic disconnected — audio muted");
  } else if (bMicLost) {
    pcBanner = af_cli_loc("麦克风设备不可用，已自动关闭麦克风",
                          "Microphone unavailable — mic muted");
  } else if (bOutputLost) {
    pcBanner = af_cli_loc("音频输出设备不可用，已自动静音",
                          "Audio output unavailable — audio muted");
  }
  if (NULL != pcBanner) { af_cli_cards_push_hud_banner(pcBanner, 3000u); }
  af_cli_cards_push_hud_sync();
}

/* ---- 5. G11/G13/G14 统一 HUD 状态同步推送 ---- */

static yyjson_mut_val *af__copy_hud_disps(dm_io yyjson_mut_doc *pstD, dm_in uint64 u64Gen, dm_out bool_t *pbMir) {
  char acJson[AF_CLI_HUD_DISPS_MAX]; bool_t bOk = DM_FALSE;
  yyjson_mut_val *pstArr = NULL;
  *pbMir = DM_FALSE; acJson[0] = '\0';
  af_cli_sess_lock();
  if ((0u != u64Gen) && (g_stAfCli.u64HudDispGen == u64Gen) && ('\0' != g_stAfCli.acHudDispsJson[0])) {
    af__cp(acJson, sizeof(acJson), g_stAfCli.acHudDispsJson);
    *pbMir = g_stAfCli.bHudDispMirrored; bOk = DM_TRUE;
  }
  af_cli_sess_unlock();
  if (bOk) {
    yyjson_doc *pstP = af_json_read(acJson, strlen(acJson), sizeof(acJson), NULL);
    yyjson_val *pstR = (NULL != pstP) ? yyjson_doc_get_root(pstP) : NULL;
    if (yyjson_is_arr(pstR)) { pstArr = yyjson_val_mut_copy(pstD, pstR); }
    if (NULL != pstP) { yyjson_doc_free(pstP); }
  }
  return (NULL != pstArr) ? pstArr : yyjson_mut_arr(pstD);
}

static void af__add_hud_devices(dm_io yyjson_mut_doc *pstD, dm_io yyjson_mut_val *pstDevs,
                                dm_in const af_cli_sess_snap_st *pstSnap) {
  af_cli_dev_st *pastD = (af_cli_dev_st *)dm_calloc_tag(AF_CLI_MAX_DEVS, sizeof(*pastD), AF_TAG_CLIENT_CORE);
  uint32 u32N = (NULL != pastD) ? af_cli_store_snapshot(pastD, AF_CLI_MAX_DEVS) : 0u;
  uint32 i = 0u;
  for (i = 0u; i < u32N; i++) {
    yyjson_mut_val *pstO = yyjson_mut_obj(pstD);
    bool_t bSelf = af_cli_is_self_fp(pastD[i].acFp);
    bool_t bCur = ((AF_CLI_ST_IDLE != pstSnap->eState) && (0 == strcmp(pastD[i].acId, pstSnap->acDevId))) ? DM_TRUE : DM_FALSE;
    const char *pcSt = bCur ? "online" : (('\0' != pastD[i].acLastState[0]) ? pastD[i].acLastState : "offline");
    bool_t bOn = ((0 == strcmp(pcSt, "online")) || (0 == strcmp(pcSt, "showing"))) ? DM_TRUE : DM_FALSE;
    bool_t bSupDir = ((!pastD[i].bDirectCapSet) || pastD[i].bSupportsDirect) ? DM_TRUE : DM_FALSE;
    bool_t bCanSw = ((!bSelf) && (!bCur) && bSupDir && bOn) ? DM_TRUE : DM_FALSE;
    if (NULL == pstO) { continue; }
    (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "id", pastD[i].acId);
    (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "name", pastD[i].acName);
    (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "host_os", pastD[i].acHostOs);
    (void)yyjson_mut_obj_add_strcpy(pstD, pstO, "state", pcSt);
    (void)yyjson_mut_obj_add_bool(pstD, pstO, "online", bOn ? true : false);
    (void)yyjson_mut_obj_add_bool(pstD, pstO, "current", bCur ? true : false);
    (void)yyjson_mut_obj_add_bool(pstD, pstO, "is_self", bSelf ? true : false);
    (void)yyjson_mut_obj_add_bool(pstD, pstO, "probing", ((!bCur) && pastD[i].bSwitchProbing) ? true : false);
    (void)yyjson_mut_obj_add_bool(pstD, pstO, "supports_direct", bSupDir ? true : false);
    (void)yyjson_mut_obj_add_bool(pstD, pstO, "can_switch", bCanSw ? true : false);
    (void)yyjson_mut_arr_append(pstDevs, pstO);
  }
  if (NULL != pastD) { dm_mem_zeroize(pastD, AF_CLI_MAX_DEVS * sizeof(*pastD)); dm_free_tag(pastD); }
}

void af_cli_cards_push_hud_sync(void) {
  yyjson_mut_doc *pstD = yyjson_mut_doc_new(af_json_alc());
  yyjson_mut_val *pstR = NULL, *pstDevs = NULL;
  af_cli_sess_snap_st stSnap; af_cli_caps_st stCaps;
  bool_t bMir = DM_FALSE, bMicAvail = DM_FALSE, bSwProb = DM_FALSE;
  const char *pcMicRsn = ""; char *pcJ = NULL;
  if ((NULL == g_stAfCli.stOps.pfUiEvalJs) || (NULL == pstD)) { if (NULL != pstD) { yyjson_mut_doc_free(pstD); } return; }
  af_cli_sess_snapshot(&stSnap);
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_lock(&g_stAfCli.stStoreMtx); }
  stCaps = g_stAfCli.stCaps; bSwProb = g_stAfCli.bSwitchProbing;
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_unlock(&g_stAfCli.stStoreMtx); }
  bMicAvail = ((!stSnap.bLoopbackGuard) && ((AF_CLI_ST_IDLE == stSnap.eState) || stSnap.bAudioUpAvailable)) ? DM_TRUE : DM_FALSE;
  if (stSnap.bLoopbackGuard) { pcMicRsn = af_cli_loc("同机防回环门控已启用", "Loopback guard active on local machine"); }
  else if (!bMicAvail) { pcMicRsn = af_cli_loc("远端电脑未开启虚拟麦克风", "Remote host does not support microphone uplink"); }
  pstR = yyjson_mut_obj(pstD); pstDevs = yyjson_mut_arr(pstD); yyjson_mut_doc_set_root(pstD, pstR);
  (void)yyjson_mut_obj_add_str(pstD, pstR, "mode", ('\0' != stSnap.acHudMode[0]) ? stSnap.acHudMode : "collapsed");
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "use_zh", af_client_is_use_zh() ? true : false);
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "has_battery", stCaps.bHasBattery ? true : false);
  (void)yyjson_mut_obj_add_sint(pstD, pstR, "battery_pct", stCaps.bHasBattery ? stCaps.i32BatteryPct : -1);
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "battery_charging", stCaps.bBatteryCharging ? true : false);
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "audio_available", true);
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "audio_down", stSnap.bAudioDown ? true : false);
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "mic_available", bMicAvail ? true : false);
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "mic_on", (bMicAvail && stSnap.bMicOn) ? true : false);
  (void)yyjson_mut_obj_add_str(pstD, pstR, "mic_disabled_reason", pcMicRsn);
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "switch_probing", bSwProb ? true : false);
  (void)yyjson_mut_obj_add_strcpy(pstD, pstR, "current_id", stSnap.acDevId);
  (void)yyjson_mut_obj_add_strcpy(pstD, pstR, "current_name", stSnap.acDevName);
  af__add_hud_devices(pstD, pstDevs, &stSnap);
  (void)yyjson_mut_obj_add_val(pstD, pstR, "devices", pstDevs);
  (void)yyjson_mut_obj_add_val(pstD, pstR, "displays", af__copy_hud_disps(pstD, stSnap.u64Gen, &bMir));
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "display_mirrored", bMir ? true : false);
  (void)yyjson_mut_obj_add_str(pstD, pstR, "escape_hotkey", ('\0' != stCaps.acEscapeHotkey[0]) ? stCaps.acEscapeHotkey : "Ctrl+Alt+Shift+Q");
  pcJ = af_json_write_mut(pstD, NULL); yyjson_mut_doc_free(pstD);
  if (NULL != pcJ) { af_cli_eval_js("hud", "window.__afarHudSync", pcJ); af_json_free_str(pcJ); }
}

/* ---- 6. G13 切机弹窗瞬开 + AF_LANE_DEFAULT 并行探测扇入 ---- */

static int af__sw_http_get(dm_in const af_cli_dev_st *pstDev, dm_in const char *pcPath,
                           dm_out af_cli_http_resp_st *pstResp) {
  char acTok[AF_CLI_TOKEN_MAX];
  const char *apcTry[AF_CLI_MAX_ADDRS + 1u];
  uint32 u32Try = 0u, i = 0u;
  int iRc = AF_ERR_CLI_OFFLINE;
  memset(pstResp, 0, sizeof(*pstResp)); memset(acTok, 0, sizeof(acTok));
  (void)af_cli_secret_get_token(pstDev->acId, acTok, sizeof(acTok));
  if ('\0' != pstDev->acLastAddr[0]) { apcTry[u32Try++] = pstDev->acLastAddr; }
  for (i = 0u; (i < pstDev->u32AddrCnt) && (i < AF_CLI_MAX_ADDRS); i++) {
    if (('\0' != pstDev->aacAddrs[i][0]) && (0 != strcmp(pstDev->aacAddrs[i], pstDev->acLastAddr))) {
      apcTry[u32Try++] = pstDev->aacAddrs[i];
    }
  }
  for (i = 0u; i < u32Try; i++) {
    af_cli_http_req_st stReq; memset(&stReq, 0, sizeof(stReq));
    stReq.pcMethod = "GET"; stReq.pcAddr = apcTry[i]; stReq.pcPath = pcPath;
    stReq.pcBearer = ('\0' != acTok[0]) ? acTok : NULL; stReq.pcPinFp = pstDev->acFp;
    stReq.u32ConnMs = AF_SW_PROBE_CONN_MS; stReq.u32ReadMs = AF_SW_PROBE_READ_MS;
    iRc = af_cli_http_req(&stReq, pstResp);
    if (DM_SUCCESS == iRc) { break; }
    af_cli_http_resp_free(pstResp);
  }
  dm_mem_zeroize(acTok, sizeof(acTok));
  return iRc;
}

static void af__sw_work_displays(dm_io af__sw_task_st *pstT) {
  af_cli_http_resp_st stResp; yyjson_doc *pstD = NULL; yyjson_val *pstR = NULL, *pstArr = NULL;
  if ((DM_SUCCESS != af__sw_http_get(&pstT->stDev, "/displays", &stResp)) ||
      (200u != stResp.u32Status) || (NULL == stResp.pu8Body)) { af_cli_http_resp_free(&stResp); return; }
  pstD = af_json_read((const char *)stResp.pu8Body, stResp.u32BodyLen, 65536u, NULL);
  af_cli_http_resp_free(&stResp);
  pstR = (NULL != pstD) ? yyjson_doc_get_root(pstD) : NULL;
  pstArr = yyjson_is_obj(pstR) ? yyjson_obj_get(pstR, "displays") : NULL;
  pstT->bMirrored = (yyjson_is_obj(pstR) && yyjson_get_bool(yyjson_obj_get(pstR, "mirrored"))) ? DM_TRUE : DM_FALSE;
  if (yyjson_is_arr(pstArr)) {
    yyjson_mut_doc *pstMD = yyjson_mut_doc_new(af_json_alc());
    if (NULL != pstMD) {
      char *pcJ = NULL;
      yyjson_mut_doc_set_root(pstMD, yyjson_val_mut_copy(pstMD, pstArr));
      pcJ = af_json_write_mut(pstMD, NULL); yyjson_mut_doc_free(pstMD);
      if (NULL != pcJ) { af__cp(pstT->acDispsJson, sizeof(pstT->acDispsJson), pcJ); af_json_free_str(pcJ); }
    }
  }
  if (NULL != pstD) { yyjson_doc_free(pstD); }
}

static void af__sw_work_dev(dm_io af__sw_task_st *pstT) {
  af_cli_http_resp_st stResp;
  int iRc = af__sw_http_get(&pstT->stDev, "/status", &stResp);
  pstT->bSupportsDirect = DM_TRUE;
  if ((DM_SUCCESS == iRc) && (200u == stResp.u32Status)) {
    af__cp(pstT->acNewState, sizeof(pstT->acNewState), "online");
    if (NULL != stResp.pu8Body) {
      yyjson_doc *pstD = af_json_read((const char *)stResp.pu8Body, stResp.u32BodyLen, 65536u, NULL);
      yyjson_val *pstR = (NULL != pstD) ? yyjson_doc_get_root(pstD) : NULL;
      if (yyjson_is_obj(pstR)) {
        const char *pcS = yyjson_get_str(yyjson_obj_get(pstR, "state"));
        if ((NULL != pcS) && (0 == strcmp(pcS, "showing"))) { af__cp(pstT->acNewState, sizeof(pstT->acNewState), "showing"); }
        af_cli_store_apply_status(&pstT->stDev, pstR);
        pstT->bSupportsDirect = ((!pstT->stDev.bDirectCapSet) || pstT->stDev.bSupportsDirect) ? DM_TRUE : DM_FALSE;
        pstT->bGotStatus = DM_TRUE;
        pstT->u32WiredCnt = pstT->stDev.u32WiredAddrCnt;
        memcpy(pstT->aacWired, pstT->stDev.aacWiredAddrs, sizeof(pstT->aacWired));
      }
      if (NULL != pstD) { yyjson_doc_free(pstD); }
    }
  } else if ((DM_SUCCESS == iRc) && (401u == stResp.u32Status)) {
    af__cp(pstT->acNewState, sizeof(pstT->acNewState), "attention");
  } else {
    af__cp(pstT->acNewState, sizeof(pstT->acNewState), "offline");
  }
  af_cli_http_resp_free(&stResp);
}

static void af__sw_task_work(dm_io void *pvArg) {
  af__sw_task_st *pstT = (af__sw_task_st *)pvArg;
  if (NULL == pstT) { return; }
  if (pstT->bDisplaysTask) { af__sw_work_displays(pstT); }
  else { af__sw_work_dev(pstT); }
}

static void af__sw_apply_dev_result(dm_in const af__sw_task_st *pstT) {
  uint32 i = 0u, j = 0u;
  if (!g_stAfCli.bStoreMtxInit) { return; }
  dm_mutex_lock(&g_stAfCli.stStoreMtx);
  for (i = 0u; i < g_stAfCli.u32DevCnt; i++) {
    if (0 != strcmp(g_stAfCli.astDevs[i].acId, pstT->stDev.acId)) { continue; }
    af__cp(g_stAfCli.astDevs[i].acLastState, sizeof(g_stAfCli.astDevs[i].acLastState), pstT->acNewState);
    g_stAfCli.astDevs[i].bSwitchProbing = DM_FALSE;
    if (pstT->bGotStatus) {
      g_stAfCli.astDevs[i].bSupportsDirect = pstT->bSupportsDirect;
      g_stAfCli.astDevs[i].bDirectCapSet = DM_TRUE;
      if (pstT->u32WiredCnt > 0u) {
        g_stAfCli.astDevs[i].u32WiredAddrCnt = pstT->u32WiredCnt;
        for (j = 0u; (j < pstT->u32WiredCnt) && (j < AF_CLI_MAX_ADDRS); j++) {
          af__cp(g_stAfCli.astDevs[i].aacWiredAddrs[j], AF_CLI_ADDR_MAX, pstT->aacWired[j]);
        }
      }
    }
    break;
  }
  dm_mutex_unlock(&g_stAfCli.stStoreMtx);
}

static void af__sw_task_after(dm_io void *pvArg, dm_in int iStatus) {
  af__sw_task_st *pstT = (af__sw_task_st *)pvArg;
  af__sw_batch_st *pstB = NULL;
  bool_t bCurrentGen = DM_FALSE, bDone = DM_FALSE;
  (void)iStatus;
  if (NULL == pstT) { return; }
  pstB = pstT->pstBatch;
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_lock(&g_stAfCli.stStoreMtx); }
  bCurrentGen = (pstT->u64ProbeGen == g_stAfCli.u64SwitchProbeGen) ? DM_TRUE : DM_FALSE;
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_unlock(&g_stAfCli.stStoreMtx); }
  if (bCurrentGen) {
    if (pstT->bDisplaysTask && ('\0' != pstT->acDispsJson[0])) {
      af_cli_sess_lock();
      if (pstT->u64SessGen == g_stAfCli.stSess.u64Gen) {
        g_stAfCli.u64HudDispGen = pstT->u64SessGen; g_stAfCli.bHudDispMirrored = pstT->bMirrored;
        af__cp(g_stAfCli.acHudDispsJson, sizeof(g_stAfCli.acHudDispsJson), pstT->acDispsJson);
      }
      af_cli_sess_unlock();
    } else if (!pstT->bDisplaysTask) {
      af__sw_apply_dev_result(pstT);
    }
  }
  if (NULL != pstB) {
    if (pstB->u32Remaining > 0u) { pstB->u32Remaining--; }
    bDone = (0u == pstB->u32Remaining) ? DM_TRUE : DM_FALSE;
    if (bDone && bCurrentGen) {
      if (g_stAfCli.bStoreMtxInit) { dm_mutex_lock(&g_stAfCli.stStoreMtx); }
      g_stAfCli.bSwitchProbing = DM_FALSE;
      if (g_stAfCli.bStoreMtxInit) { dm_mutex_unlock(&g_stAfCli.stStoreMtx); }
    }
    if (bCurrentGen) { af_cli_cards_push_hud_sync(); }
    if (bDone) {
      if ((!pstB->bReplied) && (NULL != g_stAfCli.stOps.pfCmdReply)) {
        g_stAfCli.stOps.pfCmdReply(pstB->u64ReqId, "{\"ok\":true,\"data\":{\"ok\":true}}");
      }
      dm_free_tag(pstB);
    }
  }
  dm_mem_zeroize(pstT, sizeof(*pstT)); dm_free_tag(pstT);
}

static af__sw_task_st *af__sw_new_task(dm_io af__sw_batch_st *pstB, dm_in bool_t bDisp,
                                       dm_in uint64 u64SessGen, dm_in const af_cli_dev_st *pstDev) {
  af__sw_task_st *pstT = (af__sw_task_st *)dm_calloc_tag(1u, sizeof(*pstT), AF_TAG_CLIENT_CORE);
  if (NULL == pstT) { return NULL; }
  pstT->pstBatch = pstB; pstT->bDisplaysTask = bDisp;
  pstT->u64ProbeGen = pstB->u64ProbeGen; pstT->u64SessGen = u64SessGen;
  pstT->stDev = *pstDev;
  return pstT;
}

void af_cli_switch_open_async(dm_in uint64 u64ReqId) {
  af_cli_sess_snap_st stSnap; af_cli_dev_st *pastD = NULL, stCur;
  af__sw_task_st *apstTasks[AF_CLI_MAX_DEVS + 1u];
  af__sw_batch_st *pstB = NULL;
  uint32 u32N = 0u, u32TCnt = 0u, i = 0u; uint64 u64Gen = 0u;
  af_cli_sess_snapshot(&stSnap);
  pstB = (af__sw_batch_st *)dm_calloc_tag(1u, sizeof(*pstB), AF_TAG_CLIENT_CORE);
  pastD = (af_cli_dev_st *)dm_calloc_tag(AF_CLI_MAX_DEVS, sizeof(*pastD), AF_TAG_CLIENT_CORE);
  if ((NULL == pstB) || (NULL == pastD)) {
    if (NULL != pstB) { dm_free_tag(pstB); }
    if (NULL != pastD) { dm_free_tag(pastD); }
    if (NULL != g_stAfCli.stOps.pfCmdReply) { g_stAfCli.stOps.pfCmdReply(u64ReqId, "{\"ok\":false,\"err\":{\"code\":\"internal\"}}"); }
    return;
  }
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_lock(&g_stAfCli.stStoreMtx); }
  u64Gen = ++g_stAfCli.u64SwitchProbeGen;
  g_stAfCli.bSwitchProbing = DM_TRUE;
  for (i = 0u; i < g_stAfCli.u32DevCnt; i++) {
    bool_t bSelf = (('\0' != g_stAfCli.acSelfFp[0]) && ('\0' != g_stAfCli.astDevs[i].acFp[0]) &&
                    dm_crypto_const_eq(g_stAfCli.acSelfFp, g_stAfCli.astDevs[i].acFp, AF_CLI_FP_HEX_LEN))
                       ? DM_TRUE
                       : DM_FALSE;
    bool_t bCur = (0 == strcmp(g_stAfCli.astDevs[i].acId, stSnap.acDevId)) ? DM_TRUE : DM_FALSE;
    g_stAfCli.astDevs[i].bSwitchProbing = ((!bSelf) && (!bCur)) ? DM_TRUE : DM_FALSE;
  }
  u32N = g_stAfCli.u32DevCnt;
  if (u32N > 0u) { memcpy(pastD, g_stAfCli.astDevs, (size_t)u32N * sizeof(af_cli_dev_st)); }
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_unlock(&g_stAfCli.stStoreMtx); }
  af_cli_cards_push_hud_sync();
  pstB->u64ProbeGen = u64Gen; pstB->u64ReqId = u64ReqId;
  if (('\0' != stSnap.acDevId[0]) && (DM_SUCCESS == af_cli_store_find(stSnap.acDevId, &stCur))) {
    af__sw_task_st *pstT = af__sw_new_task(pstB, DM_TRUE, stSnap.u64Gen, &stCur);
    if (NULL != pstT) { apstTasks[u32TCnt++] = pstT; }
  }
  for (i = 0u; i < u32N; i++) {
    if ((!af_cli_is_self_fp(pastD[i].acFp)) && (0 != strcmp(pastD[i].acId, stSnap.acDevId))) {
      af__sw_task_st *pstT = af__sw_new_task(pstB, DM_FALSE, stSnap.u64Gen, &pastD[i]);
      if (NULL != pstT) { apstTasks[u32TCnt++] = pstT; }
    }
  }
  dm_mem_zeroize(pastD, AF_CLI_MAX_DEVS * sizeof(*pastD)); dm_free_tag(pastD);
  if (0u == u32TCnt) {
    if (g_stAfCli.bStoreMtxInit) { dm_mutex_lock(&g_stAfCli.stStoreMtx); }
    g_stAfCli.bSwitchProbing = DM_FALSE;
    if (g_stAfCli.bStoreMtxInit) { dm_mutex_unlock(&g_stAfCli.stStoreMtx); }
    af_cli_cards_push_hud_sync();
    if (NULL != g_stAfCli.stOps.pfCmdReply) { g_stAfCli.stOps.pfCmdReply(u64ReqId, "{\"ok\":true,\"data\":{\"ok\":true}}"); }
    dm_free_tag(pstB);
    return;
  }
  pstB->u32Remaining = u32TCnt;
  for (i = 0u; i < u32TCnt; i++) {
    if ((NULL == af_rt_loop()) || (DM_SUCCESS != af_rt_pool_submit(AF_LANE_DEFAULT, af__sw_task_work, af__sw_task_after, apstTasks[i]))) {
      af__sw_task_work(apstTasks[i]); af__sw_task_after(apstTasks[i], DM_SUCCESS);
    }
  }
}

/* ---- 7. G15 电源休眠/唤醒与 DFX 只读运维快照 / L3 开关 ---- */

void af_cli_direct_log_summary(dm_in af_cli_end_reason_et eReason) {
  uint64 u64Now = dm_hrtime() / 1000000ULL;
  uint32 u32Dur = ((g_stAfCli.stSess.u64StartMs > 0u) && (u64Now >= g_stAfCli.stSess.u64StartMs))
                      ? (uint32)((u64Now - g_stAfCli.stSess.u64StartMs) / 1000ULL) : 0u;
  DM_LOG_INFO("[client] session_summary: gen=%llu dur_s=%u fps_avg=%u rtt_ms=%u fec_rec=%llu "
              "drop=%llu idr=%llu aead_err=%llu end_reason=%d",
              (unsigned long long)g_stAfCli.stSess.u64Gen, (unsigned)u32Dur,
              (unsigned)dm_diag_load(&g_stAfCli.stDfx.stFpsAvg),
              (unsigned)dm_diag_load(&g_stAfCli.stDfx.stRttMs),
              (unsigned long long)dm_diag_load(&g_stAfCli.stDfx.stVidFecRec),
              (unsigned long long)dm_diag_load(&g_stAfCli.stDfx.stVidDropFrames),
              (unsigned long long)dm_diag_load(&g_stAfCli.stDfx.stIdrReqCnt),
              (unsigned long long)dm_diag_load(&g_stAfCli.stDfx.stAeadErrCnt), (int)eReason);
}

void af_cli_switch_handle_power(dm_in bool_t bWillSleep) {
  char acId[AF_CLI_ID_MAX];
  af_cli_state_et eSt = AF_CLI_ST_IDLE;
  if (bWillSleep) {
    if (AF_CLI_ST_IDLE == g_stAfCli.eState) { return; }
    af_cli_sess_lock(); g_stAfCli.stSess.bHostSuspended = DM_TRUE; af_cli_sess_unlock();
    af_cli_in_send_release_all(3u);
    return;
  }
  af_cli_sess_lock();
  g_stAfCli.stSess.bHostSuspended = DM_FALSE;
  eSt = g_stAfCli.eState;
  af__cp(acId, sizeof(acId), g_stAfCli.stSess.acDevId);
  af_cli_sess_unlock();
  if ((AF_CLI_ST_IDLE == eSt) || ('\0' == acId[0])) { return; }
  af_cli_in_send_release_all(1u);
  af_cli_cards_push_hud_banner(af_cli_loc("系统已唤醒，正在重连...", "System woke — reconnecting..."), 3000u);
  af_cli_direct_stop(AF_CLI_END_SWITCH_DEV, NULL);
  (void)af_cli_direct_start(acId, "{\"takeover\":true}", 0u);
}

void af_client_get_diag(dm_out af_cli_diag_snap_st *pstOut) {
  af_cli_sess_snap_st stSnap;
  uint32 i = 0u;
  if (NULL == pstOut) { return; }
  memset(pstOut, 0, sizeof(*pstOut));
  af_cli_sess_snapshot(&stSnap);
  pstOut->eState = stSnap.eState; pstOut->u64Gen = stSnap.u64Gen;
  af__cp(pstOut->acTargetName, sizeof(pstOut->acTargetName), stSnap.acDevName);
  af__cp(pstOut->acHudMode, sizeof(pstOut->acHudMode), stSnap.acHudMode);
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_lock(&g_stAfCli.stStoreMtx); }
  pstOut->bHasBattery = g_stAfCli.stCaps.bHasBattery; pstOut->i32BatteryPct = g_stAfCli.stCaps.i32BatteryPct;
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_unlock(&g_stAfCli.stStoreMtx); }
  pstOut->u64VidRxPkts = dm_diag_load(&g_stAfCli.stDfx.stVidRxPkts); pstOut->u64VidFecRec = dm_diag_load(&g_stAfCli.stDfx.stVidFecRec);
  pstOut->u64VidDecFrames = dm_diag_load(&g_stAfCli.stDfx.stVidDecFrames); pstOut->u64VidDropFrames = dm_diag_load(&g_stAfCli.stDfx.stVidDropFrames);
  pstOut->u64IdrReqCnt = dm_diag_load(&g_stAfCli.stDfx.stIdrReqCnt); pstOut->u64InTxPkts = dm_diag_load(&g_stAfCli.stDfx.stInTxPkts);
  pstOut->u64AudRxUnderrun = dm_diag_load(&g_stAfCli.stDfx.stAudRxUnderrun); pstOut->u64AudTxPkts = dm_diag_load(&g_stAfCli.stDfx.stAudTxPkts);
  pstOut->u64AeadErrCnt = dm_diag_load(&g_stAfCli.stDfx.stAeadErrCnt);
  pstOut->u32RttMs = (uint32)dm_diag_load(&g_stAfCli.stDfx.stRttMs); pstOut->u32FpsAvg = (uint32)dm_diag_load(&g_stAfCli.stDfx.stFpsAvg);
  if (g_stAfCli.stDfx.bRingMtxInit) { dm_mutex_lock(&g_stAfCli.stDfx.stRingMtx); }
  pstOut->u32TransCnt = g_stAfCli.stDfx.u32TransCnt;
  if (pstOut->u32TransCnt > 0u) {
    uint32 u32S = (g_stAfCli.stDfx.u32TransHead + AF_CLI_DIAG_RING_MAX - pstOut->u32TransCnt) % AF_CLI_DIAG_RING_MAX;
    for (i = 0u; i < pstOut->u32TransCnt; i++) { pstOut->astTrans[i] = g_stAfCli.stDfx.astTrans[(u32S + i) % AF_CLI_DIAG_RING_MAX]; }
  }
  if (g_stAfCli.stDfx.bRingMtxInit) { dm_mutex_unlock(&g_stAfCli.stDfx.stRingMtx); }
}

int af_client_set_trace(dm_in af_cli_trace_mod_et eMod, dm_in uint32 u32Sec) {
  uint32 u32Eff = 0u;
  if ((eMod < AF_CLI_TRACE_OFF) || (eMod > AF_CLI_TRACE_ALL)) { return AF_ERR_CLI_BAD_ARG; }
  if (AF_CLI_TRACE_OFF == eMod) {
    dm_diag_l3_arm(&g_stAfCli.stDfx.stTraceVidNs, 0u); dm_diag_l3_arm(&g_stAfCli.stDfx.stTraceInNs, 0u);
    dm_diag_l3_arm(&g_stAfCli.stDfx.stTraceAudNs, 0u); dm_diag_l3_arm(&g_stAfCli.stDfx.stTraceHudNs, 0u);
    DM_LOG_INFO("[client] trace set mod=off sec=0"); return DM_SUCCESS;
  }
  u32Eff = (0u == u32Sec) ? 60u : ((u32Sec > DM_DIAG_L3_MAX_SEC) ? DM_DIAG_L3_MAX_SEC : u32Sec);
  if ((AF_CLI_TRACE_VID == eMod) || (AF_CLI_TRACE_ALL == eMod)) { dm_diag_l3_arm(&g_stAfCli.stDfx.stTraceVidNs, u32Eff); }
  if ((AF_CLI_TRACE_IN == eMod) || (AF_CLI_TRACE_ALL == eMod)) { dm_diag_l3_arm(&g_stAfCli.stDfx.stTraceInNs, u32Eff); }
  if ((AF_CLI_TRACE_AUD == eMod) || (AF_CLI_TRACE_ALL == eMod)) { dm_diag_l3_arm(&g_stAfCli.stDfx.stTraceAudNs, u32Eff); }
  if ((AF_CLI_TRACE_HUD == eMod) || (AF_CLI_TRACE_ALL == eMod)) { dm_diag_l3_arm(&g_stAfCli.stDfx.stTraceHudNs, u32Eff); }
  DM_LOG_INFO("[client] trace set mod=%d sec=%u", (int)eMod, (unsigned)u32Eff);
  return DM_SUCCESS;
}
