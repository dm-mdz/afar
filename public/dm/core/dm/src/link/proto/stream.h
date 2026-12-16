/**
 ******************************************************************************
 * @file    stream.h
 * @brief   流式传输协议（TCP / IPC / TLS）公共辅助：64KB 切帧、按需半包重组与 0 分配发包。
 *
 * 仅由 src/link/proto/{tcp,ipc,tls}.c 包含，严禁被 link.c 或任何上层包含。
 ******************************************************************************
 */
#ifndef DM_LINK_PROTO_STREAM_H
#define DM_LINK_PROTO_STREAM_H

#include <dm.h>
#include <dm/frame.h>
#include <dm/link.h>
#include <dm/mem.h>

#include <limits.h>
#include <string.h>

#define DM__STREAM_SCRATCH_SIZE 65536u
#define DM__STREAM_TX_FAST_MAX 4096u
#define DM__STREAM_TX_HIGH_WATER ((size_t)4u * 1024u * 1024u)
#define DM__STREAM_HALF_CAP_MAX                                                                    \
  (DM_FRAME_HLEN_MAX * 4u + DM_LINK_FRAME_MAX + DM__STREAM_SCRATCH_SIZE)
#define DM__STREAM_HALF_SHRINK_MAX 4096u

typedef struct dm__stream_rx
{
  uint8 *pu8Half;
  uint32 u32HalfLen;
  uint32 u32HalfCap;
  uint8 u8Closing;
} dm__stream_rx_st;

typedef struct dm__stream_rx_ctx
{
  dm__stream_rx_st *pstRx;
  dm_conn_id_t u64ConnID;
  const dm_link_proto_up_st *pstUp;
} dm__stream_rx_ctx_st;

typedef struct dm__stream_write
{
  dm_write_st stReq;
  uint8 au8Data[];
} dm__stream_write_st;

static inline void dm__stream_rx_free(dm_io dm__stream_rx_st *pstRx)
{
  if (NULL != pstRx->pu8Half)
  {
    dm_free_tag(pstRx->pu8Half);
    pstRx->pu8Half = NULL;
  }
  pstRx->u32HalfLen = 0u;
  pstRx->u32HalfCap = 0u;
  return;
}

static inline int dm__stream_encode_head(dm_in const dm_link_out_msg_st *pstOut,
                                         dm_out uint8 *pu8Head)
{
  dm_frame_head_st stHead;

  memset(&stHead, 0, sizeof(stHead));
  stHead.u16Magic = (uint16)DM_FRAME_MAGIC;
  stHead.u8Ver = (uint8)DM_FRAME_VER;
  stHead.u8Hlen = (uint8)DM_FRAME_HLEN_MIN;
  stHead.u8Type = pstOut->u8Type;
  stHead.u8Flag = pstOut->u8Flag;
  stHead.u32Len = pstOut->u32BodyLen;
  if ((uint8)DM_FRAME_T_REQ == pstOut->u8Type)
  {
    stHead.u.stReq.u16OpID = pstOut->u16ID;
    stHead.u.stReq.u16SubOp = pstOut->u16SubID;
    stHead.u.stReq.u32ReqID = pstOut->u32Seq;
  }
  else if ((uint8)DM_FRAME_T_RESP == pstOut->u8Type)
  {
    stHead.u.stResp.i32Status = pstOut->i32Status;
    stHead.u.stResp.u32ReqID = pstOut->u32Seq;
  }
  else
  {
    stHead.u.stNotify.u16TopicID = pstOut->u16ID;
    stHead.u.stNotify.u16SubID = pstOut->u16SubID;
    stHead.u.stNotify.u32Seq = pstOut->u32Seq;
  }
  return (0 == dm_frame_put(pu8Head, &stHead)) ? DM_SUCCESS : DM_LINK_ERR_ARG;
}

static inline void dm__stream_head_to_in(dm_in const dm_frame_head_st *pstHead,
                                         dm_in const uint8 *pu8Body,
                                         dm_out dm_link_in_msg_st *pstIn)
{
  memset(pstIn, 0, sizeof(*pstIn));
  pstIn->u8Type = pstHead->u8Type;
  pstIn->u8Flag = pstHead->u8Flag;
  pstIn->pu8Body = (pstHead->u32Len > 0u) ? pu8Body : NULL;
  pstIn->u32BodyLen = pstHead->u32Len;
  if ((uint8)DM_FRAME_T_REQ == pstHead->u8Type)
  {
    pstIn->u16ID = pstHead->u.stReq.u16OpID;
    pstIn->u16SubID = pstHead->u.stReq.u16SubOp;
    pstIn->u32Seq = pstHead->u.stReq.u32ReqID;
  }
  else if ((uint8)DM_FRAME_T_RESP == pstHead->u8Type)
  {
    pstIn->i32Status = pstHead->u.stResp.i32Status;
    pstIn->u32Seq = pstHead->u.stResp.u32ReqID;
  }
  else
  {
    pstIn->u16ID = pstHead->u.stNotify.u16TopicID;
    pstIn->u16SubID = pstHead->u.stNotify.u16SubID;
    pstIn->u32Seq = pstHead->u.stNotify.u32Seq;
  }
  return;
}

/* 逐帧解编并上送 link.c，每帧回调返回后立即复检 u8Closing 防重入 UAF */
static inline int dm__stream_parse_buf(dm_in const dm__stream_rx_ctx_st *pstCtx,
                                       dm_in const uint8 *pu8Buf, dm_in uint32 u32Len,
                                       dm_out uint32 *pu32Consumed)
{
  const uint8 *pu8Cur = pu8Buf;
  uint32 u32Left = u32Len;

  *pu32Consumed = 0u;
  while (u32Left >= DM_FRAME_HEAD)
  {
    dm_frame_head_st stHead;
    dm_link_in_msg_st stIn;
    uint32 u32HeadBytes = 0u;
    uint32 u32Total = 0u;

    if (0 != dm_frame_get(pu8Cur, &stHead))
    {
      *pu32Consumed = u32Len - u32Left;
      return DM_LINK_ERR_WIRE;
    }
    if (stHead.u32Len > DM_LINK_FRAME_MAX)
    {
      *pu32Consumed = u32Len - u32Left;
      return DM_LINK_ERR_WIRE;
    }
    u32HeadBytes = dm_frame_head_bytes(&stHead);
    if ((u32Left < u32HeadBytes) || (stHead.u32Len > (u32Left - u32HeadBytes)))
    {
      break; /* 合法半包，留待下次读入 */
    }
    u32Total = u32HeadBytes + stHead.u32Len;
    dm__stream_head_to_in(&stHead, pu8Cur + u32HeadBytes, &stIn);
    pu8Cur += u32Total;
    u32Left -= u32Total;

    (void)pstCtx->pstUp->pfOnMsg(pstCtx->u64ConnID, &stIn);
    if (0u != pstCtx->pstRx->u8Closing)
    {
      break;
    }
  }
  *pu32Consumed = u32Len - u32Left;
  return DM_SUCCESS;
}

static inline int dm__stream_rx_save_tail(dm_io dm__stream_rx_st *pstRx, dm_in const uint8 *pu8Tail,
                                          dm_in uint32 u32Rem)
{
  uint32 u32Cap = u32Rem;

  if (u32Rem >= DM_FRAME_HEAD)
  {
    dm_frame_head_st stHead;
    if (0 == dm_frame_get(pu8Tail, &stHead))
    {
      uint32 u32Want = dm_frame_head_bytes(&stHead) + stHead.u32Len;
      u32Cap = (u32Want <= DM__STREAM_SCRATCH_SIZE) ? u32Want : DM__STREAM_SCRATCH_SIZE;
      if (u32Cap < u32Rem)
      {
        u32Cap = u32Rem;
      }
    }
  }
  pstRx->pu8Half = (uint8 *)dm_malloc_tag((size_t)u32Cap, DM_MEM_TAG_LINK_RX);
  if (NULL == pstRx->pu8Half)
  {
    return DM_ALLOC;
  }
  memcpy(pstRx->pu8Half, pu8Tail, (size_t)u32Rem);
  pstRx->u32HalfLen = u32Rem;
  pstRx->u32HalfCap = u32Cap;
  return DM_SUCCESS;
}

static inline int dm__stream_rx_grow_half(dm_io dm__stream_rx_st *pstRx, dm_in uint32 u32Need)
{
  uint32 u32NewCap = u32Need;
  uint8 *pu8New = NULL;

  if (u32Need <= pstRx->u32HalfCap)
  {
    return DM_SUCCESS;
  }
  if ((pstRx->u32HalfCap > 0u) && (pstRx->u32HalfCap <= (DM__STREAM_HALF_CAP_MAX / 2u)) &&
      ((pstRx->u32HalfCap * 2u) > u32NewCap))
  {
    u32NewCap = pstRx->u32HalfCap * 2u;
  }
  if (u32NewCap > DM__STREAM_HALF_CAP_MAX)
  {
    u32NewCap = DM__STREAM_HALF_CAP_MAX;
  }
  pu8New = (uint8 *)dm_realloc_tag(pstRx->pu8Half, (size_t)u32NewCap);
  if (NULL == pu8New)
  {
    return DM_ALLOC;
  }
  pstRx->pu8Half = pu8New;
  pstRx->u32HalfCap = u32NewCap;
  return DM_SUCCESS;
}

static inline int dm__stream_rx_feed(dm_in const dm__stream_rx_ctx_st *pstCtx,
                                     dm_in const uint8 *pu8In, dm_in uint32 u32NRead)
{
  dm__stream_rx_st *pstRx = pstCtx->pstRx;
  uint32 u32Consumed = 0u;
  uint32 u32Rem = 0u;
  int iRc = DM_SUCCESS;

  if (0u == pstRx->u32HalfLen)
  {
    iRc = dm__stream_parse_buf(pstCtx, pu8In, u32NRead, &u32Consumed);
    if ((DM_SUCCESS != iRc) || (0u != pstRx->u8Closing))
    {
      return iRc;
    }
    u32Rem = u32NRead - u32Consumed;
    if (0u == u32Rem)
    {
      return DM_SUCCESS;
    }
    return dm__stream_rx_save_tail(pstRx, pu8In + u32Consumed, u32Rem);
  }

  if (u32NRead > (DM__STREAM_HALF_CAP_MAX - pstRx->u32HalfLen))
  {
    return DM_LINK_ERR_WIRE;
  }
  iRc = dm__stream_rx_grow_half(pstRx, pstRx->u32HalfLen + u32NRead);
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  memcpy(pstRx->pu8Half + pstRx->u32HalfLen, pu8In, (size_t)u32NRead);
  pstRx->u32HalfLen += u32NRead;

  iRc = dm__stream_parse_buf(pstCtx, pstRx->pu8Half, pstRx->u32HalfLen, &u32Consumed);
  if ((DM_SUCCESS != iRc) || (0u != pstRx->u8Closing))
  {
    return iRc;
  }
  u32Rem = pstRx->u32HalfLen - u32Consumed;
  if (0u == u32Rem)
  {
    dm__stream_rx_free(pstRx);
    return DM_SUCCESS;
  }
  if (u32Consumed > 0u)
  {
    memmove(pstRx->pu8Half, pstRx->pu8Half + u32Consumed, (size_t)u32Rem);
    pstRx->u32HalfLen = u32Rem;
  }
  if ((pstRx->u32HalfCap > DM__STREAM_SCRATCH_SIZE) && (u32Rem <= DM__STREAM_HALF_SHRINK_MAX))
  {
    uint8 *pu8Small = (uint8 *)dm_malloc_tag(DM__STREAM_HALF_SHRINK_MAX, DM_MEM_TAG_LINK_RX);
    if (NULL != pu8Small)
    {
      memcpy(pu8Small, pstRx->pu8Half, (size_t)u32Rem);
      dm_free_tag(pstRx->pu8Half);
      pstRx->pu8Half = pu8Small;
      pstRx->u32HalfCap = DM__STREAM_HALF_SHRINK_MAX;
    }
  }
  return DM_SUCCESS;
}

static inline void dm__stream_on_write_done(dm_in dm_write_st *pstReq, dm_in int iStatus)
{
  dm__stream_write_st *pstWrite = (dm__stream_write_st *)pstReq->data;
  (void)iStatus;
  if (NULL != pstWrite)
  {
    dm_free_tag(pstWrite);
  }
  return;
}

static inline int dm__stream_write_async(dm_io dm_stream_st *pstStream, dm_in const uint8 *pu8A,
                                         dm_in uint32 u32LenA, dm_in const uint8 *pu8B,
                                         dm_in uint32 u32LenB)
{
  uint32 u32Total = u32LenA + u32LenB;
  dm__stream_write_st *pstWrite = NULL;
  dm_buf_st stBuf;
  int iRc = DM_SUCCESS;

  pstWrite = (dm__stream_write_st *)dm_malloc_tag(sizeof(dm__stream_write_st) + (size_t)u32Total,
                                                  DM_MEM_TAG_LINK_TX);
  if (NULL == pstWrite)
  {
    return DM_ALLOC;
  }
  memset(&pstWrite->stReq, 0, sizeof(pstWrite->stReq));
  if (u32LenA > 0u)
  {
    memcpy(pstWrite->au8Data, pu8A, (size_t)u32LenA);
  }
  if (u32LenB > 0u)
  {
    memcpy(pstWrite->au8Data + u32LenA, pu8B, (size_t)u32LenB);
  }
  stBuf = dm_buf_init((char *)pstWrite->au8Data, u32Total);
  pstWrite->stReq.data = pstWrite;

  iRc = dm_write(&pstWrite->stReq, pstStream, &stBuf, 1u, dm__stream_on_write_done);
  if (DM_SUCCESS != iRc)
  {
    dm_free_tag(pstWrite);
    return iRc;
  }
  return DM_SUCCESS;
}

/* 0 分配快路径（写队列空且 <=4KB 走 dm_try_write）+ 4MB 背压 + 柔性数组慢路径 */
static inline int dm__stream_write_raw(dm_io dm_stream_st *pstStream, dm_in const uint8 *pu8A,
                                       dm_in uint32 u32LenA, dm_in const uint8 *pu8B,
                                       dm_in uint32 u32LenB)
{
  uint32 u32Total = 0u;

  if (pstStream->write_queue_size >= DM__STREAM_TX_HIGH_WATER)
  {
    return DM_BUSY;
  }
  if (u32LenB > (UINT_MAX - u32LenA))
  {
    return DM_RANGE;
  }
  u32Total = u32LenA + u32LenB;
  if (0u == u32Total)
  {
    return DM_SUCCESS;
  }
  if ((0u == pstStream->write_queue_size) && (u32Total <= DM__STREAM_TX_FAST_MAX))
  {
    uint8 au8Stack[DM__STREAM_TX_FAST_MAX];
    dm_buf_st stBuf;
    int iSent = 0;
    uint32 u32Skip = 0u;

    if (u32LenA > 0u)
    {
      memcpy(au8Stack, pu8A, (size_t)u32LenA);
    }
    if (u32LenB > 0u)
    {
      memcpy(au8Stack + u32LenA, pu8B, (size_t)u32LenB);
    }
    stBuf = dm_buf_init((char *)au8Stack, u32Total);
    iSent = dm_try_write(pstStream, &stBuf, 1u);
    if (iSent == (int)u32Total)
    {
      return DM_SUCCESS;
    }
    if (iSent >= 0)
    {
      u32Skip = (uint32)iSent;
    }
    else if (DM_EAGAIN != iSent)
    {
      return iSent;
    }
    return dm__stream_write_async(pstStream, au8Stack + u32Skip, u32Total - u32Skip, NULL, 0u);
  }
  return dm__stream_write_async(pstStream, pu8A, u32LenA, pu8B, u32LenB);
}

static inline int dm__stream_send_msg(dm_io dm_stream_st *pstStream,
                                      dm_in const dm_link_out_msg_st *pstOut)
{
  uint8 au8Head[DM_FRAME_HEAD];
  int iRc = dm__stream_encode_head(pstOut, au8Head);

  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  return dm__stream_write_raw(pstStream, au8Head, DM_FRAME_HEAD, pstOut->pu8Body,
                              pstOut->u32BodyLen);
}

#endif /* DM_LINK_PROTO_STREAM_H */
