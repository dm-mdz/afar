/**
 ******************************************************************************
 * @file    diag.c
 * @brief   dm 无锁 DFX 诊断基础原语实现（L1 原子计数、L2 CAS 限流、L3 自动过期追踪）。
 ******************************************************************************
 */

#include <dm/diag.h>
#include <dm.h>

#include <stdint.h>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

#define DM__DIAG_NS_PER_SEC 1000000000ULL

static bool_t dm__diag_cas(dm_io dm_diag_u64_st *pstSlot, dm_in uint64 u64Expected,
                           dm_in uint64 u64Desired)
{
#if defined(_MSC_VER)
  __int64 i64Prev = _InterlockedCompareExchange64((volatile __int64 *)(void *)&pstSlot->u64Val,
                                                  (__int64)u64Desired, (__int64)u64Expected);
  return ((__int64)u64Expected == i64Prev) ? DM_TRUE : DM_FALSE;
#else
  uint64 u64Exp = u64Expected;
  return __atomic_compare_exchange_n(&pstSlot->u64Val, &u64Exp, u64Desired, 0, __ATOMIC_RELAXED,
                                     __ATOMIC_RELAXED)
             ? DM_TRUE
             : DM_FALSE;
#endif
}

void dm_diag_add(dm_io dm_diag_u64_st *pstCnt, dm_in uint64 u64Delta)
{
  if (NULL == pstCnt)
  {
    return;
  }
#if defined(_MSC_VER)
#if defined(_M_X64) || defined(_M_ARM64)
  (void)_InterlockedExchangeAdd64((volatile __int64 *)(void *)&pstCnt->u64Val, (__int64)u64Delta);
#else
  for (;;)
  {
    uint64 u64Old = dm_diag_load(pstCnt);
    if (DM_TRUE == dm__diag_cas(pstCnt, u64Old, u64Old + u64Delta))
    {
      break;
    }
  }
#endif
#else
  (void)__atomic_fetch_add(&pstCnt->u64Val, u64Delta, __ATOMIC_RELAXED);
#endif
  return;
}

void dm_diag_inc(dm_io dm_diag_u64_st *pstCnt)
{
  dm_diag_add(pstCnt, 1ULL);
  return;
}

uint64 dm_diag_load(dm_in const dm_diag_u64_st *pstCnt)
{
  if (NULL == pstCnt)
  {
    return 0ULL;
  }
#if defined(_MSC_VER)
#if defined(_M_X64) || defined(_M_ARM64)
  return (uint64)__iso_volatile_load64((const volatile __int64 *)(const void *)&pstCnt->u64Val);
#else
  return (uint64)_InterlockedCompareExchange64((volatile __int64 *)(uintptr_t)&pstCnt->u64Val, 0,
                                               0);
#endif
#else
  return __atomic_load_n(&pstCnt->u64Val, __ATOMIC_RELAXED);
#endif
}

void dm_diag_store(dm_io dm_diag_u64_st *pstCnt, dm_in uint64 u64Val)
{
  if (NULL == pstCnt)
  {
    return;
  }
#if defined(_MSC_VER)
#if defined(_M_X64) || defined(_M_ARM64)
  (void)_InterlockedExchange64((volatile __int64 *)(void *)&pstCnt->u64Val, (__int64)u64Val);
#else
  for (;;)
  {
    uint64 u64Old = dm_diag_load(pstCnt);
    if (DM_TRUE == dm__diag_cas(pstCnt, u64Old, u64Val))
    {
      break;
    }
  }
#endif
#else
  __atomic_store_n(&pstCnt->u64Val, u64Val, __ATOMIC_RELAXED);
#endif
  return;
}

bool_t dm_diag_warn_allow(dm_io dm_diag_u64_st *pstLastNs, dm_in uint64 u64WinNs)
{
  uint64 u64Now = 0ULL;
  uint64 u64Prev = 0ULL;

  if (NULL == pstLastNs)
  {
    return DM_FALSE;
  }
  u64Now = dm_hrtime();
  if (0ULL == u64Now)
  {
    u64Now = 1ULL;
  }
  u64Prev = dm_diag_load(pstLastNs);
  if ((0ULL != u64Prev) && ((u64Now < u64Prev) || ((u64Now - u64Prev) < u64WinNs)))
  {
    return DM_FALSE;
  }
  return dm__diag_cas(pstLastNs, u64Prev, u64Now);
}

void dm_diag_l3_arm(dm_io dm_diag_u64_st *pstUntilNs, dm_in uint32 u32Sec)
{
  uint32 u32Clamped = u32Sec;
  uint64 u64Now = 0ULL;
  uint64 u64Delta = 0ULL;
  uint64 u64Until = 0ULL;

  if (NULL == pstUntilNs)
  {
    return;
  }
  if (0u == u32Sec)
  {
    dm_diag_store(pstUntilNs, 0ULL);
    return;
  }
  if (u32Clamped > DM_DIAG_L3_MAX_SEC)
  {
    u32Clamped = DM_DIAG_L3_MAX_SEC;
  }
  u64Now = dm_hrtime();
  u64Delta = (uint64)u32Clamped * DM__DIAG_NS_PER_SEC;
  u64Until = (u64Now > (UINT64_MAX - u64Delta)) ? UINT64_MAX : (u64Now + u64Delta);
  if (0ULL == u64Until)
  {
    u64Until = 1ULL;
  }
  dm_diag_store(pstUntilNs, u64Until);
  return;
}

bool_t dm_diag_l3_enabled(dm_in const dm_diag_u64_st *pstUntilNs)
{
  uint64 u64Until = 0ULL;

  if (NULL == pstUntilNs)
  {
    return DM_FALSE;
  }
  u64Until = dm_diag_load(pstUntilNs);
  if (0ULL == u64Until)
  {
    return DM_FALSE;
  }
  return (dm_hrtime() < u64Until) ? DM_TRUE : DM_FALSE;
}
