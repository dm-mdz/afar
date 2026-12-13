/**
 ******************************************************************************
 * @file    af_win_disp_ccd.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows CCD QueryDisplayConfig/SetDisplayConfig 扩展、相对排列、复制与主屏切换。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_disp"

#include "af_win_int.h"

#include <math.h>
#include <string.h>

#define AF_WIN_CCD_PATHS_MAX     64u
#define AF_WIN_CCD_MODES_MAX     128u
#define AF_WIN_CCD_CLONE_INVALID 0xFFFFu
#define AF_WIN_CCD_SRC_INVALID   0xFFFFu
#define AF_WIN_ENC_MAX_LONG_PX   2560u

/* ============================ CCD 路径与源模式纯逻辑辅助 ============================ */

static int af__ccd_find_path(dm_in const DISPLAYCONFIG_PATH_INFO *pastPaths,
                             dm_in uint32 u32PathCnt, dm_in uint32 u32DispId)
{
  uint32 i = 0u;

  for (i = 0u; i < u32PathCnt; i++)
  {
    uint32 u32Id = af_win_disp_id_from_target(pastPaths[i].targetInfo.adapterId,
                                              pastPaths[i].targetInfo.id);
    if (u32Id == u32DispId) { return (int)i; }
  }
  return -1;
}

static DISPLAYCONFIG_MODE_INFO *af__ccd_src_mode(dm_io af_win_ccd_plan_st *pstPlan,
                                                 dm_in uint32 u32PathIdx)
{
  uint32 u32Idx = pstPlan->pastPaths[u32PathIdx].sourceInfo.sourceModeInfoIdx;

  if ((u32Idx >= *(pstPlan->pu32ModeCnt)) || (AF_WIN_CCD_SRC_INVALID == u32Idx)) { return NULL; }
  if (DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE != pstPlan->pastModes[u32Idx].infoType) { return NULL; }
  return &pstPlan->pastModes[u32Idx];
}

static bool_t af__ccd_same_luid(dm_in LUID stA, dm_in LUID stB)
{
  return ((stA.LowPart == stB.LowPart) && (stA.HighPart == stB.HighPart)) ? DM_TRUE : DM_FALSE;
}

static uint32 af__ccd_next_clone_group(dm_in const DISPLAYCONFIG_PATH_INFO *pastPaths,
                                       dm_in uint32 u32PathCnt)
{
  uint32 u32Cand = 0u;

  for (u32Cand = 0u; u32Cand < 256u; u32Cand++)
  {
    bool_t bUsed = DM_FALSE;
    uint32 i = 0u;
    for (i = 0u; i < u32PathCnt; i++)
    {
      if (pastPaths[i].sourceInfo.cloneGroupId == u32Cand) { bUsed = DM_TRUE; break; }
    }
    if (!bUsed) { return u32Cand; }
  }
  return u32PathCnt + 1u;
}

static uint32 af__ccd_next_source_id(dm_in const DISPLAYCONFIG_PATH_INFO *pastPaths,
                                     dm_in uint32 u32PathCnt, dm_in LUID stLuid,
                                     dm_in uint32 u32SkipIdx)
{
  uint32 u32Cand = 0u;

  for (u32Cand = 0u; u32Cand < 32u; u32Cand++)
  {
    bool_t bUsed = DM_FALSE;
    uint32 i = 0u;
    for (i = 0u; i < u32PathCnt; i++)
    {
      if ((i != u32SkipIdx) && af__ccd_same_luid(pastPaths[i].sourceInfo.adapterId, stLuid) &&
          (pastPaths[i].sourceInfo.id == u32Cand))
      {
        bUsed = DM_TRUE;
        break;
      }
    }
    if (!bUsed) { return u32Cand; }
  }
  return 0u;
}

static bool_t af__ccd_mode_is_shared(dm_in const DISPLAYCONFIG_PATH_INFO *pastPaths,
                                     dm_in uint32 u32PathCnt, dm_in uint32 u32SelfIdx,
                                     dm_in uint32 u32ModeIdx)
{
  uint32 i = 0u;

  for (i = 0u; i < u32PathCnt; i++)
  {
    if ((i != u32SelfIdx) && (pastPaths[i].sourceInfo.sourceModeInfoIdx == u32ModeIdx))
    {
      return DM_TRUE;
    }
  }
  return DM_FALSE;
}

static int32 af__ccd_right_edge(dm_io af_win_ccd_plan_st *pstPlan, dm_in uint32 u32SkipIdx)
{
  int32 i32Right = 0;
  bool_t bAny = DM_FALSE;
  uint32 i = 0u;

  for (i = 0u; i < pstPlan->u32PathCnt; i++)
  {
    DISPLAYCONFIG_MODE_INFO *pstM = NULL;
    int32 i32Edge = 0;
    if (i == u32SkipIdx) { continue; }
    pstM = af__ccd_src_mode(pstPlan, i);
    if (NULL == pstM) { continue; }
    i32Edge = pstM->sourceMode.position.x + (int32)pstM->sourceMode.width;
    if ((!bAny) || (i32Edge > i32Right))
    {
      i32Right = i32Edge;
      bAny = DM_TRUE;
    }
  }
  return i32Right;
}

static void af__ccd_invalidate_all_modes(dm_io DISPLAYCONFIG_PATH_INFO *pastPaths,
                                         dm_in uint32 u32PathCnt)
{
  uint32 i = 0u;
  for (i = 0u; i < u32PathCnt; i++)
  {
    pastPaths[i].sourceInfo.sourceModeInfoIdx = AF_WIN_CCD_SRC_INVALID;
    pastPaths[i].targetInfo.targetModeInfoIdx = AF_WIN_CCD_SRC_INVALID;
    pastPaths[i].targetInfo.desktopModeInfoIdx = AF_WIN_CCD_SRC_INVALID;
  }
}

static void af__ccd_normalize_clones(dm_io DISPLAYCONFIG_PATH_INFO *pastPaths,
                                     dm_in uint32 u32PathCnt, dm_in uint32 u32SkipIdx)
{
  uint32 i = 0u;

  for (i = 0u; i < u32PathCnt; i++)
  {
    if ((i != u32SkipIdx) && (AF_WIN_CCD_CLONE_INVALID == pastPaths[i].sourceInfo.cloneGroupId))
    {
      pastPaths[i].sourceInfo.cloneGroupId = af__ccd_next_clone_group(pastPaths, u32PathCnt);
    }
  }
}

bool_t af_win_ccd_has_mode_refs(dm_in const DISPLAYCONFIG_PATH_INFO *pastPaths,
                                dm_in uint32 u32PathCnt, dm_in uint32 u32ModeCnt)
{
  uint32 i = 0u;

  for (i = 0u; i < u32PathCnt; i++)
  {
    uint32 u32S = pastPaths[i].sourceInfo.sourceModeInfoIdx;
    uint32 u32T = pastPaths[i].targetInfo.targetModeInfoIdx;
    uint32 u32D = pastPaths[i].targetInfo.desktopModeInfoIdx;
    if (((AF_WIN_CCD_SRC_INVALID != u32S) && (u32S < u32ModeCnt)) ||
        ((AF_WIN_CCD_SRC_INVALID != u32T) && (u32T < u32ModeCnt)) ||
        ((AF_WIN_CCD_SRC_INVALID != u32D) && (u32D < u32ModeCnt)))
    {
      return DM_TRUE;
    }
  }
  return DM_FALSE;
}

bool_t af_win_ccd_split_layout(dm_in const af_plat_disp_origin_st *pastItems, dm_in uint32 u32Count,
                               dm_out af_plat_disp_origin_st *pastTopo,
                               dm_out af_plat_disp_origin_st *pastOrig,
                               dm_out uint32 au32OutCnt[2])
{
  uint32 i = 0u;
  uint32 u32T = 0u;
  uint32 u32O = 0u;

  if (NULL == au32OutCnt) { return DM_FALSE; }
  au32OutCnt[0] = 0u;
  au32OutCnt[1] = 0u;
  if ((NULL == pastItems) || (NULL == pastTopo) || (NULL == pastOrig)) { return DM_FALSE; }
  for (i = 0u; i < u32Count; i++)
  {
    if ((0u != pastItems[i].u32MirrorOf) || pastItems[i].bUnmirror)
    {
      pastTopo[u32T] = pastItems[i];
      pastTopo[u32T].bSetOrigin = DM_FALSE;
      u32T++;
    }
    if (pastItems[i].bSetOrigin)
    {
      pastOrig[u32O] = pastItems[i];
      pastOrig[u32O].bUnmirror = DM_FALSE;
      pastOrig[u32O].u32MirrorOf = 0u;
      u32O++;
    }
  }
  au32OutCnt[0] = u32T;
  au32OutCnt[1] = u32O;
  return ((u32T > 0u) && (u32O > 0u)) ? DM_TRUE : DM_FALSE;
}

/* ============================ 拓扑变换：复制 / 解除复制 / 坐标与主屏 ============================ */

static int af__ccd_apply_mirror(dm_io af_win_ccd_plan_st *pstPlan, dm_in uint32 u32SlaveIdx,
                                dm_in uint32 u32MasterIdx)
{
  DISPLAYCONFIG_PATH_INFO *pstSlave = &pstPlan->pastPaths[u32SlaveIdx];
  DISPLAYCONFIG_PATH_INFO *pstMaster = &pstPlan->pastPaths[u32MasterIdx];
  bool_t bSame = af__ccd_same_luid(pstSlave->sourceInfo.adapterId, pstMaster->sourceInfo.adapterId);

  if ((u32SlaveIdx == u32MasterIdx) || (bSame && (NULL == af__ccd_src_mode(pstPlan, u32MasterIdx))))
  {
    return DM_INVALID;
  }
  pstSlave->sourceInfo.cloneGroupId = AF_WIN_CCD_CLONE_INVALID;
  af__ccd_normalize_clones(pstPlan->pastPaths, pstPlan->u32PathCnt, u32SlaveIdx);
  pstSlave->sourceInfo.cloneGroupId = pstMaster->sourceInfo.cloneGroupId;
  if (bSame)
  {
    pstSlave->sourceInfo.id = pstMaster->sourceInfo.id;
    pstSlave->sourceInfo.sourceModeInfoIdx = pstMaster->sourceInfo.sourceModeInfoIdx;
  }
  else
  {
    af__ccd_invalidate_all_modes(pstPlan->pastPaths, pstPlan->u32PathCnt);
  }
  return DM_SUCCESS;
}

static int af__ccd_apply_unmirror(dm_io af_win_ccd_plan_st *pstPlan, dm_in uint32 u32Idx)
{
  DISPLAYCONFIG_PATH_INFO *pstP = &pstPlan->pastPaths[u32Idx];
  DISPLAYCONFIG_MODE_INFO *pstM = af__ccd_src_mode(pstPlan, u32Idx);
  uint32 u32ModeIdx = pstP->sourceInfo.sourceModeInfoIdx;

  pstP->sourceInfo.cloneGroupId = AF_WIN_CCD_CLONE_INVALID;
  af__ccd_normalize_clones(pstPlan->pastPaths, pstPlan->u32PathCnt, u32Idx);
  pstP->sourceInfo.cloneGroupId = af__ccd_next_clone_group(pstPlan->pastPaths, pstPlan->u32PathCnt);
  if ((NULL != pstM) && af__ccd_mode_is_shared(pstPlan->pastPaths, pstPlan->u32PathCnt, u32Idx,
                                               u32ModeIdx))
  {
    uint32 u32NewIdx = *(pstPlan->pu32ModeCnt);
    int32 i32Right = af__ccd_right_edge(pstPlan, u32Idx);
    if (u32NewIdx >= pstPlan->u32ModeCap) { return DM_TOO_BIG; }
    pstPlan->pastModes[u32NewIdx] = *pstM;
    pstP->sourceInfo.id = af__ccd_next_source_id(pstPlan->pastPaths, pstPlan->u32PathCnt,
                                                 pstP->sourceInfo.adapterId, u32Idx);
    pstPlan->pastModes[u32NewIdx].id = pstP->sourceInfo.id;
    pstPlan->pastModes[u32NewIdx].adapterId = pstP->sourceInfo.adapterId;
    pstP->sourceInfo.sourceModeInfoIdx = u32NewIdx;
    *(pstPlan->pu32ModeCnt) = u32NewIdx + 1u;
    pstPlan->pastModes[u32NewIdx].sourceMode.position.x = i32Right;
    pstPlan->pastModes[u32NewIdx].sourceMode.position.y = 0;
    return DM_SUCCESS;
  }
  af__ccd_invalidate_all_modes(pstPlan->pastPaths, pstPlan->u32PathCnt);
  return DM_SUCCESS;
}

static void af__ccd_sync_clone_origin(dm_io af_win_ccd_plan_st *pstPlan, dm_in uint32 u32RefIdx,
                                      dm_in int32 i32X, dm_in int32 i32Y)
{
  uint32 u32Grp = pstPlan->pastPaths[u32RefIdx].sourceInfo.cloneGroupId;
  uint32 i = 0u;

  if (AF_WIN_CCD_CLONE_INVALID == u32Grp) { return; }
  for (i = 0u; i < pstPlan->u32PathCnt; i++)
  {
    DISPLAYCONFIG_MODE_INFO *pstM = NULL;
    if (pstPlan->pastPaths[i].sourceInfo.cloneGroupId != u32Grp) { continue; }
    pstM = af__ccd_src_mode(pstPlan, i);
    if (NULL != pstM)
    {
      pstM->sourceMode.position.x = i32X;
      pstM->sourceMode.position.y = i32Y;
    }
  }
}

static void af__ccd_ensure_primary(dm_io af_win_ccd_plan_st *pstPlan)
{
  bool_t bHasPrimary = DM_FALSE;
  int32 i32ShiftX = 0;
  int32 i32ShiftY = 0;
  bool_t bHasShift = DM_FALSE;
  uint32 i = 0u;

  for (i = 0u; i < pstPlan->u32PathCnt; i++)
  {
    DISPLAYCONFIG_MODE_INFO *pstM = af__ccd_src_mode(pstPlan, i);
    if (NULL == pstM) { continue; }
    if ((0 == pstM->sourceMode.position.x) && (0 == pstM->sourceMode.position.y))
    {
      bHasPrimary = DM_TRUE;
      break;
    }
    if (!bHasShift)
    {
      i32ShiftX = pstM->sourceMode.position.x;
      i32ShiftY = pstM->sourceMode.position.y;
      bHasShift = DM_TRUE;
    }
  }
  if (bHasPrimary || (!bHasShift)) { return; }
  for (i = 0u; i < *(pstPlan->pu32ModeCnt); i++)
  {
    if (DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE == pstPlan->pastModes[i].infoType)
    {
      pstPlan->pastModes[i].sourceMode.position.x -= i32ShiftX;
      pstPlan->pastModes[i].sourceMode.position.y -= i32ShiftY;
    }
  }
}

int af_win_ccd_transform_layout(dm_io af_win_ccd_plan_st *pstPlan,
                                dm_in const af_plat_disp_origin_st *pastItems,
                                dm_in uint32 u32ItemCnt)
{
  uint32 i = 0u;

  if ((NULL == pstPlan) || (NULL == pstPlan->pastPaths) || (NULL == pstPlan->pastModes) ||
      (NULL == pstPlan->pu32ModeCnt) || (0u == pstPlan->u32PathCnt) || (NULL == pastItems) ||
      (0u == u32ItemCnt))
  {
    return DM_INVALID;
  }

  /* 第一阶段：处理复制 / 解除复制 */
  for (i = 0u; i < u32ItemCnt; i++)
  {
    int iIdx = af__ccd_find_path(pstPlan->pastPaths, pstPlan->u32PathCnt, pastItems[i].u32DispId);
    if (iIdx < 0) { return DM_NOT_FOUND; }
    if (0u != pastItems[i].u32MirrorOf)
    {
      int iMaster = af__ccd_find_path(pstPlan->pastPaths, pstPlan->u32PathCnt,
                                      pastItems[i].u32MirrorOf);
      if (iMaster < 0) { return DM_NOT_FOUND; }
      if (DM_SUCCESS != af__ccd_apply_mirror(pstPlan, (uint32)iIdx, (uint32)iMaster))
      {
        return DM_INVALID;
      }
    }
    else if (pastItems[i].bUnmirror)
    {
      int iRc = af__ccd_apply_unmirror(pstPlan, (uint32)iIdx);
      if (DM_SUCCESS != iRc) { return iRc; }
    }
  }

  /* 第二阶段：处理扩展相对坐标与主屏切换 */
  for (i = 0u; i < u32ItemCnt; i++)
  {
    int iIdx = 0;
    DISPLAYCONFIG_MODE_INFO *pstM = NULL;
    if (!pastItems[i].bSetOrigin) { continue; }
    iIdx = af__ccd_find_path(pstPlan->pastPaths, pstPlan->u32PathCnt, pastItems[i].u32DispId);
    if (iIdx < 0) { return DM_NOT_FOUND; }
    pstM = af__ccd_src_mode(pstPlan, (uint32)iIdx);
    if (NULL == pstM) { return DM_INVALID; }
    pstM->sourceMode.position.x = pastItems[i].i32X;
    pstM->sourceMode.position.y = pastItems[i].i32Y;
    af__ccd_sync_clone_origin(pstPlan, (uint32)iIdx, pastItems[i].i32X, pastItems[i].i32Y);
  }

  /* 第三阶段：保证存在位于 (0, 0) 的 Windows 主屏 */
  af__ccd_ensure_primary(pstPlan);
  return DM_SUCCESS;
}

/* ============================ af_plat 公开布局与镜像接口 ============================ */

static int af__ccd_exec_stage(dm_in const af_plat_disp_origin_st *pastItems, dm_in uint32 u32Count)
{
  DISPLAYCONFIG_PATH_INFO astPaths[AF_WIN_CCD_PATHS_MAX];
  DISPLAYCONFIG_MODE_INFO astModes[AF_WIN_CCD_MODES_MAX];
  UINT32 u32PathCnt = AF_WIN_CCD_PATHS_MAX;
  UINT32 u32ModeCnt = AF_WIN_CCD_MODES_MAX;
  UINT32 u32CommitModes = 0u;
  DISPLAYCONFIG_MODE_INFO *pstCommitModes = NULL;
  af_win_ccd_plan_st stPlan;
  LONG lRc = ERROR_GEN_FAILURE;
  int iRc = DM_SUCCESS;

  lRc = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE, &u32PathCnt, astPaths,
                           &u32ModeCnt, astModes, NULL);
  if ((ERROR_SUCCESS != lRc) || (0u == u32PathCnt))
  {
    DM_LOG_WARN("QueryDisplayConfig failed rc=%ld paths=%u", lRc, (unsigned)u32PathCnt);
    return DM_FAILD;
  }

  stPlan = (af_win_ccd_plan_st){astPaths, u32PathCnt, astModes, &u32ModeCnt, AF_WIN_CCD_MODES_MAX};
  iRc = af_win_ccd_transform_layout(&stPlan, pastItems, u32Count);
  if (DM_SUCCESS != iRc) { return iRc; }

  if (af_win_ccd_has_mode_refs(astPaths, u32PathCnt, u32ModeCnt))
  {
    u32CommitModes = u32ModeCnt;
    pstCommitModes = astModes;
  }
  lRc = SetDisplayConfig(u32PathCnt, astPaths, u32CommitModes, pstCommitModes,
                         SDC_VALIDATE | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES |
                             SDC_VIRTUAL_MODE_AWARE);
  if (ERROR_SUCCESS != lRc)
  {
    DM_LOG_WARN("SetDisplayConfig validate failed rc=%ld paths=%u modes=%u", lRc,
                (unsigned)u32PathCnt, (unsigned)u32CommitModes);
    return DM_INVALID;
  }

  lRc = SetDisplayConfig(u32PathCnt, astPaths, u32CommitModes, pstCommitModes,
                         SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES |
                             SDC_SAVE_TO_DATABASE | SDC_VIRTUAL_MODE_AWARE);
  if (ERROR_SUCCESS != lRc)
  {
    DM_LOG_WARN("SetDisplayConfig apply failed rc=%ld", lRc);
    return DM_FAILD;
  }
  af_win_disp_force_refresh();
  return DM_SUCCESS;
}

int af_plat_disp_apply_layout(dm_in const af_plat_disp_origin_st *pastItems, dm_in uint32 u32Count)
{
  af_plat_disp_origin_st astTopo[AF_WIN_CCD_PATHS_MAX];
  af_plat_disp_origin_st astOrig[AF_WIN_CCD_PATHS_MAX];
  uint32 au32Cnt[2] = {0u, 0u};

  if ((NULL == pastItems) || (0u == u32Count) || (u32Count > AF_WIN_CCD_PATHS_MAX))
  {
    return DM_INVALID;
  }
  if (af_win_ccd_split_layout(pastItems, u32Count, astTopo, astOrig, au32Cnt))
  {
    int iRc = af__ccd_exec_stage(astTopo, au32Cnt[0]);
    if (DM_SUCCESS != iRc) { return iRc; }
    return af__ccd_exec_stage(astOrig, au32Cnt[1]);
  }
  return af__ccd_exec_stage(pastItems, u32Count);
}

/* ============================ 虚拟屏到达后 CCD 扩展激活 ============================ */

static bool_t af__ccd_active_uses_source(dm_in const DISPLAYCONFIG_PATH_INFO *pastPaths,
                                         dm_in uint32 u32PathCnt, dm_in LUID stSrcLuid,
                                         dm_in uint32 u32SrcId)
{
  uint32 i = 0u;

  for (i = 0u; i < u32PathCnt; i++)
  {
    if ((0u != (pastPaths[i].flags & DISPLAYCONFIG_PATH_ACTIVE)) &&
        af__ccd_same_luid(pastPaths[i].sourceInfo.adapterId, stSrcLuid) &&
        (pastPaths[i].sourceInfo.id == u32SrcId))
    {
      return DM_TRUE;
    }
  }
  return DM_FALSE;
}

static int af__ccd_pick_inactive_target(dm_in const DISPLAYCONFIG_PATH_INFO *pastPaths,
                                        dm_in uint32 u32PathCnt, dm_in LUID stLuid,
                                        dm_in uint32 u32TargetId)
{
  int iBest = -1;
  int iBestScore = -1;
  uint32 i = 0u;

  for (i = 0u; i < u32PathCnt; i++)
  {
    int iScore = 0;
    if ((!af__ccd_same_luid(pastPaths[i].targetInfo.adapterId, stLuid)) ||
        (pastPaths[i].targetInfo.id != u32TargetId))
    {
      continue;
    }
    if (0u != (pastPaths[i].flags & DISPLAYCONFIG_PATH_ACTIVE)) { return -2; }
    if (pastPaths[i].targetInfo.targetAvailable) { iScore += 2; }
    if (!af__ccd_active_uses_source(pastPaths, u32PathCnt, pastPaths[i].sourceInfo.adapterId,
                                    pastPaths[i].sourceInfo.id))
    {
      iScore += 1;
    }
    if (iScore > iBestScore) { iBestScore = iScore; iBest = (int)i; }
  }
  return iBest;
}

static int32 af__ccd_active_right_edge(dm_in const DISPLAYCONFIG_PATH_INFO *pastPaths,
                                       dm_in uint32 u32PathCnt,
                                       dm_in const DISPLAYCONFIG_MODE_INFO *pastModes,
                                       dm_in uint32 u32ModeCnt)
{
  int32 i32Right = 0;
  bool_t bAny = DM_FALSE;
  uint32 i = 0u;

  for (i = 0u; i < u32PathCnt; i++)
  {
    uint32 u32Idx = pastPaths[i].sourceInfo.modeInfoIdx;
    int32 i32Edge = 0;
    if ((0u == (pastPaths[i].flags & DISPLAYCONFIG_PATH_ACTIVE)) || (u32Idx >= u32ModeCnt) ||
        (DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE != pastModes[u32Idx].infoType))
    {
      continue;
    }
    i32Edge = pastModes[u32Idx].sourceMode.position.x + (int32)pastModes[u32Idx].sourceMode.width;
    if ((!bAny) || (i32Edge > i32Right)) { i32Right = i32Edge; bAny = DM_TRUE; }
  }
  return i32Right;
}

int af_win_ccd_build_activate_plan(dm_io af_win_ccd_plan_st *pstPlan, dm_in LUID stLuid,
                                   dm_in uint32 u32TargetId, dm_in uint32 u32WantW,
                                   dm_in uint32 u32WantH)
{
  DISPLAYCONFIG_PATH_INFO stChosen;
  int iPick = -1;
  int32 i32Right = 0;
  uint32 u32OutCnt = 0u;
  uint32 i = 0u;

  if ((NULL == pstPlan) || (NULL == pstPlan->pastPaths) || (NULL == pstPlan->pastModes) ||
      (NULL == pstPlan->pu32ModeCnt) || (0u == pstPlan->u32PathCnt))
  {
    return DM_INVALID;
  }
  iPick = af__ccd_pick_inactive_target(pstPlan->pastPaths, pstPlan->u32PathCnt, stLuid,
                                       u32TargetId);
  if (-2 == iPick) { return DM_EXISTS; }
  if (iPick < 0) { return DM_NOT_FOUND; }

  stChosen = pstPlan->pastPaths[iPick];
  i32Right = af__ccd_active_right_edge(pstPlan->pastPaths, pstPlan->u32PathCnt,
                                       pstPlan->pastModes, *(pstPlan->pu32ModeCnt));
  for (i = 0u; i < pstPlan->u32PathCnt; i++)
  {
    if (0u != (pstPlan->pastPaths[i].flags & DISPLAYCONFIG_PATH_ACTIVE))
    {
      pstPlan->pastPaths[u32OutCnt++] = pstPlan->pastPaths[i];
    }
  }
  if (af__ccd_active_uses_source(pstPlan->pastPaths, u32OutCnt, stChosen.sourceInfo.adapterId,
                                 stChosen.sourceInfo.id))
  {
    stChosen.sourceInfo.id = af__ccd_next_source_id(pstPlan->pastPaths, u32OutCnt,
                                                    stChosen.sourceInfo.adapterId, u32OutCnt);
  }
  stChosen.flags |= DISPLAYCONFIG_PATH_ACTIVE;
  stChosen.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
  stChosen.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
  stChosen.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
  stChosen.targetInfo.scaling = DISPLAYCONFIG_SCALING_PREFERRED;
  stChosen.targetInfo.refreshRate.Numerator = 0u;
  stChosen.targetInfo.refreshRate.Denominator = 0u;
  stChosen.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_UNSPECIFIED;

  if ((u32WantW > 0u) && (u32WantH > 0u) && (*(pstPlan->pu32ModeCnt) < pstPlan->u32ModeCap))
  {
    uint32 u32NewIdx = *(pstPlan->pu32ModeCnt);
    DISPLAYCONFIG_MODE_INFO *pstM = &pstPlan->pastModes[u32NewIdx];
    memset(pstM, 0, sizeof(*pstM));
    pstM->infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
    pstM->id = stChosen.sourceInfo.id;
    pstM->adapterId = stChosen.sourceInfo.adapterId;
    pstM->sourceMode.width = u32WantW;
    pstM->sourceMode.height = u32WantH;
    pstM->sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
    pstM->sourceMode.position.x = i32Right;
    pstM->sourceMode.position.y = 0;
    stChosen.sourceInfo.modeInfoIdx = u32NewIdx;
    *(pstPlan->pu32ModeCnt) = u32NewIdx + 1u;
  }
  pstPlan->pastPaths[u32OutCnt++] = stChosen;
  pstPlan->u32PathCnt = u32OutCnt;
  return DM_SUCCESS;
}

static int af__ccd_query_all_paths(dm_out DISPLAYCONFIG_PATH_INFO **ppPaths,
                                   dm_out uint32 *pu32PathCnt,
                                   dm_out DISPLAYCONFIG_MODE_INFO **ppModes,
                                   dm_out uint32 *pu32ModeCnt, dm_out uint32 *pu32ModeCap)
{
  uint32 u32Try = 0u;

  *ppPaths = NULL;
  *ppModes = NULL;
  *pu32PathCnt = 0u;
  *pu32ModeCnt = 0u;
  *pu32ModeCap = 0u;

  for (u32Try = 0u; u32Try < 3u; u32Try++)
  {
    UINT32 u32P = 0u;
    UINT32 u32M = 0u;
    UINT32 u32MCap = 0u;
    DISPLAYCONFIG_PATH_INFO *pstP = NULL;
    DISPLAYCONFIG_MODE_INFO *pstM = NULL;
    LONG lRc = GetDisplayConfigBufferSizes(QDC_ALL_PATHS, &u32P, &u32M);

    if ((ERROR_SUCCESS != lRc) || (0u == u32P))
    {
      DM_LOG_WARN("GetDisplayConfigBufferSizes(QDC_ALL_PATHS) failed rc=%ld paths=%u", lRc,
                  (unsigned)u32P);
      return DM_FAILD;
    }
    u32MCap = u32M + 2u;
    pstP = (DISPLAYCONFIG_PATH_INFO *)dm_malloc_tag((size_t)u32P * sizeof(*pstP), DM_MEM_TAG_JSON);
    pstM = (DISPLAYCONFIG_MODE_INFO *)dm_malloc_tag((size_t)u32MCap * sizeof(*pstM), DM_MEM_TAG_JSON);
    if ((NULL == pstP) || (NULL == pstM))
    {
      if (NULL != pstP) { dm_free_tag(pstP); }
      if (NULL != pstM) { dm_free_tag(pstM); }
      return DM_ALLOC;
    }
    lRc = QueryDisplayConfig(QDC_ALL_PATHS, &u32P, pstP, &u32M, pstM, NULL);
    if (ERROR_SUCCESS == lRc)
    {
      *ppPaths = pstP;
      *pu32PathCnt = u32P;
      *ppModes = pstM;
      *pu32ModeCnt = u32M;
      *pu32ModeCap = u32MCap;
      return DM_SUCCESS;
    }
    dm_free_tag(pstP);
    dm_free_tag(pstM);
    if (ERROR_INSUFFICIENT_BUFFER != lRc)
    {
      DM_LOG_WARN("QueryDisplayConfig(QDC_ALL_PATHS) failed rc=%ld", lRc);
      return DM_FAILD;
    }
  }
  return DM_FAILD;
}

static uint32 af__ccd_count_active(dm_in const DISPLAYCONFIG_PATH_INFO *pastPaths,
                                   dm_in uint32 u32PathCnt)
{
  uint32 u32Cnt = 0u;
  uint32 i = 0u;
  for (i = 0u; i < u32PathCnt; i++)
  {
    if (0u != (pastPaths[i].flags & DISPLAYCONFIG_PATH_ACTIVE)) { u32Cnt++; }
  }
  return u32Cnt;
}

int af_win_ccd_activate_target(dm_in LUID stLuid, dm_in uint32 u32TargetId,
                               dm_in uint32 u32WantW, dm_in uint32 u32WantH)
{
  DISPLAYCONFIG_PATH_INFO *pastPaths = NULL;
  DISPLAYCONFIG_MODE_INFO *pastModes = NULL;
  uint32 u32PathCnt = 0u;
  uint32 u32ModeCnt = 0u;
  uint32 u32ModeCap = 0u;
  uint32 u32OrigModes = 0u;
  uint32 u32ActiveBefore = 0u;
  af_win_ccd_plan_st stPlan;
  LONG lRc = ERROR_GEN_FAILURE;
  int iRc = af__ccd_query_all_paths(&pastPaths, &u32PathCnt, &pastModes, &u32ModeCnt, &u32ModeCap);

  if (DM_SUCCESS != iRc) { return iRc; }
  u32OrigModes = u32ModeCnt;
  u32ActiveBefore = af__ccd_count_active(pastPaths, u32PathCnt);
  stPlan = (af_win_ccd_plan_st){pastPaths, u32PathCnt, pastModes, &u32ModeCnt, u32ModeCap};
  iRc = af_win_ccd_build_activate_plan(&stPlan, stLuid, u32TargetId, u32WantW, u32WantH);
  if ((DM_EXISTS == iRc) || (DM_SUCCESS != iRc))
  {
    dm_free_tag(pastPaths);
    dm_free_tag(pastModes);
    if (DM_EXISTS == iRc) { af_win_disp_force_refresh(); return DM_SUCCESS; }
    return iRc;
  }

  lRc = SetDisplayConfig(stPlan.u32PathCnt, pastPaths, u32ModeCnt,
                         (u32ModeCnt > 0u) ? pastModes : NULL,
                         SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES |
                             SDC_SAVE_TO_DATABASE);
  if (ERROR_SUCCESS != lRc)
  {
    DM_LOG_WARN("SetDisplayConfig activate(explicit %ux%u) failed rc=%ld, retrying auto-mode",
                (unsigned)u32WantW, (unsigned)u32WantH, lRc);
    pastPaths[stPlan.u32PathCnt - 1u].sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
    pastPaths[stPlan.u32PathCnt - 1u].targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
    lRc = SetDisplayConfig(stPlan.u32PathCnt, pastPaths, u32OrigModes,
                           (u32OrigModes > 0u) ? pastModes : NULL,
                           SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES |
                               SDC_SAVE_TO_DATABASE);
  }
  if ((ERROR_SUCCESS != lRc) && (0u == u32ActiveBefore))
  {
    DM_LOG_WARN("SetDisplayConfig activate(headless auto) failed rc=%ld, forcing mode enum", lRc);
    lRc = SetDisplayConfig(stPlan.u32PathCnt, pastPaths, u32OrigModes,
                           (u32OrigModes > 0u) ? pastModes : NULL,
                           SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES |
                               SDC_FORCE_MODE_ENUMERATION);
  }
  else if (ERROR_SUCCESS != lRc)
  {
    DM_LOG_WARN("SetDisplayConfig activate(auto) failed rc=%ld, retrying SDC_TOPOLOGY_EXTEND", lRc);
    lRc = SetDisplayConfig(0u, NULL, 0u, NULL, SDC_TOPOLOGY_EXTEND | SDC_APPLY);
  }
  dm_free_tag(pastPaths);
  dm_free_tag(pastModes);
  if (ERROR_SUCCESS != lRc)
  {
    DM_LOG_WARN("SetDisplayConfig activate failed target=%u activeBefore=%u rc=%ld",
                (unsigned)u32TargetId, (unsigned)u32ActiveBefore, lRc);
    return DM_FAILD;
  }
  DM_LOG_INFO("activated AfarVDD target=%u in CCD topology (activeBefore=%u, %ux%u)",
              (unsigned)u32TargetId, (unsigned)u32ActiveBefore, (unsigned)u32WantW,
              (unsigned)u32WantH);
  af_win_disp_force_refresh();
  return DM_SUCCESS;
}

int af_plat_disp_mirror(uint32 u32DispId, uint32 u32MasterId)
{
  af_plat_disp_origin_st stOp;

  if (0u == u32DispId) { return DM_INVALID; }
  memset(&stOp, 0, sizeof(stOp));
  stOp.u32DispId = u32DispId;
  if (0u == u32MasterId) { stOp.bUnmirror = DM_TRUE; }
  else { stOp.u32MirrorOf = u32MasterId; }
  return af_plat_disp_apply_layout(&stOp, 1u);
}

bool_t af_plat_video_view(dm_in uint32 u32DispId, dm_in const af_rect_f_st *pstBounds,
                          dm_in uint16 u16W, dm_in uint16 u16H, dm_out af_video_view_st *pstView)
{
  double dScale = 0.0;
  double dW = 0.0;
  double dH = 0.0;

  if ((0u == u32DispId) || (NULL == pstBounds) || (NULL == pstView) || (0u == u16W) ||
      (0u == u16H) || (!isfinite(pstBounds->dX)) || (!isfinite(pstBounds->dY)) ||
      (!isfinite(pstBounds->dW)) || (!isfinite(pstBounds->dH)) || (pstBounds->dW <= 0.0) ||
      (pstBounds->dH <= 0.0))
  {
    return DM_FALSE;
  }
  dScale = fmin((double)u16W / pstBounds->dW, (double)u16H / pstBounds->dH);
  dW = fmax(1.0, round(pstBounds->dW * dScale));
  dH = fmax(1.0, round(pstBounds->dH * dScale));
  pstView->u32DispId = u32DispId;
  pstView->stBounds = *pstBounds;
  pstView->stContent.dX = floor(((double)u16W - dW) / 2.0) / (double)u16W;
  pstView->stContent.dY = floor(((double)u16H - dH) / 2.0) / (double)u16H;
  pstView->stContent.dW = dW / (double)u16W;
  pstView->stContent.dH = dH / (double)u16H;
  return DM_TRUE;
}

void af_win_calc_enc_size(dm_in uint32 u32SrcW, dm_in uint32 u32SrcH,
                          dm_out uint16 *pu16EncW, dm_out uint16 *pu16EncH)
{
  uint32 u32OutW = u32SrcW;
  uint32 u32OutH = u32SrcH;
  uint32 u32Max = (u32SrcW >= u32SrcH) ? u32SrcW : u32SrcH;

  if ((NULL == pu16EncW) || (NULL == pu16EncH)) { return; }
  if ((0u == u32SrcW) || (0u == u32SrcH)) { *pu16EncW = 0u; *pu16EncH = 0u; return; }
  if (u32Max > AF_WIN_ENC_MAX_LONG_PX)
  {
    if (u32SrcW >= u32SrcH)
    {
      u32OutW = AF_WIN_ENC_MAX_LONG_PX;
      u32OutH = (uint32)(((uint64)u32SrcH * (uint64)AF_WIN_ENC_MAX_LONG_PX) / (uint64)u32SrcW);
    }
    else
    {
      u32OutH = AF_WIN_ENC_MAX_LONG_PX;
      u32OutW = (uint32)(((uint64)u32SrcW * (uint64)AF_WIN_ENC_MAX_LONG_PX) / (uint64)u32SrcH);
    }
  }
  u32OutW &= (~1u);
  u32OutH &= (~1u);
  if (u32OutW < 2u) { u32OutW = 2u; }
  if (u32OutH < 2u) { u32OutH = 2u; }
  *pu16EncW = (u32OutW > 65535u) ? 65535u : (uint16)u32OutW;
  *pu16EncH = (u32OutH > 65535u) ? 65535u : (uint16)u32OutH;
}
