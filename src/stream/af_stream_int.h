/**
 ******************************************************************************
 * @file    af_stream_int.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   服务层 af_stream（ModID 24）内部共享头（UDP AEAD + 交错 XOR FEC 推流）。
 ******************************************************************************
 */
#ifndef AF_STREAM_INT_H
#define AF_STREAM_INT_H

#ifndef DM_LOG_MOD
#define DM_LOG_MOD "stream"
#endif
#include <dm.h>
#include <dm/crypto.h>
#include <dm/diag.h>
#include <dm/log.h>
#include <dm/mem.h>

#include "af_direct_proto.h"
#include "af_modules.h"
#include "base/af_rt.h"
#include "stream/af_stream.h"

#include <stdatomic.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define AF_STREAM_AUTH_TIMEOUT_MS 10000u
#define AF_STREAM_PEER_TIMEOUT_MS 5000u
#define AF_STREAM_REQ_IDR_MIN_MS 200u
#define AF_STREAM_PENDING_SLOTS 8u
#define AF_STREAM_TX_BURST_MAX 32u
#define AF_STREAM_TX_BATCH_CAP 32u
/* UDP socket buffer targets applied via dm_send_buffer_size / dm_recv_buffer_size */
#define AF_STREAM_UDP_SNDBUF (4u * 1024u * 1024u)
#define AF_STREAM_UDP_RCVBUF (256u * 1024u)
#define AF_STREAM_CTL_WIRE_LEN (AF_DP_UDP_OUTER_LEN + AF_DP_VID_CTL_LEN + AF_DP_AEAD_TAG_LEN)

#define AF_STREAM_BR_DEFAULT_BPS AF_DEFAULT_BITRATE_BPS
#define AF_STREAM_BR_60_420_BPS AF_DEFAULT_BITRATE_BPS
#define AF_STREAM_BR_120_420_BPS 18000000u
#define AF_STREAM_BR_60_444_BPS 18000000u
#define AF_STREAM_BR_120_444_BPS 26000000u
#define AF_STREAM_BR_ABS_MAX_BPS 40000000u
#define AF_STREAM_BR_LADDER_LEN 4u
#define AF_STREAM_BR_MIN_BPS 4000000u
#define AF_STREAM_BR_STEP_UP_BPS 2000000u
#define AF_STREAM_BR_LOSS_DOWN_PM 10u
#define AF_STREAM_BR_DROP_DOWN_MIN 1u
#define AF_STREAM_BR_EVAL_NS (500ULL * 1000000ULL)
#define AF_STREAM_BR_STEADY_NS (3000ULL * 1000000ULL)

typedef enum af__stream_cb_kind
{
  AF_ST_EV_CLIENT_AUTHED = 1,
  AF_ST_EV_TX_DROPPED = 2,
  AF_ST_EV_CAP_STOPPED = 3,
  AF_ST_EV_CAP_STOP_DONE = 4,
  AF_ST_EV_SET_BITRATE = 5,
  AF_ST_EV_SOURCE = 6
} af__stream_cb_kind_et;

typedef struct af__stream_cb_msg
{
  af__stream_cb_kind_et eKind;
  uint64 u64Gen;
  int iReason;
  uint64 u64Revision;
  af_video_view_st stView;
} af__stream_cb_msg_st;

typedef struct af__stream_tx_cfg
{
  uint64 u64Gen;
  uint8 au8SidBe[8];
  uint8 au8VidAuthKey[32];
  uint32 u32AuthTimeoutMs;
  uint16 u16EffFps;
  bool_t bChroma444;
} af__stream_tx_cfg_st;

typedef struct af__stream_tx_stats
{
  uint64 u64SendAgainCnt;
  uint64 u64DroppedPCnt;
  uint64 u64TxPktCnt;
  bool_t bLoopAlive;
  bool_t bCurActive;
  bool_t bHasPeer;
  bool_t bKeysZeroed;
  int32 i32UdpSndBuf, i32UdpRcvBuf;
} af__stream_tx_stats_st;

typedef struct af__tx_frame
{
  uint64 u64Gen;
  uint32 u32Flags;
  uint64 u64CaptureUs;
  uint8 *pu8Data;
  uint32 u32Len;
} af__tx_frame_st;

typedef struct af__tx_cur
{
  bool_t bActive;
  af_dp_vid_hdr_t stHdr;
  uint8 *pu8Payload;
  uint16 u16TotalPkts;
  uint16 u16NextPkt;
  uint16 u16BatchPkts;
} af__tx_cur_st;

typedef struct af__stream_tx
{
  dm_mutex_t stMtx;
  dm_thread_t stThread;
  dm_loop_st stLoop;
  dm_async_st stAsync;
  dm_udp_st stUdp;
  dm_timer_st stSessTimer;
  dm_timer_st stPeerTimer;
  dm_timer_st stPaceTimer;
  bool_t bMtxInited;
  bool_t bThreadStarted;
  bool_t bLoopInited;
  bool_t bAsyncInited;
  bool_t bAsyncArmed;
  bool_t bUdpInited;
  bool_t bSessTmrInited;
  bool_t bPeerTmrInited;
  bool_t bPaceTmrInited;

  bool_t bRunning;
  bool_t bStop;
  bool_t bGenValid;
  bool_t bDroppedNotified;
  bool_t bWaitIdr;
  bool_t bHasPeer;
  bool_t bAeadReady;
  bool_t bPaceArmed;
  uint64 u64Gen;
  uint32 u32AuthTimeoutMs;
  uint32 u32PeerTimeoutMs;
  uint32 u32FrameSeq;
  uint64 u64TxPktSeq;
  uint8 au8SidBe[8];
  uint8 au8VidAuthKey[32];
  struct sockaddr_storage stPeerAddr;
  uint8 au8RxScratch[AF_DP_UDP_MTU_MAX + 64u];
  af_dp_replay_t stRxReplay;

  uint32 au32BrLadder[AF_STREAM_BR_LADDER_LEN];
  uint32 u32CurBitrateBps;
  uint16 u16BrEffFps;
  bool_t bBrChroma444;
  bool_t bBrWiredPeer;
  uint64 u64BrLastEvalNs;
  uint64 u64BrSteadyStartNs;
  uint64 u64BrLastDropSnap;

  af__tx_cur_st stCur;
  af__tx_frame_st astPending[AF_STREAM_PENDING_SLOTS];
  uint32 u32PendingCnt;

  dm_diag_u64_st u64SendAgainCnt;
  dm_diag_u64_st u64DroppedPCnt;
  dm_diag_u64_st u64TxPktCnt;
  dm_diag_u64_st u64AeadFailCnt;
  dm_diag_u64_st u64ReplayDropCnt;
  dm_diag_u64_st u64BrWarnNs;
  _Atomic bool_t bLoopAlive;
  _Atomic bool_t bCurActive;
  _Atomic bool_t bHasPeerAtomic;
  _Atomic int32 i32UdpSndBuf, i32UdpRcvBuf;
} af__stream_tx_st;

typedef struct af_stream_diag_snap
{
  af_stream_state_et eState;
  uint64 u64Gen;
  uint32 u32DispId;
  uint16 u16VideoPort;
  uint16 u16EffFps;
  bool_t bChroma444;
  bool_t bHasPeer;
  uint32 u32CurBitrateBps;
  uint64 u64TxPktCnt;
  uint64 u64DroppedPCnt;
  uint64 u64SendAgainCnt;
  uint64 u64AeadFailCnt;
  uint64 u64ReplayDropCnt;
  uint64 u64IdrReqCnt;
} af_stream_diag_snap_st;

extern af__stream_tx_st g_stAfTx;

int af__stream_tx_start(dm_in const af__stream_tx_cfg_st *pstCfg, dm_out uint16 *pu16Port);
void af__stream_tx_invalidate_gen(void);
void af__stream_tx_stop_join(void);
void af__stream_tx_submit(dm_in const af_stream_enc_frame_st *pstFrame);
void af__stream_tx_get_stats(dm_out af__stream_tx_stats_st *pstOut);
uint16 af__tx_calc_batch(dm_in uint16 u16Total);
void af__tx_post_core(dm_in af__stream_cb_kind_et eKind, dm_in int iReason);
void af__tx_br_fill_ladder(dm_in uint16 u16EffFps, dm_in bool_t bChroma444,
                           dm_out uint32 au32Out[AF_STREAM_BR_LADDER_LEN]);
bool_t af__tx_br_is_link_local(dm_in const struct sockaddr *pstAddr);
void af__tx_copy_addr(dm_out struct sockaddr_storage *pstDst, dm_in const struct sockaddr *pstSrc);
uint16 af__tx_addr_port(dm_in const struct sockaddr *pstAddr);
bool_t af__tx_peer_eq(dm_in const struct sockaddr *pstA, dm_in const struct sockaddr *pstB);
uint32 af__tx_br_boost_wired_bps(dm_in uint32 u32BaseBps);
void af__tx_br_init(dm_in uint16 u16EffFps, dm_in bool_t bChroma444);
void af__tx_br_set_profile(dm_in uint16 u16EffFps, dm_in bool_t bChroma444);
void af__tx_br_reset_on_auth(void);
bool_t af__tx_br_eval_at(dm_in uint32 u32LossPermille, dm_in uint64 u64NowNs,
                         dm_in uint64 u64DropNow, dm_out uint32 *pu32Next);
void af__tx_br_eval(dm_in uint32 u32LossPermille);
void af_stream_get_diag_snap(dm_out af_stream_diag_snap_st *pstOut);

#ifdef __cplusplus
}
#endif

#endif /* AF_STREAM_INT_H */
