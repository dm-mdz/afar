/**
 ******************************************************************************
 * @file    gather.h
 * @brief   dm 第 3 层通用 N:1 汇聚服务接口（0 link.h 依赖，共享单定时器驱动）。
 *
 * 适用场景：
 *   - DM_GATHER_ONCE  ：凑齐屏障 + 超时兜底（等 N 源齐或超时后一次性交付）；
 *   - DM_GATHER_WINDOW：循环时间窗批处理（满条数或超时交付一批，空闲 0 唤醒）。
 *
 * 线程约束：全部接口仅在 dm_default_loop() 主线程调用；全模块共享 1 个 dm_timer_st，
 * 销毁 dm_gather_destroy() 纯同步立即释放（支持在 pfOnDone 回调内安全重入销毁）。
 ******************************************************************************
 */
#ifndef DM_GATHER_H
#define DM_GATHER_H

#include <dm.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define DM_GATHER_MAX_ITEMS_LIMIT 4096u             /* 单批条数硬上限 */
#define DM_GATHER_MAX_BYTES_DEFAULT (1024u * 1024u) /* 单批默认总字节上限 1MB */

typedef struct dm_gather dm_gather_t; /* 不透明汇聚器实例句柄（不内嵌独立 timer） */

/* 汇聚器工作模式 */
typedef enum dm_gather_mode
{
  DM_GATHER_ONCE = 0,  /* 一次性屏障模式：凑满或超时交付一次后转 DONE */
  DM_GATHER_WINDOW = 1 /* 循环时间窗模式：每批交付后清空回 IDLE 等待下一批 */
} dm_gather_mode_et;

/* 交付给回调的单条汇聚项只读视图 */
typedef struct dm_gather_item
{
  uint64 u64Key;        /* 来源标识键（如 connID / 设备 ID / 任务 ID） */
  const uint8 *pu8Data; /* 汇聚器内部拷贝的载荷指针（仅在 pfOnDone 回调期间有效） */
  uint32 u32Len;        /* 载荷字节数 */
} dm_gather_item_st;

/* 汇聚完成回调（主循环线程触发；bTimedOut=1 表示因窗口超时提前交付） */
typedef void (*dm_gather_done_cb)(dm_in const dm_gather_item_st *pastItems, dm_in uint32 u32Count,
                                  dm_in int bTimedOut, dm_io void *pvUser);

/* 汇聚器创建配置结构体 */
typedef struct dm_gather_opt
{
  uint8 u8Mode;               /* 汇聚模式：DM_GATHER_ONCE / DM_GATHER_WINDOW */
  uint8 bDedupByKey;          /* 1=同 u64Key 覆盖最新载荷不涨计数；0=按到达顺序追加 */
  uint32 u32MaxItems;         /* 单批最大条数（1..4096），达到后立即同步交付 */
  uint32 u32MaxBytes;         /* 单批总载荷字节上限（0=默认 1MB），防内存膨胀 */
  uint32 u32TimeoutMs;        /* 窗口超时毫秒（0=纯按条数计数，不挂共享 timer） */
  dm_gather_done_cb pfOnDone; /* 必填：批次交付回调函数 */
  void *pvUser;               /* 透传给 pfOnDone 的业务上下文指针 */
} dm_gather_opt_st;

/* 创建一个 N:1 汇聚器实例（调用方负责调用 dm_gather_destroy 释放；失败返回 NULL） */
dm_gather_t *dm_gather_create(dm_in const dm_gather_opt_st *pstOpt);

/* 向汇聚器投递 1 条数据（内部深拷贝载荷；达到 u32MaxItems 会当场同步触发 pfOnDone） */
int dm_gather_push(dm_io dm_gather_t *pstG, dm_in uint64 u64Key, dm_in const void *pvData,
                   dm_in uint32 u32Len);

/* 手动立刻冲刷并交付当前已攒的数据（即使尚未达到条数或超时；空批次不触发回调） */
void dm_gather_flush(dm_io dm_gather_t *pstG);

/* 销毁汇聚器并同步释放全部内存（支持在 pfOnDone 回调内安全重入调用） */
void dm_gather_destroy(dm_io dm_gather_t *pstG);

/* 进程停机清理：统一停止并关闭模块共享的 g_stGatherTimer（由 dm.c 收尾调用） */
void dm_gather_fini(void);

#ifdef __cplusplus
}
#endif

#endif /* DM_GATHER_H */
