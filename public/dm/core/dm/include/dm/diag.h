/**
 ******************************************************************************
 * @file    diag.h
 * @brief   dm 无锁 DFX 诊断基础原语（L1 原子计数、L2 CAS 限流、L3 自动过期追踪）。
 *          零第三方依赖，零锁，全线程安全，C11/C++20 公共头零 _Atomic 泄露。
 ******************************************************************************
 */
#ifndef DM_DIAG_H
#define DM_DIAG_H

#include <dm/type.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define DM_DIAG_WARN_WIN_NS 2000000000ULL      /* 常规异常告警限流窗（2 秒） */
#define DM_DIAG_SLOW_WARN_WIN_NS 5000000000ULL /* 低频/降级告警限流窗（5 秒） */
#define DM_DIAG_L3_MAX_SEC 300u                /* L3 动态追踪自动关闭硬上限（秒） */

/* 64 位无锁诊断原子槽；通过 DM_DIAG_INIT 或清零初始化，外部严禁裸读写 u64Val */
typedef struct dm_diag_u64
{
  uint64 u64Val; /* 内部原子存储槽（由 dm_diag_* 访问） */
} dm_diag_u64_st;

#define DM_DIAG_INIT {0ULL}

/* L1 计数加 1（无锁 relaxed 原子递增；pstCnt==NULL 安全空操作） */
void dm_diag_inc(dm_io dm_diag_u64_st *pstCnt);

/* L1 计数加 u64Delta（无锁 relaxed 原子递增；pstCnt==NULL 安全空操作） */
void dm_diag_add(dm_io dm_diag_u64_st *pstCnt, dm_in uint64 u64Delta);

/* L1 原子读取当前值（无锁 relaxed 读；pstCnt==NULL 返回 0） */
uint64 dm_diag_load(dm_in const dm_diag_u64_st *pstCnt);

/* L1 原子写入数值（无锁 relaxed 写；pstCnt==NULL 安全空操作） */
void dm_diag_store(dm_io dm_diag_u64_st *pstCnt, dm_in uint64 u64Val);

/* L2 告警限流（基于 dm_hrtime() 无锁 CAS；窗口 u64WinNs 内仅放行 1 次返回 DM_TRUE） */
bool_t dm_diag_warn_allow(dm_io dm_diag_u64_st *pstLastNs, dm_in uint64 u64WinNs);

/* L3 动态追踪开关（u32Sec==0 立即关闭；> DM_DIAG_L3_MAX_SEC 钳位至 300s 后自动过期） */
void dm_diag_l3_arm(dm_io dm_diag_u64_st *pstUntilNs, dm_in uint32 u32Sec);

/* L3 动态追踪状态查询（未开启或已过期返回 DM_FALSE；有效期内返回 DM_TRUE） */
bool_t dm_diag_l3_enabled(dm_in const dm_diag_u64_st *pstUntilNs);

#ifdef __cplusplus
}
#endif

#endif /* DM_DIAG_H */
