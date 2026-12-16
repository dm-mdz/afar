/**
 ******************************************************************************
 * @file    mem.h
 * @brief   dm 极简 SLUB 防碎片分配器 + 现网业务标签定位（单头文件，零多余 API）。
 *
 * 1) 分配释放：用户照常调用 dm_malloc_tag / dm_calloc_tag / dm_realloc_tag / dm_free_tag；
 *    底层 32B–4KB 走 8 档 SLUB（每线程无锁弹夹 + 64KB 空页自动归还 OS），>4KB 走系统 malloc；
 *    编译开启 ASan 时自动旁路 SLUB 直通系统堆。
 * 2) 现网定位：16B 块头自带业务标签与状态魔数（1 条指令拦截 Double-Free），
 *    调用 dm_mem_dump() 即可在线打印「业务标签泄漏表 + 类 /proc/slabinfo 档位表」。
 ******************************************************************************
 */
#ifndef DM_MEM_H
#define DM_MEM_H

#include <stddef.h>
#include <dm.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct
{
  uint64 u64LiveBlocks;  /* 当前存活块数 */
  uint64 u64LiveBytes;   /* 当前存活字节数 */
  uint64 u64TotalAllocs; /* 累计分配次数（现网定位高频抖动模块） */
} dm_mem_tag_stat_st;

void dm_mem_tag_init(void);
void dm_mem_tag_name(dm_in int iTag, dm_in const char *pcName);
/* 按标签编号查询只读名称字符串（越界或未命名返回 NULL） */
const char *dm_mem_tag_get_name(dm_in int iTag);
void *dm_mem_tag_alloc(dm_in size_t uSize, dm_in int iTag);
void *dm_mem_tag_calloc(dm_in size_t uCount, dm_in size_t uSize, dm_in int iTag);
void *dm_mem_tag_realloc(dm_io void *pvPtr, dm_in size_t uSize);
void dm_mem_tag_free(dm_io void *pvPtr);
/* 安全擦零敏感内存（volatile 逐字节写防 -O3 死存储消除；pvBuf==NULL 或 uLen==0 安全空操作） */
void dm_mem_zeroize(dm_io void *pvBuf, dm_in size_t uLen);

/* 预留:210~225  外部可选扩展模块中立标签槽（由各扩展调用 dm_mem_tag_name() 动态登记展示名） */
#define DM_MEM_TAG_EXT_BASE 210
#define DM_MEM_TAG_EXT_0 210
#define DM_MEM_TAG_EXT_1 211
#define DM_MEM_TAG_EXT_2 212
#define DM_MEM_TAG_EXT_3 213
#define DM_MEM_TAG_EXT_4 214
#define DM_MEM_TAG_EXT_5 215
#define DM_MEM_TAG_EXT_6 216
#define DM_MEM_TAG_EXT_7 217
#define DM_MEM_TAG_EXT_8 218
#define DM_MEM_TAG_EXT_9 219
#define DM_MEM_TAG_EXT_10 220
#define DM_MEM_TAG_EXT_11 221
#define DM_MEM_TAG_EXT_12 222
#define DM_MEM_TAG_EXT_13 223
#define DM_MEM_TAG_EXT_14 224
#define DM_MEM_TAG_EXT_15 225

/* 现网定位与内存运维 */
size_t dm_mem_tag_count(void);
/* 汇总全部业务内存标签的当前存活字节总数（供测试与现网健康探针执行 0 泄漏断言） */
size_t dm_mem_leaked_bytes(void);
void dm_mem_tag_stat(dm_in int iTag, dm_out dm_mem_tag_stat_st *pstOut);
uint64 dm_mem_bad_free_count(void);
void dm_mem_dump(void);
void dm_mem_tag_dump(void);
void dm_mem_trim(void);

#define DM_MEM_ALLOC(sz) dm_mem_tag_alloc((sz), DM_MEM_TAG_UV_OTHER)
#define DM_MEM_ALLOC_TAG(sz, tag) dm_mem_tag_alloc((sz), (tag))
#define DM_MEM_CALLOC(n, s) dm_mem_tag_calloc((n), (s), DM_MEM_TAG_UV_OTHER)
#define DM_MEM_REALLOC(p, s) dm_mem_tag_realloc((p), (s))
#define DM_MEM_FREE(p) dm_mem_tag_free(p)

#ifdef __cplusplus
}
#endif

#endif /* DM_MEM_H */
