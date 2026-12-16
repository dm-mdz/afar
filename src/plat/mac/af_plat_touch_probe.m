/**
 ******************************************************************************
 * @file    af_plat_touch_probe.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-069/AF-100R macOS 锁外 WindowServer 窗口采集与 AXUIElement 语义探测子系统。
 ******************************************************************************
 */

#define DM_LOG_MOD "mac_touch"

#include <dm.h>
#include <dm/diag.h>
#include <dm/log.h>
#include "plat/af_mac_touch_fsm.h"
#include "plat/mac/af_plat_inject_int.h"
#include "plat/af_objc_undef.h"

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define AF_MAC_AX_TIMEOUT_SEC 0.015f
#define AF_MAC_WIN_SCAN_CAP   64u

typedef struct af__ax_probe_res
{
  bool_t bDraggable, bBlocksInnerEdge, bPermDenied;
  int32 i32Pid;
} af__ax_probe_res_st;

typedef struct af__win_scan_ctx
{
  double dX, dY;
  af_mac_win_rect_st stDispRc;
  uint32 u32Skipped;
  uint32 u32OverlayHitCnt;
} af__win_scan_ctx_st;

static dm_diag_u64_st g_u64OverlayLogNs = DM_DIAG_INIT;

static void af__touch_log_overlay(dm_in const char *pcOwner, dm_in int32 i32Pid,
                                  dm_in uint32 u32Flags, dm_in const af_mac_win_rect_st *pstRc)
{
  if (dm_diag_warn_allow(&g_u64OverlayLogNs, DM_DIAG_SLOW_WARN_WIN_NS))
  {
    DM_LOG_INFO("mac_touch skip overlay: owner=%s pid=%d flags=0x%02x rect=%.0f,%.0f,%.0fx%.0f",
                (NULL != pcOwner) ? pcOwner : "?", i32Pid, u32Flags, pstRc->dX, pstRc->dY,
                pstRc->dW, pstRc->dH);
  }
}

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
                                  dm_io af__win_scan_ctx_st *pstCtx,
                                  dm_out af_mac_win_entry_st *pstEntry)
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
    pstCtx->u32Skipped++;
    if (af_mac_win_rect_covers(&stRect, pstCtx->dX, pstCtx->dY))
    {
      pstCtx->u32OverlayHitCnt++;
      af__touch_log_overlay(acOwner, i32Pid,
                            bProhibited ? (u32Flags | AF_MAC_WIN_F_NON_REGULAR) : u32Flags,
                            &stRect);
    }
    if (bProhibited) { return DM_FALSE; }
  }
  *pstEntry = (af_mac_win_entry_st){stRect, i32Pid, u32Flags};
  return DM_TRUE;
}

static uint32 af__win_collect_visible_entries(dm_io af__win_scan_ctx_st *pstCtx,
                                              dm_out af_mac_win_entry_st *pstEntries,
                                              dm_in uint32 u32Cap)
{
  CGDirectDisplayID u32Disp = kCGNullDirectDisplay;
  uint32_t u32DispCnt = 0u;
  CFArrayRef pList = NULL;
  CFIndex iCnt = 0, i = 0;
  uint32 u32Out = 0u;

  if ((NULL == pstCtx) || (NULL == pstEntries) || (0u == u32Cap)) { return 0u; }
  if (isfinite(pstCtx->dX) && isfinite(pstCtx->dY) &&
      (kCGErrorSuccess == CGGetDisplaysWithPoint(CGPointMake(pstCtx->dX, pstCtx->dY), 1u, &u32Disp, &u32DispCnt)) &&
      (u32DispCnt > 0u))
  {
    CGRect stRc = CGDisplayBounds(u32Disp);
    if (!CGRectIsEmpty(stRc))
    {
      pstCtx->stDispRc = (af_mac_win_rect_st){(double)stRc.origin.x, (double)stRc.origin.y,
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
        af__win_parse_entry((CFDictionaryRef)pItem, pstCtx, &pstEntries[u32Out]))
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
    pstRes->bPermDenied = DM_TRUE;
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
        af__ax_probe_res_st stPar = {DM_FALSE, DM_FALSE, DM_FALSE, 0};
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

void af_mac_touch_probe_target(dm_in double dX, dm_in double dY,
                               dm_io af_mac_touch_ev_st *pstEv, dm_in bool_t bL3Trace,
                               dm_out af_mac_touch_probe_meta_st *pstMeta)
{
  af_mac_win_entry_st astEntries[AF_MAC_WIN_SCAN_CAP];
  af__win_scan_ctx_st stScan = {.dX = dX, .dY = dY};
  af_mac_win_probe_opt_st stOpt = {dX, dY, 0};
  af_mac_win_hit_st stHit = {0};
  af__ax_probe_res_st stAx = {0};
  uint32 u32Cnt = 0u;
  bool_t bAxProbed = DM_FALSE;
  bool_t bPenetrated = DM_FALSE;

  if (NULL != pstMeta) { memset(pstMeta, 0, sizeof(*pstMeta)); }
  if (NULL == pstEv) { return; }
  u32Cnt = af__win_collect_visible_entries(&stScan, astEntries, AF_MAC_WIN_SCAN_CAP);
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
        bPenetrated = DM_TRUE;
        stHit = stAxHit;
      }
    }
    if (!pstEv->bHitDraggable) { pstEv->bHitDraggable = stAx.bDraggable; }
  }
  if (NULL != pstMeta)
  {
    pstMeta->u32OverlayHitCnt = stScan.u32OverlayHitCnt;
    pstMeta->bAxPenetrated = bPenetrated;
    pstMeta->bAxPermDenied = stAx.bPermDenied;
  }
  if (bL3Trace)
  {
    DM_LOG_INFO("mac_touch probe: pt=(%.1f,%.1f) hit=%d hit_pid=%d ax_pid=%d skip=%u drag=%d snap=%d(%.1f,%.1f)",
                dX, dY, (int)stHit.eKind, stHit.i32HitPid, stAx.i32Pid, stScan.u32Skipped,
                (int)pstEv->bHitDraggable, (int)pstEv->bHasGrabPt, pstEv->dGrabX, pstEv->dGrabY);
  }
}
