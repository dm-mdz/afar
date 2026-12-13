/**
 * @file af_display_geometry.c
 * @brief 布局矩形的磁吸、归一化与连通性判断（纯 C，无显示配置副作用）。
 */
#include "af_display.h"
#include <limits.h>
#include <string.h>

static int32 af__half_div2(dm_in int64 i64D) { return (int32)((i64D >= 0) ? ((i64D + 1) / 2) : (i64D / 2)); }
static int64 af__i64_abs(dm_in int64 i64V) { return (i64V < 0) ? (-i64V) : i64V; }

static int32 af__min_overlap(dm_in uint32 u32A, dm_in uint32 u32B)
{
  uint32 u32M = (u32A < u32B) ? u32A : u32B;
  return (int32)((u32M > (uint32)AF_LAYOUT_MIN_OVERLAP) ? (uint32)AF_LAYOUT_MIN_OVERLAP : u32M);
}

static int32 af__clamp_i32(dm_in int32 i32V, dm_in int32 i32Lo, dm_in int32 i32Hi)
{
  if (i32V < i32Lo) { return i32Lo; }
  return (i32V > i32Hi) ? i32Hi : i32V;
}

static int32 af__snap_axis(dm_in int32 i32Pos, dm_in int32 i32CDim, dm_in int32 i32RPos,
                           dm_in int32 i32RDim)
{
  int32 ai32T[3];
  int32 i32Best = i32Pos;
  int64 i64BestD = (int64)AF_LAYOUT_SNAP_PT + 1;
  uint32 i = 0u;

  ai32T[0] = i32RPos;
  ai32T[1] = i32RPos + af__half_div2((int64)i32RDim - (int64)i32CDim);
  ai32T[2] = i32RPos + i32RDim - i32CDim;
  for (i = 0u; i < 3u; i++)
  {
    int64 i64D = af__i64_abs((int64)i32Pos - (int64)ai32T[i]);
    if (i64D < i64BestD) { i64BestD = i64D; i32Best = ai32T[i]; }
  }
  return (i64BestD <= (int64)AF_LAYOUT_SNAP_PT) ? i32Best : i32Pos;
}

static bool_t af__rects_overlap(dm_in int32 i32Ax, dm_in int32 i32Ay, dm_in uint32 u32Aw,
                                dm_in uint32 u32Ah, dm_in const af_layout_item_st *pstB)
{
  int64 i64Ax2 = (int64)i32Ax + (int64)u32Aw, i64Ay2 = (int64)i32Ay + (int64)u32Ah;
  int64 i64Bx2 = (int64)pstB->i32X + (int64)pstB->u32W, i64By2 = (int64)pstB->i32Y + (int64)pstB->u32H;
  return (((int64)i32Ax < i64Bx2) && ((int64)pstB->i32X < i64Ax2) && ((int64)i32Ay < i64By2) &&
          ((int64)pstB->i32Y < i64Ay2)) ? DM_TRUE : DM_FALSE;
}

static bool_t af__rects_touch(dm_in const af_layout_item_st *pstA, dm_in const af_layout_item_st *pstB)
{
  int64 i64Ax1 = pstA->i32X, i64Ay1 = pstA->i32Y, i64Ax2 = i64Ax1 + (int64)pstA->u32W, i64Ay2 = i64Ay1 + (int64)pstA->u32H;
  int64 i64Bx1 = pstB->i32X, i64By1 = pstB->i32Y, i64Bx2 = i64Bx1 + (int64)pstB->u32W, i64By2 = i64By1 + (int64)pstB->u32H;
  int64 i64OvY = ((i64Ay2 < i64By2) ? i64Ay2 : i64By2) - ((i64Ay1 > i64By1) ? i64Ay1 : i64By1);
  int64 i64OvX = ((i64Ax2 < i64Bx2) ? i64Ax2 : i64Bx2) - ((i64Ax1 > i64Bx1) ? i64Ax1 : i64Bx1);
  if (((i64Ax2 == i64Bx1) || (i64Bx2 == i64Ax1)) && (i64OvY > 0)) { return DM_TRUE; }
  return (((i64Ay2 == i64By1) || (i64By2 == i64Ay1)) && (i64OvX > 0)) ? DM_TRUE : DM_FALSE;
}

static int64 af__rect_gap_sq(dm_in const af_layout_item_st *pstA, dm_in const af_layout_item_st *pstB)
{
  int64 i64Dx = 0, i64Dy = 0;
  if ((int64)pstA->i32X + (int64)pstA->u32W < (int64)pstB->i32X) { i64Dx = (int64)pstB->i32X - ((int64)pstA->i32X + (int64)pstA->u32W); }
  else if ((int64)pstB->i32X + (int64)pstB->u32W < (int64)pstA->i32X) { i64Dx = (int64)pstA->i32X - ((int64)pstB->i32X + (int64)pstB->u32W); }
  if ((int64)pstA->i32Y + (int64)pstA->u32H < (int64)pstB->i32Y) { i64Dy = (int64)pstB->i32Y - ((int64)pstA->i32Y + (int64)pstA->u32H); }
  else if ((int64)pstB->i32Y + (int64)pstB->u32H < (int64)pstA->i32Y) { i64Dy = (int64)pstA->i32Y - ((int64)pstB->i32Y + (int64)pstB->u32H); }
  return (i64Dx * i64Dx) + (i64Dy * i64Dy);
}

static uint32 af__preferred_side(dm_in const af_layout_item_st *pstC, dm_in const af_layout_item_st *pstR)
{
  int64 i64Dx2 = ((2LL * (int64)pstC->i32X) + (int64)pstC->u32W) - ((2LL * (int64)pstR->i32X) + (int64)pstR->u32W);
  int64 i64Dy2 = ((2LL * (int64)pstC->i32Y) + (int64)pstC->u32H) - ((2LL * (int64)pstR->i32Y) + (int64)pstR->u32H);
  if (af__i64_abs(i64Dx2) >= af__i64_abs(i64Dy2)) { return (i64Dx2 >= 0) ? 0u : 1u; }
  return (i64Dy2 >= 0) ? 2u : 3u;
}

static void af__side_candidate(dm_in const af_layout_item_st *pstC, dm_in const af_layout_item_st *pstR,
                               dm_in uint32 u32Side, dm_out int32 *pi32X, dm_out int32 *pi32Y)
{
  int32 i32OvY = af__min_overlap(pstC->u32H, pstR->u32H);
  int32 i32OvX = af__min_overlap(pstC->u32W, pstR->u32W);
  if (u32Side <= 1u)
  {
    int32 i32Y = af__snap_axis(pstC->i32Y, (int32)pstC->u32H, pstR->i32Y, (int32)pstR->u32H);
    *pi32X = (0u == u32Side) ? (pstR->i32X + (int32)pstR->u32W) : (pstR->i32X - (int32)pstC->u32W);
    *pi32Y = af__clamp_i32(i32Y, pstR->i32Y - (int32)pstC->u32H + i32OvY, pstR->i32Y + (int32)pstR->u32H - i32OvY);
  }
  else
  {
    int32 i32X = af__snap_axis(pstC->i32X, (int32)pstC->u32W, pstR->i32X, (int32)pstR->u32W);
    *pi32Y = (2u == u32Side) ? (pstR->i32Y + (int32)pstR->u32H) : (pstR->i32Y - (int32)pstC->u32H);
    *pi32X = af__clamp_i32(i32X, pstR->i32X - (int32)pstC->u32W + i32OvX, pstR->i32X + (int32)pstR->u32W - i32OvX);
  }
}

static bool_t af__hits_any_placed(dm_in const af_layout_item_st *pastItems, dm_in const bool_t *pabPlaced,
                                  dm_in uint32 u32Count, dm_in const af_layout_item_st *pstCand)
{
  uint32 i = 0u;
  for (i = 0u; i < u32Count; i++)
  {
    if (pabPlaced[i] && af__rects_overlap(pstCand->i32X, pstCand->i32Y, pstCand->u32W, pstCand->u32H, &pastItems[i])) { return DM_TRUE; }
  }
  return DM_FALSE;
}

static uint32 af__pick_next_unplaced(dm_in const af_layout_item_st *pastItems,
                                     dm_in const bool_t *pabPlaced, dm_in uint32 u32Count)
{
  uint32 u32Best = u32Count, u = 0u, p = 0u;
  int64 i64BestD = INT64_MAX;
  for (u = 0u; u < u32Count; u++)
  {
    int64 i64MinD = INT64_MAX;
    if (pabPlaced[u]) { continue; }
    for (p = 0u; p < u32Count; p++)
    {
      if (pabPlaced[p])
      {
        int64 i64D = af__rect_gap_sq(&pastItems[u], &pastItems[p]);
        if (i64D < i64MinD) { i64MinD = i64D; }
      }
    }
    if (i64MinD < i64BestD) { i64BestD = i64MinD; u32Best = u; }
  }
  return u32Best;
}

static void af__place_one(dm_io af_layout_item_st *pastItems, dm_in const bool_t *pabPlaced,
                          dm_in uint32 u32Count, dm_in uint32 u32Idx)
{
  af_layout_item_st stOrig = pastItems[u32Idx];
  bool_t bFound = DM_FALSE;
  uint32 u32BestTier = 99u, p = 0u, s = 0u;
  int64 i64BestDist = INT64_MAX;
  int32 i32BestX = stOrig.i32X, i32BestY = stOrig.i32Y;

  for (p = 0u; p < u32Count; p++)
  {
    uint32 u32Pref = 0u;
    if (!pabPlaced[p]) { continue; }
    u32Pref = af__preferred_side(&stOrig, &pastItems[p]);
    for (s = 0u; s < 4u; s++)
    {
      af_layout_item_st stCand = stOrig;
      uint32 u32Tier = (s == u32Pref) ? 0u : 1u;
      int64 i64Dx = 0, i64Dy = 0, i64Dist = 0;
      af__side_candidate(&stOrig, &pastItems[p], s, &stCand.i32X, &stCand.i32Y);
      if (af__hits_any_placed(pastItems, pabPlaced, u32Count, &stCand)) { continue; }
      i64Dx = (int64)stCand.i32X - (int64)stOrig.i32X;
      i64Dy = (int64)stCand.i32Y - (int64)stOrig.i32Y;
      i64Dist = (i64Dx * i64Dx) + (i64Dy * i64Dy);
      if ((!bFound) || (u32Tier < u32BestTier) || ((u32Tier == u32BestTier) && (i64Dist < i64BestDist)))
      {
        bFound = DM_TRUE; u32BestTier = u32Tier; i64BestDist = i64Dist;
        i32BestX = stCand.i32X; i32BestY = stCand.i32Y;
      }
    }
  }
  if (!bFound)
  {
    int32 i32MaxR = INT32_MIN;
    for (p = 0u; p < u32Count; p++)
    {
      if (pabPlaced[p] && ((pastItems[p].i32X + (int32)pastItems[p].u32W) > i32MaxR))
      {
        i32MaxR = pastItems[p].i32X + (int32)pastItems[p].u32W;
        i32BestX = i32MaxR; i32BestY = pastItems[p].i32Y;
      }
    }
  }
  pastItems[u32Idx].i32X = i32BestX;
  pastItems[u32Idx].i32Y = i32BestY;
}

int af_disp_layout_normalize(dm_io af_layout_item_st *pastItems, dm_in uint32 u32Count,
                             dm_in const char *pcAnchorKey)
{
  bool_t abPlaced[AF_LAYOUT_MAX];
  uint32 u32Main = AF_LAYOUT_MAX, u32Anchor = AF_LAYOUT_MAX, i = 0u;
  int32 i32Mx = 0, i32My = 0;

  if ((NULL == pastItems) || (0u == u32Count) || (u32Count > AF_LAYOUT_MAX)) { return DM_INVALID; }
  for (i = 0u; i < u32Count; i++)
  {
    if ((0u == pastItems[i].u32W) || (0u == pastItems[i].u32H)) { return DM_INVALID; }
    if (pastItems[i].bMain && (AF_LAYOUT_MAX == u32Main)) { u32Main = i; }
    else { pastItems[i].bMain = DM_FALSE; }
    if ((NULL != pcAnchorKey) && ('\0' != pcAnchorKey[0]) && (AF_LAYOUT_MAX == u32Anchor) &&
        (0 == strcmp(pastItems[i].acKey, pcAnchorKey))) { u32Anchor = i; }
  }
  if (AF_LAYOUT_MAX == u32Main) { u32Main = 0u; pastItems[0].bMain = DM_TRUE; }
  if (AF_LAYOUT_MAX == u32Anchor) { u32Anchor = u32Main; }
  memset(abPlaced, 0, sizeof(abPlaced));
  abPlaced[u32Anchor] = DM_TRUE;
  for (i = 1u; i < u32Count; i++)
  {
    uint32 u32Next = af__pick_next_unplaced(pastItems, abPlaced, u32Count);
    if (u32Next >= u32Count) { break; }
    af__place_one(pastItems, abPlaced, u32Count, u32Next);
    abPlaced[u32Next] = DM_TRUE;
  }
  i32Mx = pastItems[u32Main].i32X; i32My = pastItems[u32Main].i32Y;
  for (i = 0u; i < u32Count; i++) { pastItems[i].i32X -= i32Mx; pastItems[i].i32Y -= i32My; }
  return DM_SUCCESS;
}

bool_t af_disp_layout_needs_realign(dm_in const af_layout_snap_st *pstSnap)
{
  bool_t abVis[AF_LAYOUT_MAX];
  uint32 au32Q[AF_LAYOUT_MAX];
  uint32 u32Head = 0u, u32Tail = 0u, i = 0u, j = 0u;

  if ((NULL == pstSnap) || (pstSnap->u32Count < 2u) || pstSnap->bMirrored) { return DM_FALSE; }
  for (i = 0u; i < pstSnap->u32Count; i++)
  {
    for (j = i + 1u; j < pstSnap->u32Count; j++)
    {
      if (af__rects_overlap(pstSnap->astItems[i].i32X, pstSnap->astItems[i].i32Y,
                            pstSnap->astItems[i].u32W, pstSnap->astItems[i].u32H, &pstSnap->astItems[j])) { return DM_TRUE; }
    }
  }
  memset(abVis, 0, sizeof(abVis));
  abVis[0] = DM_TRUE; au32Q[u32Tail++] = 0u;
  while (u32Head < u32Tail)
  {
    uint32 u32Cur = au32Q[u32Head++];
    for (i = 0u; i < pstSnap->u32Count; i++)
    {
      if ((!abVis[i]) && af__rects_touch(&pstSnap->astItems[u32Cur], &pstSnap->astItems[i]))
      {
        abVis[i] = DM_TRUE; au32Q[u32Tail++] = i;
      }
    }
  }
  return (u32Tail < pstSnap->u32Count) ? DM_TRUE : DM_FALSE;
}

bool_t af_disp_layout_preserve_exact(dm_io af_layout_item_st *pastItems, dm_in uint32 u32Count)
{
  af_layout_snap_st stCheck;
  uint32 u32Main = AF_LAYOUT_MAX;
  uint32 i = 0u;
  int32 i32Mx = 0;
  int32 i32My = 0;

  if ((NULL == pastItems) || (0u == u32Count) || (u32Count > AF_LAYOUT_MAX))
  {
    return DM_FALSE;
  }
  memset(&stCheck, 0, sizeof(stCheck));
  stCheck.u32Count = u32Count;
  for (i = 0u; i < u32Count; i++)
  {
    if ((0u == pastItems[i].u32W) || (0u == pastItems[i].u32H))
    {
      return DM_FALSE;
    }
    stCheck.astItems[i] = pastItems[i];
    if (stCheck.astItems[i].bMain && (AF_LAYOUT_MAX == u32Main))
    {
      u32Main = i;
    }
    else
    {
      stCheck.astItems[i].bMain = DM_FALSE;
    }
  }
  if (AF_LAYOUT_MAX == u32Main)
  {
    return DM_FALSE;
  }
  i32Mx = stCheck.astItems[u32Main].i32X;
  i32My = stCheck.astItems[u32Main].i32Y;
  for (i = 0u; i < u32Count; i++)
  {
    stCheck.astItems[i].i32X -= i32Mx;
    stCheck.astItems[i].i32Y -= i32My;
  }
  if ((u32Count >= 2u) && af_disp_layout_needs_realign(&stCheck))
  {
    return DM_FALSE;
  }
  memcpy(pastItems, stCheck.astItems, (size_t)u32Count * sizeof(pastItems[0]));
  return DM_TRUE;
}

const char *af_disp_layout_main_key(dm_in const af_layout_snap_st *pstSnap)
{
  uint32 i = 0u;

  if (NULL == pstSnap)
  {
    return "";
  }
  for (i = 0u; (i < pstSnap->u32Count) && (i < AF_LAYOUT_MAX); i++)
  {
    if (pstSnap->astItems[i].bMain)
    {
      return pstSnap->astItems[i].acKey;
    }
  }
  return "";
}

bool_t af_disp_layout_items_match(dm_in const af_layout_snap_st *pstA,
                                  dm_in const af_layout_snap_st *pstB)
{
  uint32 i = 0u;
  uint32 j = 0u;

  if ((NULL == pstA) || (NULL == pstB) || (pstA->u32Count != pstB->u32Count) ||
      (pstA->bMirrored != pstB->bMirrored) || (0 != strcmp(pstA->acComboKey, pstB->acComboKey)))
  {
    return DM_FALSE;
  }
  for (i = 0u; (i < pstA->u32Count) && (i < AF_LAYOUT_MAX); i++)
  {
    bool_t bFound = DM_FALSE;
    for (j = 0u; (j < pstB->u32Count) && (j < AF_LAYOUT_MAX); j++)
    {
      if (0 == strcmp(pstA->astItems[i].acKey, pstB->astItems[j].acKey))
      {
        if ((pstA->astItems[i].bMain != pstB->astItems[j].bMain) ||
            (pstA->astItems[i].i32X != pstB->astItems[j].i32X) ||
            (pstA->astItems[i].i32Y != pstB->astItems[j].i32Y))
        {
          return DM_FALSE;
        }
        bFound = DM_TRUE;
        break;
      }
    }
    if (!bFound)
    {
      return DM_FALSE;
    }
  }
  return DM_TRUE;
}

