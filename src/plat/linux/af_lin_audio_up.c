/**
 ******************************************************************************
 * @file    af_lin_audio_up.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux PipeWire 原生虚拟麦克风（support.null-audio-sink + 显式 link-factory + 无锁 SPSC）。
 ******************************************************************************
 */

#define DM_LOG_MOD "lin_mic"

#include "af_lin_int.h"

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/pod/builder.h>

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AF_LIN_MIC_RATE_HZ   48000u
#define AF_LIN_MIC_OUT_CH    2u
#define AF_LIN_MIC_QUANTUM   960u
#define AF_LIN_MIC_RING_CAP  16384u
#define AF_LIN_MIC_RING_MASK (AF_LIN_MIC_RING_CAP - 1u)
#define AF_LIN_MIC_WAIT_SEC  2

typedef struct af__lin_mic_ctx
{
  struct pw_thread_loop *pstLoop;
  struct pw_context *pstCtx;
  struct pw_core *pstCore;
  struct pw_registry *pstReg;
  struct pw_proxy *pstVirtNode;
  struct pw_stream *pstStream;
  struct pw_proxy *apstLinks[2];
  struct spa_hook stCoreHook;
  struct spa_hook stRegHook;
  struct spa_hook stNodeHook;
  struct spa_hook stStreamHook;
  uint32 u32VirtNodeId;
  uint32 u32FeedNodeId;
  uint32 u32VirtInFl;
  uint32 u32VirtInFr;
  uint32 u32FeedOutFl;
  uint32 u32FeedOutFr;
  int iSyncSeq;
  bool_t bSyncDone;
  bool_t bNodeBound;
  bool_t bNodeErr;
  _Atomic bool_t bStopping;
  _Atomic uint32 u32ProcCount;
  _Atomic uint64 u64Underruns;
  _Atomic uint64 u64ErrCnt;
  _Atomic uint64 u64WarnNs;
} af__lin_mic_ctx_st;

static pthread_mutex_t g_stMicMtx = PTHREAD_MUTEX_INITIALIZER;
static af__lin_mic_ctx_st *g_pstMic = NULL;

static int16 g_ai16MicRing[AF_LIN_MIC_RING_CAP * AF_LIN_MIC_OUT_CH];
static _Atomic uint32 g_u32MicWr = 0u;
static _Atomic uint32 g_u32MicRd = 0u;
static _Atomic uint8 g_u8MicInCh = 1u;
static _Atomic bool_t g_bMicOpen = DM_FALSE;
static _Atomic uint64 g_u64MicWrites = 0ULL;
static _Atomic uint64 g_u64MicDropFrames = 0ULL;
static _Atomic uint64 g_u64MicDropWarnNs = 0ULL;

bool_t af_plat_mic_name_is_virtual(dm_in const char *pcName)
{
  static const char *const k_apcMatch[] = {
      "afar wireless microphone",
      AF_LIN_VIRT_MIC_NODE,
      "afar-virtual-mic",
      "afar virtual mic",
  };
  size_t i = 0u;

  if ((NULL == pcName) || ('\0' == pcName[0])) { return DM_FALSE; }
  for (i = 0u; i < (sizeof(k_apcMatch) / sizeof(k_apcMatch[0])); i++)
  {
    if (NULL != af_lin_strcasestr(pcName, k_apcMatch[i])) { return DM_TRUE; }
  }
  return DM_FALSE;
}

bool_t af_plat_mic_available(void)
{
  struct pw_main_loop *pstLoop = NULL;
  struct pw_context *pstCtx = NULL;
  struct pw_core *pstCore = NULL;
  bool_t bOk = DM_FALSE;

  af_lin_pw_init_once();
  pstLoop = pw_main_loop_new(NULL);
  if (NULL == pstLoop) { return DM_FALSE; }
  pstCtx = pw_context_new(pw_main_loop_get_loop(pstLoop), NULL, 0);
  if (NULL != pstCtx)
  {
    pstCore = pw_context_connect(pstCtx, NULL, 0);
    if (NULL != pstCore)
    {
      bOk = DM_TRUE;
      (void)pw_core_disconnect(pstCore);
    }
    pw_context_destroy(pstCtx);
  }
  pw_main_loop_destroy(pstLoop);
  return bOk;
}

static uint32 af__mic_ring_pop(dm_out int16 *pi16Out, dm_in uint32 u32WantFrames)
{
  uint32 u32Rd = atomic_load_explicit(&g_u32MicRd, memory_order_relaxed);
  uint32 u32Wr = atomic_load_explicit(&g_u32MicWr, memory_order_acquire);
  uint32 u32Avail = u32Wr - u32Rd;
  uint32 u32Take = (u32WantFrames < u32Avail) ? u32WantFrames : u32Avail;
  uint32 u32Idx = u32Rd & AF_LIN_MIC_RING_MASK;
  uint32 u32First = AF_LIN_MIC_RING_CAP - u32Idx;

  if (u32Take > 0u)
  {
    if (u32First > u32Take) { u32First = u32Take; }
    memcpy(pi16Out, g_ai16MicRing + ((size_t)u32Idx * AF_LIN_MIC_OUT_CH),
           (size_t)u32First * AF_LIN_MIC_OUT_CH * sizeof(int16));
    if (u32Take > u32First)
    {
      memcpy(pi16Out + ((size_t)u32First * AF_LIN_MIC_OUT_CH), g_ai16MicRing,
             (size_t)(u32Take - u32First) * AF_LIN_MIC_OUT_CH * sizeof(int16));
    }
    atomic_store_explicit(&g_u32MicRd, u32Rd + u32Take, memory_order_release);
  }
  if (u32Take < u32WantFrames)
  {
    memset(pi16Out + ((size_t)u32Take * AF_LIN_MIC_OUT_CH), 0,
           (size_t)(u32WantFrames - u32Take) * AF_LIN_MIC_OUT_CH * sizeof(int16));
  }
  return u32Take;
}

static void af__mic_on_process(void *pvData)
{
  af__lin_mic_ctx_st *pstM = (af__lin_mic_ctx_st *)pvData;
  struct pw_buffer *pstBuf = NULL;
  struct spa_data *pstD = NULL;
  uint32 u32Stride = AF_LIN_MIC_OUT_CH * (uint32)sizeof(int16);
  uint32 u32MaxFrames = 0u;
  uint32 u32Want = AF_LIN_MIC_QUANTUM;

  if ((NULL == pstM) || (NULL == pstM->pstStream) || atomic_load(&pstM->bStopping)) { return; }
  pstBuf = pw_stream_dequeue_buffer(pstM->pstStream);
  if (NULL == pstBuf) { return; }
  pstD = &pstBuf->buffer->datas[0];
  if (NULL != pstD->data)
  {
    u32MaxFrames = pstD->maxsize / u32Stride;
    if (pstBuf->requested > 0u) { u32Want = (uint32)pstBuf->requested; }
    if (u32Want > u32MaxFrames) { u32Want = u32MaxFrames; }
    if (u32Want > 0u)
    {
      uint32 u32Got = af__mic_ring_pop((int16 *)pstD->data, u32Want);
      if (u32Got < u32Want) { af_diag_inc(&pstM->u64Underruns); }
      pstD->chunk->offset = 0u;
      pstD->chunk->stride = (int32)u32Stride;
      pstD->chunk->size = u32Want * u32Stride;
      (void)atomic_fetch_add_explicit(&pstM->u32ProcCount, 1u, memory_order_relaxed);
    }
  }
  (void)pw_stream_queue_buffer(pstM->pstStream, pstBuf);
}

static void af__mic_on_stream_state(void *pvData, enum pw_stream_state eOld,
                                    enum pw_stream_state eState, const char *pcErr)
{
  af__lin_mic_ctx_st *pstM = (af__lin_mic_ctx_st *)pvData;
  (void)eOld;
  if (NULL == pstM) { return; }
  if (NULL != pstM->pstStream)
  {
    uint32 u32Id = pw_stream_get_node_id(pstM->pstStream);
    if ((PW_ID_ANY != u32Id) && (0u != u32Id)) { pstM->u32FeedNodeId = u32Id; }
  }
  if (PW_STREAM_STATE_ERROR == eState)
  {
    pstM->bNodeErr = DM_TRUE;
    af_diag_inc(&pstM->u64ErrCnt);
    if (af_diag_warn_allow(&pstM->u64WarnNs, AF_DIAG_WARN_WIN_NS))
    {
      DM_LOG_WARN("PipeWire virtual mic stream error: %s", (NULL != pcErr) ? pcErr : "unknown");
    }
  }
  pw_thread_loop_signal(pstM->pstLoop, false);
}

static void af__mic_on_core_done(void *pvData, uint32_t u32Id, int iSeq)
{
  af__lin_mic_ctx_st *pstM = (af__lin_mic_ctx_st *)pvData;
  if ((NULL != pstM) && (PW_ID_CORE == u32Id) && (iSeq == pstM->iSyncSeq))
  {
    pstM->bSyncDone = DM_TRUE;
    pw_thread_loop_signal(pstM->pstLoop, false);
  }
}

static void af__mic_on_core_error(void *pvData, uint32_t u32Id, int iSeq, int iRes,
                                  const char *pcMsg)
{
  af__lin_mic_ctx_st *pstM = (af__lin_mic_ctx_st *)pvData;
  (void)iSeq;
  if (NULL != pstM)
  {
    pstM->bNodeErr = DM_TRUE;
    af_diag_inc(&pstM->u64ErrCnt);
    if (af_diag_warn_allow(&pstM->u64WarnNs, AF_DIAG_WARN_WIN_NS))
    {
      DM_LOG_WARN("PipeWire virtual mic core error id=%u res=%d msg=%s", (unsigned)u32Id, iRes,
                  (NULL != pcMsg) ? pcMsg : "unknown");
    }
    pw_thread_loop_signal(pstM->pstLoop, false);
  }
}

static void af__mic_on_node_bound(void *pvData, uint32_t u32GlobalId)
{
  af__lin_mic_ctx_st *pstM = (af__lin_mic_ctx_st *)pvData;
  if (NULL != pstM)
  {
    pstM->u32VirtNodeId = u32GlobalId;
    pstM->bNodeBound = DM_TRUE;
    pw_thread_loop_signal(pstM->pstLoop, false);
  }
}

static void af__mic_on_node_error(void *pvData, int iSeq, int iRes, const char *pcMsg)
{
  af__lin_mic_ctx_st *pstM = (af__lin_mic_ctx_st *)pvData;
  (void)iSeq;
  if (NULL != pstM)
  {
    pstM->bNodeErr = DM_TRUE;
    af_diag_inc(&pstM->u64ErrCnt);
    if (af_diag_warn_allow(&pstM->u64WarnNs, AF_DIAG_WARN_WIN_NS))
    {
      DM_LOG_WARN("PipeWire virtual mic node error res=%d msg=%s", iRes,
                  (NULL != pcMsg) ? pcMsg : "unknown");
    }
    pw_thread_loop_signal(pstM->pstLoop, false);
  }
}

static bool_t af__mic_ports_ready(dm_in const af__lin_mic_ctx_st *pstM)
{
  return ((0u != pstM->u32VirtInFl) && (0u != pstM->u32VirtInFr) &&
          (0u != pstM->u32FeedOutFl) && (0u != pstM->u32FeedOutFr))
             ? DM_TRUE
             : DM_FALSE;
}

static void af__mic_on_reg_global(void *pvData, uint32_t u32Id, uint32_t u32Perm,
                                  const char *pcType, uint32_t u32Ver,
                                  const struct spa_dict *pstProps)
{
  af__lin_mic_ctx_st *pstM = (af__lin_mic_ctx_st *)pvData;
  const char *pcNodeId = NULL;
  const char *pcDir = NULL;
  const char *pcCh = NULL;
  uint32 u32Nid = 0u;

  (void)u32Perm; (void)u32Ver;
  if ((NULL == pstM) || (NULL == pcType) || (NULL == pstProps) ||
      (0 != strcmp(pcType, PW_TYPE_INTERFACE_Port)))
  {
    return;
  }
  pcNodeId = spa_dict_lookup(pstProps, PW_KEY_NODE_ID);
  pcDir = spa_dict_lookup(pstProps, PW_KEY_PORT_DIRECTION);
  pcCh = spa_dict_lookup(pstProps, PW_KEY_AUDIO_CHANNEL);
  if ((NULL == pcNodeId) || (NULL == pcDir) || (NULL == pcCh)) { return; }
  u32Nid = (uint32)strtoul(pcNodeId, NULL, 10);
  if ((0u != pstM->u32VirtNodeId) && (u32Nid == pstM->u32VirtNodeId) && (0 == strcmp(pcDir, "in")))
  {
    if (0 == strcmp(pcCh, "FL")) { pstM->u32VirtInFl = u32Id; }
    else if (0 == strcmp(pcCh, "FR")) { pstM->u32VirtInFr = u32Id; }
  }
  else if ((0u != pstM->u32FeedNodeId) && (u32Nid == pstM->u32FeedNodeId) &&
           (0 == strcmp(pcDir, "out")))
  {
    if (0 == strcmp(pcCh, "FL")) { pstM->u32FeedOutFl = u32Id; }
    else if (0 == strcmp(pcCh, "FR")) { pstM->u32FeedOutFr = u32Id; }
  }
  if (af__mic_ports_ready(pstM)) { pw_thread_loop_signal(pstM->pstLoop, false); }
}

static const struct pw_stream_events g_stMicStreamEv = {
    PW_VERSION_STREAM_EVENTS, .state_changed = af__mic_on_stream_state, .process = af__mic_on_process};
static const struct pw_core_events g_stMicCoreEv = {
    PW_VERSION_CORE_EVENTS, .done = af__mic_on_core_done, .error = af__mic_on_core_error};
static const struct pw_proxy_events g_stMicNodeEv = {
    PW_VERSION_PROXY_EVENTS, .bound = af__mic_on_node_bound, .error = af__mic_on_node_error};
static const struct pw_registry_events g_stMicRegEv = {
    PW_VERSION_REGISTRY_EVENTS, .global = af__mic_on_reg_global};

static void af__mic_sync_locked(dm_io af__lin_mic_ctx_st *pstM)
{
  if ((NULL == pstM) || (NULL == pstM->pstCore)) { return; }
  pstM->bSyncDone = DM_FALSE;
  pstM->iSyncSeq = pw_core_sync(pstM->pstCore, PW_ID_CORE, 0);
  while ((!pstM->bSyncDone) && (!pstM->bNodeErr))
  {
    if (0 != pw_thread_loop_timed_wait(pstM->pstLoop, AF_LIN_MIC_WAIT_SEC)) { break; }
  }
}

static void af__mic_destroy_ctx(dm_io af__lin_mic_ctx_st *pstM)
{
  uint32 i = 0u;

  if (NULL == pstM) { return; }
  atomic_store(&pstM->bStopping, DM_TRUE);
  if (NULL != pstM->pstLoop)
  {
    pw_thread_loop_lock(pstM->pstLoop);
    for (i = 0u; i < 2u; i++)
    {
      if (NULL != pstM->apstLinks[i])
      {
        pw_proxy_destroy(pstM->apstLinks[i]);
        pstM->apstLinks[i] = NULL;
      }
    }
    if (NULL != pstM->pstStream)
    {
      (void)pw_stream_disconnect(pstM->pstStream);
      spa_hook_remove(&pstM->stStreamHook);
      pw_stream_destroy(pstM->pstStream);
      pstM->pstStream = NULL;
    }
    if (NULL != pstM->pstVirtNode)
    {
      spa_hook_remove(&pstM->stNodeHook);
      pw_proxy_destroy(pstM->pstVirtNode);
      pstM->pstVirtNode = NULL;
      af__mic_sync_locked(pstM);
    }
    if (NULL != pstM->pstReg)
    {
      spa_hook_remove(&pstM->stRegHook);
      pw_proxy_destroy((struct pw_proxy *)pstM->pstReg);
      pstM->pstReg = NULL;
    }
    if (NULL != pstM->pstCore)
    {
      spa_hook_remove(&pstM->stCoreHook);
      (void)pw_core_disconnect(pstM->pstCore);
      pstM->pstCore = NULL;
    }
    if (NULL != pstM->pstCtx) { pw_context_destroy(pstM->pstCtx); pstM->pstCtx = NULL; }
    pw_thread_loop_unlock(pstM->pstLoop);
    pw_thread_loop_stop(pstM->pstLoop);
    pw_thread_loop_destroy(pstM->pstLoop);
    pstM->pstLoop = NULL;
  }
  dm_free_tag(pstM);
}

static int af__mic_create_virt_node_locked(dm_io af__lin_mic_ctx_st *pstM)
{
  struct pw_properties *pstProps = pw_properties_new(
      "factory.name", "support.null-audio-sink",
      PW_KEY_NODE_NAME, AF_LIN_VIRT_MIC_NODE,
      PW_KEY_NODE_DESCRIPTION, "Afar Wireless Microphone",
      PW_KEY_MEDIA_CLASS, "Audio/Source/Virtual",
      "audio.channels", "2",
      "audio.position", "FL,FR",
      "audio.rate", "48000",
      "monitor.passthrough", "true",
      "object.linger", "false",
      PW_KEY_APP_NAME, "Afar",
      PW_KEY_APP_ID, AF_LIN_APP_ID,
      NULL);

  if (NULL == pstProps) { return DM_ALLOC; }
  pstM->pstVirtNode = (struct pw_proxy *)pw_core_create_object(
      pstM->pstCore, "adapter", PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, &pstProps->dict, 0);
  pw_properties_free(pstProps);
  if (NULL == pstM->pstVirtNode) { return DM_FAILD; }
  pw_proxy_add_listener(pstM->pstVirtNode, &pstM->stNodeHook, &g_stMicNodeEv, pstM);
  af__mic_sync_locked(pstM);
  return (pstM->bNodeBound && (!pstM->bNodeErr)) ? DM_SUCCESS : DM_FAILD;
}

static int af__mic_create_link_locked(dm_io af__lin_mic_ctx_st *pstM, dm_in uint32 u32OutPort,
                                      dm_in uint32 u32InPort, dm_out struct pw_proxy **ppOut)
{
  char acOutN[24];
  char acOutP[24];
  char acInN[24];
  char acInP[24];
  struct pw_properties *pstP = NULL;

  snprintf(acOutN, sizeof(acOutN), "%u", (unsigned)pstM->u32FeedNodeId);
  snprintf(acOutP, sizeof(acOutP), "%u", (unsigned)u32OutPort);
  snprintf(acInN, sizeof(acInN), "%u", (unsigned)pstM->u32VirtNodeId);
  snprintf(acInP, sizeof(acInP), "%u", (unsigned)u32InPort);
  pstP = pw_properties_new(
      PW_KEY_LINK_OUTPUT_NODE, acOutN,
      PW_KEY_LINK_OUTPUT_PORT, acOutP,
      PW_KEY_LINK_INPUT_NODE, acInN,
      PW_KEY_LINK_INPUT_PORT, acInP,
      PW_KEY_OBJECT_LINGER, "false",
      NULL);
  if (NULL == pstP) { return DM_ALLOC; }
  *ppOut = (struct pw_proxy *)pw_core_create_object(
      pstM->pstCore, "link-factory", PW_TYPE_INTERFACE_Link, PW_VERSION_LINK, &pstP->dict, 0);
  pw_properties_free(pstP);
  return (NULL != *ppOut) ? DM_SUCCESS : DM_FAILD;
}

static int af__mic_connect_feed_locked(dm_io af__lin_mic_ctx_st *pstM)
{
  uint8 au8Pod[1024];
  struct spa_pod_builder stB = SPA_POD_BUILDER_INIT(au8Pod, sizeof(au8Pod));
  struct spa_audio_info_raw stInfo;
  const struct spa_pod *apParams[1];
  struct pw_properties *pstProps = pw_properties_new(
      PW_KEY_MEDIA_TYPE, "Audio",
      PW_KEY_MEDIA_ROLE, "Communication",
      PW_KEY_NODE_NAME, "afar_virtual_mic_feed",
      PW_KEY_NODE_DESCRIPTION, "Afar Wireless Microphone Feed",
      PW_KEY_APP_NAME, "Afar",
      PW_KEY_APP_ID, AF_LIN_APP_ID,
      PW_KEY_NODE_AUTOCONNECT, "false",
      PW_KEY_NODE_DONT_RECONNECT, "true",
      PW_KEY_NODE_LATENCY, "960/48000",
      NULL);

  if (NULL == pstProps) { return DM_ALLOC; }
  pstM->pstStream = pw_stream_new(pstM->pstCore, "Afar Wireless Microphone Feed", pstProps);
  if (NULL == pstM->pstStream) { return DM_FAILD; }
  pw_stream_add_listener(pstM->pstStream, &pstM->stStreamHook, &g_stMicStreamEv, pstM);
  memset(&stInfo, 0, sizeof(stInfo));
  stInfo.format = SPA_AUDIO_FORMAT_S16_LE;
  stInfo.rate = AF_LIN_MIC_RATE_HZ;
  stInfo.channels = AF_LIN_MIC_OUT_CH;
  stInfo.position[0] = SPA_AUDIO_CHANNEL_FL;
  stInfo.position[1] = SPA_AUDIO_CHANNEL_FR;
  apParams[0] = spa_format_audio_raw_build(&stB, SPA_PARAM_EnumFormat, &stInfo);
  if (0 != pw_stream_connect(pstM->pstStream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
                             PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS,
                             apParams, 1u))
  {
    return DM_FAILD;
  }
  af__mic_sync_locked(pstM);
  if (0u == pstM->u32FeedNodeId)
  {
    uint32 u32Id = pw_stream_get_node_id(pstM->pstStream);
    if (PW_ID_ANY != u32Id) { pstM->u32FeedNodeId = u32Id; }
  }
  pstM->pstReg = pw_core_get_registry(pstM->pstCore, PW_VERSION_REGISTRY, 0);
  if (NULL == pstM->pstReg) { return DM_FAILD; }
  pw_registry_add_listener(pstM->pstReg, &pstM->stRegHook, &g_stMicRegEv, pstM);
  af__mic_sync_locked(pstM);
  while ((!af__mic_ports_ready(pstM)) && (!pstM->bNodeErr))
  {
    if (0 != pw_thread_loop_timed_wait(pstM->pstLoop, AF_LIN_MIC_WAIT_SEC)) { break; }
  }
  if (!af__mic_ports_ready(pstM)) { return DM_FAILD; }
  if ((DM_SUCCESS != af__mic_create_link_locked(pstM, pstM->u32FeedOutFl, pstM->u32VirtInFl,
                                                &pstM->apstLinks[0])) ||
      (DM_SUCCESS != af__mic_create_link_locked(pstM, pstM->u32FeedOutFr, pstM->u32VirtInFr,
                                                &pstM->apstLinks[1])))
  {
    return DM_FAILD;
  }
  af__mic_sync_locked(pstM);
  return DM_SUCCESS;
}

int af_plat_mic_open(dm_in uint32 u32SampleRate, dm_in uint8 u8Channels)
{
  af__lin_mic_ctx_st *pstM = NULL;
  int iRc = DM_FAILD;

  if ((AF_LIN_MIC_RATE_HZ != u32SampleRate) || ((1u != u8Channels) && (2u != u8Channels)))
  {
    return DM_INVALID;
  }
  af_lin_pw_init_once();
  (void)pthread_mutex_lock(&g_stMicMtx);
  if (NULL != g_pstMic) { (void)pthread_mutex_unlock(&g_stMicMtx); return AF_ERR_AUDIO_BUSY; }
  pstM = (af__lin_mic_ctx_st *)dm_calloc_tag(1u, sizeof(*pstM), AF_TAG_AUDIO);
  if (NULL == pstM) { (void)pthread_mutex_unlock(&g_stMicMtx); return DM_ALLOC; }
  atomic_init(&pstM->bStopping, DM_FALSE);
  atomic_init(&pstM->u32ProcCount, 0u);
  pstM->pstLoop = pw_thread_loop_new("af-pw-aud-up", NULL);
  if ((NULL == pstM->pstLoop) || (0 != pw_thread_loop_start(pstM->pstLoop)))
  {
    af__mic_destroy_ctx(pstM);
    (void)pthread_mutex_unlock(&g_stMicMtx);
    return DM_FAILD;
  }
  pw_thread_loop_lock(pstM->pstLoop);
  pstM->pstCtx = pw_context_new(pw_thread_loop_get_loop(pstM->pstLoop), NULL, 0);
  if (NULL != pstM->pstCtx) { pstM->pstCore = pw_context_connect(pstM->pstCtx, NULL, 0); }
  if (NULL == pstM->pstCore)
  {
    pw_thread_loop_unlock(pstM->pstLoop);
    af__mic_destroy_ctx(pstM);
    (void)pthread_mutex_unlock(&g_stMicMtx);
    return AF_ERR_AUDIO_NO_DEV;
  }
  pw_core_add_listener(pstM->pstCore, &pstM->stCoreHook, &g_stMicCoreEv, pstM);
  atomic_store_explicit(&g_u32MicWr, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_u32MicRd, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_u8MicInCh, u8Channels, memory_order_relaxed);
  atomic_store_explicit(&g_u64MicWrites, 0ULL, memory_order_relaxed);
  atomic_store_explicit(&g_u64MicDropFrames, 0ULL, memory_order_relaxed);
  atomic_store_explicit(&g_u64MicDropWarnNs, 0ULL, memory_order_relaxed);
  iRc = af__mic_create_virt_node_locked(pstM);
  if (DM_SUCCESS == iRc) { iRc = af__mic_connect_feed_locked(pstM); }
  pw_thread_loop_unlock(pstM->pstLoop);
  if (DM_SUCCESS != iRc)
  {
    DM_LOG_WARN("PipeWire virtual mic open failed rc=%d", iRc);
    af__mic_destroy_ctx(pstM);
    (void)pthread_mutex_unlock(&g_stMicMtx);
    return iRc;
  }
  {
    uint32 u32VirtId = pstM->u32VirtNodeId;
    uint32 u32FeedId = pstM->u32FeedNodeId;
    g_pstMic = pstM;
    atomic_store_explicit(&g_bMicOpen, DM_TRUE, memory_order_release);
    (void)pthread_mutex_unlock(&g_stMicMtx);
    DM_LOG_INFO("PipeWire virtual mic opened: '%s' id=%u feed=%u in=%uch out=2ch/48kHz",
                AF_LIN_VIRT_MIC_NODE, (unsigned)u32VirtId, (unsigned)u32FeedId,
                (unsigned)u8Channels);
  }
  return DM_SUCCESS;
}

int af_plat_mic_write(dm_in const int16 *pi16Pcm, dm_in uint32 u32Frames)
{
  uint32 u32Wr = 0u;
  uint32 u32Rd = 0u;
  uint32 u32Space = 0u;
  uint32 u32Write = 0u;
  uint8 u8InCh = 1u;
  uint32 i = 0u;

  if ((NULL == pi16Pcm) || (0u == u32Frames)) { return DM_INVALID; }
  if (!atomic_load_explicit(&g_bMicOpen, memory_order_acquire)) { return AF_ERR_AUDIO_NO_DEV; }
  u32Wr = atomic_load_explicit(&g_u32MicWr, memory_order_relaxed);
  u32Rd = atomic_load_explicit(&g_u32MicRd, memory_order_acquire);
  u32Space = AF_LIN_MIC_RING_CAP - (u32Wr - u32Rd);
  u32Write = (u32Frames < u32Space) ? u32Frames : u32Space;
  u8InCh = atomic_load_explicit(&g_u8MicInCh, memory_order_relaxed);

  af_diag_inc(&g_u64MicWrites);
  if (u32Write < u32Frames)
  {
    (void)atomic_fetch_add_explicit(&g_u64MicDropFrames, (uint64)(u32Frames - u32Write),
                                    memory_order_relaxed);
    if (af_diag_warn_allow(&g_u64MicDropWarnNs, AF_DIAG_SLOW_WARN_WIN_NS))
    {
      DM_LOG_WARN("PipeWire virtual mic ring overrun (drop_frames=%llu)",
                  (unsigned long long)af_diag_load(&g_u64MicDropFrames));
    }
  }
  if (0u == u32Write) { return DM_SUCCESS; }
  if (2u == u8InCh)
  {
    uint32 u32Idx = u32Wr & AF_LIN_MIC_RING_MASK;
    uint32 u32First = AF_LIN_MIC_RING_CAP - u32Idx;
    if (u32First > u32Write) { u32First = u32Write; }
    memcpy(g_ai16MicRing + ((size_t)u32Idx * AF_LIN_MIC_OUT_CH), pi16Pcm,
           (size_t)u32First * AF_LIN_MIC_OUT_CH * sizeof(int16));
    if (u32Write > u32First)
    {
      memcpy(g_ai16MicRing, pi16Pcm + ((size_t)u32First * AF_LIN_MIC_OUT_CH),
             (size_t)(u32Write - u32First) * AF_LIN_MIC_OUT_CH * sizeof(int16));
    }
  }
  else
  {
    for (i = 0u; i < u32Write; i++)
    {
      uint32 u32Slot = (u32Wr + i) & AF_LIN_MIC_RING_MASK;
      int16 i16S = pi16Pcm[i];
      g_ai16MicRing[u32Slot * 2u] = i16S;
      g_ai16MicRing[(u32Slot * 2u) + 1u] = i16S;
    }
  }
  atomic_store_explicit(&g_u32MicWr, u32Wr + u32Write, memory_order_release);
  return DM_SUCCESS;
}

void af_plat_mic_close(void)
{
  af__lin_mic_ctx_st *pstM = NULL;

  atomic_store_explicit(&g_bMicOpen, DM_FALSE, memory_order_release);
  (void)pthread_mutex_lock(&g_stMicMtx);
  pstM = g_pstMic;
  g_pstMic = NULL;
  (void)pthread_mutex_unlock(&g_stMicMtx);
  if (NULL != pstM)
  {
    uint32 u32Procs = atomic_load_explicit(&pstM->u32ProcCount, memory_order_relaxed);
    uint64 u64Underrun = af_diag_load(&pstM->u64Underruns);
    uint64 u64Err = af_diag_load(&pstM->u64ErrCnt);
    af__mic_destroy_ctx(pstM);
    DM_LOG_INFO("PipeWire virtual mic closed: procs=%u writes=%llu drop_frames=%llu underrun=%llu "
                "err=%llu",
                (unsigned)u32Procs, (unsigned long long)af_diag_load(&g_u64MicWrites),
                (unsigned long long)af_diag_load(&g_u64MicDropFrames),
                (unsigned long long)u64Underrun, (unsigned long long)u64Err);
  }
  atomic_store_explicit(&g_u32MicWr, 0u, memory_order_release);
  atomic_store_explicit(&g_u32MicRd, 0u, memory_order_release);
}

uint32 af_lin_mic_ring_avail_for_test(void)
{
  uint32 u32Wr = atomic_load_explicit(&g_u32MicWr, memory_order_acquire);
  uint32 u32Rd = atomic_load_explicit(&g_u32MicRd, memory_order_acquire);
  return u32Wr - u32Rd;
}
