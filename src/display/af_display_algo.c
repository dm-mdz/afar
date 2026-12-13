/**
 ******************************************************************************
 * @file    af_display_algo.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   af_display 纯 C 算法：像素规整、3 档尺寸与 iPad mini 公式、vd_modes、4 类显示器识别。
 ******************************************************************************
 */

#include "af_display.h"
#include "../af_store.h"

#include <dm/json.h>
#include <dm/mem.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AF_DEFAULT_PX_W 2360u
#define AF_DEFAULT_PX_H 1640u

static uint32 af__round_even(dm_in double dVal)
{
  double dHalf = round(dVal / 2.0);
  if (dHalf < 1.0)
  {
    return 2u;
  }
  return (uint32)(dHalf * 2.0);
}

bool_t af_scale_normalize_screen(dm_in uint32 u32InW, dm_in uint32 u32InH, dm_out uint32 *pu32Long,
                                 dm_out uint32 *pu32Short)
{
  uint32 u32A = (u32InW >= u32InH) ? u32InW : u32InH;
  uint32 u32B = (u32InW >= u32InH) ? u32InH : u32InW;

  if ((u32A < 1500u) || (u32A > 4000u) || (u32B < 1000u) || (u32B > 3000u))
  {
    return DM_FALSE;
  }
  if (((uint64)u32B * 10ULL < (uint64)u32A * 6ULL) || ((uint64)u32B * 10ULL > (uint64)u32A * 8ULL))
  {
    return DM_FALSE;
  }
  if (NULL != pu32Long)
  {
    *pu32Long = u32A;
  }
  if (NULL != pu32Short)
  {
    *pu32Short = u32B;
  }
  return DM_TRUE;
}

int af_scale_key_index(dm_in const char *pcKey)
{
  if (NULL == pcKey)
  {
    return -1;
  }
  if (0 == strcmp(pcKey, "larger"))
  {
    return 0;
  }
  if (0 == strcmp(pcKey, "default"))
  {
    return 1;
  }
  if (0 == strcmp(pcKey, "more"))
  {
    return 2;
  }
  return -1;
}

void af_scale_presets(dm_in uint32 u32PxW, dm_in uint32 u32PxH,
                      dm_out af_scale_preset_st astOut[AF_SCALE_COUNT])
{
  uint32 u32A = AF_DEFAULT_PX_W;
  uint32 u32B = AF_DEFAULT_PX_H;
  uint32 u32BaseW = 0u;
  uint32 u32BaseH = 0u;
  double dRatio = 0.0;
  uint32 u32Lw = 0u;
  uint32 u32Mw = 0u;

  if (NULL == astOut)
  {
    return;
  }
  if (!af_scale_normalize_screen(u32PxW, u32PxH, &u32A, &u32B))
  {
    u32A = AF_DEFAULT_PX_W;
    u32B = AF_DEFAULT_PX_H;
  }
  /* 默认档严格 px/2 不取偶（iPad mini 2266x1488 -> 1133x744） */
  u32BaseW = u32A / 2u;
  u32BaseH = u32B / 2u;
  dRatio = (double)u32B / (double)u32A;

  u32Lw = af__round_even((double)u32BaseW * 0.87);
  u32Mw = af__round_even((double)u32BaseW * 1.16);

  astOut[0].pcKey = "larger";
  astOut[0].pcLabel = "更大文字";
  astOut[0].u32W = u32Lw;
  astOut[0].u32H = af__round_even((double)u32Lw * dRatio);

  astOut[1].pcKey = "default";
  astOut[1].pcLabel = "默认";
  astOut[1].u32W = u32BaseW;
  astOut[1].u32H = u32BaseH;

  astOut[2].pcKey = "more";
  astOut[2].pcLabel = "更多空间";
  astOut[2].u32W = u32Mw;
  astOut[2].u32H = af__round_even((double)u32Mw * dRatio);
}

static void af__vd_push_unique(dm_io af_vd_mode_req_st *pastOut, dm_in uint32 u32Cap,
                               dm_io uint32 *pu32Cnt, dm_in uint32 u32W, dm_in uint32 u32H)
{
  uint32 i = 0u;

  if ((0u == u32W) || (0u == u32H) || (*pu32Cnt >= u32Cap))
  {
    return;
  }
  for (i = 0u; i < *pu32Cnt; i++)
  {
    if ((pastOut[i].u32W == u32W) && (pastOut[i].u32H == u32H))
    {
      return;
    }
  }
  pastOut[*pu32Cnt].u32W = u32W;
  pastOut[*pu32Cnt].u32H = u32H;
  (*pu32Cnt)++;
}

static void af__vd_add_pair(dm_io af_vd_mode_req_st *pastOut, dm_in uint32 u32Cap,
                            dm_io uint32 *pu32Cnt, dm_in uint32 u32W, dm_in uint32 u32H,
                            dm_in uint32 u32Style, dm_io uint32 *pu32MaxPw, dm_io uint32 *pu32MaxPh)
{
  if ((0u == u32W) || (0u == u32H))
  {
    return;
  }
  if ((u32W * 2u) > *pu32MaxPw)
  {
    *pu32MaxPw = u32W * 2u;
  }
  if ((u32H * 2u) > *pu32MaxPh)
  {
    *pu32MaxPh = u32H * 2u;
  }
  if (0u == u32Style)
  {
    af__vd_push_unique(pastOut, u32Cap, pu32Cnt, u32W * 2u, u32H * 2u);
    af__vd_push_unique(pastOut, u32Cap, pu32Cnt, u32W, u32H);
  }
  else
  {
    af__vd_push_unique(pastOut, u32Cap, pu32Cnt, u32W, u32H);
  }
}

uint32 af_vd_build_modes(dm_in const af_scale_preset_st astPresets[AF_SCALE_COUNT],
                         dm_in const char *pcWantKey, dm_in const uint32 aau32Extra[][2],
                         dm_in uint32 u32ExtraCnt, dm_in uint32 u32Style,
                         dm_out af_vd_mode_req_st *pastOut, dm_in uint32 u32Cap,
                         dm_out uint32 *pu32MaxPw, dm_out uint32 *pu32MaxPh)
{
  int iWant = af_scale_key_index(pcWantKey);
  uint32 u32WantIdx = (iWant >= 0) ? (uint32)iWant : 1u;
  uint32 u32Cnt = 0u;
  uint32 u32MaxPw = 0u;
  uint32 u32MaxPh = 0u;
  uint32 i = 0u;

  if ((NULL == astPresets) || (NULL == pastOut) || (0u == u32Cap))
  {
    return 0u;
  }
  /* 目标档位必须排首位 */
  af__vd_add_pair(pastOut, u32Cap, &u32Cnt, astPresets[u32WantIdx].u32W,
                  astPresets[u32WantIdx].u32H, u32Style, &u32MaxPw, &u32MaxPh);
  for (i = 0u; i < AF_SCALE_COUNT; i++)
  {
    if (i == u32WantIdx)
    {
      continue;
    }
    af__vd_add_pair(pastOut, u32Cap, &u32Cnt, astPresets[i].u32W, astPresets[i].u32H, u32Style,
                    &u32MaxPw, &u32MaxPh);
  }
  if (NULL != aau32Extra)
  {
    for (i = 0u; i < u32ExtraCnt; i++)
    {
      af__vd_add_pair(pastOut, u32Cap, &u32Cnt, aau32Extra[i][0], aau32Extra[i][1], u32Style,
                      &u32MaxPw, &u32MaxPh);
    }
  }
  if (NULL != pu32MaxPw)
  {
    *pu32MaxPw = u32MaxPw;
  }
  if (NULL != pu32MaxPh)
  {
    *pu32MaxPh = u32MaxPh;
  }
  return u32Cnt;
}

af_disp_kind_et af_disp_classify(dm_in bool_t bIsOurs, dm_in uint32 u32Vendor,
                                 dm_in uint32 u32Model)
{
  if (bIsOurs)
  {
    return AF_DISP_OURS;
  }
  if ((0x6161706Cu == u32Vendor) && (0x69506164u == u32Model))
  {
    return AF_DISP_SIDECAR;
  }
  if (((0x756E6B6Eu == u32Vendor) && (0x76697274u == u32Model)) ||
      ((0x4D50u == u32Vendor) && (0x0001u == u32Model)) ||
      ((0x6161706Cu == u32Vendor) && (0x69506164u != u32Model)) || (0u == u32Vendor))
  {
    return AF_DISP_OTHER;
  }
  return AF_DISP_PHYSICAL;
}

static const char *af__scale_key_literal(dm_in int iIdx)
{
  static const char *const k_apcKeys[AF_SCALE_COUNT] = {"larger", "default", "more"};
  if ((iIdx >= 0) && (iIdx < (int)AF_SCALE_COUNT))
  {
    return k_apcKeys[iIdx];
  }
  return "default";
}

const char *af_disp_store_target_scale(dm_in const char *pcName)
{
  const af_state_st *pstS = af_store_state();
  int iIdx = -1;
  uint32 i = 0u;

  if ((NULL != pcName) && ('\0' != pcName[0]))
  {
    for (i = 0u; i < pstS->u32ScaleCnt; i++)
    {
      if (0 == strcmp(pstS->astScales[i].acName, pcName))
      {
        iIdx = af_scale_key_index(pstS->astScales[i].acScale);
        if (iIdx >= 0)
        {
          return af__scale_key_literal(iIdx);
        }
      }
    }
  }
  iIdx = af_scale_key_index(pstS->acScale);
  return af__scale_key_literal(iIdx);
}

void af_disp_store_ipad_pixels(dm_in const char *pcName, dm_out uint32 *pu32W, dm_out uint32 *pu32H)
{
  const af_config_st *pstCfg = af_store_cfg();
  const af_state_st *pstSt = af_store_state();
  uint32 i = 0u;

  *pu32W = pstCfg->au32IpadPixels[0];
  *pu32H = pstCfg->au32IpadPixels[1];
  if ((NULL == pcName) || ('\0' == pcName[0]))
  {
    return;
  }
  for (i = 0u; i < pstSt->u32ScreenCnt; i++)
  {
    if (0 == strcmp(pstSt->astScreens[i].acName, pcName))
    {
      *pu32W = pstSt->astScreens[i].au32Px[0];
      *pu32H = pstSt->astScreens[i].au32Px[1];
      return;
    }
  }
}

void af_disp_store_resolve_presets(dm_in const char *pcName,
                                   dm_out af_scale_preset_st astOut[AF_SCALE_COUNT])
{
  const af_state_st *pstS = af_store_state();
  uint32 u32PxW = 0u;
  uint32 u32PxH = 0u;
  uint32 i = 0u;

  af_disp_store_ipad_pixels(pcName, &u32PxW, &u32PxH);
  if ((NULL != pcName) && ('\0' != pcName[0]))
  {
    for (i = 0u; i < pstS->u32SizesCnt; i++)
    {
      if ((0 == strcmp(pstS->astSizes[i].acName, pcName)) &&
          (pstS->astSizes[i].aau32Sz[0][0] > 0u) && (pstS->astSizes[i].aau32Sz[1][0] > 0u) &&
          (pstS->astSizes[i].aau32Sz[2][0] > 0u))
      {
        af_scale_presets(u32PxW, u32PxH, astOut);
        astOut[0].u32W = pstS->astSizes[i].aau32Sz[0][0];
        astOut[0].u32H = pstS->astSizes[i].aau32Sz[0][1];
        astOut[1].u32W = pstS->astSizes[i].aau32Sz[1][0];
        astOut[1].u32H = pstS->astSizes[i].aau32Sz[1][1];
        astOut[2].u32W = pstS->astSizes[i].aau32Sz[2][0];
        astOut[2].u32H = pstS->astSizes[i].aau32Sz[2][1];
        return;
      }
    }
  }
  af_scale_presets(u32PxW, u32PxH, astOut);
}

void af_disp_store_save_sizes(dm_in const char *pcName,
                              dm_in const af_scale_preset_st astP[AF_SCALE_COUNT])
{
  af_state_st *pstS = af_store_state_mut();
  af_ipad_sizes_entry_st *pstE = NULL;
  uint32 i = 0u;

  if ((NULL == pcName) || ('\0' == pcName[0]))
  {
    return;
  }
  for (i = 0u; i < pstS->u32SizesCnt; i++)
  {
    if (0 == strcmp(pstS->astSizes[i].acName, pcName))
    {
      pstE = &pstS->astSizes[i];
      break;
    }
  }
  if ((NULL == pstE) && (pstS->u32SizesCnt < AF_IPAD_MAP_MAX))
  {
    pstE = &pstS->astSizes[pstS->u32SizesCnt++];
    snprintf(pstE->acName, sizeof(pstE->acName), "%s", pcName);
  }
  if (NULL != pstE)
  {
    for (i = 0u; i < AF_SCALE_COUNT; i++)
    {
      pstE->aau32Sz[i][0] = astP[i].u32W;
      pstE->aau32Sz[i][1] = astP[i].u32H;
    }
    (void)af_store_save_async(NULL, NULL);
  }
}

void af_disp_store_save_scale(dm_in const char *pcName, dm_in const char *pcKey)
{
  af_state_st *pstS = af_store_state_mut();
  char acCopy[16];
  bool_t bDirty = DM_FALSE;
  uint32 i = 0u;

  if ((NULL == pcKey) || ('\0' == pcKey[0]))
  {
    return;
  }
  snprintf(acCopy, sizeof(acCopy), "%s", pcKey);
  if (0 != strcmp(pstS->acScale, acCopy))
  {
    snprintf(pstS->acScale, sizeof(pstS->acScale), "%s", acCopy);
    bDirty = DM_TRUE;
  }
  if ((NULL != pcName) && ('\0' != pcName[0]))
  {
    af_ipad_scale_entry_st *pstE = NULL;
    for (i = 0u; i < pstS->u32ScaleCnt; i++)
    {
      if (0 == strcmp(pstS->astScales[i].acName, pcName))
      {
        pstE = &pstS->astScales[i];
        break;
      }
    }
    if ((NULL == pstE) && (pstS->u32ScaleCnt < AF_IPAD_MAP_MAX))
    {
      pstE = &pstS->astScales[pstS->u32ScaleCnt++];
      snprintf(pstE->acName, sizeof(pstE->acName), "%s", pcName);
      pstE->acScale[0] = '\0';
      bDirty = DM_TRUE;
    }
    if ((NULL != pstE) && (0 != strcmp(pstE->acScale, acCopy)))
    {
      snprintf(pstE->acScale, sizeof(pstE->acScale), "%s", acCopy);
      bDirty = DM_TRUE;
    }
  }
  if (bDirty)
  {
    (void)af_store_save_async(NULL, NULL);
  }
}

void af_display_set_ipad_screen(dm_in const char *pcSidecarName, dm_in uint32 u32W,
                                dm_in uint32 u32H)
{
  uint32 u32Long = 0u;
  uint32 u32Short = 0u;
  af_state_st *pstS = af_store_state_mut();
  af_ipad_screen_entry_st *pstE = NULL;
  uint32 i = 0u;

  if ((NULL == pcSidecarName) || ('\0' == pcSidecarName[0]) ||
      (!af_scale_normalize_screen(u32W, u32H, &u32Long, &u32Short)))
  {
    return;
  }
  for (i = 0u; i < pstS->u32ScreenCnt; i++)
  {
    if (0 == strcmp(pstS->astScreens[i].acName, pcSidecarName))
    {
      pstE = &pstS->astScreens[i];
      break;
    }
  }
  if ((NULL == pstE) && (pstS->u32ScreenCnt < AF_IPAD_MAP_MAX))
  {
    pstE = &pstS->astScreens[pstS->u32ScreenCnt++];
    snprintf(pstE->acName, sizeof(pstE->acName), "%s", pcSidecarName);
  }
  if (NULL != pstE)
  {
    pstE->au32Px[0] = u32Long;
    pstE->au32Px[1] = u32Short;
    (void)af_store_save_async(NULL, NULL);
  }
}

void af__disp_algo_calc_enc_size(dm_in const char *pcKey, dm_out uint16 *pu16W,
                                 dm_out uint16 *pu16H)
{
  af_scale_preset_st astP[AF_SCALE_COUNT];
  int iIdx = af_scale_key_index(af_disp_store_target_scale(pcKey));
  uint32 u32Idx = (iIdx >= 0) ? (uint32)iIdx : 1u;
  uint32 u32Pw = 0u;
  uint32 u32Ph = 0u;

  af_disp_store_resolve_presets(pcKey, astP);
  u32Pw = astP[u32Idx].u32W * 2u;
  u32Ph = astP[u32Idx].u32H * 2u;
  *pu16W = (u32Pw > 65535u) ? 65535u : (uint16)u32Pw;
  *pu16H = (u32Ph > 65535u) ? 65535u : (uint16)u32Ph;
}

void af__disp_algo_sync_scale(dm_in const af_disp_info_st *pstVdInfo, dm_in const char *pcName,
                              dm_out char *pcActual, dm_in size_t uCap)
{
  af_scale_preset_st astP[AF_SCALE_COUNT];
  uint32 i = 0u;

  if ((NULL == pcActual) || (0u == uCap))
  {
    return;
  }
  pcActual[0] = '\0';
  if ((NULL == pstVdInfo) || (!pstVdInfo->bHasCur))
  {
    return;
  }
  af_disp_store_resolve_presets(pcName, astP);
  for (i = 0u; i < AF_SCALE_COUNT; i++)
  {
    bool_t bHiDpi =
        (pstVdInfo->stCur.u32W == astP[i].u32W) && (pstVdInfo->stCur.u32H == astP[i].u32H);
    bool_t bOneX = (pstVdInfo->stCur.u32Pw == pstVdInfo->stCur.u32W) &&
                   (pstVdInfo->stCur.u32W == (astP[i].u32W * 2u)) &&
                   (pstVdInfo->stCur.u32H == (astP[i].u32H * 2u));
    if (bHiDpi || bOneX)
    {
      snprintf(pcActual, uCap, "%s", astP[i].pcKey);
      return;
    }
  }
}

/* ============================ AF-002 布局持久化 LRU、摘要与 JSON 序列化 ============================ */

const af_layout_save_entry_st *af_disp_layout_store_find(dm_in const af_state_st *pstState,
                                                         dm_in const char *pcComboKey)
{
  uint32 i = 0u;

  if ((NULL == pstState) || (NULL == pcComboKey) || ('\0' == pcComboKey[0])) { return NULL; }
  for (i = 0u; (i < pstState->u32LayoutCnt) && (i < AF_LAYOUT_SAVE_MAX); i++)
  {
    if (0 == strcmp(pstState->astLayouts[i].acComboKey, pcComboKey)) { return &pstState->astLayouts[i]; }
  }
  return NULL;
}

void af_disp_layout_store_upsert(dm_io af_state_st *pstState,
                                 dm_in const af_layout_save_entry_st *pstEntry)
{
  uint32 u32Cnt = 0u;
  uint32 u32Found = AF_LAYOUT_SAVE_MAX;
  uint32 i = 0u;

  if ((NULL == pstState) || (NULL == pstEntry) || ('\0' == pstEntry->acComboKey[0]) ||
      (0u == pstEntry->u32ItemCnt)) { return; }
  u32Cnt = (pstState->u32LayoutCnt < AF_LAYOUT_SAVE_MAX) ? pstState->u32LayoutCnt : AF_LAYOUT_SAVE_MAX;
  for (i = 0u; i < u32Cnt; i++)
  {
    if (0 == strcmp(pstState->astLayouts[i].acComboKey, pstEntry->acComboKey)) { u32Found = i; break; }
  }
  if (u32Found < u32Cnt)
  {
    for (i = u32Found; (i + 1u) < u32Cnt; i++) { pstState->astLayouts[i] = pstState->astLayouts[i + 1u]; }
    pstState->astLayouts[u32Cnt - 1u] = *pstEntry;
    pstState->u32LayoutCnt = u32Cnt;
    return;
  }
  if (u32Cnt >= AF_LAYOUT_SAVE_MAX)
  {
    for (i = 0u; (i + 1u) < AF_LAYOUT_SAVE_MAX; i++) { pstState->astLayouts[i] = pstState->astLayouts[i + 1u]; }
    pstState->astLayouts[AF_LAYOUT_SAVE_MAX - 1u] = *pstEntry;
    pstState->u32LayoutCnt = AF_LAYOUT_SAVE_MAX;
    return;
  }
  pstState->astLayouts[u32Cnt] = *pstEntry;
  pstState->u32LayoutCnt = u32Cnt + 1u;
}

const char *af_disp_layout_role_str(dm_in af_disp_role_et eRole)
{
  if (AF_LROLE_BUILTIN == eRole) { return "builtin"; }
  if (AF_LROLE_IPAD == eRole) { return "ipad"; }
  return "physical";
}

const char *af_disp_layout_ipad_side(dm_in const af_layout_snap_st *pstSnap)
{
  const af_layout_item_st *pstIpad = NULL;
  const af_layout_item_st *pstRef = NULL;
  int64 i64Dx2 = 0;
  int64 i64Dy2 = 0;
  uint32 i = 0u;

  if ((NULL == pstSnap) || (pstSnap->u32Count < 2u) || pstSnap->bMirrored) { return ""; }
  for (i = 0u; i < pstSnap->u32Count; i++)
  {
    if (AF_LROLE_IPAD == pstSnap->astItems[i].eRole) { pstIpad = &pstSnap->astItems[i]; }
    else if ((NULL == pstRef) || pstSnap->astItems[i].bMain) { pstRef = &pstSnap->astItems[i]; }
  }
  if ((NULL == pstIpad) || (NULL == pstRef)) { return ""; }
  i64Dx2 = ((2LL * (int64)pstIpad->i32X) + (int64)pstIpad->u32W) -
           ((2LL * (int64)pstRef->i32X) + (int64)pstRef->u32W);
  i64Dy2 = ((2LL * (int64)pstIpad->i32Y) + (int64)pstIpad->u32H) -
           ((2LL * (int64)pstRef->i32Y) + (int64)pstRef->u32H);
  if (((i64Dx2 < 0) ? (-i64Dx2) : i64Dx2) >= ((i64Dy2 < 0) ? (-i64Dy2) : i64Dy2))
  {
    return (i64Dx2 >= 0) ? "right" : "left";
  }
  return (i64Dy2 >= 0) ? "bottom" : "top";
}

bool_t af__disp_layout_lookup_saved(dm_io af_state_st *pstState,
                                    dm_in const af_layout_snap_st *pstCur,
                                    dm_in const char *pcFallbackIpad,
                                    dm_out af_layout_apply_req_st *pstReq)
{
  const af_layout_save_entry_st *pstE = NULL;
  uint32 i = 0u;

  if ((NULL == pstState) || (NULL == pstCur) || (NULL == pstReq) || (pstCur->u32Count < 2u))
  {
    return DM_FALSE;
  }
  pstE = af_disp_layout_store_find(pstState, pstCur->acComboKey);
  if ((NULL == pstE) && (NULL != pcFallbackIpad) && ('\0' != pcFallbackIpad[0]))
  {
    char acFbKey[24];
    af_disp_layout_combo_key(pstCur->astItems, pstCur->u32Count, pcFallbackIpad, acFbKey,
                             sizeof(acFbKey));
    if (0 != strcmp(acFbKey, pstCur->acComboKey))
    {
      pstE = af_disp_layout_store_find(pstState, acFbKey);
      if (NULL != pstE)
      {
        af_layout_save_entry_st stClone = *pstE;
        snprintf(stClone.acComboKey, sizeof(stClone.acComboKey), "%s", pstCur->acComboKey);
        af_disp_layout_store_upsert(pstState, &stClone);
        pstE = af_disp_layout_store_find(pstState, pstCur->acComboKey);
      }
    }
  }
  if ((NULL == pstE) || (0u == pstE->u32ItemCnt)) { return DM_FALSE; }
  memset(pstReq, 0, sizeof(*pstReq));
  pstReq->u32Count = (pstE->u32ItemCnt < AF_LAYOUT_MAX) ? pstE->u32ItemCnt : AF_LAYOUT_MAX;
  for (i = 0u; i < pstReq->u32Count; i++)
  {
    snprintf(pstReq->astItems[i].acKey, sizeof(pstReq->astItems[i].acKey), "%s",
             pstE->astItems[i].acKey);
    pstReq->astItems[i].i32X = pstE->astItems[i].i32X;
    pstReq->astItems[i].i32Y = pstE->astItems[i].i32Y;
    pstReq->astItems[i].bMain = pstE->astItems[i].bMain;
  }
  return DM_TRUE;
}

void af__disp_layout_build_default(dm_in const af_layout_snap_st *pstCur,
                                   dm_out af_layout_apply_req_st *pstReq)
{
  uint32 i = 0u;
  int32 i32Right = 0;

  memset(pstReq, 0, sizeof(*pstReq));
  pstReq->u32Count = (pstCur->u32Count < AF_LAYOUT_MAX) ? pstCur->u32Count : AF_LAYOUT_MAX;
  for (i = 0u; i < pstReq->u32Count; i++)
  {
    pstReq->astItems[i] = pstCur->astItems[i];
    if (AF_LROLE_IPAD != pstCur->astItems[i].eRole)
    {
      int32 i32R = pstCur->astItems[i].i32X + (int32)pstCur->astItems[i].u32W;
      if (i32R > i32Right) { i32Right = i32R; }
    }
  }
  for (i = 0u; i < pstReq->u32Count; i++)
  {
    if (AF_LROLE_IPAD == pstReq->astItems[i].eRole)
    {
      pstReq->astItems[i].i32X = i32Right;
      pstReq->astItems[i].i32Y = 0;
    }
  }
}

void af__disp_layout_save_snap(dm_io af_state_st *pstState, dm_in const af_layout_snap_st *pstSnap)
{
  af_layout_save_entry_st stE;
  uint32 i = 0u;

  if ((NULL == pstState) || (NULL == pstSnap) || (pstSnap->u32Count < 2u) ||
      ('\0' == pstSnap->acComboKey[0])) { return; }
  memset(&stE, 0, sizeof(stE));
  snprintf(stE.acComboKey, sizeof(stE.acComboKey), "%s", pstSnap->acComboKey);
  stE.u32ItemCnt = (pstSnap->u32Count < AF_LAYOUT_MAX) ? pstSnap->u32Count : AF_LAYOUT_MAX;
  for (i = 0u; i < stE.u32ItemCnt; i++)
  {
    snprintf(stE.astItems[i].acKey, sizeof(stE.astItems[i].acKey), "%s", pstSnap->astItems[i].acKey);
    stE.astItems[i].i32X = pstSnap->astItems[i].i32X;
    stE.astItems[i].i32Y = pstSnap->astItems[i].i32Y;
    stE.astItems[i].bMain = pstSnap->astItems[i].bMain;
  }
  af_disp_layout_store_upsert(pstState, &stE);
}

static uint64 af__algo_fnv1a(dm_in uint64 u64H, dm_in const void *pvData, dm_in size_t uLen)
{
  const uint8 *pu8 = (const uint8 *)pvData;
  size_t i = 0u;
  for (i = 0u; i < uLen; i++) { u64H ^= (uint64)pu8[i]; u64H *= 1099511628211ULL; }
  return u64H;
}

static int af__algo_cmp_str64(dm_in const void *pvA, dm_in const void *pvB)
{
  return strcmp((const char *)pvA, (const char *)pvB);
}

void af_disp_layout_combo_key(dm_in const af_layout_item_st *pastItems, dm_in uint32 u32Count,
                              dm_in const char *pcIpadId, dm_out char *pcOut, dm_in size_t uOutCap)
{
  char aacKeys[AF_LAYOUT_MAX][64];
  uint32 u32Phys = 0u, i = 0u;
  uint64 u64H = 14695981039346656037ULL;
  const char *pcIpad = (NULL != pcIpadId) ? pcIpadId : "";

  if ((NULL == pcOut) || (0u == uOutCap)) { return; }
  pcOut[0] = '\0';
  for (i = 0u; (NULL != pastItems) && (i < u32Count) && (u32Phys < AF_LAYOUT_MAX); i++)
  {
    if (AF_LROLE_IPAD != pastItems[i].eRole) { snprintf(aacKeys[u32Phys++], sizeof(aacKeys[0]), "%s", pastItems[i].acKey); }
  }
  if (u32Phys > 1u) { qsort(aacKeys, u32Phys, sizeof(aacKeys[0]), af__algo_cmp_str64); }
  for (i = 0u; i < u32Phys; i++)
  {
    if (i > 0u) { u64H = af__algo_fnv1a(u64H, ",", 1u); }
    u64H = af__algo_fnv1a(u64H, aacKeys[i], strlen(aacKeys[i]));
  }
  u64H = af__algo_fnv1a(u64H, "|", 1u);
  u64H = af__algo_fnv1a(u64H, pcIpad, strlen(pcIpad));
  snprintf(pcOut, uOutCap, "c_%016llx", (unsigned long long)u64H);
}

uint64 af_disp_layout_topo_hash(dm_in const af_layout_snap_st *pstSnap)
{
  uint64 u64H = 14695981039346656037ULL;
  uint32 i = 0u;
  uint8 u8Mir = 0u;

  if (NULL == pstSnap) { return 0u; }
  u8Mir = pstSnap->bMirrored ? 1u : 0u;
  u64H = af__algo_fnv1a(u64H, &pstSnap->u32Count, sizeof(pstSnap->u32Count));
  u64H = af__algo_fnv1a(u64H, &u8Mir, sizeof(u8Mir));
  u64H = af__algo_fnv1a(u64H, pstSnap->acDisplayMode, strlen(pstSnap->acDisplayMode));
  u64H = af__algo_fnv1a(u64H, pstSnap->acComboKey, strlen(pstSnap->acComboKey));
  for (i = 0u; (i < pstSnap->u32Count) && (i < AF_LAYOUT_MAX); i++)
  {
    const af_layout_item_st *pstIt = &pstSnap->astItems[i];
    uint8 u8Main = pstIt->bMain ? 1u : 0u;
    u64H = af__algo_fnv1a(u64H, &pstIt->u32DispId, sizeof(pstIt->u32DispId));
    u64H = af__algo_fnv1a(u64H, &pstIt->i32X, sizeof(pstIt->i32X));
    u64H = af__algo_fnv1a(u64H, &pstIt->i32Y, sizeof(pstIt->i32Y));
    u64H = af__algo_fnv1a(u64H, &pstIt->u32W, sizeof(pstIt->u32W));
    u64H = af__algo_fnv1a(u64H, &pstIt->u32H, sizeof(pstIt->u32H));
    u64H = af__algo_fnv1a(u64H, &u8Main, sizeof(u8Main));
    u64H = af__algo_fnv1a(u64H, pstIt->acMirrorOfKey, strlen(pstIt->acMirrorOfKey));
  }
  return u64H;
}

int af_disp_layout_to_json(dm_in const af_layout_snap_st *pstSnap, dm_out char *pcBuf, dm_in size_t uCap)
{
  yyjson_mut_doc *pstDoc = NULL;
  yyjson_mut_val *pstRoot = NULL, *pstArr = NULL;
  char *pcJson = NULL;
  size_t uLen = 0u;
  uint32 i = 0u;

  if ((NULL == pstSnap) || (NULL == pcBuf) || (0u == uCap)) { return DM_INVALID; }
  pstDoc = yyjson_mut_doc_new(dm_json_alc());
  if (NULL == pstDoc) { return DM_ALLOC; }
  pstRoot = yyjson_mut_obj(pstDoc);
  yyjson_mut_doc_set_root(pstDoc, pstRoot);
  yyjson_mut_obj_add_uint(pstDoc, pstRoot, "gen", pstSnap->u32Gen);
  yyjson_mut_obj_add_str(pstDoc, pstRoot, "mode", ('\0' != pstSnap->acMode[0]) ? pstSnap->acMode : "idle");
  yyjson_mut_obj_add_bool(pstDoc, pstRoot, "mirrored", pstSnap->bMirrored ? true : false);
  yyjson_mut_obj_add_bool(pstDoc, pstRoot, "can_undo", pstSnap->bCanUndo ? true : false);
  yyjson_mut_obj_add_str(pstDoc, pstRoot, "combo_key", pstSnap->acComboKey);
  yyjson_mut_obj_add_str(pstDoc, pstRoot, "display_mode", *pstSnap->acDisplayMode ? pstSnap->acDisplayMode : "unavailable");
  yyjson_mut_obj_add_str(pstDoc, pstRoot, "source_key", pstSnap->acSourceKey);
  yyjson_mut_obj_add_sint(pstDoc, pstRoot, "mode_error", pstSnap->iModeError);
  yyjson_mut_obj_add_bool(pstDoc, pstRoot, "can_mirror", pstSnap->bCanMirror);
  yyjson_mut_obj_add_bool(pstDoc, pstRoot, "can_extend", pstSnap->bCanExtend);
  pstArr = yyjson_mut_arr(pstDoc);
  for (i = 0u; (i < pstSnap->u32Count) && (i < AF_LAYOUT_MAX); i++)
  {
    const af_layout_item_st *pstIt = &pstSnap->astItems[i];
    yyjson_mut_val *pstO = yyjson_mut_obj(pstDoc);
    yyjson_mut_obj_add_str(pstDoc, pstO, "key", pstIt->acKey);
    yyjson_mut_obj_add_str(pstDoc, pstO, "mirror_of_key", pstIt->acMirrorOfKey);
    yyjson_mut_obj_add_str(pstDoc, pstO, "name", pstIt->acName);
    yyjson_mut_obj_add_str(pstDoc, pstO, "role", af_disp_layout_role_str(pstIt->eRole));
    yyjson_mut_obj_add_sint(pstDoc, pstO, "x", pstIt->i32X);
    yyjson_mut_obj_add_sint(pstDoc, pstO, "y", pstIt->i32Y);
    yyjson_mut_obj_add_uint(pstDoc, pstO, "w", pstIt->u32W);
    yyjson_mut_obj_add_uint(pstDoc, pstO, "h", pstIt->u32H);
    yyjson_mut_obj_add_bool(pstDoc, pstO, "main", pstIt->bMain ? true : false);
    yyjson_mut_arr_add_val(pstArr, pstO);
  }
  yyjson_mut_obj_add_val(pstDoc, pstRoot, "displays", pstArr);
  pcJson = yyjson_mut_write_opts(pstDoc, 0, dm_json_alc(), &uLen, NULL);
  yyjson_mut_doc_free(pstDoc);
  if (NULL == pcJson) { return DM_ALLOC; }
  if ((uLen + 1u) > uCap) { dm_free_tag(pcJson); return DM_TOO_BIG; }
  memcpy(pcBuf, pcJson, uLen + 1u);
  dm_free_tag(pcJson);
  return DM_SUCCESS;
}
