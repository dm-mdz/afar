/**
 ******************************************************************************
 * @file    af_audio_int.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   服务层 af_audio（ModID 26）内部共享头（16 槽 PCM 邮箱、AEAD 与 DTX 状态）。
 ******************************************************************************
 */
#ifndef AF_AUDIO_INT_H
#define AF_AUDIO_INT_H

#ifndef DM_LOG_MOD
#define DM_LOG_MOD "audio"
#endif

#include <dm.h>
#include <dm/crypto.h>
#include <dm/diag.h>
#include <dm/log.h>
#include <dm/mem.h>

#include "af_direct_proto.h"
#include "af_modules.h"
#include "audio/af_audio.h"
#include "base/af_rt.h"

#include <opus.h>

#include <stdatomic.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define AF_AUDIO_SAMPLE_RATE        48000u
#define AF_AUDIO_CHANNELS           2u
#define AF_AUDIO_FRAME_SAMPLES      960u
#define AF_AUDIO_FRAME_PCM_LEN      (AF_AUDIO_FRAME_SAMPLES * AF_AUDIO_CHANNELS)
#define AF_AUDIO_BITRATE_BPS        96000
#define AF_AUDIO_COMPLEXITY         5
#define AF_AUDIO_FEC_LOSS_PERC      5
#define AF_AUDIO_FEC_LOSS_MAX_PERC  25

#define AF_AUDIO_PCM_RING_SLOTS     16u
#define AF_AUDIO_PCM_RING_MASK      (AF_AUDIO_PCM_RING_SLOTS - 1u)

#define AF_AUDIO_DTX_PEAK_THRESH    8u
#define AF_AUDIO_DTX_SILENT_FRAMES  10u
#define AF_AUDIO_DTX_KEEPALIVE_MS   500u
#define AF_AUDIO_PEER_TIMEOUT_MS    5000u

#define AF_AUDIO_CTL_WIRE_LEN       (AF_DP_UDP_OUTER_LEN + AF_DP_AUD_CTL_LEN + AF_DP_AEAD_TAG_LEN)
#define AF_AUDIO_DATA_PLAIN_MAX     (AF_DP_AUD_DATA_HDR_LEN + AF_DP_AUD_PAYLOAD_MAX)
#define AF_AUDIO_UDP_WIRE_MAX       AF_DP_UDP_MTU_MAX

#define AF_AUDIO_UP_CHANNELS        1u
#define AF_AUDIO_UP_JITTER_SLOTS    16u
#define AF_AUDIO_UP_JITTER_MASK     (AF_AUDIO_UP_JITTER_SLOTS - 1u)
#define AF_AUDIO_UP_TARGET_DEPTH    3u /* 60ms nominal jitter buffer */
#define AF_AUDIO_UP_MAX_DEPTH       6u /* 120ms max jitter cap before PLC */
#define AF_AUDIO_UP_MAX_PLC_RUN     5u /* 100ms max consecutive PLC before silence */

typedef struct af__audio_rx_slot
{
  bool_t bOccupied;
  af_dp_aud_data_hdr_t stHdr;
  uint8 au8Opus[AF_DP_AUD_PAYLOAD_MAX];
  size_t uOpusLen;
} af__audio_rx_slot_st;

typedef struct af__audio_rx
{
  af_audio_mic_ops_st stMicOps;
  OpusDecoder *pstDec;
  bool_t bWantUp;
  bool_t bUpRunning;
  bool_t bMicOpened;
  bool_t bSeqInited;
  uint32 u32NextSeq;
  uint32 u32NewestSeq;
  uint32 u32PlcRun;
  af__audio_rx_slot_st astJit[AF_AUDIO_UP_JITTER_SLOTS];

  _Atomic bool_t bWantUpAtomic;
  _Atomic bool_t bUpRunningAtomic;
  _Atomic bool_t bDecAliveAtomic;
  _Atomic uint32 u32RxDataPkts;
  _Atomic uint32 u32RxPlcFrames;
  _Atomic uint32 u32RxSilenceFrames;
  _Atomic uint32 u32RxMicWrites;
  _Atomic uint32 u32RxJitterDrops;
} af__audio_rx_st;

typedef struct af__audio_pcm_slot
{
  int16 ai16Pcm[AF_AUDIO_FRAME_PCM_LEN];
  uint64 u64CaptureUs;
  bool_t bSilent;
  bool_t bDiscontinuity;
} af__audio_pcm_slot_st;

typedef struct af__audio_boot
{
  dm_mutex_t stMtx;
  dm_cond_t stCond;
  bool_t bMtxInited;
  bool_t bCondInited;
  bool_t bDone;
  int iErr;
  uint16 u16Port;
} af__audio_boot_st;

typedef struct af__audio_ctx
{
  dm_mutex_t stMtx;
  dm_thread_t stThread;
  dm_loop_st stLoop;
  dm_async_st stAsync;
  dm_udp_st stUdp;
  dm_timer_st stPeerTimer;
  dm_timer_st stDtxTimer;
  bool_t bMtxInited;
  bool_t bThreadStarted;
  bool_t bLoopInited;
  bool_t bAsyncInited;
  bool_t bAsyncArmed;
  bool_t bUdpInited;
  bool_t bPeerTmrInited;
  bool_t bDtxTmrInited;

  af_audio_ops_st stOps;
  uint32 u32PeerTimeoutMs;
  uint32 u32DtxKeepaliveMs;

  uint8 au8SidBe[8];
  uint8 au8KeyM2I[32];
  uint8 au8KeyI2M[32];
  bool_t bAeadReady;
  af_dp_replay_t stRxReplay;

  struct sockaddr_storage stPeerAddr;
  uint8 au8RxScratch[AF_DP_UDP_MTU_MAX + 64u];
  bool_t bHasPeer;
  bool_t bWantDown;
  bool_t bCapRunning;
  bool_t bWatching;
  bool_t bInDtx;
  bool_t bPendingDiscont;
  bool_t bLoggedFirstTx;
  bool_t bLastCtlValid;
  uint8 u8LastCtlOp;
  uint8 u8LastStatus;
  uint32 u32LastCtlSeq;
  uint32 u32SilentRun;
  uint32 u32AudSeq;
  uint64 u64TxPktSeq;
  uint16 u16AudioPort;
  OpusEncoder *pstEnc;

  bool_t bRunning;
  bool_t bStop;
  bool_t bEvDevReady;
  bool_t bEvDevLost;
  bool_t bEvDiscont;
  af__audio_pcm_slot_st astRing[AF_AUDIO_PCM_RING_SLOTS];
  uint32 u32RingHead;
  uint32 u32RingTail;
  uint32 u32RingCnt;

  _Atomic bool_t bActiveAtomic;
  _Atomic bool_t bPeerLockedAtomic;
  _Atomic bool_t bWantDownAtomic;
  _Atomic bool_t bCapRunningAtomic;
  _Atomic bool_t bInDtxAtomic;
  _Atomic bool_t bEncAliveAtomic;
  _Atomic uint8 u8LastStatusAtomic;
  _Atomic uint16 u16AudioPortAtomic;
  _Atomic uint32 u32RxCtlPkts;
  _Atomic uint32 u32RxReplayDrops;
  _Atomic uint32 u32RxAuthFails;
  _Atomic uint32 u32TxDataPkts;
  _Atomic uint32 u32TxSilencePkts;
  _Atomic uint32 u32TxKeepalivePkts;
  _Atomic uint32 u32TxAckPkts;
  _Atomic uint32 u32TxByePkts;
  _Atomic uint32 u32PcmDrops;
  _Atomic uint32 u32LastLossPermille;

  af__audio_rx_st stRx;
} af__audio_ctx_st;

extern af__audio_ctx_st g_stAfAud;

void af__audio_tx_thread_entry(dm_io void *pvArg);
void af__audio_mod_post_ev(dm_in const af_ev_audio_st *pstEv);
void af__aud_copy_addr(dm_out struct sockaddr_storage *pstDst, dm_in const struct sockaddr *pstSrc);
uint16 af__aud_addr_port(dm_in const struct sockaddr *pstAddr);
bool_t af__aud_peer_eq(dm_in const struct sockaddr *pstA, dm_in const struct sockaddr *pstB);
int af__aud_bind_udp(dm_out uint16 *pu16Port);
void af__audio_rx_init_default_ops(dm_out af_audio_mic_ops_st *pstOps);
uint8 af__audio_rx_apply_up(dm_in bool_t bReqUp);
void af__audio_rx_stop(void);
void af__audio_rx_on_data(dm_in const uint8 *pu8Plain, dm_in size_t uPlainLen);
void af__audio_rx_sync_atomics(void);

#ifdef __cplusplus
}
#endif

#endif /* AF_AUDIO_INT_H */
