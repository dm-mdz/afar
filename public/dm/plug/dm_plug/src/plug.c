/**
 ******************************************************************************
 * @file    plug.c
 * @brief   dm 外部插件方案 A 实现：纯 libc 16B 可扩展复用帧引擎、全双工三路分流与 O(1) 代次表。
 ******************************************************************************
 */

#include <plug.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DM_PLUG_SLOT_BITS 6u
#define DM_PLUG_SLOT_MASK (DM_PLUG_PENDING_MAX - 1u)
#define DM_PLUG_GEN_MASK 0x03FFFFFFu

_Static_assert((DM_PLUG_PENDING_MAX == (1u << DM_PLUG_SLOT_BITS)),
               "DM_PLUG_PENDING_MAX must equal 1 << DM_PLUG_SLOT_BITS");

typedef struct dm__plug_pending
{
  int bUsed;
  uint32 u32Gen;
  uint32 u32ReqID;
  dm_plug_resp_cb pfOnResp;
  void *pvUserdata;
} dm__plug_pending_st;

struct dm_plug
{
  dm_plug_transport_st stTransport;
  int bConnected;
  uint32 u32SessionGen;
  uint32 u32NextSlot;
  uint32 u32InOnBytes;
  dm__plug_pending_st aPending[DM_PLUG_PENDING_MAX];
  uint8 *pu8Rx;
  size_t uRxOff;
  size_t uRxLen;
  size_t uRxCap;
  uint8 *pu8PendRx;
  size_t uPendLen;
  size_t uPendCap;
};

/* ---- 半包重组与重入暂存缓冲管理 ---- */

static void dm__plug_rx_reset(dm_io dm_plug_t *pstCtx)
{
  if (NULL != pstCtx->pu8Rx)
  {
    free(pstCtx->pu8Rx);
    pstCtx->pu8Rx = NULL;
  }
  pstCtx->uRxOff = 0u;
  pstCtx->uRxLen = 0u;
  pstCtx->uRxCap = 0u;
  return;
}

static void dm__plug_pend_rx_reset(dm_io dm_plug_t *pstCtx)
{
  if (NULL != pstCtx->pu8PendRx)
  {
    free(pstCtx->pu8PendRx);
    pstCtx->pu8PendRx = NULL;
  }
  pstCtx->uPendLen = 0u;
  pstCtx->uPendCap = 0u;
  return;
}

static int dm__plug_pend_rx_append(dm_io dm_plug_t *pstCtx, dm_in const uint8 *pu8In,
                                   dm_in size_t uLen)
{
  size_t uNeed = 0u;

  if (uLen > (((size_t)-1) - pstCtx->uPendLen))
  {
    return DM_PLUG_ERR_WIRE;
  }
  uNeed = pstCtx->uPendLen + uLen;
  if (uNeed > pstCtx->uPendCap)
  {
    size_t uNewCap = (pstCtx->uPendCap > 0u) ? pstCtx->uPendCap : 256u;
    uint8 *pu8New = NULL;
    while (uNewCap < uNeed)
    {
      if (uNewCap > (((size_t)-1) / 2u))
      {
        uNewCap = uNeed;
        break;
      }
      uNewCap *= 2u;
    }
    pu8New = (uint8 *)realloc(pstCtx->pu8PendRx, uNewCap);
    if (NULL == pu8New)
    {
      return DM_PLUG_ERR_QUEUE;
    }
    pstCtx->pu8PendRx = pu8New;
    pstCtx->uPendCap = uNewCap;
  }
  memcpy(pstCtx->pu8PendRx + pstCtx->uPendLen, pu8In, uLen);
  pstCtx->uPendLen = uNeed;
  return DM_PLUG_OK;
}

static int dm__plug_rx_ensure(dm_io dm_plug_t *pstCtx, dm_in size_t uNeed)
{
  size_t uNewCap = 0u;
  uint8 *pu8New = NULL;
  size_t uMaxFrame = (size_t)(DM_FRAME_HLEN_MAX * 4u) + (size_t)DM_PLUG_FRAME_MAX;

  if (uNeed <= pstCtx->uRxCap)
  {
    return DM_PLUG_OK;
  }
  uNewCap = (pstCtx->uRxCap > 0u) ? pstCtx->uRxCap : 256u;
  while (uNewCap < uNeed)
  {
    if (uNewCap > uMaxFrame)
    {
      uNewCap = uNeed;
      break;
    }
    uNewCap *= 2u;
  }
  pu8New = (uint8 *)realloc(pstCtx->pu8Rx, uNewCap);
  if (NULL == pu8New)
  {
    return DM_PLUG_ERR_QUEUE;
  }
  pstCtx->pu8Rx = pu8New;
  pstCtx->uRxCap = uNewCap;
  return DM_PLUG_OK;
}

/* ---- O(1) 代次在途请求表 ---- */

static dm__plug_pending_st *dm__plug_pend_acquire(dm_io dm_plug_t *pstCtx,
                                                  dm_in dm_plug_resp_cb pfOnResp,
                                                  dm_in void *pvUserdata)
{
  uint32 u32I = 0u;

  for (u32I = 0u; u32I < DM_PLUG_PENDING_MAX; u32I++)
  {
    uint32 u32Slot = (pstCtx->u32NextSlot + u32I) & DM_PLUG_SLOT_MASK;
    dm__plug_pending_st *pstPending = &pstCtx->aPending[u32Slot];

    if (pstPending->bUsed)
    {
      continue;
    }
    pstPending->u32Gen = (pstPending->u32Gen + 1u) & DM_PLUG_GEN_MASK;
    if (0u == pstPending->u32Gen)
    {
      pstPending->u32Gen = 1u;
    }
    pstPending->u32ReqID = (pstPending->u32Gen << DM_PLUG_SLOT_BITS) | u32Slot;
    pstPending->bUsed = 1;
    pstPending->pfOnResp = pfOnResp;
    pstPending->pvUserdata = pvUserdata;
    pstCtx->u32NextSlot = (u32Slot + 1u) & DM_PLUG_SLOT_MASK;
    return pstPending;
  }
  return NULL;
}

typedef struct dm__plug_fail_item
{
  dm_plug_resp_cb pfOnResp;
  void *pvUserdata;
} dm__plug_fail_item_st;

static void dm__plug_pend_fail_all(dm_io dm_plug_t *pstCtx, dm_in int iErr)
{
  dm__plug_fail_item_st aItems[DM_PLUG_PENDING_MAX];
  uint32 u32Count = 0u;
  uint32 u32Idx = 0u;

  for (u32Idx = 0u; u32Idx < DM_PLUG_PENDING_MAX; u32Idx++)
  {
    dm__plug_pending_st *pstPending = &pstCtx->aPending[u32Idx];
    if (!pstPending->bUsed)
    {
      continue;
    }
    aItems[u32Count].pfOnResp = pstPending->pfOnResp;
    aItems[u32Count].pvUserdata = pstPending->pvUserdata;
    u32Count++;
    pstPending->bUsed = 0;
  }
  for (u32Idx = 0u; u32Idx < u32Count; u32Idx++)
  {
    if (NULL != aItems[u32Idx].pfOnResp)
    {
      aItems[u32Idx].pfOnResp(aItems[u32Idx].pvUserdata, iErr, NULL, 0u);
    }
  }
  return;
}

/* ---- 两段零拷贝发送 ---- */

static int dm__plug_send_raw(dm_io dm_plug_t *pstCtx, dm_in const dm_frame_head_st *pstHead,
                             dm_in const void *pvBody, dm_in size_t uBodyLen)
{
  uint8 au8Head[DM_PLUG_FRAME_HEAD];

  if (0 != dm_frame_put(au8Head, pstHead))
  {
    return DM_PLUG_ERR_ARG;
  }
  if (0 != pstCtx->stTransport.pfSend(pstCtx->stTransport.pvUserdata, au8Head, sizeof(au8Head),
                                      pvBody, uBodyLen))
  {
    return DM_PLUG_ERR_NOT_CON;
  }
  return DM_PLUG_OK;
}

/* ---- 全双工三路分流（RESP / REQ / NOTIFY） ---- */

static void dm__plug_on_frame(dm_io dm_plug_t *pstCtx, dm_in const dm_frame_head_st *pstHead,
                              dm_in const uint8 *pu8Payload, dm_in size_t uPayloadLen)
{
  if ((uint8)DM_FRAME_T_RESP == pstHead->u8Type)
  {
    uint32 u32ReqID = pstHead->u.stResp.u32ReqID;
    dm__plug_pending_st *pstPending = NULL;
    dm_plug_resp_cb pfOnResp = NULL;
    void *pvUserdata = NULL;

    if (0u == u32ReqID)
    {
      return;
    }
    pstPending = &pstCtx->aPending[u32ReqID & DM_PLUG_SLOT_MASK];
    if ((!pstPending->bUsed) || (pstPending->u32ReqID != u32ReqID))
    {
      return; /* 迟到或已取消的响应静默丢弃 */
    }
    pfOnResp = pstPending->pfOnResp;
    pvUserdata = pstPending->pvUserdata;
    pstPending->bUsed = 0; /* 先摘槽再回调防重入 */
    if (NULL != pfOnResp)
    {
      pfOnResp(pvUserdata, (int)pstHead->u.stResp.i32Status, (uPayloadLen > 0u) ? pu8Payload : NULL,
               uPayloadLen);
    }
    return;
  }

  if ((uint8)DM_FRAME_T_REQ == pstHead->u8Type)
  {
    if (NULL != pstCtx->stTransport.pfOnReq)
    {
      dm_plug_in_req_st stReq;
      memset(&stReq, 0, sizeof(stReq));
      stReq.u16OpID = pstHead->u.stReq.u16OpID;
      stReq.u16SubOp = pstHead->u.stReq.u16SubOp;
      stReq.u8Flag = pstHead->u8Flag;
      stReq.u32ReqID = pstHead->u.stReq.u32ReqID;
      stReq.pu8Data = (uPayloadLen > 0u) ? pu8Payload : NULL;
      stReq.uLen = uPayloadLen;
      pstCtx->stTransport.pfOnReq(pstCtx->stTransport.pvUserdata, &stReq);
    }
    else
    {
      /* 未设反向请求处理器时自动快回 UNSUP，绝不让 DM 端死等超时 */
      (void)dm_plug_response(pstCtx, pstHead->u.stReq.u32ReqID, DM_PLUG_ERR_UNSUP, NULL, 0u);
    }
    return;
  }

  if (((uint8)DM_FRAME_T_NOTIFY == pstHead->u8Type) && (NULL != pstCtx->stTransport.pfOnNotify))
  {
    dm_plug_notify_st stNote;
    memset(&stNote, 0, sizeof(stNote));
    stNote.u16TopicID = pstHead->u.stNotify.u16TopicID;
    stNote.u16SubID = pstHead->u.stNotify.u16SubID;
    stNote.u32Seq = pstHead->u.stNotify.u32Seq;
    stNote.pu8Data = (uPayloadLen > 0u) ? pu8Payload : NULL;
    stNote.uLen = uPayloadLen;
    pstCtx->stTransport.pfOnNotify(pstCtx->stTransport.pvUserdata, &stNote);
  }
  return;
}

static void dm__plug_wire_error(dm_io dm_plug_t *pstCtx, dm_in int iErr)
{
  pstCtx->u32SessionGen++;
  dm__plug_rx_reset(pstCtx);
  dm__plug_pend_rx_reset(pstCtx);
  if (NULL != pstCtx->stTransport.pfOnWireError)
  {
    pstCtx->stTransport.pfOnWireError(pstCtx->stTransport.pvUserdata, iErr);
  }
  return;
}

/* ---- 生命周期 ---- */

dm_plug_t *dm_plug_create(dm_in const dm_plug_transport_st *pstTransport)
{
  dm_plug_t *pstCtx = NULL;

  if ((NULL == pstTransport) || (NULL == pstTransport->pfSend))
  {
    return NULL;
  }
  pstCtx = (dm_plug_t *)calloc(1u, sizeof(*pstCtx));
  if (NULL == pstCtx)
  {
    return NULL;
  }
  pstCtx->stTransport = *pstTransport;
  return pstCtx;
}

void dm_plug_destroy(dm_io dm_plug_t *pstCtx)
{
  if (NULL == pstCtx)
  {
    return;
  }
  dm__plug_rx_reset(pstCtx);
  dm__plug_pend_rx_reset(pstCtx);
  free(pstCtx);
  return;
}

int dm_plug_on_connected(dm_io dm_plug_t *pstCtx)
{
  if (NULL == pstCtx)
  {
    return DM_PLUG_ERR_ARG;
  }
  pstCtx->u32SessionGen++;
  dm__plug_rx_reset(pstCtx);
  dm__plug_pend_rx_reset(pstCtx);
  pstCtx->bConnected = 1;
  return DM_PLUG_OK;
}

void dm_plug_on_disconnected(dm_io dm_plug_t *pstCtx)
{
  if (NULL == pstCtx)
  {
    return;
  }
  pstCtx->bConnected = 0;
  pstCtx->u32SessionGen++;
  dm__plug_rx_reset(pstCtx);
  dm__plug_pend_rx_reset(pstCtx);
  dm__plug_pend_fail_all(pstCtx, DM_PLUG_ERR_NOT_CON);
  return;
}

int dm_plug_is_connected(dm_in const dm_plug_t *pstCtx)
{
  return (NULL != pstCtx) ? pstCtx->bConnected : 0;
}

/* ---- 收帧引擎（hlen*4 自动跳扩展头 + 原地 0 拷贝快路径 + 按需半包重组） ---- */

static void dm__plug_stash_tail(dm_io dm_plug_t *pstCtx, dm_in const uint8 *pu8Tail,
                                dm_in size_t uTailLen)
{
  size_t uWant = uTailLen;

  if (uTailLen >= (size_t)DM_PLUG_FRAME_HEAD)
  {
    dm_frame_head_st stHead;
    if (0 == dm_frame_get(pu8Tail, &stHead))
    {
      uWant = (size_t)dm_frame_head_bytes(&stHead) + (size_t)stHead.u32Len;
      if (uWant > 65536u)
      {
        uWant = (uTailLen > 65536u) ? uTailLen : 65536u;
      }
    }
  }
  if (DM_PLUG_OK != dm__plug_rx_ensure(pstCtx, uWant))
  {
    dm__plug_wire_error(pstCtx, DM_PLUG_ERR_QUEUE);
    return;
  }
  memcpy(pstCtx->pu8Rx, pu8Tail, uTailLen);
  pstCtx->uRxOff = 0u;
  pstCtx->uRxLen = uTailLen;
  return;
}

static void dm__plug_on_bytes_fast(dm_io dm_plug_t *pstCtx, dm_in const uint8 *pu8In,
                                   dm_in size_t uLen, dm_in uint32 u32SavedGen)
{
  size_t uLeft = uLen;

  while (uLeft > 0u)
  {
    dm_frame_head_st stHead;
    size_t uHeadBytes = 0u;
    size_t uFrameLen = 0u;
    const uint8 *pu8Payload = NULL;

    if (uLeft < (size_t)DM_PLUG_FRAME_HEAD)
    {
      dm__plug_stash_tail(pstCtx, pu8In, uLeft);
      return;
    }
    if ((0 != dm_frame_get(pu8In, &stHead)) || (stHead.u32Len > DM_PLUG_FRAME_MAX))
    {
      dm__plug_wire_error(pstCtx, DM_PLUG_ERR_WIRE);
      return;
    }
    uHeadBytes = (size_t)dm_frame_head_bytes(&stHead);
    uFrameLen = uHeadBytes + (size_t)stHead.u32Len;
    if (uLeft < uFrameLen)
    {
      dm__plug_stash_tail(pstCtx, pu8In, uLeft);
      return;
    }
    pu8Payload = pu8In + uHeadBytes;
    pu8In += uFrameLen;
    uLeft -= uFrameLen;
    dm__plug_on_frame(pstCtx, &stHead, pu8Payload, (size_t)stHead.u32Len);
    if (pstCtx->u32SessionGen != u32SavedGen)
    {
      return;
    }
  }
  return;
}

static void dm__plug_on_bytes_half(dm_io dm_plug_t *pstCtx, dm_in const uint8 *pu8In,
                                   dm_in size_t uLen, dm_in uint32 u32SavedGen)
{
  size_t uNeed = 0u;

  if (0u != pstCtx->uRxOff)
  {
    if (0u != pstCtx->uRxLen)
    {
      memmove(pstCtx->pu8Rx, pstCtx->pu8Rx + pstCtx->uRxOff, pstCtx->uRxLen);
    }
    pstCtx->uRxOff = 0u;
  }
  if (uLen > (((size_t)-1) - pstCtx->uRxLen))
  {
    dm__plug_wire_error(pstCtx, DM_PLUG_ERR_WIRE);
    return;
  }
  uNeed = pstCtx->uRxLen + uLen;
  if (DM_PLUG_OK != dm__plug_rx_ensure(pstCtx, uNeed))
  {
    dm__plug_wire_error(pstCtx, DM_PLUG_ERR_QUEUE);
    return;
  }
  memcpy(pstCtx->pu8Rx + pstCtx->uRxLen, pu8In, uLen);
  pstCtx->uRxLen = uNeed;

  for (;;)
  {
    dm_frame_head_st stHead;
    size_t uHeadBytes = 0u;
    size_t uFrameLen = 0u;
    const uint8 *pu8Hdr = NULL;
    const uint8 *pu8Payload = NULL;

    if (pstCtx->uRxLen < (size_t)DM_PLUG_FRAME_HEAD)
    {
      break;
    }
    pu8Hdr = pstCtx->pu8Rx + pstCtx->uRxOff;
    if ((0 != dm_frame_get(pu8Hdr, &stHead)) || (stHead.u32Len > DM_PLUG_FRAME_MAX))
    {
      dm__plug_wire_error(pstCtx, DM_PLUG_ERR_WIRE);
      return;
    }
    uHeadBytes = (size_t)dm_frame_head_bytes(&stHead);
    uFrameLen = uHeadBytes + (size_t)stHead.u32Len;
    if (pstCtx->uRxLen < uFrameLen)
    {
      break;
    }
    pu8Payload = pu8Hdr + uHeadBytes;
    pstCtx->uRxOff += uFrameLen;
    pstCtx->uRxLen -= uFrameLen;
    dm__plug_on_frame(pstCtx, &stHead, pu8Payload, (size_t)stHead.u32Len);
    if (pstCtx->u32SessionGen != u32SavedGen)
    {
      return;
    }
  }
  if (0u == pstCtx->uRxLen)
  {
    dm__plug_rx_reset(pstCtx);
  }
  return;
}

static void dm__plug_feed_chunk(dm_io dm_plug_t *pstCtx, dm_in const uint8 *pu8Data,
                                dm_in size_t uLen)
{
  uint32 u32SavedGen = pstCtx->u32SessionGen;

  if (0u == pstCtx->uRxLen)
  {
    dm__plug_on_bytes_fast(pstCtx, pu8Data, uLen, u32SavedGen);
  }
  else
  {
    dm__plug_on_bytes_half(pstCtx, pu8Data, uLen, u32SavedGen);
  }
  return;
}

size_t dm_plug_on_bytes(dm_io dm_plug_t *pstCtx, dm_in const void *pvData, dm_in size_t uLen)
{
  if ((NULL == pstCtx) || (NULL == pvData) || (0u == uLen))
  {
    return 0u;
  }
  if (pstCtx->u32InOnBytes > 0u)
  {
    int iRc = dm__plug_pend_rx_append(pstCtx, (const uint8 *)pvData, uLen);
    if (DM_PLUG_OK != iRc)
    {
      dm__plug_wire_error(pstCtx, iRc);
      return 0u;
    }
    return uLen;
  }

  pstCtx->u32InOnBytes++;
  dm__plug_feed_chunk(pstCtx, (const uint8 *)pvData, uLen);
  while (pstCtx->uPendLen > 0u)
  {
    uint8 *pu8Pend = pstCtx->pu8PendRx;
    size_t uPendLen = pstCtx->uPendLen;

    pstCtx->pu8PendRx = NULL;
    pstCtx->uPendLen = 0u;
    pstCtx->uPendCap = 0u;
    dm__plug_feed_chunk(pstCtx, pu8Pend, uPendLen);
    free(pu8Pend);
  }
  pstCtx->u32InOnBytes--;
  return uLen;
}

/* ---- 全双工收发 API ---- */

int dm_plug_request(dm_io dm_plug_t *pstCtx, dm_in const dm_plug_req_opt_st *pstOpt,
                    dm_out uint32 *pu32ReqID)
{
  dm__plug_pending_st *pstPending = NULL;
  dm_frame_head_st stHead;
  int iRet = DM_PLUG_OK;

  if ((NULL == pstCtx) || (NULL == pstOpt) || (0u == pstOpt->u16OpID) || (NULL == pstOpt->pfOnResp))
  {
    return DM_PLUG_ERR_ARG;
  }
  if ((0u != pstOpt->uBodyLen) && (NULL == pstOpt->pvBody))
  {
    return DM_PLUG_ERR_ARG;
  }
  if (pstOpt->uBodyLen > (size_t)DM_PLUG_FRAME_MAX)
  {
    return DM_PLUG_ERR_ARG;
  }
  if (0u != ((uint)pstOpt->u8Flag & (~(uint)DM_FRAME_F_SENSITIVE)))
  {
    return DM_PLUG_ERR_ARG;
  }
  if (!pstCtx->bConnected)
  {
    return DM_PLUG_ERR_NOT_CON;
  }
  pstPending = dm__plug_pend_acquire(pstCtx, pstOpt->pfOnResp, pstOpt->pvUserdata);
  if (NULL == pstPending)
  {
    return DM_PLUG_ERR_QUEUE;
  }
  if (NULL != pu32ReqID)
  {
    *pu32ReqID = pstPending->u32ReqID;
  }

  memset(&stHead, 0, sizeof(stHead));
  stHead.u16Magic = (uint16)DM_FRAME_MAGIC;
  stHead.u8Ver = (uint8)DM_FRAME_VER;
  stHead.u8Hlen = (uint8)DM_FRAME_HLEN_MIN;
  stHead.u8Type = (uint8)DM_FRAME_T_REQ;
  stHead.u8Flag = pstOpt->u8Flag;
  stHead.u.stReq.u16OpID = pstOpt->u16OpID;
  stHead.u.stReq.u16SubOp = pstOpt->u16SubOp;
  stHead.u.stReq.u32ReqID = pstPending->u32ReqID;
  stHead.u32Len = (uint32)pstOpt->uBodyLen;

  iRet = dm__plug_send_raw(pstCtx, &stHead, pstOpt->pvBody, pstOpt->uBodyLen);
  if (DM_PLUG_OK != iRet)
  {
    if (pstPending->bUsed && (pstPending->u32ReqID == stHead.u.stReq.u32ReqID))
    {
      pstPending->bUsed = 0;
    }
    if (NULL != pu32ReqID)
    {
      *pu32ReqID = 0u;
    }
  }
  return iRet;
}

int dm_plug_request_cancel(dm_io dm_plug_t *pstCtx, dm_in uint32 u32ReqID)
{
  dm__plug_pending_st *pstPending = NULL;

  if ((NULL == pstCtx) || (0u == u32ReqID))
  {
    return DM_PLUG_ERR_ARG;
  }
  pstPending = &pstCtx->aPending[u32ReqID & DM_PLUG_SLOT_MASK];
  if ((!pstPending->bUsed) || (pstPending->u32ReqID != u32ReqID))
  {
    return DM_PLUG_ERR_ARG;
  }
  pstPending->bUsed = 0;
  return DM_PLUG_OK;
}

int dm_plug_response(dm_io dm_plug_t *pstCtx, dm_in uint32 u32ReqID, dm_in int iStatus,
                     dm_in const void *pvBody, dm_in size_t uBodyLen)
{
  dm_frame_head_st stHead;

  if ((NULL == pstCtx) || ((0u != uBodyLen) && (NULL == pvBody)) ||
      (uBodyLen > (size_t)DM_PLUG_FRAME_MAX))
  {
    return DM_PLUG_ERR_ARG;
  }
  if (!pstCtx->bConnected)
  {
    return DM_PLUG_ERR_NOT_CON;
  }
  memset(&stHead, 0, sizeof(stHead));
  stHead.u16Magic = (uint16)DM_FRAME_MAGIC;
  stHead.u8Ver = (uint8)DM_FRAME_VER;
  stHead.u8Hlen = (uint8)DM_FRAME_HLEN_MIN;
  stHead.u8Type = (uint8)DM_FRAME_T_RESP;
  stHead.u.stResp.i32Status = (int32)iStatus;
  stHead.u.stResp.u32ReqID = u32ReqID;
  stHead.u32Len = (uint32)uBodyLen;
  return dm__plug_send_raw(pstCtx, &stHead, pvBody, uBodyLen);
}

int dm_plug_notify(dm_io dm_plug_t *pstCtx, dm_in uint16 u16TopicID, dm_in const void *pvData,
                   dm_in size_t uLen)
{
  dm_frame_head_st stHead;

  if ((NULL == pstCtx) || (0u == u16TopicID) || ((0u != uLen) && (NULL == pvData)) ||
      (uLen > (size_t)DM_PLUG_FRAME_MAX))
  {
    return DM_PLUG_ERR_ARG;
  }
  if (!pstCtx->bConnected)
  {
    return DM_PLUG_ERR_NOT_CON;
  }
  memset(&stHead, 0, sizeof(stHead));
  stHead.u16Magic = (uint16)DM_FRAME_MAGIC;
  stHead.u8Ver = (uint8)DM_FRAME_VER;
  stHead.u8Hlen = (uint8)DM_FRAME_HLEN_MIN;
  stHead.u8Type = (uint8)DM_FRAME_T_NOTIFY;
  stHead.u.stNotify.u16TopicID = u16TopicID;
  stHead.u.stNotify.u16SubID = 0u;
  stHead.u.stNotify.u32Seq = 0u;
  stHead.u32Len = (uint32)uLen;
  return dm__plug_send_raw(pstCtx, &stHead, pvData, uLen);
}

int dm_plug_errno_str(dm_in int iErr, dm_out char *pcBuf, dm_in size_t uCap)
{
  const char *pc = NULL;

  if ((NULL == pcBuf) || (0u == uCap))
  {
    return 0;
  }
  switch (iErr)
  {
  case DM_PLUG_OK:
    pc = "ok";
    break;
  case DM_PLUG_ERR_TIMEOUT:
    pc = "plugin request timeout";
    break;
  case DM_PLUG_ERR_NOT_CON:
    pc = "plugin not connected";
    break;
  case DM_PLUG_ERR_ARG:
    pc = "plugin invalid argument";
    break;
  case DM_PLUG_ERR_QUEUE:
    pc = "plugin resource exhausted";
    break;
  case DM_PLUG_ERR_WIRE:
    pc = "plugin wire frame error";
    break;
  case DM_PLUG_ERR_UNSUP:
    pc = "plugin reverse request unsupported";
    break;
  case DM_PLUG_ERR_TLS:
    pc = "plugin tls error";
    break;
  case DM_PLUG_ERR_BUSY:
    pc = "plugin busy";
    break;
  default:
    pc = "unknown error";
    break;
  }
  (void)snprintf(pcBuf, uCap, "%s", pc);
  return (int)strlen(pcBuf);
}
