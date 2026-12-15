/**
 ******************************************************************************
 * @file    af_stream_br.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   视频推流动态码率阶梯与自适应调控（60/120fps 与 4:2:0/4:4:4 组合上限）。
 ******************************************************************************
 */

#ifdef __cplusplus
extern "C"
{
#endif

#include "stream/af_stream_int.h"

#include <string.h>

void af__tx_br_fill_ladder(dm_in uint16 u16EffFps, dm_in bool_t bChroma444,
                           dm_out uint32 au32Out[AF_STREAM_BR_LADDER_LEN])
{
  bool_t bHighFps = (u16EffFps > 60u) ? DM_TRUE : DM_FALSE;

  if (NULL == au32Out)
  {
    return;
  }
  if (bHighFps && bChroma444)
  {
    au32Out[0] = AF_STREAM_BR_120_444_BPS;
    au32Out[1] = 20000000u;
    au32Out[2] = 14000000u;
    au32Out[3] = 8000000u;
  }
  else if (bHighFps || bChroma444)
  {
    au32Out[0] = AF_STREAM_BR_120_420_BPS;
    au32Out[1] = 14000000u;
    au32Out[2] = 10000000u;
    au32Out[3] = 6000000u;
  }
  else
  {
    au32Out[0] = AF_STREAM_BR_60_420_BPS;
    au32Out[1] = 8000000u;
    au32Out[2] = 6000000u;
    au32Out[3] = AF_STREAM_BR_MIN_BPS;
  }
}

bool_t af__tx_br_is_link_local(dm_in const dm_sockaddr_st *pstAddr)
{
  static const uint8 kV4Map[10] = {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};

  if (NULL == pstAddr)
  {
    return DM_FALSE;
  }
  if (DM_AF_IPV4 == pstAddr->eFamily)
  {
    return ((169u == pstAddr->au8Addr[0]) && (254u == pstAddr->au8Addr[1])) ? DM_TRUE : DM_FALSE;
  }
  if (DM_AF_IPV6 == pstAddr->eFamily)
  {
    if ((0xFEu == pstAddr->au8Addr[0]) && (0x80u == (pstAddr->au8Addr[1] & 0xC0u)))
    {
      return DM_TRUE;
    }
    if ((0 == memcmp(pstAddr->au8Addr, kV4Map, sizeof(kV4Map))) &&
        (0xFFu == pstAddr->au8Addr[10]) && (0xFFu == pstAddr->au8Addr[11]) &&
        (169u == pstAddr->au8Addr[12]) && (254u == pstAddr->au8Addr[13]))
    {
      return DM_TRUE;
    }
  }
  return DM_FALSE;
}

uint32 af__tx_br_boost_wired_bps(dm_in uint32 u32BaseBps)
{
  uint64 u64Boost = ((uint64)u32BaseBps * 140ULL) / 100ULL;

  if (u64Boost > (uint64)AF_STREAM_BR_ABS_MAX_BPS)
  {
    return AF_STREAM_BR_ABS_MAX_BPS;
  }
  return (uint32)u64Boost;
}

void af__tx_br_init(dm_in uint16 u16EffFps, dm_in bool_t bChroma444)
{
  g_stAfTx.u16BrEffFps = u16EffFps;
  g_stAfTx.bBrChroma444 = bChroma444;
  g_stAfTx.bBrWiredPeer = DM_FALSE;
  af__tx_br_fill_ladder(u16EffFps, bChroma444, g_stAfTx.au32BrLadder);
  g_stAfTx.u32CurBitrateBps = g_stAfTx.au32BrLadder[0];
  g_stAfTx.u64BrLastEvalNs = 0u;
  g_stAfTx.u64BrSteadyStartNs = 0u;
  g_stAfTx.u64BrLastDropSnap = 0u;
}

void af__tx_br_set_profile(dm_in uint16 u16EffFps, dm_in bool_t bChroma444)
{
  if (NULL == g_stAfTx.pstMtx)
  {
    return;
  }
  dm_mutex_lock(g_stAfTx.pstMtx);
  g_stAfTx.u16BrEffFps = u16EffFps;
  g_stAfTx.bBrChroma444 = bChroma444;
  af__tx_br_fill_ladder(u16EffFps, bChroma444, g_stAfTx.au32BrLadder);
  if (g_stAfTx.bBrWiredPeer)
  {
    g_stAfTx.au32BrLadder[0] = af__tx_br_boost_wired_bps(g_stAfTx.au32BrLadder[0]);
  }
  g_stAfTx.u32CurBitrateBps = g_stAfTx.au32BrLadder[0];
  dm_mutex_unlock(g_stAfTx.pstMtx);
}

void af__tx_br_reset_on_auth(void)
{
  dm_mutex_st *pstMtx = g_stAfTx.pstMtx;
  uint32 u32PrevBps = AF_STREAM_BR_DEFAULT_BPS;
  uint32 u32MaxBps = AF_STREAM_BR_DEFAULT_BPS;
  uint16 u16Fps = 60u;
  bool_t b444 = DM_FALSE;
  bool_t bWired = af__tx_br_is_link_local(&g_stAfTx.stPeerAddr);

  if (NULL != pstMtx)
  {
    dm_mutex_lock(pstMtx);
  }
  u16Fps = g_stAfTx.u16BrEffFps;
  b444 = g_stAfTx.bBrChroma444;
  af__tx_br_fill_ladder(u16Fps, b444, g_stAfTx.au32BrLadder);
  if (bWired)
  {
    g_stAfTx.au32BrLadder[0] = af__tx_br_boost_wired_bps(g_stAfTx.au32BrLadder[0]);
  }
  g_stAfTx.bBrWiredPeer = bWired;
  u32PrevBps = g_stAfTx.u32CurBitrateBps;
  u32MaxBps = (0u != g_stAfTx.au32BrLadder[0]) ? g_stAfTx.au32BrLadder[0] : AF_STREAM_BR_DEFAULT_BPS;
  g_stAfTx.u32CurBitrateBps = u32MaxBps;
  g_stAfTx.u64BrLastEvalNs = 0u;
  g_stAfTx.u64BrSteadyStartNs = 0u;
  g_stAfTx.u64BrLastDropSnap = atomic_load(&g_stAfTx.u64DroppedPCnt);
  if (NULL != pstMtx)
  {
    dm_mutex_unlock(pstMtx);
  }
  if (bWired)
  {
    DM_LOG_INFO("af_stream_br wired link-local boost (fps=%u 444=%d ceiling=%u)",
                (unsigned)u16Fps, (int)b444, u32MaxBps);
  }
  if ((u32PrevBps != u32MaxBps) || (u32MaxBps != AF_STREAM_BR_DEFAULT_BPS))
  {
    af__tx_post_core(AF_ST_EV_SET_BITRATE, (int)u32MaxBps);
  }
}

static uint32 af__tx_br_next_down(dm_in uint32 u32Cur,
                                  dm_in const uint32 au32Ladder[AF_STREAM_BR_LADDER_LEN])
{
  uint32 i = 0u;

  for (i = 1u; i < AF_STREAM_BR_LADDER_LEN; i++)
  {
    if ((0u != au32Ladder[i]) && (u32Cur > au32Ladder[i]))
    {
      return au32Ladder[i];
    }
  }
  return (0u != au32Ladder[AF_STREAM_BR_LADDER_LEN - 1u])
             ? au32Ladder[AF_STREAM_BR_LADDER_LEN - 1u]
             : AF_STREAM_BR_MIN_BPS;
}

bool_t af__tx_br_eval_at(dm_in uint32 u32LossPermille, dm_in uint64 u64NowNs,
                         dm_in uint64 u64DropNow, dm_out uint32 *pu32Next)
{
  uint64 u64DropDelta = (u64DropNow >= g_stAfTx.u64BrLastDropSnap)
                            ? (u64DropNow - g_stAfTx.u64BrLastDropSnap)
                            : 0u;
  uint32 u32MaxBps = (0u != g_stAfTx.au32BrLadder[0]) ? g_stAfTx.au32BrLadder[0]
                                                      : AF_STREAM_BR_DEFAULT_BPS;
  uint32 u32StepUp = (u32MaxBps > AF_STREAM_BR_DEFAULT_BPS) ? (AF_STREAM_BR_STEP_UP_BPS * 2u)
                                                            : AF_STREAM_BR_STEP_UP_BPS;
  uint32 u32Next = g_stAfTx.u32CurBitrateBps;

  if (NULL == pu32Next)
  {
    return DM_FALSE;
  }
  if ((u64DropDelta >= AF_STREAM_BR_DROP_DOWN_MIN) ||
      (u32LossPermille >= AF_STREAM_BR_LOSS_DOWN_PM))
  {
    g_stAfTx.u64BrSteadyStartNs = 0u;
    if ((0u == g_stAfTx.u64BrLastEvalNs) ||
        ((u64NowNs >= g_stAfTx.u64BrLastEvalNs) &&
         ((u64NowNs - g_stAfTx.u64BrLastEvalNs) >= AF_STREAM_BR_EVAL_NS)))
    {
      g_stAfTx.u64BrLastEvalNs = u64NowNs;
      g_stAfTx.u64BrLastDropSnap = u64DropNow;
      u32Next = af__tx_br_next_down(g_stAfTx.u32CurBitrateBps, g_stAfTx.au32BrLadder);
      if (u32Next != g_stAfTx.u32CurBitrateBps)
      {
        g_stAfTx.u32CurBitrateBps = u32Next;
        *pu32Next = u32Next;
        return DM_TRUE;
      }
    }
    return DM_FALSE;
  }
  if (0u != u32LossPermille)
  {
    g_stAfTx.u64BrSteadyStartNs = 0u;
    return DM_FALSE;
  }
  if (0u == g_stAfTx.u64BrSteadyStartNs)
  {
    g_stAfTx.u64BrSteadyStartNs = u64NowNs;
    return DM_FALSE;
  }
  if ((u64NowNs >= g_stAfTx.u64BrSteadyStartNs) &&
      ((u64NowNs - g_stAfTx.u64BrSteadyStartNs) >= AF_STREAM_BR_STEADY_NS) &&
      (g_stAfTx.u32CurBitrateBps < u32MaxBps))
  {
    u32Next = g_stAfTx.u32CurBitrateBps + u32StepUp;
    u32Next = (u32Next > u32MaxBps) ? u32MaxBps : u32Next;
    g_stAfTx.u32CurBitrateBps = u32Next;
    g_stAfTx.u64BrSteadyStartNs = u64NowNs;
    g_stAfTx.u64BrLastEvalNs = u64NowNs;
    *pu32Next = u32Next;
    return DM_TRUE;
  }
  return DM_FALSE;
}

void af__tx_br_eval(dm_in uint32 u32LossPermille)
{
  dm_mutex_st *pstMtx = g_stAfTx.pstMtx;
  uint64 u64NowNs = dm_hrtime();
  uint64 u64DropNow = atomic_load(&g_stAfTx.u64DroppedPCnt);
  uint32 u32Prev = 0u;
  uint32 u32Next = 0u;
  bool_t bPost = DM_FALSE;

  if (NULL != pstMtx)
  {
    dm_mutex_lock(pstMtx);
  }
  u32Prev = g_stAfTx.u32CurBitrateBps;
  bPost = af__tx_br_eval_at(u32LossPermille, u64NowNs, u64DropNow, &u32Next);
  if (NULL != pstMtx)
  {
    dm_mutex_unlock(pstMtx);
  }
  if (bPost)
  {
    if (af_diag_warn_allow(&g_stAfTx.u64BrWarnNs, AF_DIAG_WARN_WIN_NS))
    {
      DM_LOG_INFO("af_stream_br %s (%u -> %u bps loss_pm=%u)",
                  (u32Next < u32Prev) ? "down" : "up", (unsigned)u32Prev, (unsigned)u32Next,
                  (unsigned)u32LossPermille);
    }
    af__tx_post_core(AF_ST_EV_SET_BITRATE, (int)u32Next);
  }
}

#ifdef __cplusplus
}
#endif
