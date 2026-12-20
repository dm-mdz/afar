/**
 * @file    af_rt_ipc.c
 * @brief   af_rt 本机 CLI IPC 服务端（DM_LINK_PROTO_IPC）与同步客户端（dm_plug_full）。
 */
#include "base/af_rt_int.h"

#include <dm/frame.h>
#include <dm/link.h>
#include <dm/link_ipc.h>
#include <dm/mem.h>
#include <dm/sha256.h>
#include <dm/tlv.h>
#include <plug_client.h>

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define AF_RT_IPC_IFACE_MAX 32u
#define AF_RT_IPC_DIAG_BUF 1024u
#define AF_RT_IPC_NAME_MAX 16u

typedef struct af__rt_ipc_name_map {
  const char *pcName;
  uint16 u16OpID;
} af__rt_ipc_name_map_st;

typedef struct af__rt_ipc_state {
  af_rt_ipc_iface_st astIfaces[AF_RT_IPC_IFACE_MAX];
  uint uiIfaceCount;
  bool_t bLinkInited;
  bool_t bListening;
} af__rt_ipc_state_st;

static const af__rt_ipc_name_map_st g_astStdIfaces[] = {
  { "dm.diag.snapshot",   AF_IPC_OP_DIAG_SNAP  },
  { "dm.iface.list",      AF_IPC_OP_IFACE_LIST },
  { "auth.pair_code",     AF_IPC_OP_PAIR_CODE  },
  { "setup.window_open",  AF_IPC_OP_SETUP_OPEN },
  { "session.disconnect", AF_IPC_OP_SES_DISC   },
  { "session.diag",       AF_IPC_OP_SES_DIAG      },
  { "session.trace",      AF_IPC_OP_SES_TRACE     },
  { "viewer.window_wake", AF_IPC_OP_VIEWER_WAKE   },
  { "viewer.status",      AF_IPC_OP_VIEWER_STATUS },
  { "viewer.diag",        AF_IPC_OP_VIEWER_DIAG   },
  { "viewer.trace",       AF_IPC_OP_VIEWER_TRACE  },
  { "viewer.quit",        AF_IPC_OP_VIEWER_QUIT   }
};

static af__rt_ipc_state_st g_stIpc;

static uint16 af__ipc_lookup_op(const char *pcName) {
  size_t uIdx = 0u;

  if (NULL == pcName) { return 0u; }
  for (uIdx = 0u; uIdx < ARRAY_SIZE(g_astStdIfaces); uIdx++) {
    if (0 == strcmp(g_astStdIfaces[uIdx].pcName, pcName)) {
      return g_astStdIfaces[uIdx].u16OpID;
    }
  }
  return 0u;
}

static int af__ipc_send_tlv(dm_conn_id_t u64ConnID, uint32 u32ReqID, int iStatus,
                            const void *pvBody, uint32 u32Len) {
  uint8 *pu8Buf = NULL;
  dm_tlv_wr_st stWr;
  size_t uCap = DM_TLV_HEAD + (size_t)u32Len;
  int iRc = DM_SUCCESS;

  if ((u32Len > 0u) && (NULL == pvBody)) { return DM_INVALID; }
  pu8Buf = (uint8 *)dm_malloc_tag(uCap, AF_TAG_RT);
  if (NULL == pu8Buf) { return DM_ALLOC; }
  dm_tlv_wr_init(&stWr, pu8Buf, uCap);
  (void)dm_tlv_put_bytes(&stWr, AF_RT_TLV_TAG_JSON, pvBody, u32Len);
  if (!dm_tlv_wr_ok(&stWr)) { dm_free_tag(pu8Buf); return DM_OVERFLOW; }
  iRc = dm_link_response(u64ConnID, u32ReqID, iStatus, pu8Buf, (uint32)dm_tlv_wr_len(&stWr));
  dm_mem_zeroize(pu8Buf, uCap);
  dm_free_tag(pu8Buf);
  return (DM_LINK_ERR_STATE == iRc) ? AF_ERR_CONN_GONE : iRc;
}

static int af__ipc_extract_json(const uint8 *pu8Tlv, size_t uTlvLen,
                                const uint8 **ppu8Json, uint32 *pu32JsonLen) {
  dm_tlv_rd_st stRd;
  dm_tlv_item_st stItem;
  int iStep = 0;

  *ppu8Json = NULL;
  *pu32JsonLen = 0u;
  if ((NULL == pu8Tlv) || (0u == uTlvLen)) { return DM_SUCCESS; }
  dm_tlv_rd_init(&stRd, pu8Tlv, uTlvLen);
  while ((iStep = dm_tlv_next(&stRd, &stItem)) > 0) {
    if (AF_RT_TLV_TAG_JSON == stItem.u16Tag) {
      *ppu8Json = stItem.pu8Val;
      *pu32JsonLen = stItem.u32Len;
      return DM_SUCCESS;
    }
  }
  return (iStep < 0) ? DM_LINK_ERR_WIRE : DM_SUCCESS;
}

static int af__ipc_handle_diag(const dm_link_msg_st *pstLink) {
  af_rt_lane_stat_st stDef, stDb, stHeavy;
  dm_link_stats_st stLink;
  char acJson[AF_RT_IPC_DIAG_BUF];
  int iLen = 0;

  (void)af_rt_pool_stat(AF_LANE_DEFAULT, &stDef);
  (void)af_rt_pool_stat(AF_LANE_DB, &stDb);
  (void)af_rt_pool_stat(AF_LANE_HEAVY, &stHeavy);
  memset(&stLink, 0, sizeof(stLink));
  dm_link_stats_get(&stLink);
  iLen = snprintf(
      acJson, sizeof(acJson),
      "{\"lanes\":{"
      "\"default\":{\"live\":%u,\"busy\":%u,\"queued\":%u,\"done\":%" PRIu64 "},"
      "\"db\":{\"live\":%u,\"busy\":%u,\"queued\":%u,\"done\":%" PRIu64 "},"
      "\"heavy\":{\"live\":%u,\"busy\":%u,\"queued\":%u,\"done\":%" PRIu64 "}"
      "},\"conns\":%" PRIu64 ",\"mem_leaked_bytes\":%zu,\"bad_frees\":%" PRIu64 "}",
      (uint)stDef.u16LiveThreads, (uint)stDef.u16BusyThreads, stDef.u32Queued, stDef.u64DoneCount,
      (uint)stDb.u16LiveThreads, (uint)stDb.u16BusyThreads, stDb.u32Queued, stDb.u64DoneCount,
      (uint)stHeavy.u16LiveThreads, (uint)stHeavy.u16BusyThreads, stHeavy.u32Queued,
      stHeavy.u64DoneCount, stLink.u64ConnsCur, dm_mem_leaked_bytes(), dm_mem_bad_free_count());
  if ((iLen < 0) || ((size_t)iLen >= sizeof(acJson))) {
    return af__ipc_send_tlv(pstLink->u64ConnID, pstLink->u32Seq, DM_OVERFLOW, "{}", 2u);
  }
  return af__ipc_send_tlv(pstLink->u64ConnID, pstLink->u32Seq, DM_SUCCESS, acJson, (uint32)iLen);
}

static int af__ipc_handle_iface_list(const dm_link_msg_st *pstLink) {
  char acJson[AF_RT_IPC_DIAG_BUF];
  size_t uOff = 0u;
  uint uiIdx = 0u;
  int iW = snprintf(acJson, sizeof(acJson), "[\"dm.diag.snapshot\",\"dm.iface.list\"");

  if ((iW <= 0) || ((size_t)iW >= sizeof(acJson))) {
    return af__ipc_send_tlv(pstLink->u64ConnID, pstLink->u32Seq, DM_OVERFLOW, "[]", 2u);
  }
  uOff = (size_t)iW;
  for (uiIdx = 0u; uiIdx < g_stIpc.uiIfaceCount; uiIdx++) {
    const char *pcName = g_stIpc.astIfaces[uiIdx].pcName;
    if (NULL == pcName) { continue; }
    iW = snprintf(acJson + uOff, sizeof(acJson) - uOff, ",\"%s\"", pcName);
    if ((iW <= 0) || ((size_t)iW >= (sizeof(acJson) - uOff))) {
      return af__ipc_send_tlv(pstLink->u64ConnID, pstLink->u32Seq, DM_OVERFLOW, "[]", 2u);
    }
    uOff += (size_t)iW;
  }
  if ((uOff + 2u) > sizeof(acJson)) {
    return af__ipc_send_tlv(pstLink->u64ConnID, pstLink->u32Seq, DM_OVERFLOW, "[]", 2u);
  }
  acJson[uOff++] = ']';
  acJson[uOff] = '\0';
  return af__ipc_send_tlv(pstLink->u64ConnID, pstLink->u32Seq, DM_SUCCESS, acJson, (uint32)uOff);
}

static int af__ipc_on_req(void *pvArg) {
  dm_link_msg_st *pstLink = (dm_link_msg_st *)pvArg;
  const uint8 *pu8Json = NULL;
  uint8 *pu8Copy = NULL;
  uint32 u32JsonLen = 0u;
  uint uiIdx = 0u;
  uint uiLinkID = 0u;
  bool_t bFound = DM_FALSE;
  af_rt_msg_st stMsg;
  int iRc = DM_SUCCESS;

  if (NULL == pstLink) { return DM_INVALID; }
  if (AF_IPC_OP_DIAG_SNAP == pstLink->u16ID) { return af__ipc_handle_diag(pstLink); }
  if (AF_IPC_OP_IFACE_LIST == pstLink->u16ID) { return af__ipc_handle_iface_list(pstLink); }
  for (uiIdx = 0u; uiIdx < g_stIpc.uiIfaceCount; uiIdx++) {
    if (g_stIpc.astIfaces[uiIdx].u16OpID == pstLink->u16ID) {
      uiLinkID = g_stIpc.astIfaces[uiIdx].uiLinkID;
      bFound = DM_TRUE;
      break;
    }
  }
  if (!bFound) { return af__ipc_send_tlv(pstLink->u64ConnID, pstLink->u32Seq, DM_NOT_FOUND, "{}", 2u); }
  iRc = af__ipc_extract_json(pstLink->pu8Data, pstLink->u32Len, &pu8Json, &u32JsonLen);
  if (DM_SUCCESS != iRc) { return af__ipc_send_tlv(pstLink->u64ConnID, pstLink->u32Seq, iRc, "{}", 2u); }
  pu8Copy = (uint8 *)dm_malloc_tag((size_t)u32JsonLen + 1u, AF_TAG_RT);
  if (NULL == pu8Copy) { return af__ipc_send_tlv(pstLink->u64ConnID, pstLink->u32Seq, DM_ALLOC, "{}", 2u); }
  if (u32JsonLen > 0u) { memcpy(pu8Copy, pu8Json, (size_t)u32JsonLen); }
  pu8Copy[u32JsonLen] = 0u;

  memset(&stMsg, 0, sizeof(stMsg));
  stMsg.uiLinkID = uiLinkID;
  stMsg.pu8Data = pu8Copy;
  stMsg.u32Len = u32JsonLen;
  stMsg.u8Src = (uint8)AF_RT_SRC_IPC;
  stMsg.u64ConnID = pstLink->u64ConnID;
  stMsg.u32ReqID = pstLink->u32Seq;
  iRc = af_rt__queue_dispatch(&stMsg);
  dm_mem_zeroize(pu8Copy, (size_t)u32JsonLen + 1u);
  dm_free_tag(pu8Copy);
  if (DM_NOT_FOUND == iRc) { return af__ipc_send_tlv(pstLink->u64ConnID, pstLink->u32Seq, DM_NOT_FOUND, "{}", 2u); }
  return DM_SUCCESS;
}

int af_rt__ipc_start(dm_in const af_rt_cfg_st *pstCfg) {
  dm_link_ipc_opts_st stOpts;
  char acPath[AF_RT_IPC_PATH_MAX];
  int iRc = DM_SUCCESS;

  memset(&g_stIpc, 0, sizeof(g_stIpc));
  if ((NULL == pstCfg) || pstCfg->bDisableIpc || (NULL == pstCfg->pcDataDir) ||
      ('\0' == pstCfg->pcDataDir[0])) {
    return DM_SUCCESS;
  }
  iRc = dm_link_init();
  if (DM_SUCCESS != iRc) { return iRc; }
  g_stIpc.bLinkInited = DM_TRUE;

  memset(&stOpts, 0, sizeof(stOpts));
  stOpts.eAcl = DM_IPC_ACL_OWNER_ONLY;
  stOpts.u32UnixMode = 0600u;
  stOpts.bRejectRemote = 1u;
  iRc = dm_link_ipc_config_set(&stOpts);
  if (DM_SUCCESS == iRc) {
    iRc = dm_link_request_register(AF_IPC_OP_DIAG_SNAP, af__ipc_on_req, NULL, NULL);
  }
  if (DM_SUCCESS == iRc) {
    iRc = dm_link_request_register(AF_IPC_OP_IFACE_LIST, af__ipc_on_req, NULL, NULL);
  }
  if (DM_SUCCESS == iRc) {
    iRc = af_rt_ipc_path_named(pstCfg->pcDataDir, pstCfg->pcIpcName, acPath, sizeof(acPath));
  }
  if (DM_SUCCESS == iRc) { iRc = dm_link_listen(DM_LINK_PROTO_IPC, acPath, 0u); }
  if (DM_SUCCESS == iRc) { g_stIpc.bListening = DM_TRUE; }
  return iRc;
}

void af_rt__ipc_stop(void) {
  if (g_stIpc.bLinkInited) {
    dm_link_fini();
    g_stIpc.bLinkInited = DM_FALSE;
    g_stIpc.bListening = DM_FALSE;
  }
}

void af_rt__ipc_fini(void) { memset(&g_stIpc, 0, sizeof(g_stIpc)); }

static bool_t af__ipc_name_valid(const char *pcName) {
  size_t uLen = 0u;

  if ((NULL == pcName) || ('\0' == pcName[0])) { return DM_FALSE; }
  while ('\0' != pcName[uLen]) {
    char c = pcName[uLen];
    bool_t bOk = ((c >= 'a') && (c <= 'z')) || ((c >= '0') && (c <= '9')) ||
                 ('_' == c) || ('-' == c);
    if (!bOk) { return DM_FALSE; }
    uLen++;
    if (uLen > AF_RT_IPC_NAME_MAX) { return DM_FALSE; }
  }
  return DM_TRUE;
}

int af_rt_ipc_path_named(dm_in const char *pcDataDir, dm_in const char *pcIpcName,
                         dm_out char *pcOut, dm_in size_t uCap) {
  uint8 auDigest[DM_SHA256_DIGEST_SIZE];
  char acHex[DM_SHA256_HEX_SIZE];
  const char *pcName = NULL;
  size_t uDirLen = 0u;
  int iW = 0;

  if ((NULL == pcDataDir) || ('\0' == pcDataDir[0]) || (NULL == pcOut) || (0u == uCap)) {
    return DM_INVALID;
  }
  pcName = ((NULL != pcIpcName) && ('\0' != pcIpcName[0])) ? pcIpcName : "agent";
  if (!af__ipc_name_valid(pcName)) { return DM_INVALID; }
  uDirLen = strlen(pcDataDir);
#ifdef _WIN32
  (void)dm_sha256_buf(pcDataDir, uDirLen, auDigest);
  (void)dm_sha256_to_hex(auDigest, acHex, sizeof(acHex));
  iW = snprintf(pcOut, uCap, "\\\\.\\pipe\\afar-%s-%.16s", pcName, acHex);
#else
  while ((uDirLen > 1u) && ('/' == pcDataDir[uDirLen - 1u])) { uDirLen--; }
  if ((uDirLen + strlen(pcName) + 7u) < 100u) {
    iW = snprintf(pcOut, uCap, "%.*s/%s.sock", (int)uDirLen, pcDataDir, pcName);
  } else {
    (void)dm_sha256_buf(pcDataDir, strlen(pcDataDir), auDigest);
    (void)dm_sha256_to_hex(auDigest, acHex, sizeof(acHex));
    iW = snprintf(pcOut, uCap, "/tmp/afar-%s-%.16s.sock", pcName, acHex);
  }
#endif
  if ((iW <= 0) || ((size_t)iW >= uCap)) { return DM_OVERFLOW; }
  return DM_SUCCESS;
}

int af_rt_ipc_path(dm_in const char *pcDataDir, dm_out char *pcOut, dm_in size_t uCap) {
  return af_rt_ipc_path_named(pcDataDir, NULL, pcOut, uCap);
}

int af_rt_ipc_register(dm_in const af_rt_ipc_iface_st *pstIface) {
  uint uiIdx = 0u;

  if ((NULL == pstIface) || (0u == pstIface->u16OpID) || (NULL == pstIface->pcName)) {
    return DM_INVALID;
  }
  if (g_stIpc.uiIfaceCount >= AF_RT_IPC_IFACE_MAX) { return DM_RANGE; }
  for (uiIdx = 0u; uiIdx < g_stIpc.uiIfaceCount; uiIdx++) {
    if (g_stIpc.astIfaces[uiIdx].u16OpID == pstIface->u16OpID) { return DM_EXISTS; }
  }
  if (g_stIpc.bLinkInited) {
    int iRc = dm_link_request_register(pstIface->u16OpID, af__ipc_on_req, NULL, NULL);
    if (DM_SUCCESS != iRc) { return iRc; }
  }
  g_stIpc.astIfaces[g_stIpc.uiIfaceCount++] = *pstIface;
  return DM_SUCCESS;
}

int af_rt_ipc_reply_take(dm_in const af_rt_msg_st *pstMsg, dm_out af_rt_ipc_reply_st *pstReply) {
  if ((NULL == pstMsg) || (NULL == pstReply)) { return DM_INVALID; }
  memset(pstReply, 0, sizeof(*pstReply));
  if (((uint8)AF_RT_SRC_IPC != pstMsg->u8Src) || (DM_CONN_ID_INVALID == pstMsg->u64ConnID)) {
    return DM_INVALID;
  }
  pstReply->u64ConnID = pstMsg->u64ConnID;
  pstReply->u32ReqID = pstMsg->u32ReqID;
  pstReply->bValid = DM_TRUE;
  return DM_SUCCESS;
}

int af_rt_ipc_reply_send(dm_in const af_rt_ipc_reply_st *pstReply, dm_in int iStatus,
                         dm_in const void *pvBody, dm_in uint32 u32Len) {
  if ((NULL == pstReply) || !pstReply->bValid || (DM_CONN_ID_INVALID == pstReply->u64ConnID)) {
    return DM_INVALID;
  }
  return af__ipc_send_tlv(pstReply->u64ConnID, pstReply->u32ReqID, iStatus, pvBody, u32Len);
}

static int af__ipc_copy_resp(const dm_plug_resp_st *pstResp, char *pcOut, size_t uOutCap) {
  const uint8 *pu8Json = NULL;
  uint32 u32JsonLen = 0u;
  int iRc = af__ipc_extract_json(pstResp->pu8Body, pstResp->uLen, &pu8Json, &u32JsonLen);

  if (DM_SUCCESS != iRc) { return iRc; }
  if ((size_t)u32JsonLen >= uOutCap) { return DM_OVERFLOW; }
  if (u32JsonLen > 0u) { memcpy(pcOut, pu8Json, (size_t)u32JsonLen); }
  pcOut[u32JsonLen] = '\0';
  return DM_SUCCESS;
}

int af_rt_ipc_call(dm_in const af_rt_ipc_req_st *pstReq, dm_out char *pcOut, dm_in size_t uOutCap) {
  char acPath[AF_RT_IPC_PATH_MAX];
  dm_plug_client_opt_st stOpt;
  dm_plug_req_st stPlugReq;
  dm_plug_resp_st stResp;
  dm_plug_client_t *pstCli = NULL;
  dm_tlv_wr_st stWr;
  const char *pcJson = NULL;
  uint8 *pu8Tlv = NULL;
  size_t uJsonLen = 0u;
  uint16 u16OpID = 0u;
  int iOpenErr = DM_SUCCESS;
  int iRc = DM_SUCCESS;

  if ((NULL == pstReq) || (NULL == pstReq->pcDataDir) || (NULL == pcOut) || (0u == uOutCap)) {
    return DM_INVALID;
  }
  pcOut[0] = '\0';
  u16OpID = (0u != pstReq->u16OpID) ? pstReq->u16OpID : af__ipc_lookup_op(pstReq->pcIface);
  if (0u == u16OpID) { return DM_NOT_FOUND; }
  iRc = af_rt_ipc_path_named(pstReq->pcDataDir, pstReq->pcIpcName, acPath, sizeof(acPath));
  if (DM_SUCCESS != iRc) { return iRc; }
  pcJson = (NULL != pstReq->pcJsonBody) ? pstReq->pcJsonBody : "{}";
  uJsonLen = strlen(pcJson);
  pu8Tlv = (uint8 *)dm_malloc_tag(DM_TLV_HEAD + uJsonLen, AF_TAG_RT);
  if (NULL == pu8Tlv) { return DM_ALLOC; }
  dm_tlv_wr_init(&stWr, pu8Tlv, DM_TLV_HEAD + uJsonLen);
  (void)dm_tlv_put_bytes(&stWr, AF_RT_TLV_TAG_JSON, pcJson, (uint32)uJsonLen);

  memset(&stOpt, 0, sizeof(stOpt));
  stOpt.u16Proto = DM_PLUG_PROTO_IPC;
  stOpt.pcHost = acPath;
  stOpt.u32ConnectMs = 3000u;
  pstCli = dm_plug_client_open(&stOpt, &iOpenErr);
  if (NULL == pstCli) {
    dm_free_tag(pu8Tlv);
    return (DM_SUCCESS != iOpenErr) ? iOpenErr : DM_IO;
  }
  memset(&stPlugReq, 0, sizeof(stPlugReq));
  stPlugReq.u16OpID = u16OpID;
  stPlugReq.pvReq = pu8Tlv;
  stPlugReq.uReqLen = dm_tlv_wr_len(&stWr);
  stPlugReq.u32TimeoutMs = (pstReq->u32TimeoutMs > 0u) ? pstReq->u32TimeoutMs : 5000u;
  if (AF_IPC_OP_PAIR_CODE == u16OpID) { stPlugReq.u8Flag = DM_FRAME_F_SENSITIVE; }
  memset(&stResp, 0, sizeof(stResp));
  iRc = dm_plug_client_request(pstCli, &stPlugReq, &stResp);
  dm_free_tag(pu8Tlv);
  if (DM_SUCCESS == iRc) {
    iRc = af__ipc_copy_resp(&stResp, pcOut, uOutCap);
    if (DM_SUCCESS == iRc) { iRc = stResp.iStatus; }
  }
  if ((AF_IPC_OP_PAIR_CODE == u16OpID) && (NULL != stResp.pu8Body)) {
    dm_mem_zeroize(stResp.pu8Body, stResp.uLen);
  }
  dm_plug_resp_free(&stResp);
  dm_plug_client_close(pstCli);
  return iRc;
}
