/**
 ******************************************************************************
 * @file    af_plat_touch.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-069 macOS 原生 AF_IN_TOUCH 胶水：AXUIElement 语义探测 + 栈动作缓冲 + GCD 独占惯性/长按 + CGEvent。
 ******************************************************************************
 */

#include <dm.h>
#include "af_direct_proto.h"
#include "plat/af_mac_touch_fsm.h"
#include "plat/af_plat.h"
#include "plat/af_objc_undef.h"

#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define AF_MAC_AX_TIMEOUT_SEC    0.015f
#define AF_MAC_INERTIA_TICK_MS   16ULL
#define AF_MAC_INERTIA_DT_SEC    0.016
#define AF_MAC_INERTIA_DECAY     0.92
#define AF_MAC_INERTIA_STOP_VEL  45.0
#define AF_MAC_CLICK_MOVE_US     2000u
#define AF_MAC_RESIZE_MOVE_US    12000u
#define AF_MAC_CLICK_HOLD_US     8000u
#define AF_MAC_ACT_CAP           16u
#define AF_MAC_WIN_SCAN_CAP      64u

typedef enum af__mac_act_kind
{
  AF_ACT_LEFT_CLICK = 1,
  AF_ACT_LEFT_DOWN,
  AF_ACT_LEFT_DRAG,
  AF_ACT_LEFT_UP,
  AF_ACT_RIGHT_CLICK,
  AF_ACT_SCROLL,
  AF_ACT_ZOOM,
  AF_ACT_ARM_HOLD,
  AF_ACT_CANCEL_HOLD,
  AF_ACT_START_INERTIA,
  AF_ACT_STOP_INERTIA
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

/* ============================ WindowServer 几何 + AXUIElement 探测（锁外） ============================ */

typedef struct af__ax_probe_res
{
  bool_t bDraggable;
  bool_t bBlocksInnerEdge;
} af__ax_probe_res_st;

static bool_t af__win_owner_ignored(dm_in CFDictionaryRef pDict)
{
  static const char *const kIgnored[] = {
      "Window Server", "Dock", "SystemUIServer",
      "Control Center", "Notification Center", "Spotlight", "Afar"};
  CFTypeRef pPidVal = CFDictionaryGetValue(pDict, kCGWindowOwnerPID);
  CFTypeRef pNameVal = CFDictionaryGetValue(pDict, kCGWindowOwnerName);
  int32 i32Pid = 0;
  char acOwner[128] = {0};
  size_t i = 0u;

  if ((NULL != pPidVal) && (CFGetTypeID(pPidVal) == CFNumberGetTypeID()) &&
      CFNumberGetValue((CFNumberRef)pPidVal, kCFNumberSInt32Type, &i32Pid) &&
      (i32Pid == (int32)getpid()))
  { return DM_TRUE; }
  if ((NULL == pNameVal) || (CFGetTypeID(pNameVal) != CFStringGetTypeID()) ||
      (0 == CFStringGetLength((CFStringRef)pNameVal)))
  { return DM_TRUE; }
  if (!CFStringGetCString((CFStringRef)pNameVal, acOwner, (CFIndex)sizeof(acOwner), kCFStringEncodingUTF8))
  { return DM_FALSE; }
  for (i = 0u; i < (sizeof(kIgnored) / sizeof(kIgnored[0])); i++)
  {
    if (0 == strcmp(acOwner, kIgnored[i])) { return DM_TRUE; }
  }
  return DM_FALSE;
}

static bool_t af__win_parse_rect(dm_in CFDictionaryRef pDict, dm_out af_mac_win_rect_st *pstRect)
{
  CFTypeRef pLayer = CFDictionaryGetValue(pDict, kCGWindowLayer);
  CFTypeRef pAlpha = CFDictionaryGetValue(pDict, kCGWindowAlpha);
  CFTypeRef pBounds = CFDictionaryGetValue(pDict, kCGWindowBounds);
  int32 i32Layer = -1;
  double dAlpha = 1.0;
  CGRect stRc = CGRectZero;

  if ((NULL == pLayer) || (CFGetTypeID(pLayer) != CFNumberGetTypeID()) ||
      (!CFNumberGetValue((CFNumberRef)pLayer, kCFNumberSInt32Type, &i32Layer)) || (0 != i32Layer))
  { return DM_FALSE; }
  if ((NULL != pAlpha) && (CFGetTypeID(pAlpha) == CFNumberGetTypeID()) &&
      CFNumberGetValue((CFNumberRef)pAlpha, kCFNumberDoubleType, &dAlpha) && (dAlpha <= 0.0))
  { return DM_FALSE; }
  if (af__win_owner_ignored(pDict)) { return DM_FALSE; }
  if ((NULL == pBounds) || (CFGetTypeID(pBounds) != CFDictionaryGetTypeID()) ||
      (!CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)pBounds, &stRc)))
  { return DM_FALSE; }
  if ((!isfinite((double)stRc.origin.x)) || (!isfinite((double)stRc.origin.y)) ||
      (!isfinite((double)stRc.size.width)) || (!isfinite((double)stRc.size.height)) ||
      ((double)stRc.size.width < AF_MAC_WIN_MIN_W_PT) || ((double)stRc.size.height < AF_MAC_WIN_MIN_H_PT))
  { return DM_FALSE; }
  pstRect->dX = (double)stRc.origin.x;
  pstRect->dY = (double)stRc.origin.y;
  pstRect->dW = (double)stRc.size.width;
  pstRect->dH = (double)stRc.size.height;
  return DM_TRUE;
}

static uint32 af__win_collect_visible(dm_out af_mac_win_rect_st *pstWins, dm_in uint32 u32Cap)
{
  CFArrayRef pList = NULL;
  CFIndex iCnt = 0, i = 0;
  uint32 u32Out = 0u;

  if ((NULL == pstWins) || (0u == u32Cap)) { return 0u; }
  pList = CGWindowListCopyWindowInfo(
      kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
  if (NULL == pList) { return 0u; }
  iCnt = CFArrayGetCount(pList);
  for (i = 0; (i < iCnt) && (u32Out < u32Cap); i++)
  {
    CFTypeRef pItem = CFArrayGetValueAtIndex(pList, i);
    if ((NULL != pItem) && (CFGetTypeID(pItem) == CFDictionaryGetTypeID()) &&
        af__win_parse_rect((CFDictionaryRef)pItem, &pstWins[u32Out]))
    { u32Out++; }
  }
  CFRelease(pList);
  return u32Out;
}

static bool_t af__ax_copy_str(dm_in AXUIElementRef pElem, dm_in CFStringRef pAttr,
                              dm_out char *pcBuf, dm_in size_t uCap)
{
  CFTypeRef pVal = NULL;
  bool_t bOk = DM_FALSE;

  if ((NULL == pElem) || (NULL == pcBuf) || (0u == uCap)) { return DM_FALSE; }
  pcBuf[0] = '\0';
  if ((kAXErrorSuccess != AXUIElementCopyAttributeValue(pElem, pAttr, &pVal)) || (NULL == pVal)) { return DM_FALSE; }
  if (CFGetTypeID(pVal) == CFStringGetTypeID())
  { bOk = CFStringGetCString((CFStringRef)pVal, pcBuf, (CFIndex)uCap, kCFStringEncodingUTF8) ? DM_TRUE : DM_FALSE; }
  CFRelease(pVal);
  return bOk;
}

static void af__ax_elem_inspect(dm_in AXUIElementRef pElem, dm_out char *pcRoleOut,
                                dm_in size_t uRoleCap, dm_io af__ax_probe_res_st *pstRes)
{
  char acRole[64] = {0}, acSubrole[64] = {0};
  const char *pcR = NULL, *pcS = NULL;

  (void)af__ax_copy_str(pElem, kAXRoleAttribute, acRole, sizeof(acRole));
  (void)af__ax_copy_str(pElem, kAXSubroleAttribute, acSubrole, sizeof(acSubrole));
  if ((NULL != pcRoleOut) && (uRoleCap > 0u)) { snprintf(pcRoleOut, uRoleCap, "%s", acRole); }
  pcR = ('\0' != acRole[0]) ? acRole : NULL;
  pcS = ('\0' != acSubrole[0]) ? acSubrole : NULL;
  if (af_mac_touch_role_is_draggable(pcR, pcS, DM_FALSE)) { pstRes->bDraggable = DM_TRUE; }
  if (af_mac_touch_role_blocks_inner_edge(pcR, pcS)) { pstRes->bBlocksInnerEdge = DM_TRUE; }
}

static bool_t af__ax_in_titlebar(dm_in AXUIElementRef pElem, dm_in const char *pcRole,
                                 dm_in double dX, dm_in double dY)
{
  CFTypeRef pWin = NULL, pPosVal = NULL, pSzVal = NULL;
  AXUIElementRef pTarget = NULL;
  CGPoint stPos = CGPointZero;
  CGSize stSz = CGSizeZero;
  bool_t bInBar = DM_FALSE;

  if ((NULL != pcRole) && (0 == strcmp(pcRole, "AXWindow"))) { pTarget = pElem; }
  else if ((kAXErrorSuccess == AXUIElementCopyAttributeValue(pElem, kAXWindowAttribute, &pWin)) &&
           (NULL != pWin) && (CFGetTypeID(pWin) == AXUIElementGetTypeID()))
  {
    pTarget = (AXUIElementRef)pWin;
    AXUIElementSetMessagingTimeout(pTarget, AF_MAC_AX_TIMEOUT_SEC);
  }
  if (NULL != pTarget)
  {
    bool_t bGotPos = (kAXErrorSuccess == AXUIElementCopyAttributeValue(pTarget, kAXPositionAttribute, &pPosVal)) &&
                     (NULL != pPosVal) && (CFGetTypeID(pPosVal) == AXValueGetTypeID()) &&
                     AXValueGetValue((AXValueRef)pPosVal, kAXValueTypeCGPoint, &stPos);
    bool_t bGotSz = (kAXErrorSuccess == AXUIElementCopyAttributeValue(pTarget, kAXSizeAttribute, &pSzVal)) &&
                    (NULL != pSzVal) && (CFGetTypeID(pSzVal) == AXValueGetTypeID()) &&
                    AXValueGetValue((AXValueRef)pSzVal, kAXValueTypeCGSize, &stSz);
    bool_t bTraffic = bGotPos && (dX >= (double)stPos.x) && (dX <= ((double)stPos.x + AF_MAC_WIN_TRAFFIC_W_PT)) &&
                      (dY >= (double)stPos.y) && (dY <= ((double)stPos.y + AF_MAC_WIN_TRAFFIC_H_PT));
    if (bGotPos && bGotSz && (!bTraffic) && ((double)stSz.height >= AF_MAC_WIN_TITLEBAR_H_PT) &&
        (dY >= (double)stPos.y) && (dY <= ((double)stPos.y + AF_MAC_WIN_TITLEBAR_H_PT))) { bInBar = DM_TRUE; }
  }
  if (NULL != pPosVal) { CFRelease(pPosVal); }
  if (NULL != pSzVal) { CFRelease(pSzVal); }
  if (NULL != pWin) { CFRelease(pWin); }
  return bInBar;
}

static void af__ax_probe_at(dm_in double dX, dm_in double dY, dm_out af__ax_probe_res_st *pstRes)
{
  AXUIElementRef pSys = NULL, pElem = NULL;
  CFTypeRef pParent = NULL;
  char acRole[64] = {0};

  memset(pstRes, 0, sizeof(*pstRes));
  if (!AXIsProcessTrusted()) { return; }
  pSys = AXUIElementCreateSystemWide();
  if (NULL == pSys) { return; }
  AXUIElementSetMessagingTimeout(pSys, AF_MAC_AX_TIMEOUT_SEC);
  if ((kAXErrorSuccess == AXUIElementCopyElementAtPosition(pSys, (float)dX, (float)dY, &pElem)) &&
      (NULL != pElem))
  {
    AXUIElementSetMessagingTimeout(pElem, AF_MAC_AX_TIMEOUT_SEC);
    af__ax_elem_inspect(pElem, acRole, sizeof(acRole), pstRes);
    if ((!pstRes->bDraggable) &&
        (kAXErrorSuccess == AXUIElementCopyAttributeValue(pElem, kAXParentAttribute, &pParent)) &&
        (NULL != pParent))
    {
      if (CFGetTypeID(pParent) == AXUIElementGetTypeID())
      {
        af__ax_probe_res_st stPar = {DM_FALSE, DM_FALSE};
        AXUIElementSetMessagingTimeout((AXUIElementRef)pParent, AF_MAC_AX_TIMEOUT_SEC);
        af__ax_elem_inspect((AXUIElementRef)pParent, NULL, 0u, &stPar);
        if (stPar.bDraggable) { pstRes->bDraggable = DM_TRUE; }
      }
      CFRelease(pParent);
    }
    if ((!pstRes->bDraggable) && (!pstRes->bBlocksInnerEdge))
    { pstRes->bDraggable = af__ax_in_titlebar(pElem, acRole, dX, dY); }
    CFRelease(pElem);
  }
  CFRelease(pSys);
}

static void af__probe_drag_target(dm_in double dX, dm_in double dY, dm_io af_mac_touch_ev_st *pstEv)
{
  af_mac_win_rect_st astWins[AF_MAC_WIN_SCAN_CAP];
  af_mac_win_hit_st stHit;
  af__ax_probe_res_st stAx;
  uint32 u32Cnt = 0u;

  memset(&stHit, 0, sizeof(stHit));
  memset(&stAx, 0, sizeof(stAx));
  u32Cnt = af__win_collect_visible(astWins, AF_MAC_WIN_SCAN_CAP);
  af_mac_touch_probe_windows(astWins, u32Cnt, dX, dY, &stHit);
  if (AF_MAC_WIN_HIT_RESIZE_EDGE == stHit.eKind)
  {
    if (!stHit.bOuterEdge) { af__ax_probe_at(dX, dY, &stAx); }
    if (stHit.bOuterEdge || (!stAx.bBlocksInnerEdge))
    {
      pstEv->bHitDraggable = DM_TRUE;
      pstEv->bHasGrabPt = stHit.bSnap;
      pstEv->dGrabX = stHit.dSnapX;
      pstEv->dGrabY = stHit.dSnapY;
      pstEv->bIsResizeEdge = DM_TRUE;
      return;
    }
    pstEv->bHitDraggable = stAx.bDraggable;
    return;
  }
  if (AF_MAC_WIN_HIT_TITLEBAR == stHit.eKind)
  {
    pstEv->bHitDraggable = DM_TRUE;
    return;
  }
  af__ax_probe_at(dX, dY, &stAx);
  pstEv->bHitDraggable = stAx.bDraggable;
}

/* ============================ 锁内零阻塞动作记录 ============================ */

static void af__act_push(dm_io void *pvU, dm_in const af__mac_act_st *pstAct)
{
  af__mac_act_buf_st *pstBuf = (af__mac_act_buf_st *)pvU;
  if ((NULL != pstBuf) && (pstBuf->u32Cnt < AF_MAC_ACT_CAP)) { pstBuf->astItems[pstBuf->u32Cnt++] = *pstAct; }
}

static void af__rec_left_click(dm_in double dX, dm_in double dY, dm_in int32 i32Cs, dm_io void *pvU)
{ af__mac_act_st stA = {.eKind = AF_ACT_LEFT_CLICK, .dX = dX, .dY = dY, .i32Val = i32Cs}; af__act_push(pvU, &stA); }

static void af__rec_left_down(dm_in double dX, dm_in double dY, dm_in bool_t bResizeEdge,
                              dm_io void *pvU)
{
  af__mac_act_st stA = {.eKind = AF_ACT_LEFT_DOWN, .dX = dX, .dY = dY, .i32Val = bResizeEdge ? 1 : 0};
  af__act_push(pvU, &stA);
}

static void af__rec_left_drag(dm_in double dX, dm_in double dY, dm_io void *pvU)
{ af__mac_act_st stA = {.eKind = AF_ACT_LEFT_DRAG, .dX = dX, .dY = dY}; af__act_push(pvU, &stA); }

static void af__rec_left_up(dm_in double dX, dm_in double dY, dm_io void *pvU)
{ af__mac_act_st stA = {.eKind = AF_ACT_LEFT_UP, .dX = dX, .dY = dY}; af__act_push(pvU, &stA); }

static void af__rec_right_click(dm_in double dX, dm_in double dY, dm_io void *pvU)
{ af__mac_act_st stA = {.eKind = AF_ACT_RIGHT_CLICK, .dX = dX, .dY = dY}; af__act_push(pvU, &stA); }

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

static void af__rec_stop_inertia(dm_io void *pvU)
{ af__mac_act_st stA = {.eKind = AF_ACT_STOP_INERTIA}; af__act_push(pvU, &stA); }

static void af__rec_zoom(dm_in double dX, dm_in double dY, dm_in int32 i32Steps, dm_io void *pvU)
{ af__mac_act_st stA = {.eKind = AF_ACT_ZOOM, .dX = dX, .dY = dY, .i32Val = i32Steps}; af__act_push(pvU, &stA); }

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
  CGEventRef pEv = CGEventCreateMouseEvent(NULL, eType, stPt, eBtn);
  if (NULL == pEv) { return; }
  if (i64ClickState > 0) { CGEventSetIntegerValueField(pEv, kCGMouseEventClickState, (int64_t)i64ClickState); }
  CGEventPost(kCGHIDEventTap, pEv);
  CFRelease(pEv);
}

static void af__post_scroll_ev(dm_in CGPoint stPt, dm_in int32 i32Dx, dm_in int32 i32Dy,
                               dm_in int64 i64Phase, dm_in int64 i64Mom)
{
  CGEventRef pEv = CGEventCreateScrollWheelEvent2(NULL, kCGScrollEventUnitPixel, 2u, i32Dy, i32Dx, 0);
  if (NULL == pEv) { return; }
  CGEventSetLocation(pEv, stPt);
  CGEventSetIntegerValueField(pEv, kCGScrollWheelEventIsContinuous, 1);
  CGEventSetIntegerValueField(pEv, kCGScrollWheelEventScrollPhase, (int64_t)i64Phase);
  CGEventSetIntegerValueField(pEv, kCGScrollWheelEventMomentumPhase, (int64_t)i64Mom);
  CGEventPost(kCGHIDEventTap, pEv);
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
  static dispatch_once_t tOnce;
  static CGEventSourceRef pSrc = NULL;
  CGKeyCode u16Vk = (i32Steps > 0) ? (CGKeyCode)kVK_ANSI_Equal : (CGKeyCode)kVK_ANSI_Minus;
  int32 i32Cnt = (i32Steps > 0) ? i32Steps : -i32Steps, i = 0;

  if (0 == i32Steps) { return; }
  dispatch_once(&tOnce, ^{ pSrc = CGEventSourceCreate(kCGEventSourceStateHIDSystemState); });
  af__post_mouse_ev(kCGEventMouseMoved, kCGMouseButtonLeft, stPt, 0);
  if (i32Cnt > 4) { i32Cnt = 4; }
  for (i = 0; i < i32Cnt; i++)
  {
    CGEventRef pD = CGEventCreateKeyboardEvent(pSrc, u16Vk, true);
    CGEventRef pU = CGEventCreateKeyboardEvent(pSrc, u16Vk, false);
    if (NULL != pD) { CGEventSetFlags(pD, kCGEventFlagMaskCommand); CGEventPost(kCGHIDEventTap, pD); CFRelease(pD); }
    if (NULL != pU) { CGEventSetFlags(pU, kCGEventFlagMaskCommand); CGEventPost(kCGHIDEventTap, pU); CFRelease(pU); }
  }
}

/* ============================ GCD 独占队列与锁外动作回放 ============================ */

static void af__replay_actions(dm_in const af__mac_act_buf_st *pstBuf);

static void af__touch_on_hold_tick(void)
{
  uint64 u64Tok = g_u64HoldTimerToken;
  af__mac_act_buf_st stBuf;

  memset(&stBuf, 0, sizeof(stBuf));
  if (nil != g_oHoldTimer) { dispatch_source_set_timer(g_oHoldTimer, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0u); }
  pthread_mutex_lock(&g_stTouchMtx);
  g_stTouchFsm.stEmit.pvUser = &stBuf;
  af_mac_touch_fsm_on_hold_timer(&g_stTouchFsm, u64Tok, dm_hrtime() / 1000000ULL);
  g_stTouchFsm.stEmit.pvUser = NULL;
  pthread_mutex_unlock(&g_stTouchMtx);
  af__replay_actions(&stBuf);
}

static void af__touch_on_inertia_tick(void)
{
  int32 i32Dx = 0, i32Dy = 0;
  double dSpeed = 0.0;
  CGPoint stPt = CGPointZero;

  if (!g_stInertia.bActive)
  {
    if (nil != g_oInertiaTimer) { dispatch_source_set_timer(g_oInertiaTimer, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0u); }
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
    bool_t bNeedEnd = g_stInertia.bMomentumActive;
    g_stInertia.bActive = DM_FALSE;
    g_stInertia.bMomentumActive = DM_FALSE;
    if (nil != g_oInertiaTimer) { dispatch_source_set_timer(g_oInertiaTimer, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0u); }
    if (bNeedEnd) { af__post_scroll_ev(stPt, 0, 0, 0, (int64)kCGMomentumScrollPhaseEnd); }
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

  if (AF_MAC_SCROLL_BEGIN == pstSc->ePhase)
  {
    g_dScrollRemX = 0.0;
    g_dScrollRemY = 0.0;
    af__post_mouse_ev(kCGEventMouseMoved, kCGMouseButtonLeft, stPt, 0);
    i32Dx = af__extract_px(&g_dScrollRemX, pstSc->dDx);
    i32Dy = af__extract_px(&g_dScrollRemY, pstSc->dDy);
    af__post_scroll_ev(stPt, i32Dx, i32Dy, (int64)kCGScrollPhaseBegan, 0);
  }
  else if (AF_MAC_SCROLL_CHANGED == pstSc->ePhase)
  {
    i32Dx = af__extract_px(&g_dScrollRemX, pstSc->dDx);
    i32Dy = af__extract_px(&g_dScrollRemY, pstSc->dDy);
    if ((0 != i32Dx) || (0 != i32Dy)) { af__post_scroll_ev(stPt, i32Dx, i32Dy, (int64)kCGScrollPhaseChanged, 0); }
  }
  else { af__post_scroll_ev(stPt, 0, 0, (int64)kCGScrollPhaseEnded, 0); }
}

static void af__replay_one(dm_in const af__mac_act_st *pstA)
{
  CGPoint stPt = CGPointMake(pstA->dX, pstA->dY);

  if (AF_ACT_LEFT_CLICK == pstA->eKind)
  {
    af__post_mouse_ev(kCGEventMouseMoved, kCGMouseButtonLeft, stPt, 0);
    usleep(AF_MAC_CLICK_MOVE_US);
    af__post_mouse_ev(kCGEventLeftMouseDown, kCGMouseButtonLeft, stPt, (int64)pstA->i32Val);
    usleep(AF_MAC_CLICK_HOLD_US);
    af__post_mouse_ev(kCGEventLeftMouseUp, kCGMouseButtonLeft, stPt, (int64)pstA->i32Val);
  }
  else if (AF_ACT_LEFT_DOWN == pstA->eKind)
  {
    af__post_mouse_ev(kCGEventMouseMoved, kCGMouseButtonLeft, stPt, 0);
    usleep((0 != pstA->i32Val) ? AF_MAC_RESIZE_MOVE_US : AF_MAC_CLICK_MOVE_US);
    af__post_mouse_ev(kCGEventLeftMouseDown, kCGMouseButtonLeft, stPt, 1);
  }
  else if (AF_ACT_LEFT_DRAG == pstA->eKind) { af__post_mouse_ev(kCGEventLeftMouseDragged, kCGMouseButtonLeft, stPt, 0); }
  else if (AF_ACT_LEFT_UP == pstA->eKind) { af__post_mouse_ev(kCGEventLeftMouseUp, kCGMouseButtonLeft, stPt, 1); }
  else if (AF_ACT_RIGHT_CLICK == pstA->eKind)
  {
    af__post_mouse_ev(kCGEventMouseMoved, kCGMouseButtonLeft, stPt, 0);
    usleep(AF_MAC_CLICK_MOVE_US);
    af__post_mouse_ev(kCGEventRightMouseDown, kCGMouseButtonRight, stPt, 1);
    usleep(AF_MAC_CLICK_HOLD_US);
    af__post_mouse_ev(kCGEventRightMouseUp, kCGMouseButtonRight, stPt, 1);
  }
  else if (AF_ACT_SCROLL == pstA->eKind) { af__replay_scroll(&pstA->stScroll); }
  else if (AF_ACT_ZOOM == pstA->eKind) { af__post_zoom(stPt, pstA->i32Val); }
  else if ((AF_ACT_ARM_HOLD == pstA->eKind) || (AF_ACT_CANCEL_HOLD == pstA->eKind))
  {
    bool_t bArm = (AF_ACT_ARM_HOLD == pstA->eKind) ? DM_TRUE : DM_FALSE;
    uint32 u32Ms = pstA->u32DelayOrGen;
    uint64 u64Tok = pstA->u64Token;
    af__touch_init_timers();
    dispatch_async(g_oTouchQ, ^{
      g_u64HoldTimerToken = u64Tok;
      dispatch_time_t tS = bArm ? dispatch_time(DISPATCH_TIME_NOW, (int64_t)((uint64)u32Ms * NSEC_PER_MSEC))
                                : DISPATCH_TIME_FOREVER;
      dispatch_source_set_timer(g_oHoldTimer, tS, DISPATCH_TIME_FOREVER, 5ULL * NSEC_PER_MSEC);
    });
  }
  else if (AF_ACT_STOP_INERTIA == pstA->eKind)
  {
    af__run_on_touch_q_sync(^{
      bool_t bNeedEnd = g_stInertia.bMomentumActive;
      CGPoint stEndPt = CGPointMake(g_stInertia.dX, g_stInertia.dY);
      g_stInertia.bActive = DM_FALSE;
      g_stInertia.bMomentumActive = DM_FALSE;
      dispatch_source_set_timer(g_oInertiaTimer, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0u);
      if (bNeedEnd) { af__post_scroll_ev(stEndPt, 0, 0, 0, (int64)kCGMomentumScrollPhaseEnd); }
    });
  }
  else if (AF_ACT_START_INERTIA == pstA->eKind)
  {
    af_mac_touch_scroll_st stSc = pstA->stScroll;
    uint32 u32Gen = pstA->u32DelayOrGen;
    af__touch_init_timers();
    dispatch_async(g_oTouchQ, ^{
      if (g_stInertia.bMomentumActive)
      { af__post_scroll_ev(CGPointMake(g_stInertia.dX, g_stInertia.dY), 0, 0, 0, (int64)kCGMomentumScrollPhaseEnd); }
      g_stInertia = (af__mac_inertia_ctx_st){DM_TRUE, DM_FALSE, DM_FALSE, u32Gen, stSc.dX, stSc.dY, stSc.dVelX, stSc.dVelY, 0.0, 0.0};
      dispatch_source_set_timer(g_oInertiaTimer,
                                dispatch_time(DISPATCH_TIME_NOW, (int64_t)(AF_MAC_INERTIA_TICK_MS * NSEC_PER_MSEC)),
                                AF_MAC_INERTIA_TICK_MS * NSEC_PER_MSEC, 2ULL * NSEC_PER_MSEC);
    });
  }
}

static void af__replay_actions(dm_in const af__mac_act_buf_st *pstBuf)
{
  uint32 i = 0u;
  for (i = 0u; i < pstBuf->u32Cnt; i++) { af__replay_one(&pstBuf->astItems[i]); }
}

void af_plat_inject_touch(dm_in const af_inject_touch_st *pstEv)
{
  bool_t bNeedProbe = DM_FALSE;
  double dProbeX = 0.0, dProbeY = 0.0;
  af__mac_act_buf_st stBuf;
  af_mac_touch_ev_st stEv;

  if (NULL == pstEv) { return; }
  memset(&stBuf, 0, sizeof(stBuf));
  memset(&stEv, 0, sizeof(stEv));
  stEv.u8ContactId = pstEv->u8ContactId;
  stEv.u8Phase = pstEv->u8Phase;
  stEv.dX = pstEv->dX;
  stEv.dY = pstEv->dY;
  stEv.u64NowMs = dm_hrtime() / 1000000ULL;
  pthread_mutex_lock(&g_stTouchMtx);
  if (!g_bTouchFsmInited)
  {
    af_mac_touch_emit_st stEmit = {af__rec_left_click, af__rec_left_down, af__rec_left_drag,
                                   af__rec_left_up, af__rec_right_click, af__rec_scroll,
                                   af__rec_stop_inertia, af__rec_zoom, af__rec_hold_timer, NULL};
    af_mac_touch_fsm_init(&g_stTouchFsm, &stEmit);
    g_bTouchFsmInited = DM_TRUE;
  }
  bNeedProbe = af_mac_touch_fsm_needs_drag_probe(&g_stTouchFsm, &stEv, &dProbeX, &dProbeY);
  pthread_mutex_unlock(&g_stTouchMtx);
  /* Lazy geometry+AX probe ONLY once when finger moves past drag slop (5pt) */
  if (bNeedProbe) { af__probe_drag_target(dProbeX, dProbeY, &stEv); }

  stEv.u64NowMs = dm_hrtime() / 1000000ULL;
  pthread_mutex_lock(&g_stTouchMtx);
  g_stTouchFsm.stEmit.pvUser = &stBuf;
  af_mac_touch_fsm_feed(&g_stTouchFsm, &stEv);
  g_stTouchFsm.stEmit.pvUser = NULL;
  pthread_mutex_unlock(&g_stTouchMtx);
  af__replay_actions(&stBuf);
}
