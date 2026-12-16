/**
 ******************************************************************************
 * @file    frame.h
 * @brief   dm 帧头契约（单一来源，16B 可扩展多路复用帧头）：link 与 dm_plug 共用。
 *
 * 线格式（网络序大端，基本头 16 字节 + 可选 4B 对齐扩展头 + TLV 载荷）：
 *   0..1B  : u16Magic (0xD44D "DM")
 *   2B     : ver(高 4bit = 1) | hlen(低 4bit，单位 4B，范围 [4, 15])
 *   3B     : type(高 3bit: 1=REQ / 2=RESP / 3=NOTIFY) | flag(低 5bit:
 *            DM_FRAME_F_ENCRYPT(0x01) / DM_FRAME_F_COMPRESS(0x02) / DM_FRAME_F_SENSITIVE(0x04)，
 *            当前仅放行 0x04，其余预留位收到拒收)
 *   4..11B : 8B 语义复用联合区（REQ: opID+subOp+reqID / RESP: status+reqID / NOTIFY:
 * topicID+subID+seq） 12..15B: u32Len（紧随 hlen*4 之后的 TLV 载荷字节数）
 *
 * 只依赖 <dm/type.h>，不含 dm.h / uv.h —— 零依赖的 dm_plug 可直接包含。
 ******************************************************************************
 */
#ifndef DM_FRAME_H
#define DM_FRAME_H

#include <dm/type.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define DM_FRAME_MAGIC 0xD44Du               /* 帧魔数 "DM"，首包即识别非法垃圾流量 */
#define DM_FRAME_VER 1u                      /* 帧协议版本号（4 bit，0..15） */
#define DM_FRAME_HLEN_MIN 4u                 /* 最小帧头长度 = 4*4 = 16B（无扩展头） */
#define DM_FRAME_HLEN_MAX 15u                /* 最大帧头长度 = 15*4 = 60B（含最大 44B 扩展头） */
#define DM_FRAME_HEAD 16u                    /* 基本帧头固定字节数 */
#define DM_FRAME_MAX_DEFAULT (1024u * 1024u) /* 默认单帧最大载荷 1MB */

#define DM_FRAME_T_REQ 1u    /* 请求帧（Request，需对端回 RESP） */
#define DM_FRAME_T_RESP 2u   /* 响应帧（Response，按 u32ReqID 匹配原请求） */
#define DM_FRAME_T_NOTIFY 3u /* 通知帧（Notify，单向事件或 1:N 推送，无需回包） */

#define DM_FRAME_F_ENCRYPT (1u << 0)    /* 预留：载荷帧级加密标志（当前未支持，收到拒收） */
#define DM_FRAME_F_COMPRESS (1u << 1)   /* 预留：载荷压缩标志（当前未支持，收到拒收） */
#define DM_FRAME_F_SENSITIVE (1u << 2u) /* 0x04：敏感载荷标志（底层收发与解析缓冲释放前须擦零） */

/* 请求帧元数据（仅 u8Type == DM_FRAME_T_REQ 时有效） */
typedef struct dm_frame_req_meta
{
  uint16 u16OpID;  /* 业务操作号（路由到注册的请求处理器） */
  uint16 u16SubOp; /* 二级子操作号（同模块内细分动作，不用填 0） */
  uint32 u32ReqID; /* 请求流水号（请求方生成，响应原样带回做 O(1) 配对） */
} dm_frame_req_meta_st;

/* 响应帧元数据（仅 u8Type == DM_FRAME_T_RESP 时有效） */
typedef struct dm_frame_resp_meta
{
  int32 i32Status; /* 业务/框架状态码（0=成功，负数为 DM_* 或 DM_PLUG_ERR_* 错误码） */
  uint32 u32ReqID; /* 对应的请求流水号 */
} dm_frame_resp_meta_st;

/* 通知帧元数据（仅 u8Type == DM_FRAME_T_NOTIFY 时有效） */
typedef struct dm_frame_notify_meta
{
  uint16 u16TopicID; /* 通知主题号（独立号段，与 u16OpID 互不冲突） */
  uint16 u16SubID;   /* 二级子通道/设备号（不用填 0） */
  uint32 u32Seq;     /* 推送递增序号（用于检测丢包/乱序，单发未编号填 0） */
} dm_frame_notify_meta_st;

/* 4..11B 语义复用联合区（三种帧类型互斥，0 字节浪费） */
typedef union dm_frame_meta
{
  dm_frame_req_meta_st stReq;       /* 请求元数据 */
  dm_frame_resp_meta_st stResp;     /* 响应元数据 */
  dm_frame_notify_meta_st stNotify; /* 通知元数据 */
} dm_frame_meta_ut;

/* 16B 通用帧头内存视图（网络字节序由 dm_frame_put / dm_frame_get 自动转换） */
typedef struct dm_frame_head
{
  uint16 u16Magic;    /* 固定 DM_FRAME_MAGIC */
  uint8 u8Ver;        /* 协议版本 DM_FRAME_VER */
  uint8 u8Hlen;       /* 总帧头长度（单位 4B，默认 4 即 16B，范围 [4, 15]） */
  uint8 u8Type;       /* DM_FRAME_T_REQ / RESP / NOTIFY */
  uint8 u8Flag;       /* 标志位掩码 DM_FRAME_F_*（支持 ENCRYPT 0x01 / COMPRESS 0x02 / SENSITIVE
                         0x04，当前放行 0x04） */
  dm_frame_meta_ut u; /* 按 u8Type 解释的 8B 元数据 */
  uint32 u32Len;      /* 紧随完整帧头后的 TLV 载荷字节数 */
} dm_frame_head_st;

#if defined(__cplusplus)
#define DM_FRAME_STATIC_ASSERT(cond, msg) static_assert((cond), msg)
#else
#define DM_FRAME_STATIC_ASSERT(cond, msg) _Static_assert((cond), msg)
#endif
DM_FRAME_STATIC_ASSERT(sizeof(dm_frame_meta_ut) == 8u, "dm_frame_meta_ut must be 8 bytes");
#undef DM_FRAME_STATIC_ASSERT

/* 16/32/64 位大端读写：纯无符号移位，不引 htons/ntohs，保持纯 C11 零依赖 */
static inline void dm_frame_wr16(dm_out uint8 *pu8, dm_in uint uiVal)
{
  pu8[0] = (uint8)((uiVal >> 8u) & 0xFFu);
  pu8[1] = (uint8)(uiVal & 0xFFu);
}

static inline uint dm_frame_rd16(dm_in const uint8 *pu8)
{
  return ((uint)pu8[0] << 8u) | (uint)pu8[1];
}

static inline void dm_frame_wr32(dm_out uint8 *pu8, dm_in uint32 u32Val)
{
  pu8[0] = (uint8)((u32Val >> 24u) & 0xFFu);
  pu8[1] = (uint8)((u32Val >> 16u) & 0xFFu);
  pu8[2] = (uint8)((u32Val >> 8u) & 0xFFu);
  pu8[3] = (uint8)(u32Val & 0xFFu);
}

static inline uint32 dm_frame_rd32(dm_in const uint8 *pu8)
{
  return ((uint32)pu8[0] << 24u) | ((uint32)pu8[1] << 16u) | ((uint32)pu8[2] << 8u) |
         (uint32)pu8[3];
}

static inline void dm_frame_wr64(dm_out uint8 *pu8, dm_in uint64 u64Val)
{
  dm_frame_wr32(pu8, (uint32)(u64Val >> 32u));
  dm_frame_wr32(pu8 + 4, (uint32)(u64Val & 0xFFFFFFFFu));
}

static inline uint64 dm_frame_rd64(dm_in const uint8 *pu8)
{
  return ((uint64)dm_frame_rd32(pu8) << 32u) | (uint64)dm_frame_rd32(pu8 + 4);
}

/* 校验帧类型是否合法（REQ / RESP / NOTIFY） */
static inline int dm_frame_type_valid(dm_in uint8 u8Type)
{
  return (u8Type >= (uint8)DM_FRAME_T_REQ) && (u8Type <= (uint8)DM_FRAME_T_NOTIFY);
}

/* 返回帧头总字节数（u8Hlen * 4，老端据此自动跳过未知扩展头） */
static inline uint32 dm_frame_head_bytes(dm_in const dm_frame_head_st *pstHead)
{
  if (NULL == pstHead)
  {
    return 0u;
  }
  return (uint32)pstHead->u8Hlen * 4u;
}

/* 将帧头编码为 16B 大端字节流写入 pu8Out（成功返回 0，参数非法返回 -1） */
static inline int dm_frame_put(dm_out uint8 *pu8Out, dm_in const dm_frame_head_st *pstHead)
{
  if ((NULL == pu8Out) || (NULL == pstHead))
  {
    return -1;
  }
  if ((DM_FRAME_MAGIC != pstHead->u16Magic) || (pstHead->u8Ver > 0x0Fu) ||
      (pstHead->u8Hlen < DM_FRAME_HLEN_MIN) || (pstHead->u8Hlen > DM_FRAME_HLEN_MAX) ||
      (!dm_frame_type_valid(pstHead->u8Type)) || (pstHead->u8Flag > 0x1Fu))
  {
    return -1;
  }
  dm_frame_wr16(pu8Out, (uint)pstHead->u16Magic);
  pu8Out[2] = (uint8)((((uint)pstHead->u8Ver & 0x0Fu) << 4u) | ((uint)pstHead->u8Hlen & 0x0Fu));
  pu8Out[3] = (uint8)((((uint)pstHead->u8Type & 0x07u) << 5u) | ((uint)pstHead->u8Flag & 0x1Fu));
  if ((uint8)DM_FRAME_T_REQ == pstHead->u8Type)
  {
    dm_frame_wr16(pu8Out + 4, (uint)pstHead->u.stReq.u16OpID);
    dm_frame_wr16(pu8Out + 6, (uint)pstHead->u.stReq.u16SubOp);
    dm_frame_wr32(pu8Out + 8, pstHead->u.stReq.u32ReqID);
  }
  else if ((uint8)DM_FRAME_T_RESP == pstHead->u8Type)
  {
    dm_frame_wr32(pu8Out + 4, (uint32)pstHead->u.stResp.i32Status);
    dm_frame_wr32(pu8Out + 8, pstHead->u.stResp.u32ReqID);
  }
  else
  {
    dm_frame_wr16(pu8Out + 4, (uint)pstHead->u.stNotify.u16TopicID);
    dm_frame_wr16(pu8Out + 6, (uint)pstHead->u.stNotify.u16SubID);
    dm_frame_wr32(pu8Out + 8, pstHead->u.stNotify.u32Seq);
  }
  dm_frame_wr32(pu8Out + 12, pstHead->u32Len);
  return 0;
}

/* 从 16B 大端字节流解码并严格校验帧头到 pstHead（魔数/版本/hlen/类型/未支持 flag 非法返回 -1） */
static inline int dm_frame_get(dm_in const uint8 *pu8In, dm_out dm_frame_head_st *pstHead)
{
  uint16 u16Magic = 0u;
  uint8 u8Ver = 0u;
  uint8 u8Hlen = 0u;
  uint8 u8Type = 0u;
  uint8 u8Flag = 0u;

  if ((NULL == pu8In) || (NULL == pstHead))
  {
    return -1;
  }
  u16Magic = (uint16)dm_frame_rd16(pu8In);
  u8Ver = (uint8)(((uint)pu8In[2] >> 4u) & 0x0Fu);
  u8Hlen = (uint8)((uint)pu8In[2] & 0x0Fu);
  u8Type = (uint8)(((uint)pu8In[3] >> 5u) & 0x07u);
  u8Flag = (uint8)((uint)pu8In[3] & 0x1Fu);

  if ((DM_FRAME_MAGIC != u16Magic) || (DM_FRAME_VER != u8Ver) || (u8Hlen < DM_FRAME_HLEN_MIN) ||
      (u8Hlen > DM_FRAME_HLEN_MAX) || (!dm_frame_type_valid(u8Type)) ||
      (0u != ((uint)u8Flag & (~(uint)DM_FRAME_F_SENSITIVE))))
  {
    return -1;
  }

  pstHead->u16Magic = u16Magic;
  pstHead->u8Ver = u8Ver;
  pstHead->u8Hlen = u8Hlen;
  pstHead->u8Type = u8Type;
  pstHead->u8Flag = u8Flag;
  if ((uint8)DM_FRAME_T_REQ == u8Type)
  {
    pstHead->u.stReq.u16OpID = (uint16)dm_frame_rd16(pu8In + 4);
    pstHead->u.stReq.u16SubOp = (uint16)dm_frame_rd16(pu8In + 6);
    pstHead->u.stReq.u32ReqID = dm_frame_rd32(pu8In + 8);
  }
  else if ((uint8)DM_FRAME_T_RESP == u8Type)
  {
    pstHead->u.stResp.i32Status = (int32)dm_frame_rd32(pu8In + 4);
    pstHead->u.stResp.u32ReqID = dm_frame_rd32(pu8In + 8);
  }
  else
  {
    pstHead->u.stNotify.u16TopicID = (uint16)dm_frame_rd16(pu8In + 4);
    pstHead->u.stNotify.u16SubID = (uint16)dm_frame_rd16(pu8In + 6);
    pstHead->u.stNotify.u32Seq = dm_frame_rd32(pu8In + 8);
  }
  pstHead->u32Len = dm_frame_rd32(pu8In + 12);
  return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* DM_FRAME_H */
