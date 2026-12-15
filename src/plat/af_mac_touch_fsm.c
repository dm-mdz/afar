/**
 ******************************************************************************
 * @file    af_mac_touch_fsm.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-069 Mac 端纯 C11 跨平台多点触控语义分流状态机实现。
 ******************************************************************************
 */

#ifdef __cplusplus
extern "C"
{
#endif

#include "plat/af_mac_touch_fsm.h"

#include <math.h>
#include <string.h>

static bool_t af__role_in_table(dm_in const char *pcName, dm_in const char *const *ppcTable,
                                dm_in size_t uCnt)
{
  size_t i = 0u;

  if ((NULL == pcName) || ('\0' == pcName[0])) { return DM_FALSE; }
  for (i = 0u; i < uCnt; i++)
  {
    if (0 == strcmp(pcName, ppcTable[i])) { return DM_TRUE; }
  }
  return DM_FALSE;
}

static bool_t af__role_in_draggable_table(dm_in const char *pcName)
{
  static const char *const kDraggable[] = {
      "AXSlider", "AXValueIndicator", "AXScrollBar", "AXSplitter",
      "AXGrowArea", "AXHandle", "AXColorWell", "AXIncrementor",
      "AXLevelIndicator", "AXToolbar", "AXTabGroup", "AXTitleBar"};
  return af__role_in_table(pcName, kDraggable, sizeof(kDraggable) / sizeof(kDraggable[0]));
}

bool_t af_mac_touch_role_is_draggable(dm_in const char *pcRole, dm_in const char *pcSubrole,
                                      dm_in bool_t bInWindowTitlebar)
{
  return (bInWindowTitlebar || af__role_in_draggable_table(pcRole) ||
          af__role_in_draggable_table(pcSubrole))
             ? DM_TRUE : DM_FALSE;
}

bool_t af_mac_touch_role_blocks_inner_edge(dm_in const char *pcRole, dm_in const char *pcSubrole)
{
  static const char *const kInteractive[] = {
      "AXScrollBar", "AXValueIndicator", "AXButton", "AXSlider", "AXTextField", "AXTextArea",
      "AXCheckBox", "AXRadioButton", "AXPopUpButton", "AXMenuButton", "AXComboBox",
      "AXIncrementor", "AXSegmentedControl", "AXColorWell", "AXLink", "AXTabButton",
      "AXCloseButton", "AXMinimizeButton", "AXZoomButton", "AXFullScreenButton", "AXSearchField"};
  size_t uCnt = sizeof(kInteractive) / sizeof(kInteractive[0]);

  return (af__role_in_table(pcRole, kInteractive, uCnt) ||
          af__role_in_table(pcSubrole, kInteractive, uCnt))
             ? DM_TRUE : DM_FALSE;
}

static bool_t af__probe_one_window(dm_in const af_mac_win_rect_st *pstWin, dm_in double dX,
                                   dm_in double dY, dm_out af_mac_win_hit_st *pstOut)
{
  double dL = pstWin->dX, dR = pstWin->dX + pstWin->dW;
  double dT = pstWin->dY, dB = pstWin->dY + pstWin->dH;
  bool_t bInside = DM_FALSE, bTraffic = DM_FALSE;
  bool_t bNearL = DM_FALSE, bNearR = DM_FALSE, bNearT = DM_FALSE, bNearB = DM_FALSE;

  if ((!af_mac_win_rect_valid(pstWin)) || (!af_mac_win_rect_covers(pstWin, dX, dY)))
  { return DM_FALSE; }

  bInside = ((dX >= dL) && (dX < dR) && (dY >= dT) && (dY < dB)) ? DM_TRUE : DM_FALSE;
  bTraffic = (bInside && (dX <= (dL + AF_MAC_WIN_TRAFFIC_W_PT)) &&
              (dY <= (dT + AF_MAC_WIN_TRAFFIC_H_PT))) ? DM_TRUE : DM_FALSE;
  if (bTraffic)
  {
    pstOut->eKind = AF_MAC_WIN_HIT_INTERIOR;
    return DM_TRUE;
  }
  bNearL = (dX <= (dL + AF_MAC_WIN_EDGE_INNER_PT)) ? DM_TRUE : DM_FALSE;
  bNearR = (dX >= (dR - AF_MAC_WIN_EDGE_INNER_PT)) ? DM_TRUE : DM_FALSE;
  bNearT = (dY <= (dT + AF_MAC_WIN_TOP_INNER_PT)) ? DM_TRUE : DM_FALSE;
  bNearB = (dY >= (dB - AF_MAC_WIN_EDGE_INNER_PT)) ? DM_TRUE : DM_FALSE;
  if (bNearL || bNearR || bNearT || bNearB)
  {
    pstOut->eKind = AF_MAC_WIN_HIT_RESIZE_EDGE;
    pstOut->bOuterEdge = bInside ? DM_FALSE : DM_TRUE;
    pstOut->bSnap = DM_TRUE;
    pstOut->dSnapX = bNearL ? dL : (bNearR ? (dR - 1.0) : dX);
    pstOut->dSnapY = bNearT ? dT : (bNearB ? (dB - 1.0) : dY);
    return DM_TRUE;
  }
  pstOut->eKind = (bInside && (dY <= (dT + AF_MAC_WIN_TITLEBAR_H_PT)))
                      ? AF_MAC_WIN_HIT_TITLEBAR : AF_MAC_WIN_HIT_INTERIOR;
  return DM_TRUE;
}

void af_mac_touch_probe_windows(dm_in const af_mac_win_rect_st *pstWins, dm_in uint32 u32WinCnt,
                                dm_in double dX, dm_in double dY, dm_out af_mac_win_hit_st *pstOut)
{
  uint32 i = 0u;

  if (NULL == pstOut) { return; }
  memset(pstOut, 0, sizeof(*pstOut));
  if ((NULL == pstWins) || (0u == u32WinCnt) || (!isfinite(dX)) || (!isfinite(dY))) { return; }
  for (i = 0u; i < u32WinCnt; i++)
  {
    if (af__probe_one_window(&pstWins[i], dX, dY, pstOut)) { return; }
  }
}

bool_t af_mac_win_is_overlay(dm_in uint32 u32Flags)
{
  if (0u != (u32Flags & AF_MAC_WIN_F_FULL_DISPLAY)) { return DM_TRUE; }
  if ((0u != (u32Flags & AF_MAC_WIN_F_NON_REGULAR)) &&
      (0u != (u32Flags & AF_MAC_WIN_F_EMPTY_TITLE)))
  {
    return DM_TRUE;
  }
  return DM_FALSE;
}

bool_t af_mac_win_owner_ignored(dm_in const char *pcOwner)
{
  static const char *const kIgnored[] = {
      "Window Server", "Dock", "SystemUIServer",
      "Control Center", "Notification Center", "Spotlight", "Afar"};
  return af__role_in_table(pcOwner, kIgnored, sizeof(kIgnored) / sizeof(kIgnored[0]));
}

bool_t af_mac_win_rect_valid(dm_in const af_mac_win_rect_st *pstRect)
{
  if (NULL == pstRect) { return DM_FALSE; }
  return (isfinite(pstRect->dX) && isfinite(pstRect->dY) && isfinite(pstRect->dW) &&
          isfinite(pstRect->dH) && (pstRect->dW >= AF_MAC_WIN_MIN_W_PT) &&
          (pstRect->dH >= AF_MAC_WIN_MIN_H_PT))
             ? DM_TRUE : DM_FALSE;
}

bool_t af_mac_win_rect_covers(dm_in const af_mac_win_rect_st *pstRect, dm_in double dX,
                              dm_in double dY)
{
  if (NULL == pstRect) { return DM_FALSE; }
  return ((dX >= (pstRect->dX - AF_MAC_WIN_EDGE_OUTER_PT)) &&
          (dX <= (pstRect->dX + pstRect->dW + AF_MAC_WIN_EDGE_OUTER_PT)) &&
          (dY >= (pstRect->dY - AF_MAC_WIN_EDGE_OUTER_PT)) &&
          (dY <= (pstRect->dY + pstRect->dH + AF_MAC_WIN_EDGE_OUTER_PT)))
             ? DM_TRUE : DM_FALSE;
}

bool_t af_mac_win_rect_full_disp(dm_in const af_mac_win_rect_st *pstRect,
                                 dm_in const af_mac_win_rect_st *pstDisp)
{
  if ((NULL == pstRect) || (NULL == pstDisp) || (pstDisp->dW <= 0.0) || (pstDisp->dH <= 0.0))
  { return DM_FALSE; }
  return ((pstRect->dX <= (pstDisp->dX + 1.0)) && (pstRect->dY <= (pstDisp->dY + 1.0)) &&
          (pstRect->dW >= (pstDisp->dW - 2.0)) && (pstRect->dH >= (pstDisp->dH - 2.0)))
             ? DM_TRUE : DM_FALSE;
}

bool_t af_mac_win_apply_hit(dm_in const af_mac_win_hit_st *pstHit, dm_in bool_t bBlocksInnerEdge,
                            dm_io af_mac_touch_ev_st *pstEv)
{
  if ((NULL == pstHit) || (NULL == pstEv)) { return DM_FALSE; }
  if ((AF_MAC_WIN_HIT_RESIZE_EDGE == pstHit->eKind) && (pstHit->bOuterEdge || (!bBlocksInnerEdge)))
  {
    pstEv->bHitDraggable = DM_TRUE;
    pstEv->bHasGrabPt = pstHit->bSnap;
    pstEv->dGrabX = pstHit->dSnapX;
    pstEv->dGrabY = pstHit->dSnapY;
    pstEv->bIsResizeEdge = DM_TRUE;
    return DM_TRUE;
  }
  if (AF_MAC_WIN_HIT_TITLEBAR == pstHit->eKind)
  {
    pstEv->bHitDraggable = DM_TRUE;
    return DM_TRUE;
  }
  return DM_FALSE;
}

void af_mac_touch_probe_entries(dm_in const af_mac_win_entry_st *pstEntries, dm_in uint32 u32Cnt,
                                dm_in const af_mac_win_probe_opt_st *pstOpt,
                                dm_out af_mac_win_hit_st *pstOut)
{
  uint32 i = 0u;

  if (NULL == pstOut) { return; }
  memset(pstOut, 0, sizeof(*pstOut));
  if ((NULL == pstEntries) || (0u == u32Cnt) || (NULL == pstOpt) || (!isfinite(pstOpt->dX)) ||
      (!isfinite(pstOpt->dY)))
  {
    return;
  }
  for (i = 0u; i < u32Cnt; i++)
  {
    const af_mac_win_entry_st *pstE = &pstEntries[i];
    if (0u != (pstE->u32Flags & AF_MAC_WIN_F_FULL_DISPLAY)) { continue; }
    if (pstOpt->i32FilterPid > 0)
    {
      if (pstE->i32OwnerPid != pstOpt->i32FilterPid) { continue; }
    }
    else if (af_mac_win_is_overlay(pstE->u32Flags)) { continue; }
    if (af__probe_one_window(&pstE->stRect, pstOpt->dX, pstOpt->dY, pstOut))
    {
      pstOut->i32HitPid = pstE->i32OwnerPid;
      return;
    }
  }
}

static void af__emit_scroll(dm_in const af_mac_touch_fsm_st *pstFsm,
                            dm_in const af_mac_touch_scroll_st *pstSc)
{
  if (NULL != pstFsm->stEmit.pfScroll) { pstFsm->stEmit.pfScroll(pstSc, pstFsm->stEmit.pvUser); }
}

static void af__hold_set(dm_io af_mac_touch_fsm_st *pstFsm, dm_in bool_t bArm)
{
  if ((!bArm) && (!pstFsm->bHoldArmed)) { return; }
  pstFsm->bHoldArmed = bArm;
  pstFsm->u64HoldToken++;
  if (NULL != pstFsm->stEmit.pfHoldTimer)
  {
    pstFsm->stEmit.pfHoldTimer(bArm, bArm ? (uint32)AF_MAC_TOUCH_HOLD_MS : 0u,
                               pstFsm->u64HoldToken, pstFsm->stEmit.pvUser);
  }
}

static void af__vel_reset(dm_io af_mac_touch_fsm_st *pstFsm, dm_in uint64 u64OriginMs)
{
  pstFsm->u64ScrollStartMs = u64OriginMs;
  pstFsm->dScrollDist = 0.0;
  pstFsm->u32VelHead = 0u;
  pstFsm->u32VelCount = 0u;
}

static void af__vel_push(dm_io af_mac_touch_fsm_st *pstFsm, dm_in double dDx, dm_in double dDy,
                         dm_in uint64 u64NowMs)
{
  uint32 u32Idx = pstFsm->u32VelHead;
  pstFsm->astVel[u32Idx] = (af_mac_touch_vel_sample_st){dDx, dDy, u64NowMs};
  pstFsm->u32VelHead = (u32Idx + 1u) % AF_MAC_TOUCH_VEL_CAP;
  if (pstFsm->u32VelCount < AF_MAC_TOUCH_VEL_CAP) { pstFsm->u32VelCount++; }
}

static bool_t af__vel_compute(dm_in const af_mac_touch_fsm_st *pstFsm, dm_in uint64 u64NowMs,
                              dm_out double *pdVx, dm_out double *pdVy)
{
  double dSumDx = 0.0, dSumDy = 0.0, dSpanMs = 0.0, dVx = 0.0, dVy = 0.0, dSpeed = 0.0;
  uint64 u64MinTs = u64NowMs, u64MaxTs = 0u;
  uint32 u32Used = 0u, i = 0u;

  *pdVx = 0.0;
  *pdVy = 0.0;
  for (i = 0u; i < pstFsm->u32VelCount; i++)
  {
    uint32 u32Pos = (pstFsm->u32VelHead + AF_MAC_TOUCH_VEL_CAP - 1u - i) % AF_MAC_TOUCH_VEL_CAP;
    const af_mac_touch_vel_sample_st *pstS = &pstFsm->astVel[u32Pos];
    if ((u64NowMs < pstS->u64TsMs) || ((u64NowMs - pstS->u64TsMs) > AF_MAC_TOUCH_VEL_WINDOW_MS)) { continue; }
    dSumDx += pstS->dDx;
    dSumDy += pstS->dDy;
    if ((0u == u32Used) || (pstS->u64TsMs < u64MinTs)) { u64MinTs = pstS->u64TsMs; }
    if ((0u == u32Used) || (pstS->u64TsMs > u64MaxTs)) { u64MaxTs = pstS->u64TsMs; }
    u32Used++;
  }
  if ((0u == u32Used) || ((u64NowMs - u64MaxTs) > AF_MAC_TOUCH_VEL_PAUSE_MS)) { return DM_FALSE; }
  dSpanMs = (double)(u64NowMs - u64MinTs);
  if ((dSpanMs < 16.0) && (u64NowMs >= pstFsm->u64ScrollStartMs) &&
      ((u64NowMs - pstFsm->u64ScrollStartMs) <= AF_MAC_TOUCH_VEL_WINDOW_MS))
  {
    double dFromStart = (double)(u64NowMs - pstFsm->u64ScrollStartMs);
    if (dFromStart > dSpanMs) { dSpanMs = dFromStart; }
  }
  if (dSpanMs < 8.0) { dSpanMs = 8.0; }
  dVx = (dSumDx * 1000.0) / dSpanMs;
  dVy = (dSumDy * 1000.0) / dSpanMs;
  dSpeed = hypot(dVx, dVy);
  if ((!isfinite(dSpeed)) || (dSpeed < AF_MAC_TOUCH_INERTIA_MIN_VEL)) { return DM_FALSE; }
  if (dSpeed > AF_MAC_TOUCH_INERTIA_MAX_VEL)
  {
    double dScale = AF_MAC_TOUCH_INERTIA_MAX_VEL / dSpeed;
    dVx *= dScale;
    dVy *= dScale;
  }
  *pdVx = dVx;
  *pdVy = dVy;
  return DM_TRUE;
}

static int32 af__pinch_steps(dm_io double *pdAnchor, dm_in double dDist)
{
  int32 i32Steps = 0;

  if ((dDist <= 1.0) || (*pdAnchor <= 1.0)) { return 0; }
  while ((i32Steps < 4) && ((dDist / (*pdAnchor)) >= AF_MAC_TOUCH_PINCH_STEP_IN))
  { i32Steps++; *pdAnchor *= AF_MAC_TOUCH_PINCH_STEP_IN; }
  while ((i32Steps > -4) && ((dDist / (*pdAnchor)) <= AF_MAC_TOUCH_PINCH_STEP_OUT))
  { i32Steps--; *pdAnchor *= AF_MAC_TOUCH_PINCH_STEP_OUT; }
  return i32Steps;
}

static bool_t af__two_metrics(dm_in const af_mac_touch_fsm_st *pstFsm, dm_out double *pdCx,
                              dm_out double *pdCy, dm_out double *pdDist)
{
  const af_mac_touch_slot_st *pstA = &pstFsm->astSlots[pstFsm->u8TwoIdA];
  const af_mac_touch_slot_st *pstB = &pstFsm->astSlots[pstFsm->u8TwoIdB];

  if ((!pstA->bActive) || (!pstB->bActive)) { return DM_FALSE; }
  *pdCx = (pstA->dX + pstB->dX) * 0.5;
  *pdCy = (pstA->dY + pstB->dY) * 0.5;
  *pdDist = hypot(pstB->dX - pstA->dX, pstB->dY - pstA->dY);
  return DM_TRUE;
}

static void af__slot_set(dm_io af_mac_touch_fsm_st *pstFsm, dm_in uint8 u8Id, dm_in double dX,
                         dm_in double dY, dm_in uint64 u64NowMs)
{
  if (!pstFsm->astSlots[u8Id].bActive)
  {
    pstFsm->astSlots[u8Id] = (af_mac_touch_slot_st){DM_TRUE, dX, dY, dX, dY, u64NowMs};
    pstFsm->u8ActiveCnt++;
    return;
  }
  pstFsm->astSlots[u8Id].dX = dX;
  pstFsm->astSlots[u8Id].dY = dY;
  pstFsm->astSlots[u8Id].u64LastMs = u64NowMs;
}

static void af__slot_clear(dm_io af_mac_touch_fsm_st *pstFsm, dm_in uint8 u8Id)
{
  if (pstFsm->astSlots[u8Id].bActive)
  {
    pstFsm->astSlots[u8Id].bActive = DM_FALSE;
    if (pstFsm->u8ActiveCnt > 0u) { pstFsm->u8ActiveCnt--; }
  }
}

static void af__end_scroll_with_vel(dm_io af_mac_touch_fsm_st *pstFsm, dm_in double dX,
                                    dm_in double dY, dm_in uint64 u64NowMs)
{
  double dVx = 0.0, dVy = 0.0;
  bool_t bInertia = (pstFsm->dScrollDist >= AF_MAC_TOUCH_INERTIA_MIN_DIST) &&
                    af__vel_compute(pstFsm, u64NowMs, &dVx, &dVy);
  uint32 u32Gen = 0u;
  af_mac_touch_scroll_st stSc;

  if (bInertia)
  {
    pstFsm->u32InertiaGen++;
    if (0u == pstFsm->u32InertiaGen) { pstFsm->u32InertiaGen = 1u; }
    pstFsm->bInertiaActive = DM_TRUE;
    pstFsm->bInertiaFast = (hypot(dVx, dVy) >= AF_MAC_TOUCH_BRAKE_MIN_VEL) ? DM_TRUE : DM_FALSE;
    u32Gen = pstFsm->u32InertiaGen;
  }
  stSc = (af_mac_touch_scroll_st){AF_MAC_SCROLL_ENDED, dX, dY, 0.0, 0.0, dVx, dVy, bInertia, u32Gen};
  af__emit_scroll(pstFsm, &stSc);
  af__vel_reset(pstFsm, 0u);
}

static void af__cancel_all(dm_io af_mac_touch_fsm_st *pstFsm)
{
  af__hold_set(pstFsm, DM_FALSE);
  if (pstFsm->bInertiaActive)
  {
    pstFsm->bInertiaActive = DM_FALSE;
    pstFsm->bInertiaFast = DM_FALSE;
    pstFsm->u32InertiaGen++;
    if (NULL != pstFsm->stEmit.pfStopInertia) { pstFsm->stEmit.pfStopInertia(pstFsm->stEmit.pvUser); }
  }
  if ((AF_MAC_TS_SINGLE_DRAG == pstFsm->eState) && (NULL != pstFsm->stEmit.pfLeftUp))
  { pstFsm->stEmit.pfLeftUp(pstFsm->dLastX, pstFsm->dLastY, pstFsm->stEmit.pvUser); }
  else if (AF_MAC_TS_SINGLE_SCROLL == pstFsm->eState)
  {
    af_mac_touch_scroll_st stSc = {AF_MAC_SCROLL_ENDED, pstFsm->dLastX, pstFsm->dLastY, 0.0, 0.0, 0.0, 0.0, DM_FALSE, 0u};
    af__emit_scroll(pstFsm, &stSc);
  }
  else if (AF_MAC_TS_TWO_SCROLL == pstFsm->eState)
  {
    af_mac_touch_scroll_st stSc = {AF_MAC_SCROLL_ENDED, pstFsm->dTwoLastCx, pstFsm->dTwoLastCy, 0.0, 0.0, 0.0, 0.0, DM_FALSE, 0u};
    af__emit_scroll(pstFsm, &stSc);
  }
  memset(pstFsm->astSlots, 0, sizeof(pstFsm->astSlots));
  pstFsm->u8ActiveCnt = 0u;
  pstFsm->bHasLastTap = DM_FALSE;
  pstFsm->bDragProbed = DM_FALSE;
  pstFsm->bHasGrabPt = DM_FALSE;
  pstFsm->bIsResizeEdge = DM_FALSE;
  pstFsm->bTapDragArmed = DM_FALSE;
  pstFsm->bBrakedInertia = DM_FALSE;
  pstFsm->bTwoTapStillValid = DM_FALSE;
  af__vel_reset(pstFsm, 0u);
  pstFsm->eState = AF_MAC_TS_IDLE;
}

static void af__enter_two_finger(dm_io af_mac_touch_fsm_st *pstFsm, dm_in uint8 u8IdB,
                                 dm_in uint64 u64NowMs)
{
  af_mac_touch_state_et ePrevState = pstFsm->eState;
  double dCx = 0.0, dCy = 0.0, dDist = 0.0;

  af__hold_set(pstFsm, DM_FALSE);
  pstFsm->bHasLastTap = DM_FALSE;
  pstFsm->bDragProbed = DM_FALSE;
  pstFsm->bHasGrabPt = DM_FALSE;
  pstFsm->bIsResizeEdge = DM_FALSE;
  pstFsm->bTapDragArmed = DM_FALSE;
  if (AF_MAC_TS_SINGLE_SCROLL == ePrevState)
  {
    af_mac_touch_scroll_st stSc = {AF_MAC_SCROLL_ENDED, pstFsm->dLastX, pstFsm->dLastY, 0.0, 0.0, 0.0, 0.0, DM_FALSE, 0u};
    af__emit_scroll(pstFsm, &stSc);
  }
  pstFsm->u8TwoIdA = pstFsm->u8PrimaryId;
  pstFsm->u8TwoIdB = u8IdB;
  if (!af__two_metrics(pstFsm, &dCx, &dCy, &dDist)) { pstFsm->eState = AF_MAC_TS_DRAIN; return; }
  pstFsm->dTwoStartCx = dCx;
  pstFsm->dTwoStartCy = dCy;
  pstFsm->dTwoLastCx = dCx;
  pstFsm->dTwoLastCy = dCy;
  pstFsm->dTwoStartDist = dDist;
  pstFsm->dPinchAnchorDist = dDist;
  pstFsm->u64TwoStartMs = u64NowMs;
  pstFsm->bTwoTapStillValid = (AF_MAC_TS_SINGLE_PENDING == ePrevState) ? DM_TRUE : DM_FALSE;
  af__vel_reset(pstFsm, u64NowMs);
  pstFsm->eState = AF_MAC_TS_TWO_PENDING;
}

static void af__recover_before_down(dm_io af_mac_touch_fsm_st *pstFsm, dm_in uint8 u8Id,
                                    dm_in uint64 u64NowMs)
{
  uint8 i = 0u;

  if (pstFsm->astSlots[u8Id].bActive)
  {
    af__cancel_all(pstFsm);
    return;
  }
  if (AF_MAC_TS_HOLD_FIRED == pstFsm->eState)
  {
    af__cancel_all(pstFsm);
    return;
  }
  if (AF_MAC_TS_DRAIN == pstFsm->eState)
  {
    for (i = 0u; i < AF_MAC_TOUCH_MAX_SLOTS; i++)
    {
      const af_mac_touch_slot_st *pstS = &pstFsm->astSlots[i];
      if (pstS->bActive && (u64NowMs >= pstS->u64LastMs) &&
          ((u64NowMs - pstS->u64LastMs) >= AF_MAC_TOUCH_STALE_MS))
      {
        af__slot_clear(pstFsm, i);
      }
    }
    if (0u == pstFsm->u8ActiveCnt)
    {
      pstFsm->eState = AF_MAC_TS_IDLE;
    }
  }
}

static void af__handle_down(dm_io af_mac_touch_fsm_st *pstFsm,
                            dm_in const af_mac_touch_ev_st *pstEv)
{
  uint8 u8Id = pstEv->u8ContactId;

  af__recover_before_down(pstFsm, u8Id, pstEv->u64NowMs);
  af__slot_set(pstFsm, u8Id, pstEv->dX, pstEv->dY, pstEv->u64NowMs);
  if (AF_MAC_TS_IDLE == pstFsm->eState)
  {
    bool_t bBraked = DM_FALSE, bTapWin = DM_FALSE;
    if (pstFsm->bInertiaActive)
    {
      bBraked = pstFsm->bInertiaFast;
      pstFsm->bInertiaActive = DM_FALSE;
      pstFsm->bInertiaFast = DM_FALSE;
      pstFsm->u32InertiaGen++;
      if (NULL != pstFsm->stEmit.pfStopInertia) { pstFsm->stEmit.pfStopInertia(pstFsm->stEmit.pvUser); }
    }
    if ((!bBraked) && pstFsm->bHasLastTap && (pstEv->u64NowMs >= pstFsm->u64LastTapUpMs) &&
        ((pstEv->u64NowMs - pstFsm->u64LastTapUpMs) <= AF_MAC_TOUCH_DBL_MS) &&
        (hypot(pstEv->dX - pstFsm->dLastTapX, pstEv->dY - pstFsm->dLastTapY) <= AF_MAC_TOUCH_DBL_DIST_PT))
    { bTapWin = DM_TRUE; }
    pstFsm->u8PrimaryId = u8Id;
    pstFsm->bHitDraggable = pstEv->bHitDraggable;
    pstFsm->bDragProbed = pstEv->bHitDraggable ? DM_TRUE : DM_FALSE;
    pstFsm->bHasGrabPt = pstEv->bHasGrabPt;
    pstFsm->bIsResizeEdge = pstEv->bIsResizeEdge;
    pstFsm->bTapDragArmed = bTapWin;
    pstFsm->bBrakedInertia = bBraked;
    pstFsm->dStartX = pstEv->dX;
    pstFsm->dStartY = pstEv->dY;
    pstFsm->dGrabX = pstEv->bHasGrabPt ? pstEv->dGrabX : pstEv->dX;
    pstFsm->dGrabY = pstEv->bHasGrabPt ? pstEv->dGrabY : pstEv->dY;
    pstFsm->dLastX = pstEv->dX;
    pstFsm->dLastY = pstEv->dY;
    pstFsm->u64StartMs = pstEv->u64NowMs;
    af__vel_reset(pstFsm, pstEv->u64NowMs);
    pstFsm->eState = AF_MAC_TS_SINGLE_PENDING;
    af__hold_set(pstFsm, DM_TRUE);
    return;
  }
  if (AF_MAC_TS_TWO_PENDING == pstFsm->eState)
  {
    pstFsm->bTwoTapStillValid = DM_FALSE;
    pstFsm->eState = AF_MAC_TS_DRAIN;
    return;
  }
  if ((2u == pstFsm->u8ActiveCnt) &&
      ((AF_MAC_TS_SINGLE_PENDING == pstFsm->eState) || (AF_MAC_TS_SINGLE_SCROLL == pstFsm->eState)))
  { af__enter_two_finger(pstFsm, u8Id, pstEv->u64NowMs); }
}

static void af__handle_single_move(dm_io af_mac_touch_fsm_st *pstFsm,
                                   dm_in const af_mac_touch_ev_st *pstEv)
{
  double dDx = 0.0, dDy = 0.0;

  if (pstEv->u8ContactId != pstFsm->u8PrimaryId) { return; }
  if (AF_MAC_TS_SINGLE_PENDING == pstFsm->eState)
  {
    double dDist = hypot(pstEv->dX - pstFsm->dStartX, pstEv->dY - pstFsm->dStartY);
    pstFsm->dLastX = pstEv->dX;
    pstFsm->dLastY = pstEv->dY;
    if (dDist < AF_MAC_TOUCH_DRAG_SLOP_PT) { return; }
    pstFsm->bDragProbed = DM_TRUE;
    if (pstEv->bHitDraggable || pstFsm->bHitDraggable || pstFsm->bTapDragArmed)
    {
      double dDownX = pstFsm->dStartX, dDownY = pstFsm->dStartY;
      bool_t bResize = (pstEv->bIsResizeEdge || pstFsm->bIsResizeEdge) ? DM_TRUE : DM_FALSE;
      if (pstEv->bHasGrabPt && isfinite(pstEv->dGrabX) && isfinite(pstEv->dGrabY))
      { dDownX = pstEv->dGrabX; dDownY = pstEv->dGrabY; }
      else if (pstFsm->bHasGrabPt && isfinite(pstFsm->dGrabX) && isfinite(pstFsm->dGrabY))
      { dDownX = pstFsm->dGrabX; dDownY = pstFsm->dGrabY; }
      af__hold_set(pstFsm, DM_FALSE);
      pstFsm->bHasLastTap = DM_FALSE;
      pstFsm->eState = AF_MAC_TS_SINGLE_DRAG;
      if (NULL != pstFsm->stEmit.pfLeftDown)
      { pstFsm->stEmit.pfLeftDown(dDownX, dDownY, bResize, pstFsm->stEmit.pvUser); }
      if (NULL != pstFsm->stEmit.pfLeftDrag)
      { pstFsm->stEmit.pfLeftDrag(pstEv->dX, pstEv->dY, pstFsm->stEmit.pvUser); }
      return;
    }
    if (dDist < AF_MAC_TOUCH_SLOP_PT) { return; }
    af__hold_set(pstFsm, DM_FALSE);
    pstFsm->bHasLastTap = DM_FALSE;
    pstFsm->eState = AF_MAC_TS_SINGLE_SCROLL;
    dDx = pstEv->dX - pstFsm->dStartX;
    dDy = pstEv->dY - pstFsm->dStartY;
    af__vel_reset(pstFsm, pstFsm->u64StartMs);
    pstFsm->dScrollDist = hypot(dDx, dDy);
    af__vel_push(pstFsm, dDx, dDy, pstEv->u64NowMs);
    {
      af_mac_touch_scroll_st stSc = {AF_MAC_SCROLL_BEGIN, pstEv->dX, pstEv->dY, dDx, dDy, 0.0, 0.0, DM_FALSE, 0u};
      af__emit_scroll(pstFsm, &stSc);
    }
    return;
  }
  if (AF_MAC_TS_SINGLE_DRAG == pstFsm->eState)
  {
    pstFsm->dLastX = pstEv->dX;
    pstFsm->dLastY = pstEv->dY;
    if (NULL != pstFsm->stEmit.pfLeftDrag) { pstFsm->stEmit.pfLeftDrag(pstEv->dX, pstEv->dY, pstFsm->stEmit.pvUser); }
    return;
  }
  if (AF_MAC_TS_SINGLE_SCROLL == pstFsm->eState)
  {
    dDx = pstEv->dX - pstFsm->dLastX;
    dDy = pstEv->dY - pstFsm->dLastY;
    pstFsm->dLastX = pstEv->dX;
    pstFsm->dLastY = pstEv->dY;
    if ((dDx != 0.0) || (dDy != 0.0))
    {
      af_mac_touch_scroll_st stSc = {AF_MAC_SCROLL_CHANGED, pstEv->dX, pstEv->dY, dDx, dDy, 0.0, 0.0, DM_FALSE, 0u};
      pstFsm->dScrollDist += hypot(dDx, dDy);
      af__vel_push(pstFsm, dDx, dDy, pstEv->u64NowMs);
      af__emit_scroll(pstFsm, &stSc);
    }
  }
}

static void af__handle_two_move(dm_io af_mac_touch_fsm_st *pstFsm,
                                dm_in const af_mac_touch_ev_st *pstEv)
{
  double dCx = 0.0, dCy = 0.0, dDist = 0.0;

  if (!af__two_metrics(pstFsm, &dCx, &dCy, &dDist))
  {
    const af_mac_touch_slot_st *pstS = &pstFsm->astSlots[pstEv->u8ContactId];
    if ((AF_MAC_TS_TWO_PENDING == pstFsm->eState) && pstFsm->bTwoTapStillValid &&
        (hypot(pstEv->dX - pstS->dDownX, pstEv->dY - pstS->dDownY) >= AF_MAC_TOUCH_TWO_SLOP_PT))
    { pstFsm->bTwoTapStillValid = DM_FALSE; }
    return;
  }
  if (AF_MAC_TS_TWO_PENDING == pstFsm->eState)
  {
    double dMove = hypot(dCx - pstFsm->dTwoStartCx, dCy - pstFsm->dTwoStartCy);
    double dDeltaDist = fabs(dDist - pstFsm->dTwoStartDist);
    if (((dMove > dDeltaDist) ? dMove : dDeltaDist) < AF_MAC_TOUCH_TWO_SLOP_PT) { return; }
    pstFsm->bTwoTapStillValid = DM_FALSE;
    pstFsm->dTwoLastCx = dCx;
    pstFsm->dTwoLastCy = dCy;
    if (dDeltaDist > (AF_MAC_TOUCH_PINCH_RATIO * dMove))
    {
      int32 i32Steps = 0;
      pstFsm->eState = AF_MAC_TS_TWO_PINCH;
      pstFsm->dPinchAnchorDist = (pstFsm->dTwoStartDist <= 1.0) ? dDist : pstFsm->dTwoStartDist;
      i32Steps = (pstFsm->dTwoStartDist <= 1.0) ? ((dDist >= pstFsm->dTwoStartDist) ? 1 : -1)
                                                : af__pinch_steps(&pstFsm->dPinchAnchorDist, dDist);
      if ((0 != i32Steps) && (NULL != pstFsm->stEmit.pfZoom)) { pstFsm->stEmit.pfZoom(dCx, dCy, i32Steps, pstFsm->stEmit.pvUser); }
      return;
    }
    pstFsm->eState = AF_MAC_TS_TWO_SCROLL;
    af__vel_reset(pstFsm, pstFsm->u64TwoStartMs);
    pstFsm->dScrollDist = hypot(dCx - pstFsm->dTwoStartCx, dCy - pstFsm->dTwoStartCy);
    af__vel_push(pstFsm, dCx - pstFsm->dTwoStartCx, dCy - pstFsm->dTwoStartCy, pstEv->u64NowMs);
    {
      af_mac_touch_scroll_st stSc = {AF_MAC_SCROLL_BEGIN, dCx, dCy, dCx - pstFsm->dTwoStartCx,
                                     dCy - pstFsm->dTwoStartCy, 0.0, 0.0, DM_FALSE, 0u};
      af__emit_scroll(pstFsm, &stSc);
    }
    return;
  }
  if (AF_MAC_TS_TWO_SCROLL == pstFsm->eState)
  {
    double dDx = dCx - pstFsm->dTwoLastCx, dDy = dCy - pstFsm->dTwoLastCy;
    pstFsm->dTwoLastCx = dCx;
    pstFsm->dTwoLastCy = dCy;
    if ((dDx != 0.0) || (dDy != 0.0))
    {
      af_mac_touch_scroll_st stSc = {AF_MAC_SCROLL_CHANGED, dCx, dCy, dDx, dDy, 0.0, 0.0, DM_FALSE, 0u};
      pstFsm->dScrollDist += hypot(dDx, dDy);
      af__vel_push(pstFsm, dDx, dDy, pstEv->u64NowMs);
      af__emit_scroll(pstFsm, &stSc);
    }
    return;
  }
  if (AF_MAC_TS_TWO_PINCH == pstFsm->eState)
  {
    int32 i32Steps = af__pinch_steps(&pstFsm->dPinchAnchorDist, dDist);
    pstFsm->dTwoLastCx = dCx;
    pstFsm->dTwoLastCy = dCy;
    if ((0 != i32Steps) && (NULL != pstFsm->stEmit.pfZoom)) { pstFsm->stEmit.pfZoom(dCx, dCy, i32Steps, pstFsm->stEmit.pvUser); }
  }
}

static void af__handle_single_up(dm_io af_mac_touch_fsm_st *pstFsm,
                                 dm_in const af_mac_touch_ev_st *pstEv)
{
  if (AF_MAC_TS_SINGLE_PENDING == pstFsm->eState)
  {
    uint64 u64Dur = (pstEv->u64NowMs >= pstFsm->u64StartMs) ? (pstEv->u64NowMs - pstFsm->u64StartMs) : 0u;
    af__hold_set(pstFsm, DM_FALSE);
    if (pstFsm->bBrakedInertia) { pstFsm->bHasLastTap = DM_FALSE; }
    else if (u64Dur >= AF_MAC_TOUCH_HOLD_MS)
    {
      pstFsm->bHasLastTap = DM_FALSE;
      if (NULL != pstFsm->stEmit.pfRightClick) { pstFsm->stEmit.pfRightClick(pstFsm->dStartX, pstFsm->dStartY, pstFsm->stEmit.pvUser); }
    }
    else if (pstFsm->bTapDragArmed)
    {
      pstFsm->bHasLastTap = DM_FALSE;
      if (NULL != pstFsm->stEmit.pfLeftClick) { pstFsm->stEmit.pfLeftClick(pstFsm->dStartX, pstFsm->dStartY, 2, pstFsm->stEmit.pvUser); }
    }
    else
    {
      pstFsm->bHasLastTap = DM_TRUE;
      pstFsm->u64LastTapUpMs = pstEv->u64NowMs;
      pstFsm->dLastTapX = pstFsm->dStartX;
      pstFsm->dLastTapY = pstFsm->dStartY;
      if (NULL != pstFsm->stEmit.pfLeftClick) { pstFsm->stEmit.pfLeftClick(pstFsm->dStartX, pstFsm->dStartY, 1, pstFsm->stEmit.pvUser); }
    }
  }
  else if ((AF_MAC_TS_SINGLE_DRAG == pstFsm->eState) && (NULL != pstFsm->stEmit.pfLeftUp))
  { pstFsm->stEmit.pfLeftUp(pstEv->dX, pstEv->dY, pstFsm->stEmit.pvUser); }
  else if (AF_MAC_TS_SINGLE_SCROLL == pstFsm->eState)
  { af__end_scroll_with_vel(pstFsm, pstEv->dX, pstEv->dY, pstEv->u64NowMs); }
  pstFsm->eState = (0u == pstFsm->u8ActiveCnt) ? AF_MAC_TS_IDLE : AF_MAC_TS_DRAIN;
}

static void af__handle_up(dm_io af_mac_touch_fsm_st *pstFsm,
                          dm_in const af_mac_touch_ev_st *pstEv)
{
  uint8 u8Id = pstEv->u8ContactId;

  af__slot_clear(pstFsm, u8Id);
  if ((AF_MAC_TS_SINGLE_PENDING == pstFsm->eState) || (AF_MAC_TS_SINGLE_DRAG == pstFsm->eState) ||
      (AF_MAC_TS_SINGLE_SCROLL == pstFsm->eState) || (AF_MAC_TS_HOLD_FIRED == pstFsm->eState))
  {
    if (u8Id == pstFsm->u8PrimaryId) { af__handle_single_up(pstFsm, pstEv); }
    return;
  }
  if ((AF_MAC_TS_TWO_PENDING == pstFsm->eState) && (0u == pstFsm->u8ActiveCnt))
  {
    uint64 u64Dur = (pstEv->u64NowMs >= pstFsm->u64TwoStartMs)
                        ? (pstEv->u64NowMs - pstFsm->u64TwoStartMs) : AF_MAC_TOUCH_TWO_TAP_MS;
    if (pstFsm->bTwoTapStillValid && (u64Dur < AF_MAC_TOUCH_TWO_TAP_MS) &&
        (NULL != pstFsm->stEmit.pfRightClick))
    { pstFsm->stEmit.pfRightClick(pstFsm->dTwoStartCx, pstFsm->dTwoStartCy, pstFsm->stEmit.pvUser); }
    pstFsm->eState = AF_MAC_TS_IDLE;
    return;
  }
  if ((AF_MAC_TS_TWO_SCROLL == pstFsm->eState) &&
      ((u8Id == pstFsm->u8TwoIdA) || (u8Id == pstFsm->u8TwoIdB)))
  {
    af__end_scroll_with_vel(pstFsm, pstFsm->dTwoLastCx, pstFsm->dTwoLastCy, pstEv->u64NowMs);
    pstFsm->eState = (0u == pstFsm->u8ActiveCnt) ? AF_MAC_TS_IDLE : AF_MAC_TS_DRAIN;
    return;
  }
  if ((AF_MAC_TS_TWO_PINCH == pstFsm->eState) || (AF_MAC_TS_DRAIN == pstFsm->eState))
  { pstFsm->eState = (0u == pstFsm->u8ActiveCnt) ? AF_MAC_TS_IDLE : AF_MAC_TS_DRAIN; }
}

void af_mac_touch_fsm_init(dm_out af_mac_touch_fsm_st *pstFsm,
                           dm_in const af_mac_touch_emit_st *pstEmit)
{
  if (NULL == pstFsm) { return; }
  memset(pstFsm, 0, sizeof(*pstFsm));
  if (NULL != pstEmit) { pstFsm->stEmit = *pstEmit; }
}

bool_t af_mac_touch_fsm_needs_drag_probe(dm_in const af_mac_touch_fsm_st *pstFsm,
                                         dm_in const af_mac_touch_ev_st *pstEv,
                                         dm_out double *pdOutX, dm_out double *pdOutY)
{
  if ((NULL == pstFsm) || (NULL == pstEv) || (AF_MAC_TS_SINGLE_PENDING != pstFsm->eState) ||
      (AF_TOUCH_MOVE != pstEv->u8Phase) || (pstEv->u8ContactId != pstFsm->u8PrimaryId) ||
      pstFsm->bDragProbed || pstFsm->bHitDraggable || pstFsm->bTapDragArmed ||
      (!isfinite(pstEv->dX)) || (!isfinite(pstEv->dY)))
  { return DM_FALSE; }
  if (hypot(pstEv->dX - pstFsm->dStartX, pstEv->dY - pstFsm->dStartY) < AF_MAC_TOUCH_DRAG_SLOP_PT) { return DM_FALSE; }
  if (NULL != pdOutX) { *pdOutX = pstFsm->dStartX; }
  if (NULL != pdOutY) { *pdOutY = pstFsm->dStartY; }
  return DM_TRUE;
}

void af_mac_touch_fsm_feed(dm_io af_mac_touch_fsm_st *pstFsm,
                           dm_in const af_mac_touch_ev_st *pstEv)
{
  if ((NULL == pstFsm) || (NULL == pstEv)) { return; }
  if ((0xFFu == pstEv->u8ContactId) || (AF_TOUCH_CANCEL == pstEv->u8Phase)) { af__cancel_all(pstFsm); return; }
  if ((pstEv->u8ContactId >= AF_MAC_TOUCH_MAX_SLOTS) || (!isfinite(pstEv->dX)) || (!isfinite(pstEv->dY))) { return; }
  if (AF_TOUCH_DOWN == pstEv->u8Phase) { af__handle_down(pstFsm, pstEv); }
  else if (AF_TOUCH_MOVE == pstEv->u8Phase)
  {
    if (!pstFsm->astSlots[pstEv->u8ContactId].bActive) { return; }
    af__slot_set(pstFsm, pstEv->u8ContactId, pstEv->dX, pstEv->dY, pstEv->u64NowMs);
    if ((AF_MAC_TS_TWO_PENDING == pstFsm->eState) || (AF_MAC_TS_TWO_SCROLL == pstFsm->eState) ||
        (AF_MAC_TS_TWO_PINCH == pstFsm->eState))
    { af__handle_two_move(pstFsm, pstEv); }
    else { af__handle_single_move(pstFsm, pstEv); }
  }
  else if (AF_TOUCH_UP == pstEv->u8Phase) { af__handle_up(pstFsm, pstEv); }
}

void af_mac_touch_fsm_on_hold_timer(dm_io af_mac_touch_fsm_st *pstFsm, dm_in uint64 u64Token,
                                    dm_in uint64 u64NowMs)
{
  (void)u64NowMs;
  if ((NULL == pstFsm) || (AF_MAC_TS_SINGLE_PENDING != pstFsm->eState) || (!pstFsm->bHoldArmed) ||
      (u64Token != pstFsm->u64HoldToken)) { return; }
  pstFsm->bHoldArmed = DM_FALSE;
  pstFsm->bHasLastTap = DM_FALSE;
  pstFsm->eState = AF_MAC_TS_HOLD_FIRED;
  if (NULL != pstFsm->stEmit.pfRightClick) { pstFsm->stEmit.pfRightClick(pstFsm->dStartX, pstFsm->dStartY, pstFsm->stEmit.pvUser); }
}

void af_mac_touch_fsm_notify_inertia_slow(dm_io af_mac_touch_fsm_st *pstFsm, dm_in uint32 u32Gen)
{
  if ((NULL != pstFsm) && ((0u == u32Gen) || (u32Gen == pstFsm->u32InertiaGen)))
  {
    pstFsm->bInertiaFast = DM_FALSE;
  }
}

void af_mac_touch_fsm_notify_inertia_done(dm_io af_mac_touch_fsm_st *pstFsm, dm_in uint32 u32Gen)
{
  if ((NULL != pstFsm) && ((0u == u32Gen) || (u32Gen == pstFsm->u32InertiaGen)))
  {
    pstFsm->bInertiaActive = DM_FALSE;
    pstFsm->bInertiaFast = DM_FALSE;
  }
}

uint8 af_mac_touch_fsm_active_count(dm_in const af_mac_touch_fsm_st *pstFsm)
{ return (NULL != pstFsm) ? pstFsm->u8ActiveCnt : 0u; }

#ifdef __cplusplus
}
#endif
