/**
 ******************************************************************************
 * @file    af_audio_mod.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   服务层 af_audio（ModID 26）模块生命周期、T_audio 线程编排与统计查询。
 ******************************************************************************
 */

#ifdef __cplusplus
extern "C"
{
#endif

#include "audio/af_audio_int.h"

#include <stdio.h>
#include <string.h>

typedef struct af__audio_mod
{
  af_audio_ops_st stOps;
  af_audio_mic_ops_st stMicOps;
  bool_t bOpsInited;
  bool_t bMicOpsInited;
  _Atomic bool_t bInited;
} af__audio_mod_st;

af__audio_ctx_st g_stAfAud;
static af__audio_mod_st g_stAfAudMod;

/* ============================ 平台默认操作表 ============================ */

static void af__audio_init_default_ops(dm_out af_audio_ops_st *pstOps)
{
  memset(pstOps, 0, sizeof(*pstOps));
  pstOps->pfIsAvailable = af_plat_audio_is_available;
  pstOps->pfCapStart = af_plat_audio_start;
  pstOps->pfCapStop = af_plat_audio_stop;
  pstOps->pfWatchStart = af_plat_audio_watch_start;
  pstOps->pfWatchStop = af_plat_audio_watch_stop;
  pstOps->u32PeerTimeoutMs = 0u;
  pstOps->u32DtxKeepaliveMs = 0u;
}

static const af_audio_ops_st *af__audio_ops(void)
{
  if (!g_stAfAudMod.bOpsInited)
  {
    af__audio_init_default_ops(&g_stAfAudMod.stOps);
    g_stAfAudMod.bOpsInited = DM_TRUE;
  }
  return &g_stAfAudMod.stOps;
}

static const af_audio_mic_ops_st *af__audio_mic_ops(void)
{
  if (!g_stAfAudMod.bMicOpsInited)
  {
    af__audio_rx_init_default_ops(&g_stAfAudMod.stMicOps);
    g_stAfAudMod.bMicOpsInited = DM_TRUE;
  }
  return &g_stAfAudMod.stMicOps;
}

/* ============================ 状态事件桥接 ============================ */

void af__audio_mod_post_ev(dm_in const af_ev_audio_st *pstEv)
{
  if ((NULL == pstEv) || (!atomic_load(&g_stAfAudMod.bInited)))
  {
    return;
  }
  (void)dm_queue_post_async(AF_LINK_AUDIO_STATE_CB, pstEv, (uint32)sizeof(*pstEv));
}

static int af__audio_on_state_cb(dm_io void *pvArg)
{
  const dm_link_msg_st *pstLink = (const dm_link_msg_st *)pvArg;
  af_ev_audio_st stEv;

  if ((NULL == pstLink) || (NULL == pstLink->pu8Data) || (pstLink->u32Len < sizeof(stEv)))
  {
    return DM_SUCCESS;
  }
  memcpy(&stEv, pstLink->pu8Data, sizeof(stEv));
  (void)dm_event_publish(AF_EV_AUDIO_CHANGED, &stEv, (uint32)sizeof(stEv));
  return DM_SUCCESS;
}

static void af__audio_publish_bound(dm_in bool_t bBound, dm_in uint16 u16Port, dm_in uint8 u8Status)
{
  af_ev_audio_st stEv;

  if (!atomic_load(&g_stAfAudMod.bInited))
  {
    return;
  }
  memset(&stEv, 0, sizeof(stEv));
  stEv.bBound = bBound;
  stEv.bDownOn = DM_FALSE;
  stEv.bCapRunning = DM_FALSE;
  stEv.u8StatusCode = u8Status;
  stEv.u16AudioPort = u16Port;
  (void)dm_event_publish(AF_EV_AUDIO_CHANGED, &stEv, (uint32)sizeof(stEv));
}

/* ============================ 内部初始化与线程启动 ============================ */

static void af__audio_reset_ctx(dm_in const af_audio_start_req_st *pstReq,
                                dm_in const af_audio_ops_st *pstOps,
                                dm_in const af_audio_mic_ops_st *pstMicOps)
{
  memset(&g_stAfAud, 0, sizeof(g_stAfAud));
  g_stAfAud.stOps = *pstOps;
  g_stAfAud.stRx.stMicOps = *pstMicOps;
  g_stAfAud.u32PeerTimeoutMs =
      (0u != pstOps->u32PeerTimeoutMs) ? pstOps->u32PeerTimeoutMs : AF_AUDIO_PEER_TIMEOUT_MS;
  g_stAfAud.u32DtxKeepaliveMs =
      (0u != pstOps->u32DtxKeepaliveMs) ? pstOps->u32DtxKeepaliveMs : AF_AUDIO_DTX_KEEPALIVE_MS;
  memcpy(g_stAfAud.au8SidBe, pstReq->au8SidBe, sizeof(g_stAfAud.au8SidBe));
  memcpy(g_stAfAud.au8KeyM2I, pstReq->au8KeyM2I, sizeof(g_stAfAud.au8KeyM2I));
  memcpy(g_stAfAud.au8KeyI2M, pstReq->au8KeyI2M, sizeof(g_stAfAud.au8KeyI2M));
  af_dp_replay_init(&g_stAfAud.stRxReplay);
  g_stAfAud.u64TxPktSeq = 1ull;
  g_stAfAud.bRunning = DM_TRUE;
  atomic_store(&g_stAfAud.bActiveAtomic, DM_FALSE);
  atomic_store(&g_stAfAud.bPeerLockedAtomic, DM_FALSE);
  atomic_store(&g_stAfAud.bWantDownAtomic, DM_FALSE);
  atomic_store(&g_stAfAud.bCapRunningAtomic, DM_FALSE);
  atomic_store(&g_stAfAud.bInDtxAtomic, DM_FALSE);
  atomic_store(&g_stAfAud.bEncAliveAtomic, DM_FALSE);
  atomic_store(&g_stAfAud.u8LastStatusAtomic, AF_AUD_STATUS_OK);
  atomic_store(&g_stAfAud.u16AudioPortAtomic, 0u);
  af__audio_rx_sync_atomics();
}

static int af__audio_launch_thread(dm_out uint16 *pu16Port)
{
  af__audio_boot_st stBoot;
  dm_thread_opt_st stOpt;
  int iErr = DM_ALLOC;

  memset(&stBoot, 0, sizeof(stBoot));
  memset(&stOpt, 0, sizeof(stOpt));
  stOpt.pcName = "af_audio";
  *pu16Port = 0u;

  if ((DM_SUCCESS == dm_mutex_create(&g_stAfAud.pstMtx)) &&
      (DM_SUCCESS == dm_mutex_create(&stBoot.pstMtx)) &&
      (DM_SUCCESS == dm_cond_create(&stBoot.pstCond)) &&
      (DM_SUCCESS == (iErr = dm_thread_create_ex(&stOpt, af__audio_tx_thread_entry, &stBoot,
                                                 &g_stAfAud.pstThread))))
  {
    dm_mutex_lock(stBoot.pstMtx);
    while (!stBoot.bDone)
    {
      dm_cond_wait(stBoot.pstCond, stBoot.pstMtx);
    }
    iErr = stBoot.iErr;
    *pu16Port = stBoot.u16Port;
    dm_mutex_unlock(stBoot.pstMtx);
  }
  if (NULL != stBoot.pstCond)
  {
    dm_cond_destroy(stBoot.pstCond);
  }
  if (NULL != stBoot.pstMtx)
  {
    dm_mutex_destroy(stBoot.pstMtx);
  }
  return iErr;
}

static void af__audio_stop_join(void)
{
  if (NULL != g_stAfAud.pstMtx)
  {
    dm_mutex_lock(g_stAfAud.pstMtx);
    g_stAfAud.bRunning = DM_FALSE;
    if (!g_stAfAud.bStop)
    {
      g_stAfAud.bStop = DM_TRUE;
      if (NULL != g_stAfAud.pstAsync)
      {
        (void)dm_async_send(g_stAfAud.pstAsync);
      }
    }
    dm_mutex_unlock(g_stAfAud.pstMtx);
  }
  if (NULL != g_stAfAud.pstThread)
  {
    (void)dm_thread_join(g_stAfAud.pstThread);
    g_stAfAud.pstThread = NULL;
  }
  if (NULL != g_stAfAud.pstMtx)
  {
    dm_mutex_destroy(g_stAfAud.pstMtx);
    g_stAfAud.pstMtx = NULL;
  }
  dm_secure_zero(g_stAfAud.au8SidBe, sizeof(g_stAfAud.au8SidBe));
  dm_secure_zero(g_stAfAud.au8KeyM2I, sizeof(g_stAfAud.au8KeyM2I));
  dm_secure_zero(g_stAfAud.au8KeyI2M, sizeof(g_stAfAud.au8KeyI2M));
  atomic_store(&g_stAfAud.bActiveAtomic, DM_FALSE);
  atomic_store(&g_stAfAud.bPeerLockedAtomic, DM_FALSE);
  atomic_store(&g_stAfAud.bWantDownAtomic, DM_FALSE);
  atomic_store(&g_stAfAud.bCapRunningAtomic, DM_FALSE);
  atomic_store(&g_stAfAud.bInDtxAtomic, DM_FALSE);
  atomic_store(&g_stAfAud.bEncAliveAtomic, DM_FALSE);
  atomic_store(&g_stAfAud.u16AudioPortAtomic, 0u);
  atomic_store(&g_stAfAud.stRx.bWantUpAtomic, DM_FALSE);
  atomic_store(&g_stAfAud.stRx.bUpRunningAtomic, DM_FALSE);
  atomic_store(&g_stAfAud.stRx.bDecAliveAtomic, DM_FALSE);
}

/* ============================ 公开 API ============================ */

void af_audio_set_ops(dm_in const af_audio_ops_st *pstOps)
{
  af__audio_init_default_ops(&g_stAfAudMod.stOps);
  g_stAfAudMod.bOpsInited = DM_TRUE;
  if (NULL == pstOps)
  {
    return;
  }
  if (NULL != pstOps->pfIsAvailable)
  {
    g_stAfAudMod.stOps.pfIsAvailable = pstOps->pfIsAvailable;
  }
  if (NULL != pstOps->pfCapStart)
  {
    g_stAfAudMod.stOps.pfCapStart = pstOps->pfCapStart;
  }
  if (NULL != pstOps->pfCapStop)
  {
    g_stAfAudMod.stOps.pfCapStop = pstOps->pfCapStop;
  }
  if (NULL != pstOps->pfWatchStart)
  {
    g_stAfAudMod.stOps.pfWatchStart = pstOps->pfWatchStart;
  }
  if (NULL != pstOps->pfWatchStop)
  {
    g_stAfAudMod.stOps.pfWatchStop = pstOps->pfWatchStop;
  }
  g_stAfAudMod.stOps.u32PeerTimeoutMs = pstOps->u32PeerTimeoutMs;
  g_stAfAudMod.stOps.u32DtxKeepaliveMs = pstOps->u32DtxKeepaliveMs;
}

void af_audio_set_mic_ops(dm_in const af_audio_mic_ops_st *pstOps)
{
  af__audio_rx_init_default_ops(&g_stAfAudMod.stMicOps);
  g_stAfAudMod.bMicOpsInited = DM_TRUE;
  if (NULL == pstOps)
  {
    return;
  }
  if (NULL != pstOps->pfIsAvailable)
  {
    g_stAfAudMod.stMicOps.pfIsAvailable = pstOps->pfIsAvailable;
  }
  if (NULL != pstOps->pfOpen)
  {
    g_stAfAudMod.stMicOps.pfOpen = pstOps->pfOpen;
  }
  if (NULL != pstOps->pfWrite)
  {
    g_stAfAudMod.stMicOps.pfWrite = pstOps->pfWrite;
  }
  if (NULL != pstOps->pfClose)
  {
    g_stAfAudMod.stMicOps.pfClose = pstOps->pfClose;
  }
}

bool_t af_audio_is_mic_sink_available(void)
{
  const af_audio_mic_ops_st *pstMic = af__audio_mic_ops();

  return (NULL != pstMic->pfIsAvailable) ? pstMic->pfIsAvailable() : DM_FALSE;
}

int af_audio_start(dm_in const af_audio_start_req_st *pstReq,
                   dm_out af_audio_start_res_st *pstRes)
{
  const af_audio_ops_st *pstOps = af__audio_ops();
  const af_audio_mic_ops_st *pstMicOps = af__audio_mic_ops();
  uint16 u16Port = 0u;
  bool_t bAvail = DM_FALSE;
  int iErr = DM_SUCCESS;

  if ((NULL == pstReq) || (NULL == pstRes))
  {
    return DM_INVALID;
  }
  if (atomic_load(&g_stAfAud.bActiveAtomic))
  {
    return AF_ERR_AUDIO_BUSY;
  }
  memset(pstRes, 0, sizeof(*pstRes));
  bAvail = (NULL != pstOps->pfIsAvailable) ? pstOps->pfIsAvailable() : DM_FALSE;
  af__audio_reset_ctx(pstReq, pstOps, pstMicOps);
  iErr = af__audio_launch_thread(&u16Port);
  if (DM_SUCCESS != iErr)
  {
    DM_LOG_WARN("af_audio start failed (rc=%d)", iErr);
    af__audio_stop_join();
    return iErr;
  }
  atomic_store(&g_stAfAud.bActiveAtomic, DM_TRUE);
  pstRes->u16AudioPort = u16Port;
  pstRes->bDownAvailable = bAvail;
  if (!bAvail)
  {
    snprintf(pstRes->acErr, sizeof(pstRes->acErr), "no_output_device");
  }
  af__audio_publish_bound(DM_TRUE, u16Port,
                          bAvail ? AF_AUD_STATUS_OK : AF_AUD_STATUS_NO_OUTPUT_DEVICE);
  DM_LOG_INFO("af_audio start ok (port=%u down_avail=%d up_avail=%d)", (unsigned)u16Port,
              bAvail ? 1 : 0, af_audio_is_mic_sink_available() ? 1 : 0);
  return DM_SUCCESS;
}

void af_audio_force_stop(void)
{
  bool_t bWasActive = atomic_load(&g_stAfAud.bActiveAtomic);

  if ((!bWasActive) && (NULL == g_stAfAud.pstThread) && (NULL == g_stAfAud.pstMtx))
  {
    return;
  }
  af__audio_stop_join();
  if (bWasActive)
  {
    af_audio_stats_st stS;
    af_audio_get_stats(&stS);
    DM_LOG_INFO("af_audio stop (tx_data=%u tx_sil=%u pcm_drop=%u rx_ctl=%u auth_fail=%u "
                "replay=%u up_rx=%u up_plc=%u up_mic=%u up_jdrop=%u)",
                (unsigned)stS.u32TxDataPkts, (unsigned)stS.u32TxSilencePkts,
                (unsigned)stS.u32PcmDrops, (unsigned)stS.u32RxCtlPkts,
                (unsigned)stS.u32RxAuthFails, (unsigned)stS.u32RxReplayDrops,
                (unsigned)stS.u32RxDataPkts, (unsigned)stS.u32RxPlcFrames,
                (unsigned)stS.u32RxMicWrites, (unsigned)stS.u32RxJitterDrops);
    af__audio_publish_bound(DM_FALSE, 0u, AF_AUD_STATUS_OK);
  }
}

bool_t af_audio_is_active(void)
{
  return atomic_load(&g_stAfAud.bActiveAtomic);
}

void af_audio_get_stats(dm_out af_audio_stats_st *pstOut)
{
  static const uint8 kZero[32] = {0};
  bool_t bActive = DM_FALSE;

  if (NULL == pstOut)
  {
    return;
  }
  memset(pstOut, 0, sizeof(*pstOut));
  bActive = atomic_load(&g_stAfAud.bActiveAtomic);
  pstOut->bActive = bActive;
  pstOut->bPeerLocked = atomic_load(&g_stAfAud.bPeerLockedAtomic);
  pstOut->bWantDown = atomic_load(&g_stAfAud.bWantDownAtomic);
  pstOut->bCapRunning = atomic_load(&g_stAfAud.bCapRunningAtomic);
  pstOut->bInDtx = atomic_load(&g_stAfAud.bInDtxAtomic);
  pstOut->bEncAlive = atomic_load(&g_stAfAud.bEncAliveAtomic);
  pstOut->u8LastStatus = atomic_load(&g_stAfAud.u8LastStatusAtomic);
  pstOut->u16AudioPort = atomic_load(&g_stAfAud.u16AudioPortAtomic);
  pstOut->u32RxCtlPkts = atomic_load(&g_stAfAud.u32RxCtlPkts);
  pstOut->u32RxReplayDrops = atomic_load(&g_stAfAud.u32RxReplayDrops);
  pstOut->u32RxAuthFails = atomic_load(&g_stAfAud.u32RxAuthFails);
  pstOut->u32TxDataPkts = atomic_load(&g_stAfAud.u32TxDataPkts);
  pstOut->u32TxSilencePkts = atomic_load(&g_stAfAud.u32TxSilencePkts);
  pstOut->u32TxKeepalivePkts = atomic_load(&g_stAfAud.u32TxKeepalivePkts);
  pstOut->u32TxAckPkts = atomic_load(&g_stAfAud.u32TxAckPkts);
  pstOut->u32TxByePkts = atomic_load(&g_stAfAud.u32TxByePkts);
  pstOut->u32PcmDrops = atomic_load(&g_stAfAud.u32PcmDrops);
  pstOut->u32LastLossPermille = atomic_load(&g_stAfAud.u32LastLossPermille);
  pstOut->bWantUp = atomic_load(&g_stAfAud.stRx.bWantUpAtomic);
  pstOut->bUpRunning = atomic_load(&g_stAfAud.stRx.bUpRunningAtomic);
  pstOut->bDecAlive = atomic_load(&g_stAfAud.stRx.bDecAliveAtomic);
  pstOut->u32RxDataPkts = atomic_load(&g_stAfAud.stRx.u32RxDataPkts);
  pstOut->u32RxPlcFrames = atomic_load(&g_stAfAud.stRx.u32RxPlcFrames);
  pstOut->u32RxSilenceFrames = atomic_load(&g_stAfAud.stRx.u32RxSilenceFrames);
  pstOut->u32RxMicWrites = atomic_load(&g_stAfAud.stRx.u32RxMicWrites);
  pstOut->u32RxJitterDrops = atomic_load(&g_stAfAud.stRx.u32RxJitterDrops);
  if (!bActive)
  {
    pstOut->bKeysZeroed =
        (dm_crypto_const_eq(g_stAfAud.au8SidBe, kZero, sizeof(g_stAfAud.au8SidBe)) &&
         dm_crypto_const_eq(g_stAfAud.au8KeyM2I, kZero, sizeof(g_stAfAud.au8KeyM2I)) &&
         dm_crypto_const_eq(g_stAfAud.au8KeyI2M, kZero, sizeof(g_stAfAud.au8KeyI2M)))
            ? DM_TRUE
            : DM_FALSE;
  }
}

/* ============================ DM 模块注册 ============================ */

static int af__audio_init(void)
{
  int iErr = DM_SUCCESS;

  dm_mem_tag_name(AF_TAG_AUDIO, "af_audio");
  iErr = dm_link_register_handler(AF_LINK_AUDIO_STATE_CB, af__audio_on_state_cb, NULL, NULL);
  if (DM_SUCCESS != iErr)
  {
    return iErr;
  }
  atomic_store(&g_stAfAudMod.bInited, DM_TRUE);
  return DM_SUCCESS;
}

static void af__audio_drain(dm_io dm_drain_st *pstDrain)
{
  (void)pstDrain;
  af_audio_force_stop();
}

static void af__audio_fini(void)
{
  af_audio_force_stop();
  atomic_store(&g_stAfAudMod.bInited, DM_FALSE);
}

static const dm_err_entry_st g_astAfAudioErrs[] = {
    {AF_ERR_AUDIO_NO_DEV, "no audio output device available"},
    {AF_ERR_AUDIO_BUSY, "audio service already active"},
    {0, NULL},
};

const dm_module_st g_stAfAudioMod = {
    .u16ModID = AF_MOD_AUDIO,
    .pcName = "af_audio",
    .pfInit = af__audio_init,
    .pfDrain = af__audio_drain,
    .pfFini = af__audio_fini,
    .pastErrMap = g_astAfAudioErrs,
};

const dm_module_st *af_audio_module(void)
{
  return &g_stAfAudioMod;
}

#ifdef __cplusplus
}
#endif
