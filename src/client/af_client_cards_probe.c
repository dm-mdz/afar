/**
 * @file    af_client_cards_probe.c
 * @brief   设备卡片有界并行 /status 探活（<=8 路）与线程安全私有 /status JSON 缓存表。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "cli_probe"

#include "af_client_internal.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

typedef struct af__cards_cache_ent {
  bool_t bUsed;
  char acId[AF_CLI_ID_MAX];
  char acCardState[16];
  char *pcStatusJson;
  uint64 u64ProbeMs;
} af__cards_cache_ent_st;

typedef struct af__probe_job {
  af_cli_dev_st *pastDevs;
  af_cli_cards_probe_res_st *pastRes;
  uint32 u32N;
  _Atomic uint32 a32NextIdx;
} af__probe_job_st;

static dm_once_t g_stCacheOnce = DM_ONCE_INIT;
static dm_mutex_t g_stCacheMtx;
static bool_t g_bCacheMtxInit;
static af__cards_cache_ent_st g_astCache[AF_CLI_MAX_DEVS];

static void af__cp(dm_out char *pcD, dm_in size_t uC, dm_in const char *pcS) {
  if ((NULL != pcD) && (uC > 0u)) {
    (void)snprintf(pcD, uC, "%s", (NULL != pcS) ? pcS : "");
  }
}

static bool_t af__ieq(dm_in const char *pcA, dm_in const char *pcB) {
  size_t i = 0u;
  if ((NULL == pcA) || (NULL == pcB)) {
    return DM_FALSE;
  }
  for (i = 0u; ('\0' != pcA[i]) && ('\0' != pcB[i]); i++) {
    if (tolower((unsigned char)pcA[i]) != tolower((unsigned char)pcB[i])) {
      return DM_FALSE;
    }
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

static void af__cache_init_once(void) {
  if (0 == dm_mutex_init(&g_stCacheMtx)) {
    g_bCacheMtxInit = DM_TRUE;
  }
}

static void af__cache_lock(void) {
  dm_once(&g_stCacheOnce, af__cache_init_once);
  if (g_bCacheMtxInit) {
    dm_mutex_lock(&g_stCacheMtx);
  }
}

static void af__cache_unlock(void) {
  if (g_bCacheMtxInit) {
    dm_mutex_unlock(&g_stCacheMtx);
  }
}

static void af__cache_ent_reset(dm_io af__cards_cache_ent_st *pstEnt) {
  if (NULL == pstEnt) {
    return;
  }
  if (NULL != pstEnt->pcStatusJson) {
    dm_free_tag(pstEnt->pcStatusJson);
    pstEnt->pcStatusJson = NULL;
  }
  memset(pstEnt, 0, sizeof(*pstEnt));
}

static uint32 af__cache_pick_slot_locked(dm_in const char *pcId) {
  uint32 i = 0u;
  uint32 u32Free = AF_CLI_MAX_DEVS;
  uint32 u32Oldest = 0u;
  for (i = 0u; i < AF_CLI_MAX_DEVS; i++) {
    if (g_astCache[i].bUsed && (0 == strcmp(g_astCache[i].acId, pcId))) {
      return i;
    }
    if ((!g_astCache[i].bUsed) && (AF_CLI_MAX_DEVS == u32Free)) {
      u32Free = i;
    }
    if (g_astCache[i].bUsed && (g_astCache[i].u64ProbeMs < g_astCache[u32Oldest].u64ProbeMs)) {
      u32Oldest = i;
    }
  }
  return (AF_CLI_MAX_DEVS != u32Free) ? u32Free : u32Oldest;
}

void af_cli_cards_cache_put(dm_in const char *pcId, dm_in const char *pcState,
                            dm_in const char *pcStatusJson, dm_in uint64 u64ProbeMs) {
  char *pcCopy = NULL;
  uint32 u32Slot = 0u;
  if ((NULL == pcId) || ('\0' == pcId[0])) {
    return;
  }
  if ((NULL != pcStatusJson) && ('\0' != pcStatusJson[0])) {
    size_t uLen = strlen(pcStatusJson);
    pcCopy = (char *)dm_malloc_tag(uLen + 1u, AF_TAG_CLIENT_CORE);
    if (NULL != pcCopy) {
      memcpy(pcCopy, pcStatusJson, uLen + 1u);
    }
  }
  af__cache_lock();
  u32Slot = af__cache_pick_slot_locked(pcId);
  af__cache_ent_reset(&g_astCache[u32Slot]);
  g_astCache[u32Slot].bUsed = DM_TRUE;
  af__cp(g_astCache[u32Slot].acId, sizeof(g_astCache[u32Slot].acId), pcId);
  af__cp(g_astCache[u32Slot].acCardState, sizeof(g_astCache[u32Slot].acCardState), pcState);
  g_astCache[u32Slot].pcStatusJson = pcCopy;
  g_astCache[u32Slot].u64ProbeMs = u64ProbeMs;
  af__cache_unlock();
}

bool_t af_cli_cards_cache_get(dm_in const char *pcId, dm_out char *pcStateOut,
                              dm_in size_t uStateCap, dm_out char **ppcJsonCopyOut) {
  uint32 i = 0u;
  bool_t bHit = DM_FALSE;
  if ((NULL != pcStateOut) && (uStateCap > 0u)) {
    pcStateOut[0] = '\0';
  }
  if (NULL != ppcJsonCopyOut) {
    *ppcJsonCopyOut = NULL;
  }
  if ((NULL == pcId) || ('\0' == pcId[0])) {
    return DM_FALSE;
  }
  af__cache_lock();
  for (i = 0u; i < AF_CLI_MAX_DEVS; i++) {
    if (g_astCache[i].bUsed && (0 == strcmp(g_astCache[i].acId, pcId))) {
      af__cp(pcStateOut, uStateCap, g_astCache[i].acCardState);
      if ((NULL != ppcJsonCopyOut) && (NULL != g_astCache[i].pcStatusJson)) {
        size_t uLen = strlen(g_astCache[i].pcStatusJson);
        char *pcDup = (char *)dm_malloc_tag(uLen + 1u, AF_TAG_CLIENT_CORE);
        if (NULL != pcDup) {
          memcpy(pcDup, g_astCache[i].pcStatusJson, uLen + 1u);
          *ppcJsonCopyOut = pcDup;
        }
      }
      bHit = DM_TRUE;
      break;
    }
  }
  af__cache_unlock();
  return bHit;
}

void af_cli_cards_cache_evict(dm_in const char *pcId) {
  uint32 i = 0u;
  if ((NULL == pcId) || ('\0' == pcId[0])) {
    return;
  }
  af__cache_lock();
  for (i = 0u; i < AF_CLI_MAX_DEVS; i++) {
    if (g_astCache[i].bUsed && (0 == strcmp(g_astCache[i].acId, pcId))) {
      af__cache_ent_reset(&g_astCache[i]);
      break;
    }
  }
  af__cache_unlock();
}

void af_cli_cards_cache_clear(void) {
  uint32 i = 0u;
  af__cache_lock();
  for (i = 0u; i < AF_CLI_MAX_DEVS; i++) {
    af__cache_ent_reset(&g_astCache[i]);
  }
  af__cache_unlock();
}

static uint32 af__collect_probe_addrs(dm_in const af_cli_dev_st *pstDev,
                                      dm_out const char *apcTry[AF_CLI_MAX_ADDRS + 1u]) {
  uint32 u32Try = 0u;
  uint32 i = 0u;
  if ('\0' != pstDev->acLastAddr[0]) {
    apcTry[u32Try++] = pstDev->acLastAddr;
  }
  for (i = 0u; (i < pstDev->u32AddrCnt) && (i < AF_CLI_MAX_ADDRS); i++) {
    if (('\0' != pstDev->aacAddrs[i][0]) &&
        (0 != strcmp(pstDev->aacAddrs[i], pstDev->acLastAddr))) {
      apcTry[u32Try++] = pstDev->aacAddrs[i];
    }
  }
  return u32Try;
}

static void af__probe_one(dm_io af_cli_dev_st *pstDev, dm_out af_cli_cards_probe_res_st *pstRes) {
  char acTok[AF_CLI_TOKEN_MAX];
  const char *apcTry[AF_CLI_MAX_ADDRS + 1u];
  uint32 u32Try = 0u;
  uint32 i = 0u;
  int iLast = AF_ERR_CLI_OFFLINE;
  memset(pstRes, 0, sizeof(*pstRes));
  pstRes->iRc = AF_ERR_CLI_OFFLINE;
  u32Try = af__collect_probe_addrs(pstDev, apcTry);
  if (0u == u32Try) {
    return;
  }
  memset(acTok, 0, sizeof(acTok));
  (void)af_cli_secret_get_token(pstDev->acId, acTok, sizeof(acTok));
  for (i = 0u; i < u32Try; i++) {
    af_cli_http_req_st stReq;
    memset(&stReq, 0, sizeof(stReq));
    stReq.pcMethod = "GET";
    stReq.pcAddr = apcTry[i];
    stReq.pcPath = "/status";
    stReq.pcBearer = ('\0' != acTok[0]) ? acTok : NULL;
    stReq.pcPinFp = pstDev->acFp;
    stReq.u32ConnMs = AF_CLI_CARDS_PROBE_CONN_MS;
    stReq.u32ReadMs = AF_CLI_CARDS_PROBE_READ_MS;
    iLast = af_cli_http_req(&stReq, &pstRes->stResp);
    if (DM_SUCCESS == iLast) {
      if (0 != strcmp(pstDev->acLastAddr, apcTry[i])) {
        af__cp(pstDev->acLastAddr, sizeof(pstDev->acLastAddr), apcTry[i]);
        (void)af_cli_store_upsert(pstDev, NULL);
      }
      break;
    }
    af_cli_http_resp_free(&pstRes->stResp);
  }
  dm_mem_zeroize(acTok, sizeof(acTok));
  pstRes->iRc = iLast;
}

static void af__probe_worker(dm_io void *pvArg) {
  af__probe_job_st *pstJob = (af__probe_job_st *)pvArg;
  if (NULL == pstJob) {
    return;
  }
  for (;;) {
    uint32 u32Idx = atomic_fetch_add_explicit(&pstJob->a32NextIdx, 1u, memory_order_relaxed);
    if (u32Idx >= pstJob->u32N) {
      break;
    }
    af__probe_one(&pstJob->pastDevs[u32Idx], &pstJob->pastRes[u32Idx]);
  }
}

void af_cli_cards_probe_parallel(dm_io af_cli_dev_st *pastDevs, dm_in uint32 u32N,
                                 dm_out af_cli_cards_probe_res_st *pastRes) {
  af__probe_job_st stJob;
  dm_thread_t ahThr[AF_CLI_CARDS_PROBE_MAX_WORKERS];
  bool_t abSpawned[AF_CLI_CARDS_PROBE_MAX_WORKERS];
  uint32 u32Workers = 0u;
  uint32 u32Helpers = 0u;
  uint32 i = 0u;
  if ((NULL == pastDevs) || (NULL == pastRes) || (0u == u32N)) {
    return;
  }
  memset(pastRes, 0, (size_t)u32N * sizeof(*pastRes));
  if (1u == u32N) {
    af__probe_one(&pastDevs[0], &pastRes[0]);
    return;
  }
  memset(&stJob, 0, sizeof(stJob));
  memset(abSpawned, 0, sizeof(abSpawned));
  stJob.pastDevs = pastDevs;
  stJob.pastRes = pastRes;
  stJob.u32N = u32N;
  atomic_init(&stJob.a32NextIdx, 0u);
  u32Workers = (u32N < AF_CLI_CARDS_PROBE_MAX_WORKERS) ? u32N : AF_CLI_CARDS_PROBE_MAX_WORKERS;
  u32Helpers = (u32Workers > 1u) ? (u32Workers - 1u) : 0u;
  for (i = 0u; i < u32Helpers; i++) {
    if (0 == dm_thread_create(&ahThr[i], af__probe_worker, &stJob)) {
      abSpawned[i] = DM_TRUE;
    }
  }
  af__probe_worker(&stJob);
  for (i = 0u; i < u32Helpers; i++) {
    if (abSpawned[i]) {
      (void)dm_thread_join(&ahThr[i]);
    }
  }
}

yyjson_mut_val *af_cli_cards_eval_card(dm_io yyjson_mut_doc *pstD, dm_io af_cli_dev_st *pstDev,
                                       dm_in int iRc, dm_in const af_cli_http_resp_st *pstResp) {
  uint64 u64NowMs = dm_hrtime() / 1000000ULL;
  af_cli_card_meta_st stMeta = {"offline", "", "设备离线或不在同一局域网"};
  if ((DM_SUCCESS == iRc) && (NULL != pstResp) && (200u == pstResp->u32Status) &&
      (NULL != pstResp->pu8Body)) {
    yyjson_doc *pstRD = af_json_read((const char *)pstResp->pu8Body, pstResp->u32BodyLen, 65536u, NULL);
    yyjson_val *pstSt = (NULL != pstRD) ? yyjson_doc_get_root(pstRD) : NULL;
    yyjson_mut_val *pstCard = NULL;
    if (yyjson_is_obj(pstSt)) {
      const char *pcNm = af__js(pstSt, "name");
      const char *pcOs = af__js(pstSt, "host_os");
      const char *pcS = af__js(pstSt, "state");
      if ((NULL != pcNm) && ('\0' != pcNm[0])) {
        af__cp(pstDev->acName, sizeof(pstDev->acName), pcNm);
      }
      if ((NULL != pcOs) && ('\0' != pcOs[0])) {
        af__cp(pstDev->acHostOs, sizeof(pstDev->acHostOs), pcOs);
      }
      af_cli_store_apply_status(pstDev, pstSt);
      if ((pstDev->u32WiredAddrCnt > 0u) || pstDev->bDirectCapSet) {
        (void)af_cli_store_upsert(pstDev, NULL);
      }
      if (af__jb(pstSt, "screen_locked", DM_FALSE) && (!af__ieq(pstDev->acHostOs, "windows"))) {
        stMeta.pcState = "unlock";
        stMeta.pcReason = "screen_locked";
        stMeta.pcDetail = "电脑已锁屏，点击解锁";
      } else if ((NULL != pcS) && (0 == strcmp(pcS, "showing"))) {
        stMeta.pcState = "showing";
        stMeta.pcDetail = "正在显示";
      } else if ((NULL != pcS) && (0 == strcmp(pcS, "connecting"))) {
        stMeta.pcState = "connecting";
        stMeta.pcDetail = "正在连接";
      } else {
        stMeta.pcState = "online";
        stMeta.pcDetail = "点一下开始使用";
      }
      af_cli_cards_cache_put(pstDev->acId, stMeta.pcState, (const char *)pstResp->pu8Body, u64NowMs);
      pstCard = af_cli_cards_build_card(pstD, pstDev, &stMeta, pstSt);
    }
    if (NULL != pstRD) {
      yyjson_doc_free(pstRD);
    }
    if (NULL != pstCard) {
      return pstCard;
    }
  }
  if ((DM_SUCCESS == iRc) && (NULL != pstResp) && (401u == pstResp->u32Status)) {
    stMeta.pcState = "attention";
    stMeta.pcReason = "unpaired";
    stMeta.pcDetail = "配对已失效，请重新配对";
  }
  af_cli_cards_cache_put(pstDev->acId, stMeta.pcState, NULL, u64NowMs);
  return af_cli_cards_build_card(pstD, pstDev, &stMeta, NULL);
}
