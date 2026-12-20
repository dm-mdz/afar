/**
 ******************************************************************************
 * @file    af_plat_inject.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   macOS 极薄键鼠/Pencil/Unicode 注入与辅助功能/安全输入平台适配（DD v2.1 §6.2）。
 ******************************************************************************
 */

#define DM_LOG_MOD "mac_inject"

#include <dm.h>
#include <dm/diag.h>
#include <dm/log.h>
#include "af_direct_proto.h"
#include "plat/af_plat.h"
#include "plat/mac/af_plat_inject_int.h"
#include "plat/af_objc_undef.h"

#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

/* ============================ 权限、显示器边界与安全输入 ============================ */

bool_t af_plat_perm_accessibility(void)
{
  return AXIsProcessTrusted() ? DM_TRUE : DM_FALSE;
}

void af_plat_request_screen_capture(void)
{
  (void)CGRequestScreenCaptureAccess();
}

void af_plat_request_accessibility(void)
{
  const void *apKeys[1] = {kAXTrustedCheckOptionPrompt};
  const void *apVals[1] = {kCFBooleanTrue};
  CFDictionaryRef pOpts = CFDictionaryCreate(kCFAllocatorDefault, apKeys, apVals, 1,
                                             &kCFTypeDictionaryKeyCallBacks,
                                             &kCFTypeDictionaryValueCallBacks);
  if (NULL != pOpts)
  {
    (void)AXIsProcessTrustedWithOptions(pOpts);
    CFRelease(pOpts);
  }
}

bool_t af_plat_disp_bounds(dm_in uint32 u32DispId, dm_out af_rect_f_st *pstOut)
{
  CGRect stRect;

  if ((0u == u32DispId) || (NULL == pstOut)) { return DM_FALSE; }
  stRect = CGDisplayBounds((CGDirectDisplayID)u32DispId);
  if (CGRectIsEmpty(stRect)) { return DM_FALSE; }
  *pstOut = (af_rect_f_st){(double)stRect.origin.x, (double)stRect.origin.y,
                           (double)stRect.size.width, (double)stRect.size.height};
  return DM_TRUE;
}

bool_t af_plat_cursor_pos(dm_out double *pdX, dm_out double *pdY)
{
  CGEventRef pEv = NULL;
  CGPoint stPt;

  if ((NULL == pdX) || (NULL == pdY)) { return DM_FALSE; }
  pEv = CGEventCreate(NULL);
  if (NULL == pEv) { return DM_FALSE; }
  stPt = CGEventGetLocation(pEv);
  CFRelease(pEv);
  *pdX = (double)stPt.x;
  *pdY = (double)stPt.y;
  return DM_TRUE;
}

bool_t af_plat_is_secure_input(void)
{
  return IsSecureEventInputEnabled() ? DM_TRUE : DM_FALSE;
}

/* ============================ 鼠标与滚轮注入 ============================ */

#define AF_MAC_CLICK_WINDOW_MS 500ULL
#define AF_MAC_CLICK_RADIUS_PT 6.0
#define AF_MAC_SCROLL_IDLE_MS  160ULL
#define AF_MAC_ALIGN_DIST2_PT  4.0

typedef struct af__mac_inj_diag
{
  dm_diag_u64_st u64MouseEv;
  dm_diag_u64_st u64DragEv;
  dm_diag_u64_st u64ScrollEv;
  dm_diag_u64_st u64KeyEv;
  dm_diag_u64_st u64InjectFail;
  dm_diag_u64_st u64WarnNs;
  dm_diag_u64_st u64AxChkNs;
} af__mac_inj_diag_st;

typedef struct af__mac_click_state
{
  bool_t bHasLast;
  uint8 u8LastBtn;
  double dLastX;
  double dLastY;
  uint64 u64LastDownMs;
  int64 i64Count;
  int64 i64DragClick;
  int64 i64EventNum;
  bool_t bHasLastPos;
  double dPosX;
  double dPosY;
} af__mac_click_state_st;

typedef struct af__mac_scroll_state
{
  bool_t bActive;
  uint64 u64LastMs;
  uint64 u64Gen;
  uint64 u64LastFlags;
} af__mac_scroll_state_st;

static pthread_mutex_t g_stAfMacPtrMtx = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uintptr_t g_uptrAfMacHidSrc = 0u;
static af_mac_ptr_ev_hook_fn g_pfMacPtrHook = NULL;
static bool_t g_bMacHidFlagsOverride = DM_FALSE;
static uint64 g_u64MacHidFlagsOverride = 0u;
static af__mac_inj_diag_st g_stAfMacInjDiag;
static af__mac_click_state_st g_stAfMacClick;
static pthread_mutex_t g_stAfMacScrollMtx = PTHREAD_MUTEX_INITIALIZER;
static af__mac_scroll_state_st g_stAfMacScroll;
static dispatch_queue_t g_oScrollQ = nil;
static dispatch_source_t g_oScrollTimer = nil;
static uint64 g_u64ScrollTimerGen = 0u;

void *af_mac_hid_event_source(void)
{
  uintptr_t uSrc = atomic_load_explicit(&g_uptrAfMacHidSrc, memory_order_acquire);
  CGEventSourceRef pSrc = NULL;

  if (0u != uSrc) { return (void *)uSrc; }
  pthread_mutex_lock(&g_stAfMacPtrMtx);
  uSrc = atomic_load_explicit(&g_uptrAfMacHidSrc, memory_order_relaxed);
  if (0u == uSrc)
  {
    pSrc = CGEventSourceCreate(kCGEventSourceStateHIDSystemState);
    if (NULL != pSrc)
    {
      uSrc = (uintptr_t)pSrc;
      atomic_store_explicit(&g_uptrAfMacHidSrc, uSrc, memory_order_release);
    }
  }
  pthread_mutex_unlock(&g_stAfMacPtrMtx);
  return (void *)uSrc;
}

uint64 af_mac_hid_flags_state(void)
{
  bool_t bOv = DM_FALSE;
  uint64 u64Flags = 0u;

  pthread_mutex_lock(&g_stAfMacPtrMtx);
  bOv = g_bMacHidFlagsOverride;
  u64Flags = g_u64MacHidFlagsOverride;
  pthread_mutex_unlock(&g_stAfMacPtrMtx);
  if (bOv) { return u64Flags; }
  return (uint64)CGEventSourceFlagsState(kCGEventSourceStateHIDSystemState);
}

void af_mac_inject_set_ptr_hook(dm_in af_mac_ptr_ev_hook_fn pfHook)
{
  pthread_mutex_lock(&g_stAfMacPtrMtx);
  g_pfMacPtrHook = pfHook;
  pthread_mutex_unlock(&g_stAfMacPtrMtx);
}

void af_mac_inject_set_hid_flags_override(dm_in bool_t bEnable, dm_in uint64 u64Flags)
{
  pthread_mutex_lock(&g_stAfMacPtrMtx);
  g_bMacHidFlagsOverride = bEnable;
  g_u64MacHidFlagsOverride = u64Flags;
  pthread_mutex_unlock(&g_stAfMacPtrMtx);
}

void af_mac_ptr_post_hid(dm_in void *pvSrc, dm_in void *pvEv,
                         dm_in af_mac_ptr_ev_kind_et eKind)
{
  af_mac_ptr_ev_hook_fn pfHook = NULL;
  CGEventRef pEv = (CGEventRef)pvEv;

  if (NULL == pEv) { return; }
  pthread_mutex_lock(&g_stAfMacPtrMtx);
  pfHook = g_pfMacPtrHook;
  pthread_mutex_unlock(&g_stAfMacPtrMtx);
  if (NULL != pfHook)
  {
    af_mac_ptr_ev_info_st stInfo;
    CGPoint stPt = CGEventGetLocation(pEv);

    memset(&stInfo, 0, sizeof(stInfo));
    stInfo.eKind = eKind;
    stInfo.u32CgType = (uint32)CGEventGetType(pEv);
    stInfo.bNonNullSrc = (NULL != pvSrc) ? DM_TRUE : DM_FALSE;
    stInfo.i32SrcStateId = (NULL != pvSrc)
                               ? (int32)CGEventSourceGetSourceStateID((CGEventSourceRef)pvSrc)
                               : -2;
    stInfo.u32Tap = (uint32)kCGHIDEventTap;
    stInfo.u64Flags = (uint64)CGEventGetFlags(pEv);
    stInfo.dX = (double)stPt.x;
    stInfo.dY = (double)stPt.y;
    if (AF_MAC_PTR_EV_SCROLL == eKind)
    {
      stInfo.i32Dx = (int32)CGEventGetIntegerValueField(pEv, kCGScrollWheelEventPointDeltaAxis2);
      stInfo.i32Dy = (int32)CGEventGetIntegerValueField(pEv, kCGScrollWheelEventPointDeltaAxis1);
      stInfo.i64Phase = (int64)CGEventGetIntegerValueField(pEv, kCGScrollWheelEventScrollPhase);
      stInfo.i64MomPhase =
          (int64)CGEventGetIntegerValueField(pEv, kCGScrollWheelEventMomentumPhase);
    }
    pfHook(&stInfo);
    return;
  }
  CGEventPost(kCGHIDEventTap, pEv);
}

void af_mac_inj_inc_key(void)
{
  dm_diag_inc(&g_stAfMacInjDiag.u64KeyEv);
}

void af_mac_inj_note_fail(dm_in const char *pcOp)
{
  dm_diag_inc(&g_stAfMacInjDiag.u64InjectFail);
  if (dm_diag_warn_allow(&g_stAfMacInjDiag.u64WarnNs, DM_DIAG_WARN_WIN_NS))
  {
    DM_LOG_WARN("mac_inject %s failed (ax=%d)", pcOp, AXIsProcessTrusted() ? 1 : 0);
  }
}

void af_mac_inj_check_ax(void)
{
  if ((!dm_diag_warn_allow(&g_stAfMacInjDiag.u64AxChkNs, DM_DIAG_WARN_WIN_NS)) ||
      AXIsProcessTrusted())
  { return; }
  dm_diag_inc(&g_stAfMacInjDiag.u64InjectFail);
  DM_LOG_WARN("mac_inject accessibility permission denied");
}

void af_plat_inject_diag_read(dm_out af_plat_input_diag_st *pstOut)
{
  if (NULL == pstOut) { return; }
  pstOut->u64MouseEv = dm_diag_load(&g_stAfMacInjDiag.u64MouseEv);
  pstOut->u64DragEv = dm_diag_load(&g_stAfMacInjDiag.u64DragEv);
  pstOut->u64ScrollEv = dm_diag_load(&g_stAfMacInjDiag.u64ScrollEv);
  pstOut->u64KeyEv = dm_diag_load(&g_stAfMacInjDiag.u64KeyEv);
  pstOut->u64InjectFail = dm_diag_load(&g_stAfMacInjDiag.u64InjectFail);
}

void af_mac_click_state_reset(void)
{
  DM_LOG_INFO("mac_inject reset: mouse=%llu drag=%llu scroll=%llu kbd=%llu fail=%llu",
              (unsigned long long)dm_diag_load(&g_stAfMacInjDiag.u64MouseEv),
              (unsigned long long)dm_diag_load(&g_stAfMacInjDiag.u64DragEv),
              (unsigned long long)dm_diag_load(&g_stAfMacInjDiag.u64ScrollEv),
              (unsigned long long)dm_diag_load(&g_stAfMacInjDiag.u64KeyEv),
              (unsigned long long)dm_diag_load(&g_stAfMacInjDiag.u64InjectFail));
  memset(&g_stAfMacClick, 0, sizeof(g_stAfMacClick));
  pthread_mutex_lock(&g_stAfMacScrollMtx);
  g_stAfMacScroll.bActive = DM_FALSE;
  g_stAfMacScroll.u64LastMs = 0u;
  g_stAfMacScroll.u64LastFlags = 0u;
  g_stAfMacScroll.u64Gen++;
  pthread_mutex_unlock(&g_stAfMacScrollMtx);
  af_plat_inject_flags(0u);
}

int64 af_mac_click_state_next(dm_in uint8 u8Kind, dm_in uint8 u8Btn, dm_in double dX,
                              dm_in double dY, dm_in uint64 u64NowMs)
{
  double dDx = dX - g_stAfMacClick.dLastX;
  double dDy = dY - g_stAfMacClick.dLastY;
  double dDist2 = (dDx * dDx) + (dDy * dDy);
  double dMax2 = AF_MAC_CLICK_RADIUS_PT * AF_MAC_CLICK_RADIUS_PT;

  if (1u == u8Kind)
  {
    bool_t bSameBtn = g_stAfMacClick.bHasLast && (g_stAfMacClick.u8LastBtn == u8Btn);
    bool_t bInTime = (u64NowMs >= g_stAfMacClick.u64LastDownMs) &&
                     ((u64NowMs - g_stAfMacClick.u64LastDownMs) <= AF_MAC_CLICK_WINDOW_MS);
    if (bSameBtn && bInTime && (dDist2 <= dMax2))
    {
      g_stAfMacClick.i64Count = (g_stAfMacClick.i64Count < 3) ? (g_stAfMacClick.i64Count + 1) : 1;
    }
    else
    {
      g_stAfMacClick.i64Count = 1;
    }
    g_stAfMacClick.bHasLast = DM_TRUE;
    g_stAfMacClick.u8LastBtn = u8Btn;
    g_stAfMacClick.dLastX = dX;
    g_stAfMacClick.dLastY = dY;
    g_stAfMacClick.u64LastDownMs = u64NowMs;
    return g_stAfMacClick.i64Count;
  }
  if (2u == u8Kind)
  {
    if (g_stAfMacClick.bHasLast && (g_stAfMacClick.u8LastBtn == u8Btn) &&
        (g_stAfMacClick.i64Count > 0))
    {
      return g_stAfMacClick.i64Count;
    }
    return 1;
  }
  if ((3u == u8Kind) && g_stAfMacClick.bHasLast && (dDist2 > dMax2))
  {
    g_stAfMacClick.bHasLast = DM_FALSE;
  }
  return 0;
}

static CGEventType af__mouse_event_type(dm_in uint8 u8Kind, dm_in uint8 u8Btn,
                                        dm_out CGMouseButton *peBtn)
{
  static const CGEventType kMap[4][3] = {
      {kCGEventMouseMoved, kCGEventMouseMoved, kCGEventMouseMoved},
      {kCGEventLeftMouseDown, kCGEventRightMouseDown, kCGEventOtherMouseDown},
      {kCGEventLeftMouseUp, kCGEventRightMouseUp, kCGEventOtherMouseUp},
      {kCGEventLeftMouseDragged, kCGEventRightMouseDragged, kCGEventOtherMouseDragged}};
  uint8 u8Col = (1u == u8Btn) ? 1u : ((u8Btn >= 2u) ? 2u : 0u);

  *peBtn = (1u == u8Btn) ? kCGMouseButtonRight
                         : ((u8Btn >= 2u) ? (CGMouseButton)u8Btn : kCGMouseButtonLeft);
  return (u8Kind <= 3u) ? kMap[u8Kind][u8Col] : kCGEventMouseMoved;
}

static void af__mac_mouse_align_move(dm_in const af_inject_mouse_st *pstEv)
{
  double dDx = pstEv->dX - g_stAfMacClick.dPosX;
  double dDy = pstEv->dY - g_stAfMacClick.dPosY;
  CGEventSourceRef pSrc = NULL;
  CGEventRef pMove = NULL;

  if ((!g_stAfMacClick.bHasLastPos) || (((dDx * dDx) + (dDy * dDy)) < AF_MAC_ALIGN_DIST2_PT))
  { return; }
  pSrc = (CGEventSourceRef)af_mac_hid_event_source();
  if (NULL == pSrc) { af_mac_inj_note_fail("mouse_src"); return; }
  pMove = CGEventCreateMouseEvent(pSrc, kCGEventMouseMoved, CGPointMake(pstEv->dX, pstEv->dY),
                                  kCGMouseButtonLeft);
  if (NULL != pMove)
  {
    CGEventSetFlags(pMove, (CGEventFlags)pstEv->u64Flags);
    af_mac_ptr_post_hid(pSrc, pMove, AF_MAC_PTR_EV_MOUSE);
    CFRelease(pMove);
  }
}

static int64 af__mac_mouse_update_click(dm_in const af_inject_mouse_st *pstEv)
{
  uint64 u64NowMs = dm_hrtime() / 1000000ULL;
  int64 i64Click = af_mac_click_state_next(pstEv->u8Kind, pstEv->u8Btn, pstEv->dX, pstEv->dY,
                                           u64NowMs);

  if (1u == pstEv->u8Kind)
  {
    g_stAfMacClick.i64EventNum++;
    g_stAfMacClick.i64DragClick = i64Click;
    return i64Click;
  }
  if (3u == pstEv->u8Kind)
  {
    dm_diag_inc(&g_stAfMacInjDiag.u64DragEv);
    return (g_stAfMacClick.i64DragClick > 0) ? g_stAfMacClick.i64DragClick : 1;
  }
  if (g_stAfMacClick.bHasLast)
  {
    double dDx = pstEv->dX - g_stAfMacClick.dLastX;
    double dDy = pstEv->dY - g_stAfMacClick.dLastY;
    if (((dDx * dDx) + (dDy * dDy)) > (AF_MAC_CLICK_RADIUS_PT * AF_MAC_CLICK_RADIUS_PT))
    { g_stAfMacClick.bHasLast = DM_FALSE; }
  }
  g_stAfMacClick.i64DragClick = 0;
  return (i64Click > 0) ? i64Click : 1;
}

void af_plat_inject_mouse(dm_in const af_inject_mouse_st *pstEv)
{
  CGMouseButton eBtn = kCGMouseButtonLeft;
  CGEventType eType = kCGEventMouseMoved;
  CGEventSourceRef pSrc = NULL;
  CGEventRef pEv = NULL;

  if ((NULL == pstEv) || (pstEv->u8Btn >= 5u)) { return; }
  dm_diag_inc(&g_stAfMacInjDiag.u64MouseEv);
  if (1u == pstEv->u8Kind)
  {
    af_mac_inj_check_ax();
    af__mac_mouse_align_move(pstEv);
  }
  pSrc = (CGEventSourceRef)af_mac_hid_event_source();
  if (NULL == pSrc) { af_mac_inj_note_fail("mouse_src"); return; }
  eType = af__mouse_event_type(pstEv->u8Kind, pstEv->u8Btn, &eBtn);
  pEv = CGEventCreateMouseEvent(pSrc, eType, CGPointMake(pstEv->dX, pstEv->dY), eBtn);
  if (NULL == pEv) { af_mac_inj_note_fail("mouse"); return; }
  if ((pstEv->u8Kind >= 1u) && (pstEv->u8Kind <= 3u))
  {
    int64 i64Click = af__mac_mouse_update_click(pstEv);
    if (pstEv->u8Btn >= 2u)
    {
      CGEventSetIntegerValueField(pEv, kCGMouseEventButtonNumber, (int64_t)pstEv->u8Btn);
    }
    CGEventSetIntegerValueField(pEv, kCGMouseEventClickState, (int64_t)i64Click);
    CGEventSetIntegerValueField(pEv, kCGMouseEventNumber, (int64_t)g_stAfMacClick.i64EventNum);
  }
  if ((0 != pstEv->i32DeltaX) || (0 != pstEv->i32DeltaY))
  {
    CGEventSetIntegerValueField(pEv, kCGMouseEventDeltaX, (int64_t)pstEv->i32DeltaX);
    CGEventSetIntegerValueField(pEv, kCGMouseEventDeltaY, (int64_t)pstEv->i32DeltaY);
  }
  CGEventSetFlags(pEv, (CGEventFlags)pstEv->u64Flags);
  af_mac_ptr_post_hid(pSrc, pEv, (3u == pstEv->u8Kind) ? AF_MAC_PTR_EV_DRAG : AF_MAC_PTR_EV_MOUSE);
  CFRelease(pEv);
  g_stAfMacClick.bHasLastPos = DM_TRUE;
  g_stAfMacClick.dPosX = pstEv->dX;
  g_stAfMacClick.dPosY = pstEv->dY;
}

static int64 af__mac_scroll_step(dm_in uint64 u64NowMs, dm_in uint64 u64Flags,
                                 dm_out uint64 *pu64Gen)
{
  int64 i64Phase = (int64)kCGScrollPhaseBegan;

  pthread_mutex_lock(&g_stAfMacScrollMtx);
  if (g_stAfMacScroll.bActive && (u64NowMs >= g_stAfMacScroll.u64LastMs) &&
      ((u64NowMs - g_stAfMacScroll.u64LastMs) <= AF_MAC_SCROLL_IDLE_MS))
  {
    i64Phase = (int64)kCGScrollPhaseChanged;
  }
  g_stAfMacScroll.bActive = DM_TRUE;
  g_stAfMacScroll.u64LastMs = u64NowMs;
  g_stAfMacScroll.u64LastFlags = u64Flags;
  g_stAfMacScroll.u64Gen++;
  if (NULL != pu64Gen)
  {
    *pu64Gen = g_stAfMacScroll.u64Gen;
  }
  pthread_mutex_unlock(&g_stAfMacScrollMtx);
  return i64Phase;
}

int64 af_mac_scroll_phase_next(dm_in uint64 u64NowMs)
{
  return af__mac_scroll_step(u64NowMs, 0u, NULL);
}

static void af__post_scroll_event(dm_in int32 i32Dx, dm_in int32 i32Dy, dm_in uint64 u64Flags,
                                  dm_in int64 i64Phase)
{
  CGEventSourceRef pSrc = (CGEventSourceRef)af_mac_hid_event_source();
  CGEventRef pEv = NULL;

  if (NULL == pSrc) { af_mac_inj_note_fail("scroll_src"); return; }
  pEv = CGEventCreateScrollWheelEvent(pSrc, kCGScrollEventUnitPixel, 2u, i32Dy, i32Dx);
  if (NULL == pEv) { af_mac_inj_note_fail("scroll"); return; }
  CGEventSetIntegerValueField(pEv, kCGScrollWheelEventIsContinuous, 1);
  CGEventSetIntegerValueField(pEv, kCGScrollWheelEventScrollPhase, (int64_t)i64Phase);
  CGEventSetFlags(pEv, (CGEventFlags)u64Flags);
  af_mac_ptr_post_hid(pSrc, pEv, AF_MAC_PTR_EV_SCROLL);
  CFRelease(pEv);
}

static void af__scroll_on_idle_timer(void)
{
  uint64 u64ExpectGen = g_u64ScrollTimerGen;
  uint64 u64Flags = 0u;
  bool_t bEmitEnd = DM_FALSE;

  if (nil != g_oScrollTimer)
  {
    dispatch_source_set_timer(g_oScrollTimer, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0u);
  }
  pthread_mutex_lock(&g_stAfMacScrollMtx);
  if (g_stAfMacScroll.bActive && (g_stAfMacScroll.u64Gen == u64ExpectGen))
  {
    g_stAfMacScroll.bActive = DM_FALSE;
    g_stAfMacScroll.u64Gen++;
    u64Flags = g_stAfMacScroll.u64LastFlags;
    bEmitEnd = DM_TRUE;
  }
  pthread_mutex_unlock(&g_stAfMacScrollMtx);
  if (bEmitEnd)
  {
    af__post_scroll_event(0, 0, u64Flags, (int64)kCGScrollPhaseEnded);
  }
}

static void af__scroll_init_timer(void)
{
  static dispatch_once_t tOnce;

  dispatch_once(&tOnce, ^{
    dispatch_queue_attr_t oAttr = dispatch_queue_attr_make_with_qos_class(
        DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
    g_oScrollQ = dispatch_queue_create("com.afar.inject.scroll", oAttr);
    g_oScrollTimer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0u, 0u, g_oScrollQ);
    dispatch_source_set_event_handler(g_oScrollTimer, ^{
      af__scroll_on_idle_timer();
    });
    dispatch_source_set_timer(g_oScrollTimer, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0u);
    dispatch_resume(g_oScrollTimer);
  });
}

static void af__scroll_arm_end_timer(dm_in uint64 u64Gen)
{
  af__scroll_init_timer();
  dispatch_async(g_oScrollQ, ^{
    if (u64Gen > g_u64ScrollTimerGen)
    {
      g_u64ScrollTimerGen = u64Gen;
      dispatch_source_set_timer(g_oScrollTimer,
                                dispatch_time(DISPATCH_TIME_NOW,
                                              (int64_t)(AF_MAC_SCROLL_IDLE_MS * NSEC_PER_MSEC)),
                                DISPATCH_TIME_FOREVER, 10ULL * NSEC_PER_MSEC);
    }
  });
}

void af_plat_inject_scroll(dm_in int32 i32Dx, dm_in int32 i32Dy, dm_in uint64 u64Flags)
{
  uint64 u64Gen = 0u;
  int64 i64Phase = af__mac_scroll_step(dm_hrtime() / 1000000ULL, u64Flags, &u64Gen);

  dm_diag_inc(&g_stAfMacInjDiag.u64ScrollEv);
  af__post_scroll_event(i32Dx, i32Dy, u64Flags, i64Phase);
  af__scroll_arm_end_timer(u64Gen);
}

/* ============================ Apple Pencil TabletPoint 注入 ============================ */

static void af__post_tablet_prox(dm_in bool_t bEnter, dm_in uint64 u64Flags)
{
  CGEventSourceRef pSrc = (CGEventSourceRef)af_mac_hid_event_source();
  CGEventRef pProx = NULL;

  if (NULL == pSrc) { af_mac_inj_note_fail("tablet_prox_src"); return; }
  pProx = CGEventCreate(pSrc);
  if (NULL == pProx) { return; }
  CGEventSetType(pProx, kCGEventTabletProximity);
  CGEventSetIntegerValueField(pProx, kCGTabletProximityEventEnterProximity, bEnter ? 1 : 0);
  CGEventSetIntegerValueField(pProx, kCGTabletProximityEventPointerType, 1);
  CGEventSetFlags(pProx, (CGEventFlags)u64Flags);
  af_mac_ptr_post_hid(pSrc, pProx, AF_MAC_PTR_EV_TABLET_PROX);
  CFRelease(pProx);
}

void af_plat_inject_pencil(dm_in const af_inject_pencil_st *pstEv)
{
  CGEventSourceRef pSrc = NULL;
  CGEventType eType = kCGEventMouseMoved;
  CGEventRef pEv = NULL;

  if (NULL == pstEv) { return; }
  if ((AF_PENCIL_HOVER == pstEv->u8Phase) && pstEv->bExitProx)
  {
    af__post_tablet_prox(DM_FALSE, pstEv->u64Flags);
    return;
  }
  if (pstEv->bEnterProx) { af__post_tablet_prox(DM_TRUE, pstEv->u64Flags); }
  if (AF_PENCIL_DOWN == pstEv->u8Phase) { eType = kCGEventLeftMouseDown; }
  else if (AF_PENCIL_MOVE == pstEv->u8Phase) { eType = kCGEventLeftMouseDragged; }
  else if ((AF_PENCIL_UP == pstEv->u8Phase) || (AF_PENCIL_CANCEL == pstEv->u8Phase))
  { eType = kCGEventLeftMouseUp; }

  pSrc = (CGEventSourceRef)af_mac_hid_event_source();
  if (NULL == pSrc) { af_mac_inj_note_fail("pencil_src"); return; }
  pEv = CGEventCreateMouseEvent(pSrc, eType, CGPointMake(pstEv->dX, pstEv->dY), kCGMouseButtonLeft);
  if (NULL != pEv)
  {
    CGEventSetIntegerValueField(pEv, kCGMouseEventSubtype, kCGEventMouseSubtypeTabletPoint);
    CGEventSetDoubleValueField(pEv, kCGTabletEventPointPressure, (double)pstEv->fPressure);
    CGEventSetDoubleValueField(pEv, kCGTabletEventTiltX, (double)pstEv->fTiltX);
    CGEventSetDoubleValueField(pEv, kCGTabletEventTiltY, (double)pstEv->fTiltY);
    CGEventSetFlags(pEv, (CGEventFlags)pstEv->u64Flags);
    af_mac_ptr_post_hid(pSrc, pEv, AF_MAC_PTR_EV_PENCIL);
    CFRelease(pEv);
  }
  if (pstEv->bExitProx) { af__post_tablet_prox(DM_FALSE, pstEv->u64Flags); }
}
