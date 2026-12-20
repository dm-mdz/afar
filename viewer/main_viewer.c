/**
 * @file    main_viewer.c
 * @brief   afar-viewer 独立桌面控端进程主入口、CLI 子命令、单实例唤醒与本机 IPC 处理。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "viewer"

#include "af_modules.h"
#include "af_viewer_plat.h"
#include "base/af_json.h"
#include "base/af_rt.h"
#include "client/af_client.h"

#include <dm/diag.h>
#include <dm/log.h>
#include <dm/mem.h>

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AF_VW_PATH_MAX     512u
#define AF_VW_IPC_RESP_MAX 8192u
#define AF_VW_IPC_WAIT_MS  3000u

static char g_acVwDataDir[AF_VW_PATH_MAX];
static char g_acVwUiDir[AF_VW_PATH_MAX];
static char g_acVwHostName[65];
static af_rt_cfg_st g_stVwRtCfg;
static dm_mutex_t g_stVwSyncMtx;
static dm_cond_t g_stVwSyncCv;
static bool_t g_bVwSyncInit, g_bVwCoreReady, g_bVwCoreExited;
static int g_iVwCoreExit;

static const char *af__state_name(dm_in af_cli_state_et eSt) {
  switch (eSt) {
    case AF_CLI_ST_CONNECTING: return "connecting";
    case AF_CLI_ST_STREAMING: return "streaming";
    case AF_CLI_ST_HUD_OPEN: return "hud_open";
    case AF_CLI_ST_RECONNECTING: return "reconnecting";
    case AF_CLI_ST_STOPPING: return "stopping";
    case AF_CLI_ST_IDLE:
    default: return "idle";
  }
}

static bool_t af__parse_trace_mod(dm_in const char *pcM, dm_out af_cli_trace_mod_et *peOut) {
  if ((NULL == pcM) || (NULL == peOut)) { return DM_FALSE; }
  if (0 == strcmp(pcM, "vid")) { *peOut = AF_CLI_TRACE_VID; return DM_TRUE; }
  if (0 == strcmp(pcM, "in")) { *peOut = AF_CLI_TRACE_IN; return DM_TRUE; }
  if (0 == strcmp(pcM, "aud")) { *peOut = AF_CLI_TRACE_AUD; return DM_TRUE; }
  if (0 == strcmp(pcM, "hud")) { *peOut = AF_CLI_TRACE_HUD; return DM_TRUE; }
  if (0 == strcmp(pcM, "all")) { *peOut = AF_CLI_TRACE_ALL; return DM_TRUE; }
  if (0 == strcmp(pcM, "off")) { *peOut = AF_CLI_TRACE_OFF; return DM_TRUE; }
  return DM_FALSE;
}

static uint32 af__clamp_sec(dm_in af_cli_trace_mod_et eM, dm_in uint32 u32Raw) {
  if (AF_CLI_TRACE_OFF == eM) { return 0u; }
  if (0u == u32Raw) { return 60u; }
  return (u32Raw > DM_DIAG_L3_MAX_SEC) ? DM_DIAG_L3_MAX_SEC : u32Raw;
}

static void af__ipc_send(dm_in const af_rt_msg_st *pstM, dm_in int iSt, dm_in const char *pcJ) {
  af_rt_ipc_reply_st stRep;
  const char *pcB = (NULL != pcJ) ? pcJ : "{}";
  if (DM_SUCCESS == af_rt_ipc_reply_take(pstM, &stRep)) {
    (void)af_rt_ipc_reply_send(&stRep, iSt, pcB, (uint32)strlen(pcB));
  }
}

static yyjson_mut_val *af__probe_obj(dm_io yyjson_mut_doc *pstD, dm_in const af_vw_codec_probe_st *pstP) {
  yyjson_mut_val *pstO = yyjson_mut_obj(pstD);
  if (NULL == pstO) { return NULL; }
  (void)yyjson_mut_obj_add_str(pstD, pstO, "backend", pstP->acBackend);
  (void)yyjson_mut_obj_add_str(pstD, pstO, "display", pstP->acDisplay);
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "hevc420", pstP->bHevc420 ? true : false);
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "hevc444", pstP->bHevc444 ? true : false);
  (void)yyjson_mut_obj_add_bool(pstD, pstO, "webview_ready", pstP->bWebViewReady ? true : false);
  (void)yyjson_mut_obj_add_str(pstD, pstO, "webview_ver", pstP->acWebViewVer);
  return pstO;
}

static int af__on_ipc_wake(dm_io af_rt_msg_st *pstMsg) {
  uint64 u64WakeTickMs = 0ULL;
  if ((NULL != pstMsg) && (NULL != pstMsg->pu8Data) && (pstMsg->u32Len > 0u)) {
    yyjson_doc *pstD = af_json_read((const char *)pstMsg->pu8Data, pstMsg->u32Len, 1024u, NULL);
    yyjson_val *pstR = (NULL != pstD) ? yyjson_doc_get_root(pstD) : NULL;
    yyjson_val *pstT = yyjson_is_obj(pstR) ? yyjson_obj_get(pstR, "wake_tick_ms") : NULL;
    if (yyjson_is_uint(pstT)) { u64WakeTickMs = yyjson_get_uint(pstT); }
    else if (yyjson_is_sint(pstT) && (yyjson_get_sint(pstT) > 0)) { u64WakeTickMs = (uint64)yyjson_get_sint(pstT); }
    if (NULL != pstD) { yyjson_doc_free(pstD); }
  }
  af_vw_plat_note_wake_tick(u64WakeTickMs);
  af_vw_plat_show_console();
  af__ipc_send(pstMsg, DM_SUCCESS, "{\"ok\":true}");
  return DM_SUCCESS;
}

static int af__on_ipc_quit(dm_io af_rt_msg_st *pstMsg) {
  af__ipc_send(pstMsg, DM_SUCCESS, "{\"ok\":true}");
  af_vw_plat_quit();
  af_rt_quit(0);
  return DM_SUCCESS;
}

static int af__on_ipc_status(dm_io af_rt_msg_st *pstMsg) {
  af_cli_diag_snap_st stS;
  yyjson_mut_doc *pstD = yyjson_mut_doc_new(af_json_alc());
  yyjson_mut_val *pstR = NULL;
  char *pcJ = NULL;
  memset(&stS, 0, sizeof(stS));
  af_client_get_diag(&stS);
  if (NULL == pstD) { af__ipc_send(pstMsg, DM_ALLOC, "{\"running\":true}"); return DM_SUCCESS; }
  pstR = yyjson_mut_obj(pstD);
  yyjson_mut_doc_set_root(pstD, pstR);
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "running", true);
  (void)yyjson_mut_obj_add_str(pstD, pstR, "version", AF_VERSION);
  (void)yyjson_mut_obj_add_str(pstD, pstR, "state", af__state_name(stS.eState));
  (void)yyjson_mut_obj_add_uint(pstD, pstR, "gen", stS.u64Gen);
  (void)yyjson_mut_obj_add_str(pstD, pstR, "target_name", stS.acTargetName);
  (void)yyjson_mut_obj_add_str(pstD, pstR, "hud_mode", ('\0' != stS.acHudMode[0]) ? stS.acHudMode : "hidden");
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "has_battery", stS.bHasBattery ? true : false);
  (void)yyjson_mut_obj_add_sint(pstD, pstR, "battery_pct", stS.i32BatteryPct);
  (void)yyjson_mut_obj_add_uint(pstD, pstR, "vid_rx_pkts", stS.u64VidRxPkts);
  (void)yyjson_mut_obj_add_uint(pstD, pstR, "vid_fec_rec", stS.u64VidFecRec);
  (void)yyjson_mut_obj_add_uint(pstD, pstR, "vid_dec_frames", stS.u64VidDecFrames);
  (void)yyjson_mut_obj_add_uint(pstD, pstR, "vid_drop_frames", stS.u64VidDropFrames);
  (void)yyjson_mut_obj_add_uint(pstD, pstR, "idr_req_cnt", stS.u64IdrReqCnt);
  (void)yyjson_mut_obj_add_uint(pstD, pstR, "in_tx_pkts", stS.u64InTxPkts);
  (void)yyjson_mut_obj_add_uint(pstD, pstR, "aud_rx_underrun", stS.u64AudRxUnderrun);
  (void)yyjson_mut_obj_add_uint(pstD, pstR, "aud_tx_pkts", stS.u64AudTxPkts);
  (void)yyjson_mut_obj_add_uint(pstD, pstR, "aead_err_cnt", stS.u64AeadErrCnt);
  (void)yyjson_mut_obj_add_uint(pstD, pstR, "rtt_ms", stS.u32RttMs);
  (void)yyjson_mut_obj_add_uint(pstD, pstR, "fps_avg", stS.u32FpsAvg);
  (void)yyjson_mut_obj_add_uint(pstD, pstR, "mem_leaked_bytes", (uint64)dm_mem_leaked_bytes());
  (void)yyjson_mut_obj_add_uint(pstD, pstR, "bad_frees", dm_mem_bad_free_count());
  pcJ = af_json_write_mut(pstD, NULL);
  yyjson_mut_doc_free(pstD);
  af__ipc_send(pstMsg, DM_SUCCESS, (NULL != pcJ) ? pcJ : "{\"running\":true}");
  if (NULL != pcJ) { af_json_free_str(pcJ); }
  return DM_SUCCESS;
}

static int af__on_ipc_diag_dump(dm_io af_rt_msg_st *pstMsg) {
  af_cli_diag_snap_st stS;
  af_vw_codec_probe_st stP;
  yyjson_mut_doc *pstD = yyjson_mut_doc_new(af_json_alc());
  yyjson_mut_val *pstR = NULL, *pstA = NULL;
  char *pcJ = NULL;
  uint32 i = 0u;
  memset(&stS, 0, sizeof(stS)); memset(&stP, 0, sizeof(stP));
  af_client_get_diag(&stS); af_vw_plat_probe_codec(&stP);
  if (NULL == pstD) { af__ipc_send(pstMsg, DM_ALLOC, "{}"); return DM_SUCCESS; }
  pstR = yyjson_mut_obj(pstD); pstA = yyjson_mut_arr(pstD);
  if ((NULL == pstR) || (NULL == pstA)) {
    yyjson_mut_doc_free(pstD); af__ipc_send(pstMsg, DM_ALLOC, "{}"); return DM_SUCCESS;
  }
  yyjson_mut_doc_set_root(pstD, pstR);
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "running", true);
  (void)yyjson_mut_obj_add_str(pstD, pstR, "version", AF_VERSION);
  (void)yyjson_mut_obj_add_str(pstD, pstR, "state", af__state_name(stS.eState));
  (void)yyjson_mut_obj_add_uint(pstD, pstR, "gen", stS.u64Gen);
  (void)yyjson_mut_obj_add_str(pstD, pstR, "target_name", stS.acTargetName);
  (void)yyjson_mut_obj_add_str(pstD, pstR, "hud_mode", ('\0' != stS.acHudMode[0]) ? stS.acHudMode : "hidden");
  for (i = 0u; (i < stS.u32TransCnt) && (i < AF_CLI_DIAG_RING_MAX); i++) {
    yyjson_mut_val *pstIt = yyjson_mut_obj(pstD);
    (void)yyjson_mut_obj_add_uint(pstD, pstIt, "ts_ms", stS.astTrans[i].u64TsMs);
    (void)yyjson_mut_obj_add_uint(pstD, pstIt, "gen", stS.astTrans[i].u64Gen);
    (void)yyjson_mut_obj_add_str(pstD, pstIt, "prev", af__state_name(stS.astTrans[i].ePrev));
    (void)yyjson_mut_obj_add_str(pstD, pstIt, "cur", af__state_name(stS.astTrans[i].eCur));
    (void)yyjson_mut_obj_add_str(pstD, pstIt, "reason", stS.astTrans[i].acReason);
    (void)yyjson_mut_arr_append(pstA, pstIt);
  }
  (void)yyjson_mut_obj_add_val(pstD, pstR, "transitions", pstA);
  (void)yyjson_mut_obj_add_val(pstD, pstR, "codec_probe", af__probe_obj(pstD, &stP));
  pcJ = af_json_write_mut(pstD, NULL);
  yyjson_mut_doc_free(pstD);
  af__ipc_send(pstMsg, DM_SUCCESS, (NULL != pcJ) ? pcJ : "{}");
  if (NULL != pcJ) { af_json_free_str(pcJ); }
  return DM_SUCCESS;
}

static int af__on_ipc_diag_trace(dm_io af_rt_msg_st *pstMsg) {
  yyjson_doc *pstD = ((NULL != pstMsg->pu8Data) && (pstMsg->u32Len > 0u))
                         ? af_json_read((const char *)pstMsg->pu8Data, pstMsg->u32Len, 4096u, NULL)
                         : NULL;
  yyjson_val *pstR = (NULL != pstD) ? yyjson_doc_get_root(pstD) : NULL;
  const char *pcM = yyjson_is_obj(pstR) ? yyjson_get_str(yyjson_obj_get(pstR, "mod")) : NULL;
  uint32 u32Sec = yyjson_is_obj(pstR) ? (uint32)yyjson_get_uint(yyjson_obj_get(pstR, "sec")) : 60u;
  af_cli_trace_mod_et eMod = AF_CLI_TRACE_OFF;
  char acResp[128];
  if (!af__parse_trace_mod(pcM, &eMod)) {
    if (NULL != pstD) { yyjson_doc_free(pstD); }
    af__ipc_send(pstMsg, DM_INVALID, "{\"ok\":false,\"code\":\"bad_request\"}");
    return DM_SUCCESS;
  }
  u32Sec = af__clamp_sec(eMod, u32Sec);
  (void)af_client_set_trace(eMod, u32Sec);
  (void)snprintf(acResp, sizeof(acResp), "{\"ok\":true,\"mod\":\"%s\",\"sec\":%u}", pcM, (unsigned)u32Sec);
  if (NULL != pstD) { yyjson_doc_free(pstD); }
  af__ipc_send(pstMsg, DM_SUCCESS, acResp);
  return DM_SUCCESS;
}

static int af__vw_mod_init(void) {
  static const af_rt_ipc_iface_st s_astIf[5] = {
      {AF_IPC_OP_VIEWER_WAKE, AF_LINK_VIEWER_WAKE, "viewer.window_wake", "wake viewer window"},
      {AF_IPC_OP_VIEWER_STATUS, AF_LINK_VIEWER_STATUS, "viewer.status", "viewer status"},
      {AF_IPC_OP_VIEWER_DIAG, AF_LINK_VIEWER_DIAG, "viewer.diag", "viewer diag dump"},
      {AF_IPC_OP_VIEWER_TRACE, AF_LINK_VIEWER_TRACE, "viewer.trace", "viewer diag trace"},
      {AF_IPC_OP_VIEWER_QUIT, AF_LINK_VIEWER_QUIT, "viewer.quit", "quit viewer process"},
  };
  size_t i = 0u;
  if ((DM_SUCCESS != af_rt_queue_reg(AF_LINK_VIEWER_WAKE, af__on_ipc_wake)) ||
      (DM_SUCCESS != af_rt_queue_reg(AF_LINK_VIEWER_STATUS, af__on_ipc_status)) ||
      (DM_SUCCESS != af_rt_queue_reg(AF_LINK_VIEWER_DIAG, af__on_ipc_diag_dump)) ||
      (DM_SUCCESS != af_rt_queue_reg(AF_LINK_VIEWER_TRACE, af__on_ipc_diag_trace)) ||
      (DM_SUCCESS != af_rt_queue_reg(AF_LINK_VIEWER_QUIT, af__on_ipc_quit))) {
    return DM_FAILD;
  }
  for (i = 0u; i < 5u; i++) {
    if (DM_SUCCESS != af_rt_ipc_register(&s_astIf[i])) { return DM_FAILD; }
  }
  return DM_SUCCESS;
}

static int af__vw_mod_start(void) {
  dm_mutex_lock(&g_stVwSyncMtx);
  g_bVwCoreReady = DM_TRUE;
  dm_cond_broadcast(&g_stVwSyncCv);
  dm_mutex_unlock(&g_stVwSyncMtx);
  af_vw_plat_show_console();
  return DM_SUCCESS;
}

static void af__vw_mod_fini(void) { af_vw_plat_request_quit(); }
static void af__on_all_windows_closed(void) { af_rt_quit(0); }

static void af__core_thread_entry(dm_io void *pvArg) {
  static const af_rt_module_st s_stVwMod = {
      AF_MOD_VIEWER, "viewer", af__vw_mod_init, af__vw_mod_start, NULL, NULL, af__vw_mod_fini};
  af_rt_module_st astMods[2];
  int iExit = 0;
  (void)pvArg;
  astMods[0] = *af_client_module();
  astMods[1] = s_stVwMod;
  iExit = af_rt_run(&g_stVwRtCfg, astMods, 2u);
  if ((0 != iExit) && (DM_BUSY == af_rt_last_err())) {
    af_rt_ipc_req_st stReq;
    char acResp[256];
    memset(&stReq, 0, sizeof(stReq));
    stReq.pcDataDir = g_acVwDataDir; stReq.pcIpcName = "viewer";
    stReq.pcIface = "viewer.window_wake"; stReq.u16OpID = AF_IPC_OP_VIEWER_WAKE;
    stReq.pcJsonBody = "{}"; stReq.u32TimeoutMs = 1500u;
    (void)af_rt_ipc_call(&stReq, acResp, sizeof(acResp));
    iExit = 0;
  }
  dm_mutex_lock(&g_stVwSyncMtx);
  g_iVwCoreExit = iExit; g_bVwCoreExited = DM_TRUE;
  dm_cond_broadcast(&g_stVwSyncCv);
  dm_mutex_unlock(&g_stVwSyncMtx);
  af_vw_plat_request_quit();
}

static int af__cli_ipc(dm_in const char *pcIf, dm_in uint16 u16Op, dm_in const char *pcBody,
                       dm_in bool_t bSilentOff) {
  af_rt_ipc_req_st stReq;
  char *pcResp = (char *)dm_calloc_tag(1u, AF_VW_IPC_RESP_MAX, AF_TAG_VIEWER_OS);
  int iRc = DM_FAILD;
  if (NULL == pcResp) { return 1; }
  memset(&stReq, 0, sizeof(stReq));
  stReq.pcDataDir = g_acVwDataDir; stReq.pcIpcName = "viewer"; stReq.pcIface = pcIf;
  stReq.u16OpID = u16Op; stReq.pcJsonBody = (NULL != pcBody) ? pcBody : "{}";
  stReq.u32TimeoutMs = AF_VW_IPC_WAIT_MS;
  iRc = af_rt_ipc_call(&stReq, pcResp, AF_VW_IPC_RESP_MAX);
  if (DM_SUCCESS == iRc) { (void)printf("%s\n", pcResp); dm_free_tag(pcResp); return 0; }
  dm_free_tag(pcResp);
  (void)printf("{\"running\":false}\n");
  return bSilentOff ? 0 : 1;
}

static void af__print_usage(void) {
  (void)fprintf(stderr, "usage: afar-viewer [--data-dir <dir>] <status | quit | diag dump | diag trace <mod> [sec]>\n");
}

static int af__cli_diag_dump(void) {
  af_rt_ipc_req_st stReq;
  char *pcResp = (char *)dm_calloc_tag(1u, AF_VW_IPC_RESP_MAX, AF_TAG_VIEWER_OS);
  af_vw_codec_probe_st stP;
  yyjson_mut_doc *pstD = NULL;
  yyjson_mut_val *pstR = NULL, *pstP = NULL;
  char *pcJ = NULL;
  int iRc = DM_FAILD;
  if (NULL == pcResp) { return 1; }
  memset(&stReq, 0, sizeof(stReq));
  stReq.pcDataDir = g_acVwDataDir; stReq.pcIpcName = "viewer"; stReq.pcIface = "viewer.diag";
  stReq.u16OpID = AF_IPC_OP_VIEWER_DIAG; stReq.pcJsonBody = "{}";
  stReq.u32TimeoutMs = AF_VW_IPC_WAIT_MS;
  iRc = af_rt_ipc_call(&stReq, pcResp, AF_VW_IPC_RESP_MAX);
  if (DM_SUCCESS == iRc) { (void)printf("%s\n", pcResp); dm_free_tag(pcResp); return 0; }
  dm_free_tag(pcResp);
  memset(&stP, 0, sizeof(stP)); af_vw_plat_probe_codec(&stP);
  pstD = yyjson_mut_doc_new(af_json_alc());
  if (NULL == pstD) { return 1; }
  pstR = yyjson_mut_obj(pstD); pstP = af__probe_obj(pstD, &stP);
  if ((NULL == pstR) || (NULL == pstP)) { yyjson_mut_doc_free(pstD); return 1; }
  yyjson_mut_doc_set_root(pstD, pstR);
  (void)yyjson_mut_obj_add_bool(pstD, pstR, "running", false);
  (void)yyjson_mut_obj_add_val(pstD, pstR, "codec_probe", pstP);
  pcJ = af_json_write_mut(pstD, NULL);
  yyjson_mut_doc_free(pstD);
  if (NULL != pcJ) { (void)printf("%s\n", pcJ); af_json_free_str(pcJ); return 0; }
  return 1;
}

static int af__cli_diag_trace(dm_in int iArgc, dm_in char **ppcArgv, dm_in int iPos) {
  af_cli_trace_mod_et eMod = AF_CLI_TRACE_OFF;
  uint32 u32Sec = 60u;
  char acBody[96];
  if (!af__parse_trace_mod(ppcArgv[iPos + 2], &eMod)) { af__print_usage(); return 2; }
  if (((iPos + 3) < iArgc) && (NULL != ppcArgv[iPos + 3])) {
    const char *pcRaw = ppcArgv[iPos + 3];
    char *pcEnd = NULL;
    ulong uRaw = 0u;
    if (!isdigit((unsigned char)pcRaw[0])) { af__print_usage(); return 2; }
    errno = 0;
    uRaw = strtoul(pcRaw, &pcEnd, 10);
    if ((0 != errno) || (NULL == pcEnd) || ('\0' != *pcEnd)) { af__print_usage(); return 2; }
    u32Sec = (uRaw > DM_DIAG_L3_MAX_SEC) ? DM_DIAG_L3_MAX_SEC : (uint32)uRaw;
  }
  u32Sec = af__clamp_sec(eMod, u32Sec);
  (void)snprintf(acBody, sizeof(acBody), "{\"mod\":\"%s\",\"sec\":%u}", ppcArgv[iPos + 2], (unsigned)u32Sec);
  return af__cli_ipc("viewer.trace", AF_IPC_OP_VIEWER_TRACE, acBody, DM_FALSE);
}

static int af__handle_cli(dm_in int iArgc, dm_in char **ppcArgv, dm_out bool_t *pbHandled) {
  int iPos = 1;
  *pbHandled = DM_FALSE;
  while ((iPos < iArgc) && (NULL != ppcArgv[iPos])) {
    if ((0 == strcmp(ppcArgv[iPos], "--data-dir")) && ((iPos + 1) < iArgc)) {
      (void)snprintf(g_acVwDataDir, sizeof(g_acVwDataDir), "%s", ppcArgv[iPos + 1]);
      iPos += 2; continue;
    }
    if (0 == strncmp(ppcArgv[iPos], "--data-dir=", 11u)) {
      (void)snprintf(g_acVwDataDir, sizeof(g_acVwDataDir), "%s", ppcArgv[iPos] + 11u);
      iPos++; continue;
    }
    break;
  }
  if ((iPos >= iArgc) || (NULL == ppcArgv[iPos])) { return 0; }
  *pbHandled = DM_TRUE;
  if (0 == strcmp(ppcArgv[iPos], "status")) { return af__cli_ipc("viewer.status", AF_IPC_OP_VIEWER_STATUS, "{}", DM_TRUE); }
  if (0 == strcmp(ppcArgv[iPos], "quit")) { return af__cli_ipc("viewer.quit", AF_IPC_OP_VIEWER_QUIT, "{}", DM_TRUE); }
  if ((0 == strcmp(ppcArgv[iPos], "diag")) && ((iPos + 1) < iArgc)) {
    if (0 == strcmp(ppcArgv[iPos + 1], "dump")) { return af__cli_diag_dump(); }
    if ((0 == strcmp(ppcArgv[iPos + 1], "trace")) && ((iPos + 2) < iArgc)) {
      return af__cli_diag_trace(iArgc, ppcArgv, iPos);
    }
  }
  af__print_usage();
  return 2;
}

static int af__run_gui(void) {
  af_rt_lane_cfg_st stDb = {1u, 1u, 30000u, 0u}, stDef = {1u, 4u, 30000u, 0u}, stHvy = {1u, 2u, 30000u, 0u};
  dm_thread_t stCoreThr;
  (void)af_rt_pool_set_lane(AF_LANE_DB, &stDb);
  (void)af_rt_pool_set_lane(AF_LANE_DEFAULT, &stDef);
  (void)af_rt_pool_set_lane(AF_LANE_HEAVY, &stHvy);
  memset(&g_stVwRtCfg, 0, sizeof(g_stVwRtCfg));
  g_stVwRtCfg.pcDataDir = g_acVwDataDir; g_stVwRtCfg.pcLockName = "viewer.lock";
  g_stVwRtCfg.pcIpcName = "viewer"; g_stVwRtCfg.pcLogDir = g_acVwDataDir;
  g_stVwRtCfg.pcLogName = "viewer"; g_stVwRtCfg.u16LogMaxMb = 10u; g_stVwRtCfg.u32DrainMs = 5000u;
  if (0 != dm_mutex_init(&g_stVwSyncMtx)) { return 1; }
  if (0 != dm_cond_init(&g_stVwSyncCv)) { dm_mutex_destroy(&g_stVwSyncMtx); return 1; }
  g_bVwSyncInit = DM_TRUE; g_bVwCoreReady = DM_FALSE; g_bVwCoreExited = DM_FALSE; g_iVwCoreExit = 0;
  if (0 == dm_thread_create(&stCoreThr, af__core_thread_entry, NULL)) {
    bool_t bRunUi = DM_FALSE;
    dm_mutex_lock(&g_stVwSyncMtx);
    while ((!g_bVwCoreReady) && (!g_bVwCoreExited)) { dm_cond_wait(&g_stVwSyncCv, &g_stVwSyncMtx); }
    bRunUi = g_bVwCoreReady && (!g_bVwCoreExited);
    dm_mutex_unlock(&g_stVwSyncMtx);
    if (bRunUi) { (void)af_vw_plat_run_loop(); af_rt_quit(0); }
    (void)dm_thread_join(&stCoreThr);
  } else {
    g_iVwCoreExit = 1;
  }
  dm_cond_destroy(&g_stVwSyncCv);
  dm_mutex_destroy(&g_stVwSyncMtx);
  g_bVwSyncInit = DM_FALSE;
  return g_iVwCoreExit;
}

int main(int argc, char **argv) {
  bool_t bHandled = DM_FALSE;
  int iRc = 0;
  af_vw_app_cfg_st stAppCfg;
  af_cli_cfg_st stCliCfg;

  (void)af_vw_plat_default_paths(g_acVwDataDir, sizeof(g_acVwDataDir), g_acVwUiDir, sizeof(g_acVwUiDir));
  (void)af_vw_plat_hostname(g_acVwHostName, sizeof(g_acVwHostName));
  iRc = af__handle_cli(argc, argv, &bHandled);
  if (bHandled) { return iRc; }
  memset(&stAppCfg, 0, sizeof(stAppCfg)); memset(&stCliCfg, 0, sizeof(stCliCfg));
  stAppCfg.pcUiDir = g_acVwUiDir; stAppCfg.pcDataDir = g_acVwDataDir;
  stAppCfg.pcDeviceName = g_acVwHostName; stAppCfg.pfOnAllWindowsClosed = af__on_all_windows_closed;
  if (DM_SUCCESS != af_vw_plat_init(&stAppCfg, &stCliCfg.stOps)) { return 1; }
  stCliCfg.pcDataDir = g_acVwDataDir; stCliCfg.pcDeviceName = g_acVwHostName;
  stCliCfg.stOps.pfSetHudHitRects = af_vw_plat_set_hud_hit_rects;
  stCliCfg.stOps.pfSetHotkeyInhibit = af_vw_plat_set_hotkey_inhibit;
  if (DM_SUCCESS != af_client_init(&stCliCfg)) { af_vw_plat_fini(); return 1; }
  iRc = af__run_gui();
  af_client_fini();
  af_vw_plat_fini();
  return iRc;
}
