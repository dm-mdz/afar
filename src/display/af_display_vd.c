/**
 ******************************************************************************
 * @file    af_display_vd.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   af_display 核心状态机：want_vd 5 态机、desk 退让、切档回退与随航校准。
 ******************************************************************************
 */

#define DM_LOG_MOD "display"

#include "af_display.h"
#include <dm/log.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ============================ 1. want_vd 5 态机与 VdPlan ============================ */

typedef struct af__vd_backoff
{
  uint32 u32FailStreak;
  uint64 u64NextRetryMs;
} af__vd_backoff_st;

static af__vd_backoff_st g_stVdBackoff;
static const char *g_pcVdHostOsOverride = NULL;

void af_vd_set_host_os_for_test(dm_in const char *pcHostOs)
{
  g_pcVdHostOsOverride = pcHostOs;
}

af_vd_state_et af_vd_eval_state_for_os(dm_in const af_vd_eval_in_st *pstIn,
                                       dm_in const char *pcHostOs, dm_out bool_t *pbWantVd)
{
  bool_t bIsLinux = ((NULL != pcHostOs) && (0 == strcmp(pcHostOs, "linux"))) ? DM_TRUE : DM_FALSE;

  if (bIsLinux)
  {
    bool_t bDirect = ((NULL != pstIn) && pstIn->bDirectStreaming) ? DM_TRUE : DM_FALSE;
    if (NULL != pbWantVd)
    {
      *pbWantVd = bDirect;
    }
    return bDirect ? AF_VD_DIRECT_STREAM : AF_VD_PHYSICAL_ONLY;
  }
  return af_vd_eval_state_ex(pstIn, pbWantVd);
}

af_vd_state_et af__disp_vd_eval_for_mod(dm_in const af_vd_eval_in_st *pstIn, dm_in bool_t bRealPlat,
                                        dm_out bool_t *pbWantVd)
{
  const char *pcHostOs = NULL;

  if (NULL != g_pcVdHostOsOverride)
  {
    pcHostOs = g_pcVdHostOsOverride;
  }
  else if (bRealPlat)
  {
    pcHostOs = af_plat_host_os();
  }
  return af_vd_eval_state_for_os(pstIn, pcHostOs, pbWantVd);
}

bool_t af__disp_vd_backoff_ctl(dm_in int iOp, dm_in int iStatus, dm_in uint64 u64NowMs)
{
  static const uint64 kau64Delays[4] = {2000ULL, 5000ULL, 15000ULL, 30000ULL};

  if (0 == iOp)
  {
    g_stVdBackoff.u32FailStreak = 0u;
    g_stVdBackoff.u64NextRetryMs = 0ULL;
    return DM_TRUE;
  }
  if (1 == iOp)
  {
    if (0u == g_stVdBackoff.u32FailStreak)
    {
      return DM_TRUE;
    }
    return (u64NowMs >= g_stVdBackoff.u64NextRetryMs) ? DM_TRUE : DM_FALSE;
  }
  if (DM_SUCCESS == iStatus)
  {
    g_stVdBackoff.u32FailStreak = 0u;
    g_stVdBackoff.u64NextRetryMs = 0ULL;
    return DM_TRUE;
  }
  {
    uint32 u32Idx = (g_stVdBackoff.u32FailStreak < 3u) ? g_stVdBackoff.u32FailStreak : 3u;
    uint64 u64Delay = kau64Delays[u32Idx];
    g_stVdBackoff.u32FailStreak++;
    g_stVdBackoff.u64NextRetryMs = u64NowMs + u64Delay;
    DM_LOG_WARN("vd create failed (rc=%d streak=%u backoff_ms=%llu)", iStatus,
                (unsigned)g_stVdBackoff.u32FailStreak, (unsigned long long)u64Delay);
  }
  return DM_FALSE;
}

af_vd_state_et af_vd_eval_state_ex(dm_in const af_vd_eval_in_st *pstIn, dm_out bool_t *pbWantVd)
{
  af_vd_state_et eState = AF_VD_PHYSICAL_ONLY;
  bool_t bWant = DM_FALSE;

  if (NULL != pstIn)
  {
    if (pstIn->bDirectStreaming)
    {
      eState = AF_VD_DIRECT_STREAM;
      bWant = DM_TRUE;
    }
    else if (0u == pstIn->u32PhysCount)
    {
      eState = pstIn->bSidecarShowing ? AF_VD_HEADLESS_IPAD : AF_VD_HEADLESS_DESK;
      bWant = DM_TRUE;
    }
    else if (pstIn->bAntiUnplug && pstIn->bMirror &&
             (pstIn->bSidecarStable2s || (pstIn->bHoldActive && pstIn->bHasVd)))
    {
      eState = AF_VD_PHYSICAL_BACKUP;
      bWant = DM_TRUE;
    }
  }
  if (NULL != pbWantVd)
  {
    *pbWantVd = bWant;
  }
  return eState;
}

af_vd_plan_act_et af_vd_plan_step(dm_io af_vd_plan_st *pstPlan, dm_in bool_t bWantVd,
                                  dm_in bool_t bHasVd, dm_in bool_t bHoldActive,
                                  dm_in uint64 u64NowMs)
{
  if (NULL == pstPlan)
  {
    return AF_VD_PLAN_NONE;
  }
  if (bWantVd)
  {
    pstPlan->bDropPending = DM_FALSE;
    pstPlan->u64DropSinceMs = 0u;
    return bHasVd ? AF_VD_PLAN_KEEP : AF_VD_PLAN_CREATE;
  }
  if (!bHasVd)
  {
    pstPlan->bDropPending = DM_FALSE;
    pstPlan->u64DropSinceMs = 0u;
    return AF_VD_PLAN_NONE;
  }
  if (bHoldActive)
  {
    pstPlan->bDropPending = DM_FALSE;
    pstPlan->u64DropSinceMs = 0u;
    return AF_VD_PLAN_KEEP;
  }
  if (!pstPlan->bDropPending)
  {
    pstPlan->bDropPending = DM_TRUE;
    pstPlan->u64DropSinceMs = u64NowMs;
    return AF_VD_PLAN_KEEP;
  }
  if ((u64NowMs >= pstPlan->u64DropSinceMs) &&
      ((u64NowMs - pstPlan->u64DropSinceMs) >= AF_VD_DROP_MS))
  {
    pstPlan->bDropPending = DM_FALSE;
    pstPlan->u64DropSinceMs = 0u;
    return AF_VD_PLAN_DESTROY;
  }
  return AF_VD_PLAN_KEEP;
}

/* ============================ 2. desk 远程桌面清晰度保护 ============================ */

void af_desk_init(dm_out af_desk_st *pstD)
{
  if (NULL != pstD)
  {
    memset(pstD, 0, sizeof(*pstD));
  }
}

void af_desk_load_saved(dm_io af_desk_st *pstD, dm_in uint32 u32W, dm_in uint32 u32H,
                        dm_in uint32 u32Pw, dm_in uint32 u32Ph)
{
  if ((NULL == pstD) || (0u == u32W) || (0u == u32H) || (u32Pw <= u32W))
  {
    return;
  }
  pstD->bHasSaved = DM_TRUE;
  pstD->u32SavedW = u32W;
  pstD->u32SavedH = u32H;
  pstD->u32SavedPw = u32Pw;
  pstD->u32SavedPh = u32Ph;
}

void af_desk_on_ipad(dm_io af_desk_st *pstD)
{
  if (NULL == pstD)
  {
    return;
  }
  pstD->bNeedRestore = DM_FALSE;
  pstD->u32RestoreTries = 0u;
  pstD->bHasLastTry = DM_FALSE;
  pstD->bHasSeen = DM_FALSE;
  pstD->bYieldLow = DM_FALSE;
  pstD->u32LowCnt = 0u;
}

void af_desk_on_enter_desk(dm_io af_desk_st *pstD)
{
  if (NULL == pstD)
  {
    return;
  }
  pstD->bNeedRestore = pstD->bHasSaved;
  pstD->u32RestoreTries = 0u;
  pstD->bHasLastTry = DM_FALSE;
  pstD->bHasSeen = DM_FALSE;
  pstD->bYieldLow = DM_FALSE;
  pstD->u32LowCnt = 0u;
}

void af_desk_on_vd_rebuilt(dm_io af_desk_st *pstD)
{
  if (NULL == pstD)
  {
    return;
  }
  pstD->bNeedRestore = pstD->bHasSaved;
  pstD->u32RestoreTries = 0u;
  pstD->bHasLastTry = DM_FALSE;
  pstD->bHasSeen = DM_FALSE;
}

void af_desk_reset(dm_io af_desk_st *pstD)
{
  if (NULL == pstD)
  {
    return;
  }
  pstD->bYieldLow = DM_FALSE;
  pstD->u32LowCnt = 0u;
  pstD->u32RestoreTries = 0u;
  pstD->bHasLastTry = DM_FALSE;
  pstD->bHasSeen = DM_FALSE;
}

static void af__desk_fill_saved(dm_in const af_desk_st *pstD, dm_out af_disp_mode_st *pstOut)
{
  if (NULL != pstOut)
  {
    memset(pstOut, 0, sizeof(*pstOut));
    pstOut->u32W = pstD->u32SavedW;
    pstOut->u32H = pstD->u32SavedH;
    pstOut->u32Pw = pstD->u32SavedPw;
    pstOut->u32Ph = pstD->u32SavedPh;
    pstOut->bUsable = DM_TRUE;
  }
}

static void af__desk_prune_low(dm_io af_desk_st *pstD, dm_in uint64 u64NowMs)
{
  uint32 u32Keep = 0u;
  uint32 i = 0u;

  for (i = 0u; i < pstD->u32LowCnt; i++)
  {
    if ((u64NowMs >= pstD->au64LowTimes[i]) &&
        ((u64NowMs - pstD->au64LowTimes[i]) < AF_DESK_LOW_WIN_MS))
    {
      pstD->au64LowTimes[u32Keep++] = pstD->au64LowTimes[i];
    }
  }
  pstD->u32LowCnt = u32Keep;
}

static af_desk_act_et af__desk_handle_low(dm_io af_desk_st *pstD, dm_in uint64 u64NowMs,
                                          dm_out af_disp_mode_st *pstRestoreOut)
{
  if (!pstD->bHasSaved)
  {
    return AF_DESK_NONE;
  }
  if (pstD->bYieldLow)
  {
    return AF_DESK_NONE;
  }
  af__desk_prune_low(pstD, u64NowMs);
  if (pstD->u32LowCnt >= AF_DESK_LOW_MAX)
  {
    pstD->bYieldLow = DM_TRUE;
    pstD->bNeedRestore = DM_FALSE;
    return AF_DESK_YIELD_LOW;
  }
  pstD->au64LowTimes[pstD->u32LowCnt++] = u64NowMs;
  af__desk_fill_saved(pstD, pstRestoreOut);
  return AF_DESK_RESTORE;
}

af_desk_act_et af_desk_step(dm_io af_desk_st *pstD, dm_in const af_disp_mode_st *pstCur,
                            dm_in uint64 u64NowMs, dm_out af_disp_mode_st *pstRestoreOut)
{
  bool_t bSharp = DM_FALSE;
  bool_t bSame = DM_FALSE;

  if ((NULL == pstD) || (NULL == pstCur) || (0u == pstCur->u32W) || (0u == pstCur->u32H))
  {
    return AF_DESK_NONE;
  }
  bSharp = (pstCur->u32Pw > pstCur->u32W) && (pstCur->u32Ph > pstCur->u32H);
  bSame = pstD->bHasSaved && (pstCur->u32W == pstD->u32SavedW) &&
          (pstCur->u32H == pstD->u32SavedH) && (pstCur->u32Pw == pstD->u32SavedPw) &&
          (pstCur->u32Ph == pstD->u32SavedPh);
  if (bSame)
  {
    pstD->bNeedRestore = DM_FALSE;
    pstD->u32RestoreTries = 0u;
    pstD->bHasLastTry = DM_FALSE;
    pstD->bHasSeen = DM_TRUE;
    pstD->u32SeenW = pstCur->u32W;
    pstD->u32SeenH = pstCur->u32H;
    pstD->u32SeenPw = pstCur->u32Pw;
    pstD->u32SeenPh = pstCur->u32Ph;
    pstD->bYieldLow = DM_FALSE;
    return AF_DESK_NONE;
  }
  if (!bSharp)
  {
    return af__desk_handle_low(pstD, u64NowMs, pstRestoreOut);
  }
  if (pstD->bNeedRestore && pstD->bHasSaved)
  {
    if (pstD->bHasLastTry && (u64NowMs >= pstD->u64LastTryMs) &&
        ((u64NowMs - pstD->u64LastTryMs) < AF_DESK_RETRY_MS))
    {
      return AF_DESK_NONE;
    }
    if (pstD->u32RestoreTries < AF_DESK_TRIES)
    {
      pstD->u32RestoreTries++;
      pstD->bHasLastTry = DM_TRUE;
      pstD->u64LastTryMs = u64NowMs;
      af__desk_fill_saved(pstD, pstRestoreOut);
      return AF_DESK_RESTORE;
    }
    /* 重试耗尽：让步但保留已记住的 desk_mode，避免把残留的 iPad 尺寸覆盖写入 */
    pstD->bNeedRestore = DM_FALSE;
    pstD->u32RestoreTries = 0u;
    pstD->bHasLastTry = DM_FALSE;
    pstD->bHasSeen = DM_TRUE;
    pstD->u32SeenW = pstCur->u32W;
    pstD->u32SeenH = pstCur->u32H;
    pstD->u32SeenPw = pstCur->u32Pw;
    pstD->u32SeenPh = pstCur->u32Ph;
    return AF_DESK_NONE;
  }
  if (pstD->bHasSeen && (pstCur->u32W == pstD->u32SeenW) && (pstCur->u32H == pstD->u32SeenH) &&
      (pstCur->u32Pw == pstD->u32SeenPw) && (pstCur->u32Ph == pstD->u32SeenPh))
  {
    return AF_DESK_NONE;
  }
  pstD->bHasSaved = DM_TRUE;
  pstD->u32SavedW = pstCur->u32W;
  pstD->u32SavedH = pstCur->u32H;
  pstD->u32SavedPw = pstCur->u32Pw;
  pstD->u32SavedPh = pstCur->u32Ph;
  pstD->bHasSeen = DM_TRUE;
  pstD->u32SeenW = pstCur->u32W;
  pstD->u32SeenH = pstCur->u32H;
  pstD->u32SeenPw = pstCur->u32Pw;
  pstD->u32SeenPh = pstCur->u32Ph;
  pstD->bYieldLow = DM_FALSE;
  pstD->u32LowCnt = 0u;
  return AF_DESK_REMEMBER;
}

/* ============================ 3. from_sidecar 校准与 follow ============================ */

static bool_t af__sc_mode_valid(dm_in const af_disp_mode_st *pstM, dm_in double dBaseRatio,
                                dm_in uint32 u32DefW)
{
  double dRatio = 0.0;
  double dMinW = (double)u32DefW * 0.65;
  double dMaxW = (double)u32DefW * 1.35;

  if ((!pstM->bUsable) || (0u == pstM->u32W) || (0u == pstM->u32H) || (pstM->u32Pw <= pstM->u32W))
  {
    return DM_FALSE;
  }
  dRatio = (double)pstM->u32H / (double)pstM->u32W;
  if (fabs(dRatio - dBaseRatio) > 0.015)
  {
    return DM_FALSE;
  }
  if (((double)pstM->u32W < dMinW) || ((double)pstM->u32W > dMaxW))
  {
    return DM_FALSE;
  }
  return DM_TRUE;
}

bool_t af_disp_from_sidecar(dm_in uint32 u32PxW, dm_in uint32 u32PxH,
                            dm_in const af_disp_mode_st *pastModes, dm_in uint32 u32ModeCnt,
                            dm_out af_scale_preset_st astOut[AF_SCALE_COUNT])
{
  af_scale_preset_st astBase[AF_SCALE_COUNT];
  uint32 u32A = 2360u;
  uint32 u32B = 1640u;
  double dRatio = 0.0;
  uint32 u32Matched = 0u;
  uint32 k = 0u;

  if (NULL == astOut)
  {
    return DM_FALSE;
  }
  if (!af_scale_normalize_screen(u32PxW, u32PxH, &u32A, &u32B))
  {
    u32A = 2360u;
    u32B = 1640u;
  }
  af_scale_presets(u32A, u32B, astBase);
  memcpy(astOut, astBase, sizeof(astBase));
  if ((NULL == pastModes) || (0u == u32ModeCnt))
  {
    return DM_FALSE;
  }
  dRatio = (double)u32B / (double)u32A;
  for (k = 0u; k < AF_SCALE_COUNT; k++)
  {
    double dBestDiff = 1e9;
    double dMaxTierDiff = (double)astBase[k].u32W * 0.15;
    uint32 u32BestIdx = u32ModeCnt;
    uint32 i = 0u;
    for (i = 0u; i < u32ModeCnt; i++)
    {
      double dDiff = 0.0;
      if (!af__sc_mode_valid(&pastModes[i], dRatio, astBase[1].u32W))
      {
        continue;
      }
      dDiff = fabs((double)pastModes[i].u32W - (double)astBase[k].u32W);
      if ((dDiff <= dMaxTierDiff) && (dDiff < dBestDiff))
      {
        dBestDiff = dDiff;
        u32BestIdx = i;
      }
    }
    if (u32BestIdx < u32ModeCnt)
    {
      astOut[k].u32W = pastModes[u32BestIdx].u32W;
      astOut[k].u32H = pastModes[u32BestIdx].u32H;
      u32Matched++;
    }
  }
  if ((0u == u32Matched) || (astOut[0].u32W >= astOut[1].u32W) ||
      (astOut[1].u32W >= astOut[2].u32W))
  {
    memcpy(astOut, astBase, sizeof(astBase));
    return DM_FALSE;
  }
  return DM_TRUE;
}

af_follow_res_et af_disp_follow_eval(dm_in const af_disp_mode_st *pstCur, dm_in bool_t bHasCur,
                                     dm_in const af_disp_mode_st *pastModes,
                                     dm_in uint32 u32ModeCnt,
                                     dm_in const af_scale_preset_st astPresets[AF_SCALE_COUNT],
                                     dm_in const char *pcWantKey,
                                     dm_out af_disp_mode_st *pstTargetOut)
{
  int iIdx = af_scale_key_index(pcWantKey);
  uint32 u32Want = (iIdx >= 0) ? (uint32)iIdx : 1u;
  uint32 u32W = 0u;
  uint32 u32H = 0u;
  uint32 i = 0u;

  if (NULL == astPresets)
  {
    return AF_FOLLOW_MISSING;
  }
  u32W = astPresets[u32Want].u32W;
  u32H = astPresets[u32Want].u32H;
  if (bHasCur && (NULL != pstCur) &&
      (((pstCur->u32W == u32W) && (pstCur->u32H == u32H) && (pstCur->u32Pw > pstCur->u32W)) ||
       ((pstCur->u32Pw == pstCur->u32W) && (pstCur->u32W == (u32W * 2u)) &&
        (pstCur->u32H == (u32H * 2u)))))
  {
    return AF_FOLLOW_OK;
  }
  for (i = 0u; (NULL != pastModes) && (i < u32ModeCnt); i++)
  {
    if (pastModes[i].bUsable && (pastModes[i].u32W == u32W) && (pastModes[i].u32H == u32H) &&
        (pastModes[i].u32Pw > pastModes[i].u32W))
    {
      if (NULL != pstTargetOut)
      {
        *pstTargetOut = pastModes[i];
      }
      return AF_FOLLOW_SWITCH;
    }
  }
  for (i = 0u; (NULL != pastModes) && (i < u32ModeCnt); i++)
  {
    if (pastModes[i].bUsable && (pastModes[i].u32Pw == pastModes[i].u32W) &&
        (pastModes[i].u32W == (u32W * 2u)) && (pastModes[i].u32H == (u32H * 2u)))
    {
      if (NULL != pstTargetOut)
      {
        *pstTargetOut = pastModes[i];
      }
      return AF_FOLLOW_SWITCH;
    }
  }
  return AF_FOLLOW_MISSING;
}

/* ============================ 4. 切档 3 级回退链 ============================ */

static int af__scale_hot_rebuild(dm_in const af_display_ops_st *pstOps,
                                 dm_in const af_scale_preset_st astPresets[AF_SCALE_COUNT],
                                 dm_in const char *pcWantKey, dm_in const uint32 aau32Extra[][2],
                                 dm_in uint32 u32ExtraCnt, dm_in uint32 u32SidecarDispId,
                                 dm_in bool_t bMirror, dm_io uint32 *pu32VdDispId,
                                 dm_io uint64 *pu64VdHandle, dm_io uint32 *pu32VdSerial)
{
  uint32 u32NewSerial = (1u == *pu32VdSerial) ? 2u : 1u;
  uint32 u32Style = 0u;

  if ((NULL == pstOps->pfVdCreate) || (NULL == pstOps->pfVdDestroy))
  {
    return DM_NOT_FOUND;
  }
  for (u32Style = 0u; u32Style < 2u; u32Style++)
  {
    af_vd_mode_req_st astModes[AF_VD_MODES_MAX];
    uint32 u32MaxPw = 0u;
    uint32 u32MaxPh = 0u;
    uint32 u32NewDisp = 0u;
    uint64 u64NewHandle = 0u;
    uint32 u32Cnt = af_vd_build_modes(astPresets, pcWantKey, aau32Extra, u32ExtraCnt, u32Style,
                                      astModes, AF_VD_MODES_MAX, &u32MaxPw, &u32MaxPh);
    if ((u32Cnt > 0u) &&
        (DM_SUCCESS == pstOps->pfVdCreate(u32NewSerial, u32MaxPw, u32MaxPh, astModes, u32Cnt,
                                          &u32NewDisp, &u64NewHandle)))
    {
      uint64 u64OldHandle = *pu64VdHandle;
      if (bMirror && (0u != u32SidecarDispId) && (NULL != pstOps->pfDispMirror))
      {
        (void)pstOps->pfDispMirror(u32SidecarDispId, u32NewDisp);
      }
      if (0u != u64OldHandle)
      {
        pstOps->pfVdDestroy(u64OldHandle);
      }
      *pu32VdDispId = u32NewDisp;
      *pu64VdHandle = u64NewHandle;
      *pu32VdSerial = u32NewSerial;
      DM_LOG_INFO("vd scale hot rebuild ok (serial=%u style=%u disp=%u)", (unsigned)u32NewSerial,
                  (unsigned)u32Style, (unsigned)u32NewDisp);
      return DM_SUCCESS;
    }
  }
  DM_LOG_WARN("vd scale hot rebuild failed (serial=%u)", (unsigned)u32NewSerial);
  return DM_FAILD;
}

int af_disp_scale_fallback_exec(dm_in const af_display_ops_st *pstOps,
                                dm_in const af_scale_preset_st astPresets[AF_SCALE_COUNT],
                                dm_in const char *pcWantKey, dm_in const uint32 aau32Extra[][2],
                                dm_in uint32 u32ExtraCnt, dm_in uint32 u32SidecarDispId,
                                dm_in bool_t bMirror, dm_io uint32 *pu32VdDispId,
                                dm_io uint64 *pu64VdHandle, dm_io uint32 *pu32VdSerial,
                                dm_out char *pcErrOut, dm_in size_t uErrCap)
{
  int iIdx = af_scale_key_index(pcWantKey);
  af_disp_mode_st stWant;

  if ((NULL == pstOps) || (NULL == astPresets) || (iIdx < 0) || (NULL == pu32VdDispId) ||
      (NULL == pu64VdHandle) || (NULL == pu32VdSerial))
  {
    return DM_INVALID;
  }
  if ((NULL != pcErrOut) && (uErrCap > 0u))
  {
    pcErrOut[0] = '\0';
  }
  memset(&stWant, 0, sizeof(stWant));
  stWant.u32W = astPresets[iIdx].u32W;
  stWant.u32H = astPresets[iIdx].u32H;
  stWant.u32Pw = stWant.u32W * 2u;
  stWant.u32Ph = stWant.u32H * 2u;
  stWant.bUsable = DM_TRUE;

  /* ① 直接切模（含 CGS 兜底） */
  if ((NULL != pstOps->pfDispSetMode) &&
      (DM_SUCCESS == pstOps->pfDispSetMode(*pu32VdDispId, &stWant, DM_TRUE)))
  {
    return DM_SUCCESS;
  }
  /* ② 原子解镜像 + HiDPI 切模后再重镜像 */
  if ((NULL != pstOps->pfDispSetHidpiUnmirrored) &&
      (DM_SUCCESS == pstOps->pfDispSetHidpiUnmirrored(*pu32VdDispId, stWant.u32W, stWant.u32H)))
  {
    if (bMirror && (0u != u32SidecarDispId) && (NULL != pstOps->pfDispMirror))
    {
      (void)pstOps->pfDispMirror(u32SidecarDispId, *pu32VdDispId);
    }
    DM_LOG_INFO("vd scale fallback step=2 ok (want=%s disp=%u)", pcWantKey,
                (unsigned)(*pu32VdDispId));
    return DM_SUCCESS;
  }
  /* ③ 序列号 1 <-> 2 热重建（先写法 0 再写法 1） */
  if (DM_SUCCESS == af__scale_hot_rebuild(pstOps, astPresets, pcWantKey, aau32Extra, u32ExtraCnt,
                                          u32SidecarDispId, bMirror, pu32VdDispId, pu64VdHandle,
                                          pu32VdSerial))
  {
    return DM_SUCCESS;
  }
  /* ④ 全部失败：尽力回退 default 并记录错误 */
  DM_LOG_WARN("vd scale fallback exhausted (want=%s disp=%u), reverting default", pcWantKey,
              (unsigned)(*pu32VdDispId));
  if (NULL != pstOps->pfDispSetMode)
  {
    stWant.u32W = astPresets[1].u32W;
    stWant.u32H = astPresets[1].u32H;
    stWant.u32Pw = stWant.u32W * 2u;
    stWant.u32Ph = stWant.u32H * 2u;
    (void)pstOps->pfDispSetMode(*pu32VdDispId, &stWant, DM_TRUE);
  }
  if ((NULL != pcErrOut) && (uErrCap > 0u))
  {
    snprintf(pcErrOut, uErrCap, "切换显示大小失败，已回退默认");
  }
  return DM_FAILD;
}
