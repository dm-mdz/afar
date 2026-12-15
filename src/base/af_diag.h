/**
 ******************************************************************************
 * @file    af_diag.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   全仓共享 DFX 诊断基础原语（L1 无锁原子计数、L2 CAS 限流、L3 自动超时追踪）。
 ******************************************************************************
 */
#ifndef AF_DIAG_H
#define AF_DIAG_H

#include <dm.h>
#include <stdatomic.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define AF_DIAG_WARN_WIN_NS      2000000000ULL /* 常规异常告警限流窗（2 秒） */
#define AF_DIAG_SLOW_WARN_WIN_NS 5000000000ULL /* 低频/降级告警限流窗（5 秒） */
#define AF_DIAG_L3_MAX_SEC       300u          /* L3 动态追踪自动关闭硬上限（秒） */

static inline void af_diag_inc(dm_io _Atomic uint64 *pu64Cnt)
{
  if (NULL != pu64Cnt)
  {
    (void)atomic_fetch_add_explicit(pu64Cnt, 1ULL, memory_order_relaxed);
  }
}

static inline uint64 af_diag_load(dm_in const _Atomic uint64 *pu64Cnt)
{
  if (NULL == pu64Cnt)
  {
    return 0ULL;
  }
  return atomic_load_explicit(pu64Cnt, memory_order_relaxed);
}

static inline bool_t af_diag_warn_allow(dm_io _Atomic uint64 *pu64LastNs, dm_in uint64 u64WinNs)
{
  uint64 u64Now = 0ULL;
  uint64 u64Prev = 0ULL;

  if (NULL == pu64LastNs)
  {
    return DM_FALSE;
  }
  u64Now = dm_hrtime();
  u64Prev = atomic_load_explicit(pu64LastNs, memory_order_relaxed);
  if ((0ULL != u64Prev) && (u64Now >= u64Prev) && ((u64Now - u64Prev) < u64WinNs))
  {
    return DM_FALSE;
  }
  u64Now = (0ULL == u64Now) ? 1ULL : u64Now;
  return atomic_compare_exchange_strong_explicit(pu64LastNs, &u64Prev, u64Now,
                                                 memory_order_relaxed, memory_order_relaxed)
             ? DM_TRUE
             : DM_FALSE;
}

static inline void af_diag_l3_arm(dm_io _Atomic uint64 *pu64UntilNs, dm_in uint32 u32Sec)
{
  uint64 u64Until = 0ULL;

  if (NULL == pu64UntilNs)
  {
    return;
  }
  if (0u == u32Sec)
  {
    atomic_store_explicit(pu64UntilNs, 0ULL, memory_order_relaxed);
    return;
  }
  if (u32Sec > AF_DIAG_L3_MAX_SEC)
  {
    u32Sec = AF_DIAG_L3_MAX_SEC;
  }
  u64Until = dm_hrtime() + ((uint64)u32Sec * 1000000000ULL);
  atomic_store_explicit(pu64UntilNs, (0ULL == u64Until) ? 1ULL : u64Until, memory_order_relaxed);
}

static inline bool_t af_diag_l3_enabled(dm_in const _Atomic uint64 *pu64UntilNs)
{
  uint64 u64Until = af_diag_load(pu64UntilNs);

  if (0ULL == u64Until)
  {
    return DM_FALSE;
  }
  return (dm_hrtime() < u64Until) ? DM_TRUE : DM_FALSE;
}

#ifdef __cplusplus
}
#endif

#endif /* AF_DIAG_H */
