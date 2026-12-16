/**
 ******************************************************************************
 * @file    af_mac_touch_fsm.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-069 Mac 端纯 C11 跨平台多点触控语义分流状态机（零 OS 头依赖，双端可单测）。
 ******************************************************************************
 */
#ifndef AF_MAC_TOUCH_FSM_H
#define AF_MAC_TOUCH_FSM_H

#include <dm/type.h>
#include "af_direct_proto.h"

#ifdef __cplusplus
extern "C"
{
#endif

#define AF_MAC_TOUCH_MAX_SLOTS        AF_DP_TOUCH_MAX_CONTACTS
#define AF_MAC_TOUCH_VEL_CAP          16u
#define AF_MAC_TOUCH_DRAG_SLOP_PT     5.0
#define AF_MAC_TOUCH_SLOP_PT          12.0
#define AF_MAC_WIN_MIN_W_PT           80.0
#define AF_MAC_WIN_MIN_H_PT           80.0
#define AF_MAC_WIN_EDGE_OUTER_PT      14.0
#define AF_MAC_WIN_EDGE_INNER_PT      8.0
#define AF_MAC_WIN_TOP_INNER_PT       6.0
#define AF_MAC_WIN_TITLEBAR_H_PT      44.0
#define AF_MAC_WIN_TRAFFIC_W_PT       78.0
#define AF_MAC_WIN_TRAFFIC_H_PT       28.0
#define AF_MAC_WIN_F_NON_REGULAR      0x01u /* Accessory/非常规 GUI 进程 */
#define AF_MAC_WIN_F_FULL_DISPLAY     0x02u /* 覆盖整块显示器（含菜单栏）的 layer=0 窗口 */
#define AF_MAC_WIN_F_EMPTY_TITLE      0x04u /* kCGWindowName 为空或缺失 */
#define AF_MAC_TOUCH_HOLD_MS          550ULL
#define AF_MAC_TOUCH_DBL_MS           320ULL
#define AF_MAC_TOUCH_DBL_DIST_PT      32.0
#define AF_MAC_TOUCH_TWO_SLOP_PT      12.0
#define AF_MAC_TOUCH_TWO_TAP_MS       300ULL
#define AF_MAC_TOUCH_PINCH_RATIO      1.35
#define AF_MAC_TOUCH_PINCH_STEP_IN    1.18
#define AF_MAC_TOUCH_PINCH_STEP_OUT   0.85
#define AF_MAC_TOUCH_INERTIA_MIN_VEL  140.0
#define AF_MAC_TOUCH_INERTIA_MIN_DIST 24.0
#define AF_MAC_TOUCH_BRAKE_MIN_VEL    180.0
#define AF_MAC_TOUCH_INERTIA_MAX_VEL  4500.0
#define AF_MAC_TOUCH_VEL_WINDOW_MS    80ULL
#define AF_MAC_TOUCH_VEL_PAUSE_MS     60ULL
#define AF_MAC_TOUCH_STALE_MS         350ULL

typedef enum af_mac_touch_state
{
  AF_MAC_TS_IDLE = 0,
  AF_MAC_TS_SINGLE_PENDING,
  AF_MAC_TS_SINGLE_DRAG,
  AF_MAC_TS_SINGLE_SCROLL,
  AF_MAC_TS_HOLD_FIRED,
  AF_MAC_TS_TWO_PENDING,
  AF_MAC_TS_TWO_SCROLL,
  AF_MAC_TS_TWO_PINCH,
  AF_MAC_TS_DRAIN
} af_mac_touch_state_et;

typedef enum af_mac_scroll_phase
{
  AF_MAC_SCROLL_BEGIN = 1,
  AF_MAC_SCROLL_CHANGED = 2,
  AF_MAC_SCROLL_ENDED = 3
} af_mac_scroll_phase_et;

typedef enum af_mac_win_hit_kind
{
  AF_MAC_WIN_HIT_NONE = 0,
  AF_MAC_WIN_HIT_RESIZE_EDGE,
  AF_MAC_WIN_HIT_TITLEBAR,
  AF_MAC_WIN_HIT_INTERIOR
} af_mac_win_hit_kind_et;

typedef struct af_mac_win_rect
{
  double dX;
  double dY;
  double dW;
  double dH;
} af_mac_win_rect_st;

typedef struct af_mac_win_entry
{
  af_mac_win_rect_st stRect;
  int32 i32OwnerPid;
  uint32 u32Flags;
} af_mac_win_entry_st;

typedef struct af_mac_win_probe_opt
{
  double dX;
  double dY;
  int32 i32FilterPid; /* 0=顶层扫描；>0=仅匹配指定 AX 真实 PID */
} af_mac_win_probe_opt_st;

typedef struct af_mac_win_hit
{
  af_mac_win_hit_kind_et eKind;
  bool_t bOuterEdge; /* DM_TRUE=窗外外扩热区；DM_FALSE=窗内边缘 */
  bool_t bSnap;      /* DM_TRUE=需要把 LeftDown 磁吸到真实边框坐标 */
  double dSnapX;     /* 磁吸抓手 X */
  double dSnapY;     /* 磁吸抓手 Y */
  int32 i32HitPid;   /* 命中窗口所属 PID（0 表示未知/旧接口） */
} af_mac_win_hit_st;

typedef struct af_mac_touch_ev
{
  uint8 u8ContactId;    /* 0..9，或 0xFF 表示全局取消 */
  uint8 u8Phase;        /* AF_TOUCH_DOWN / MOVE / UP / CANCEL */
  double dX;            /* 全局逻辑坐标 X */
  double dY;            /* 全局逻辑坐标 Y */
  uint64 u64NowMs;      /* 单调递增毫秒时间戳 */
  bool_t bHitDraggable; /* AX 或窗口几何是否命中可拖拽控件/标题栏/缩放边 */
  bool_t bHasGrabPt;    /* DM_TRUE=LeftDown 落点使用 (dGrabX, dGrabY) */
  double dGrabX;        /* 磁吸抓手 X */
  double dGrabY;        /* 磁吸抓手 Y */
  bool_t bIsResizeEdge; /* DM_TRUE=命中窗口缩放边/角，按下前悬停切光标 */
} af_mac_touch_ev_st;

typedef struct af_mac_touch_scroll
{
  af_mac_scroll_phase_et ePhase;
  double dX;
  double dY;
  double dDx;
  double dDy;
  double dVelX;          /* pt/s，仅 ENDED 且 bInertia==DM_TRUE 时非零 */
  double dVelY;
  bool_t bInertia;       /* 仅 ENDED 时指示是否启动 60Hz 惯性衰减 */
  uint32 u32InertiaGen;  /* 仅 ENDED 且 bInertia==DM_TRUE 时递增的代次令牌 */
} af_mac_touch_scroll_st;

typedef struct af_mac_touch_emit
{
  void (*pfLeftClick)(dm_in double dX, dm_in double dY, dm_in int32 i32ClickState,
                      dm_io void *pvUser);
  void (*pfLeftDown)(dm_in double dX, dm_in double dY, dm_in bool_t bResizeEdge,
                     dm_in int32 i32ClickState, dm_io void *pvUser);
  void (*pfLeftDrag)(dm_in double dX, dm_in double dY, dm_io void *pvUser);
  void (*pfLeftUp)(dm_in double dX, dm_in double dY, dm_io void *pvUser);
  void (*pfRightClick)(dm_in double dX, dm_in double dY, dm_io void *pvUser);
  void (*pfScroll)(dm_in const af_mac_touch_scroll_st *pstScroll, dm_io void *pvUser);
  void (*pfStopInertia)(dm_io void *pvUser);
  void (*pfZoom)(dm_in double dX, dm_in double dY, dm_in int32 i32Steps, dm_io void *pvUser);
  void (*pfHoldTimer)(dm_in bool_t bStart, dm_in uint32 u32DelayMs, dm_in uint64 u64Token,
                      dm_io void *pvUser);
  void *pvUser;
} af_mac_touch_emit_st;

typedef struct af_mac_touch_slot
{
  bool_t bActive;
  double dDownX;
  double dDownY;
  double dX;
  double dY;
  uint64 u64LastMs;
} af_mac_touch_slot_st;

typedef struct af_mac_touch_vel_sample
{
  double dDx;
  double dDy;
  uint64 u64TsMs;
} af_mac_touch_vel_sample_st;

typedef struct af_mac_touch_fsm
{
  af_mac_touch_emit_st stEmit;
  af_mac_touch_state_et eState;
  af_mac_touch_slot_st astSlots[AF_MAC_TOUCH_MAX_SLOTS];
  uint8 u8ActiveCnt;

  /* 单指状态 */
  uint8 u8PrimaryId;
  bool_t bHitDraggable;
  bool_t bDragProbed;
  bool_t bHasGrabPt;
  bool_t bIsResizeEdge;
  bool_t bTapDragArmed;
  bool_t bBrakedInertia;
  double dStartX;
  double dStartY;
  double dGrabX;
  double dGrabY;
  double dLastX;
  double dLastY;
  uint64 u64StartMs;

  /* 单击/双击/三击/Tap-and-a-Half 历史 */
  uint8 u8LastTapCnt;    /* 0=无连击；1=刚单击；2=刚双击（三击后归 0，第 4 击回 1） */
  uint8 u8PendingTapCnt; /* 本次按下若轻点或拖移将使用的 clickState (1..3) */
  uint64 u64LastTapUpMs;
  double dLastTapX;
  double dLastTapY;

  /* 长按定时器防竞态令牌 */
  bool_t bHoldArmed;
  uint64 u64HoldToken;

  /* 双指状态 */
  uint8 u8TwoIdA;
  uint8 u8TwoIdB;
  bool_t bTwoTapStillValid;
  double dTwoStartCx;
  double dTwoStartCy;
  double dTwoLastCx;
  double dTwoLastCy;
  double dTwoStartDist;
  double dPinchAnchorDist;
  uint64 u64TwoStartMs;

  /* 滚动速度采样与惯性标志 */
  bool_t bInertiaActive;
  bool_t bInertiaFast;
  uint32 u32InertiaGen;
  double dScrollDist;
  uint64 u64ScrollStartMs;
  af_mac_touch_vel_sample_st astVel[AF_MAC_TOUCH_VEL_CAP];
  uint32 u32VelHead;
  uint32 u32VelCount;
} af_mac_touch_fsm_st;

bool_t af_mac_touch_role_is_draggable(dm_in const char *pcRole, dm_in const char *pcSubrole,
                                      dm_in bool_t bInWindowTitlebar);
bool_t af_mac_touch_role_blocks_inner_edge(dm_in const char *pcRole, dm_in const char *pcSubrole);
void af_mac_touch_probe_windows(dm_in const af_mac_win_rect_st *pstWins, dm_in uint32 u32WinCnt,
                                dm_in double dX, dm_in double dY, dm_out af_mac_win_hit_st *pstOut);
void af_mac_touch_probe_entries(dm_in const af_mac_win_entry_st *pstEntries, dm_in uint32 u32Cnt,
                                dm_in const af_mac_win_probe_opt_st *pstOpt,
                                dm_out af_mac_win_hit_st *pstOut);
bool_t af_mac_win_is_overlay(dm_in uint32 u32Flags);
bool_t af_mac_win_owner_ignored(dm_in const char *pcOwner);
bool_t af_mac_win_rect_valid(dm_in const af_mac_win_rect_st *pstRect);
bool_t af_mac_win_rect_covers(dm_in const af_mac_win_rect_st *pstRect, dm_in double dX,
                              dm_in double dY);
bool_t af_mac_win_rect_full_disp(dm_in const af_mac_win_rect_st *pstRect,
                                 dm_in const af_mac_win_rect_st *pstDisp);
bool_t af_mac_win_apply_hit(dm_in const af_mac_win_hit_st *pstHit, dm_in bool_t bBlocksInnerEdge,
                            dm_io af_mac_touch_ev_st *pstEv);

void af_mac_touch_fsm_init(dm_out af_mac_touch_fsm_st *pstFsm,
                           dm_in const af_mac_touch_emit_st *pstEmit);
bool_t af_mac_touch_fsm_needs_drag_probe(dm_in const af_mac_touch_fsm_st *pstFsm,
                                         dm_in const af_mac_touch_ev_st *pstEv,
                                         dm_out double *pdOutX, dm_out double *pdOutY);
void af_mac_touch_fsm_feed(dm_io af_mac_touch_fsm_st *pstFsm,
                           dm_in const af_mac_touch_ev_st *pstEv);
void af_mac_touch_fsm_on_hold_timer(dm_io af_mac_touch_fsm_st *pstFsm, dm_in uint64 u64Token,
                                    dm_in uint64 u64NowMs);
void af_mac_touch_fsm_notify_inertia_slow(dm_io af_mac_touch_fsm_st *pstFsm, dm_in uint32 u32Gen);
void af_mac_touch_fsm_notify_inertia_done(dm_io af_mac_touch_fsm_st *pstFsm, dm_in uint32 u32Gen);
uint8 af_mac_touch_fsm_active_count(dm_in const af_mac_touch_fsm_st *pstFsm);

#ifdef __cplusplus
}
#endif

#endif /* AF_MAC_TOUCH_FSM_H */
