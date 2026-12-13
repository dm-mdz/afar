/**
 ******************************************************************************
 * @file    af_win_disp.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows 多显示器枚举、虚拟屏识别、镜像拓扑检测、边界与模式切换、防抖监听。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_disp"

#include "af_win_int.h"
#include "af_vdd_ioctl.h"

#include <dm/link.h>
#include <dm/thread.h>

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define AF_WIN_DISP_DEBOUNCE_MS  200u
#define AF_WIN_DISP_PATHS_MAX    64u
#define AF_WIN_DISP_MODES_MAX    128u
#define AF_WIN_CLONE_GRP_INVALID 0xFFFFu
#define AF_WIN_SRC_IDX_INVALID   0xFFFFu

typedef struct af__win_disp_ent
{
  af_disp_info_st stInfo;
  HMONITOR hMon;
  WCHAR awcDev[CCHDEVICENAME];
  LUID stAdapterLuid;
  uint32 u32TargetId;
  uint32 u32CloneGrp;
  RECT stRect;
  bool_t bPrimary;
  bool_t bVirtual;
} af__win_disp_ent_st;

typedef struct af__win_mon_map
{
  HMONITOR ahMon[AF_DISP_MAX];
  WCHAR aawcDev[AF_DISP_MAX][CCHDEVICENAME];
  RECT astRect[AF_DISP_MAX];
  bool_t abPrimary[AF_DISP_MAX];
  uint32 u32Cnt;
} af__win_mon_map_st;

static SRWLOCK g_stWinDispLock = SRWLOCK_INIT;
static af__win_disp_ent_st g_astWinDisps[AF_DISP_MAX];
static uint32 g_u32WinDispCnt = 0u;
static _Atomic uint g_uiDispWatchLink = 0u;
static SRWLOCK g_stDispTimerLock = SRWLOCK_INIT;
static HANDLE g_hDispDebounceTimer = NULL;

/* ============================ ID、UUID 与虚拟屏判定辅助 ============================ */

static uint32 af__win_fnv1a_wstr(dm_in const WCHAR *pwcStr)
{
  uint32 u32H = 2166136261u;
  size_t i = 0u;

  if (NULL == pwcStr) { return 1u; }
  for (i = 0u; L'\0' != pwcStr[i]; i++)
  {
    u32H = (u32H ^ (uint32)(pwcStr[i] & 0xFFu)) * 16777619u;
    u32H = (u32H ^ (uint32)((pwcStr[i] >> 8) & 0xFFu)) * 16777619u;
  }
  return (0u == u32H) ? 1u : u32H;
}

uint32 af_win_disp_id_from_target(dm_in LUID stLuid, dm_in uint32 u32TargetId)
{
  uint32 u32Id = (uint32)(stLuid.LowPart ^ (u32TargetId << 16));

  return (0u == u32Id) ? 1u : u32Id;
}

static bool_t af__win_tech_is_builtin(dm_in DISPLAYCONFIG_VIDEO_OUTPUT_TECHNOLOGY eTech)
{
  return (DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL == eTech) ||
         (DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED == eTech) ||
         (DISPLAYCONFIG_OUTPUT_TECHNOLOGY_LVDS == eTech) ||
         (DISPLAYCONFIG_OUTPUT_TECHNOLOGY_UDI_EMBEDDED == eTech);
}

static bool_t af__win_is_afar_virtual(dm_in LUID stLuid, dm_in uint32 u32TargetId,
                                      dm_in DISPLAYCONFIG_VIDEO_OUTPUT_TECHNOLOGY eTech,
                                      dm_in const DISPLAYCONFIG_TARGET_DEVICE_NAME *pstTgt)
{
  if (af_win_vdd_is_virtual_target(stLuid, u32TargetId)) { return DM_TRUE; }
  if ((NULL != pstTgt) && (AF_VDD_EDID_PRODUCT_ID == pstTgt->edidProductCodeId) &&
      ((AF_VDD_EDID_MFR_LE == pstTgt->edidManufactureId) ||
       (AF_VDD_EDID_MFR_BE == pstTgt->edidManufactureId)))
  {
    return DM_TRUE;
  }
  if (((DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL == eTech) ||
       (DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_WIRED == eTech)) &&
      (NULL != pstTgt) && (0 == _wcsnicmp(pstTgt->monitorFriendlyDeviceName, L"Afar", 4u)))
  {
    return DM_TRUE;
  }
  return DM_FALSE;
}

static void af__win_fill_uuid(dm_out uint8 au8Uuid[16], dm_in LUID stLuid,
                              dm_in uint32 u32TargetId, dm_in uint32 u32Vendor,
                              dm_in uint32 u32Model)
{
  uint32 au32Raw[4] = {(uint32)stLuid.LowPart, (uint32)stLuid.HighPart, u32TargetId,
                       (u32Vendor << 16) ^ u32Model};
  memcpy(au8Uuid, au32Raw, 16u);
}

static BOOL CALLBACK af__win_mon_map_cb(HMONITOR hMon, HDC hDc, LPRECT pstRect, LPARAM lParam)
{
  af__win_mon_map_st *pstMap = (af__win_mon_map_st *)lParam;
  MONITORINFOEXW stMi;

  (void)hDc;
  (void)pstRect;
  if ((NULL == pstMap) || (pstMap->u32Cnt >= AF_DISP_MAX)) { return FALSE; }
  memset(&stMi, 0, sizeof(stMi));
  stMi.cbSize = sizeof(stMi);
  if (!GetMonitorInfoW(hMon, (LPMONITORINFO)&stMi)) { return TRUE; }
  pstMap->ahMon[pstMap->u32Cnt] = hMon;
  pstMap->astRect[pstMap->u32Cnt] = stMi.rcMonitor;
  pstMap->abPrimary[pstMap->u32Cnt] = (0u != (stMi.dwFlags & MONITORINFOF_PRIMARY)) ? DM_TRUE
                                                                                    : DM_FALSE;
  wcsncpy(pstMap->aawcDev[pstMap->u32Cnt], stMi.szDevice, CCHDEVICENAME - 1u);
  pstMap->aawcDev[pstMap->u32Cnt][CCHDEVICENAME - 1u] = L'\0';
  pstMap->u32Cnt++;
  return TRUE;
}

static int af__win_mon_map_find(dm_in const af__win_mon_map_st *pstMap, dm_in const WCHAR *pwcDev)
{
  uint32 i = 0u;

  for (i = 0u; i < pstMap->u32Cnt; i++)
  {
    if (0 == _wcsicmp(pstMap->aawcDev[i], pwcDev)) { return (int)i; }
  }
  return -1;
}

static uint32 af__win_make_unique_id(dm_in const af__win_disp_ent_st *pastEnts, dm_in uint32 u32Cnt,
                                     dm_in uint32 u32Cand)
{
  uint32 u32Id = (0u == u32Cand) ? 1u : u32Cand;
  uint32 i = 0u;
  bool_t bDup = DM_TRUE;

  while (bDup)
  {
    bDup = DM_FALSE;
    for (i = 0u; i < u32Cnt; i++)
    {
      if (pastEnts[i].stInfo.u32Id == u32Id)
      {
        u32Id = (0xFFFFFFFFu == u32Id) ? 1u : (u32Id + 1u);
        bDup = DM_TRUE;
        break;
      }
    }
  }
  return u32Id;
}

/* ============================ QueryDisplayConfig 主路径枚举 ============================ */

static void af__win_fill_ent_name(dm_out af__win_disp_ent_st *pstE,
                                  dm_in const DISPLAYCONFIG_TARGET_DEVICE_NAME *pstTgt,
                                  dm_in bool_t bHasTgt)
{
  if (bHasTgt && (L'\0' != pstTgt->monitorFriendlyDeviceName[0]))
  {
    if (DM_SUCCESS == af_win_wide_to_utf8(pstTgt->monitorFriendlyDeviceName, pstE->stInfo.acName,
                                          sizeof(pstE->stInfo.acName)))
    {
      return;
    }
  }
  if (pstE->bVirtual)
  {
    snprintf(pstE->stInfo.acName, sizeof(pstE->stInfo.acName), "Afar Virtual Display");
  }
  else if (pstE->stInfo.bBuiltin)
  {
    snprintf(pstE->stInfo.acName, sizeof(pstE->stInfo.acName), "Built-in Display");
  }
  else
  {
    snprintf(pstE->stInfo.acName, sizeof(pstE->stInfo.acName), "Display %u",
             (unsigned)pstE->stInfo.u32Id);
  }
}

static void af__win_fill_ent_geom(dm_io af__win_disp_ent_st *pstE,
                                  dm_in const DISPLAYCONFIG_PATH_INFO *pstPath,
                                  dm_in const DISPLAYCONFIG_MODE_INFO *pastModes,
                                  dm_in uint32 u32ModeCnt, dm_in const af__win_mon_map_st *pstMap)
{
  uint32 u32SrcIdx = pstPath->sourceInfo.sourceModeInfoIdx;
  int iMap = af__win_mon_map_find(pstMap, pstE->awcDev);
  DEVMODEW stDm;
  uint64 u64Num = (uint64)pstPath->targetInfo.refreshRate.Numerator;
  uint64 u64Den = (uint64)pstPath->targetInfo.refreshRate.Denominator;

  if ((u32SrcIdx < u32ModeCnt) && (AF_WIN_SRC_IDX_INVALID != u32SrcIdx) &&
      (DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE == pastModes[u32SrcIdx].infoType))
  {
    const DISPLAYCONFIG_SOURCE_MODE *pstSm = &pastModes[u32SrcIdx].sourceMode;
    pstE->stRect.left = pstSm->position.x;
    pstE->stRect.top = pstSm->position.y;
    pstE->stRect.right = pstSm->position.x + (LONG)pstSm->width;
    pstE->stRect.bottom = pstSm->position.y + (LONG)pstSm->height;
    pstE->bPrimary = ((0 == pstSm->position.x) && (0 == pstSm->position.y)) ? DM_TRUE : DM_FALSE;
    pstE->stInfo.stCur.u32Pw = pstSm->width;
    pstE->stInfo.stCur.u32Ph = pstSm->height;
  }
  if (iMap >= 0)
  {
    pstE->hMon = pstMap->ahMon[iMap];
    if (pstE->stRect.right <= pstE->stRect.left)
    {
      pstE->stRect = pstMap->astRect[iMap];
      pstE->bPrimary = pstMap->abPrimary[iMap];
    }
  }
  else
  {
    POINT stPt = {pstE->stRect.left + 1, pstE->stRect.top + 1};
    pstE->hMon = MonitorFromPoint(stPt, MONITOR_DEFAULTTONEAREST);
  }

  memset(&stDm, 0, sizeof(stDm));
  stDm.dmSize = sizeof(stDm);
  if ((L'\0' != pstE->awcDev[0]) &&
      EnumDisplaySettingsExW(pstE->awcDev, ENUM_CURRENT_SETTINGS, &stDm, 0u))
  {
    if (0u == pstE->stInfo.stCur.u32Pw)
    {
      pstE->stInfo.stCur.u32Pw = (uint32)stDm.dmPelsWidth;
      pstE->stInfo.stCur.u32Ph = (uint32)stDm.dmPelsHeight;
    }
    pstE->stInfo.stCur.u32Hz100 = (uint32)stDm.dmDisplayFrequency * 100u;
  }
  if ((u64Num > 0u) && (u64Den > 0u))
  {
    pstE->stInfo.stCur.u32Hz100 = (uint32)((u64Num * 100ULL + (u64Den / 2ULL)) / u64Den);
  }
  pstE->stInfo.i32X = (int32)pstE->stRect.left;
  pstE->stInfo.i32Y = (int32)pstE->stRect.top;
  pstE->stInfo.u32BoundW = (pstE->stRect.right > pstE->stRect.left)
                               ? (uint32)(pstE->stRect.right - pstE->stRect.left)
                               : pstE->stInfo.stCur.u32Pw;
  pstE->stInfo.u32BoundH = (pstE->stRect.bottom > pstE->stRect.top)
                               ? (uint32)(pstE->stRect.bottom - pstE->stRect.top)
                               : pstE->stInfo.stCur.u32Ph;
  pstE->stInfo.stCur.u32W = pstE->stInfo.u32BoundW;
  pstE->stInfo.stCur.u32H = pstE->stInfo.u32BoundH;
  if (0u == pstE->stInfo.stCur.u32Pw)
  {
    pstE->stInfo.stCur.u32Pw = pstE->stInfo.u32BoundW;
    pstE->stInfo.stCur.u32Ph = pstE->stInfo.u32BoundH;
  }
  pstE->stInfo.stCur.bUsable = (pstE->stInfo.stCur.u32W > 0u) ? DM_TRUE : DM_FALSE;
  pstE->stInfo.bHasCur = pstE->stInfo.stCur.bUsable;
  pstE->stInfo.bMain = pstE->bPrimary;
}

static bool_t af__win_clones_match(dm_in uint32 u32GrpA, dm_in uint32 u32GrpB,
                                   dm_in const RECT *pstA, dm_in const RECT *pstB)
{
  if ((AF_WIN_CLONE_GRP_INVALID != u32GrpA) && (u32GrpA == u32GrpB)) { return DM_TRUE; }
  return ((pstA->right > pstA->left) && (pstA->bottom > pstA->top) && (pstA->left == pstB->left) &&
          (pstA->top == pstB->top) && (pstA->right == pstB->right) &&
          (pstA->bottom == pstB->bottom))
             ? DM_TRUE
             : DM_FALSE;
}

void af_win_disp_link_clones_ex(dm_io af_disp_info_st *pastInfos, dm_in const RECT *pastRects,
                                dm_in const uint32 *pau32Grps, dm_in const bool_t *pabVirtual,
                                dm_in uint32 u32Cnt)
{
  uint32 i = 0u;
  uint32 j = 0u;

  if ((NULL == pastInfos) || (NULL == pastRects) || (NULL == pau32Grps) || (NULL == pabVirtual))
  {
    return;
  }
  for (i = 0u; i < u32Cnt; i++)
  {
    uint32 u32Root = i;
    bool_t bHasMate = DM_FALSE;
    pastInfos[i].bInMirrorSet = DM_FALSE;
    pastInfos[i].u32MirrorOf = 0u;
    for (j = 0u; j < u32Cnt; j++)
    {
      if ((j == i) || (!af__win_clones_match(pau32Grps[i], pau32Grps[j], &pastRects[i],
                                             &pastRects[j])))
      {
        continue;
      }
      bHasMate = DM_TRUE;
      if (pabVirtual[u32Root] && (!pabVirtual[j])) { u32Root = j; }
      else if ((pabVirtual[u32Root] == pabVirtual[j]) && (j < u32Root)) { u32Root = j; }
    }
    if (bHasMate)
    {
      pastInfos[i].bInMirrorSet = DM_TRUE;
      pastInfos[i].u32MirrorOf = (u32Root == i) ? 0u : pastInfos[u32Root].u32Id;
    }
  }
}

static void af__win_link_clones(dm_io af__win_disp_ent_st *pastEnts, dm_in uint32 u32Cnt)
{
  af_disp_info_st astInfo[AF_DISP_MAX];
  RECT astRect[AF_DISP_MAX];
  uint32 au32Grp[AF_DISP_MAX];
  bool_t abVirt[AF_DISP_MAX];
  uint32 i = 0u;

  if (u32Cnt > AF_DISP_MAX) { u32Cnt = AF_DISP_MAX; }
  for (i = 0u; i < u32Cnt; i++)
  {
    astInfo[i] = pastEnts[i].stInfo;
    astRect[i] = pastEnts[i].stRect;
    au32Grp[i] = pastEnts[i].u32CloneGrp;
    abVirt[i] = pastEnts[i].bVirtual;
  }
  af_win_disp_link_clones_ex(astInfo, astRect, au32Grp, abVirt, u32Cnt);
  for (i = 0u; i < u32Cnt; i++)
  {
    pastEnts[i].stInfo.bInMirrorSet = astInfo[i].bInMirrorSet;
    pastEnts[i].stInfo.u32MirrorOf = astInfo[i].u32MirrorOf;
  }
}

static uint32 af__win_enum_ccd(dm_out af__win_disp_ent_st *pastEnts, dm_in uint32 u32Cap,
                               dm_in const af__win_mon_map_st *pstMap)
{
  DISPLAYCONFIG_PATH_INFO astPaths[AF_WIN_DISP_PATHS_MAX];
  DISPLAYCONFIG_MODE_INFO astModes[AF_WIN_DISP_MODES_MAX];
  UINT32 u32PathCnt = AF_WIN_DISP_PATHS_MAX;
  UINT32 u32ModeCnt = AF_WIN_DISP_MODES_MAX;
  uint32 u32Cnt = 0u;
  UINT32 i = 0u;
  LONG lRc = ERROR_GEN_FAILURE;

  lRc = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE,
                           &u32PathCnt, astPaths, &u32ModeCnt, astModes, NULL);
  if (ERROR_SUCCESS != lRc)
  {
    DM_LOG_WARN("QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS) failed rc=%ld", lRc);
    return 0u;
  }
  for (i = 0u; (i < u32PathCnt) && (u32Cnt < u32Cap); i++)
  {
    af__win_disp_ent_st *pstE = &pastEnts[u32Cnt];
    DISPLAYCONFIG_SOURCE_DEVICE_NAME stSrcName;
    DISPLAYCONFIG_TARGET_DEVICE_NAME stTgtName;
    bool_t bHasTgt = DM_FALSE;
    uint32 u32Id = 0u;

    memset(pstE, 0, sizeof(*pstE));
    pstE->stAdapterLuid = astPaths[i].targetInfo.adapterId;
    pstE->u32TargetId = astPaths[i].targetInfo.id;
    pstE->u32CloneGrp = astPaths[i].sourceInfo.cloneGroupId;

    memset(&stSrcName, 0, sizeof(stSrcName));
    stSrcName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    stSrcName.header.size = sizeof(stSrcName);
    stSrcName.header.adapterId = astPaths[i].sourceInfo.adapterId;
    stSrcName.header.id = astPaths[i].sourceInfo.id;
    if (ERROR_SUCCESS == DisplayConfigGetDeviceInfo(&stSrcName.header))
    {
      wcsncpy(pstE->awcDev, stSrcName.viewGdiDeviceName, CCHDEVICENAME - 1u);
      pstE->awcDev[CCHDEVICENAME - 1u] = L'\0';
    }

    memset(&stTgtName, 0, sizeof(stTgtName));
    stTgtName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
    stTgtName.header.size = sizeof(stTgtName);
    stTgtName.header.adapterId = astPaths[i].targetInfo.adapterId;
    stTgtName.header.id = astPaths[i].targetInfo.id;
    bHasTgt = (ERROR_SUCCESS == DisplayConfigGetDeviceInfo(&stTgtName.header)) ? DM_TRUE : DM_FALSE;

    pstE->bVirtual = af__win_is_afar_virtual(pstE->stAdapterLuid, pstE->u32TargetId,
                                             astPaths[i].targetInfo.outputTechnology,
                                             bHasTgt ? &stTgtName : NULL);
    if (pstE->bVirtual)
    {
      pstE->stInfo.u32Vendor = AF_VDD_AFAR_VENDOR_ID;
      pstE->stInfo.u32Model = AF_VDD_AFAR_MODEL_ID;
      pstE->stInfo.bBuiltin = DM_FALSE;
    }
    else
    {
      pstE->stInfo.u32Vendor = bHasTgt ? (uint32)stTgtName.edidManufactureId : 0u;
      if (0u == pstE->stInfo.u32Vendor) { pstE->stInfo.u32Vendor = 0x5749u; }
      pstE->stInfo.u32Model = bHasTgt ? (uint32)stTgtName.edidProductCodeId : 0u;
      pstE->stInfo.bBuiltin = af__win_tech_is_builtin(astPaths[i].targetInfo.outputTechnology);
    }
    pstE->stInfo.u32UnitNum = pstE->u32TargetId;
    u32Id = af_win_disp_id_from_target(pstE->stAdapterLuid, pstE->u32TargetId);
    pstE->stInfo.u32Id = af__win_make_unique_id(pastEnts, u32Cnt, u32Id);
    af__win_fill_uuid(pstE->stInfo.au8Uuid, pstE->stAdapterLuid, pstE->u32TargetId,
                      pstE->stInfo.u32Vendor, pstE->stInfo.u32Model);
    af__win_fill_ent_geom(pstE, &astPaths[i], astModes, u32ModeCnt, pstMap);
    af__win_fill_ent_name(pstE, &stTgtName, bHasTgt);
    u32Cnt++;
  }
  af__win_link_clones(pastEnts, u32Cnt);
  return u32Cnt;
}

static uint32 af__win_enum_fallback(dm_out af__win_disp_ent_st *pastEnts, dm_in uint32 u32Cap,
                                    dm_in const af__win_mon_map_st *pstMap)
{
  uint32 u32Cnt = 0u;
  uint32 i = 0u;

  for (i = 0u; (i < pstMap->u32Cnt) && (u32Cnt < u32Cap); i++)
  {
    af__win_disp_ent_st *pstE = &pastEnts[u32Cnt];
    DEVMODEW stDm;

    memset(pstE, 0, sizeof(*pstE));
    pstE->hMon = pstMap->ahMon[i];
    pstE->stRect = pstMap->astRect[i];
    pstE->bPrimary = pstMap->abPrimary[i];
    pstE->u32CloneGrp = AF_WIN_CLONE_GRP_INVALID;
    wcsncpy(pstE->awcDev, pstMap->aawcDev[i], CCHDEVICENAME - 1u);
    pstE->awcDev[CCHDEVICENAME - 1u] = L'\0';
    pstE->stInfo.u32Vendor = 0x5749u;
    pstE->stInfo.u32Id = af__win_make_unique_id(pastEnts, u32Cnt, af__win_fnv1a_wstr(pstE->awcDev));
    pstE->stInfo.bMain = pstE->bPrimary;
    pstE->stInfo.i32X = (int32)pstE->stRect.left;
    pstE->stInfo.i32Y = (int32)pstE->stRect.top;
    pstE->stInfo.u32BoundW = (uint32)(pstE->stRect.right - pstE->stRect.left);
    pstE->stInfo.u32BoundH = (uint32)(pstE->stRect.bottom - pstE->stRect.top);
    pstE->stInfo.stCur.u32W = pstE->stInfo.u32BoundW;
    pstE->stInfo.stCur.u32H = pstE->stInfo.u32BoundH;
    memset(&stDm, 0, sizeof(stDm));
    stDm.dmSize = sizeof(stDm);
    if (EnumDisplaySettingsExW(pstE->awcDev, ENUM_CURRENT_SETTINGS, &stDm, 0u))
    {
      pstE->stInfo.stCur.u32Pw = (uint32)stDm.dmPelsWidth;
      pstE->stInfo.stCur.u32Ph = (uint32)stDm.dmPelsHeight;
      pstE->stInfo.stCur.u32Hz100 = (uint32)stDm.dmDisplayFrequency * 100u;
    }
    if (0u == pstE->stInfo.stCur.u32Pw)
    {
      pstE->stInfo.stCur.u32Pw = pstE->stInfo.u32BoundW;
      pstE->stInfo.stCur.u32Ph = pstE->stInfo.u32BoundH;
    }
    pstE->stInfo.stCur.bUsable = DM_TRUE;
    pstE->stInfo.bHasCur = DM_TRUE;
    snprintf(pstE->stInfo.acName, sizeof(pstE->stInfo.acName), "Display %u",
             (unsigned)pstE->stInfo.u32Id);
    u32Cnt++;
  }
  return u32Cnt;
}

static uint32 af__win_disp_refresh(void)
{
  af__win_mon_map_st stMap;
  af__win_disp_ent_st astEnts[AF_DISP_MAX];
  uint32 u32Cnt = 0u;
  uint32 i = 0u;

  memset(&stMap, 0, sizeof(stMap));
  (void)EnumDisplayMonitors(NULL, NULL, af__win_mon_map_cb, (LPARAM)&stMap);
  u32Cnt = af__win_enum_ccd(astEnts, AF_DISP_MAX, &stMap);
  if (0u == u32Cnt)
  {
    u32Cnt = af__win_enum_fallback(astEnts, AF_DISP_MAX, &stMap);
  }
  for (i = 1u; i < u32Cnt; i++)
  {
    if (astEnts[i].bPrimary && (0u == astEnts[i].stInfo.u32MirrorOf))
    {
      af__win_disp_ent_st stTmp = astEnts[0];
      astEnts[0] = astEnts[i];
      astEnts[i] = stTmp;
      break;
    }
  }
  AcquireSRWLockExclusive(&g_stWinDispLock);
  g_u32WinDispCnt = u32Cnt;
  if (u32Cnt > 0u)
  {
    memcpy(g_astWinDisps, astEnts, sizeof(af__win_disp_ent_st) * u32Cnt);
  }
  ReleaseSRWLockExclusive(&g_stWinDispLock);
  return u32Cnt;
}

void af_win_disp_force_refresh(void)
{
  (void)af__win_disp_refresh();
}

static bool_t af__win_disp_find_cached(dm_in uint32 u32DispId, dm_out af__win_disp_ent_st *pstOut)
{
  bool_t bFound = DM_FALSE;
  uint32 i = 0u;

  AcquireSRWLockShared(&g_stWinDispLock);
  if (g_u32WinDispCnt > 0u)
  {
    if (0u == u32DispId)
    {
      *pstOut = g_astWinDisps[0];
      bFound = DM_TRUE;
    }
    else
    {
      for (i = 0u; i < g_u32WinDispCnt; i++)
      {
        if (g_astWinDisps[i].stInfo.u32Id == u32DispId)
        {
          *pstOut = g_astWinDisps[i];
          bFound = DM_TRUE;
          break;
        }
      }
    }
  }
  ReleaseSRWLockShared(&g_stWinDispLock);
  return bFound;
}

static bool_t af__win_disp_find_or_refresh(dm_in uint32 u32DispId,
                                           dm_out af__win_disp_ent_st *pstOut)
{
  if (af__win_disp_find_cached(u32DispId, pstOut)) { return DM_TRUE; }
  if (0u == af__win_disp_refresh()) { return DM_FALSE; }
  return af__win_disp_find_cached(u32DispId, pstOut);
}

/* ============================ W1 内部协作与公开显示器接口 ============================ */

bool_t af_win_disp_find_by_target(dm_in LUID stLuid, dm_in uint32 u32TargetId,
                                  dm_out uint32 *pu32DispIdOut)
{
  bool_t bFound = DM_FALSE;
  uint32 i = 0u;

  if (NULL == pu32DispIdOut) { return DM_FALSE; }
  *pu32DispIdOut = 0u;
  AcquireSRWLockShared(&g_stWinDispLock);
  for (i = 0u; i < g_u32WinDispCnt; i++)
  {
    if ((g_astWinDisps[i].stAdapterLuid.LowPart == stLuid.LowPart) &&
        (g_astWinDisps[i].stAdapterLuid.HighPart == stLuid.HighPart) &&
        (g_astWinDisps[i].u32TargetId == u32TargetId))
    {
      *pu32DispIdOut = g_astWinDisps[i].stInfo.u32Id;
      bFound = DM_TRUE;
      break;
    }
  }
  ReleaseSRWLockShared(&g_stWinDispLock);
  return bFound;
}

bool_t af_win_disp_resolve(dm_in uint32 u32DispId, dm_out HMONITOR *phMon,
                           dm_out WCHAR awcDev[CCHDEVICENAME], dm_out LUID *pstLuid,
                           dm_out RECT *pstRect)
{
  af__win_disp_ent_st stEnt;

  if (!af__win_disp_find_or_refresh(u32DispId, &stEnt))
  {
    if ((0u == u32DispId) || (!af__win_disp_find_or_refresh(0u, &stEnt))) { return DM_FALSE; }
  }
  if (NULL != phMon) { *phMon = stEnt.hMon; }
  if (NULL != awcDev) { memcpy(awcDev, stEnt.awcDev, sizeof(stEnt.awcDev)); }
  if (NULL != pstLuid) { *pstLuid = stEnt.stAdapterLuid; }
  if (NULL != pstRect) { *pstRect = stEnt.stRect; }
  return DM_TRUE;
}

uint32 af_plat_disp_online(dm_out af_disp_info_st *pastOut, dm_in uint32 u32Cap)
{
  uint32 u32Cnt = 0u;
  uint32 u32Ret = 0u;
  uint32 i = 0u;

  if ((NULL == pastOut) || (0u == u32Cap)) { return 0u; }
  u32Cnt = af__win_disp_refresh();
  u32Ret = (u32Cnt < u32Cap) ? u32Cnt : u32Cap;
  AcquireSRWLockShared(&g_stWinDispLock);
  if (g_u32WinDispCnt < u32Ret) { u32Ret = g_u32WinDispCnt; }
  for (i = 0u; i < u32Ret; i++) { pastOut[i] = g_astWinDisps[i].stInfo; }
  ReleaseSRWLockShared(&g_stWinDispLock);
  return u32Ret;
}

static bool_t af__win_mode_dup(dm_in const af_disp_mode_st *pastList, dm_in uint32 u32Cnt,
                               dm_in uint32 u32W, dm_in uint32 u32H, dm_in uint32 u32Hz100)
{
  uint32 i = 0u;

  for (i = 0u; i < u32Cnt; i++)
  {
    if ((pastList[i].u32Pw == u32W) && (pastList[i].u32Ph == u32H) &&
        (pastList[i].u32Hz100 == u32Hz100))
    {
      return DM_TRUE;
    }
  }
  return DM_FALSE;
}

uint32 af_plat_disp_modes(dm_in uint32 u32DispId, dm_out af_disp_mode_st *pastOut,
                          dm_in uint32 u32Cap)
{
  af__win_disp_ent_st stEnt;
  DEVMODEW stDm;
  DWORD dwIdx = 0u;
  uint32 u32Out = 0u;

  if ((NULL == pastOut) || (0u == u32Cap) || (!af__win_disp_find_or_refresh(u32DispId, &stEnt)))
  {
    return 0u;
  }
  memset(&stDm, 0, sizeof(stDm));
  stDm.dmSize = sizeof(stDm);
  for (dwIdx = 0u;
       (u32Out < u32Cap) && EnumDisplaySettingsExW(stEnt.awcDev, dwIdx, &stDm, 0u); dwIdx++)
  {
    uint32 u32W = (uint32)stDm.dmPelsWidth;
    uint32 u32H = (uint32)stDm.dmPelsHeight;
    uint32 u32Hz100 = (uint32)stDm.dmDisplayFrequency * 100u;

    if ((0u == u32W) || (0u == u32H) || (stDm.dmBitsPerPel < 32u) ||
        af__win_mode_dup(pastOut, u32Out, u32W, u32H, u32Hz100))
    {
      continue;
    }
    memset(&pastOut[u32Out], 0, sizeof(pastOut[u32Out]));
    pastOut[u32Out].u32W = u32W;
    pastOut[u32Out].u32H = u32H;
    pastOut[u32Out].u32Pw = u32W;
    pastOut[u32Out].u32Ph = u32H;
    pastOut[u32Out].u32Hz100 = u32Hz100;
    pastOut[u32Out].bUsable = DM_TRUE;
    u32Out++;
  }
  return u32Out;
}

int af_plat_disp_set_mode(dm_in uint32 u32DispId, dm_in const af_disp_mode_st *pstWant,
                          dm_in bool_t bAllowCgsFallback)
{
  af__win_disp_ent_st stEnt;
  DEVMODEW stDm;
  LONG lRes = DISP_CHANGE_FAILED;
  uint32 u32W = 0u;
  uint32 u32H = 0u;

  (void)bAllowCgsFallback;
  if (NULL == pstWant) { return DM_INVALID; }
  u32W = (0u != pstWant->u32Pw) ? pstWant->u32Pw : pstWant->u32W;
  u32H = (0u != pstWant->u32Ph) ? pstWant->u32Ph : pstWant->u32H;
  if ((0u == u32W) || (0u == u32H)) { return DM_INVALID; }
  if (!af__win_disp_find_or_refresh(u32DispId, &stEnt)) { return DM_NOT_FOUND; }
  memset(&stDm, 0, sizeof(stDm));
  stDm.dmSize = sizeof(stDm);
  stDm.dmPelsWidth = (DWORD)u32W;
  stDm.dmPelsHeight = (DWORD)u32H;
  stDm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
  if (pstWant->u32Hz100 >= 100u)
  {
    stDm.dmDisplayFrequency = (DWORD)((pstWant->u32Hz100 + 50u) / 100u);
    stDm.dmFields |= DM_DISPLAYFREQUENCY;
  }
  lRes = ChangeDisplaySettingsExW(stEnt.awcDev, &stDm, NULL, CDS_TEST, NULL);
  if (DISP_CHANGE_SUCCESSFUL != lRes) { return DM_INVALID; }
  lRes = ChangeDisplaySettingsExW(stEnt.awcDev, &stDm, NULL, 0u, NULL);
  if (DISP_CHANGE_SUCCESSFUL != lRes) { return DM_FAILD; }
  (void)af__win_disp_refresh();
  return DM_SUCCESS;
}

bool_t af_plat_disp_bounds(dm_in uint32 u32DispId, dm_out af_rect_f_st *pstOut)
{
  af__win_disp_ent_st stEnt;

  if (NULL == pstOut) { return DM_FALSE; }
  memset(pstOut, 0, sizeof(*pstOut));
  if (!af__win_disp_find_or_refresh(u32DispId, &stEnt)) { return DM_FALSE; }
  pstOut->dX = (double)stEnt.stRect.left;
  pstOut->dY = (double)stEnt.stRect.top;
  pstOut->dW = (double)(stEnt.stRect.right - stEnt.stRect.left);
  pstOut->dH = (double)(stEnt.stRect.bottom - stEnt.stRect.top);
  return DM_TRUE;
}

uint16 af_plat_disp_max_fps(dm_in uint32 u32DispId)
{
  af_disp_info_st astDisps[AF_DISP_MAX];
  uint32 u32Cnt = af_plat_disp_online(astDisps, AF_DISP_MAX);
  uint32 u32Hz100 = 0u;
  uint32 i = 0u;

  if (0u == u32Cnt) { return 60u; }
  if (0u != u32DispId)
  {
    for (i = 0u; i < u32Cnt; i++)
    {
      if (astDisps[i].u32Id == u32DispId)
      {
        u32Hz100 = astDisps[i].bHasCur ? astDisps[i].stCur.u32Hz100 : 0u;
        return (u32Hz100 >= 11000u) ? 120u : 60u;
      }
    }
  }
  for (i = 0u; i < u32Cnt; i++)
  {
    if (astDisps[i].bHasCur && (astDisps[i].stCur.u32Hz100 > u32Hz100))
    {
      u32Hz100 = astDisps[i].stCur.u32Hz100;
    }
  }
  return (u32Hz100 >= 11000u) ? 120u : 60u;
}

/* ============================ 热插拔防抖、视频视口与编码限幅 ============================ */

static VOID CALLBACK af__win_disp_debounce_cb(PVOID pvParam, BOOLEAN bTimerFired)
{
  uint uiLink = 0u;

  (void)pvParam;
  (void)bTimerFired;
  (void)af__win_disp_refresh();
  uiLink = atomic_load(&g_uiDispWatchLink);
  if (0u != uiLink) { (void)dm_queue_post_async(uiLink, NULL, 0u); }
}

void af_plat_disp_watch_start(dm_in uint uiLinkID)
{
  atomic_store(&g_uiDispWatchLink, uiLinkID);
}

void af_plat_disp_watch_stop(void)
{
  HANDLE hOld = NULL;

  atomic_store(&g_uiDispWatchLink, 0u);
  AcquireSRWLockExclusive(&g_stDispTimerLock);
  hOld = g_hDispDebounceTimer;
  g_hDispDebounceTimer = NULL;
  ReleaseSRWLockExclusive(&g_stDispTimerLock);
  if (NULL != hOld) { (void)DeleteTimerQueueTimer(NULL, hOld, INVALID_HANDLE_VALUE); }
}

void af_plat_notify_disp_changed(void)
{
  HANDLE hOld = NULL;
  HANDLE hNew = NULL;

  if (0u == atomic_load(&g_uiDispWatchLink)) { return; }
  AcquireSRWLockExclusive(&g_stDispTimerLock);
  hOld = g_hDispDebounceTimer;
  g_hDispDebounceTimer = NULL;
  if (CreateTimerQueueTimer(&hNew, NULL, af__win_disp_debounce_cb, NULL, AF_WIN_DISP_DEBOUNCE_MS,
                            0u, WT_EXECUTEONLYONCE))
  {
    g_hDispDebounceTimer = hNew;
  }
  ReleaseSRWLockExclusive(&g_stDispTimerLock);
  if (NULL != hOld) { (void)DeleteTimerQueueTimer(NULL, hOld, NULL); }
}
