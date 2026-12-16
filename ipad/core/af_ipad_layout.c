/**
 ******************************************************************************
 * @file    af_ipad_layout.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端纯 C 双屏布局归一化、32pt 磁吸与四向快摆核心实现。
 *          与 Mac 端 af_disp_layout_normalize() 及前端 arrange.js 共用同一数学口径。
 ******************************************************************************
 */

#include "af_ipad_layout.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef enum af_side
{
  AF_SIDE_RIGHT = 0,
  AF_SIDE_LEFT = 1,
  AF_SIDE_BOTTOM = 2,
  AF_SIDE_TOP = 3
} af_side_t;

typedef struct af_cand
{
  bool    bValid;
  int64_t i64X;
  int64_t i64Y;
  int64_t i64DistSq;
  af_ipad_snap_guide_t stGuide;
} af_cand_t;

static int64_t af_i64_abs(int64_t v)
{
  return (v < 0) ? -v : v;
}

static int64_t af_i64_min(int64_t a, int64_t b)
{
  return (a < b) ? a : b;
}

static int64_t af_i64_clamp(int64_t v, int64_t lo, int64_t hi)
{
  if (v < lo)
  {
    return lo;
  }
  if (v > hi)
  {
    return hi;
  }
  return v;
}

/* 统一 half-up 取整：与 JS Math.round(diff / 2) 对全部正负整数 1:1 等价 */
static int64_t af_half_div2(int64_t i64Diff)
{
  return (i64Diff >= 0) ? ((i64Diff + 1) / 2) : (i64Diff / 2);
}

static bool af_validate_items(const af_ipad_layout_item_t *pastItems, uint32_t u32Count)
{
  uint32_t i = 0u;

  if ((NULL == pastItems) || (0u == u32Count) || (u32Count > AF_IPAD_LAYOUT_MAX))
  {
    return false;
  }
  for (i = 0u; i < u32Count; i++)
  {
    if ((0u == pastItems[i].u32W) || (0u == pastItems[i].u32H))
    {
      return false;
    }
  }
  return true;
}

static uint32_t af_ensure_single_main(af_ipad_layout_item_t *pastItems, uint32_t u32Count)
{
  uint32_t i = 0u;
  uint32_t u32MainIdx = u32Count;

  for (i = 0u; i < u32Count; i++)
  {
    if (pastItems[i].bMain)
    {
      if (u32MainIdx == u32Count)
      {
        u32MainIdx = i;
      }
      else
      {
        pastItems[i].bMain = false;
      }
    }
  }
  if (u32MainIdx == u32Count)
  {
    u32MainIdx = 0u;
    pastItems[0].bMain = true;
  }
  return u32MainIdx;
}

static void af_shift_origin_to_main(af_ipad_layout_item_t *pastItems, uint32_t u32Count,
                                    uint32_t u32MainIdx)
{
  int64_t i64Ox = (int64_t)pastItems[u32MainIdx].i32X;
  int64_t i64Oy = (int64_t)pastItems[u32MainIdx].i32Y;
  uint32_t i = 0u;

  for (i = 0u; i < u32Count; i++)
  {
    pastItems[i].i32X = (int32_t)((int64_t)pastItems[i].i32X - i64Ox);
    pastItems[i].i32Y = (int32_t)((int64_t)pastItems[i].i32Y - i64Oy);
  }
}

static bool af_rects_overlap(int64_t ax, int64_t ay, int64_t aw, int64_t ah,
                             const af_ipad_layout_item_t *pstB)
{
  int64_t bx = (int64_t)pstB->i32X;
  int64_t by = (int64_t)pstB->i32Y;
  int64_t bw = (int64_t)pstB->u32W;
  int64_t bh = (int64_t)pstB->u32H;

  return (ax < (bx + bw)) && ((ax + aw) > bx) && (ay < (by + bh)) && ((ay + ah) > by);
}

static bool af_overlaps_any(int64_t x, int64_t y, int64_t w, int64_t h,
                            const af_ipad_layout_item_t *pastOthers, uint32_t u32Count)
{
  uint32_t i = 0u;

  for (i = 0u; i < u32Count; i++)
  {
    if (af_rects_overlap(x, y, w, h, &pastOthers[i]))
    {
      return true;
    }
  }
  return false;
}

static void af_align_axis(int64_t i64Val, int64_t i64RefPos, int64_t i64RefDim, int64_t i64CurDim,
                          int64_t *pi64Out, bool *pbHasGuide, int32_t *pi32Guide)
{
  int64_t ai64Targets[3];
  int64_t ai64Guides[3];
  int64_t i64BestDiff = (int64_t)AF_IPAD_LAYOUT_SNAP_PT + 1;
  int iBest = -1;
  int i = 0;

  ai64Targets[0] = i64RefPos;
  ai64Guides[0] = i64RefPos;
  ai64Targets[1] = i64RefPos + i64RefDim - i64CurDim;
  ai64Guides[1] = i64RefPos + i64RefDim;
  ai64Targets[2] = i64RefPos + af_half_div2(i64RefDim - i64CurDim);
  ai64Guides[2] = i64RefPos + af_half_div2(i64RefDim);

  for (i = 0; i < 3; i++)
  {
    int64_t d = af_i64_abs(i64Val - ai64Targets[i]);
    if ((d <= (int64_t)AF_IPAD_LAYOUT_SNAP_PT) && (d < i64BestDiff))
    {
      i64BestDiff = d;
      iBest = i;
    }
  }
  if (iBest >= 0)
  {
    *pi64Out = ai64Targets[iBest];
    *pbHasGuide = true;
    *pi32Guide = (int32_t)ai64Guides[iBest];
  }
  else
  {
    *pi64Out = i64Val;
    *pbHasGuide = false;
    *pi32Guide = 0;
  }
}

static af_side_t af_preferred_side(const af_ipad_layout_item_t *pstCur,
                                   const af_ipad_layout_item_t *pstRef)
{
  int64_t i64Dx2 = ((2 * (int64_t)pstCur->i32X) + (int64_t)pstCur->u32W) -
                   ((2 * (int64_t)pstRef->i32X) + (int64_t)pstRef->u32W);
  int64_t i64Dy2 = ((2 * (int64_t)pstCur->i32Y) + (int64_t)pstCur->u32H) -
                   ((2 * (int64_t)pstRef->i32Y) + (int64_t)pstRef->u32H);

  if (af_i64_abs(i64Dx2) >= af_i64_abs(i64Dy2))
  {
    return (i64Dx2 >= 0) ? AF_SIDE_RIGHT : AF_SIDE_LEFT;
  }
  return (i64Dy2 >= 0) ? AF_SIDE_BOTTOM : AF_SIDE_TOP;
}

static void af_consider_cand(af_cand_t *pstBest, int64_t i64X, int64_t i64Y, int64_t i64DistSq,
                             const af_ipad_snap_guide_t *pstGuide)
{
  if ((!pstBest->bValid) || (i64DistSq < pstBest->i64DistSq))
  {
    pstBest->bValid = true;
    pstBest->i64X = i64X;
    pstBest->i64Y = i64Y;
    pstBest->i64DistSq = i64DistSq;
    pstBest->stGuide = *pstGuide;
  }
}

static void af_build_side_cand(af_side_t eSide, const af_ipad_layout_item_t *pstCur,
                               const af_ipad_layout_item_t *pstRef, int64_t xAl, bool bGX, int32_t iGX,
                               int64_t yAl, bool bGY, int32_t iGY, int64_t *pi64X, int64_t *pi64Y,
                               af_ipad_snap_guide_t *pstG)
{
  int64_t cw = (int64_t)pstCur->u32W;
  int64_t ch = (int64_t)pstCur->u32H;
  int64_t rx = (int64_t)pstRef->i32X;
  int64_t ry = (int64_t)pstRef->i32Y;
  int64_t rw = (int64_t)pstRef->u32W;
  int64_t rh = (int64_t)pstRef->u32H;

  memset(pstG, 0, sizeof(*pstG));
  if (AF_SIDE_RIGHT == eSide)
  {
    *pi64X = rx + rw;
    *pi64Y = yAl;
    pstG->bHasGuideX = true;
    pstG->i32GuideX = (int32_t)(*pi64X);
    pstG->bHasGuideY = bGY;
    pstG->i32GuideY = iGY;
  }
  else if (AF_SIDE_LEFT == eSide)
  {
    *pi64X = rx - cw;
    *pi64Y = yAl;
    pstG->bHasGuideX = true;
    pstG->i32GuideX = (int32_t)rx;
    pstG->bHasGuideY = bGY;
    pstG->i32GuideY = iGY;
  }
  else if (AF_SIDE_BOTTOM == eSide)
  {
    *pi64X = xAl;
    *pi64Y = ry + rh;
    pstG->bHasGuideX = bGX;
    pstG->i32GuideX = iGX;
    pstG->bHasGuideY = true;
    pstG->i32GuideY = (int32_t)(*pi64Y);
  }
  else
  {
    *pi64X = xAl;
    *pi64Y = ry - ch;
    pstG->bHasGuideX = bGX;
    pstG->i32GuideX = iGX;
    pstG->bHasGuideY = true;
    pstG->i32GuideY = (int32_t)ry;
  }
}

static void af_eval_ref_sides(const af_ipad_layout_item_t *pstCur,
                              const af_ipad_layout_item_t *pstRef,
                              const af_ipad_layout_item_t *pastOthers, uint32_t u32OtherCnt,
                              af_cand_t *pstBestPref, af_cand_t *pstBestAny)
{
  int64_t cw = (int64_t)pstCur->u32W;
  int64_t ch = (int64_t)pstCur->u32H;
  int64_t rx = (int64_t)pstRef->i32X;
  int64_t ry = (int64_t)pstRef->i32Y;
  int64_t rw = (int64_t)pstRef->u32W;
  int64_t rh = (int64_t)pstRef->u32H;
  int64_t ovY = af_i64_min((int64_t)AF_IPAD_LAYOUT_MIN_OVERLAP, af_i64_min(ch, rh));
  int64_t ovX = af_i64_min((int64_t)AF_IPAD_LAYOUT_MIN_OVERLAP, af_i64_min(cw, rw));
  int64_t yAl = 0;
  int64_t xAl = 0;
  bool bGY = false;
  bool bGX = false;
  int32_t iGY = 0;
  int32_t iGX = 0;
  af_side_t ePref = af_preferred_side(pstCur, pstRef);
  int iSide = 0;

  af_align_axis(af_i64_clamp((int64_t)pstCur->i32Y, ry - ch + ovY, ry + rh - ovY),
                ry, rh, ch, &yAl, &bGY, &iGY);
  af_align_axis(af_i64_clamp((int64_t)pstCur->i32X, rx - cw + ovX, rx + rw - ovX),
                rx, rw, cw, &xAl, &bGX, &iGX);

  for (iSide = 0; iSide < 4; iSide++)
  {
    int64_t cx = 0;
    int64_t cy = 0;
    int64_t dx = 0;
    int64_t dy = 0;
    af_ipad_snap_guide_t stG;

    af_build_side_cand((af_side_t)iSide, pstCur, pstRef, xAl, bGX, iGX, yAl, bGY, iGY,
                       &cx, &cy, &stG);
    if (af_overlaps_any(cx, cy, cw, ch, pastOthers, u32OtherCnt))
    {
      continue;
    }
    dx = cx - (int64_t)pstCur->i32X;
    dy = cy - (int64_t)pstCur->i32Y;
    af_consider_cand(pstBestAny, cx, cy, (dx * dx) + (dy * dy), &stG);
    if ((af_side_t)iSide == ePref)
    {
      af_consider_cand(pstBestPref, cx, cy, (dx * dx) + (dy * dy), &stG);
    }
  }
}

static void af_snap_one_to_set(const af_ipad_layout_item_t *pstCur,
                               const af_ipad_layout_item_t *pastOthers, uint32_t u32OtherCnt,
                               int32_t *pi32OutX, int32_t *pi32OutY,
                               af_ipad_snap_guide_t *pstGuide)
{
  af_cand_t stPref = {false, 0, 0, 0, {false, 0, false, 0}};
  af_cand_t stAny = {false, 0, 0, 0, {false, 0, false, 0}};
  uint32_t i = 0u;
  int64_t i64MaxR = 0;

  for (i = 0u; i < u32OtherCnt; i++)
  {
    af_eval_ref_sides(pstCur, &pastOthers[i], pastOthers, u32OtherCnt, &stPref, &stAny);
  }
  if (stPref.bValid)
  {
    *pi32OutX = (int32_t)stPref.i64X;
    *pi32OutY = (int32_t)stPref.i64Y;
    if (NULL != pstGuide)
    {
      *pstGuide = stPref.stGuide;
    }
    return;
  }
  if (stAny.bValid)
  {
    *pi32OutX = (int32_t)stAny.i64X;
    *pi32OutY = (int32_t)stAny.i64Y;
    if (NULL != pstGuide)
    {
      *pstGuide = stAny.stGuide;
    }
    return;
  }
  i64MaxR = (int64_t)pastOthers[0].i32X + (int64_t)pastOthers[0].u32W;
  for (i = 1u; i < u32OtherCnt; i++)
  {
    int64_t r = (int64_t)pastOthers[i].i32X + (int64_t)pastOthers[i].u32W;
    if (r > i64MaxR)
    {
      i64MaxR = r;
    }
  }
  *pi32OutX = (int32_t)i64MaxR;
  *pi32OutY = 0;
  if (NULL != pstGuide)
  {
    pstGuide->bHasGuideX = true;
    pstGuide->i32GuideX = (int32_t)i64MaxR;
    pstGuide->bHasGuideY = false;
    pstGuide->i32GuideY = 0;
  }
}

static void af_dist_to_placed(const af_ipad_layout_item_t *pstItem,
                              const af_ipad_layout_item_t *pastPlaced, uint32_t u32PlacedCnt,
                              int64_t *pi64GapSqOut, int64_t *pi64CenterSqOut)
{
  int64_t i64MinGap = INT64_MAX;
  int64_t i64MinCtr = INT64_MAX;
  uint32_t i = 0u;

  for (i = 0u; i < u32PlacedCnt; i++)
  {
    int64_t ax0 = (int64_t)pstItem->i32X;
    int64_t ax1 = ax0 + (int64_t)pstItem->u32W;
    int64_t ay0 = (int64_t)pstItem->i32Y;
    int64_t ay1 = ay0 + (int64_t)pstItem->u32H;
    int64_t bx0 = (int64_t)pastPlaced[i].i32X;
    int64_t bx1 = bx0 + (int64_t)pastPlaced[i].u32W;
    int64_t by0 = (int64_t)pastPlaced[i].i32Y;
    int64_t by1 = by0 + (int64_t)pastPlaced[i].u32H;
    int64_t gx = (ax1 < bx0) ? (bx0 - ax1) : ((bx1 < ax0) ? (ax0 - bx1) : 0);
    int64_t gy = (ay1 < by0) ? (by0 - ay1) : ((by1 < ay0) ? (ay0 - by1) : 0);
    int64_t gapSq = (gx * gx) + (gy * gy);
    int64_t dx2 = (ax0 + ax1) - (bx0 + bx1);
    int64_t dy2 = (ay0 + ay1) - (by0 + by1);
    int64_t ctrSq = (dx2 * dx2) + (dy2 * dy2);

    if ((gapSq < i64MinGap) || ((gapSq == i64MinGap) && (ctrSq < i64MinCtr)))
    {
      i64MinGap = gapSq;
      i64MinCtr = ctrSq;
    }
  }
  *pi64GapSqOut = i64MinGap;
  *pi64CenterSqOut = i64MinCtr;
}

static void af_bfs_pack(af_ipad_layout_item_t *pastItems, uint32_t u32Count, uint32_t u32AnchorIdx)
{
  bool abPlaced[AF_IPAD_LAYOUT_MAX] = {false};
  af_ipad_layout_item_t astPlaced[AF_IPAD_LAYOUT_MAX];
  uint32_t u32PlacedCnt = 0u;

  abPlaced[u32AnchorIdx] = true;
  astPlaced[u32PlacedCnt++] = pastItems[u32AnchorIdx];

  while (u32PlacedCnt < u32Count)
  {
    uint32_t i = 0u;
    uint32_t u32Best = u32Count;
    int64_t i64BestGap = INT64_MAX;
    int64_t i64BestCtr = INT64_MAX;
    int32_t i32Nx = 0;
    int32_t i32Ny = 0;

    for (i = 0u; i < u32Count; i++)
    {
      int64_t gapSq = 0;
      int64_t ctrSq = 0;

      if (abPlaced[i])
      {
        continue;
      }
      af_dist_to_placed(&pastItems[i], astPlaced, u32PlacedCnt, &gapSq, &ctrSq);
      if ((u32Best == u32Count) || (gapSq < i64BestGap) ||
          ((gapSq == i64BestGap) && (ctrSq < i64BestCtr)))
      {
        u32Best = i;
        i64BestGap = gapSq;
        i64BestCtr = ctrSq;
      }
    }
    af_snap_one_to_set(&pastItems[u32Best], astPlaced, u32PlacedCnt, &i32Nx, &i32Ny, NULL);
    pastItems[u32Best].i32X = i32Nx;
    pastItems[u32Best].i32Y = i32Ny;
    abPlaced[u32Best] = true;
    astPlaced[u32PlacedCnt++] = pastItems[u32Best];
  }
}

int af_ipad_layout_normalize(af_ipad_layout_item_t *pastItems, uint32_t u32Count,
                             const char *pcAnchorKey)
{
  uint32_t u32MainIdx = 0u;
  uint32_t u32AnchorIdx = 0u;
  uint32_t i = 0u;

  if (!af_validate_items(pastItems, u32Count))
  {
    return -1;
  }
  u32MainIdx = af_ensure_single_main(pastItems, u32Count);
  if (1u == u32Count)
  {
    pastItems[0].i32X = 0;
    pastItems[0].i32Y = 0;
    return 0;
  }
  u32AnchorIdx = u32MainIdx;
  if ((NULL != pcAnchorKey) && ('\0' != pcAnchorKey[0]))
  {
    for (i = 0u; i < u32Count; i++)
    {
      if (0 == strcmp(pastItems[i].acKey, pcAnchorKey))
      {
        u32AnchorIdx = i;
        break;
      }
    }
  }
  af_bfs_pack(pastItems, u32Count, u32AnchorIdx);
  af_shift_origin_to_main(pastItems, u32Count, u32MainIdx);
  return 0;
}

int af_ipad_layout_snap(af_ipad_layout_item_t *pastItems, uint32_t u32Count, uint32_t u32DragIdx,
                        af_ipad_snap_guide_t *pstGuide)
{
  af_ipad_layout_item_t astOthers[AF_IPAD_LAYOUT_MAX];
  uint32_t u32OtherCnt = 0u;
  uint32_t i = 0u;
  int32_t i32Nx = 0;
  int32_t i32Ny = 0;

  if ((!af_validate_items(pastItems, u32Count)) || (u32DragIdx >= u32Count))
  {
    return -1;
  }
  if (NULL != pstGuide)
  {
    memset(pstGuide, 0, sizeof(*pstGuide));
  }
  if (1u == u32Count)
  {
    return 0;
  }
  for (i = 0u; i < u32Count; i++)
  {
    if (i != u32DragIdx)
    {
      astOthers[u32OtherCnt++] = pastItems[i];
    }
  }
  af_snap_one_to_set(&pastItems[u32DragIdx], astOthers, u32OtherCnt, &i32Nx, &i32Ny, pstGuide);
  pastItems[u32DragIdx].i32X = i32Nx;
  pastItems[u32DragIdx].i32Y = i32Ny;
  return 0;
}

static void af_place_target_side(af_ipad_layout_item_t *pstTarget,
                                 const af_ipad_layout_item_t *pastOthers, uint32_t u32OtherCnt,
                                 const char *pcSide)
{
  int64_t minX = (int64_t)pastOthers[0].i32X;
  int64_t minY = (int64_t)pastOthers[0].i32Y;
  int64_t maxX = minX + (int64_t)pastOthers[0].u32W;
  int64_t maxY = minY + (int64_t)pastOthers[0].u32H;
  uint32_t i = 0u;

  for (i = 1u; i < u32OtherCnt; i++)
  {
    int64_t x0 = (int64_t)pastOthers[i].i32X;
    int64_t y0 = (int64_t)pastOthers[i].i32Y;
    int64_t x1 = x0 + (int64_t)pastOthers[i].u32W;
    int64_t y1 = y0 + (int64_t)pastOthers[i].u32H;
    if (x0 < minX) { minX = x0; }
    if (y0 < minY) { minY = y0; }
    if (x1 > maxX) { maxX = x1; }
    if (y1 > maxY) { maxY = y1; }
  }
  if (0 == strcmp(pcSide, "left"))
  {
    pstTarget->i32X = (int32_t)(minX - (int64_t)pstTarget->u32W);
    pstTarget->i32Y = (int32_t)af_half_div2(minY + maxY - (int64_t)pstTarget->u32H);
  }
  else if (0 == strcmp(pcSide, "right"))
  {
    pstTarget->i32X = (int32_t)maxX;
    pstTarget->i32Y = (int32_t)af_half_div2(minY + maxY - (int64_t)pstTarget->u32H);
  }
  else if (0 == strcmp(pcSide, "top"))
  {
    pstTarget->i32X = (int32_t)af_half_div2(minX + maxX - (int64_t)pstTarget->u32W);
    pstTarget->i32Y = (int32_t)(minY - (int64_t)pstTarget->u32H);
  }
  else
  {
    pstTarget->i32X = (int32_t)af_half_div2(minX + maxX - (int64_t)pstTarget->u32W);
    pstTarget->i32Y = (int32_t)maxY;
  }
}

int af_ipad_layout_quick_place(af_ipad_layout_item_t *pastItems, uint32_t u32Count,
                               uint32_t u32TargetIdx, const char *pcSide)
{
  af_ipad_layout_item_t astOthers[AF_IPAD_LAYOUT_MAX];
  uint32_t au32OtherMap[AF_IPAD_LAYOUT_MAX];
  uint32_t u32OtherCnt = 0u;
  uint32_t u32MainIdx = 0u;
  uint32_t i = 0u;
  int32_t i32Nx = 0;
  int32_t i32Ny = 0;

  if ((!af_validate_items(pastItems, u32Count)) || (u32TargetIdx >= u32Count) || (NULL == pcSide))
  {
    return -1;
  }
  if ((0 != strcmp(pcSide, "left")) && (0 != strcmp(pcSide, "right")) &&
      (0 != strcmp(pcSide, "top")) && (0 != strcmp(pcSide, "bottom")))
  {
    return -1;
  }
  u32MainIdx = af_ensure_single_main(pastItems, u32Count);
  if (1u == u32Count)
  {
    pastItems[0].i32X = 0;
    pastItems[0].i32Y = 0;
    return 0;
  }
  for (i = 0u; i < u32Count; i++)
  {
    if (i != u32TargetIdx)
    {
      astOthers[u32OtherCnt] = pastItems[i];
      au32OtherMap[u32OtherCnt] = i;
      u32OtherCnt++;
    }
  }
  if (u32OtherCnt > 1u)
  {
    uint32_t u32OtherAnchor = 0u;
    for (i = 0u; i < u32OtherCnt; i++)
    {
      if (astOthers[i].bMain)
      {
        u32OtherAnchor = i;
        break;
      }
    }
    af_bfs_pack(astOthers, u32OtherCnt, u32OtherAnchor);
  }
  af_place_target_side(&pastItems[u32TargetIdx], astOthers, u32OtherCnt, pcSide);
  af_snap_one_to_set(&pastItems[u32TargetIdx], astOthers, u32OtherCnt, &i32Nx, &i32Ny, NULL);
  pastItems[u32TargetIdx].i32X = i32Nx;
  pastItems[u32TargetIdx].i32Y = i32Ny;
  for (i = 0u; i < u32OtherCnt; i++)
  {
    pastItems[au32OtherMap[i]] = astOthers[i];
  }
  af_shift_origin_to_main(pastItems, u32Count, u32MainIdx);
  return 0;
}
