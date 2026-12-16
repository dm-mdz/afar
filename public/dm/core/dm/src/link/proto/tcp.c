/**
 ******************************************************************************
 * @file    tcp.c
 * @brief   dm 内置 TCP(1) 传输协议插件（IPv4/IPv6 listen+dial，复用 stream.h 切帧与 0 分配发包）。
 ******************************************************************************
 */

#define DM_LOG_MOD "link.tcp"
#include "../link_internal.h"
#include "stream.h"
#include <dm.h>
#include <dm/link.h>
#include <dm/log.h>
#include <dm/mem.h>

#include <string.h> /* memset / strchr */

#define DM__TCP_BACKLOG 128
#define DM__TCP_KEEPALIVE_DELAY 60u

typedef struct dm__tcp_ep
{
  dm_tcp_st stServer;
  dm_loop_st *pstLoop;
  const dm_link_proto_up_st *pstUp;
} dm__tcp_ep_st;

typedef struct dm__tcp_conn
{
  dm_tcp_st stTcp;
  dm__stream_rx_st stRx;
  const dm_link_proto_up_st *pstUp;
  dm_conn_id_t u64ConnID;
  int iCloseReason;
  uint8 u8Opened;
} dm__tcp_conn_st;

typedef struct dm__tcp_dial
{
  dm_connect_st stReq;
  dm__tcp_conn_st *pstConn;
  void *pvUser;
} dm__tcp_dial_st;

static uint8 g_au8TcpScratch[DM__STREAM_SCRATCH_SIZE];

static void dm__tcp_on_handle_free(dm_in dm_handle_st *pstHandle)
{
  dm_free_tag(pstHandle);
  return;
}

static void dm__tcp_on_conn_close(dm_in dm_handle_st *pstHandle)
{
  dm__tcp_conn_st *pstConn = (dm__tcp_conn_st *)pstHandle;
  dm_conn_id_t u64ID = pstConn->u64ConnID;
  const dm_link_proto_up_st *pstUp = pstConn->pstUp;
  int iReason = pstConn->iCloseReason;
  uint8 u8Opened = pstConn->u8Opened;

  dm__stream_rx_free(&pstConn->stRx);
  dm_free_tag(pstConn);
  if ((0u != u8Opened) && (NULL != pstUp) && (NULL != pstUp->pfOnClose))
  {
    pstUp->pfOnClose(u64ID, iReason);
  }
  return;
}

static void dm__tcp_close_conn_inner(dm_io dm__tcp_conn_st *pstConn, dm_in int iReason)
{
  if ((NULL == pstConn) || (0u != pstConn->stRx.u8Closing))
  {
    return;
  }
  pstConn->stRx.u8Closing = 1u;
  pstConn->iCloseReason = iReason;
  if (!dm_is_closing((dm_handle_st *)&pstConn->stTcp))
  {
    dm_close((dm_handle_st *)&pstConn->stTcp, dm__tcp_on_conn_close);
  }
  return;
}

static void dm__tcp_on_alloc(dm_in dm_handle_st *pstHandle, dm_in size_t uSuggested,
                             dm_out dm_buf_st *pstBuf)
{
  (void)pstHandle;
  (void)uSuggested;
  pstBuf->base = (char *)g_au8TcpScratch;
  pstBuf->len = sizeof(g_au8TcpScratch);
  return;
}

static void dm__tcp_on_read(dm_in dm_stream_st *pstStream, dm_in ssize_t iNRead,
                            dm_in const dm_buf_st *pstBuf)
{
  dm__tcp_conn_st *pstConn = (dm__tcp_conn_st *)pstStream;

  if (iNRead > 0)
  {
    dm__stream_rx_ctx_st stCtx;
    int iRc = DM_SUCCESS;

    stCtx.pstRx = &pstConn->stRx;
    stCtx.u64ConnID = pstConn->u64ConnID;
    stCtx.pstUp = pstConn->pstUp;
    iRc = dm__stream_rx_feed(&stCtx, (const uint8 *)pstBuf->base, (uint32)iNRead);
    if (DM_SUCCESS != iRc)
    {
      if (DM_LINK_ERR_WIRE == iRc)
      {
        dm_link_wire_err_inc();
      }
      dm__tcp_close_conn_inner(pstConn, iRc);
    }
  }
  else if (iNRead < 0)
  {
    dm__tcp_close_conn_inner(pstConn, (int)iNRead);
  }
  return;
}

static int dm__tcp_parse_addr(dm_in const char *pcAddr, dm_in uint16 u16Port,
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

static void dm__tcp_on_accept(dm_in dm_stream_st *pstServer, dm_in int iStatus)
{
  dm__tcp_ep_st *pstEp = (dm__tcp_ep_st *)pstServer;
  dm__tcp_conn_st *pstConn = NULL;
  int iRc = DM_SUCCESS;

  if (DM_SUCCESS != iStatus)
  {
    return;
  }
  pstConn = (dm__tcp_conn_st *)dm_malloc_tag(sizeof(dm__tcp_conn_st), DM_MEM_TAG_LINK_CONN);
  if (NULL == pstConn)
  {
    return;
  }
  memset(pstConn, 0, sizeof(*pstConn));
  pstConn->pstUp = pstEp->pstUp;

  iRc = dm_tcp_init(pstEp->pstLoop, &pstConn->stTcp);
  if (DM_SUCCESS != iRc)
  {
    dm_free_tag(pstConn);
    return;
  }
  iRc = dm_accept(pstServer, (dm_stream_st *)&pstConn->stTcp);
  if (DM_SUCCESS != iRc)
  {
    dm__tcp_close_conn_inner(pstConn, iRc);
    return;
  }
  (void)dm_tcp_nodelay(&pstConn->stTcp, 1);
  (void)dm_tcp_keepalive(&pstConn->stTcp, 1, DM__TCP_KEEPALIVE_DELAY);

  pstConn->u64ConnID = pstEp->pstUp->pfOnOpen(DM_LINK_PROTO_TCP, pstConn, NULL);
  if (DM_CONN_ID_INVALID == pstConn->u64ConnID)
  {
    dm__tcp_close_conn_inner(pstConn, DM_BUSY);
    return;
  }
  pstConn->u8Opened = 1u;
  if (0u != pstConn->stRx.u8Closing)
  {
    return;
  }
  iRc = dm_read_start((dm_stream_st *)&pstConn->stTcp, dm__tcp_on_alloc, dm__tcp_on_read);
  if (DM_SUCCESS != iRc)
  {
    dm__tcp_close_conn_inner(pstConn, iRc);
  }
  return;
}

static int dm__tcp_listen(dm_io dm_loop_st *pstLoop, dm_in const char *pcAddr, dm_in uint16 u16Port,
                          dm_in const dm_link_proto_up_st *pstUp, dm_out void **ppvEp)
{
  struct sockaddr_storage stAddr;
  dm__tcp_ep_st *pstEp = NULL;
  int iIsV6 = 0;
  int iRc = DM_SUCCESS;

  if ((NULL == pstLoop) || (NULL == pstUp) || (NULL == ppvEp))
  {
    return DM_LINK_ERR_ARG;
  }
  iRc = dm__tcp_parse_addr(pcAddr, u16Port, &stAddr, &iIsV6);
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  pstEp = (dm__tcp_ep_st *)dm_malloc_tag(sizeof(dm__tcp_ep_st), DM_MEM_TAG_LINK_CONN);
  if (NULL == pstEp)
  {
    return DM_ALLOC;
  }
  memset(pstEp, 0, sizeof(*pstEp));
  pstEp->pstLoop = pstLoop;
  pstEp->pstUp = pstUp;

  iRc = dm_tcp_init(pstLoop, &pstEp->stServer);
  if (DM_SUCCESS != iRc)
  {
    dm_free_tag(pstEp);
    return iRc;
  }
  iRc = dm_tcp_bind(&pstEp->stServer, (const struct sockaddr *)&stAddr,
                    (0 != iIsV6) ? (uint)DM_TCP_IPV6ONLY : 0u);
  if (DM_SUCCESS == iRc)
  {
    iRc = dm_listen((dm_stream_st *)&pstEp->stServer, DM__TCP_BACKLOG, dm__tcp_on_accept);
  }
  if (DM_SUCCESS != iRc)
  {
    dm_close((dm_handle_st *)&pstEp->stServer, dm__tcp_on_handle_free);
    return iRc;
  }
  *ppvEp = pstEp;
  return DM_SUCCESS;
}

static void dm__tcp_on_dial(dm_in dm_connect_st *pstReq, dm_in int iStatus)
{
  dm__tcp_dial_st *pstDial = (dm__tcp_dial_st *)pstReq;
  dm__tcp_conn_st *pstConn = pstDial->pstConn;
  const dm_link_proto_up_st *pstUp = pstConn->pstUp;
  void *pvUser = pstDial->pvUser;
  int iRc = DM_SUCCESS;

  dm_free_tag(pstDial);
  if (DM_SUCCESS != iStatus)
  {
    dm__tcp_close_conn_inner(pstConn, iStatus);
    if (NULL != pstUp->pfOnOpenFail)
    {
      pstUp->pfOnOpenFail(DM_LINK_PROTO_TCP, iStatus, pvUser);
    }
    return;
  }
  (void)dm_tcp_nodelay(&pstConn->stTcp, 1);
  (void)dm_tcp_keepalive(&pstConn->stTcp, 1, DM__TCP_KEEPALIVE_DELAY);

  pstConn->u64ConnID = pstUp->pfOnOpen(DM_LINK_PROTO_TCP, pstConn, pvUser);
  if (DM_CONN_ID_INVALID == pstConn->u64ConnID)
  {
    dm__tcp_close_conn_inner(pstConn, DM_BUSY);
    if (NULL != pstUp->pfOnOpenFail)
    {
      pstUp->pfOnOpenFail(DM_LINK_PROTO_TCP, DM_BUSY, pvUser);
    }
    return;
  }
  pstConn->u8Opened = 1u;
  if (0u != pstConn->stRx.u8Closing)
  {
    return;
  }
  iRc = dm_read_start((dm_stream_st *)&pstConn->stTcp, dm__tcp_on_alloc, dm__tcp_on_read);
  if (DM_SUCCESS != iRc)
  {
    dm__tcp_close_conn_inner(pstConn, iRc);
  }
  return;
}

static int dm__tcp_dial(dm_io dm_loop_st *pstLoop, dm_in const char *pcAddr, dm_in uint16 u16Port,
                        dm_in const dm_link_proto_up_st *pstUp, dm_in void *pvUser)
{
  struct sockaddr_storage stAddr;
  dm__tcp_conn_st *pstConn = NULL;
  dm__tcp_dial_st *pstDial = NULL;
  int iIsV6 = 0;
  int iRc = DM_SUCCESS;

  if ((NULL == pstLoop) || (NULL == pstUp) || (0u == u16Port))
  {
    return DM_LINK_ERR_ARG;
  }
  iRc = dm__tcp_parse_addr(pcAddr, u16Port, &stAddr, &iIsV6);
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  pstConn = (dm__tcp_conn_st *)dm_malloc_tag(sizeof(dm__tcp_conn_st), DM_MEM_TAG_LINK_CONN);
  pstDial = (dm__tcp_dial_st *)dm_malloc_tag(sizeof(dm__tcp_dial_st), DM_MEM_TAG_LINK_CONN);
  if ((NULL == pstConn) || (NULL == pstDial))
  {
    dm_free_tag(pstConn);
    dm_free_tag(pstDial);
    return DM_ALLOC;
  }
  memset(pstConn, 0, sizeof(*pstConn));
  memset(pstDial, 0, sizeof(*pstDial));
  pstConn->pstUp = pstUp;
  pstDial->pstConn = pstConn;
  pstDial->pvUser = pvUser;

  iRc = dm_tcp_init(pstLoop, &pstConn->stTcp);
  if (DM_SUCCESS != iRc)
  {
    dm_free_tag(pstConn);
    dm_free_tag(pstDial);
    return iRc;
  }
  iRc = dm_tcp_connect(&pstDial->stReq, &pstConn->stTcp, (const struct sockaddr *)&stAddr,
                       dm__tcp_on_dial);
  if (DM_SUCCESS != iRc)
  {
    dm_free_tag(pstDial);
    dm__tcp_close_conn_inner(pstConn, iRc);
    return iRc;
  }
  return DM_SUCCESS;
}

static int dm__tcp_send(dm_io void *pvProtoConn, dm_in const dm_link_out_msg_st *pstOut)
{
  dm__tcp_conn_st *pstConn = (dm__tcp_conn_st *)pvProtoConn;
  if ((NULL == pstConn) || (0u != pstConn->stRx.u8Closing))
  {
    return DM_LINK_ERR_STATE;
  }
  return dm__stream_send_msg((dm_stream_st *)&pstConn->stTcp, pstOut);
}

static void dm__tcp_close_conn(dm_io void *pvProtoConn)
{
  dm__tcp_close_conn_inner((dm__tcp_conn_st *)pvProtoConn, DM_SUCCESS);
  return;
}

static void dm__tcp_stop_ep(dm_io void *pvEp)
{
  dm__tcp_ep_st *pstEp = (dm__tcp_ep_st *)pvEp;
  if ((NULL != pstEp) && (!dm_is_closing((dm_handle_st *)&pstEp->stServer)))
  {
    dm_close((dm_handle_st *)&pstEp->stServer, dm__tcp_on_handle_free);
  }
  return;
}

int dm__link_tcp_register(void)
{
  static const dm_link_proto_st s_stTcpProto = {
      DM_LINK_PROTO_TCP,  "tcp",           dm__tcp_listen, dm__tcp_dial, dm__tcp_send,
      dm__tcp_close_conn, dm__tcp_stop_ep,
  };
  return dm_link_proto_register(&s_stTcpProto);
}
