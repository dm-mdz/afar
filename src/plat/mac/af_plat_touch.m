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
#include <dm/log.h>
#include "af_direct_proto.h"
#include "base/af_diag.h"
#include "plat/af_mac_touch_fsm.h"
#include "plat/af_plat.h"
#include "plat/af_objc_undef.h"

#import <AppKit/AppKit.h>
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
  _Atomic uint64 u64TouchEv, u64DragEv, u64ScrollEv, u64InjectFail;
  _Atomic uint64 u64OverlaySkip, u64AxPenetrate;
  _Atomic uint64 u64OverlayLogNs, u64FailLogNs, u64L3UntilNs;
} af__mac_touch_diag_st;

static af__mac_touch_diag_st g_stTouchDiag;
static int64 g_i64TouchDragEvNum = 0;
static double g_dTouchDragX = 0.0, g_dTouchDragY = 0.0;

static void af__touch_note_fail(dm_in const char *pcOp)
{
  af_diag_inc(&g_stTouchDiag.u64InjectFail);
  if (af_diag_warn_allow(&g_stTouchDiag.u64FailLogNs, AF_DIAG_WARN_WIN_NS))
  { DM_LOG_WARN("mac_touch %s failed", pcOp); }
}

static bool_t af__touch_ev_ok(dm_in CGEventRef pEv, dm_in const char *pcOp)
{
  if (NULL != pEv) { return DM_TRUE; }
  af__touch_note_fail(pcOp);
  return DM_FALSE;
}

static void af__touch_note_overlay(dm_in const char *pcOwner, dm_in int32 i32Pid,
                                   dm_in uint32 u32Flags, dm_in const af_mac_win_rect_st *pstRc)
{
  af_diag_inc(&g_stTouchDiag.u64OverlaySkip);
  if (af_diag_warn_allow(&g_stTouchDiag.u64OverlayLogNs, AF_DIAG_SLOW_WARN_WIN_NS))
  {
    DM_LOG_INFO("mac_touch skip overlay: owner=%s pid=%d flags=0x%02x rect=%.0f,%.0f,%.0fx%.0f",
                (NULL != pcOwner) ? pcOwner : "?", i32Pid, u32Flags, pstRc->dX, pstRc->dY,
                pstRc->dW, pstRc->dH);
  }
}

/* ============================ WindowServer 几何 + AXUIElement 探测（锁外） ============================ */

typedef struct af__ax_probe_res
{
  bool_t bDraggable, bBlocksInnerEdge;
  int32 i32Pid;
} af__ax_probe_res_st;

typedef struct af__win_scan_ctx
{
  double dX, dY;
  af_mac_win_rect_st stDispRc;
} af__win_scan_ctx_st;

static bool_t af__cf_i32(dm_in CFDictionaryRef pDict, dm_in CFStringRef pKey, dm_out int32 *pi32Out)
{
  CFTypeRef pV = CFDictionaryGetValue(pDict, pKey);
  return ((NULL != pV) && (CFGetTypeID(pV) == CFNumberGetTypeID()) &&
          CFNumberGetValue((CFNumberRef)pV, kCFNumberSInt32Type, pi32Out))
             ? DM_TRUE : DM_FALSE;
}

static bool_t af__cf_nonempty_str(dm_in CFDictionaryRef pDict, dm_in CFStringRef pKey,
                                  dm_out char *pcOut, dm_in size_t uCap)
{
  CFTypeRef pV = CFDictionaryGetValue(pDict, pKey);
  if ((NULL == pV) || (CFGetTypeID(pV) != CFStringGetTypeID()) ||
      (0 == CFStringGetLength((CFStringRef)pV)))
  { return DM_FALSE; }
  if ((NULL != pcOut) && (uCap > 0u))
  { (void)CFStringGetCString((CFStringRef)pV, pcOut, (CFIndex)uCap, kCFStringEncodingUTF8); }
  return DM_TRUE;
}

static bool_t af__win_app_policy(dm_in int32 i32Pid, dm_io uint32 *pu32Flags)
{
  @autoreleasepool
  {
    NSRunningApplication *oApp =
        [NSRunningApplication runningApplicationWithProcessIdentifier:(pid_t)i32Pid];
    if ((nil == oApp) || (NSApplicationActivationPolicyProhibited == oApp.activationPolicy))
    { return DM_TRUE; }
    if (NSApplicationActivationPolicyAccessory == oApp.activationPolicy)
    { *pu32Flags |= AF_MAC_WIN_F_NON_REGULAR; }
  }
  return DM_FALSE;
}

static bool_t af__win_parse_entry(dm_in CFDictionaryRef pDict,
                                  dm_in const af__win_scan_ctx_st *pstCtx,
                                  dm_out af_mac_win_entry_st *pstEntry,
                                  dm_io uint32 *pu32Skipped)
{
  CFTypeRef pAlpha = CFDictionaryGetValue(pDict, kCGWindowAlpha);
  CFTypeRef pBounds = CFDictionaryGetValue(pDict, kCGWindowBounds);
  int32 i32Layer = -1, i32Pid = 0;
  double dAlpha = 1.0;
  CGRect stRc = CGRectZero;
  char acOwner[64] = {0};
  uint32 u32Flags = 0u;
  bool_t bProhibited = DM_FALSE;
  af_mac_win_rect_st stRect;

  if ((!af__cf_i32(pDict, kCGWindowLayer, &i32Layer)) || (0 != i32Layer)) { return DM_FALSE; }
  if ((NULL != pAlpha) && (CFGetTypeID(pAlpha) == CFNumberGetTypeID()) &&
      CFNumberGetValue((CFNumberRef)pAlpha, kCFNumberDoubleType, &dAlpha) && (dAlpha <= 0.0))
  { return DM_FALSE; }
  if ((!af__cf_i32(pDict, kCGWindowOwnerPID, &i32Pid)) ||
      (i32Pid <= 0) || (i32Pid == (int32)getpid()))
  { return DM_FALSE; }
  if ((!af__cf_nonempty_str(pDict, kCGWindowOwnerName, acOwner, sizeof(acOwner))) ||
      af_mac_win_owner_ignored(acOwner))
  { return DM_FALSE; }
  if ((NULL == pBounds) || (CFGetTypeID(pBounds) != CFDictionaryGetTypeID()) ||
      (!CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)pBounds, &stRc)))
  { return DM_FALSE; }
  stRect = (af_mac_win_rect_st){(double)stRc.origin.x, (double)stRc.origin.y,
                                (double)stRc.size.width, (double)stRc.size.height};
  if (!af_mac_win_rect_valid(&stRect)) { return DM_FALSE; }
  if (!af__cf_nonempty_str(pDict, kCGWindowName, NULL, 0u)) { u32Flags |= AF_MAC_WIN_F_EMPTY_TITLE; }
  if (af_mac_win_rect_full_disp(&stRect, &pstCtx->stDispRc)) { u32Flags |= AF_MAC_WIN_F_FULL_DISPLAY; }
  bProhibited = af__win_app_policy(i32Pid, &u32Flags);
  if (bProhibited || af_mac_win_is_overlay(u32Flags))
  {
    (*pu32Skipped)++;
    if (af_mac_win_rect_covers(&stRect, pstCtx->dX, pstCtx->dY))
    {
      af__touch_note_overlay(acOwner, i32Pid,
                             bProhibited ? (u32Flags | AF_MAC_WIN_F_NON_REGULAR) : u32Flags,
                             &stRect);
    }
    if (bProhibited) { return DM_FALSE; }
  }
  *pstEntry = (af_mac_win_entry_st){stRect, i32Pid, u32Flags};
  return DM_TRUE;
}

static uint32 af__win_collect_visible_entries(dm_in double dX, dm_in double dY,
                                              dm_out af_mac_win_entry_st *pstEntries,
                                              dm_in uint32 u32Cap, dm_out uint32 *pu32Skipped)
{
  af__win_scan_ctx_st stCtx = {.dX = dX, .dY = dY};
  CGDirectDisplayID u32Disp = kCGNullDirectDisplay;
  uint32_t u32DispCnt = 0u;
  CFArrayRef pList = NULL;
  CFIndex iCnt = 0, i = 0;
  uint32 u32Out = 0u, u32Skip = 0u;

  if ((NULL == pstEntries) || (0u == u32Cap)) { return 0u; }
  if (isfinite(dX) && isfinite(dY) &&
      (kCGErrorSuccess == CGGetDisplaysWithPoint(CGPointMake(dX, dY), 1u, &u32Disp, &u32DispCnt)) &&
      (u32DispCnt > 0u))
  {
    CGRect stRc = CGDisplayBounds(u32Disp);
    if (!CGRectIsEmpty(stRc))
    {
      stCtx.stDispRc = (af_mac_win_rect_st){(double)stRc.origin.x, (double)stRc.origin.y,
                                            (double)stRc.size.width, (double)stRc.size.height};
    }
  }
  pList = CGWindowListCopyWindowInfo(
      kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
  if (NULL == pList) { return 0u; }
  iCnt = CFArrayGetCount(pList);
  for (i = 0; (i < iCnt) && (u32Out < u32Cap); i++)
  {
    CFTypeRef pItem = CFArrayGetValueAtIndex(pList, i);
    if ((NULL != pItem) && (CFGetTypeID(pItem) == CFDictionaryGetTypeID()) &&
        af__win_parse_entry((CFDictionaryRef)pItem, &stCtx, &pstEntries[u32Out], &u32Skip))
    { u32Out++; }
  }
  CFRelease(pList);
  if (NULL != pu32Skipped) { *pu32Skipped = u32Skip; }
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

  (void)af__ax_copy_str(pElem, kAXRoleAttribute, acRole, sizeof(acRole));
  (void)af__ax_copy_str(pElem, kAXSubroleAttribute, acSubrole, sizeof(acSubrole));
  if ((NULL != pcRoleOut) && (uRoleCap > 0u)) { snprintf(pcRoleOut, uRoleCap, "%s", acRole); }
  if (af_mac_touch_role_is_draggable(acRole, acSubrole, DM_FALSE)) { pstRes->bDraggable = DM_TRUE; }
  if (af_mac_touch_role_blocks_inner_edge(acRole, acSubrole)) { pstRes->bBlocksInnerEdge = DM_TRUE; }
}

static bool_t af__ax_copy_val(dm_in AXUIElementRef pElem, dm_in CFStringRef pAttr,
                              dm_in AXValueType eType, dm_out void *pvOut)
{
  CFTypeRef pV = NULL;
  bool_t bOk = DM_FALSE;

  if ((kAXErrorSuccess != AXUIElementCopyAttributeValue(pElem, pAttr, &pV)) || (NULL == pV))
  { return DM_FALSE; }
  if (CFGetTypeID(pV) == AXValueGetTypeID())
  { bOk = AXValueGetValue((AXValueRef)pV, eType, pvOut) ? DM_TRUE : DM_FALSE; }
  CFRelease(pV);
  return bOk;
}

static bool_t af__ax_in_titlebar(dm_in AXUIElementRef pElem, dm_in const char *pcRole,
                                 dm_in double dX, dm_in double dY)
{
  CFTypeRef pWin = NULL;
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
  if ((NULL != pTarget) &&
      af__ax_copy_val(pTarget, kAXPositionAttribute, kAXValueTypeCGPoint, &stPos) &&
      af__ax_copy_val(pTarget, kAXSizeAttribute, kAXValueTypeCGSize, &stSz))
  {
    bool_t bTraffic = (dX >= (double)stPos.x) && (dX <= ((double)stPos.x + AF_MAC_WIN_TRAFFIC_W_PT)) &&
                      (dY >= (double)stPos.y) && (dY <= ((double)stPos.y + AF_MAC_WIN_TRAFFIC_H_PT));
    if ((!bTraffic) && ((double)stSz.height >= AF_MAC_WIN_TITLEBAR_H_PT) &&
        (dY >= (double)stPos.y) && (dY <= ((double)stPos.y + AF_MAC_WIN_TITLEBAR_H_PT)))
    { bInBar = DM_TRUE; }
  }
  if (NULL != pWin) { CFRelease(pWin); }
  return bInBar;
}

static void af__ax_probe_at(dm_in double dX, dm_in double dY, dm_out af__ax_probe_res_st *pstRes)
{
  AXUIElementRef pSys = NULL, pElem = NULL;
  CFTypeRef pParent = NULL;
  char acRole[64] = {0};
  pid_t tPid = 0;

  memset(pstRes, 0, sizeof(*pstRes));
  if (!AXIsProcessTrusted())
  {
    af__touch_note_fail("ax_permission");
    return;
  }
  pSys = AXUIElementCreateSystemWide();
  if (NULL == pSys) { return; }
  AXUIElementSetMessagingTimeout(pSys, AF_MAC_AX_TIMEOUT_SEC);
  if ((kAXErrorSuccess == AXUIElementCopyElementAtPosition(pSys, (float)dX, (float)dY, &pElem)) &&
      (NULL != pElem))
  {
    if (kAXErrorSuccess == AXUIElementGetPid(pElem, &tPid)) { pstRes->i32Pid = (int32)tPid; }
    AXUIElementSetMessagingTimeout(pElem, AF_MAC_AX_TIMEOUT_SEC);
    af__ax_elem_inspect(pElem, acRole, sizeof(acRole), pstRes);
    if ((!pstRes->bDraggable) &&
        (kAXErrorSuccess == AXUIElementCopyAttributeValue(pElem, kAXParentAttribute, &pParent)) &&
        (NULL != pParent))
    {
      if (CFGetTypeID(pParent) == AXUIElementGetTypeID())
      {
        af__ax_probe_res_st stPar = {DM_FALSE, DM_FALSE, 0};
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
  af_mac_win_entry_st astEntries[AF_MAC_WIN_SCAN_CAP];
  af_mac_win_probe_opt_st stOpt = {dX, dY, 0};
  af_mac_win_hit_st stHit = {0};
  af__ax_probe_res_st stAx = {0};
  uint32 u32Cnt = 0u, u32Skipped = 0u;
  bool_t bAxProbed = DM_FALSE;

  u32Cnt = af__win_collect_visible_entries(dX, dY, astEntries, AF_MAC_WIN_SCAN_CAP, &u32Skipped);
  af_mac_touch_probe_entries(astEntries, u32Cnt, &stOpt, &stHit);
  if ((AF_MAC_WIN_HIT_RESIZE_EDGE == stHit.eKind) && (!stHit.bOuterEdge))
  {
    af__ax_probe_at(dX, dY, &stAx);
    bAxProbed = DM_TRUE;
  }
  if (!af_mac_win_apply_hit(&stHit, stAx.bBlocksInnerEdge, pstEv))
  {
    if (!bAxProbed) { af__ax_probe_at(dX, dY, &stAx); }
    if ((stAx.i32Pid > 0) && (stHit.i32HitPid != stAx.i32Pid))
    {
      af_mac_win_hit_st stAxHit;
      stOpt.i32FilterPid = stAx.i32Pid;
      af_mac_touch_probe_entries(astEntries, u32Cnt, &stOpt, &stAxHit);
      if (af_mac_win_apply_hit(&stAxHit, stAx.bBlocksInnerEdge, pstEv))
      {
        af_diag_inc(&g_stTouchDiag.u64AxPenetrate);
        stHit = stAxHit;
      }
    }
    if (!pstEv->bHitDraggable) { pstEv->bHitDraggable = stAx.bDraggable; }
  }
  if (af_diag_l3_enabled(&g_stTouchDiag.u64L3UntilNs))
  {
    DM_LOG_INFO("mac_touch probe: pt=(%.1f,%.1f) hit=%d hit_pid=%d ax_pid=%d skip=%u drag=%d snap=%d(%.1f,%.1f)",
                dX, dY, (int)stHit.eKind, stHit.i32HitPid, stAx.i32Pid, u32Skipped,
                (int)pstEv->bHitDraggable, (int)pstEv->bHasGrabPt, pstEv->dGrabX, pstEv->dGrabY);
  }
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
static void af__rec_left_down(dm_in double dX, dm_in double dY, dm_in bool_t bResizeEdge, dm_io void *pvU)
{ af__act_push_pt(pvU, AF_ACT_LEFT_DOWN, dX, dY, bResizeEdge ? 1 : 0); }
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
  CGEventRef pEv = CGEventCreateMouseEvent(NULL, eType, stPt, eBtn);
  if (!af__touch_ev_ok(pEv, "mouse_ev")) { return; }
  if (i64ClickState > 0) { CGEventSetIntegerValueField(pEv, kCGMouseEventClickState, (int64_t)i64ClickState); }
  CGEventPost(kCGHIDEventTap, pEv);
  CFRelease(pEv);
}

static void af__post_touch_drag_ev(dm_in CGEventType eType, dm_in CGPoint stPt,
                                   dm_in int64 i64EvNum, dm_in int64 i64Dx, dm_in int64 i64Dy)
{
  CGEventRef pEv = CGEventCreateMouseEvent(NULL, eType, stPt, kCGMouseButtonLeft);
  if (!af__touch_ev_ok(pEv, "drag_ev")) { return; }
  CGEventSetIntegerValueField(pEv, kCGMouseEventClickState, 1);
  CGEventSetIntegerValueField(pEv, kCGMouseEventNumber, (int64_t)i64EvNum);
  if ((0 != i64Dx) || (0 != i64Dy))
  {
    CGEventSetIntegerValueField(pEv, kCGMouseEventDeltaX, (int64_t)i64Dx);
    CGEventSetIntegerValueField(pEv, kCGMouseEventDeltaY, (int64_t)i64Dy);
  }
  CGEventPost(kCGHIDEventTap, pEv);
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
  CGEventRef pEv = CGEventCreateScrollWheelEvent2(NULL, kCGScrollEventUnitPixel, 2u, i32Dy, i32Dx, 0);
  if (!af__touch_ev_ok(pEv, "scroll_ev")) { return; }
  af_diag_inc(&g_stTouchDiag.u64ScrollEv);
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
    usleep((0 != pstA->i32Val) ? AF_MAC_RESIZE_MOVE_US : AF_MAC_CLICK_MOVE_US);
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
    af_diag_inc(&g_stTouchDiag.u64DragEv);
    af__post_touch_drag_ev(kCGEventLeftMouseDragged, stPt, g_i64TouchDragEvNum, i64Dx, i64Dy);
  }
  else if (AF_ACT_LEFT_UP == pstA->eKind)
  { af__post_touch_drag_ev(kCGEventLeftMouseUp, stPt, g_i64TouchDragEvNum, 0, 0); }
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
  af_diag_inc(&g_stTouchDiag.u64TouchEv);
  if ((0xFFu == pstEv->u8ContactId) && (AF_TOUCH_CANCEL == pstEv->u8Phase))
  {
    DM_LOG_INFO("mac_touch stop: ev=%llu drag=%llu scroll=%llu overlay_skip=%llu ax_pen=%llu fail=%llu",
                (unsigned long long)af_diag_load(&g_stTouchDiag.u64TouchEv), (unsigned long long)af_diag_load(&g_stTouchDiag.u64DragEv),
                (unsigned long long)af_diag_load(&g_stTouchDiag.u64ScrollEv), (unsigned long long)af_diag_load(&g_stTouchDiag.u64OverlaySkip),
                (unsigned long long)af_diag_load(&g_stTouchDiag.u64AxPenetrate), (unsigned long long)af_diag_load(&g_stTouchDiag.u64InjectFail));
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
  if (bNeedProbe) { af__probe_drag_target(dProbeX, dProbeY, &stEv); }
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
  pstOut->u64DragEv += af_diag_load(&g_stTouchDiag.u64DragEv);
  pstOut->u64ScrollEv += af_diag_load(&g_stTouchDiag.u64ScrollEv);
  pstOut->u64TouchEv += af_diag_load(&g_stTouchDiag.u64TouchEv);
  pstOut->u64InjectFail += af_diag_load(&g_stTouchDiag.u64InjectFail);
  pstOut->u64OverlaySkip += af_diag_load(&g_stTouchDiag.u64OverlaySkip);
  pstOut->u64AxPenetrate += af_diag_load(&g_stTouchDiag.u64AxPenetrate);
  pstOut->bTraceActive = af_diag_l3_enabled(&g_stTouchDiag.u64L3UntilNs);
}

int af_plat_trace_set(dm_in const char *pcTarget, dm_in uint32 u32Sec)
{
  bool_t bOff = ((NULL == pcTarget) || (0 == strcmp(pcTarget, "off"))) ? DM_TRUE : DM_FALSE;
  uint32 u32Eff = 0u;
  if ((!bOff) && (0 != strcmp(pcTarget, "mac_touch")) && (0 != strcmp(pcTarget, "all")))
  { return DM_INVALID; }
  u32Eff = bOff ? 0u : ((u32Sec > AF_DIAG_L3_MAX_SEC) ? AF_DIAG_L3_MAX_SEC : u32Sec);
  af_diag_l3_arm(&g_stTouchDiag.u64L3UntilNs, u32Eff);
  DM_LOG_INFO("mac_touch trace %s (%us)", (0u == u32Eff) ? "disabled" : "armed", u32Eff);
  return DM_SUCCESS;
}
