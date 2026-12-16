/**
 ******************************************************************************
 * @file    af_mac_touch_geom.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-069/AF-100R Mac 端纯 C11 窗口几何、叠加窗判定与 AX 角色分类实现。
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

#ifdef __cplusplus
}
#endif
