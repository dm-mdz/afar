/**
 ******************************************************************************
 * @file    af_plat_touch.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-069 macOS 原生 AF_IN_TOUCH 胶水：AXUIElement 语义探测 + 栈动作缓冲 + GCD 独占惯性/长按 + CGEvent。
 ******************************************************************************
 */

#define DM_LOG_MOD "mac_touch"

#include <dm.h>
#include <dm/diag.h>
#include <dm/log.h>
#include "af_direct_proto.h"
#include "plat/af_mac_touch_fsm.h"
#include "plat/af_plat.h"
#include "plat/mac/af_plat_inject_int.h"
#include "plat/af_objc_undef.h"

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>

#include <math.h>
#include <pthread.h>
#include <string.h>
#include <unistd.h>

#define AF_MAC_INERTIA_TICK_MS   16ULL
#define AF_MAC_INERTIA_DT_SEC    0.016
#define AF_MAC_INERTIA_DECAY     0.92
#define AF_MAC_INERTIA_STOP_VEL  45.0
#define AF_MAC_CLICK_MOVE_US     2000u
#define AF_MAC_RESIZE_MOVE_US    12000u
#define AF_MAC_CLICK_HOLD_US     8000u
#define AF_MAC_ACT_CAP           16u

typedef enum af__mac_act_kind
{
  AF_ACT_LEFT_CLICK = 1, AF_ACT_LEFT_DOWN, AF_ACT_LEFT_DRAG, AF_ACT_LEFT_UP,
  AF_ACT_RIGHT_CLICK, AF_ACT_SCROLL, AF_ACT_ZOOM,
  AF_ACT_ARM_HOLD, AF_ACT_CANCEL_HOLD, AF_ACT_START_INERTIA, AF_ACT_STOP_INERTIA
} af__mac_act_kind_et;

typedef struct af__mac_act
{
  af__mac_act_kind_et eKind;
  double dX, dY;
  int32 i32Val;
  uint32 u32DelayOrGen;
  uint64 u64Token;
  af_mac_touch_scroll_st stScroll;
} af__mac_act_st;

typedef struct af__mac_act_buf
{
  af__mac_act_st astItems[AF_MAC_ACT_CAP];
  uint32 u32Cnt;
} af__mac_act_buf_st;

/* 仅在 g_oTouchQ 串行队列内独占读写，杜绝跨线程 TOCTOU 乱序 */
typedef struct af__mac_inertia_ctx
{
  bool_t bActive, bMomentumActive, bSlowNotified;
  uint32 u32Gen;
  double dX, dY, dVx, dVy, dRemX, dRemY;
} af__mac_inertia_ctx_st;

static pthread_mutex_t g_stTouchMtx = PTHREAD_MUTEX_INITIALIZER;
static bool_t g_bTouchFsmInited = DM_FALSE;
static af_mac_touch_fsm_st g_stTouchFsm;
static af__mac_inertia_ctx_st g_stInertia;
static double g_dScrollRemX = 0.0, g_dScrollRemY = 0.0;
static uint8 g_u8TouchQKey = 0u;
static dispatch_queue_t g_oTouchQ = nil;
static dispatch_source_t g_oHoldTimer = nil, g_oInertiaTimer = nil;
static uint64 g_u64HoldTimerToken = 0u;

extern void af_plat_inject_diag_read(dm_out af_plat_input_diag_st *pstOut);
extern void af_mac_click_state_reset(void);

typedef struct af__mac_touch_diag
{
  dm_diag_u64_st u64TouchEv, u64DragEv, u64ScrollEv, u64InjectFail;
  dm_diag_u64_st u64OverlaySkip, u64AxPenetrate;
  dm_diag_u64_st u64FailLogNs, u64L3UntilNs;
} af__mac_touch_diag_st;

static af__mac_touch_diag_st g_stTouchDiag;
static int64 g_i64TouchDragEvNum = 0;
static int64 g_i64TouchDragClick = 1;
static double g_dTouchDragX = 0.0, g_dTouchDragY = 0.0;

static void af__touch_note_fail(dm_in const char *pcOp)
{
  dm_diag_inc(&g_stTouchDiag.u64InjectFail);
  if (dm_diag_warn_allow(&g_stTouchDiag.u64FailLogNs, DM_DIAG_WARN_WIN_NS))
  { DM_LOG_WARN("mac_touch %s failed", pcOp); }
}

static bool_t af__touch_ev_ok(dm_in CGEventRef pEv, dm_in const char *pcOp)
{
  if (NULL != pEv) { return DM_TRUE; }
  af__touch_note_fail(pcOp);
  return DM_FALSE;
}

/* ============================ 锁内零阻塞动作记录 ============================ */

static void af__act_push(dm_io void *pvU, dm_in const af__mac_act_st *pstAct)
{
  af__mac_act_buf_st *pstBuf = (af__mac_act_buf_st *)pvU;
  if ((NULL != pstBuf) && (pstBuf->u32Cnt < AF_MAC_ACT_CAP)) { pstBuf->astItems[pstBuf->u32Cnt++] = *pstAct; }
}

static void af__act_push_pt(dm_io void *pvU, dm_in af__mac_act_kind_et eKind,
                            dm_in double dX, dm_in double dY, dm_in int32 i32Val)
{
  af__mac_act_st stA = {.eKind = eKind, .dX = dX, .dY = dY, .i32Val = i32Val};
  af__act_push(pvU, &stA);
}

static void af__rec_left_click(dm_in double dX, dm_in double dY, dm_in int32 i32Cs, dm_io void *pvU)
{ af__act_push_pt(pvU, AF_ACT_LEFT_CLICK, dX, dY, i32Cs); }
static void af__rec_left_down(dm_in double dX, dm_in double dY, dm_in bool_t bResizeEdge,
                              dm_in int32 i32ClickState, dm_io void *pvU)
{
  af__mac_act_st stA = {.eKind = AF_ACT_LEFT_DOWN, .dX = dX, .dY = dY,
                        .i32Val = i32ClickState, .u32DelayOrGen = bResizeEdge ? 1u : 0u};
  af__act_push(pvU, &stA);
}
static void af__rec_left_drag(dm_in double dX, dm_in double dY, dm_io void *pvU)
{ af__act_push_pt(pvU, AF_ACT_LEFT_DRAG, dX, dY, 0); }
static void af__rec_left_up(dm_in double dX, dm_in double dY, dm_io void *pvU)
{ af__act_push_pt(pvU, AF_ACT_LEFT_UP, dX, dY, 0); }
static void af__rec_right_click(dm_in double dX, dm_in double dY, dm_io void *pvU)
{ af__act_push_pt(pvU, AF_ACT_RIGHT_CLICK, dX, dY, 0); }
static void af__rec_zoom(dm_in double dX, dm_in double dY, dm_in int32 i32Steps, dm_io void *pvU)
{ af__act_push_pt(pvU, AF_ACT_ZOOM, dX, dY, i32Steps); }
static void af__rec_stop_inertia(dm_io void *pvU)
{ af__act_push_pt(pvU, AF_ACT_STOP_INERTIA, 0.0, 0.0, 0); }

static void af__rec_scroll(dm_in const af_mac_touch_scroll_st *pstSc, dm_io void *pvU)
{
  af__mac_act_st stA = {.eKind = AF_ACT_SCROLL, .stScroll = *pstSc};
  af__act_push(pvU, &stA);
  if ((AF_MAC_SCROLL_ENDED == pstSc->ePhase) && pstSc->bInertia)
  {
    af__mac_act_st stIn = {.eKind = AF_ACT_START_INERTIA, .u32DelayOrGen = pstSc->u32InertiaGen, .stScroll = *pstSc};
    af__act_push(pvU, &stIn);
  }
}

static void af__rec_hold_timer(dm_in bool_t bStart, dm_in uint32 u32DelayMs, dm_in uint64 u64Tok, dm_io void *pvU)
{
  af__mac_act_st stA = {.eKind = bStart ? AF_ACT_ARM_HOLD : AF_ACT_CANCEL_HOLD,
                        .u32DelayOrGen = u32DelayMs, .u64Token = u64Tok};
  af__act_push(pvU, &stA);
}

/* ============================ CGEvent 原语（全函数 <= 5 参） ============================ */

static void af__post_mouse_ev(dm_in CGEventType eType, dm_in CGMouseButton eBtn,
                              dm_in CGPoint stPt, dm_in int64 i64ClickState)
{
  CGEventSourceRef pSrc = (CGEventSourceRef)af_mac_hid_event_source();
  CGEventRef pEv = NULL;

  if (NULL == pSrc) { af__touch_note_fail("mouse_src"); return; }
  pEv = CGEventCreateMouseEvent(pSrc, eType, stPt, eBtn);
  if (!af__touch_ev_ok(pEv, "mouse_ev")) { return; }
  if (i64ClickState > 0) { CGEventSetIntegerValueField(pEv, kCGMouseEventClickState, (int64_t)i64ClickState); }
  CGEventSetFlags(pEv, (CGEventFlags)af_mac_hid_flags_state());
  af_mac_ptr_post_hid(pSrc, pEv, AF_MAC_PTR_EV_MOUSE);
  CFRelease(pEv);
}

static void af__post_touch_drag_ev(dm_in CGEventType eType, dm_in CGPoint stPt,
                                   dm_in int64 i64EvNum, dm_in int64 i64Dx, dm_in int64 i64Dy)
{
  CGEventSourceRef pSrc = (CGEventSourceRef)af_mac_hid_event_source();
  CGEventRef pEv = NULL;

  if (NULL == pSrc) { af__touch_note_fail("drag_src"); return; }
  pEv = CGEventCreateMouseEvent(pSrc, eType, stPt, kCGMouseButtonLeft);
  if (!af__touch_ev_ok(pEv, "drag_ev")) { return; }
  CGEventSetIntegerValueField(pEv, kCGMouseEventClickState, (int64_t)g_i64TouchDragClick);
  CGEventSetIntegerValueField(pEv, kCGMouseEventNumber, (int64_t)i64EvNum);
  if ((0 != i64Dx) || (0 != i64Dy))
  {
    CGEventSetIntegerValueField(pEv, kCGMouseEventDeltaX, (int64_t)i64Dx);
    CGEventSetIntegerValueField(pEv, kCGMouseEventDeltaY, (int64_t)i64Dy);
  }
  CGEventSetFlags(pEv, (CGEventFlags)af_mac_hid_flags_state());
  af_mac_ptr_post_hid(pSrc, pEv, AF_MAC_PTR_EV_DRAG);
  CFRelease(pEv);
}

static void af__post_click_ev(dm_in CGMouseButton eBtn, dm_in CGPoint stPt, dm_in int64 i64Cs)
{
  CGEventType eD = (kCGMouseButtonRight == eBtn) ? kCGEventRightMouseDown : kCGEventLeftMouseDown;
  CGEventType eU = (kCGMouseButtonRight == eBtn) ? kCGEventRightMouseUp : kCGEventLeftMouseUp;
  af__post_mouse_ev(kCGEventMouseMoved, kCGMouseButtonLeft, stPt, 0);
  usleep(AF_MAC_CLICK_MOVE_US);
  af__post_mouse_ev(eD, eBtn, stPt, i64Cs);
  usleep(AF_MAC_CLICK_HOLD_US);
  af__post_mouse_ev(eU, eBtn, stPt, i64Cs);
}

static void af__post_scroll_ev(dm_in CGPoint stPt, dm_in int32 i32Dx, dm_in int32 i32Dy,
                               dm_in int64 i64Phase, dm_in int64 i64Mom)
{
  CGEventSourceRef pSrc = (CGEventSourceRef)af_mac_hid_event_source();
  CGEventRef pEv = NULL;

  if (NULL == pSrc) { af__touch_note_fail("scroll_src"); return; }
  pEv = CGEventCreateScrollWheelEvent2(pSrc, kCGScrollEventUnitPixel, 2u, i32Dy, i32Dx, 0);
  if (!af__touch_ev_ok(pEv, "scroll_ev")) { return; }
  dm_diag_inc(&g_stTouchDiag.u64ScrollEv);
  CGEventSetLocation(pEv, stPt);
  CGEventSetIntegerValueField(pEv, kCGScrollWheelEventIsContinuous, 1);
  CGEventSetIntegerValueField(pEv, kCGScrollWheelEventScrollPhase, (int64_t)i64Phase);
  CGEventSetIntegerValueField(pEv, kCGScrollWheelEventMomentumPhase, (int64_t)i64Mom);
  CGEventSetFlags(pEv, (CGEventFlags)af_mac_hid_flags_state());
  af_mac_ptr_post_hid(pSrc, pEv, AF_MAC_PTR_EV_SCROLL);
  CFRelease(pEv);
}

static int32 af__extract_px(dm_io double *pdRem, dm_in double dDelta)
{
  double dWhole = 0.0;
  *pdRem += dDelta;
  dWhole = trunc(*pdRem);
  *pdRem -= dWhole;
  if (dWhole > 32767.0) { return 32767; }
  if (dWhole < -32768.0) { return -32768; }
  return (int32)dWhole;
}

static void af__post_zoom(dm_in CGPoint stPt, dm_in int32 i32Steps)
{
  af_mac_post_zoom((double)stPt.x, (double)stPt.y, i32Steps);
}

/* ============================ GCD 独占队列与锁外动作回放 ============================ */

static void af__replay_actions(dm_in const af__mac_act_buf_st *pstBuf);

static void af__touch_on_hold_tick(void)
{
  uint64 u64Tok = g_u64HoldTimerToken;
  af__mac_act_buf_st stBuf = {0};

  if (nil != g_oHoldTimer) { dispatch_source_set_timer(g_oHoldTimer, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0u); }
  pthread_mutex_lock(&g_stTouchMtx);
  g_stTouchFsm.stEmit.pvUser = &stBuf;
  af_mac_touch_fsm_on_hold_timer(&g_stTouchFsm, u64Tok, dm_hrtime() / 1000000ULL);
  g_stTouchFsm.stEmit.pvUser = NULL;
  pthread_mutex_unlock(&g_stTouchMtx);
  af__replay_actions(&stBuf);
}

static void af__inertia_stop_on_q(void)
{
  bool_t bNeedEnd = g_stInertia.bMomentumActive;
  CGPoint stEndPt = CGPointMake(g_stInertia.dX, g_stInertia.dY);

  g_stInertia.bActive = DM_FALSE;
  g_stInertia.bMomentumActive = DM_FALSE;
  if (nil != g_oInertiaTimer)
  { dispatch_source_set_timer(g_oInertiaTimer, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0u); }
  if (bNeedEnd) { af__post_scroll_ev(stEndPt, 0, 0, 0, (int64)kCGMomentumScrollPhaseEnd); }
}

static void af__touch_on_inertia_tick(void)
{
  int32 i32Dx = 0, i32Dy = 0;
  double dSpeed = 0.0;
  CGPoint stPt = CGPointZero;

  if (!g_stInertia.bActive)
  {
    af__inertia_stop_on_q();
    return;
  }
  stPt = CGPointMake(g_stInertia.dX, g_stInertia.dY);
  i32Dx = af__extract_px(&g_stInertia.dRemX, g_stInertia.dVx * AF_MAC_INERTIA_DT_SEC);
  i32Dy = af__extract_px(&g_stInertia.dRemY, g_stInertia.dVy * AF_MAC_INERTIA_DT_SEC);
  g_stInertia.dVx *= AF_MAC_INERTIA_DECAY;
  g_stInertia.dVy *= AF_MAC_INERTIA_DECAY;
  dSpeed = hypot(g_stInertia.dVx, g_stInertia.dVy);
  if (dSpeed < AF_MAC_INERTIA_STOP_VEL)
  {
    uint32 u32Gen = g_stInertia.u32Gen;
    af__inertia_stop_on_q();
    pthread_mutex_lock(&g_stTouchMtx);
    af_mac_touch_fsm_notify_inertia_done(&g_stTouchFsm, u32Gen);
    pthread_mutex_unlock(&g_stTouchMtx);
    return;
  }
  if ((!g_stInertia.bSlowNotified) && (dSpeed < AF_MAC_TOUCH_BRAKE_MIN_VEL))
  {
    uint32 u32Gen = g_stInertia.u32Gen;
    g_stInertia.bSlowNotified = DM_TRUE;
    pthread_mutex_lock(&g_stTouchMtx);
    af_mac_touch_fsm_notify_inertia_slow(&g_stTouchFsm, u32Gen);
    pthread_mutex_unlock(&g_stTouchMtx);
  }
  af__post_scroll_ev(stPt, i32Dx, i32Dy, 0,
                     g_stInertia.bMomentumActive ? (int64)kCGMomentumScrollPhaseContinue
                                                 : (int64)kCGMomentumScrollPhaseBegin);
  g_stInertia.bMomentumActive = DM_TRUE;
}

static void af__touch_init_timers(void)
{
  static dispatch_once_t tOnce;
  dispatch_once(&tOnce, ^{
    dispatch_queue_attr_t oAttr = dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
    g_oTouchQ = dispatch_queue_create("com.afar.inject.touch", oAttr);
    dispatch_queue_set_specific(g_oTouchQ, &g_u8TouchQKey, (void *)&g_u8TouchQKey, NULL);
    g_oHoldTimer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0u, 0u, g_oTouchQ);
    dispatch_source_set_event_handler(g_oHoldTimer, ^{ af__touch_on_hold_tick(); });
    dispatch_source_set_timer(g_oHoldTimer, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0u);
    dispatch_resume(g_oHoldTimer);
    g_oInertiaTimer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0u, 0u, g_oTouchQ);
    dispatch_source_set_event_handler(g_oInertiaTimer, ^{ af__touch_on_inertia_tick(); });
    dispatch_source_set_timer(g_oInertiaTimer, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0u);
    dispatch_resume(g_oInertiaTimer);
  });
}

static void af__run_on_touch_q_sync(dm_in dispatch_block_t oBlk)
{
  af__touch_init_timers();
  if (NULL != dispatch_get_specific(&g_u8TouchQKey)) { oBlk(); }
  else { dispatch_sync(g_oTouchQ, oBlk); }
}

static void af__replay_scroll(dm_in const af_mac_touch_scroll_st *pstSc)
{
  CGPoint stPt = CGPointMake(pstSc->dX, pstSc->dY);
  int32 i32Dx = 0, i32Dy = 0;

  if ((AF_MAC_SCROLL_BEGIN != pstSc->ePhase) && (AF_MAC_SCROLL_CHANGED != pstSc->ePhase))
  {
    af__post_scroll_ev(stPt, 0, 0, (int64)kCGScrollPhaseEnded, 0);
    return;
  }
  if (AF_MAC_SCROLL_BEGIN == pstSc->ePhase)
  {
    g_dScrollRemX = 0.0;
    g_dScrollRemY = 0.0;
    af__post_mouse_ev(kCGEventMouseMoved, kCGMouseButtonLeft, stPt, 0);
  }
  i32Dx = af__extract_px(&g_dScrollRemX, pstSc->dDx);
  i32Dy = af__extract_px(&g_dScrollRemY, pstSc->dDy);
  if (AF_MAC_SCROLL_BEGIN == pstSc->ePhase) { af__post_scroll_ev(stPt, i32Dx, i32Dy, (int64)kCGScrollPhaseBegan, 0); }
  else if ((0 != i32Dx) || (0 != i32Dy)) { af__post_scroll_ev(stPt, i32Dx, i32Dy, (int64)kCGScrollPhaseChanged, 0); }
}

static void af__replay_timer_act(dm_in const af__mac_act_st *pstA)
{
  af__touch_init_timers();
  if ((AF_ACT_ARM_HOLD == pstA->eKind) || (AF_ACT_CANCEL_HOLD == pstA->eKind))
  {
    bool_t bArm = (AF_ACT_ARM_HOLD == pstA->eKind) ? DM_TRUE : DM_FALSE;
    uint32 u32Ms = pstA->u32DelayOrGen;
    uint64 u64Tok = pstA->u64Token;
    dispatch_async(g_oTouchQ, ^{
      g_u64HoldTimerToken = u64Tok;
      dispatch_time_t tS = bArm ? dispatch_time(DISPATCH_TIME_NOW, (int64_t)((uint64)u32Ms * NSEC_PER_MSEC))
                                : DISPATCH_TIME_FOREVER;
      dispatch_source_set_timer(g_oHoldTimer, tS, DISPATCH_TIME_FOREVER, 5ULL * NSEC_PER_MSEC);
    });
  }
  else if (AF_ACT_STOP_INERTIA == pstA->eKind)
  { af__run_on_touch_q_sync(^{ af__inertia_stop_on_q(); }); }
  else if (AF_ACT_START_INERTIA == pstA->eKind)
  {
    af_mac_touch_scroll_st stSc = pstA->stScroll;
    uint32 u32Gen = pstA->u32DelayOrGen;
    dispatch_async(g_oTouchQ, ^{
      af__inertia_stop_on_q();
      g_stInertia = (af__mac_inertia_ctx_st){DM_TRUE, DM_FALSE, DM_FALSE, u32Gen, stSc.dX, stSc.dY, stSc.dVelX, stSc.dVelY, 0.0, 0.0};
      dispatch_source_set_timer(g_oInertiaTimer,
                                dispatch_time(DISPATCH_TIME_NOW, (int64_t)(AF_MAC_INERTIA_TICK_MS * NSEC_PER_MSEC)),
                                AF_MAC_INERTIA_TICK_MS * NSEC_PER_MSEC, 2ULL * NSEC_PER_MSEC);
    });
  }
}

static void af__replay_one(dm_in const af__mac_act_st *pstA)
{
  CGPoint stPt = CGPointMake(pstA->dX, pstA->dY);

  if (AF_ACT_LEFT_CLICK == pstA->eKind) { af__post_click_ev(kCGMouseButtonLeft, stPt, (int64)pstA->i32Val); }
  else if (AF_ACT_LEFT_DOWN == pstA->eKind)
  {
    af__post_mouse_ev(kCGEventMouseMoved, kCGMouseButtonLeft, stPt, 0);
    usleep((0u != pstA->u32DelayOrGen) ? AF_MAC_RESIZE_MOVE_US : AF_MAC_CLICK_MOVE_US);
    g_i64TouchDragClick = (pstA->i32Val > 0) ? (int64)pstA->i32Val : 1;
    g_i64TouchDragEvNum++;
    g_dTouchDragX = pstA->dX;
    g_dTouchDragY = pstA->dY;
    af__post_touch_drag_ev(kCGEventLeftMouseDown, stPt, g_i64TouchDragEvNum, 0, 0);
  }
  else if (AF_ACT_LEFT_DRAG == pstA->eKind)
  {
    int64 i64Dx = (int64)llround(pstA->dX - g_dTouchDragX);
    int64 i64Dy = (int64)llround(pstA->dY - g_dTouchDragY);
    g_dTouchDragX = pstA->dX;
    g_dTouchDragY = pstA->dY;
    dm_diag_inc(&g_stTouchDiag.u64DragEv);
    af__post_touch_drag_ev(kCGEventLeftMouseDragged, stPt, g_i64TouchDragEvNum, i64Dx, i64Dy);
  }
  else if (AF_ACT_LEFT_UP == pstA->eKind)
  {
    af__post_touch_drag_ev(kCGEventLeftMouseUp, stPt, g_i64TouchDragEvNum, 0, 0);
    g_i64TouchDragClick = 1;
  }
  else if (AF_ACT_RIGHT_CLICK == pstA->eKind) { af__post_click_ev(kCGMouseButtonRight, stPt, 1); }
  else if (AF_ACT_SCROLL == pstA->eKind) { af__replay_scroll(&pstA->stScroll); }
  else if (AF_ACT_ZOOM == pstA->eKind) { af__post_zoom(stPt, pstA->i32Val); }
  else { af__replay_timer_act(pstA); }
}

static void af__replay_actions(dm_in const af__mac_act_buf_st *pstBuf)
{
  uint32 i = 0u;
  for (i = 0u; i < pstBuf->u32Cnt; i++) { af__replay_one(&pstBuf->astItems[i]); }
}

void af_plat_inject_touch(dm_in const af_inject_touch_st *pstEv)
{
  static const af_mac_touch_emit_st kEmit = {af__rec_left_click, af__rec_left_down, af__rec_left_drag,
                                             af__rec_left_up, af__rec_right_click, af__rec_scroll,
                                             af__rec_stop_inertia, af__rec_zoom, af__rec_hold_timer, NULL};
  bool_t bNeedProbe = DM_FALSE;
  double dProbeX = 0.0, dProbeY = 0.0;
  af__mac_act_buf_st stBuf = {0};
  af_mac_touch_ev_st stEv;

  if (NULL == pstEv) { return; }
  dm_diag_inc(&g_stTouchDiag.u64TouchEv);
  if ((0xFFu == pstEv->u8ContactId) && (AF_TOUCH_CANCEL == pstEv->u8Phase))
  {
    DM_LOG_INFO("mac_touch stop: ev=%llu drag=%llu scroll=%llu overlay_skip=%llu ax_pen=%llu fail=%llu",
                (unsigned long long)dm_diag_load(&g_stTouchDiag.u64TouchEv), (unsigned long long)dm_diag_load(&g_stTouchDiag.u64DragEv),
                (unsigned long long)dm_diag_load(&g_stTouchDiag.u64ScrollEv), (unsigned long long)dm_diag_load(&g_stTouchDiag.u64OverlaySkip),
                (unsigned long long)dm_diag_load(&g_stTouchDiag.u64AxPenetrate), (unsigned long long)dm_diag_load(&g_stTouchDiag.u64InjectFail));
    af_mac_click_state_reset();
  }
  stEv = (af_mac_touch_ev_st){.u8ContactId = pstEv->u8ContactId, .u8Phase = pstEv->u8Phase,
                              .dX = pstEv->dX, .dY = pstEv->dY, .u64NowMs = dm_hrtime() / 1000000ULL};
  pthread_mutex_lock(&g_stTouchMtx);
  if (!g_bTouchFsmInited)
  {
    af_mac_touch_fsm_init(&g_stTouchFsm, &kEmit);
    g_bTouchFsmInited = DM_TRUE;
  }
  bNeedProbe = af_mac_touch_fsm_needs_drag_probe(&g_stTouchFsm, &stEv, &dProbeX, &dProbeY);
  pthread_mutex_unlock(&g_stTouchMtx);
  if (bNeedProbe)
  {
    af_mac_touch_probe_meta_st stMeta = {0};
    af_mac_touch_probe_target(dProbeX, dProbeY, &stEv,
                              dm_diag_l3_enabled(&g_stTouchDiag.u64L3UntilNs), &stMeta);
    if (stMeta.u32OverlayHitCnt > 0u)
    {
      dm_diag_add(&g_stTouchDiag.u64OverlaySkip, (uint64)stMeta.u32OverlayHitCnt);
    }
    if (stMeta.bAxPenetrated) { dm_diag_inc(&g_stTouchDiag.u64AxPenetrate); }
    if (stMeta.bAxPermDenied) { af__touch_note_fail("ax_permission"); }
  }
  stEv.u64NowMs = dm_hrtime() / 1000000ULL;
  pthread_mutex_lock(&g_stTouchMtx);
  g_stTouchFsm.stEmit.pvUser = &stBuf;
  af_mac_touch_fsm_feed(&g_stTouchFsm, &stEv);
  g_stTouchFsm.stEmit.pvUser = NULL;
  pthread_mutex_unlock(&g_stTouchMtx);
  af__replay_actions(&stBuf);
}

void af_plat_input_diag_get(dm_out af_plat_input_diag_st *pstOut)
{
  if (NULL == pstOut) { return; }
  memset(pstOut, 0, sizeof(*pstOut));
  af_plat_inject_diag_read(pstOut);
  pstOut->u64DragEv += dm_diag_load(&g_stTouchDiag.u64DragEv);
  pstOut->u64ScrollEv += dm_diag_load(&g_stTouchDiag.u64ScrollEv);
  pstOut->u64TouchEv += dm_diag_load(&g_stTouchDiag.u64TouchEv);
  pstOut->u64InjectFail += dm_diag_load(&g_stTouchDiag.u64InjectFail);
  pstOut->u64OverlaySkip += dm_diag_load(&g_stTouchDiag.u64OverlaySkip);
  pstOut->u64AxPenetrate += dm_diag_load(&g_stTouchDiag.u64AxPenetrate);
  pstOut->bTraceActive = dm_diag_l3_enabled(&g_stTouchDiag.u64L3UntilNs);
}

int af_plat_trace_set(dm_in const char *pcTarget, dm_in uint32 u32Sec)
{
  bool_t bOff = ((NULL == pcTarget) || (0 == strcmp(pcTarget, "off"))) ? DM_TRUE : DM_FALSE;
  uint32 u32Eff = 0u;
  if ((!bOff) && (0 != strcmp(pcTarget, "mac_touch")) && (0 != strcmp(pcTarget, "all")))
  { return DM_INVALID; }
  u32Eff = bOff ? 0u : ((u32Sec > DM_DIAG_L3_MAX_SEC) ? DM_DIAG_L3_MAX_SEC : u32Sec);
  dm_diag_l3_arm(&g_stTouchDiag.u64L3UntilNs, u32Eff);
  DM_LOG_INFO("mac_touch trace %s (%us)", (0u == u32Eff) ? "disabled" : "armed", u32Eff);
  return DM_SUCCESS;
}
