/**
 ******************************************************************************
 * @file    tlv.h
 * @brief   dm 极简零依赖 TLV 载荷编解码器（严格边界校验、零堆分配、零拷贝读视图）。
 *
 * 线格式（网络序大端，6 字节头 + 载荷）：
 *   +----------+---------------+-----------------------+
 *   | tag (2B) | length (4B)   | value (length 字节…)  |
 *   +----------+---------------+-----------------------+
 *
 * 设计约束：
 *   - 只依赖 <stddef.h>、<string.h>、<dm/type.h>、<dm/frame.h>，
 *     零库依赖：DM 核心与外部插件 dm_plug 共用同一份头；
 *   - 写侧粘滞错误（iErr）：可顺序连写多字段后一次检错，绝不写越界；
 *   - 读侧游标逐项零拷贝返回视图，未知 tag 天然跳过（前后兼容），
 *     截断头 / 截断值 / 长度回绕一律返回 -1，绝不读越界。
 ******************************************************************************
 */
#ifndef DM_TLV_H
#define DM_TLV_H

#include <stddef.h>
#include <string.h>
#include <dm/type.h>
#include <dm/frame.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define DM_TLV_HEAD 6u /* tag(2B) + length(4B) */

/* ==========================================================================
 * 写游标（粘滞错误，零堆分配）
 * ========================================================================== */
typedef struct dm_tlv_wr
{
  uint8 *pu8Buf;
  size_t uCap;
  size_t uLen;
  int iErr; /* 0 = 正常, 非 0 = 空间不足或参数非法 */
} dm_tlv_wr_st;

static inline void dm_tlv_wr_init(dm_out dm_tlv_wr_st *pstWr, dm_out void *pvBuf, dm_in size_t uCap)
{
  if (NULL == pstWr)
  {
    return;
  }
  pstWr->pu8Buf = (uint8 *)pvBuf;
  pstWr->uCap = (NULL != pvBuf) ? uCap : 0u;
  pstWr->uLen = 0u;
  pstWr->iErr = (NULL == pvBuf) ? -1 : 0;
}

static inline int dm_tlv_wr_ok(dm_in const dm_tlv_wr_st *pstWr)
{
  return (NULL != pstWr) && (0 == pstWr->iErr);
}

static inline size_t dm_tlv_wr_len(dm_in const dm_tlv_wr_st *pstWr)
{
  return dm_tlv_wr_ok(pstWr) ? pstWr->uLen : 0u;
}

/* 写入任意字节切片 TLV；溢出或参数非法置粘滞错误 iErr = -1 且不写入 */
static inline int dm_tlv_put_bytes(dm_io dm_tlv_wr_st *pstWr, dm_in uint16 u16Tag,
                                   dm_in const void *pvVal, dm_in uint32 u32Len)
{
  size_t uRem = 0u;

  if ((NULL == pstWr) || (0 != pstWr->iErr))
  {
    return -1;
  }
  if ((u32Len > 0u) && (NULL == pvVal))
  {
    pstWr->iErr = -1;
    return -1;
  }
  uRem = pstWr->uCap - pstWr->uLen;
  if ((uRem < DM_TLV_HEAD) || ((size_t)u32Len > (uRem - DM_TLV_HEAD)))
  {
    pstWr->iErr = -1;
    return -1;
  }
  dm_frame_wr16(pstWr->pu8Buf + pstWr->uLen, (uint)u16Tag);
  dm_frame_wr32(pstWr->pu8Buf + pstWr->uLen + 2u, u32Len);
  pstWr->uLen += DM_TLV_HEAD;
  if (u32Len > 0u)
  {
    memcpy(pstWr->pu8Buf + pstWr->uLen, pvVal, (size_t)u32Len);
    pstWr->uLen += (size_t)u32Len;
  }
  return 0;
}

static inline int dm_tlv_put_u8(dm_io dm_tlv_wr_st *pstWr, dm_in uint16 u16Tag, dm_in uint8 u8Val)
{
  return dm_tlv_put_bytes(pstWr, u16Tag, &u8Val, 1u);
}

static inline int dm_tlv_put_u16(dm_io dm_tlv_wr_st *pstWr, dm_in uint16 u16Tag,
                                 dm_in uint16 u16Val)
{
  uint8 au8[2];

  dm_frame_wr16(au8, (uint)u16Val);
  return dm_tlv_put_bytes(pstWr, u16Tag, au8, 2u);
}

static inline int dm_tlv_put_u32(dm_io dm_tlv_wr_st *pstWr, dm_in uint16 u16Tag,
                                 dm_in uint32 u32Val)
{
  uint8 au8[4];

  dm_frame_wr32(au8, u32Val);
  return dm_tlv_put_bytes(pstWr, u16Tag, au8, 4u);
}

static inline int dm_tlv_put_i32(dm_io dm_tlv_wr_st *pstWr, dm_in uint16 u16Tag, dm_in int32 i32Val)
{
  return dm_tlv_put_u32(pstWr, u16Tag, (uint32)i32Val);
}

static inline int dm_tlv_put_u64(dm_io dm_tlv_wr_st *pstWr, dm_in uint16 u16Tag,
                                 dm_in uint64 u64Val)
{
  uint8 au8[8];

  dm_frame_wr64(au8, u64Val);
  return dm_tlv_put_bytes(pstWr, u16Tag, au8, 8u);
}

static inline int dm_tlv_put_i64(dm_io dm_tlv_wr_st *pstWr, dm_in uint16 u16Tag, dm_in int64 i64Val)
{
  return dm_tlv_put_u64(pstWr, u16Tag, (uint64)i64Val);
}

/* 写入 C 字符串（线上不带 NUL，由 length 精确界定） */
static inline int dm_tlv_put_str(dm_io dm_tlv_wr_st *pstWr, dm_in uint16 u16Tag,
                                 dm_in const char *pcStr)
{
  size_t uStrLen = 0u;

  if (NULL == pcStr)
  {
    if (NULL != pstWr)
    {
      pstWr->iErr = -1;
    }
    return -1;
  }
  uStrLen = strlen(pcStr);
  if (uStrLen > (size_t)0xFFFFFFFFu)
  {
    if (NULL != pstWr)
    {
      pstWr->iErr = -1;
    }
    return -1;
  }
  return dm_tlv_put_bytes(pstWr, u16Tag, pcStr, (uint32)uStrLen);
}

/* ==========================================================================
 * 读游标与零拷贝视图（严格防截断 / 防整数回绕）
 * ========================================================================== */
typedef struct dm_tlv_rd
{
  const uint8 *pu8Buf;
  size_t uLen;
  size_t uOff;
} dm_tlv_rd_st;

typedef struct dm_tlv_item
{
  uint16 u16Tag;
  uint32 u32Len;
  const uint8 *pu8Val; /* 零拷贝只读视图，指向输入缓冲内部 */
} dm_tlv_item_st;

static inline void dm_tlv_rd_init(dm_out dm_tlv_rd_st *pstRd, dm_in const void *pvBuf,
                                  dm_in size_t uLen)
{
  if (NULL == pstRd)
  {
    return;
  }
  pstRd->pu8Buf = (const uint8 *)pvBuf;
  pstRd->uLen = (NULL != pvBuf) ? uLen : 0u;
  pstRd->uOff = 0u;
}

/* 推进读出下一条 TLV：
 *   1  = 成功解出一条（pstItem 有效，uOff 前进）
 *   0  = 已精确读至末尾（无残留脏字节）
 *  -1  = 参数非法或尾帧截断 / 长度越界 */
static inline int dm_tlv_next(dm_io dm_tlv_rd_st *pstRd, dm_out dm_tlv_item_st *pstItem)
{
  size_t uRem = 0u;
  uint32 u32ValLen = 0u;

  if ((NULL == pstRd) || (NULL == pstItem))
  {
    return -1;
  }
  if (pstRd->uOff == pstRd->uLen)
  {
    return 0;
  }
  if ((NULL == pstRd->pu8Buf) || (pstRd->uOff > pstRd->uLen))
  {
    return -1;
  }
  uRem = pstRd->uLen - pstRd->uOff;
  if (uRem < DM_TLV_HEAD)
  {
    return -1;
  }
  pstItem->u16Tag = (uint16)dm_frame_rd16(pstRd->pu8Buf + pstRd->uOff);
  u32ValLen = dm_frame_rd32(pstRd->pu8Buf + pstRd->uOff + 2u);
  if ((size_t)u32ValLen > (uRem - DM_TLV_HEAD))
  {
    return -1;
  }
  pstItem->u32Len = u32ValLen;
  pstItem->pu8Val = pstRd->pu8Buf + pstRd->uOff + DM_TLV_HEAD;
  pstRd->uOff += DM_TLV_HEAD + (size_t)u32ValLen;
  return 1;
}

/* ---- 类型化值解码（严格校验精确字节宽度：返回 1 成功，0 失败） ---- */
static inline int dm_tlv_as_u8(dm_in const dm_tlv_item_st *pstItem, dm_out uint8 *pu8Out)
{
  if ((NULL == pstItem) || (NULL == pu8Out) || (1u != pstItem->u32Len) || (NULL == pstItem->pu8Val))
  {
    return 0;
  }
  *pu8Out = pstItem->pu8Val[0];
  return 1;
}

static inline int dm_tlv_as_u16(dm_in const dm_tlv_item_st *pstItem, dm_out uint16 *pu16Out)
{
  if ((NULL == pstItem) || (NULL == pu16Out) || (2u != pstItem->u32Len) ||
      (NULL == pstItem->pu8Val))
  {
    return 0;
  }
  *pu16Out = (uint16)dm_frame_rd16(pstItem->pu8Val);
  return 1;
}

static inline int dm_tlv_as_u32(dm_in const dm_tlv_item_st *pstItem, dm_out uint32 *pu32Out)
{
  if ((NULL == pstItem) || (NULL == pu32Out) || (4u != pstItem->u32Len) ||
      (NULL == pstItem->pu8Val))
  {
    return 0;
  }
  *pu32Out = dm_frame_rd32(pstItem->pu8Val);
  return 1;
}

static inline int dm_tlv_as_i32(dm_in const dm_tlv_item_st *pstItem, dm_out int32 *pi32Out)
{
  uint32 u32Val = 0u;

  if ((NULL == pi32Out) || !dm_tlv_as_u32(pstItem, &u32Val))
  {
    return 0;
  }
  *pi32Out = (int32)u32Val;
  return 1;
}

static inline int dm_tlv_as_u64(dm_in const dm_tlv_item_st *pstItem, dm_out uint64 *pu64Out)
{
  if ((NULL == pstItem) || (NULL == pu64Out) || (8u != pstItem->u32Len) ||
      (NULL == pstItem->pu8Val))
  {
    return 0;
  }
  *pu64Out = dm_frame_rd64(pstItem->pu8Val);
  return 1;
}

static inline int dm_tlv_as_i64(dm_in const dm_tlv_item_st *pstItem, dm_out int64 *pi64Out)
{
  uint64 u64Val = 0u;

  if ((NULL == pi64Out) || !dm_tlv_as_u64(pstItem, &u64Val))
  {
    return 0;
  }
  *pi64Out = (int64)u64Val;
  return 1;
}

/* 拷贝为 NUL 结尾 C 字符串：拒绝内嵌 NUL 与截断，保证 pcOut 必以 '\0' 结尾；返回 1 成功，0 失败 */
static inline int dm_tlv_as_cstr(dm_in const dm_tlv_item_st *pstItem, dm_out char *pcOut,
                                 dm_in size_t uCap)
{
  if ((NULL == pstItem) || (NULL == pcOut) || (0u == uCap))
  {
    return 0;
  }
  if ((size_t)pstItem->u32Len >= uCap)
  {
    pcOut[0] = '\0';
    return 0;
  }
  if (pstItem->u32Len > 0u)
  {
    if ((NULL == pstItem->pu8Val) || (NULL != memchr(pstItem->pu8Val, 0, (size_t)pstItem->u32Len)))
    {
      pcOut[0] = '\0';
      return 0;
    }
    memcpy(pcOut, pstItem->pu8Val, (size_t)pstItem->u32Len);
  }
  pcOut[pstItem->u32Len] = '\0';
  return 1;
}

#ifdef __cplusplus
}
#endif

#endif /* DM_TLV_H */
