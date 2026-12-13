/**
 ******************************************************************************
 * @file    af_display_phys.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   实体显示器 8s 保护窗、历史 hex 键迁移、分辨率恢复与无虚拟屏宿主实体屏选屏/限幅。
 ******************************************************************************
 */

#define DM_LOG_MOD "display"

#include "af_display.h"
#include "../af_store.h"
#include "../af_modules.h"
#include "../af_ui_ipc.h"

#include <dm.h>
#include <dm/event.h>
#include <dm/link.h>

#include <stdio.h>
#include <string.h>

static uint32 g_u32ActivePhysDispId = 0u;

void af_disp_calc_phys_enc_size(dm_in uint32 u32SrcW, dm_in uint32 u32SrcH,
                                dm_out uint16 *pu16EncW, dm_out uint16 *pu16EncH)
{
  uint32 u32OutW = u32SrcW;
  uint32 u32OutH = u32SrcH;
  uint32 u32Max = (u32SrcW >= u32SrcH) ? u32SrcW : u32SrcH;

  if ((NULL == pu16EncW) || (NULL == pu16EncH))
  {
    return;
  }
  if (u32Max > AF_WIN_ENC_MAX_LONG)
  {
    if (u32SrcW >= u32SrcH)
    {
      u32OutW = AF_WIN_ENC_MAX_LONG;
      u32OutH = (uint32)(((uint64)u32SrcH * (uint64)AF_WIN_ENC_MAX_LONG) / (uint64)u32SrcW);
    }
    else
    {
      u32OutH = AF_WIN_ENC_MAX_LONG;
      u32OutW = (uint32)(((uint64)u32SrcW * (uint64)AF_WIN_ENC_MAX_LONG) / (uint64)u32SrcH);
    }
  }
  u32OutW = u32OutW & (~1u);
  u32OutH = u32OutH & (~1u);
  if (u32OutW < 2u)
  {
    u32OutW = 2u;
  }
  if (u32OutH < 2u)
  {
    u32OutH = 2u;
  }
  *pu16EncW = (u32OutW > 65535u) ? 65535u : (uint16)u32OutW;
  *pu16EncH = (u32OutH > 65535u) ? 65535u : (uint16)u32OutH;
}

static const af_disp_info_st *af__pick_phys_disp(dm_in const af_disp_info_st *pastOnline,
                                                 dm_in uint32 u32Cnt)
{
  uint32 i = 0u;

  if ((NULL == pastOnline) || (0u == u32Cnt))
  {
    return NULL;
  }
  if (0u != g_u32ActivePhysDispId)
  {
    for (i = 0u; i < u32Cnt; i++)
    {
      if (pastOnline[i].u32Id == g_u32ActivePhysDispId)
      {
        return &pastOnline[i];
      }
    }
  }
  g_u32ActivePhysDispId = pastOnline[0].u32Id;
  return &pastOnline[0];
}

void af_display_phys_reset(void)
{
  g_u32ActivePhysDispId = 0u;
}

uint32 af_display_get_active_phys(void)
{
  return g_u32ActivePhysDispId;
}

int af_display_select_phys(dm_in uint32 u32DispId)
{
  af_ev_display_st stEv;

  if (0u == u32DispId)
  {
    return DM_INVALID;
  }
  g_u32ActivePhysDispId = u32DispId;
  memset(&stEv, 0, sizeof(stEv));
  stEv.u32PhysCount = 1u;
  stEv.u32VdDispId = u32DispId;
  stEv.u32DirectSourceId = u32DispId;
  stEv.u64EmitNs = dm_hrtime();
  (void)dm_event_publish(AF_EV_DISPLAY_CHANGED, &stEv, (uint32)sizeof(stEv));
  return DM_SUCCESS;
}

int af_display_phys_ensure_direct(dm_in const af_display_ops_st *pstOps, dm_in af_vd_ready_cb pfCb,
                                  dm_io void *pvCtx, dm_out uint32 *pu32DispIdOut)
{
  af_disp_info_st astOnline[AF_DISP_MAX];
  uint32 u32Cnt = 0u;
  const af_disp_info_st *pstSel = NULL;
  uint32 u32SrcW = 0u;
  uint32 u32SrcH = 0u;
  uint16 u16EncW = 0u;
  uint16 u16EncH = 0u;

  if ((NULL == pstOps) || (NULL == pstOps->pfDispOnline) || (NULL == pfCb))
  {
    return DM_INVALID;
  }
  u32Cnt = pstOps->pfDispOnline(astOnline, AF_DISP_MAX);
  pstSel = af__pick_phys_disp(astOnline, u32Cnt);
  if (NULL == pstSel)
  {
    return DM_NOT_FOUND;
  }
  u32SrcW = (0u != pstSel->stCur.u32Pw) ? pstSel->stCur.u32Pw : pstSel->stCur.u32W;
  u32SrcH = (0u != pstSel->stCur.u32Ph) ? pstSel->stCur.u32Ph : pstSel->stCur.u32H;
  af_disp_calc_phys_enc_size(u32SrcW, u32SrcH, &u16EncW, &u16EncH);
  if (NULL != pu32DispIdOut)
  {
    *pu32DispIdOut = pstSel->u32Id;
  }
  pfCb(DM_SUCCESS, pstSel->u32Id, u16EncW, u16EncH, pvCtx);
  return DM_SUCCESS;
}

void af_display_phys_reconcile(dm_in const af_display_ops_st *pstOps, dm_out uint32 *pu32PhysCnt,
                               dm_out uint32 *pu32DispId, dm_out uint32 *pu32W,
                               dm_out uint32 *pu32H)
{
  af_disp_info_st astOnline[AF_DISP_MAX];
  uint32 u32Cnt = 0u;
  const af_disp_info_st *pstSel = NULL;

  if ((NULL == pstOps) || (NULL == pstOps->pfDispOnline))
  {
    return;
  }
  u32Cnt = pstOps->pfDispOnline(astOnline, AF_DISP_MAX);
  pstSel = af__pick_phys_disp(astOnline, u32Cnt);
  if (NULL != pu32PhysCnt)
  {
    *pu32PhysCnt = u32Cnt;
  }
  if (NULL != pstSel)
  {
    if (NULL != pu32DispId) { *pu32DispId = pstSel->u32Id; }
    if (NULL != pu32W) { *pu32W = (0u != pstSel->stCur.u32Pw) ? pstSel->stCur.u32Pw : pstSel->stCur.u32W; }
    if (NULL != pu32H) { *pu32H = (0u != pstSel->stCur.u32Ph) ? pstSel->stCur.u32Ph : pstSel->stCur.u32H; }
  }
  else
  {
    if (NULL != pu32DispId) { *pu32DispId = 0u; }
    if (NULL != pu32W) { *pu32W = 0u; }
    if (NULL != pu32H) { *pu32H = 0u; }
  }
}
/* ============================ 实体显示器 8s 保护窗与恢复 ============================ */

void af_phys_guard_init(dm_out af_phys_guard_st *pstG)
{
  if (NULL != pstG)
  {
    memset(pstG, 0, sizeof(*pstG));
  }
}

bool_t af_phys_guard_is_active(dm_in const af_phys_guard_st *pstG, dm_in uint64 u64NowMs)
{
  if ((NULL == pstG) || (!pstG->bGuardActive))
  {
    return DM_FALSE;
  }
  return (u64NowMs < pstG->u64GuardUntilMs) ? DM_TRUE : DM_FALSE;
}

bool_t af_phys_guard_has_pending_restore(dm_in const af_phys_guard_st *pstG)
{
  uint32 i = 0u;

  if (NULL == pstG)
  {
    return DM_FALSE;
  }
  for (i = 0u; i < pstG->u32KnownCnt; i++)
  {
    if (pstG->astKnown[i].bNeedRestore)
    {
      return DM_TRUE;
    }
  }
  return DM_FALSE;
}

static void af__phys_clear_transient(dm_io af_phys_guard_item_st *pstItem, dm_in bool_t bNeedRestore)
{
  pstItem->bNeedRestore = bNeedRestore;
  pstItem->u32Retries = 0u;
  pstItem->bHasRetry = DM_FALSE;
  pstItem->u64LastRetryMs = 0u;
  pstItem->bHasYield = DM_FALSE;
}

void af_phys_guard_arm_restore(dm_io af_phys_guard_st *pstG)
{
  uint32 i = 0u;

  if (NULL == pstG)
  {
    return;
  }
  for (i = 0u; i < pstG->u32KnownCnt; i++)
  {
    af__phys_clear_transient(&pstG->astKnown[i], DM_TRUE);
  }
}

void af_phys_guard_clear_sc_mirror(dm_io af_phys_guard_st *pstG)
{
  if (NULL == pstG)
  {
    return;
  }
  pstG->u64ScMirGuardUntilMs = 0u;
  pstG->u32ScMirGuardCnt = 0u;
}

void af_phys_guard_arm_sc_mirror(dm_io af_phys_guard_st *pstG,
                                 dm_in const af_disp_info_st *pastOnline,
                                 dm_in uint32 u32OnlineCnt, dm_in uint32 u32OurVdId,
                                 dm_in uint64 u64NowMs)
{
  uint32 i = 0u;

  if ((NULL == pstG) || (NULL == pastOnline))
  {
    return;
  }
  pstG->u32ScMirGuardCnt = 0u;
  for (i = 0u; (i < u32OnlineCnt) && (pstG->u32ScMirGuardCnt < AF_DISP_MAX); i++)
  {
    bool_t bOurs = (0u != u32OurVdId) && (pastOnline[i].u32Id == u32OurVdId);
    if ((AF_DISP_PHYSICAL ==
         af_disp_classify(bOurs, pastOnline[i].u32Vendor, pastOnline[i].u32Model)) &&
        (!pastOnline[i].bInactive) && (!pastOnline[i].bInMirrorSet) &&
        (0u == pastOnline[i].u32MirrorOf))
    {
      pstG->au32ScMirGuardIds[pstG->u32ScMirGuardCnt++] = pastOnline[i].u32Id;
    }
  }
  pstG->u64ScMirGuardUntilMs = (pstG->u32ScMirGuardCnt > 0u) ? (u64NowMs + 6000ULL) : 0u;
}

bool_t af_phys_guard_fix_sc_mirror(dm_io af_phys_guard_st *pstG,
                                   dm_in const af_disp_info_st *pastOnline,
                                   dm_in uint32 u32OnlineCnt, dm_in uint32 u32OurVdId,
                                   dm_in const af_display_ops_st *pstOps)
{
  bool_t bFixed = DM_FALSE;
  uint32 i = 0u;
  uint32 j = 0u;
  uint64 u64NowMs = 0u;

  if ((NULL == pstG) || (NULL == pastOnline) || (NULL == pstOps) ||
      (0u == pstG->u64ScMirGuardUntilMs))
  {
    return DM_FALSE;
  }
  u64NowMs = (NULL != pstOps->pfNowMs) ? pstOps->pfNowMs() : 0u;
  if (u64NowMs >= pstG->u64ScMirGuardUntilMs)
  {
    af_phys_guard_clear_sc_mirror(pstG);
    return DM_FALSE;
  }
  if ((0u == u32OurVdId) || (NULL == pstOps->pfDispMirror))
  {
    return DM_FALSE;
  }
  for (i = 0u; i < u32OnlineCnt; i++)
  {
    if (pastOnline[i].u32MirrorOf != u32OurVdId)
    {
      continue;
    }
    for (j = 0u; j < pstG->u32ScMirGuardCnt; j++)
    {
      if (pastOnline[i].u32Id == pstG->au32ScMirGuardIds[j])
      {
        if (DM_SUCCESS == pstOps->pfDispMirror(pastOnline[i].u32Id, 0u))
        {
          bFixed = DM_TRUE;
        }
        break;
      }
    }
  }
  if (bFixed)
  {
    af_phys_guard_arm_restore(pstG);
  }
  return bFixed;
}

static void af__phys_make_key(dm_in const af_disp_info_st *pstInfo, dm_out char *pcBuf,
                              dm_in size_t uCap)
{
  snprintf(pcBuf, uCap, "%u-%u-%u", pstInfo->u32Vendor, pstInfo->u32Model, pstInfo->u32Serial);
}

static bool_t af__phys_mode_is_safe_fallback(dm_in uint32 u32W, dm_in uint32 u32H,
                                             dm_in uint32 u32Pw, dm_in uint32 u32Ph)
{
  uint32 u32Long = (u32Pw >= u32Ph) ? u32Pw : u32Ph;
  uint32 u32Short = (u32Pw >= u32Ph) ? u32Ph : u32Pw;

  return ((0u == u32W) || (0u == u32H) || (u32Long < 1024u) || (u32Short < 720u)) ? DM_TRUE
                                                                                  : DM_FALSE;
}

static af_phys_guard_item_st *af__phys_find_known(dm_io af_phys_guard_st *pstG,
                                                  dm_in uint32 u32DispId)
{
  uint32 i = 0u;

  for (i = 0u; i < pstG->u32KnownCnt; i++)
  {
    if (pstG->astKnown[i].u32DispId == u32DispId)
    {
      return &pstG->astKnown[i];
    }
  }
  return NULL;
}

uint32 af_phys_guard_update(dm_io af_phys_guard_st *pstG, dm_in const af_disp_info_st *pastOnline,
                            dm_in uint32 u32OnlineCnt, dm_in uint32 u32OurVdId,
                            dm_in uint64 u64NowMs)
{
  af_phys_guard_item_st astNext[AF_DISP_MAX];
  uint32 u32NextCnt = 0u;
  bool_t bNewAppeared = DM_FALSE;
  uint32 i = 0u;

  if (NULL == pstG)
  {
    return 0u;
  }
  memset(astNext, 0, sizeof(astNext));
  for (i = 0u; (NULL != pastOnline) && (i < u32OnlineCnt); i++)
  {
    bool_t bIsOurs = (0u != u32OurVdId) && (pastOnline[i].u32Id == u32OurVdId);
    if (pastOnline[i].bInactive && (!pastOnline[i].bInMirrorSet) && (0u == pastOnline[i].u32MirrorOf))
    {
      continue;
    }
    if (AF_DISP_PHYSICAL !=
        af_disp_classify(bIsOurs, pastOnline[i].u32Vendor, pastOnline[i].u32Model))
    {
      continue;
    }
    if (u32NextCnt < AF_DISP_MAX)
    {
      af_phys_guard_item_st *pstOld = af__phys_find_known(pstG, pastOnline[i].u32Id);
      if (NULL != pstOld)
      {
        astNext[u32NextCnt] = *pstOld;
      }
      else
      {
        astNext[u32NextCnt].u32DispId = pastOnline[i].u32Id;
        af__phys_make_key(&pastOnline[i], astNext[u32NextCnt].acKey,
                          sizeof(astNext[u32NextCnt].acKey));
        astNext[u32NextCnt].bNeedRestore = DM_TRUE;
        bNewAppeared = DM_TRUE;
      }
      u32NextCnt++;
    }
  }
  memcpy(pstG->astKnown, astNext, sizeof(astNext));
  pstG->u32KnownCnt = u32NextCnt;

  if (0u == u32NextCnt)
  {
    /* 拔空全部实体屏立即清零保护窗，确保无头虚拟屏即刻创建 */
    pstG->bGuardActive = DM_FALSE;
    pstG->u64GuardUntilMs = 0u;
  }
  else if (bNewAppeared)
  {
    pstG->bGuardActive = DM_TRUE;
    pstG->u64GuardUntilMs = u64NowMs + AF_PHYS_GUARD_MS;
  }
  else if (pstG->bGuardActive && (u64NowMs >= pstG->u64GuardUntilMs))
  {
    pstG->bGuardActive = DM_FALSE;
  }
  return u32NextCnt;
}

static int af__store_find_disp_mode_idx(dm_in const char *pcKey)
{
  const af_state_st *pstS = af_store_state();
  uint32 i = 0u;

  for (i = 0u; i < pstS->u32DispModeCnt; i++)
  {
    if (0 == strcmp(pstS->astDispModes[i].acKey, pcKey))
    {
      return (int)i;
    }
  }
  return -1;
}

static void af__store_remove_disp_mode(dm_in uint32 u32Idx)
{
  af_state_st *pstS = af_store_state_mut();
  uint32 i = 0u;

  if (u32Idx >= pstS->u32DispModeCnt)
  {
    return;
  }
  for (i = u32Idx; (i + 1u) < pstS->u32DispModeCnt; i++)
  {
    pstS->astDispModes[i] = pstS->astDispModes[i + 1u];
  }
  pstS->u32DispModeCnt--;
  memset(&pstS->astDispModes[pstS->u32DispModeCnt], 0, sizeof(pstS->astDispModes[0]));
}

static af_disp_mode_entry_st *af__phys_lookup_saved(dm_in const char *pcDecKey,
                                                    dm_in const af_disp_info_st *pstD,
                                                    dm_io bool_t *pbDirty)
{
  af_state_st *pstS = af_store_state_mut();
  char acHexKey[48];
  int iDec = af__store_find_disp_mode_idx(pcDecKey);
  int iHex = -1;

  snprintf(acHexKey, sizeof(acHexKey), "%x-%x-%x", pstD->u32Vendor, pstD->u32Model,
           pstD->u32Serial);
  if (0 != strcmp(acHexKey, pcDecKey))
  {
    iHex = af__store_find_disp_mode_idx(acHexKey);
  }
  if (iDec >= 0)
  {
    const uint32 *pu32M = pstS->astDispModes[iDec].au32Mode;
    if (af__phys_mode_is_safe_fallback(pu32M[0], pu32M[1], pu32M[2], pu32M[3]))
    {
      af__store_remove_disp_mode((uint32)iDec);
      *pbDirty = DM_TRUE;
      if (iHex > iDec)
      {
        iHex--;
      }
    }
    else
    {
      if (iHex >= 0)
      {
        af__store_remove_disp_mode((uint32)iHex);
        *pbDirty = DM_TRUE;
        if (iDec > iHex)
        {
          iDec--;
        }
      }
      return &pstS->astDispModes[iDec];
    }
  }
  if (iHex >= 0)
  {
    const uint32 *pu32M = pstS->astDispModes[iHex].au32Mode;
    if (af__phys_mode_is_safe_fallback(pu32M[0], pu32M[1], pu32M[2], pu32M[3]))
    {
      af__store_remove_disp_mode((uint32)iHex);
      *pbDirty = DM_TRUE;
      return NULL;
    }
    snprintf(pstS->astDispModes[iHex].acKey, sizeof(pstS->astDispModes[iHex].acKey), "%s",
             pcDecKey);
    *pbDirty = DM_TRUE;
    return &pstS->astDispModes[iHex];
  }
  return NULL;
}

static bool_t af__store_save_disp_mode(dm_in const char *pcKey,
                                       dm_in const af_disp_mode_st *pstMode)
{
  af_state_st *pstS = af_store_state_mut();
  int iIdx = af__store_find_disp_mode_idx(pcKey);
  af_disp_mode_entry_st *pstE = (iIdx >= 0) ? &pstS->astDispModes[iIdx] : NULL;

  if ((NULL == pstE) && (pstS->u32DispModeCnt < AF_DISP_MODES_SAVE))
  {
    pstE = &pstS->astDispModes[pstS->u32DispModeCnt++];
    snprintf(pstE->acKey, sizeof(pstE->acKey), "%s", pcKey);
  }
  if (NULL != pstE)
  {
    pstE->au32Mode[0] = pstMode->u32W;
    pstE->au32Mode[1] = pstMode->u32H;
    pstE->au32Mode[2] = pstMode->u32Pw;
    pstE->au32Mode[3] = pstMode->u32Ph;
    pstE->au32Mode[4] = pstMode->u32Hz100;
    return DM_TRUE;
  }
  return DM_FALSE;
}

static bool_t af__phys_is_yield_mode(dm_in const af_phys_guard_item_st *pstItem,
                                     dm_in const af_disp_mode_st *pstCur)
{
  return (pstItem->bHasYield && (pstCur->u32W == pstItem->u32YieldW) &&
          (pstCur->u32H == pstItem->u32YieldH) && (pstCur->u32Pw == pstItem->u32YieldPw) &&
          (pstCur->u32Ph == pstItem->u32YieldPh))
             ? DM_TRUE
             : DM_FALSE;
}

static void af__phys_try_restore(dm_io af_phys_guard_item_st *pstItem,
                                 dm_in const af_disp_info_st *pstD,
                                 dm_in const af_disp_mode_entry_st *pstSaved,
                                 dm_in uint64 u64NowMs, dm_in const af_display_ops_st *pstOps)
{
  af_disp_mode_st stWant;

  if (pstItem->bHasRetry && (u64NowMs >= pstItem->u64LastRetryMs) &&
      ((u64NowMs - pstItem->u64LastRetryMs) < AF_PHYS_RETRY_MS))
  {
    return;
  }
  if (pstItem->u32Retries >= AF_PHYS_RETRY_MAX)
  {
    pstItem->bNeedRestore = DM_FALSE;
    pstItem->bHasYield = DM_TRUE;
    pstItem->u32YieldW = pstD->stCur.u32W;
    pstItem->u32YieldH = pstD->stCur.u32H;
    pstItem->u32YieldPw = pstD->stCur.u32Pw;
    pstItem->u32YieldPh = pstD->stCur.u32Ph;
    return;
  }
  memset(&stWant, 0, sizeof(stWant));
  stWant.u32W = pstSaved->au32Mode[0];
  stWant.u32H = pstSaved->au32Mode[1];
  stWant.u32Pw = pstSaved->au32Mode[2];
  stWant.u32Ph = pstSaved->au32Mode[3];
  stWant.u32Hz100 = pstSaved->au32Mode[4];
  stWant.bUsable = DM_TRUE;

  pstItem->u32Retries++;
  pstItem->bHasRetry = DM_TRUE;
  pstItem->u64LastRetryMs = u64NowMs;
  if (DM_SUCCESS != pstOps->pfDispSetMode(pstD->u32Id, &stWant, DM_FALSE))
  {
    (void)pstOps->pfDispSetMode(pstD->u32Id, &stWant, DM_TRUE);
  }
}

static bool_t af__phys_recover_one(dm_io af_phys_guard_item_st *pstItem,
                                   dm_in const af_disp_info_st *pstD, dm_in uint64 u64NowMs,
                                   dm_in const af_display_ops_st *pstOps)
{
  bool_t bDirty = DM_FALSE;
  bool_t bCurFallback = DM_FALSE;
  af_disp_mode_entry_st *pstSaved = NULL;

  if (pstD->bInMirrorSet || (0u != pstD->u32MirrorOf) || (!pstD->bHasCur) ||
      (0u == pstD->stCur.u32W) || (0u == pstD->stCur.u32H))
  {
    return DM_FALSE;
  }
  bCurFallback = af__phys_mode_is_safe_fallback(pstD->stCur.u32W, pstD->stCur.u32H,
                                                pstD->stCur.u32Pw, pstD->stCur.u32Ph);
  pstSaved = af__phys_lookup_saved(pstItem->acKey, pstD, &bDirty);
  if (NULL == pstSaved)
  {
    if ((!bCurFallback) && af__store_save_disp_mode(pstItem->acKey, &pstD->stCur))
    {
      bDirty = DM_TRUE;
    }
    af__phys_clear_transient(pstItem, DM_FALSE);
    return bDirty;
  }
  if ((pstD->stCur.u32W == pstSaved->au32Mode[0]) && (pstD->stCur.u32H == pstSaved->au32Mode[1]) &&
      (pstD->stCur.u32Pw == pstSaved->au32Mode[2]) && (pstD->stCur.u32Ph == pstSaved->au32Mode[3]))
  {
    af__phys_clear_transient(pstItem, DM_FALSE);
    return bDirty;
  }
  if (!pstItem->bNeedRestore)
  {
    if (!bCurFallback)
    {
      if (af__phys_is_yield_mode(pstItem, &pstD->stCur))
      {
        return bDirty;
      }
      if (af__store_save_disp_mode(pstItem->acKey, &pstD->stCur))
      {
        bDirty = DM_TRUE;
      }
      af__phys_clear_transient(pstItem, DM_FALSE);
      return bDirty;
    }
    if (pstItem->u32Retries >= AF_PHYS_RETRY_MAX)
    {
      return bDirty;
    }
  }
  af__phys_try_restore(pstItem, pstD, pstSaved, u64NowMs, pstOps);
  return bDirty;
}

bool_t af_phys_guard_recover(dm_io af_phys_guard_st *pstG, dm_in const af_disp_info_st *pastOnline,
                             dm_in uint32 u32OnlineCnt, dm_in uint32 u32OurVdId,
                             dm_in uint64 u64NowMs, dm_in const af_display_ops_st *pstOps)
{
  bool_t bDirty = DM_FALSE;
  uint32 i = 0u;

  if ((NULL == pstG) || (NULL == pastOnline) || (NULL == pstOps) || (NULL == pstOps->pfDispSetMode))
  {
    return DM_FALSE;
  }
  if (af_phys_guard_is_active(pstG, u64NowMs))
  {
    return DM_FALSE;
  }
  for (i = 0u; i < u32OnlineCnt; i++)
  {
    bool_t bIsOurs = (0u != u32OurVdId) && (pastOnline[i].u32Id == u32OurVdId);
    af_phys_guard_item_st *pstItem = NULL;
    if (AF_DISP_PHYSICAL !=
        af_disp_classify(bIsOurs, pastOnline[i].u32Vendor, pastOnline[i].u32Model))
    {
      continue;
    }
    pstItem = af__phys_find_known(pstG, pastOnline[i].u32Id);
    if ((NULL != pstItem) && af__phys_recover_one(pstItem, &pastOnline[i], u64NowMs, pstOps))
    {
      bDirty = DM_TRUE;
    }
  }
  return bDirty;
}

static af_phys_guard_st *g_pstUiGuard;

static const af_disp_info_st *af__phys_ui_target(dm_in const af_phys_ui_cmd_st *pstCmd,
                                                dm_in const af_disp_info_st *pastOnline,
                                                dm_in uint32 u32Count)
{
  for (uint32 i = 0u; i < u32Count; i++)
  {
    const af_disp_info_st *pstD = &pastOnline[i];
    if ((pstD->u32Id == pstCmd->u32Id) && (pstD->u32Vendor == pstCmd->u32Vendor)
        && (pstD->u32Model == pstCmd->u32Model) && (pstD->u32Serial == pstCmd->u32Serial)
        && af_plat_disp_can_manage(pstD))
    {
      return pstD;
    }
  }
  return NULL;
}

static int af__phys_ui_set(dm_in const af_disp_info_st *pstD, dm_in const af_phys_ui_cmd_st *pstCmd)
{
  af_disp_mode_st stMode = {.u32W = pstCmd->u32W, .u32H = pstCmd->u32H,
                           .u32Pw = pstCmd->u32Pw, .u32Ph = pstCmd->u32Ph,
                           .u32Hz100 = pstCmd->u32Hz100, .bUsable = DM_TRUE};
  char acKey[48];

  if (af__phys_mode_is_safe_fallback(stMode.u32W, stMode.u32H, stMode.u32Pw, stMode.u32Ph))
  {
    return DM_INVALID;
  }
  int iRc = af_plat_disp_set_exact_mode(pstD->u32Id, &stMode);
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  af_phys_guard_item_st *pstItem = af__phys_find_known(g_pstUiGuard, pstD->u32Id);
  if (NULL != pstItem)
  {
    af__phys_clear_transient(pstItem, DM_FALSE);
  }
  af__phys_make_key(pstD, acKey, sizeof(acKey));
  if (af__store_save_disp_mode(acKey, &stMode))
  {
    (void)af_store_save_async(NULL, NULL);
  }
  return DM_SUCCESS;
}

static int af__phys_ui_command(void *pvArg)
{
  const dm_link_msg_st *pstMsg = (const dm_link_msg_st *)pvArg;
  af_phys_ui_cmd_st stCmd;
  af_disp_info_st astOnline[AF_DISP_MAX];

  if ((NULL == pstMsg) || (DM_SRC_LOCAL != pstMsg->u8Src)
      || (NULL == pstMsg->pu8Data) || (sizeof(stCmd) != pstMsg->u32Len))
  {
    return DM_INVALID;
  }
  memcpy(&stCmd, pstMsg->pu8Data, sizeof(stCmd));
  if (NULL == stCmd.pfReply)
  {
    return DM_INVALID;
  }
  if (atomic_load(&g_bAfQuitting))
  {
    stCmd.pfReply(DM_CANCELED);
    return DM_SUCCESS;
  }
  uint32 u32Count = af_plat_disp_online(astOnline, AF_DISP_MAX);
  const af_disp_info_st *pstD = af__phys_ui_target(&stCmd, astOnline, u32Count);
  if (NULL == pstD)
  {
    stCmd.pfReply(DM_NOT_FOUND);
    return DM_SUCCESS;
  }
  if (stCmd.bAdd)
  {
    int iRc = af_plat_disp_add_hidpi(pstD, stCmd.u32W, stCmd.u32H, stCmd.pfReply);
    if (DM_SUCCESS != iRc)
    {
      stCmd.pfReply(iRc);
    }
    return DM_SUCCESS;
  }
  stCmd.pfReply(af__phys_ui_set(pstD, &stCmd));
  return DM_SUCCESS;
}

int af_phys_ui_register(dm_io af_phys_guard_st *pstG)
{
  g_pstUiGuard = pstG;
  return dm_link_register_handler(AF_LINK_DISP_PHYS_UI, af__phys_ui_command, NULL, NULL);
}
