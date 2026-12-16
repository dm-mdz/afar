/**
 ******************************************************************************
 * @file    af_lin_audio.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux PipeWire 下行系统音频采集、虚拟麦回环屏蔽与热插拔监听实现。
 ******************************************************************************
 */

#define DM_LOG_MOD "lin_audio"

#include "af_lin_int.h"
#include <dm/diag.h>

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/pod/builder.h>

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define AF_LIN_AUD_RATE        48000u
#define AF_LIN_AUD_CH          2u
#define AF_LIN_AUD_MAX_FRAME   960u
#define AF_LIN_AUD_PEAK_THRESH 8
#define AF_LIN_AUD_SINKS_MAX   64u
#define AF_LIN_AUD_PROBE_MS    800u

static pthread_once_t g_stPwInitOnce = PTHREAD_ONCE_INIT;
static void af__lin_pw_init_cb(void) { pw_init(NULL, NULL); }
void af_lin_pw_init_once(void) { (void)pthread_once(&g_stPwInitOnce, af__lin_pw_init_cb); }

static bool_t af__lin_aud_is_excluded_props(dm_in const struct spa_dict *pstProps)
{
  const char *pcVal = NULL;

  if (NULL == pstProps) { return DM_FALSE; }
  pcVal = spa_dict_lookup(pstProps, PW_KEY_APP_ID);
  if ((NULL != pcVal) && (0 == strcmp(pcVal, AF_LIN_APP_ID))) { return DM_TRUE; }
  pcVal = spa_dict_lookup(pstProps, PW_KEY_NODE_NAME);
  if ((NULL != pcVal) && af_plat_mic_name_is_virtual(pcVal)) { return DM_TRUE; }
  pcVal = spa_dict_lookup(pstProps, PW_KEY_NODE_DESCRIPTION);
  return ((NULL != pcVal) && af_plat_mic_name_is_virtual(pcVal)) ? DM_TRUE : DM_FALSE;
}

static bool_t af__lin_aud_is_sink_props(dm_in const struct spa_dict *pstProps)
{
  const char *pcClass = (NULL != pstProps) ? spa_dict_lookup(pstProps, PW_KEY_MEDIA_CLASS) : NULL;

  if ((NULL == pcClass) || (0 != strcmp(pcClass, "Audio/Sink"))) { return DM_FALSE; }
  return af__lin_aud_is_excluded_props(pstProps) ? DM_FALSE : DM_TRUE;
}

static bool_t af__sink_list_add(dm_io uint32 au32Ids[AF_LIN_AUD_SINKS_MAX], dm_io uint32 *pu32Cnt,
                                dm_in uint32 u32Id)
{
  if (*pu32Cnt >= AF_LIN_AUD_SINKS_MAX) { return DM_FALSE; }
  au32Ids[(*pu32Cnt)++] = u32Id;
  return DM_TRUE;
}

static bool_t af__sink_list_remove(dm_io uint32 au32Ids[AF_LIN_AUD_SINKS_MAX],
                                   dm_io uint32 *pu32Cnt, dm_in uint32 u32Id)
{
  uint32 i = 0u;

  for (i = 0u; i < *pu32Cnt; i++)
  {
    if (au32Ids[i] == u32Id)
    {
      au32Ids[i] = au32Ids[(*pu32Cnt) - 1u];
      (*pu32Cnt)--;
      return DM_TRUE;
    }
  }
  return DM_FALSE;
}

/* ============================ 音频可用性快速探针 ============================ */

typedef struct af__lin_aud_probe
{
  struct pw_main_loop *pstLoop;
  struct pw_core *pstCore;
  int iSyncSeq;
  uint32 u32SinkCnt;
  bool_t bDone;
} af__lin_aud_probe_st;

static void af__probe_on_global(void *pvData, uint32_t u32Id, uint32_t u32Perm,
                                const char *pcType, uint32_t u32Ver,
                                const struct spa_dict *pstProps)
{
  af__lin_aud_probe_st *pstP = (af__lin_aud_probe_st *)pvData;
  (void)u32Id; (void)u32Perm; (void)u32Ver;
  if ((NULL != pstP) && (NULL != pcType) && (0 == strcmp(pcType, PW_TYPE_INTERFACE_Node)) &&
      af__lin_aud_is_sink_props(pstProps))
  {
    pstP->u32SinkCnt++;
  }
}

static void af__probe_on_done(void *pvData, uint32_t u32Id, int iSeq)
{
  af__lin_aud_probe_st *pstP = (af__lin_aud_probe_st *)pvData;
  if ((NULL != pstP) && (PW_ID_CORE == u32Id) && (iSeq == pstP->iSyncSeq))
  {
    pstP->bDone = DM_TRUE;
    pw_main_loop_quit(pstP->pstLoop);
  }
}

static void af__probe_on_error(void *pvData, uint32_t u32Id, int iSeq, int iRes, const char *pcMsg)
{
  af__lin_aud_probe_st *pstP = (af__lin_aud_probe_st *)pvData;
  (void)u32Id; (void)iSeq; (void)iRes; (void)pcMsg;
  if (NULL != pstP) { pw_main_loop_quit(pstP->pstLoop); }
}

static void af__probe_on_timeout(void *pvData, uint64_t u64Exp)
{
  af__lin_aud_probe_st *pstP = (af__lin_aud_probe_st *)pvData;
  (void)u64Exp;
  if (NULL != pstP) { pw_main_loop_quit(pstP->pstLoop); }
}

static const struct pw_registry_events g_stProbeRegEv = {
    PW_VERSION_REGISTRY_EVENTS, .global = af__probe_on_global};
static const struct pw_core_events g_stProbeCoreEv = {
    PW_VERSION_CORE_EVENTS, .done = af__probe_on_done, .error = af__probe_on_error};

bool_t af_plat_audio_is_available(void)
{
  af__lin_aud_probe_st stP;
  struct pw_context *pstCtx = NULL;
  struct pw_registry *pstReg = NULL;
  struct spa_hook stCoreHook;
  struct spa_hook stRegHook;
  struct spa_source *pstTmr = NULL;
  struct timespec stVal;

  af_lin_pw_init_once();
  memset(&stP, 0, sizeof(stP));
  stP.pstLoop = pw_main_loop_new(NULL);
  if (NULL == stP.pstLoop) { return DM_FALSE; }
  pstCtx = pw_context_new(pw_main_loop_get_loop(stP.pstLoop), NULL, 0);
  if (NULL != pstCtx) { stP.pstCore = pw_context_connect(pstCtx, NULL, 0); }
  if (NULL == stP.pstCore)
  {
    if (NULL != pstCtx) { pw_context_destroy(pstCtx); }
    pw_main_loop_destroy(stP.pstLoop);
    return DM_FALSE;
  }
  memset(&stCoreHook, 0, sizeof(stCoreHook));
  memset(&stRegHook, 0, sizeof(stRegHook));
  pw_core_add_listener(stP.pstCore, &stCoreHook, &g_stProbeCoreEv, &stP);
  pstReg = pw_core_get_registry(stP.pstCore, PW_VERSION_REGISTRY, 0);
  if (NULL != pstReg) { pw_registry_add_listener(pstReg, &stRegHook, &g_stProbeRegEv, &stP); }
  pstTmr = pw_loop_add_timer(pw_main_loop_get_loop(stP.pstLoop), af__probe_on_timeout, &stP);
  if (NULL != pstTmr)
  {
    stVal.tv_sec = 0;
    stVal.tv_nsec = (long)AF_LIN_AUD_PROBE_MS * 1000000L;
    (void)pw_loop_update_timer(pw_main_loop_get_loop(stP.pstLoop), pstTmr, &stVal, NULL, false);
  }
  stP.iSyncSeq = pw_core_sync(stP.pstCore, PW_ID_CORE, 0);
  (void)pw_main_loop_run(stP.pstLoop);
  if (NULL != pstTmr) { pw_loop_destroy_source(pw_main_loop_get_loop(stP.pstLoop), pstTmr); }
  if (NULL != pstReg)
  {
    spa_hook_remove(&stRegHook);
    pw_proxy_destroy((struct pw_proxy *)pstReg);
  }
  spa_hook_remove(&stCoreHook);
  (void)pw_core_disconnect(stP.pstCore);
  pw_context_destroy(pstCtx);
  pw_main_loop_destroy(stP.pstLoop);
  return (stP.bDone && (stP.u32SinkCnt > 0u)) ? DM_TRUE : DM_FALSE;
}

/* ============================ 下行采集流上下文与切片 ============================ */

typedef struct af__lin_aud_cap
{
  struct pw_thread_loop *pstLoop;
  struct pw_context *pstCtx;
  struct pw_core *pstCore;
  struct pw_registry *pstReg;
  struct pw_stream *pstStream;
  struct spa_hook stCoreHook;
  struct spa_hook stRegHook;
  struct spa_hook stStreamHook;
  af_plat_aud_cfg_st stCfg;
  uint32 u32FrameSamples;
  int16 ai16Accum[AF_LIN_AUD_MAX_FRAME * AF_LIN_AUD_CH];
  uint32 u32AccumFrames;
  uint64 u64AccumStartUs;
  bool_t bPendingDiscont;
  bool_t bTargetBlocked;
  uint32 au32SinkIds[AF_LIN_AUD_SINKS_MAX];
  uint32 u32SinkCnt;
  _Atomic bool_t bStopping;
  dm_diag_u64_st u64FramesOut;
  dm_diag_u64_st u64SilentFrames;
  dm_diag_u64_st u64DiscontCnt;
  dm_diag_u64_st u64ErrCnt;
  dm_diag_u64_st u64WarnNs;
} af__lin_aud_cap_st;

static pthread_mutex_t g_stAudMtx = PTHREAD_MUTEX_INITIALIZER;
static af__lin_aud_cap_st *g_pstCap = NULL;
static dm_diag_u64_st g_u64WatchWarnNs = DM_DIAG_INIT;

bool_t af_lin_audio_pcm_is_silent(dm_in const int16 *pi16Pcm, dm_in uint32 u32Samples)
{
  uint32 i = 0u;

  if ((NULL == pi16Pcm) || (0u == u32Samples)) { return DM_TRUE; }
  for (i = 0u; i < u32Samples; i++)
  {
    int32 i32V = (int32)pi16Pcm[i];
    if ((i32V >= AF_LIN_AUD_PEAK_THRESH) || (i32V <= -AF_LIN_AUD_PEAK_THRESH)) { return DM_FALSE; }
  }
  return DM_TRUE;
}

static void af__cap_emit_accum(dm_io af__lin_aud_cap_st *pstC)
{
  af_plat_aud_frame_st stFrame;
  uint32 u32Samples = pstC->u32FrameSamples * AF_LIN_AUD_CH;

  memset(&stFrame, 0, sizeof(stFrame));
  stFrame.pi16Pcm = pstC->ai16Accum;
  stFrame.u32Frames = pstC->u32FrameSamples;
  stFrame.u64CaptureUs = pstC->u64AccumStartUs;
  stFrame.bSilent = pstC->bTargetBlocked
                        ? DM_TRUE
                        : af_lin_audio_pcm_is_silent(pstC->ai16Accum, u32Samples);
  if (pstC->bTargetBlocked) { memset(pstC->ai16Accum, 0, (size_t)u32Samples * sizeof(int16)); }
  stFrame.bDiscontinuity = pstC->bPendingDiscont;
  pstC->bPendingDiscont = DM_FALSE;
  pstC->u32AccumFrames = 0u;
  dm_diag_inc(&pstC->u64FramesOut);
  if (stFrame.bSilent) { dm_diag_inc(&pstC->u64SilentFrames); }
  if (stFrame.bDiscontinuity) { dm_diag_inc(&pstC->u64DiscontCnt); }
  if ((!atomic_load(&pstC->bStopping)) && (NULL != pstC->stCfg.pfOnPcm))
  {
    pstC->stCfg.pfOnPcm(&stFrame, pstC->stCfg.pvUser);
  }
}

static void af__cap_push_pcm(dm_io af__lin_aud_cap_st *pstC, dm_in const int16 *pi16In,
                             dm_in uint32 u32Frames, dm_in uint64 u64StartUs)
{
  uint32 u32Off = 0u;

  while ((u32Off < u32Frames) && (!atomic_load(&pstC->bStopping)))
  {
    uint32 u32Need = pstC->u32FrameSamples - pstC->u32AccumFrames;
    uint32 u32Rem = u32Frames - u32Off;
    uint32 u32Take = (u32Rem < u32Need) ? u32Rem : u32Need;

    if (0u == pstC->u32AccumFrames)
    {
      pstC->u64AccumStartUs = u64StartUs + (((uint64)u32Off * 1000000ULL) / (uint64)AF_LIN_AUD_RATE);
    }
    memcpy(pstC->ai16Accum + ((size_t)pstC->u32AccumFrames * AF_LIN_AUD_CH),
           pi16In + ((size_t)u32Off * AF_LIN_AUD_CH),
           (size_t)u32Take * AF_LIN_AUD_CH * sizeof(int16));
    pstC->u32AccumFrames += u32Take;
    u32Off += u32Take;
    if (pstC->u32AccumFrames >= pstC->u32FrameSamples) { af__cap_emit_accum(pstC); }
  }
}

static void af__cap_on_process(void *pvData)
{
  af__lin_aud_cap_st *pstC = (af__lin_aud_cap_st *)pvData;
  struct pw_buffer *pstBuf = NULL;
  struct spa_data *pstD = NULL;
  uint32 u32Stride = AF_LIN_AUD_CH * (uint32)sizeof(int16);

  if ((NULL == pstC) || (NULL == pstC->pstStream) || atomic_load(&pstC->bStopping)) { return; }
  pstBuf = pw_stream_dequeue_buffer(pstC->pstStream);
  if (NULL == pstBuf) { return; }
  pstD = &pstBuf->buffer->datas[0];
  if ((NULL != pstD->data) && (NULL != pstD->chunk) && (pstD->chunk->size >= u32Stride) &&
      (pstD->chunk->offset < pstD->maxsize))
  {
    uint32 u32Avail = pstD->maxsize - pstD->chunk->offset;
    uint32 u32Bytes = (pstD->chunk->size < u32Avail) ? pstD->chunk->size : u32Avail;
    uint32 u32Frames = u32Bytes / u32Stride;
    if (u32Frames > 0u)
    {
      uint64 u64NowUs = dm_hrtime() / 1000ULL;
      uint64 u64DurUs = ((uint64)u32Frames * 1000000ULL) / (uint64)AF_LIN_AUD_RATE;
      uint64 u64StartUs = (u64NowUs > u64DurUs) ? (u64NowUs - u64DurUs) : 0ULL;
      const uint8 *pu8Raw = (const uint8 *)pstD->data + pstD->chunk->offset;
      af__cap_push_pcm(pstC, (const int16 *)(const void *)pu8Raw, u32Frames, u64StartUs);
    }
  }
  (void)pw_stream_queue_buffer(pstC->pstStream, pstBuf);
}

static void af__cap_on_state(void *pvData, enum pw_stream_state eOld,
                             enum pw_stream_state eState, const char *pcErr)
{
  af__lin_aud_cap_st *pstC = (af__lin_aud_cap_st *)pvData;
  const struct pw_properties *pstProps = NULL;

  if ((NULL == pstC) || atomic_load(&pstC->bStopping)) { return; }
  if (NULL != pstC->pstStream)
  {
    pstProps = pw_stream_get_properties(pstC->pstStream);
    if (NULL != pstProps)
    {
      const char *pcTarget = pw_properties_get(pstProps, "target.object");
      pstC->bTargetBlocked = ((NULL != pcTarget) && af_plat_mic_name_is_virtual(pcTarget))
                                 ? DM_TRUE
                                 : DM_FALSE;
    }
  }
  if ((PW_STREAM_STATE_STREAMING == eOld) && (PW_STREAM_STATE_STREAMING != eState))
  {
    pstC->bPendingDiscont = DM_TRUE;
    pstC->u32AccumFrames = 0u;
  }
  if (PW_STREAM_STATE_ERROR == eState)
  {
    dm_diag_inc(&pstC->u64ErrCnt);
    if (dm_diag_warn_allow(&pstC->u64WarnNs, DM_DIAG_WARN_WIN_NS))
    {
      DM_LOG_WARN("PipeWire downlink stream error: %s", (NULL != pcErr) ? pcErr : "unknown");
    }
    if (NULL != pstC->stCfg.pfOnEv)
    {
      pstC->stCfg.pfOnEv(AF_PLAT_AUD_EV_DISCONTINUITY, pstC->stCfg.pvUser);
    }
  }
}

static void af__cap_on_core_error(void *pvData, uint32_t u32Id, int iSeq, int iRes,
                                  const char *pcMsg)
{
  af__lin_aud_cap_st *pstC = (af__lin_aud_cap_st *)pvData;
  (void)iSeq;
  if ((NULL == pstC) || atomic_load(&pstC->bStopping)) { return; }
  dm_diag_inc(&pstC->u64ErrCnt);
  if (dm_diag_warn_allow(&pstC->u64WarnNs, DM_DIAG_WARN_WIN_NS))
  {
    DM_LOG_WARN("PipeWire downlink core error id=%u res=%d msg=%s", (unsigned)u32Id, iRes,
                (NULL != pcMsg) ? pcMsg : "unknown");
  }
  pstC->bPendingDiscont = DM_TRUE;
  if ((PW_ID_CORE == u32Id) && (NULL != pstC->stCfg.pfOnEv))
  {
    pstC->stCfg.pfOnEv(AF_PLAT_AUD_EV_DEV_LOST, pstC->stCfg.pvUser);
  }
}

static void af__cap_reg_global(void *pvData, uint32_t u32Id, uint32_t u32Perm,
                               const char *pcType, uint32_t u32Ver,
                               const struct spa_dict *pstProps)
{
  af__lin_aud_cap_st *pstC = (af__lin_aud_cap_st *)pvData;
  (void)u32Perm; (void)u32Ver;
  if ((NULL != pstC) && (NULL != pcType) && (!atomic_load(&pstC->bStopping)) &&
      (0 == strcmp(pcType, PW_TYPE_INTERFACE_Node)) && af__lin_aud_is_sink_props(pstProps))
  {
    (void)af__sink_list_add(pstC->au32SinkIds, &pstC->u32SinkCnt, u32Id);
  }
}

static void af__cap_reg_remove(void *pvData, uint32_t u32Id)
{
  af__lin_aud_cap_st *pstC = (af__lin_aud_cap_st *)pvData;
  if ((NULL == pstC) || atomic_load(&pstC->bStopping)) { return; }
  if (af__sink_list_remove(pstC->au32SinkIds, &pstC->u32SinkCnt, u32Id))
  {
    pstC->bPendingDiscont = DM_TRUE;
    if (NULL != pstC->stCfg.pfOnEv)
    {
      pstC->stCfg.pfOnEv((0u == pstC->u32SinkCnt) ? AF_PLAT_AUD_EV_DEV_LOST
                                                  : AF_PLAT_AUD_EV_DISCONTINUITY,
                         pstC->stCfg.pvUser);
    }
  }
}

static const struct pw_stream_events g_stCapStreamEv = {
    PW_VERSION_STREAM_EVENTS, .state_changed = af__cap_on_state, .process = af__cap_on_process};
static const struct pw_core_events g_stCapCoreEv = {
    PW_VERSION_CORE_EVENTS, .error = af__cap_on_core_error};
static const struct pw_registry_events g_stCapRegEv = {
    PW_VERSION_REGISTRY_EVENTS, .global = af__cap_reg_global, .global_remove = af__cap_reg_remove};

static void af__cap_destroy_obj(dm_io af__lin_aud_cap_st *pstC)
{
  if (NULL == pstC) { return; }
  atomic_store(&pstC->bStopping, DM_TRUE);
  if (NULL != pstC->pstLoop)
  {
    pw_thread_loop_lock(pstC->pstLoop);
    if (NULL != pstC->pstStream)
    {
      (void)pw_stream_disconnect(pstC->pstStream);
      spa_hook_remove(&pstC->stStreamHook);
      pw_stream_destroy(pstC->pstStream);
      pstC->pstStream = NULL;
    }
    if (NULL != pstC->pstReg)
    {
      spa_hook_remove(&pstC->stRegHook);
      pw_proxy_destroy((struct pw_proxy *)pstC->pstReg);
      pstC->pstReg = NULL;
    }
    if (NULL != pstC->pstCore)
    {
      spa_hook_remove(&pstC->stCoreHook);
      (void)pw_core_disconnect(pstC->pstCore);
      pstC->pstCore = NULL;
    }
    if (NULL != pstC->pstCtx) { pw_context_destroy(pstC->pstCtx); pstC->pstCtx = NULL; }
    pw_thread_loop_unlock(pstC->pstLoop);
    pw_thread_loop_stop(pstC->pstLoop);
    pw_thread_loop_destroy(pstC->pstLoop);
    pstC->pstLoop = NULL;
  }
  dm_free_tag(pstC);
}

static int af__cap_connect_stream(dm_io af__lin_aud_cap_st *pstC)
{
  uint8 au8Pod[1024];
  struct spa_pod_builder stB = SPA_POD_BUILDER_INIT(au8Pod, sizeof(au8Pod));
  struct spa_audio_info_raw stInfo;
  const struct spa_pod *apParams[1];
  struct pw_properties *pstProps = pw_properties_new(
      PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Music",
      PW_KEY_APP_NAME, "Afar", PW_KEY_APP_ID, AF_LIN_APP_ID,
      PW_KEY_NODE_NAME, "afar-audio-capture", PW_KEY_NODE_DESCRIPTION, "Afar System Audio Capture",
      PW_KEY_STREAM_CAPTURE_SINK, "true", PW_KEY_NODE_LATENCY, "960/48000",
      PW_KEY_NODE_DONT_RECONNECT, "false", NULL);

  if (NULL == pstProps) { return DM_ALLOC; }
  pstC->pstStream = pw_stream_new(pstC->pstCore, "Afar Audio Capture", pstProps);
  if (NULL == pstC->pstStream) { return DM_FAILD; }
  pw_stream_add_listener(pstC->pstStream, &pstC->stStreamHook, &g_stCapStreamEv, pstC);
  memset(&stInfo, 0, sizeof(stInfo));
  stInfo.format = SPA_AUDIO_FORMAT_S16_LE;
  stInfo.rate = AF_LIN_AUD_RATE;
  stInfo.channels = AF_LIN_AUD_CH;
  stInfo.position[0] = SPA_AUDIO_CHANNEL_FL;
  stInfo.position[1] = SPA_AUDIO_CHANNEL_FR;
  apParams[0] = spa_format_audio_raw_build(&stB, SPA_PARAM_EnumFormat, &stInfo);
  return (0 == pw_stream_connect(pstC->pstStream, PW_DIRECTION_INPUT, PW_ID_ANY,
                                 PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS |
                                     PW_STREAM_FLAG_RT_PROCESS,
                                 apParams, 1u))
             ? DM_SUCCESS
             : DM_FAILD;
}

int af_plat_audio_start(dm_in const af_plat_aud_cfg_st *pstCfg)
{
  af__lin_aud_cap_st *pstC = NULL;
  uint32 u32Rate = 0u;
  uint8 u8Ch = 0u;
  uint16 u16Frame = 0u;
  int iRc = DM_FAILD;

  if ((NULL == pstCfg) || (NULL == pstCfg->pfOnPcm)) { return DM_INVALID; }
  u32Rate = (0u != pstCfg->u32SampleRate) ? pstCfg->u32SampleRate : AF_LIN_AUD_RATE;
  u8Ch = (0u != pstCfg->u8Channels) ? pstCfg->u8Channels : AF_LIN_AUD_CH;
  u16Frame = (0u != pstCfg->u16FrameSamples) ? pstCfg->u16FrameSamples : AF_LIN_AUD_MAX_FRAME;
  if ((AF_LIN_AUD_RATE != u32Rate) || (AF_LIN_AUD_CH != u8Ch) || (u16Frame > AF_LIN_AUD_MAX_FRAME))
  {
    return DM_INVALID;
  }
  af_lin_pw_init_once();
  (void)pthread_mutex_lock(&g_stAudMtx);
  if (NULL != g_pstCap) { (void)pthread_mutex_unlock(&g_stAudMtx); return AF_ERR_AUDIO_BUSY; }
  pstC = (af__lin_aud_cap_st *)dm_calloc_tag(1u, sizeof(*pstC), AF_TAG_AUDIO);
  if (NULL == pstC) { (void)pthread_mutex_unlock(&g_stAudMtx); return DM_ALLOC; }
  pstC->stCfg = *pstCfg;
  pstC->u32FrameSamples = u16Frame;
  atomic_init(&pstC->bStopping, DM_FALSE);
  pstC->pstLoop = pw_thread_loop_new("af-pw-aud-dn", NULL);
  if (NULL == pstC->pstLoop)
  {
    af__cap_destroy_obj(pstC); (void)pthread_mutex_unlock(&g_stAudMtx); return DM_ALLOC;
  }
  pw_thread_loop_lock(pstC->pstLoop);
  pstC->pstCtx = pw_context_new(pw_thread_loop_get_loop(pstC->pstLoop), NULL, 0);
  if (NULL != pstC->pstCtx) { pstC->pstCore = pw_context_connect(pstC->pstCtx, NULL, 0); }
  if (NULL == pstC->pstCore)
  {
    pw_thread_loop_unlock(pstC->pstLoop);
    af__cap_destroy_obj(pstC);
    (void)pthread_mutex_unlock(&g_stAudMtx);
    return AF_ERR_AUDIO_NO_DEV;
  }
  pw_core_add_listener(pstC->pstCore, &pstC->stCoreHook, &g_stCapCoreEv, pstC);
  pstC->pstReg = pw_core_get_registry(pstC->pstCore, PW_VERSION_REGISTRY, 0);
  if (NULL != pstC->pstReg)
  {
    pw_registry_add_listener(pstC->pstReg, &pstC->stRegHook, &g_stCapRegEv, pstC);
  }
  iRc = af__cap_connect_stream(pstC);
  pw_thread_loop_unlock(pstC->pstLoop);
  if ((DM_SUCCESS != iRc) || (0 != pw_thread_loop_start(pstC->pstLoop)))
  {
    DM_LOG_WARN("PipeWire downlink capture start failed rc=%d", iRc);
    af__cap_destroy_obj(pstC);
    (void)pthread_mutex_unlock(&g_stAudMtx);
    return (DM_SUCCESS != iRc) ? iRc : DM_FAILD;
  }
  g_pstCap = pstC;
  (void)pthread_mutex_unlock(&g_stAudMtx);
  DM_LOG_INFO("PipeWire downlink capture started: %uHz/%uch frame=%u",
              (unsigned)u32Rate, (unsigned)u8Ch, (unsigned)u16Frame);
  return DM_SUCCESS;
}

void af_plat_audio_stop(void)
{
  af__lin_aud_cap_st *pstC = NULL;

  (void)pthread_mutex_lock(&g_stAudMtx);
  pstC = g_pstCap;
  g_pstCap = NULL;
  (void)pthread_mutex_unlock(&g_stAudMtx);
  if (NULL != pstC)
  {
    uint64 u64Frames = dm_diag_load(&pstC->u64FramesOut);
    uint64 u64Silent = dm_diag_load(&pstC->u64SilentFrames);
    uint64 u64Discont = dm_diag_load(&pstC->u64DiscontCnt);
    uint64 u64Err = dm_diag_load(&pstC->u64ErrCnt);
    af__cap_destroy_obj(pstC);
    DM_LOG_INFO("PipeWire downlink capture stopped: frames=%llu silent=%llu discont=%llu err=%llu",
                (unsigned long long)u64Frames, (unsigned long long)u64Silent,
                (unsigned long long)u64Discont, (unsigned long long)u64Err);
  }
}

/* ============================ PipeWire 设备热插拔监听 ============================ */

typedef struct af__lin_aud_watch
{
  struct pw_thread_loop *pstLoop;
  struct pw_context *pstCtx;
  struct pw_core *pstCore;
  struct pw_registry *pstReg;
  struct spa_hook stCoreHook;
  struct spa_hook stRegHook;
  af_plat_aud_ev_cb pfOnEv;
  void *pvUser;
  uint32 au32SinkIds[AF_LIN_AUD_SINKS_MAX];
  uint32 u32SinkCnt;
  bool_t bHadSink;
  _Atomic bool_t bStopping;
} af__lin_aud_watch_st;

static pthread_mutex_t g_stWatchMtx = PTHREAD_MUTEX_INITIALIZER;
static af__lin_aud_watch_st *g_pstWatch = NULL;

static void af__watch_on_global(void *pvData, uint32_t u32Id, uint32_t u32Perm,
                                const char *pcType, uint32_t u32Ver,
                                const struct spa_dict *pstProps)
{
  af__lin_aud_watch_st *pstW = (af__lin_aud_watch_st *)pvData;
  (void)u32Perm; (void)u32Ver;
  if ((NULL == pstW) || (NULL == pcType) || atomic_load(&pstW->bStopping)) { return; }
  if ((0 == strcmp(pcType, PW_TYPE_INTERFACE_Node)) && af__lin_aud_is_sink_props(pstProps))
  {
    (void)af__sink_list_add(pstW->au32SinkIds, &pstW->u32SinkCnt, u32Id);
    if ((!pstW->bHadSink) && (pstW->u32SinkCnt > 0u))
    {
      pstW->bHadSink = DM_TRUE;
      if (NULL != pstW->pfOnEv) { pstW->pfOnEv(AF_PLAT_AUD_EV_DEV_READY, pstW->pvUser); }
    }
  }
}

static void af__watch_on_remove(void *pvData, uint32_t u32Id)
{
  af__lin_aud_watch_st *pstW = (af__lin_aud_watch_st *)pvData;
  if ((NULL == pstW) || atomic_load(&pstW->bStopping)) { return; }
  if (af__sink_list_remove(pstW->au32SinkIds, &pstW->u32SinkCnt, u32Id) &&
      (0u == pstW->u32SinkCnt) && pstW->bHadSink)
  {
    pstW->bHadSink = DM_FALSE;
    if (NULL != pstW->pfOnEv) { pstW->pfOnEv(AF_PLAT_AUD_EV_DEV_LOST, pstW->pvUser); }
  }
}

static void af__watch_on_error(void *pvData, uint32_t u32Id, int iSeq, int iRes, const char *pcMsg)
{
  af__lin_aud_watch_st *pstW = (af__lin_aud_watch_st *)pvData;
  (void)iSeq;
  if ((NULL != pstW) && (!atomic_load(&pstW->bStopping)) && (PW_ID_CORE == u32Id))
  {
    if (dm_diag_warn_allow(&g_u64WatchWarnNs, DM_DIAG_SLOW_WARN_WIN_NS))
    {
      DM_LOG_WARN("PipeWire audio watch core error res=%d msg=%s", iRes,
                  (NULL != pcMsg) ? pcMsg : "unknown");
    }
    pstW->u32SinkCnt = 0u;
    pstW->bHadSink = DM_FALSE;
    if (NULL != pstW->pfOnEv) { pstW->pfOnEv(AF_PLAT_AUD_EV_DEV_LOST, pstW->pvUser); }
  }
}

static const struct pw_registry_events g_stWatchRegEv = {
    PW_VERSION_REGISTRY_EVENTS, .global = af__watch_on_global, .global_remove = af__watch_on_remove};
static const struct pw_core_events g_stWatchCoreEv = {
    PW_VERSION_CORE_EVENTS, .error = af__watch_on_error};

static void af__watch_destroy_obj(dm_io af__lin_aud_watch_st *pstW)
{
  if (NULL == pstW) { return; }
  atomic_store(&pstW->bStopping, DM_TRUE);
  if (NULL != pstW->pstLoop)
  {
    pw_thread_loop_lock(pstW->pstLoop);
    if (NULL != pstW->pstReg)
    {
      spa_hook_remove(&pstW->stRegHook);
      pw_proxy_destroy((struct pw_proxy *)pstW->pstReg);
      pstW->pstReg = NULL;
    }
    if (NULL != pstW->pstCore)
    {
      spa_hook_remove(&pstW->stCoreHook);
      (void)pw_core_disconnect(pstW->pstCore);
      pstW->pstCore = NULL;
    }
    if (NULL != pstW->pstCtx) { pw_context_destroy(pstW->pstCtx); pstW->pstCtx = NULL; }
    pw_thread_loop_unlock(pstW->pstLoop);
    pw_thread_loop_stop(pstW->pstLoop);
    pw_thread_loop_destroy(pstW->pstLoop);
    pstW->pstLoop = NULL;
  }
  dm_free_tag(pstW);
}

int af_plat_audio_watch_start(dm_in af_plat_aud_ev_cb pfOnEv, dm_io void *pvUser)
{
  af__lin_aud_watch_st *pstW = NULL;

  if (NULL == pfOnEv) { return DM_INVALID; }
  af_plat_audio_watch_stop();
  af_lin_pw_init_once();
  pstW = (af__lin_aud_watch_st *)dm_calloc_tag(1u, sizeof(*pstW), AF_TAG_AUDIO);
  if (NULL == pstW) { return DM_ALLOC; }
  pstW->pfOnEv = pfOnEv;
  pstW->pvUser = pvUser;
  atomic_init(&pstW->bStopping, DM_FALSE);
  pstW->pstLoop = pw_thread_loop_new("af-pw-aud-watch", NULL);
  if (NULL == pstW->pstLoop) { af__watch_destroy_obj(pstW); return DM_ALLOC; }
  pw_thread_loop_lock(pstW->pstLoop);
  pstW->pstCtx = pw_context_new(pw_thread_loop_get_loop(pstW->pstLoop), NULL, 0);
  if (NULL != pstW->pstCtx) { pstW->pstCore = pw_context_connect(pstW->pstCtx, NULL, 0); }
  if (NULL == pstW->pstCore)
  {
    pw_thread_loop_unlock(pstW->pstLoop);
    af__watch_destroy_obj(pstW);
    return AF_ERR_AUDIO_NO_DEV;
  }
  pw_core_add_listener(pstW->pstCore, &pstW->stCoreHook, &g_stWatchCoreEv, pstW);
  pstW->pstReg = pw_core_get_registry(pstW->pstCore, PW_VERSION_REGISTRY, 0);
  if (NULL != pstW->pstReg)
  {
    pw_registry_add_listener(pstW->pstReg, &pstW->stRegHook, &g_stWatchRegEv, pstW);
  }
  pw_thread_loop_unlock(pstW->pstLoop);
  if (0 != pw_thread_loop_start(pstW->pstLoop)) { af__watch_destroy_obj(pstW); return DM_FAILD; }
  (void)pthread_mutex_lock(&g_stWatchMtx);
  g_pstWatch = pstW;
  (void)pthread_mutex_unlock(&g_stWatchMtx);
  return DM_SUCCESS;
}

void af_plat_audio_watch_stop(void)
{
  af__lin_aud_watch_st *pstW = NULL;

  (void)pthread_mutex_lock(&g_stWatchMtx);
  pstW = g_pstWatch;
  g_pstWatch = NULL;
  (void)pthread_mutex_unlock(&g_stWatchMtx);
  if (NULL != pstW) { af__watch_destroy_obj(pstW); }
}
