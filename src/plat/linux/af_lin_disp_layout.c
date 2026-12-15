/**
 ******************************************************************************
 * @file    af_lin_disp_layout.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux DisplayConfig 纯 C 算法：标识哈希、HiDPI 模式展开、缩放吸附与逻辑布局排布。
 ******************************************************************************
 */

#include "af_lin_int.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define AF_LIN_PACK_MIN_OVERLAP 16
#define AF_LIN_VD_MIN_W         640u
#define AF_LIN_VD_MIN_H         480u
#define AF_LIN_VD_MAX_W         3840u
#define AF_LIN_VD_MAX_H         2160u

/* ============================ 虚拟屏目标 HiDPI 模式挑选与视口换算 ============================ */

static void af__lin_vd_pick_size(dm_in uint32 u32MaxPw, dm_in const af_vd_mode_req_st *pastModes,
                                 dm_in uint32 u32Count, dm_out uint32 *pu32W, dm_out uint32 *pu32H)
{
  uint32 u32W = pastModes[0].u32W;
  uint32 u32H = pastModes[0].u32H;
  uint32 i = 0u;

  for (i = 0u; i < u32Count; i++)
  {
    uint32 u32Cw = pastModes[i].u32W;
    uint32 u32Ch = pastModes[i].u32H;
    if ((u32Cw >= AF_LIN_VD_MIN_W) && (u32Cw <= AF_LIN_VD_MAX_W) && (u32Ch >= AF_LIN_VD_MIN_H) &&
        (u32Ch <= AF_LIN_VD_MAX_H))
    {
      u32W = u32Cw;
      u32H = u32Ch;
      if ((0u == u32MaxPw) || (u32Cw >= (u32MaxPw / 2u)))
      {
        break;
      }
    }
  }
  if (u32W < AF_LIN_VD_MIN_W)
  {
    u32W = 1920u;
  }
  if (u32W > AF_LIN_VD_MAX_W)
  {
    u32W = AF_LIN_VD_MAX_W;
  }
  if (u32H < AF_LIN_VD_MIN_H)
  {
    u32H = 1080u;
  }
  if (u32H > AF_LIN_VD_MAX_H)
  {
    u32H = AF_LIN_VD_MAX_H;
  }
  *pu32W = u32W & (~1u);
  *pu32H = u32H & (~1u);
}

bool_t af_lin_vd_pick_target_mode(dm_in uint32 u32MaxPw, dm_in const af_vd_mode_req_st *pastModes,
                                  dm_in uint32 u32Count, dm_out af_disp_mode_st *pstWant)
{
  uint32 u32Pw = 0u;
  uint32 u32Ph = 0u;
  uint32 i = 0u;

  if ((NULL == pastModes) || (0u == u32Count) || (NULL == pstWant))
  {
    return DM_FALSE;
  }
  memset(pstWant, 0, sizeof(*pstWant));
  af__lin_vd_pick_size(u32MaxPw, pastModes, u32Count, &u32Pw, &u32Ph);
  pstWant->u32Pw = u32Pw;
  pstWant->u32Ph = u32Ph;
  pstWant->u32W = u32Pw;
  pstWant->u32H = u32Ph;
  pstWant->bUsable = DM_TRUE;
  for (i = 0u; i < u32Count; i++)
  {
    if (((pastModes[i].u32W * 2u) == u32Pw) && ((pastModes[i].u32H * 2u) == u32Ph))
    {
      pstWant->u32W = pastModes[i].u32W;
      pstWant->u32H = pastModes[i].u32H;
      break;
    }
  }
  return DM_TRUE;
}

void af_lin_calc_enc_size(dm_in uint32 u32SrcW, dm_in uint32 u32SrcH, dm_out uint16 *pu16EncW,
                          dm_out uint16 *pu16EncH)
{
  uint32 u32OutW = u32SrcW;
  uint32 u32OutH = u32SrcH;
  uint32 u32Max = (u32SrcW >= u32SrcH) ? u32SrcW : u32SrcH;

  if ((NULL == pu16EncW) || (NULL == pu16EncH))
  {
    return;
  }
  if ((0u == u32SrcW) || (0u == u32SrcH))
  {
    *pu16EncW = 0u;
    *pu16EncH = 0u;
    return;
  }
  if (u32Max > AF_LIN_ENC_MAX_LONG_PX)
  {
    double dS = (double)AF_LIN_ENC_MAX_LONG_PX / (double)u32Max;
    u32OutW = (uint32)llround((double)u32SrcW * dS);
    u32OutH = (uint32)llround((double)u32SrcH * dS);
  }
  u32OutW &= ~1u;
  u32OutH &= ~1u;
  *pu16EncW = (uint16)((u32OutW < 2u) ? 2u : u32OutW);
  *pu16EncH = (uint16)((u32OutH < 2u) ? 2u : u32OutH);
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

/* ============================ HiDPI 多缩放档位展开与吸附 ============================ */

static void af__lin_push_disp_mode(dm_io af_disp_mode_st *pastOut, dm_in uint32 u32Cap,
                                   dm_io uint32 *pu32Cnt, dm_in const af_disp_mode_st *pstCand)
{
  uint32 i = 0u;

  if ((0u == pstCand->u32W) || (0u == pstCand->u32H) || (0u == pstCand->u32Pw) ||
      (0u == pstCand->u32Ph))
  {
    return;
  }
  for (i = 0u; i < *pu32Cnt; i++)
  {
    if ((pastOut[i].u32W == pstCand->u32W) && (pastOut[i].u32H == pstCand->u32H) &&
        (pastOut[i].u32Pw == pstCand->u32Pw) && (pastOut[i].u32Ph == pstCand->u32Ph))
    {
      if (pstCand->u32Hz100 > pastOut[i].u32Hz100)
      {
        pastOut[i].u32Hz100 = pstCand->u32Hz100;
      }
      return;
    }
  }
  if (*pu32Cnt >= u32Cap)
  {
    return;
  }
  pastOut[*pu32Cnt] = *pstCand;
  (*pu32Cnt)++;
}

static void af__lin_expand_one_phys(dm_in const af_lin_phys_mode_st *pstPhys,
                                    dm_in double dFallbackScale, dm_io af_disp_mode_st *pastOut,
                                    dm_in uint32 u32Cap, dm_io uint32 *pu32Cnt)
{
  af_disp_mode_st stItem;
  uint32 s = 0u;
  double dFb = (dFallbackScale > 0.1) ? dFallbackScale : 1.0;

  if ((!pstPhys->stMode.bUsable) || (0u == pstPhys->stMode.u32Pw) || (0u == pstPhys->stMode.u32Ph))
  {
    return;
  }
  if (0u == pstPhys->u32ScaleCnt)
  {
    stItem = pstPhys->stMode;
    stItem.u32W = (uint32)llround((double)stItem.u32Pw / dFb);
    stItem.u32H = (uint32)llround((double)stItem.u32Ph / dFb);
    af__lin_push_disp_mode(pastOut, u32Cap, pu32Cnt, &stItem);
    return;
  }
  for (s = 0u; (s < pstPhys->u32ScaleCnt) && (s < AF_LIN_SCALES_MAX); s++)
  {
    double dScale = pstPhys->adScales[s];
    if (dScale <= 0.1)
    {
      continue;
    }
    stItem = pstPhys->stMode;
    stItem.u32W = (uint32)llround((double)stItem.u32Pw / dScale);
    stItem.u32H = (uint32)llround((double)stItem.u32Ph / dScale);
    af__lin_push_disp_mode(pastOut, u32Cap, pu32Cnt, &stItem);
  }
}

uint32 af_lin_disp_expand_modes(dm_in const af_lin_phys_mode_st *pastPhys, dm_in uint32 u32PhysCnt,
                                dm_in double dFallbackScale, dm_out af_disp_mode_st *pastOut,
                                dm_in uint32 u32Cap)
{
  uint32 u32Out = 0u;
  uint32 pass = 0u;
  uint32 i = 0u;

  if ((NULL == pastPhys) || (0u == u32PhysCnt) || (NULL == pastOut) || (0u == u32Cap))
  {
    return 0u;
  }
  for (pass = 0u; pass < 2u; pass++)
  {
    bool_t bWantCur = (0u == pass) ? DM_TRUE : DM_FALSE;
    for (i = 0u; (i < u32PhysCnt) && (u32Out < u32Cap); i++)
    {
      if (pastPhys[i].bCurrent == bWantCur)
      {
        af__lin_expand_one_phys(&pastPhys[i], dFallbackScale, pastOut, u32Cap, &u32Out);
      }
    }
  }
  return u32Out;
}

double af_lin_disp_snap_scale(dm_in const af_lin_disp_ent_st *pstE, dm_in const char *pcModeId,
                              dm_in double dWant)
{
  uint32 i = 0u;
  uint32 j = 0u;
  double dBest = 1.0;
  double dDiff = 1e9;

  for (i = 0u; i < pstE->u32ModeCnt; i++)
  {
    if (0 != strcmp(pstE->astModes[i].acId, pcModeId))
    {
      continue;
    }
    for (j = 0u; j < pstE->astModes[i].u32ScaleCnt; j++)
    {
      double dD = fabs(pstE->astModes[i].adScales[j] - dWant);
      if (dD < dDiff)
      {
        dDiff = dD;
        dBest = pstE->astModes[i].adScales[j];
      }
    }
    return dBest;
  }
  return (dWant > 0.1) ? dWant : 1.0;
}

/* ============================ 逻辑显示器紧邻无重叠排布 ============================ */

static int64 af__lin_abs64(dm_in int64 i64Val)
{
  return (i64Val < 0) ? (-i64Val) : i64Val;
}

static int32 af__lin_clamp32(dm_in int32 i32Val, dm_in int32 i32Lo, dm_in int32 i32Hi)
{
  if (i32Val < i32Lo)
  {
    return i32Lo;
  }
  if (i32Val > i32Hi)
  {
    return i32Hi;
  }
  return i32Val;
}

static int32 af__lin_min_span(dm_in uint32 u32A, dm_in uint32 u32B)
{
  uint32 u32Min = (u32A < u32B) ? u32A : u32B;
  if (0u == u32Min)
  {
    return 1;
  }
  return (int32)((u32Min > (uint32)AF_LIN_PACK_MIN_OVERLAP) ? (uint32)AF_LIN_PACK_MIN_OVERLAP
                                                            : u32Min);
}

static bool_t af__lin_rects_overlap(dm_in const af_lin_lm_rect_st *pstA,
                                    dm_in const af_lin_lm_rect_st *pstB)
{
  int64 i64Ax2 = (int64)pstA->i32X + (int64)pstA->u32W;
  int64 i64Ay2 = (int64)pstA->i32Y + (int64)pstA->u32H;
  int64 i64Bx2 = (int64)pstB->i32X + (int64)pstB->u32W;
  int64 i64By2 = (int64)pstB->i32Y + (int64)pstB->u32H;

  return (((int64)pstA->i32X < i64Bx2) && ((int64)pstB->i32X < i64Ax2) &&
          ((int64)pstA->i32Y < i64By2) && ((int64)pstB->i32Y < i64Ay2))
             ? DM_TRUE
             : DM_FALSE;
}

static bool_t af__lin_rects_touch(dm_in const af_lin_lm_rect_st *pstA,
                                  dm_in const af_lin_lm_rect_st *pstB)
{
  int64 i64Ax1 = (int64)pstA->i32X;
  int64 i64Ay1 = (int64)pstA->i32Y;
  int64 i64Ax2 = i64Ax1 + (int64)pstA->u32W;
  int64 i64Ay2 = i64Ay1 + (int64)pstA->u32H;
  int64 i64Bx1 = (int64)pstB->i32X;
  int64 i64By1 = (int64)pstB->i32Y;
  int64 i64Bx2 = i64Bx1 + (int64)pstB->u32W;
  int64 i64By2 = i64By1 + (int64)pstB->u32H;
  int64 i64OvY = ((i64Ay2 < i64By2) ? i64Ay2 : i64By2) - ((i64Ay1 > i64By1) ? i64Ay1 : i64By1);
  int64 i64OvX = ((i64Ax2 < i64Bx2) ? i64Ax2 : i64Bx2) - ((i64Ax1 > i64Bx1) ? i64Ax1 : i64Bx1);

  if (((i64Ax2 == i64Bx1) || (i64Bx2 == i64Ax1)) && (i64OvY > 0))
  {
    return DM_TRUE;
  }
  return (((i64Ay2 == i64By1) || (i64By2 == i64Ay1)) && (i64OvX > 0)) ? DM_TRUE : DM_FALSE;
}

static bool_t af__lin_rects_valid(dm_in const af_lin_lm_rect_st *pastRects, dm_in uint32 u32Cnt)
{
  bool_t abVis[AF_DISP_MAX];
  uint32 au32Q[AF_DISP_MAX];
  uint32 u32Head = 0u;
  uint32 u32Tail = 0u;
  uint32 i = 0u;
  uint32 j = 0u;

  for (i = 0u; i < u32Cnt; i++)
  {
    for (j = i + 1u; j < u32Cnt; j++)
    {
      if (af__lin_rects_overlap(&pastRects[i], &pastRects[j]))
      {
        return DM_FALSE;
      }
    }
  }
  memset(abVis, 0, sizeof(abVis));
  abVis[0] = DM_TRUE;
  au32Q[u32Tail++] = 0u;
  while (u32Head < u32Tail)
  {
    uint32 u32Cur = au32Q[u32Head++];
    for (i = 0u; i < u32Cnt; i++)
    {
      if ((!abVis[i]) && af__lin_rects_touch(&pastRects[u32Cur], &pastRects[i]))
      {
        abVis[i] = DM_TRUE;
        au32Q[u32Tail++] = i;
      }
    }
  }
  return (u32Tail == u32Cnt) ? DM_TRUE : DM_FALSE;
}

static int64 af__lin_rect_gap_sq(dm_in const af_lin_lm_rect_st *pstA,
                                 dm_in const af_lin_lm_rect_st *pstB)
{
  int64 i64Dx = 0;
  int64 i64Dy = 0;

  if (((int64)pstA->i32X + (int64)pstA->u32W) < (int64)pstB->i32X)
  {
    i64Dx = (int64)pstB->i32X - ((int64)pstA->i32X + (int64)pstA->u32W);
  }
  else if (((int64)pstB->i32X + (int64)pstB->u32W) < (int64)pstA->i32X)
  {
    i64Dx = (int64)pstA->i32X - ((int64)pstB->i32X + (int64)pstB->u32W);
  }
  if (((int64)pstA->i32Y + (int64)pstA->u32H) < (int64)pstB->i32Y)
  {
    i64Dy = (int64)pstB->i32Y - ((int64)pstA->i32Y + (int64)pstA->u32H);
  }
  else if (((int64)pstB->i32Y + (int64)pstB->u32H) < (int64)pstA->i32Y)
  {
    i64Dy = (int64)pstA->i32Y - ((int64)pstB->i32Y + (int64)pstB->u32H);
  }
  return (i64Dx * i64Dx) + (i64Dy * i64Dy);
}

static uint32 af__lin_pref_side(dm_in const af_lin_lm_rect_st *pstC,
                                dm_in const af_lin_lm_rect_st *pstR)
{
  int64 i64Dx2 = ((2LL * (int64)pstC->i32X) + (int64)pstC->u32W) -
                 ((2LL * (int64)pstR->i32X) + (int64)pstR->u32W);
  int64 i64Dy2 = ((2LL * (int64)pstC->i32Y) + (int64)pstC->u32H) -
                 ((2LL * (int64)pstR->i32Y) + (int64)pstR->u32H);

  if (af__lin_abs64(i64Dx2) >= af__lin_abs64(i64Dy2))
  {
    return (i64Dx2 >= 0) ? 0u : 1u;
  }
  return (i64Dy2 >= 0) ? 2u : 3u;
}

static void af__lin_side_pos(dm_in const af_lin_lm_rect_st *pstC,
                             dm_in const af_lin_lm_rect_st *pstR, dm_in uint32 u32Side,
                             dm_out int32 *pi32X, dm_out int32 *pi32Y)
{
  int32 i32OvY = af__lin_min_span(pstC->u32H, pstR->u32H);
  int32 i32OvX = af__lin_min_span(pstC->u32W, pstR->u32W);

  if (u32Side <= 1u)
  {
    *pi32X = (0u == u32Side) ? (pstR->i32X + (int32)pstR->u32W) : (pstR->i32X - (int32)pstC->u32W);
    *pi32Y = af__lin_clamp32(pstC->i32Y, pstR->i32Y - (int32)pstC->u32H + i32OvY,
                             pstR->i32Y + (int32)pstR->u32H - i32OvY);
  }
  else
  {
    *pi32Y = (2u == u32Side) ? (pstR->i32Y + (int32)pstR->u32H) : (pstR->i32Y - (int32)pstC->u32H);
    *pi32X = af__lin_clamp32(pstC->i32X, pstR->i32X - (int32)pstC->u32W + i32OvX,
                             pstR->i32X + (int32)pstR->u32W - i32OvX);
  }
}

static bool_t af__lin_hits_placed(dm_in const af_lin_lm_rect_st *pastRects,
                                  dm_in const bool_t *pabPlaced, dm_in uint32 u32Cnt,
                                  dm_in const af_lin_lm_rect_st *pstCand)
{
  uint32 i = 0u;

  for (i = 0u; i < u32Cnt; i++)
  {
    if (pabPlaced[i] && af__lin_rects_overlap(pstCand, &pastRects[i]))
    {
      return DM_TRUE;
    }
  }
  return DM_FALSE;
}

static uint32 af__lin_pick_next(dm_in const af_lin_lm_rect_st *pastRects,
                                dm_in const bool_t *pabPlaced, dm_in uint32 u32Cnt)
{
  uint32 u32Best = u32Cnt;
  int64 i64BestD = INT64_MAX;
  uint32 u = 0u;
  uint32 p = 0u;

  for (u = 0u; u < u32Cnt; u++)
  {
    int64 i64MinD = INT64_MAX;
    if (pabPlaced[u])
    {
      continue;
    }
    for (p = 0u; p < u32Cnt; p++)
    {
      if (pabPlaced[p])
      {
        int64 i64D = af__lin_rect_gap_sq(&pastRects[u], &pastRects[p]);
        if (i64D < i64MinD)
        {
          i64MinD = i64D;
        }
      }
    }
    if (i64MinD < i64BestD)
    {
      i64BestD = i64MinD;
      u32Best = u;
    }
  }
  return u32Best;
}

static void af__lin_place_one(dm_io af_lin_lm_rect_st *pastRects, dm_in const bool_t *pabPlaced,
                              dm_in uint32 u32Cnt, dm_in uint32 u32Idx)
{
  af_lin_lm_rect_st stOrig = pastRects[u32Idx];
  bool_t bFound = DM_FALSE;
  uint32 u32BestTier = 99u;
  int64 i64BestDist = INT64_MAX;
  int32 i32BestX = stOrig.i32X;
  int32 i32BestY = stOrig.i32Y;
  uint32 p = 0u;
  uint32 s = 0u;

  for (p = 0u; p < u32Cnt; p++)
  {
    uint32 u32Pref = 0u;
    if (!pabPlaced[p])
    {
      continue;
    }
    u32Pref = af__lin_pref_side(&stOrig, &pastRects[p]);
    for (s = 0u; s < 4u; s++)
    {
      af_lin_lm_rect_st stCand = stOrig;
      uint32 u32Tier = (s == u32Pref) ? 0u : 1u;
      int64 i64Dx = 0;
      int64 i64Dy = 0;
      int64 i64Dist = 0;
      af__lin_side_pos(&stOrig, &pastRects[p], s, &stCand.i32X, &stCand.i32Y);
      if (af__lin_hits_placed(pastRects, pabPlaced, u32Cnt, &stCand))
      {
        continue;
      }
      i64Dx = (int64)stCand.i32X - (int64)stOrig.i32X;
      i64Dy = (int64)stCand.i32Y - (int64)stOrig.i32Y;
      i64Dist = (i64Dx * i64Dx) + (i64Dy * i64Dy);
      if ((!bFound) || (u32Tier < u32BestTier) ||
          ((u32Tier == u32BestTier) && (i64Dist < i64BestDist)))
      {
        bFound = DM_TRUE;
        u32BestTier = u32Tier;
        i64BestDist = i64Dist;
        i32BestX = stCand.i32X;
        i32BestY = stCand.i32Y;
      }
    }
  }
  if (!bFound)
  {
    int32 i32MaxR = INT32_MIN;
    for (p = 0u; p < u32Cnt; p++)
    {
      int32 i32R = pastRects[p].i32X + (int32)pastRects[p].u32W;
      if (pabPlaced[p] && (i32R > i32MaxR))
      {
        i32MaxR = i32R;
        i32BestX = i32R;
        i32BestY = pastRects[p].i32Y;
      }
    }
  }
  pastRects[u32Idx].i32X = i32BestX;
  pastRects[u32Idx].i32Y = i32BestY;
}

bool_t af_lin_disp_pack_rects(dm_io af_lin_lm_rect_st *pastRects, dm_in uint32 u32Cnt)
{
  bool_t abPlaced[AF_DISP_MAX];
  uint32 u32Anchor = 0u;
  uint32 i = 0u;

  if ((NULL == pastRects) || (u32Cnt < 2u) || (u32Cnt > AF_DISP_MAX))
  {
    return DM_FALSE;
  }
  for (i = 0u; i < u32Cnt; i++)
  {
    if ((0u == pastRects[i].u32W) || (0u == pastRects[i].u32H))
    {
      return DM_FALSE;
    }
  }
  if (af__lin_rects_valid(pastRects, u32Cnt))
  {
    return DM_FALSE;
  }
  for (i = 0u; i < u32Cnt; i++)
  {
    if (pastRects[i].bPrimary)
    {
      u32Anchor = i;
      break;
    }
  }
  memset(abPlaced, 0, sizeof(abPlaced));
  abPlaced[u32Anchor] = DM_TRUE;
  for (i = 1u; i < u32Cnt; i++)
  {
    uint32 u32Next = af__lin_pick_next(pastRects, abPlaced, u32Cnt);
    if (u32Next >= u32Cnt)
    {
      break;
    }
    af__lin_place_one(pastRects, abPlaced, u32Cnt, u32Next);
    abPlaced[u32Next] = DM_TRUE;
  }
  return DM_TRUE;
}

static void af__lin_mode_phys_size(dm_in const af_lin_disp_ent_st *pstE, dm_in const char *pcMId,
                                   dm_out uint32 *pu32Pw, dm_out uint32 *pu32Ph)
{
  uint32 i = 0u;

  *pu32Pw = pstE->stInfo.stCur.u32Pw;
  *pu32Ph = pstE->stInfo.stCur.u32Ph;
  for (i = 0u; i < pstE->u32ModeCnt; i++)
  {
    if (0 == strcmp(pstE->astModes[i].acId, pcMId))
    {
      *pu32Pw = pstE->astModes[i].stMode.u32Pw;
      *pu32Ph = pstE->astModes[i].stMode.u32Ph;
      return;
    }
  }
}

uint32 af_lin_disp_build_lms(dm_in const af_lin_disp_ent_st *pastDisps, dm_in uint32 u32Cnt,
                             dm_in uint32 u32LMode, dm_out af_lin_lm_plan_st astLms[AF_DISP_MAX])
{
  bool_t abUsed[AF_DISP_MAX] = {0};
  af_lin_lm_rect_st astRects[AF_DISP_MAX];
  uint32 u32LmCnt = 0u;
  uint32 i = 0u;
  uint32 j = 0u;

  for (i = 0u; i < u32Cnt; i++)
  {
    af_lin_lm_plan_st *pstL = NULL;
    uint32 u32Pw = 0u;
    uint32 u32Ph = 0u;
    uint32 u32Ew = 0u;
    uint32 u32Eh = 0u;
    if (abUsed[i] || pastDisps[i].stInfo.bInactive || (0u != pastDisps[i].stInfo.u32MirrorOf))
    {
      continue;
    }
    pstL = &astLms[u32LmCnt];
    memset(pstL, 0, sizeof(*pstL));
    pstL->i32X = pastDisps[i].stInfo.i32X;
    pstL->i32Y = pastDisps[i].stInfo.i32Y;
    pstL->dScale =
        af_lin_disp_snap_scale(&pastDisps[i], pastDisps[i].acCurModeId, pastDisps[i].dScale);
    pstL->u32Transform = pastDisps[i].u32Transform;
    pstL->bPrimary = pastDisps[i].stInfo.bMain;
    pstL->au32Idx[pstL->u32MonCnt++] = i;
    abUsed[i] = DM_TRUE;
    for (j = 0u; j < u32Cnt; j++)
    {
      if ((!abUsed[j]) && (pastDisps[j].stInfo.u32MirrorOf == pastDisps[i].stInfo.u32Id))
      {
        pstL->au32Idx[pstL->u32MonCnt++] = j;
        abUsed[j] = DM_TRUE;
      }
    }
    if (pstL->u32MonCnt >= 2u)
    {
      pstL->dScale = 1.0;
    }
    af__lin_mode_phys_size(&pastDisps[i], pastDisps[i].acCurModeId, &u32Pw, &u32Ph);
    u32Ew = (0u != (pstL->u32Transform & 1u)) ? u32Ph : u32Pw;
    u32Eh = (0u != (pstL->u32Transform & 1u)) ? u32Pw : u32Ph;
    pstL->u32W = (2u == u32LMode) ? u32Ew : (uint32)llround((double)u32Ew / pstL->dScale);
    pstL->u32H = (2u == u32LMode) ? u32Eh : (uint32)llround((double)u32Eh / pstL->dScale);
    astRects[u32LmCnt].i32X = pstL->i32X;
    astRects[u32LmCnt].i32Y = pstL->i32Y;
    astRects[u32LmCnt].u32W = pstL->u32W;
    astRects[u32LmCnt].u32H = pstL->u32H;
    astRects[u32LmCnt].bPrimary = pstL->bPrimary;
    u32LmCnt++;
  }
  if (af_lin_disp_pack_rects(astRects, u32LmCnt))
  {
    for (i = 0u; i < u32LmCnt; i++)
    {
      astLms[i].i32X = astRects[i].i32X;
      astLms[i].i32Y = astRects[i].i32Y;
    }
  }
  return u32LmCnt;
}
