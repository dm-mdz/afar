/**
 ******************************************************************************
 * @file    udp.c
 * @brief   dm 内置 UDP(2) 数据报传输协议插件（一包一帧 0 半包 + 65507B 上限 +
 *          共享句柄 u32InFlight 保护 + pfStopEp 清理虚拟对端 + 60s 共享 timer 空闲老化）。
 ******************************************************************************
 */

#define DM_LOG_MOD "link.udp"
#include "../link_internal.h"
#include <dm.h>
#include <dm/frame.h>
#include <dm/link.h>
#include <dm/list.h>
#include <dm/log.h>
#include <dm/mem.h>

#include <string.h> /* memset / memcpy / memcmp / strchr */

#define DM__UDP_SCRATCH_SIZE 65536u
#define DM__UDP_TOTAL_MAX 65507u
#define DM__UDP_TX_FAST_MAX 4096u
#define DM__UDP_IDLE_DEFAULT_MS 60000u

typedef struct dm__udp_ep
{
  dm_udp_st stUdp;
  dm_loop_st *pstLoop;
  const dm_link_proto_up_st *pstUp;
  dm_list_st stPeers;
  uint32 u32InFlight;
  uint8 u8Stopping;
} dm__udp_ep_st;

typedef struct dm__udp_conn
{
  dm_udp_st stUdp;                /* 仅 u8OwnsUdp==1 时启用（客户端外呼句柄） */
  dm_list_node_st stEpNode;       /* 挂在 pstEp->stPeers（仅服务端虚拟对端） */
  dm_list_node_st stIdleNode;     /* 挂在全局 g_stUdpIdleList（仅服务端虚拟对端） */
  struct sockaddr_storage stAddr; /* 对端地址 */
  dm__udp_ep_st *pstEp;           /* 所属共享监听端点（仅 u8OwnsUdp==0 有效） */
  const dm_link_proto_up_st *pstUp;
  dm_conn_id_t u64ConnID;
  uint64 u64LastActiveMs;
  uint32 u32InFlight; /* 仅 u8OwnsUdp==1 使用 */
  uint8 u8OwnsUdp;    /* 1=客户端独立句柄；0=服务端共享端点虚拟对端 */
  uint8 u8InIdleList;
  uint8 u8Closing;
  uint8 u8InOpen; /* 1=正在 pfOnOpen 回调中，延迟同步 close 的释放与 pfOnClose */
} dm__udp_conn_st;

typedef struct dm__udp_send_req
{
  dm_udp_send_st stReq;
  dm__udp_ep_st *pstEp;
  dm__udp_conn_st *pstOwnConn;
  uint8 au8Data[];
} dm__udp_send_req_st;

static uint8 g_au8UdpScratch[DM__UDP_SCRATCH_SIZE];
static dm_list_st g_stUdpIdleList;
static uint8 g_u8UdpIdleListInit = 0u;
static dm_timer_st *g_pstUdpAgingTimer = NULL;
static uint64 g_u64UdpIdleMs = DM__UDP_IDLE_DEFAULT_MS;

static void dm__udp_aging_refresh(void);

static void dm__udp_on_timer_close(dm_in dm_handle_st *pstHandle)
{
  dm_free_tag(pstHandle);
  return;
}

static void dm__udp_ensure_idle_list(void)
{
  if (0u == g_u8UdpIdleListInit)
  {
    dm_list_init(&g_stUdpIdleList);
    g_u8UdpIdleListInit = 1u;
  }
  return;
}

static int dm__udp_parse_addr(dm_in const char *pcAddr, dm_in uint16 u16Port,
                              dm_out struct sockaddr_storage *pstOut, dm_out int *piIsV6)
{
  const char *pcUse = ((NULL != pcAddr) && ('\0' != pcAddr[0])) ? pcAddr : "127.0.0.1";

  memset(pstOut, 0, sizeof(*pstOut));
  if (NULL != strchr(pcUse, ':'))
  {
    *piIsV6 = 1;
    return dm_ip6_addr(pcUse, (int)u16Port, (struct sockaddr_in6 *)pstOut);
  }
  *piIsV6 = 0;
  return dm_ip4_addr(pcUse, (int)u16Port, (struct sockaddr_in *)pstOut);
}

static int dm__udp_addr_equal(dm_in const struct sockaddr *pstA, dm_in const struct sockaddr *pstB)
{
  if (pstA->sa_family != pstB->sa_family)
  {
    return 0;
  }
  if (AF_INET == pstA->sa_family)
  {
    const struct sockaddr_in *pst4A = (const struct sockaddr_in *)pstA;
    const struct sockaddr_in *pst4B = (const struct sockaddr_in *)pstB;
    return (pst4A->sin_port == pst4B->sin_port) &&
           (pst4A->sin_addr.s_addr == pst4B->sin_addr.s_addr);
  }
  if (AF_INET6 == pstA->sa_family)
  {
    const struct sockaddr_in6 *pst6A = (const struct sockaddr_in6 *)pstA;
    const struct sockaddr_in6 *pst6B = (const struct sockaddr_in6 *)pstB;
    return (pst6A->sin6_port == pst6B->sin6_port) &&
           (0 == memcmp(&pst6A->sin6_addr, &pst6B->sin6_addr, sizeof(pst6A->sin6_addr)));
  }
  return 0;
}

static void dm__udp_copy_addr(dm_out struct sockaddr_storage *pstDst,
                              dm_in const struct sockaddr *pstSrc)
{
  memset(pstDst, 0, sizeof(*pstDst));
  if (AF_INET == pstSrc->sa_family)
  {
    memcpy(pstDst, pstSrc, sizeof(struct sockaddr_in));
  }
  else if (AF_INET6 == pstSrc->sa_family)
  {
    memcpy(pstDst, pstSrc, sizeof(struct sockaddr_in6));
  }
  return;
}

static void dm__udp_on_ep_close(dm_in dm_handle_st *pstHandle)
{
  dm_free_tag(pstHandle);
  return;
}

static void dm__udp_ep_try_close(dm_io dm__udp_ep_st *pstEp)
{
  if ((NULL == pstEp) || (0u == pstEp->u8Stopping) || (pstEp->u32InFlight > 0u))
  {
    return;
  }
  if (!dm_is_closing((dm_handle_st *)&pstEp->stUdp))
  {
    dm_close((dm_handle_st *)&pstEp->stUdp, dm__udp_on_ep_close);
  }
  return;
}

static void dm__udp_on_own_conn_close(dm_in dm_handle_st *pstHandle)
{
  dm__udp_conn_st *pstConn = (dm__udp_conn_st *)pstHandle;
  dm_conn_id_t u64ID = pstConn->u64ConnID;
  const dm_link_proto_up_st *pstUp = pstConn->pstUp;

  dm_free_tag(pstConn);
  if ((DM_CONN_ID_INVALID != u64ID) && (NULL != pstUp) && (NULL != pstUp->pfOnClose))
  {
    pstUp->pfOnClose(u64ID, DM_SUCCESS);
  }
  return;
}

static void dm__udp_own_conn_try_close(dm_io dm__udp_conn_st *pstConn)
{
  if ((NULL == pstConn) || (0u == pstConn->u8Closing) || (pstConn->u32InFlight > 0u))
  {
    return;
  }
  if (!dm_is_closing((dm_handle_st *)&pstConn->stUdp))
  {
    dm_close((dm_handle_st *)&pstConn->stUdp, dm__udp_on_own_conn_close);
  }
  return;
}

static void dm__udp_detach_virtual_peer(dm_io dm__udp_conn_st *pstPeer, dm_in int iReason)
{
  dm_conn_id_t u64ID = pstPeer->u64ConnID;
  const dm_link_proto_up_st *pstUp = pstPeer->pstUp;

  if (NULL != pstPeer->pstEp)
  {
    dm_list_del_node(&pstPeer->stEpNode);
    dm_list_node_init(&pstPeer->stEpNode);
    pstPeer->pstEp = NULL;
  }
  if (0u != pstPeer->u8InIdleList)
  {
    dm_list_del_node(&pstPeer->stIdleNode);
    dm_list_node_init(&pstPeer->stIdleNode);
    pstPeer->u8InIdleList = 0u;
  }
  pstPeer->u8Closing = 1u;
  dm_free_tag(pstPeer);
  if ((DM_CONN_ID_INVALID != u64ID) && (NULL != pstUp) && (NULL != pstUp->pfOnClose))
  {
    pstUp->pfOnClose(u64ID, iReason);
  }
  return;
}

static void dm__udp_on_aging_timer(dm_in dm_timer_st *pstTimer)
{
  uint64 u64Now = dm_now(dm_default_loop());

  (void)pstTimer;
  dm__udp_ensure_idle_list();
  for (;;)
  {
    dm_list_node_st *pstNode = NULL;
    dm__udp_conn_st *pstExpired = NULL;

    DM_LIST_FOREACH(&g_stUdpIdleList, pstNode)
    {
      dm__udp_conn_st *pstCand = DM_LIST_ENTRY(pstNode, dm__udp_conn_st, stIdleNode);
      if ((u64Now - pstCand->u64LastActiveMs) >= g_u64UdpIdleMs)
      {
        pstExpired = pstCand;
        break;
      }
    }
    if (NULL == pstExpired)
    {
      break;
    }
    dm__udp_detach_virtual_peer(pstExpired, DM_TIMEOUT);
  }
  dm__udp_aging_refresh();
  return;
}

static void dm__udp_aging_refresh(void)
{
  dm_loop_st *pstLoop = dm_default_loop();
  dm_list_node_st *pstNode = NULL;
  uint64 u64MinDeadline = 0u;
  int iHas = 0;

  dm__udp_ensure_idle_list();
  if (dm_list_is_empty(&g_stUdpIdleList))
  {
    if (NULL != g_pstUdpAgingTimer)
    {
      (void)dm_timer_stop(g_pstUdpAgingTimer);
    }
    return;
  }
  if (NULL == g_pstUdpAgingTimer)
  {
    g_pstUdpAgingTimer = (dm_timer_st *)dm_malloc_tag(sizeof(dm_timer_st), DM_MEM_TAG_UV_TIMER);
    if (NULL == g_pstUdpAgingTimer)
    {
      return;
    }
    if (DM_SUCCESS != dm_timer_init(pstLoop, g_pstUdpAgingTimer))
    {
      dm_free_tag(g_pstUdpAgingTimer);
      g_pstUdpAgingTimer = NULL;
      return;
    }
  }
  DM_LIST_FOREACH(&g_stUdpIdleList, pstNode)
  {
    dm__udp_conn_st *pstP = DM_LIST_ENTRY(pstNode, dm__udp_conn_st, stIdleNode);
    uint64 u64Due = pstP->u64LastActiveMs + g_u64UdpIdleMs;
    if ((!iHas) || (u64Due < u64MinDeadline))
    {
      u64MinDeadline = u64Due;
      iHas = 1;
    }
  }
  if (iHas)
  {
    uint64 u64Now = dm_now(pstLoop);
    uint64 u64Delay = (u64MinDeadline > u64Now) ? (u64MinDeadline - u64Now) : 1u;
    (void)dm_timer_start(g_pstUdpAgingTimer, dm__udp_on_aging_timer, u64Delay, 0u);
  }
  return;
}

static int dm__udp_decode_dgram(dm_in const uint8 *pu8Buf, dm_in uint32 u32Len,
                                dm_out dm_link_in_msg_st *pstIn)
{
  dm_frame_head_st stHead;
  uint32 u32HeadBytes = 0u;

  if (u32Len < DM_FRAME_HEAD)
  {
    return DM_LINK_ERR_WIRE;
  }
  if (0 != dm_frame_get(pu8Buf, &stHead))
  {
    return DM_LINK_ERR_WIRE;
  }
  u32HeadBytes = dm_frame_head_bytes(&stHead);
  if ((u32Len < u32HeadBytes) || (stHead.u32Len > (u32Len - u32HeadBytes)))
  {
    return DM_LINK_ERR_WIRE;
  }
  memset(pstIn, 0, sizeof(*pstIn));
  pstIn->u8Type = stHead.u8Type;
  pstIn->u8Flag = stHead.u8Flag;
  pstIn->pu8Body = (stHead.u32Len > 0u) ? (pu8Buf + u32HeadBytes) : NULL;
  pstIn->u32BodyLen = stHead.u32Len;
  if ((uint8)DM_FRAME_T_REQ == stHead.u8Type)
  {
    pstIn->u16ID = stHead.u.stReq.u16OpID;
    pstIn->u16SubID = stHead.u.stReq.u16SubOp;
    pstIn->u32Seq = stHead.u.stReq.u32ReqID;
  }
  else if ((uint8)DM_FRAME_T_RESP == stHead.u8Type)
  {
    pstIn->i32Status = stHead.u.stResp.i32Status;
    pstIn->u32Seq = stHead.u.stResp.u32ReqID;
  }
  else
  {
    pstIn->u16ID = stHead.u.stNotify.u16TopicID;
    pstIn->u16SubID = stHead.u.stNotify.u16SubID;
    pstIn->u32Seq = stHead.u.stNotify.u32Seq;
  }
  return DM_SUCCESS;
}

static void dm__udp_on_alloc(dm_in dm_handle_st *pstHandle, dm_in size_t uSuggested,
                             dm_out dm_buf_st *pstBuf)
{
  (void)pstHandle;
  (void)uSuggested;
  pstBuf->base = (char *)g_au8UdpScratch;
  pstBuf->len = sizeof(g_au8UdpScratch);
  return;
}

static dm__udp_conn_st *dm__udp_ep_find_or_add_peer(dm_io dm__udp_ep_st *pstEp,
                                                    dm_in const struct sockaddr *pstAddr)
{
  dm_list_node_st *pstNode = NULL;
  dm__udp_conn_st *pstPeer = NULL;

  DM_LIST_FOREACH(&pstEp->stPeers, pstNode)
  {
    dm__udp_conn_st *pstCand = DM_LIST_ENTRY(pstNode, dm__udp_conn_st, stEpNode);
    if ((0u == pstCand->u8Closing) &&
        dm__udp_addr_equal((const struct sockaddr *)&pstCand->stAddr, pstAddr))
    {
      pstCand->u64LastActiveMs = dm_now(pstEp->pstLoop);
      return pstCand;
    }
  }
  pstPeer = (dm__udp_conn_st *)dm_malloc_tag(sizeof(dm__udp_conn_st), DM_MEM_TAG_LINK_CONN);
  if (NULL == pstPeer)
  {
    return NULL;
  }
  memset(pstPeer, 0, sizeof(*pstPeer));
  dm_list_node_init(&pstPeer->stEpNode);
  dm_list_node_init(&pstPeer->stIdleNode);
  dm__udp_copy_addr(&pstPeer->stAddr, pstAddr);
  pstPeer->pstEp = pstEp;
  pstPeer->pstUp = pstEp->pstUp;
  pstPeer->u8OwnsUdp = 0u;
  pstPeer->u64LastActiveMs = dm_now(pstEp->pstLoop);

  /* 先挂链并置 u8InOpen 守卫，再调 pfOnOpen，防 EV_OPEN 内同步 dm_link_close 触发 UAF/槽泄漏 */
  dm_list_add_tail(&pstEp->stPeers, &pstPeer->stEpNode);
  dm__udp_ensure_idle_list();
  dm_list_add_tail(&g_stUdpIdleList, &pstPeer->stIdleNode);
  pstPeer->u8InIdleList = 1u;
  pstPeer->u8InOpen = 1u;

  pstPeer->u64ConnID = pstEp->pstUp->pfOnOpen(DM_LINK_PROTO_UDP, pstPeer, NULL);
  pstPeer->u8InOpen = 0u;

  if (DM_CONN_ID_INVALID == pstPeer->u64ConnID)
  {
    dm_list_del_node(&pstPeer->stEpNode);
    dm_list_del_node(&pstPeer->stIdleNode);
    pstPeer->u8InIdleList = 0u;
    dm_free_tag(pstPeer);
    return NULL;
  }
  if (0u != pstPeer->u8Closing)
  {
    pstPeer->u8Closing = 0u;
    dm__udp_detach_virtual_peer(pstPeer, DM_SUCCESS);
    dm__udp_aging_refresh();
    return NULL;
  }
  dm__udp_aging_refresh();
  return pstPeer;
}

static void dm__udp_on_ep_recv(dm_in dm_udp_st *pstHandle, dm_in ssize_t iNRead,
                               dm_in const dm_buf_st *pstBuf, dm_in const struct sockaddr *pstAddr,
                               dm_in unsigned uiFlags)
{
  dm__udp_ep_st *pstEp = (dm__udp_ep_st *)pstHandle;
  dm_link_in_msg_st stIn;
  dm__udp_conn_st *pstPeer = NULL;

  (void)uiFlags;
  if ((iNRead <= 0) || (NULL == pstAddr) || (0u != pstEp->u8Stopping))
  {
    return;
  }
  if (DM_SUCCESS != dm__udp_decode_dgram((const uint8 *)pstBuf->base, (uint32)iNRead, &stIn))
  {
    dm_link_wire_err_inc();
    return;
  }
  pstPeer = dm__udp_ep_find_or_add_peer(pstEp, pstAddr);
  if (NULL == pstPeer)
  {
    return;
  }
  (void)pstEp->pstUp->pfOnMsg(pstPeer->u64ConnID, &stIn);
  return;
}

static void dm__udp_on_cli_recv(dm_in dm_udp_st *pstHandle, dm_in ssize_t iNRead,
                                dm_in const dm_buf_st *pstBuf, dm_in const struct sockaddr *pstAddr,
                                dm_in unsigned uiFlags)
{
  dm__udp_conn_st *pstConn = (dm__udp_conn_st *)pstHandle;
  dm_link_in_msg_st stIn;

  (void)uiFlags;
  if ((iNRead <= 0) || (NULL == pstAddr) || (0u != pstConn->u8Closing))
  {
    return;
  }
  if (DM_SUCCESS != dm__udp_decode_dgram((const uint8 *)pstBuf->base, (uint32)iNRead, &stIn))
  {
    dm_link_wire_err_inc();
    return;
  }
  (void)pstConn->pstUp->pfOnMsg(pstConn->u64ConnID, &stIn);
  return;
}

static int dm__udp_listen(dm_io dm_loop_st *pstLoop, dm_in const char *pcAddr, dm_in uint16 u16Port,
                          dm_in const dm_link_proto_up_st *pstUp, dm_out void **ppvEp)
{
  struct sockaddr_storage stAddr;
  dm__udp_ep_st *pstEp = NULL;
  int iIsV6 = 0;
  int iRc = DM_SUCCESS;

  if ((NULL == pstLoop) || (NULL == pstUp) || (NULL == ppvEp))
  {
    return DM_LINK_ERR_ARG;
  }
  iRc = dm__udp_parse_addr(pcAddr, u16Port, &stAddr, &iIsV6);
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  pstEp = (dm__udp_ep_st *)dm_malloc_tag(sizeof(dm__udp_ep_st), DM_MEM_TAG_LINK_CONN);
  if (NULL == pstEp)
  {
    return DM_ALLOC;
  }
  memset(pstEp, 0, sizeof(*pstEp));
  dm_list_init(&pstEp->stPeers);
  pstEp->pstLoop = pstLoop;
  pstEp->pstUp = pstUp;

  iRc = dm_udp_init(pstLoop, &pstEp->stUdp);
  if (DM_SUCCESS != iRc)
  {
    dm_free_tag(pstEp);
    return iRc;
  }
  iRc = dm_udp_bind(&pstEp->stUdp, (const struct sockaddr *)&stAddr,
                    (0 != iIsV6) ? (uint)DM_UDP_IPV6ONLY : 0u);
  if (DM_SUCCESS == iRc)
  {
    iRc = dm_udp_recv_start(&pstEp->stUdp, dm__udp_on_alloc, dm__udp_on_ep_recv);
  }
  if (DM_SUCCESS != iRc)
  {
    pstEp->u8Stopping = 1u;
    dm__udp_ep_try_close(pstEp);
    return iRc;
  }
  *ppvEp = pstEp;
  return DM_SUCCESS;
}

static int dm__udp_dial(dm_io dm_loop_st *pstLoop, dm_in const char *pcAddr, dm_in uint16 u16Port,
                        dm_in const dm_link_proto_up_st *pstUp, dm_in void *pvUser)
{
  struct sockaddr_storage stAddr;
  dm__udp_conn_st *pstConn = NULL;
  int iIsV6 = 0;
  int iRc = DM_SUCCESS;

  if ((NULL == pstLoop) || (NULL == pstUp) || (0u == u16Port))
  {
    return DM_LINK_ERR_ARG;
  }
  iRc = dm__udp_parse_addr(pcAddr, u16Port, &stAddr, &iIsV6);
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  pstConn = (dm__udp_conn_st *)dm_malloc_tag(sizeof(dm__udp_conn_st), DM_MEM_TAG_LINK_CONN);
  if (NULL == pstConn)
  {
    return DM_ALLOC;
  }
  memset(pstConn, 0, sizeof(*pstConn));
  pstConn->stAddr = stAddr;
  pstConn->pstUp = pstUp;
  pstConn->u8OwnsUdp = 1u;

  iRc = dm_udp_init(pstLoop, &pstConn->stUdp);
  if (DM_SUCCESS != iRc)
  {
    dm_free_tag(pstConn);
    return iRc;
  }
  /* P1-4：IPv6 目标必须先显式绑定 [::]:0，否则 libuv 在 recv_start 会把句柄锁死到 AF_INET */
  if (0 != iIsV6)
  {
    struct sockaddr_in6 stBind6;
    memset(&stBind6, 0, sizeof(stBind6));
    (void)dm_ip6_addr("::", 0, &stBind6);
    iRc = dm_udp_bind(&pstConn->stUdp, (const struct sockaddr *)&stBind6, 0u);
    if (DM_SUCCESS != iRc)
    {
      pstConn->u8Closing = 1u;
      dm__udp_own_conn_try_close(pstConn);
      return iRc;
    }
  }
  iRc = dm_udp_recv_start(&pstConn->stUdp, dm__udp_on_alloc, dm__udp_on_cli_recv);
  if (DM_SUCCESS != iRc)
  {
    pstConn->u8Closing = 1u;
    dm__udp_own_conn_try_close(pstConn);
    return iRc;
  }
  pstConn->u64ConnID = pstUp->pfOnOpen(DM_LINK_PROTO_UDP, pstConn, pvUser);
  if (DM_CONN_ID_INVALID == pstConn->u64ConnID)
  {
    (void)dm_udp_recv_stop(&pstConn->stUdp);
    pstConn->u8Closing = 1u;
    dm__udp_own_conn_try_close(pstConn);
    return DM_BUSY;
  }
  return DM_SUCCESS;
}

static void dm__udp_on_send_done(dm_in dm_udp_send_st *pstReq, dm_in int iStatus)
{
  dm__udp_send_req_st *pstWrap = (dm__udp_send_req_st *)pstReq;
  dm__udp_ep_st *pstEp = pstWrap->pstEp;
  dm__udp_conn_st *pstOwn = pstWrap->pstOwnConn;

  (void)iStatus;
  dm_free_tag(pstWrap);
  if (NULL != pstEp)
  {
    if (pstEp->u32InFlight > 0u)
    {
      pstEp->u32InFlight--;
    }
    dm__udp_ep_try_close(pstEp);
  }
  if (NULL != pstOwn)
  {
    if (pstOwn->u32InFlight > 0u)
    {
      pstOwn->u32InFlight--;
    }
    dm__udp_own_conn_try_close(pstOwn);
  }
  return;
}

static int dm__udp_encode_head(dm_in const dm_link_out_msg_st *pstOut, dm_out uint8 *pu8Head)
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

static int dm__udp_send(dm_io void *pvProtoConn, dm_in const dm_link_out_msg_st *pstOut)
{
  dm__udp_conn_st *pstConn = (dm__udp_conn_st *)pvProtoConn;
  dm_udp_st *pstUdp = NULL;
  uint8 au8Head[DM_FRAME_HEAD];
  uint32 u32Total = 0u;
  int iRc = DM_SUCCESS;

  if ((NULL == pstConn) || (0u != pstConn->u8Closing))
  {
    return DM_LINK_ERR_STATE;
  }
  /* S2 #6: UDP 单包硬上限 65507B（16B 头 + 65491B 载荷），超限直接返 DM_RANGE */
  if (pstOut->u32BodyLen > (DM__UDP_TOTAL_MAX - DM_FRAME_HEAD))
  {
    return DM_RANGE;
  }
  if (0u == pstConn->u8OwnsUdp)
  {
    if ((NULL == pstConn->pstEp) || (0u != pstConn->pstEp->u8Stopping))
    {
      return DM_LINK_ERR_STATE;
    }
    pstUdp = &pstConn->pstEp->stUdp;
    pstConn->u64LastActiveMs = dm_now(pstConn->pstEp->pstLoop);
  }
  else
  {
    pstUdp = &pstConn->stUdp;
  }

  iRc = dm__udp_encode_head(pstOut, au8Head);
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  u32Total = DM_FRAME_HEAD + pstOut->u32BodyLen;

  /* 0 分配快路径：<=4KB 栈上拼帧直走 dm_udp_try_send */
  if (u32Total <= DM__UDP_TX_FAST_MAX)
  {
    uint8 au8Stack[DM__UDP_TX_FAST_MAX];
    dm_buf_st stBuf;
    int iSent = 0;

    memcpy(au8Stack, au8Head, DM_FRAME_HEAD);
    if (pstOut->u32BodyLen > 0u)
    {
      memcpy(au8Stack + DM_FRAME_HEAD, pstOut->pu8Body, (size_t)pstOut->u32BodyLen);
    }
    stBuf = dm_buf_init((char *)au8Stack, u32Total);
    iSent = dm_udp_try_send(pstUdp, &stBuf, 1u, (const struct sockaddr *)&pstConn->stAddr);
    if (iSent >= 0)
    {
      return DM_SUCCESS;
    }
    if (DM_EAGAIN != iSent)
    {
      return iSent;
    }
  }

  /* 慢路径或 EAGAIN：柔性数组异步发送，绑定 u32InFlight 防关句柄 UAF */
  {
    dm__udp_send_req_st *pstWrap = (dm__udp_send_req_st *)dm_malloc_tag(
        sizeof(dm__udp_send_req_st) + (size_t)u32Total, DM_MEM_TAG_LINK_TX);
    dm_buf_st stBuf;

    if (NULL == pstWrap)
    {
      return DM_ALLOC;
    }
    memset(&pstWrap->stReq, 0, sizeof(pstWrap->stReq));
    pstWrap->pstEp = (0u == pstConn->u8OwnsUdp) ? pstConn->pstEp : NULL;
    pstWrap->pstOwnConn = (0u != pstConn->u8OwnsUdp) ? pstConn : NULL;
    memcpy(pstWrap->au8Data, au8Head, DM_FRAME_HEAD);
    if (pstOut->u32BodyLen > 0u)
    {
      memcpy(pstWrap->au8Data + DM_FRAME_HEAD, pstOut->pu8Body, (size_t)pstOut->u32BodyLen);
    }
    stBuf = dm_buf_init((char *)pstWrap->au8Data, u32Total);
    if (NULL != pstWrap->pstEp)
    {
      pstWrap->pstEp->u32InFlight++;
    }
    else
    {
      pstWrap->pstOwnConn->u32InFlight++;
    }
    iRc = dm_udp_send(&pstWrap->stReq, pstUdp, &stBuf, 1u,
                      (const struct sockaddr *)&pstConn->stAddr, dm__udp_on_send_done);
    if (DM_SUCCESS != iRc)
    {
      if (NULL != pstWrap->pstEp)
      {
        pstWrap->pstEp->u32InFlight--;
      }
      else
      {
        pstWrap->pstOwnConn->u32InFlight--;
      }
      dm_free_tag(pstWrap);
      return iRc;
    }
  }
  return DM_SUCCESS;
}

static void dm__udp_close_conn(dm_io void *pvProtoConn)
{
  dm__udp_conn_st *pstConn = (dm__udp_conn_st *)pvProtoConn;

  if ((NULL == pstConn) || (0u != pstConn->u8Closing))
  {
    return;
  }
  if (0u == pstConn->u8OwnsUdp)
  {
    if (0u != pstConn->u8InOpen)
    {
      pstConn->u8Closing = 1u;
      return;
    }
    dm__udp_detach_virtual_peer(pstConn, DM_SUCCESS);
    dm__udp_aging_refresh();
    return;
  }
  pstConn->u8Closing = 1u;
  (void)dm_udp_recv_stop(&pstConn->stUdp);
  dm__udp_own_conn_try_close(pstConn);
  return;
}

/* S2 #6: 停监听端点前先清理并关闭该端点全部虚拟对端，杜绝悬垂 pstEp 指针 UAF */
static void dm__udp_stop_ep(dm_io void *pvEp)
{
  dm__udp_ep_st *pstEp = (dm__udp_ep_st *)pvEp;

  if ((NULL == pstEp) || (0u != pstEp->u8Stopping))
  {
    return;
  }
  pstEp->u8Stopping = 1u;
  /* 每次从表头摘取，防止 pfOnClose 回调内重入关闭兄弟节点导致 FOREACH_SAFE 踩悬垂 pstNext */
  while (!dm_list_is_empty(&pstEp->stPeers))
  {
    dm_list_node_st *pstHead = dm_list_first(&pstEp->stPeers);
    dm__udp_conn_st *pstPeer = DM_LIST_ENTRY(pstHead, dm__udp_conn_st, stEpNode);
    dm__udp_detach_virtual_peer(pstPeer, DM_SUCCESS);
  }
  dm__udp_aging_refresh();
  (void)dm_udp_recv_stop(&pstEp->stUdp);
  dm__udp_ep_try_close(pstEp);
  return;
}

void dm__link_udp_idle_timeout_set(dm_in uint64 u64IdleMs)
{
  g_u64UdpIdleMs = (u64IdleMs > 0u) ? u64IdleMs : DM__UDP_IDLE_DEFAULT_MS;
  return;
}

void dm__link_udp_fini(void)
{
  if (NULL != g_pstUdpAgingTimer)
  {
    dm_timer_st *pstTimer = g_pstUdpAgingTimer;
    g_pstUdpAgingTimer = NULL;
    (void)dm_timer_stop(pstTimer);
    dm_close((dm_handle_st *)pstTimer, dm__udp_on_timer_close);
  }
  g_u64UdpIdleMs = DM__UDP_IDLE_DEFAULT_MS;
  return;
}

int dm__link_udp_register(void)
{
  static const dm_link_proto_st s_stUdpProto = {
      DM_LINK_PROTO_UDP,  "udp",           dm__udp_listen, dm__udp_dial, dm__udp_send,
      dm__udp_close_conn, dm__udp_stop_ep,
  };
  return dm_link_proto_register(&s_stUdpProto);
}
