/**
 * @file    af_client_store.c
 * @brief   clients.json 原子持久化、设备增删改查/排序/同指纹合并与 tls-cert.der 防自环判定。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "cli_store"

#include "af_client_internal.h"
#include <dm/fs_util.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>

af_cli_ctx_st g_stAfCli;

typedef struct af__store_save_job {
  char acDataDir[AF_CLI_PATH_MAX], acPath[AF_CLI_PATH_MAX];
  char *pcJson;
  size_t uLen;
} af__store_save_job_st;

static void af__cp(dm_out char *pcD, dm_in size_t uC, dm_in const char *pcS) {
  if ((NULL != pcD) && (uC > 0u)) { (void)snprintf(pcD, uC, "%s", (NULL != pcS) ? pcS : ""); }
}

static const char *af__norm_chroma444_src(dm_in const char *pcSrc, dm_in bool_t bRaw444) {
  if (NULL != pcSrc) {
    if (0 == strcmp(pcSrc, "auto")) { return "auto"; }
    if (0 == strcmp(pcSrc, "user")) { return "user"; }
    if (0 == strcmp(pcSrc, "fallback")) { return "fallback"; }
  }
  return bRaw444 ? "user" : "auto";
}

bool_t af_cli_store_effective_chroma444(dm_in const af_cli_dev_st *pstDev, dm_in bool_t bCap444) {
  const char *pcSrc = NULL;
  if (NULL == pstDev) { return DM_FALSE; }
  pcSrc = af__norm_chroma444_src(pstDev->acChroma444Src, pstDev->bChroma444);
  if (0 == strcmp(pcSrc, "auto")) { return bCap444 ? DM_TRUE : DM_FALSE; }
  return pstDev->bChroma444 ? DM_TRUE : DM_FALSE;
}

static bool_t af__norm_fp(dm_in const char *pcIn, dm_out char acOut[AF_CLI_FP_HEX_LEN + 1u]) {
  size_t i = 0u;
  if ((NULL == pcIn) || (NULL == acOut)) { return DM_FALSE; }
  for (i = 0u; i < AF_CLI_FP_HEX_LEN; i++) {
    unsigned char ucCh = (unsigned char)pcIn[i];
    if (0 == isxdigit((int)ucCh)) { acOut[0] = '\0'; return DM_FALSE; }
    acOut[i] = (char)tolower((int)ucCh);
  }
  if ('\0' != pcIn[AF_CLI_FP_HEX_LEN]) { acOut[0] = '\0'; return DM_FALSE; }
  acOut[AF_CLI_FP_HEX_LEN] = '\0';
  return DM_TRUE;
}

static void af__add_addr(dm_io af_cli_dev_st *pstDst, dm_in const char *pcAddr) {
  uint32 i = 0u;
  if ((NULL == pstDst) || (NULL == pcAddr) || ('\0' == pcAddr[0])) { return; }
  for (i = 0u; i < pstDst->u32AddrCnt; i++) { if (0 == strcmp(pstDst->aacAddrs[i], pcAddr)) { return; } }
  if (pstDst->u32AddrCnt < AF_CLI_MAX_ADDRS) { af__cp(pstDst->aacAddrs[pstDst->u32AddrCnt++], AF_CLI_ADDR_MAX, pcAddr); }
}

static void af__merge_dev(dm_io af_cli_dev_st *pstD, dm_in const af_cli_dev_st *pstS) {
  uint32 i = 0u;
  af__cp(pstD->acId, sizeof(pstD->acId), pstS->acId);
  if ('\0' != pstS->acName[0]) { af__cp(pstD->acName, sizeof(pstD->acName), pstS->acName); }
  if ('\0' != pstS->acFp[0]) { af__cp(pstD->acFp, sizeof(pstD->acFp), pstS->acFp); }
  if ('\0' != pstS->acHostOs[0]) { af__cp(pstD->acHostOs, sizeof(pstD->acHostOs), pstS->acHostOs); }
  for (i = 0u; (i < pstS->u32AddrCnt) && (i < AF_CLI_MAX_ADDRS); i++) { af__add_addr(pstD, pstS->aacAddrs[i]); }
  if (pstS->u32WiredAddrCnt > 0u) {
    pstD->u32WiredAddrCnt = (pstS->u32WiredAddrCnt < AF_CLI_MAX_ADDRS) ? pstS->u32WiredAddrCnt : AF_CLI_MAX_ADDRS;
    for (i = 0u; i < pstD->u32WiredAddrCnt; i++) { af__cp(pstD->aacWiredAddrs[i], AF_CLI_ADDR_MAX, pstS->aacWiredAddrs[i]); }
  }
  if ('\0' != pstS->acLastAddr[0]) { af__cp(pstD->acLastAddr, sizeof(pstD->acLastAddr), pstS->acLastAddr); af__add_addr(pstD, pstS->acLastAddr); }
  af__cp(pstD->acMode, sizeof(pstD->acMode), "daily");
  pstD->bChroma444 = pstS->bChroma444 ? DM_TRUE : DM_FALSE;
  af__cp(pstD->acChroma444Src, sizeof(pstD->acChroma444Src),
         af__norm_chroma444_src(pstS->acChroma444Src, pstD->bChroma444));
  pstD->bMicEnabled = pstS->bMicEnabled ? DM_TRUE : DM_FALSE;
  pstD->bAudioDown = pstS->bAudioDown ? DM_TRUE : DM_FALSE; pstD->bFileVault = pstS->bFileVault ? DM_TRUE : DM_FALSE;
  pstD->bCanRemote = pstS->bCanRemote ? DM_TRUE : DM_FALSE; pstD->bPasswordSaved = pstS->bPasswordSaved ? DM_TRUE : DM_FALSE;
  if (pstS->bDirectCapSet) { pstD->bSupportsDirect = pstS->bSupportsDirect ? DM_TRUE : DM_FALSE; pstD->bDirectCapSet = DM_TRUE; }
  else if (!pstD->bDirectCapSet) { pstD->bSupportsDirect = DM_TRUE; }
  if (pstS->u64LastUsedMs > pstD->u64LastUsedMs) { pstD->u64LastUsedMs = pstS->u64LastUsedMs; }
  if ((0u == pstD->u64PairedAtMs) || (pstS->u64PairedAtMs > 0u)) { pstD->u64PairedAtMs = pstS->u64PairedAtMs; }
  if ('\0' != pstS->acLastState[0]) { af__cp(pstD->acLastState, sizeof(pstD->acLastState), pstS->acLastState); }
}

static bool_t af__jbool(dm_in yyjson_val *pstObj, dm_in const char *pcK, dm_in bool_t bDef) {
  yyjson_val *pstV = yyjson_obj_get(pstObj, pcK);
  return yyjson_is_bool(pstV) ? (yyjson_get_bool(pstV) ? DM_TRUE : DM_FALSE) : bDef;
}

static bool_t af__parse_dev(dm_in yyjson_val *pstObj, dm_out af_cli_dev_st *pstO) {
  yyjson_val *pstV = NULL;
  const char *pcId = NULL, *pcFp = NULL;
  if (!yyjson_is_obj(pstObj)) { return DM_FALSE; }
  memset(pstO, 0, sizeof(*pstO));
  af__cp(pstO->acMode, sizeof(pstO->acMode), "daily");
  pcId = yyjson_get_str(yyjson_obj_get(pstObj, "id"));
  if ((NULL == pcId) || ('\0' == pcId[0])) { return DM_FALSE; }
  af__cp(pstO->acId, sizeof(pstO->acId), pcId);
  af__cp(pstO->acName, sizeof(pstO->acName), yyjson_get_str(yyjson_obj_get(pstObj, "name")));
  pcFp = yyjson_get_str(yyjson_obj_get(pstObj, "fingerprint"));
  if ((NULL != pcFp) && ('\0' != pcFp[0]) && (!af__norm_fp(pcFp, pstO->acFp))) { return DM_FALSE; }
  af__cp(pstO->acHostOs, sizeof(pstO->acHostOs), yyjson_get_str(yyjson_obj_get(pstObj, "host_os")));
  af__cp(pstO->acLastAddr, sizeof(pstO->acLastAddr), yyjson_get_str(yyjson_obj_get(pstObj, "last_addr")));
  pstV = yyjson_obj_get(pstObj, "addrs");
  if (yyjson_is_arr(pstV)) {
    size_t uI = 0u, uM = 0u;
    yyjson_val *pstIt = NULL;
    yyjson_arr_foreach(pstV, uI, uM, pstIt) { af__add_addr(pstO, yyjson_get_str(pstIt)); }
  }
  pstO->bChroma444 = af__jbool(pstObj, "chroma444", DM_FALSE);
  af__cp(pstO->acChroma444Src, sizeof(pstO->acChroma444Src),
         af__norm_chroma444_src(yyjson_get_str(yyjson_obj_get(pstObj, "chroma444_src")),
                                pstO->bChroma444));
  pstO->bMicEnabled = af__jbool(pstObj, "mic_enabled", DM_TRUE);
  pstO->bAudioDown = af__jbool(pstObj, "audio_down", DM_FALSE); pstO->bFileVault = af__jbool(pstObj, "filevault", DM_FALSE);
  pstO->bCanRemote = af__jbool(pstObj, "can_remote", DM_FALSE); pstO->bPasswordSaved = af__jbool(pstObj, "password_saved", DM_FALSE);
  pstO->bSupportsDirect = af__jbool(pstObj, "supports_direct", DM_TRUE); pstO->bDirectCapSet = DM_TRUE;
  pstV = yyjson_obj_get(pstObj, "wired_addrs");
  if (yyjson_is_arr(pstV)) {
    size_t uI = 0u, uM = 0u;
    yyjson_val *pstIt = NULL;
    yyjson_arr_foreach(pstV, uI, uM, pstIt) {
      const char *pcW = yyjson_get_str(pstIt);
      if ((NULL != pcW) && ('\0' != pcW[0]) && (pstO->u32WiredAddrCnt < AF_CLI_MAX_ADDRS)) {
        af__cp(pstO->aacWiredAddrs[pstO->u32WiredAddrCnt++], AF_CLI_ADDR_MAX, pcW);
      }
    }
  }
  pstO->u64LastUsedMs = yyjson_get_uint(yyjson_obj_get(pstObj, "last_used_ms"));
  pstO->u64PairedAtMs = yyjson_get_uint(yyjson_obj_get(pstObj, "paired_at_ms"));
  return DM_TRUE;
}

static char *af__build_json_locked(dm_out size_t *puLen) {
  yyjson_mut_doc *pstDoc = yyjson_mut_doc_new(af_json_alc());
  yyjson_mut_val *pstRoot = NULL, *pstDevs = NULL;
  char *pcRaw = NULL, *pcTag = NULL;
  uint32 i = 0u;
  *puLen = 0u;
  if (NULL == pstDoc) { return NULL; }
  pstRoot = yyjson_mut_obj(pstDoc);
  pstDevs = yyjson_mut_arr(pstDoc);
  if ((NULL == pstRoot) || (NULL == pstDevs)) { yyjson_mut_doc_free(pstDoc); return NULL; }
  yyjson_mut_doc_set_root(pstDoc, pstRoot);
  (void)yyjson_mut_obj_add_uint(pstDoc, pstRoot, "version", AF_CLI_STORE_VER);
  (void)yyjson_mut_obj_add_uint(pstDoc, pstRoot, "rev", g_stAfCli.u64Rev);
  for (i = 0u; i < g_stAfCli.u32DevCnt; i++) {
    const af_cli_dev_st *pstD = &g_stAfCli.astDevs[i];
    yyjson_mut_val *pstO = yyjson_mut_obj(pstDoc), *pstA = yyjson_mut_arr(pstDoc);
    uint32 j = 0u;
    if ((NULL == pstO) || (NULL == pstA)) { continue; }
  (void)yyjson_mut_obj_add_str(pstDoc, pstO, "id", pstD->acId);
  (void)yyjson_mut_obj_add_str(pstDoc, pstO, "name", pstD->acName);
  (void)yyjson_mut_obj_add_str(pstDoc, pstO, "fingerprint", pstD->acFp);
  (void)yyjson_mut_obj_add_str(pstDoc, pstO, "host_os", pstD->acHostOs);
  for (j = 0u; (j < pstD->u32AddrCnt) && (j < AF_CLI_MAX_ADDRS); j++) { (void)yyjson_mut_arr_add_str(pstDoc, pstA, pstD->aacAddrs[j]); }
  (void)yyjson_mut_obj_add_val(pstDoc, pstO, "addrs", pstA);
  (void)yyjson_mut_obj_add_str(pstDoc, pstO, "last_addr", pstD->acLastAddr);
  (void)yyjson_mut_obj_add_str(pstDoc, pstO, "mode", "daily");
  {
    const char *pcSrc = af__norm_chroma444_src(pstD->acChroma444Src, pstD->bChroma444);
    bool_t bEff444 = af_cli_store_effective_chroma444(pstD, g_stAfCli.stCaps.bCodec444);
    (void)yyjson_mut_obj_add_bool(pstDoc, pstO, "chroma444", bEff444 ? true : false);
    (void)yyjson_mut_obj_add_str(pstDoc, pstO, "chroma444_src", pcSrc);
  }
  (void)yyjson_mut_obj_add_bool(pstDoc, pstO, "mic_enabled", pstD->bMicEnabled ? true : false);
  (void)yyjson_mut_obj_add_bool(pstDoc, pstO, "audio_down", pstD->bAudioDown ? true : false);
  (void)yyjson_mut_obj_add_bool(pstDoc, pstO, "filevault", pstD->bFileVault ? true : false);
  (void)yyjson_mut_obj_add_bool(pstDoc, pstO, "can_remote", pstD->bCanRemote ? true : false);
  (void)yyjson_mut_obj_add_bool(pstDoc, pstO, "password_saved", pstD->bPasswordSaved ? true : false);
  (void)yyjson_mut_obj_add_bool(pstDoc, pstO, "supports_direct", ((!pstD->bDirectCapSet) || pstD->bSupportsDirect) ? true : false);
  if (pstD->u32WiredAddrCnt > 0u) {
    yyjson_mut_val *pstW = yyjson_mut_arr(pstDoc);
    if (NULL != pstW) {
      for (j = 0u; (j < pstD->u32WiredAddrCnt) && (j < AF_CLI_MAX_ADDRS); j++) { (void)yyjson_mut_arr_add_str(pstDoc, pstW, pstD->aacWiredAddrs[j]); }
      (void)yyjson_mut_obj_add_val(pstDoc, pstO, "wired_addrs", pstW);
    }
  }
  (void)yyjson_mut_obj_add_uint(pstDoc, pstO, "last_used_ms", pstD->u64LastUsedMs);
  (void)yyjson_mut_obj_add_uint(pstDoc, pstO, "paired_at_ms", pstD->u64PairedAtMs);
  (void)yyjson_mut_arr_append(pstDevs, pstO);
  }
  (void)yyjson_mut_obj_add_val(pstDoc, pstRoot, "devices", pstDevs);
  pcRaw = af_json_write_mut(pstDoc, puLen); yyjson_mut_doc_free(pstDoc);
  if (NULL == pcRaw) { return NULL; }
  pcTag = (char *)dm_malloc_tag(*puLen + 1u, AF_TAG_CLIENT_STORE);
  if (NULL != pcTag) { memcpy(pcTag, pcRaw, *puLen); pcTag[*puLen] = '\0'; }
  dm_mem_zeroize(pcRaw, *puLen); af_json_free_str(pcRaw);
  return pcTag;
}
static af__store_save_job_st *af__make_save_job(void) {
  af__store_save_job_st *pstJob = (af__store_save_job_st *)dm_calloc_tag(1u, sizeof(*pstJob), AF_TAG_CLIENT_STORE);
  if (NULL == pstJob) { return NULL; }
  dm_mutex_lock(&g_stAfCli.stStoreMtx);
  af__cp(pstJob->acDataDir, sizeof(pstJob->acDataDir), g_stAfCli.acDataDir);
  af__cp(pstJob->acPath, sizeof(pstJob->acPath), g_stAfCli.acClientsPath);
  pstJob->pcJson = af__build_json_locked(&pstJob->uLen);
  dm_mutex_unlock(&g_stAfCli.stStoreMtx);
  if (NULL == pstJob->pcJson) { dm_free_tag(pstJob); return NULL; }
  return pstJob;
}
static void af__save_work(dm_io void *pvArg) {
  af__store_save_job_st *pstJob = (af__store_save_job_st *)pvArg;
  int iRc = DM_OK;
  if ((NULL == pstJob) || (NULL == pstJob->pcJson)) { return; }
  if ('\0' != pstJob->acDataDir[0]) { (void)af_rt_mkdir_private(pstJob->acDataDir); }
  iRc = af_rt_write_atomic_private(pstJob->acPath, pstJob->pcJson, pstJob->uLen);
  if (DM_OK != iRc) { DM_LOG_WARN("clients.json atomic save failed: %d", iRc); }
}
static void af__save_after(dm_io void *pvArg, dm_in int iStatus) {
  af__store_save_job_st *pstJob = (af__store_save_job_st *)pvArg;
  (void)iStatus;
  if (NULL == pstJob) { return; }
  if (NULL != pstJob->pcJson) { dm_mem_zeroize(pstJob->pcJson, pstJob->uLen); dm_free_tag(pstJob->pcJson); }
  dm_mem_zeroize(pstJob, sizeof(*pstJob)); dm_free_tag(pstJob);
}

typedef struct af__evict_list { char aacIds[AF_CLI_MAX_DEVS][AF_CLI_ID_MAX]; uint32 u32Cnt; } af__evict_list_st;
static void af__evict_add(dm_io af__evict_list_st *pstEv, dm_in const char *pcOld, dm_in const char *pcNew) {
  if ((NULL != pstEv) && (pstEv->u32Cnt < AF_CLI_MAX_DEVS) && ('\0' != pcOld[0]) && (0 != strcmp(pcOld, pcNew))) {
    af__cp(pstEv->aacIds[pstEv->u32Cnt++], AF_CLI_ID_MAX, pcOld);
  }
}
static int af__upsert_locked(dm_in const af_cli_dev_st *pstIn, dm_io af__evict_list_st *pstEv) {
  int iMatch = -1; uint32 i = 0u;
  for (i = 0u; i < g_stAfCli.u32DevCnt; i++) {
    bool_t bId = (0 == strcmp(g_stAfCli.astDevs[i].acId, pstIn->acId)) ? DM_TRUE : DM_FALSE;
    bool_t bFp = (('\0' != pstIn->acFp[0]) && ('\0' != g_stAfCli.astDevs[i].acFp[0]) &&
                  dm_crypto_const_eq(g_stAfCli.astDevs[i].acFp, pstIn->acFp, AF_CLI_FP_HEX_LEN)) ? DM_TRUE : DM_FALSE;
    if (bId || bFp) {
      if (iMatch < 0) {
        af__evict_add(pstEv, g_stAfCli.astDevs[i].acId, pstIn->acId);
        iMatch = (int)i; af__merge_dev(&g_stAfCli.astDevs[i], pstIn);
      } else {
        uint32 j = 0u;
        af__evict_add(pstEv, g_stAfCli.astDevs[i].acId, pstIn->acId);
        for (j = 0u; j < g_stAfCli.astDevs[i].u32AddrCnt; j++) { af__add_addr(&g_stAfCli.astDevs[iMatch], g_stAfCli.astDevs[i].aacAddrs[j]); }
        memmove(&g_stAfCli.astDevs[i], &g_stAfCli.astDevs[i + 1u], (size_t)(g_stAfCli.u32DevCnt - i - 1u) * sizeof(af_cli_dev_st));
        g_stAfCli.u32DevCnt--; i--;
      }
    }
  }
  if (iMatch < 0) {
    if (g_stAfCli.u32DevCnt >= AF_CLI_MAX_DEVS) { return DM_OVERFLOW; }
    memset(&g_stAfCli.astDevs[g_stAfCli.u32DevCnt], 0, sizeof(af_cli_dev_st));
    af__merge_dev(&g_stAfCli.astDevs[g_stAfCli.u32DevCnt++], pstIn);
  }
  g_stAfCli.u64Rev++; return DM_SUCCESS;
}

int af_cli_store_init(dm_in const char *pcDataDir) {
  if ((NULL == pcDataDir) || ('\0' == pcDataDir[0])) { return AF_ERR_CLI_BAD_ARG; }
  if (!g_stAfCli.bStoreMtxInit) {
    if (0 != dm_mutex_init(&g_stAfCli.stStoreMtx)) { return DM_ALLOC; }
    g_stAfCli.bStoreMtxInit = DM_TRUE;
  }
  if (!g_stAfCli.bSecretMtxInit) {
    if (0 != dm_mutex_init(&g_stAfCli.stSecretMtx)) { af_cli_store_fini(); return DM_ALLOC; }
    g_stAfCli.bSecretMtxInit = DM_TRUE;
  }
  if (!g_stAfCli.bSessMtxInit) {
    if (0 != dm_mutex_init(&g_stAfCli.stSessMtx)) { af_cli_store_fini(); return DM_ALLOC; }
    g_stAfCli.bSessMtxInit = DM_TRUE;
  }
  atomic_store_explicit(&g_stAfCli.bUseZh, DM_TRUE, memory_order_relaxed);
  dm_mutex_lock(&g_stAfCli.stStoreMtx);
  af__cp(g_stAfCli.acDataDir, sizeof(g_stAfCli.acDataDir), pcDataDir);
  (void)snprintf(g_stAfCli.acClientsPath, sizeof(g_stAfCli.acClientsPath), "%s/clients.json", pcDataDir);
  (void)snprintf(g_stAfCli.acCertPath, sizeof(g_stAfCli.acCertPath), "%s/tls-cert.der", pcDataDir);
  g_stAfCli.u32DevCnt = 0u; g_stAfCli.u64Rev = 0u;
  dm_mem_zeroize(g_stAfCli.acSelfFp, sizeof(g_stAfCli.acSelfFp));
  dm_mutex_unlock(&g_stAfCli.stStoreMtx);
  (void)af_cli_store_load();
  (void)af_cli_store_refresh_self_fp(NULL, 0u);
  return DM_SUCCESS;
}
void af_cli_store_fini(void) {
  if (g_stAfCli.bStoreMtxInit) {
    dm_mutex_lock(&g_stAfCli.stStoreMtx);
    dm_mem_zeroize(g_stAfCli.astDevs, sizeof(g_stAfCli.astDevs));
    dm_mem_zeroize(g_stAfCli.acSelfFp, sizeof(g_stAfCli.acSelfFp));
    dm_mem_zeroize(g_stAfCli.stCaps.acSelfFp, sizeof(g_stAfCli.stCaps.acSelfFp));
    g_stAfCli.u32DevCnt = 0u; g_stAfCli.u64Rev = 0u;
    dm_mutex_unlock(&g_stAfCli.stStoreMtx);
    dm_mutex_destroy(&g_stAfCli.stStoreMtx);
    g_stAfCli.bStoreMtxInit = DM_FALSE;
  }
  if (g_stAfCli.bSecretMtxInit) { dm_mutex_destroy(&g_stAfCli.stSecretMtx); g_stAfCli.bSecretMtxInit = DM_FALSE; }
  if (g_stAfCli.bSessMtxInit) { dm_mutex_destroy(&g_stAfCli.stSessMtx); g_stAfCli.bSessMtxInit = DM_FALSE; }
  af_cli_cards_cache_clear();
}
int af_cli_store_load(void) {
  char acPath[AF_CLI_PATH_MAX], *pcText = NULL; size_t uLen = 0u; yyjson_doc *pstDoc = NULL;
  yyjson_val *pstRoot = NULL, *pstArr = NULL; int iRc = DM_OK;
  if (!g_stAfCli.bStoreMtxInit) { return AF_ERR_CLI_STATE; }
  dm_mutex_lock(&g_stAfCli.stStoreMtx); af__cp(acPath, sizeof(acPath), g_stAfCli.acClientsPath); dm_mutex_unlock(&g_stAfCli.stStoreMtx);
  iRc = dm_fs_read_file(acPath, AF_CLI_STORE_FILE_MAX, &pcText, &uLen);
  if (DM_NOT_FOUND == iRc) { af_cli_cards_cache_clear(); return DM_SUCCESS; }
  if ((DM_OK != iRc) || (NULL == pcText)) { return iRc; }
  pstDoc = af_json_read(pcText, uLen, AF_CLI_STORE_FILE_MAX, NULL);
  dm_mem_zeroize(pcText, uLen); dm_free(pcText);
  if ((NULL == pstDoc) || (!yyjson_is_obj((pstRoot = yyjson_doc_get_root(pstDoc))))) {
    if (NULL != pstDoc) { yyjson_doc_free(pstDoc); }
    DM_LOG_WARN("corrupt clients.json ignored"); return DM_INVALID;
  }
  dm_mutex_lock(&g_stAfCli.stStoreMtx);
  g_stAfCli.u32DevCnt = 0u; g_stAfCli.u64Rev = yyjson_get_uint(yyjson_obj_get(pstRoot, "rev"));
  pstArr = yyjson_obj_get(pstRoot, "devices");
  if (yyjson_is_arr(pstArr)) {
    size_t uI = 0u, uM = 0u; yyjson_val *pstIt = NULL; uint64 u64Saved = g_stAfCli.u64Rev;
    yyjson_arr_foreach(pstArr, uI, uM, pstIt) { af_cli_dev_st stDev; if (af__parse_dev(pstIt, &stDev)) { (void)af__upsert_locked(&stDev, NULL); } }
    g_stAfCli.u64Rev = u64Saved;
  }
  dm_mutex_unlock(&g_stAfCli.stStoreMtx); yyjson_doc_free(pstDoc); af_cli_cards_cache_clear();
  return DM_SUCCESS;
}
int af_cli_store_save_async(void) {
  af__store_save_job_st *pstJob = NULL;
  if (!g_stAfCli.bStoreMtxInit) { return AF_ERR_CLI_STATE; }
  pstJob = af__make_save_job();
  if (NULL == pstJob) { return DM_ALLOC; }
  if (DM_SUCCESS != af_rt_pool_submit(AF_LANE_DB, af__save_work, af__save_after, pstJob)) { af__save_work(pstJob); af__save_after(pstJob, DM_SUCCESS); }
  return DM_SUCCESS;
}

static int af__find_any(dm_in const char *pcKey, dm_in bool_t bByFp, dm_out af_cli_dev_st *pstOut) {
  char acNorm[AF_CLI_FP_HEX_LEN + 1u];
  uint32 i = 0u;
  int iRc = AF_ERR_CLI_NOT_FOUND;
  if ((NULL == pcKey) || ('\0' == pcKey[0]) || (NULL == pstOut) || (!g_stAfCli.bStoreMtxInit)) { return AF_ERR_CLI_BAD_ARG; }
  if (bByFp && (!af__norm_fp(pcKey, acNorm))) { return AF_ERR_CLI_BAD_ARG; }
  dm_mutex_lock(&g_stAfCli.stStoreMtx);
  for (i = 0u; i < g_stAfCli.u32DevCnt; i++) {
    bool_t bHit = bByFp ? (('\0' != g_stAfCli.astDevs[i].acFp[0]) && dm_crypto_const_eq(g_stAfCli.astDevs[i].acFp, acNorm, AF_CLI_FP_HEX_LEN))
                        : ((0 == strcmp(g_stAfCli.astDevs[i].acId, pcKey)) ? DM_TRUE : DM_FALSE);
    if (bHit) { *pstOut = g_stAfCli.astDevs[i]; iRc = DM_SUCCESS; break; }
  }
  dm_mutex_unlock(&g_stAfCli.stStoreMtx);
  if (bByFp) { dm_mem_zeroize(acNorm, sizeof(acNorm)); }
  return iRc;
}

int af_cli_store_find(dm_in const char *pcId, dm_out af_cli_dev_st *pstOut) { return af__find_any(pcId, DM_FALSE, pstOut); }
int af_cli_store_find_by_fp(dm_in const char *pcFp, dm_out af_cli_dev_st *pstOut) { return af__find_any(pcFp, DM_TRUE, pstOut); }

uint32 af_cli_store_snapshot(dm_out af_cli_dev_st *pastOut, dm_in uint32 u32Cap) {
  uint32 u32N = 0u;
  if ((NULL == pastOut) || (0u == u32Cap) || (!g_stAfCli.bStoreMtxInit)) { return 0u; }
  dm_mutex_lock(&g_stAfCli.stStoreMtx);
  u32N = (g_stAfCli.u32DevCnt < u32Cap) ? g_stAfCli.u32DevCnt : u32Cap;
  if (u32N > 0u) { memcpy(pastOut, g_stAfCli.astDevs, (size_t)u32N * sizeof(af_cli_dev_st)); }
  dm_mutex_unlock(&g_stAfCli.stStoreMtx);
  return u32N;
}

int af_cli_store_upsert(dm_in const af_cli_dev_st *pstDev, dm_out uint64 *pu64Rev) {
  af_cli_dev_st stNorm; af__evict_list_st stEv; uint32 i = 0u; int iRc = DM_SUCCESS;
  if ((NULL == pstDev) || ('\0' == pstDev->acId[0]) || (!g_stAfCli.bStoreMtxInit)) { return AF_ERR_CLI_BAD_ARG; }
  stNorm = *pstDev; memset(&stEv, 0, sizeof(stEv));
  if (('\0' != stNorm.acFp[0]) && (!af__norm_fp(pstDev->acFp, stNorm.acFp))) { return AF_ERR_CLI_BAD_ARG; }
  dm_mutex_lock(&g_stAfCli.stStoreMtx);
  iRc = af__upsert_locked(&stNorm, &stEv);
  if ((DM_SUCCESS == iRc) && (NULL != pu64Rev)) { *pu64Rev = g_stAfCli.u64Rev; }
  dm_mutex_unlock(&g_stAfCli.stStoreMtx);
  for (i = 0u; i < stEv.u32Cnt; i++) { af_cli_cards_cache_evict(stEv.aacIds[i]); }
  return iRc;
}
int af_cli_store_remove(dm_in const char *pcId, dm_out uint64 *pu64Rev) {
  uint32 i = 0u; int iRc = AF_ERR_CLI_NOT_FOUND;
  if ((NULL == pcId) || ('\0' == pcId[0]) || (!g_stAfCli.bStoreMtxInit)) { return AF_ERR_CLI_BAD_ARG; }
  dm_mutex_lock(&g_stAfCli.stStoreMtx);
  for (i = 0u; i < g_stAfCli.u32DevCnt; i++) {
    if (0 == strcmp(g_stAfCli.astDevs[i].acId, pcId)) {
      memmove(&g_stAfCli.astDevs[i], &g_stAfCli.astDevs[i + 1u], (size_t)(g_stAfCli.u32DevCnt - i - 1u) * sizeof(af_cli_dev_st));
      g_stAfCli.u32DevCnt--; dm_mem_zeroize(&g_stAfCli.astDevs[g_stAfCli.u32DevCnt], sizeof(af_cli_dev_st));
      g_stAfCli.u64Rev++; if (NULL != pu64Rev) { *pu64Rev = g_stAfCli.u64Rev; }
      iRc = DM_SUCCESS; break;
    }
  }
  dm_mutex_unlock(&g_stAfCli.stStoreMtx);
  if (DM_SUCCESS == iRc) { af_cli_cards_cache_evict(pcId); }
  return iRc;
}

int af_cli_store_reorder(dm_in const char *const *ppcIds, dm_in uint32 u32Cnt, dm_out uint64 *pu64Rev) {
  af_cli_dev_st *pastNew = NULL;
  bool_t abUsed[AF_CLI_MAX_DEVS];
  uint32 u32Out = 0u, i = 0u;
  if ((NULL == ppcIds) || (!g_stAfCli.bStoreMtxInit)) { return AF_ERR_CLI_BAD_ARG; }
  pastNew = (af_cli_dev_st *)dm_calloc_tag(AF_CLI_MAX_DEVS, sizeof(*pastNew), AF_TAG_CLIENT_STORE);
  if (NULL == pastNew) { return DM_ALLOC; }
  memset(abUsed, 0, sizeof(abUsed));
  dm_mutex_lock(&g_stAfCli.stStoreMtx);
  for (i = 0u; i < u32Cnt; i++) {
    uint32 j = 0u;
    if (NULL == ppcIds[i]) { continue; }
    for (j = 0u; j < g_stAfCli.u32DevCnt; j++) {
      if ((!abUsed[j]) && (0 == strcmp(g_stAfCli.astDevs[j].acId, ppcIds[i]))) { pastNew[u32Out++] = g_stAfCli.astDevs[j]; abUsed[j] = DM_TRUE; break; }
    }
  }
  for (i = 0u; i < g_stAfCli.u32DevCnt; i++) { if (!abUsed[i]) { pastNew[u32Out++] = g_stAfCli.astDevs[i]; } }
  memcpy(g_stAfCli.astDevs, pastNew, (size_t)u32Out * sizeof(af_cli_dev_st));
  g_stAfCli.u32DevCnt = u32Out;
  g_stAfCli.u64Rev++;
  if (NULL != pu64Rev) { *pu64Rev = g_stAfCli.u64Rev; }
  dm_mutex_unlock(&g_stAfCli.stStoreMtx);
  dm_mem_zeroize(pastNew, AF_CLI_MAX_DEVS * sizeof(*pastNew));
  dm_free_tag(pastNew);
  return DM_SUCCESS;
}

int af_cli_store_refresh_self_fp(dm_out char *pcOutHex, dm_in size_t uCap) {
  char acPath[AF_CLI_PATH_MAX], acHex[DM_SHA256_HEX_SIZE], *pcDer = NULL;
  uint8 au8Dig[DM_SHA256_DIGEST_SIZE];
  size_t uLen = 0u;
  int iRc = DM_OK;
  if (!g_stAfCli.bStoreMtxInit) { return AF_ERR_CLI_STATE; }
  dm_mutex_lock(&g_stAfCli.stStoreMtx);
  af__cp(acPath, sizeof(acPath), g_stAfCli.acCertPath);
  dm_mutex_unlock(&g_stAfCli.stStoreMtx);
  iRc = dm_fs_read_file(acPath, AF_CLI_CERT_FILE_MAX, &pcDer, &uLen);
  if ((DM_OK != iRc) || (NULL == pcDer) || (0u == uLen)) {
    if (NULL != pcDer) { dm_mem_zeroize(pcDer, uLen); dm_free(pcDer); }
    dm_mutex_lock(&g_stAfCli.stStoreMtx);
    dm_mem_zeroize(g_stAfCli.acSelfFp, sizeof(g_stAfCli.acSelfFp));
    dm_mem_zeroize(g_stAfCli.stCaps.acSelfFp, sizeof(g_stAfCli.stCaps.acSelfFp));
    dm_mutex_unlock(&g_stAfCli.stStoreMtx);
    if ((NULL != pcOutHex) && (uCap > 0u)) { pcOutHex[0] = '\0'; }
    return (DM_OK == iRc) ? DM_INVALID : iRc;
  }
  iRc = dm_sha256_buf(pcDer, uLen, au8Dig);
  dm_mem_zeroize(pcDer, uLen);
  dm_free(pcDer);
  if ((DM_OK != iRc) || (DM_OK != dm_sha256_to_hex(au8Dig, acHex, sizeof(acHex)))) { dm_mem_zeroize(au8Dig, sizeof(au8Dig)); return DM_INVALID; }
  dm_mem_zeroize(au8Dig, sizeof(au8Dig));
  dm_mutex_lock(&g_stAfCli.stStoreMtx);
  af__cp(g_stAfCli.acSelfFp, sizeof(g_stAfCli.acSelfFp), acHex);
  af__cp(g_stAfCli.stCaps.acSelfFp, sizeof(g_stAfCli.stCaps.acSelfFp), acHex);
  g_stAfCli.u64SelfFpLastCheckMs = dm_hrtime() / 1000000ULL;
  dm_mutex_unlock(&g_stAfCli.stStoreMtx);
  if ((NULL != pcOutHex) && (uCap > 0u)) { af__cp(pcOutHex, uCap, acHex); }
  dm_mem_zeroize(acHex, sizeof(acHex));
  return DM_SUCCESS;
}
bool_t af_cli_is_self_fp(dm_in const char *pcFpHex) {
  char acNorm[AF_CLI_FP_HEX_LEN + 1u], acSelf[AF_CLI_FP_HEX_LEN + 1u];
  bool_t bMatch = DM_FALSE;
  if ((!g_stAfCli.bStoreMtxInit) || (!af__norm_fp(pcFpHex, acNorm))) { return DM_FALSE; }
  dm_mutex_lock(&g_stAfCli.stStoreMtx);
  af__cp(acSelf, sizeof(acSelf), g_stAfCli.acSelfFp);
  dm_mutex_unlock(&g_stAfCli.stStoreMtx);
  if ('\0' == acSelf[0]) { (void)af_cli_store_refresh_self_fp(acSelf, sizeof(acSelf)); }
  if ('\0' != acSelf[0]) { bMatch = dm_crypto_const_eq(acSelf, acNorm, AF_CLI_FP_HEX_LEN); }
  dm_mem_zeroize(acNorm, sizeof(acNorm)); dm_mem_zeroize(acSelf, sizeof(acSelf));
  return bMatch;
}
bool_t af_cli_is_loopback_host(dm_in const char *pcHostOrAddr) {
  af_cli_http_addr_st stAddr;
  return (DM_SUCCESS == af_cli_http_parse_addr(pcHostOrAddr, &stAddr)) ? stAddr.bIsLoopback : DM_FALSE;
}

static bool_t af__store_ieq(dm_in const char *pcA, dm_in const char *pcB) {
  size_t i = 0u;
  if ((NULL == pcA) || (NULL == pcB)) { return DM_FALSE; }
  for (i = 0u; ('\0' != pcA[i]) && ('\0' != pcB[i]); i++) {
    if (tolower((unsigned char)pcA[i]) != tolower((unsigned char)pcB[i])) { return DM_FALSE; }
  }
  return (pcA[i] == pcB[i]) ? DM_TRUE : DM_FALSE;
}

static void af__strip_dot_local(dm_io char *pcName) {
  size_t uLen = 0u;
  if (NULL == pcName) { return; }
  uLen = strlen(pcName);
  while ((uLen > 0u) && ('.' == pcName[uLen - 1u])) { pcName[--uLen] = '\0'; }
  if ((uLen > 6u) && af__store_ieq(pcName + uLen - 6u, ".local")) {
    pcName[uLen - 6u] = '\0';
  }
}

static void af__extract_bare_host(dm_in const char *pcAddr, dm_out char *pcOut, dm_in size_t uCap) {
  af_cli_http_addr_st stParsed;
  char *pcPct = NULL;
  if ((NULL == pcOut) || (0u == uCap)) { return; }
  pcOut[0] = '\0';
  if ((NULL == pcAddr) || ('\0' == pcAddr[0])) { return; }
  if (DM_SUCCESS == af_cli_http_parse_addr(pcAddr, &stParsed)) {
    af__cp(pcOut, uCap, stParsed.acHost);
  } else {
    af__cp(pcOut, uCap, pcAddr);
  }
  pcPct = strchr(pcOut, '%');
  if (NULL != pcPct) { *pcPct = '\0'; }
}

bool_t af_cli_is_self_mdns_item(dm_in const af_cli_mdns_item_st *pstItem) {
  char aacHosts[AF_CLI_MAX_ADDRS][AF_CLI_ADDR_MAX];
  const char *apcHosts[AF_CLI_MAX_ADDRS];
  uint32 u32HostCnt = 0u, u32Lim = 0u, i = 0u;
  char acItemName[AF_CLI_NAME_MAX], acSelfHost[256];
  if (NULL == pstItem) { return DM_FALSE; }
  if (af_cli_is_self_fp(pstItem->acFpHint)) { return DM_TRUE; }
  u32Lim = (pstItem->u32AddrCnt < AF_CLI_MAX_ADDRS) ? pstItem->u32AddrCnt : AF_CLI_MAX_ADDRS;
  for (i = 0u; i < u32Lim; i++) {
    const char *pcAddr = pstItem->aacAddrs[i];
    if ('\0' == pcAddr[0]) { continue; }
    if (af_cli_is_loopback_host(pcAddr)) { return DM_TRUE; }
    af__extract_bare_host(pcAddr, aacHosts[u32HostCnt], sizeof(aacHosts[u32HostCnt]));
    if ('\0' != aacHosts[u32HostCnt][0]) {
      apcHosts[u32HostCnt] = aacHosts[u32HostCnt];
      u32HostCnt++;
    }
  }
  if ((u32HostCnt > 0u) && af_rt_any_host_is_local(apcHosts, u32HostCnt)) { return DM_TRUE; }
  if (('\0' != pstItem->acName[0]) && af_rt_local_hostname(acSelfHost, sizeof(acSelfHost))) {
    af__cp(acItemName, sizeof(acItemName), pstItem->acName);
    af__strip_dot_local(acItemName);
    af__strip_dot_local(acSelfHost);
    if (('\0' != acItemName[0]) && ('\0' != acSelfHost[0]) && af__store_ieq(acItemName, acSelfHost)) {
      return DM_TRUE;
    }
  }
  return DM_FALSE;
}

void af_cli_store_set_state(dm_in const char *pcId, dm_in const char *pcState) {
  uint32 i = 0u;
  if ((NULL == pcId) || ('\0' == pcId[0]) || (NULL == pcState) || (!g_stAfCli.bStoreMtxInit)) { return; }
  dm_mutex_lock(&g_stAfCli.stStoreMtx);
  for (i = 0u; i < g_stAfCli.u32DevCnt; i++) {
    if (0 == strcmp(g_stAfCli.astDevs[i].acId, pcId)) {
      af__cp(g_stAfCli.astDevs[i].acLastState, sizeof(g_stAfCli.astDevs[i].acLastState), pcState);
      break;
    }
  }
  dm_mutex_unlock(&g_stAfCli.stStoreMtx);
}

/* ---- 统一密钥环 Key 构造与 AF_LANE_DB / stSecretMtx 串行访问封装 ---- */

typedef enum af__sec_op { AF_SEC_OP_GET = 1, AF_SEC_OP_SET = 2, AF_SEC_OP_DEL = 3 } af__sec_op_et;
typedef struct af__sec_job {
  af__sec_op_et eOp;
  const char *pcKey;
  const char *pcVal;
  char *pcBuf;
  size_t uCap;
  int iRc;
  dm_mutex_t stMtx;
  dm_cond_t stCond;
  bool_t bDone;
} af__sec_job_st;

void af_cli_sec_key_token(dm_in const char *pcId, dm_out char *pcOut, dm_in size_t uCap) {
  if ((NULL != pcOut) && (uCap > 0u)) { (void)snprintf(pcOut, uCap, "token:%s", (NULL != pcId) ? pcId : ""); }
}

void af_cli_sec_key_password(dm_in const char *pcId, dm_out char *pcOut, dm_in size_t uCap) {
  if ((NULL != pcOut) && (uCap > 0u)) { (void)snprintf(pcOut, uCap, "password:%s", (NULL != pcId) ? pcId : ""); }
}

static int af__sec_exec_direct(dm_in af__sec_op_et eOp, dm_in const char *pcKey, dm_in const char *pcVal,
                               dm_out char *pcBuf, dm_in size_t uCap) {
  int iRc = AF_ERR_CLI_KEYRING_UNAVAIL;
  if (g_stAfCli.bSecretMtxInit) { dm_mutex_lock(&g_stAfCli.stSecretMtx); }
  if ((AF_SEC_OP_GET == eOp) && (NULL != g_stAfCli.stOps.pfSecretGet)) {
    iRc = g_stAfCli.stOps.pfSecretGet(pcKey, pcBuf, uCap);
  } else if ((AF_SEC_OP_SET == eOp) && (NULL != g_stAfCli.stOps.pfSecretSet)) {
    iRc = g_stAfCli.stOps.pfSecretSet(pcKey, pcVal);
  } else if ((AF_SEC_OP_DEL == eOp) && (NULL != g_stAfCli.stOps.pfSecretDel)) {
    iRc = g_stAfCli.stOps.pfSecretDel(pcKey);
  }
  if (g_stAfCli.bSecretMtxInit) { dm_mutex_unlock(&g_stAfCli.stSecretMtx); }
  return iRc;
}

static void af__sec_db_work(dm_io void *pvArg) {
  af__sec_job_st *pstJ = (af__sec_job_st *)pvArg;
  if (NULL == pstJ) { return; }
  pstJ->iRc = af__sec_exec_direct(pstJ->eOp, pstJ->pcKey, pstJ->pcVal, pstJ->pcBuf, pstJ->uCap);
  dm_mutex_lock(&pstJ->stMtx);
  pstJ->bDone = DM_TRUE;
  dm_cond_signal(&pstJ->stCond);
  dm_mutex_unlock(&pstJ->stMtx);
}

static int af__sec_call(dm_in af__sec_op_et eOp, dm_in const char *pcKey, dm_in const char *pcVal,
                        dm_out char *pcBuf, dm_in size_t uCap, dm_in bool_t bOnDbLane) {
  af__sec_job_st stJ;
  if ((NULL == pcKey) || ('\0' == pcKey[0])) { return AF_ERR_CLI_BAD_ARG; }
  if (bOnDbLane || (NULL == af_rt_loop()) || af_rt_is_quitting()) {
    return af__sec_exec_direct(eOp, pcKey, pcVal, pcBuf, uCap);
  }
  memset(&stJ, 0, sizeof(stJ));
  stJ.eOp = eOp; stJ.pcKey = pcKey; stJ.pcVal = pcVal; stJ.pcBuf = pcBuf; stJ.uCap = uCap;
  stJ.iRc = AF_ERR_CLI_KEYRING_UNAVAIL;
  if (0 != dm_mutex_init(&stJ.stMtx)) { return af__sec_exec_direct(eOp, pcKey, pcVal, pcBuf, uCap); }
  if (0 != dm_cond_init(&stJ.stCond)) {
    dm_mutex_destroy(&stJ.stMtx);
    return af__sec_exec_direct(eOp, pcKey, pcVal, pcBuf, uCap);
  }
  if (DM_SUCCESS == af_rt_pool_submit(AF_LANE_DB, af__sec_db_work, NULL, &stJ)) {
    dm_mutex_lock(&stJ.stMtx);
    while (!stJ.bDone) { dm_cond_wait(&stJ.stCond, &stJ.stMtx); }
    dm_mutex_unlock(&stJ.stMtx);
  } else {
    stJ.iRc = af__sec_exec_direct(eOp, pcKey, pcVal, pcBuf, uCap);
  }
  dm_cond_destroy(&stJ.stCond);
  dm_mutex_destroy(&stJ.stMtx);
  return stJ.iRc;
}

int af_cli_secret_get(dm_in const char *pcKey, dm_out char *pcBuf, dm_in size_t uCap) {
  return af__sec_call(AF_SEC_OP_GET, pcKey, NULL, pcBuf, uCap, DM_FALSE);
}
int af_cli_secret_set(dm_in const char *pcKey, dm_in const char *pcVal) {
  return af__sec_call(AF_SEC_OP_SET, pcKey, pcVal, NULL, 0u, DM_FALSE);
}
int af_cli_secret_del(dm_in const char *pcKey) {
  return af__sec_call(AF_SEC_OP_DEL, pcKey, NULL, NULL, 0u, DM_FALSE);
}

int af_cli_secret_get_token(dm_in const char *pcId, dm_out char *pcBuf, dm_in size_t uCap) {
  char acKey[AF_CLI_SEC_KEY_MAX];
  int iRc = AF_ERR_CLI_BAD_ARG;
  if ((NULL == pcId) || ('\0' == pcId[0]) || (NULL == pcBuf) || (0u == uCap)) { return AF_ERR_CLI_BAD_ARG; }
  af_cli_sec_key_token(pcId, acKey, sizeof(acKey));
  iRc = af_cli_secret_get(acKey, pcBuf, uCap);
  dm_mem_zeroize(acKey, sizeof(acKey));
  return iRc;
}

int af_cli_secret_get_token_on_db(dm_in const char *pcId, dm_out char *pcBuf, dm_in size_t uCap) {
  char acKey[AF_CLI_SEC_KEY_MAX];
  int iRc = AF_ERR_CLI_BAD_ARG;
  if ((NULL == pcId) || ('\0' == pcId[0]) || (NULL == pcBuf) || (0u == uCap)) { return AF_ERR_CLI_BAD_ARG; }
  af_cli_sec_key_token(pcId, acKey, sizeof(acKey));
  iRc = af__sec_call(AF_SEC_OP_GET, acKey, NULL, pcBuf, uCap, DM_TRUE);
  dm_mem_zeroize(acKey, sizeof(acKey));
  return iRc;
}

int af_cli_secret_set_token(dm_in const char *pcId, dm_in const char *pcVal) {
  char acKey[AF_CLI_SEC_KEY_MAX];
  int iRc = AF_ERR_CLI_BAD_ARG;
  if ((NULL == pcId) || ('\0' == pcId[0]) || (NULL == pcVal)) { return AF_ERR_CLI_BAD_ARG; }
  af_cli_sec_key_token(pcId, acKey, sizeof(acKey));
  iRc = af_cli_secret_set(acKey, pcVal);
  dm_mem_zeroize(acKey, sizeof(acKey));
  return iRc;
}

int af_cli_secret_get_pw(dm_in const char *pcId, dm_out char *pcBuf, dm_in size_t uCap) {
  char acKey[AF_CLI_SEC_KEY_MAX];
  int iRc = AF_ERR_CLI_BAD_ARG;
  if ((NULL == pcId) || ('\0' == pcId[0]) || (NULL == pcBuf) || (0u == uCap)) { return AF_ERR_CLI_BAD_ARG; }
  af_cli_sec_key_password(pcId, acKey, sizeof(acKey));
  iRc = af_cli_secret_get(acKey, pcBuf, uCap);
  dm_mem_zeroize(acKey, sizeof(acKey));
  return iRc;
}

int af_cli_secret_set_pw(dm_in const char *pcId, dm_in const char *pcVal) {
  char acKey[AF_CLI_SEC_KEY_MAX];
  int iRc = AF_ERR_CLI_BAD_ARG;
  if ((NULL == pcId) || ('\0' == pcId[0]) || (NULL == pcVal)) { return AF_ERR_CLI_BAD_ARG; }
  af_cli_sec_key_password(pcId, acKey, sizeof(acKey));
  iRc = af_cli_secret_set(acKey, pcVal);
  dm_mem_zeroize(acKey, sizeof(acKey));
  return iRc;
}

void af_cli_secret_del_dev(dm_in const char *pcId) {
  char acKey[AF_CLI_SEC_KEY_MAX];
  if ((NULL == pcId) || ('\0' == pcId[0])) { return; }
  af_cli_sec_key_token(pcId, acKey, sizeof(acKey));
  (void)af_cli_secret_del(acKey);
  af_cli_sec_key_password(pcId, acKey, sizeof(acKey));
  (void)af_cli_secret_del(acKey);
  dm_mem_zeroize(acKey, sizeof(acKey));
}

void af_cli_sess_lock(void) {
  if (g_stAfCli.bSessMtxInit) { dm_mutex_lock(&g_stAfCli.stSessMtx); }
}

void af_cli_sess_unlock(void) {
  if (g_stAfCli.bSessMtxInit) { dm_mutex_unlock(&g_stAfCli.stSessMtx); }
}

void af_cli_sess_snapshot(dm_out af_cli_sess_snap_st *pstOut) {
  if (NULL == pstOut) { return; }
  memset(pstOut, 0, sizeof(*pstOut));
  af_cli_sess_lock();
  pstOut->eState = g_stAfCli.eState;
  pstOut->u64Gen = g_stAfCli.stSess.u64Gen;
  af__cp(pstOut->acDevId, sizeof(pstOut->acDevId), g_stAfCli.stSess.acDevId);
  af__cp(pstOut->acDevName, sizeof(pstOut->acDevName), g_stAfCli.stSess.acDevName);
  af__cp(pstOut->acPeerAddr, sizeof(pstOut->acPeerAddr), g_stAfCli.stSess.acPeerAddr);
  af__cp(pstOut->acPeerFp, sizeof(pstOut->acPeerFp), g_stAfCli.stSess.acPeerFp);
  af__cp(pstOut->acHudMode, sizeof(pstOut->acHudMode), g_stAfCli.acHudMode);
  pstOut->u16HttpPort = g_stAfCli.stSess.u16HttpPort;
  pstOut->bAudioDown = g_stAfCli.stSess.bAudioDown;
  pstOut->bMicOn = g_stAfCli.stSess.bMicOn;
  pstOut->bAudioUpAvailable = g_stAfCli.stSess.bAudioUpAvailable;
  pstOut->bLoopbackGuard = g_stAfCli.stSess.bLoopbackGuard;
  pstOut->bWiredLowJitter = g_stAfCli.stSess.bWiredLowJitter;
  pstOut->bHostSuspended = g_stAfCli.stSess.bHostSuspended;
  pstOut->u32ProbeRttUs = g_stAfCli.stSess.u32ProbeRttUs;
  af_cli_sess_unlock();
}

/* ---- WebView 反向事件推送与 HUD 同步（零阻塞、线程安全） ---- */

void af_cli_eval_js(dm_in const char *pcTarget, dm_in const char *pcFn, dm_in const char *pcArg) {
  size_t uCap = 0u; char *pcBuf = NULL;
  if ((NULL == g_stAfCli.stOps.pfUiEvalJs) || (NULL == pcFn) || (NULL == pcArg)) { return; }
  uCap = (strlen(pcFn) * 2u) + strlen(pcArg) + 16u;
  pcBuf = (char *)dm_malloc_tag(uCap, AF_TAG_CLIENT_CORE);
  if (NULL == pcBuf) { return; }
  (void)snprintf(pcBuf, uCap, "%s&&%s(%s);", pcFn, pcFn, pcArg);
  g_stAfCli.stOps.pfUiEvalJs(pcTarget, pcBuf); dm_free_tag(pcBuf);
}

void af_cli_cards_push_hud_banner(dm_in const char *pcText, dm_in uint32 u32Ms) {
  yyjson_mut_doc *pstD = yyjson_mut_doc_new(af_json_alc()); char *pcS = NULL, *pcA = NULL;
  if ((NULL == g_stAfCli.stOps.pfUiEvalJs) || (NULL == pstD)) { if (NULL != pstD) { yyjson_mut_doc_free(pstD); } return; }
  yyjson_mut_doc_set_root(pstD, yyjson_mut_str(pstD, (NULL != pcText) ? pcText : ""));
  pcS = af_json_write_mut(pstD, NULL); yyjson_mut_doc_free(pstD);
  if (NULL == pcS) { return; }
  pcA = (char *)dm_malloc_tag(strlen(pcS) + 32u, AF_TAG_CLIENT_CORE);
  if (NULL != pcA) { (void)snprintf(pcA, strlen(pcS) + 32u, "%s,%u", pcS, (unsigned)u32Ms); af_cli_eval_js("hud", "window.__afarHudBanner", pcA); dm_free_tag(pcA); }
  af_json_free_str(pcS);
}

void af_cli_cards_push_direct_ended(dm_in const char *pcId, dm_in af_cli_end_reason_et eReason, dm_in const char *pcMsg) {
  yyjson_mut_doc *pstD = yyjson_mut_doc_new(af_json_alc()); yyjson_mut_val *pstR = NULL; char *pcJ = NULL;
  if ((NULL == g_stAfCli.stOps.pfUiEvalJs) || (NULL == pstD)) { if (NULL != pstD) { yyjson_mut_doc_free(pstD); } return; }
  pstR = yyjson_mut_obj(pstD); yyjson_mut_doc_set_root(pstD, pstR);
  (void)yyjson_mut_obj_add_str(pstD, pstR, "id", (NULL != pcId) ? pcId : ""); (void)yyjson_mut_obj_add_int(pstD, pstR, "reason", (int)eReason);
  if ((NULL != pcMsg) && ('\0' != pcMsg[0])) { (void)yyjson_mut_obj_add_str(pstD, pstR, "message", pcMsg); }
  pcJ = af_json_write_mut(pstD, NULL); yyjson_mut_doc_free(pstD);
  if (NULL != pcJ) { af_cli_eval_js("console", "window.__afarDirectEnded", pcJ); af_json_free_str(pcJ); }
}

void af_cli_cards_push_direct_minimized(dm_in const char *pcId) {
  yyjson_mut_doc *pstD = yyjson_mut_doc_new(af_json_alc()); yyjson_mut_val *pstR = NULL; char *pcJ = NULL;
  if ((NULL == g_stAfCli.stOps.pfUiEvalJs) || (NULL == pstD)) { if (NULL != pstD) { yyjson_mut_doc_free(pstD); } return; }
  pstR = yyjson_mut_obj(pstD); yyjson_mut_doc_set_root(pstD, pstR); (void)yyjson_mut_obj_add_str(pstD, pstR, "id", (NULL != pcId) ? pcId : "");
  pcJ = af_json_write_mut(pstD, NULL); yyjson_mut_doc_free(pstD);
  if (NULL != pcJ) { af_cli_eval_js("console", "window.__afarDirectMinimized", pcJ); af_json_free_str(pcJ); }
}

void af_client_on_battery_changed(dm_in bool_t bHasBat, dm_in int32 i32Pct, dm_in bool_t bCharging) {
  int32 i32C = bHasBat ? ((i32Pct < 0) ? 0 : ((i32Pct > 100) ? 100 : i32Pct)) : -1;
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_lock(&g_stAfCli.stStoreMtx); }
  g_stAfCli.stCaps.bHasBattery = bHasBat ? DM_TRUE : DM_FALSE; g_stAfCli.stCaps.i32BatteryPct = i32C;
  g_stAfCli.stCaps.bBatteryCharging = (bHasBat && bCharging) ? DM_TRUE : DM_FALSE;
  if (g_stAfCli.bStoreMtxInit) { dm_mutex_unlock(&g_stAfCli.stStoreMtx); }
  af_cli_direct_req_hud_sync();
}
