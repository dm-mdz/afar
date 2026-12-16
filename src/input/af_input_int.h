/**
 ******************************************************************************
 * @file    af_input_int.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   服务层 af_input（ModID 25）内部共享结构、无锁 SPSC 环与注入线程接口。
 ******************************************************************************
 */
#ifndef AF_INPUT_INT_H
#define AF_INPUT_INT_H

#include <dm.h>
#include <dm/crypto.h>
#include <dm/diag.h>
#include <dm/log.h>
#include <dm/mem.h>

#include "af_direct_proto.h"
#include "af_events.h"
#include "af_modules.h"
#include "base/af_rt.h"
#include "input/af_input.h"

#include <stdatomic.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* 常量定义（与 DD v2.1 §4.2 / §6.2 对齐） */
#define AF_INPUT_SPSC_CAP 1024u
#define AF_INPUT_SPSC_MASK (AF_INPUT_SPSC_CAP - 1u)
#define AF_INPUT_WD_DEFAULT_MS 1500u
#define AF_INPUT_SEC_DEFAULT_MS 500u
#define AF_INPUT_IDR_THROTTLE_NS 200000000ULL
#define AF_INPUT_SCROLL_CHECK_NS 250000000ULL
#define AF_INPUT_UTF16_CHUNK_MAX 20u
#define AF_INPUT_UDP_MIN_LEN (AF_DP_UDP_OUTER_LEN + AF_DP_AEAD_TAG_LEN + AF_DP_IN_HDR_LEN)

/* macOS CGEventFlags 公开 ABI 常量（零 Apple 头依赖，纯 C 位掩码） */
#define AF_MOD_FLAG_ALPHA_SHIFT 0x00010000ULL
#define AF_MOD_FLAG_SHIFT 0x00020000ULL
#define AF_MOD_FLAG_CONTROL 0x00040000ULL
#define AF_MOD_FLAG_ALTERNATE 0x00080000ULL
#define AF_MOD_FLAG_COMMAND 0x00100000ULL

typedef enum af_inj_kind
{
  AF_INJ_REL_MOVE = 1,
  AF_INJ_SCROLL = 2,
  AF_INJ_MOUSE_ABS = 3,
  AF_INJ_MOUSE_BTN = 4,
  AF_INJ_KEY = 5,
  AF_INJ_PENCIL = 6,
  AF_INJ_TEXT = 7,
  AF_INJ_RELEASE_ALL = 8,
  AF_INJ_BOUNDS_UPD = 9,
  AF_INJ_TOUCH = 10
} af_inj_kind_et;

typedef struct af_inj_item
{
  af_inj_kind_et eKind;
  uint64 u64ViewEpoch;
  union
  {
    struct
    {
      int32 i32Dx;
      int32 i32Dy;
    } stRel;
    struct
    {
      int32 i32Wx;
      int32 i32Wy;
    } stScroll;
    struct
    {
      float fNx;
      float fNy;
    } stAbs;
    struct
    {
      uint8 u8Btn;
      bool_t bDown;
      bool_t bHasAbs;
      float fNx;
      float fNy;
    } stBtn;
    struct
    {
      uint16 u16HidUsage;
      bool_t bDown;
    } stKey;
    struct
    {
      uint8 u8Phase;
      float fNx;
      float fNy;
      float fPressure;
      float fTiltX;
      float fTiltY;
    } stPencil;
    struct
    {
      uint16 u16Len;
      uint8 au8Utf8[AF_DP_TEXT_MAX_BYTES];
    } stText;
    struct
    {
      uint8 u8ContactId;
      uint8 u8Phase;
      float fNx;
      float fNy;
    } stTouch;
    uint32 u32DispId;
  } u;
} af_inj_item_st;

typedef struct af_inj_ctx
{
  af_inj_item_st *pastSlots;
  _Atomic uint32 u32Head;
  _Atomic uint32 u32Tail;
  _Atomic bool_t bPendingReleaseAll;
  dm_mutex_t stWakeMtx;
  dm_cond_t stWakeCond;
  dm_thread_t stThread;
  bool_t bWakeMtxInited;
  bool_t bWakeCondInited;
  bool_t bThreadStarted;
  bool_t bStop;
  /* T_core -> T_inject 同步屏障。0 拒收输入，每次恢复换代，丢弃环里的旧操作。 */
  _Atomic uint64 u64AcceptEpoch;
  uint64 u64NextEpoch;
  bool_t bViewPending;
  af_video_view_st stPendingView;

  /* 仅由 T_inject 消费者独占读写（零锁竞争） */
  af_input_ops_st stOps;
  af_rect_f_st stVdBounds;
  af_rect_f_st stContent;
  bool_t bFollowStream;
  double dCurX;
  double dCurY;
  uint8 au8HeldKeys[256];
  uint8 u8BtnMask;
  bool_t bPencilDown;
  bool_t bPencilProx;
  uint64 u64ModFlags;
  uint64 u64LastScrollCheckNs;
  dm_diag_u64_st u64SpscFull;
  dm_diag_u64_st u64EpochDrop;
  dm_diag_u64_st u64DispatchEv;
} af_inj_ctx_st;

struct af__in_boot;

typedef struct af_input_sess
{
  uint8 au8SidBe[8];
  uint8 au8KeyI2M[32];
  uint8 au8KeyM2I[32];
  uint32 u32DispId;
  int32 i32DispX;
  int32 i32DispY;
  uint32 u32DispW;
  uint32 u32DispH;
  uint32 u32LayoutGen;
  uint16 u16Port;
  af_input_ops_st stOps;

  /* 密码学与协议状态（仅 T_input 独占访问） */
  bool_t bAeadReady;
  af_dp_replay_t stReplay;
  af_dp_cum_state_t stCum;
  af_dp_rx_dedup_t stDedup;
  struct sockaddr_storage stPeerAddr;
  uint8 au8RxScratch[AF_DP_UDP_MTU_MAX + 64u];
  bool_t bHasPeer;
  uint64 u64M2iSeq;
  uint32 u32M2iEvSeq;
  uint64 u64LastIdrNs;

  /* T_input 独立循环与句柄（遵循 AUD-V21-P1-10） */
  dm_thread_t stInputThread;
  dm_loop_st stLoop;
  dm_async_st stAsync;
  dm_timer_st stWdTmr;
  dm_udp_st stUdp;
  bool_t bInputThreadStarted;
  bool_t bLoopInited;
  bool_t bAsyncInited;
  bool_t bAsyncArmed;
  bool_t bWdTmrInited;
  bool_t bUdpInited;
  struct af__in_boot *pstBoot;

  /* T_core -> T_input 控制信箱（stCtlMtx 串行化 dm_async_send 与停机 close，UDP 热路径零锁） */
  dm_mutex_t stCtlMtx;
  bool_t bCtlMtxInited;
  bool_t bStopInput;
  _Atomic bool_t bDispUpdPending;
  _Atomic uint32 u32PendingDispId;
  _Atomic bool_t bSecSendPending;
  _Atomic bool_t bSecState;

  /* T_core 独占状态 */
  bool_t bLastSecInput;

  /* AF-094 L1 无锁诊断计数与 L2 限流时间戳 */
  dm_diag_u64_st u64UdpRxPkts;
  dm_diag_u64_st u64AeadFail;
  dm_diag_u64_st u64ReplayDrop;
  dm_diag_u64_st u64IdrReq;
  dm_diag_u64_st u64WdTrig;
  dm_diag_u64_st u64WarnNs;

  /* T_inject 无锁 SPSC 环与消费者 */
  af_inj_ctx_st stInj;
} af_input_sess_st;

typedef struct af_input_diag_snap
{
  uint64 u64UdpRxPkts;
  uint64 u64AeadFail;
  uint64 u64ReplayDrop;
  uint64 u64SpscFull;
  uint64 u64EpochDrop;
  uint64 u64IdrReq;
  uint64 u64WdTrig;
  uint64 u64DispatchEv;
  bool_t bActive;
  bool_t bTraceActive;
} af_input_diag_snap_st;

extern dm_diag_u64_st g_u64AfInTraceUntilNs;

/* T_input UDP 双栈绑定与加密下行辅函数（供 W1 拆入 af_input_udp.c） */
void af__in_copy_addr(dm_out struct sockaddr_storage *pstDst, dm_in const struct sockaddr *pstSrc);
void af__in_send_m2i_pkt(dm_io af_input_sess_st *pstS, dm_in const af_dp_in_pkt_t *pstPkt);
void af__in_attach_sec_ev(dm_io af_input_sess_st *pstS, dm_io af_dp_in_pkt_t *pstPkt,
                          dm_in bool_t bActive);
void af__in_send_sec_ev(dm_io af_input_sess_st *pstS, dm_in bool_t bActive);
int af__in_bind_dual_stack(dm_io af_input_sess_st *pstS, dm_out uint16 *pu16Port);

/* 注入子系统内部接口（供 af_input_mod.c 及单测确定性 SPSC 合并检验使用） */
int af__inj_init(dm_out af_inj_ctx_st *pstInj, dm_in const af_input_ops_st *pstOps,
                 dm_in uint32 u32DispId);
int af__inj_start_thread(dm_io af_inj_ctx_st *pstInj);
bool_t af__inj_push(dm_io af_inj_ctx_st *pstInj, dm_in const af_inj_item_st *pstItem);
bool_t af__inj_push_epoch(dm_io af_inj_ctx_st *pstInj, dm_in const af_inj_item_st *pstItem,
                          dm_in uint64 epoch);
void af__inj_wake(dm_io af_inj_ctx_st *pstInj);
void af__inj_set_view(dm_io af_inj_ctx_st *pstInj, dm_in const af_video_view_st *pstView);
void af__inj_drain_batch(dm_io af_inj_ctx_st *pstInj);
void af__inj_stop_and_fini(dm_io af_inj_ctx_st *pstInj);
bool_t af__inj_ev_to_item(dm_in const af_dp_ev_t *pstEv, dm_out af_inj_item_st *pstOut);

/* 内部诊断观测（供 L1 单测校验 T_core 看门狗回调计数与会话清理状态） */
uint32 af__input_wd_ev_count(void);
void af__input_reset_wd_ev_count(void);
const af_input_sess_st *af__in_get_active_sess(void);
void af__in_diag_log_stop(dm_in const af_input_sess_st *pstS);
void af_input_get_diag_snap(dm_out af_input_diag_snap_st *pstOut);
int af_input_trace_set(dm_in uint32 u32Sec);

#ifdef __cplusplus
}
#endif

#endif /* AF_INPUT_INT_H */
