/**
 ******************************************************************************
 * @file    plug_client.c
 * @brief   dm 外部插件方案 B 实现（libuv TCP/UDP/IPC + mbedTLS 3.6.8 内存 BIO，
 *          0 手写 OS socket、0 libdm 依赖、单线程泵 / 后台 IO 线程双模式）。
 ******************************************************************************
 */

#include "plug_client.h"

#include <uv.h>

#ifdef DM_ENABLE_TLS
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/pk.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DM__CLI_SCRATCH_SIZE 65536u
#define DM__CLI_TX_FAST_MAX 4096u
#define DM__CLI_UDP_TOTAL_MAX 65507u
#define DM__CLI_ENC_RX_MAX ((uint32)2u * 1024u * 1024u)
#define DM__CLI_PLAIN_CHUNK 16384u
#define DM__CLI_HOST_MAX 256u

#define DM__CLI_CMD_REQ 1u
#define DM__CLI_CMD_RESP 2u
#define DM__CLI_CMD_NOTIFY 3u

typedef struct dm__plug_cli_waiter dm__plug_cli_waiter_st;
typedef struct dm__plug_cli_cmd dm__plug_cli_cmd_st;

struct dm__plug_cli_waiter
{
  dm__plug_cli_waiter_st *pstNext;
  dm_plug_client_t *pstCli;
  dm_plug_resp_st *pstRespOut;
  uint32 u32ReqID;
  uint64 u64DeadlineMs;
  int iRet;
  int bDone;
  int bHasCond;
  uv_cond_t stCond;
};

struct dm__plug_cli_cmd
{
  dm__plug_cli_cmd_st *pstNext;
  uint8 u8Kind;
  uint8 u8Flag;
  uint16 u16ID;
  uint16 u16SubID;
  uint32 u32ReqID;
  int iStatus;
  uint32 u32TimeoutMs;
  const uint8 *pu8Borrow;
  uint8 *pu8Owned;
  size_t uLen;
  dm__plug_cli_waiter_st *pstWait;
};

typedef struct dm__plug_cli_tx
{
  const uint8 *pu8A;
  size_t uLenA;
  const uint8 *pu8B;
  size_t uLenB;
  uint8 u8Sensitive;
} dm__plug_cli_tx_st;

typedef struct dm__plug_cli_write
{
  uv_write_t stReq;
  size_t uLen;
  uint8 u8Sensitive;
  uint8 au8Data[];
} dm__plug_cli_write_st;

typedef struct dm__plug_cli_udp_send
{
  uv_udp_send_t stReq;
  dm_plug_client_t *pstCli;
  size_t uLen;
  uint8 u8Sensitive;
  uint8 au8Data[];
} dm__plug_cli_udp_send_st;

struct dm_plug_client
{
  /* 8 字节对齐指针 / 时间戳 */
  dm_plug_req_cb pfOnReq;
  dm_plug_notify_cb pfOnNotify;
  dm_plug_conn_cb pfOnConn;
  void *pvUser;
  dm_plug_t *pstPlug;
  uint64 u64OpenDeadlineMs;
  uint64 u64PollDeadlineMs;
  dm__plug_cli_waiter_st *pstWaitHead;
  uint8 *pu8Scratch;
  uv_thread_t stIoThread;
  dm__plug_cli_cmd_st *pstCmdHead;
  dm__plug_cli_cmd_st *pstCmdTail;
#ifdef DM_ENABLE_TLS
  uint8 *pu8EncRx;
#endif

  /* libuv / OS / mbedTLS 大结构体 */
  uv_loop_t stLoop;
  uv_timer_t stTimer;
  uv_tcp_t stTcp;
  uv_udp_t stUdp;
  uv_pipe_t stPipe;
  uv_connect_t stConnReq;
  struct sockaddr_storage stPeerAddr;
  uv_async_t stAsync;
  uv_mutex_t stLock;
  uv_cond_t stOpenCond;
  uv_cond_t stWaitersZeroCond;
#ifdef DM_ENABLE_TLS
  mbedtls_ssl_context stSsl;
  mbedtls_ssl_config stSslConf;
  mbedtls_x509_crt stCaCert;
  mbedtls_x509_crt stOwnCert;
  mbedtls_pk_context stOwnKey;
  mbedtls_entropy_context stEntropy;
  mbedtls_ctr_drbg_context stDrbg;
#endif

  /* 4 字节对齐整型 / 状态标志 */
  uint32 u32ConnectMs;
  int bBgThread;
  int iLoopInit;
  int iTimerInit;
  uint32 u32UdpInFlight;
  int bOpenFinished;
  int bConnected;
  int bClosing;
  int iOpenErr;
  int bPollActive;
  int iThreadStarted;
  int iAsyncInit;
  int iLockInit;
  int iOpenCondInit;
  int iWaitersCondInit;
  uint32 u32Waiters;
#ifdef DM_ENABLE_TLS
  uint32 u32EncOff;
  uint32 u32EncLen;
  uint32 u32EncCap;
#endif

  /* 2 字节对齐 */
  uint16 u16Proto;
  uint16 u16Port;

  /* 1 字节对齐标志与定长字符串 */
  uint8 u8TransportInit;
  uint8 u8TransportClosed;
  uint8 u8CloseReq;
#ifdef DM_ENABLE_TLS
  uint8 u8TlsInit;
  uint8 u8TlsHsDone;
  uint8 u8VerifyPeer;
  char acSni[256];
#endif
  char acHost[DM__CLI_HOST_MAX];
};

static void dm__plug_cli_timer_refresh(dm_io dm_plug_client_t *pstCli);
static void dm__plug_cli_begin_close(dm_io dm_plug_client_t *pstCli, dm_in int iErr);

#ifdef DM_ENABLE_TLS
#if defined(_WIN32)
extern void dm__tls_win_lock_ensure(void);
#endif
static uv_once_t g_stPlugPsaOnce = UV_ONCE_INIT;
static int g_iPlugPsaOk = 0;

static void dm__plug_cli_psa_init_once(void)
{
#if defined(_WIN32)
  dm__tls_win_lock_ensure();
#endif
  g_iPlugPsaOk = (PSA_SUCCESS == psa_crypto_init()) ? 1 : 0;
  return;
}
#endif

static int dm__plug_cli_is_io_thread(dm_in const dm_plug_client_t *pstCli)
{
  uv_thread_t stSelf;

  if ((NULL == pstCli) || (0 == pstCli->bBgThread) || (0 == pstCli->iThreadStarted))
  {
    return 0;
  }
  stSelf = uv_thread_self();
  return uv_thread_equal(&stSelf, &pstCli->stIoThread) ? 1 : 0;
}

static int dm__plug_cli_parse_ip(dm_in const char *pcHost, dm_in uint16 u16Port,
                                 dm_out struct sockaddr_storage *pstOut)
{
  memset(pstOut, 0, sizeof(*pstOut));
  if (NULL != strchr(pcHost, ':'))
  {
    return uv_ip6_addr(pcHost, (int)u16Port, (struct sockaddr_in6 *)pstOut);
  }
  return uv_ip4_addr(pcHost, (int)u16Port, (struct sockaddr_in *)pstOut);
}

static int dm__plug_cli_addr_equal(dm_in const struct sockaddr *pstA,
                                   dm_in const struct sockaddr *pstB)
{
  if (pstA->sa_family != pstB->sa_family)
  {
    return 0;
  }
  if (AF_INET == pstA->sa_family)
  {
    const struct sockaddr_in *pstA4 = (const struct sockaddr_in *)pstA;
    const struct sockaddr_in *pstB4 = (const struct sockaddr_in *)pstB;
    return (pstA4->sin_port == pstB4->sin_port) &&
           (pstA4->sin_addr.s_addr == pstB4->sin_addr.s_addr);
  }
  if (AF_INET6 == pstA->sa_family)
  {
    const struct sockaddr_in6 *pstA6 = (const struct sockaddr_in6 *)pstA;
    const struct sockaddr_in6 *pstB6 = (const struct sockaddr_in6 *)pstB;
    return (pstA6->sin6_port == pstB6->sin6_port) &&
           (0 == memcmp(&pstA6->sin6_addr, &pstB6->sin6_addr, sizeof(pstA6->sin6_addr)));
  }
  return 0;
}

/* ============================ Waiter 列表与完成信号 ============================ */

static void dm__plug_cli_waiter_add(dm_io dm_plug_client_t *pstCli,
                                    dm_io dm__plug_cli_waiter_st *pstW)
{
  pstW->pstNext = pstCli->pstWaitHead;
  pstCli->pstWaitHead = pstW;
  return;
}

static void dm__plug_cli_waiter_remove(dm_io dm_plug_client_t *pstCli,
                                       dm_in dm__plug_cli_waiter_st *pstW)
{
  dm__plug_cli_waiter_st **ppstCur = &pstCli->pstWaitHead;

  while (NULL != *ppstCur)
  {
    if (*ppstCur == pstW)
    {
      *ppstCur = pstW->pstNext;
      pstW->pstNext = NULL;
      return;
    }
    ppstCur = &(*ppstCur)->pstNext;
  }
  return;
}

typedef struct dm__plug_cli_res
{
  int iRet;
  int iStatus;
  const uint8 *pu8Body;
  size_t uBodyLen;
} dm__plug_cli_res_st;

static void dm__plug_cli_waiter_finish(dm_io dm_plug_client_t *pstCli,
                                       dm_io dm__plug_cli_waiter_st *pstW,
                                       dm_in const dm__plug_cli_res_st *pstRes)
{
  int iRet = pstRes->iRet;
  int iStatus = pstRes->iStatus;
  uint8 *pu8Copy = NULL;

  dm__plug_cli_waiter_remove(pstCli, pstW);
  if ((DM_PLUG_OK == iRet) && (pstRes->uBodyLen > 0u) && (NULL != pstRes->pu8Body))
  {
    pu8Copy = (uint8 *)malloc(pstRes->uBodyLen);
    if (NULL == pu8Copy)
    {
      iRet = DM_PLUG_ERR_QUEUE;
      iStatus = DM_PLUG_ERR_QUEUE;
    }
    else
    {
      memcpy(pu8Copy, pstRes->pu8Body, pstRes->uBodyLen);
    }
  }
  if (NULL != pstW->pstRespOut)
  {
    pstW->pstRespOut->iStatus = iStatus;
    pstW->pstRespOut->pu8Body = pu8Copy;
    pstW->pstRespOut->uLen = (NULL != pu8Copy) ? pstRes->uBodyLen : 0u;
  }
  else
  {
    free(pu8Copy);
  }
  pstW->iRet = iRet;

  if (0 != pstW->bHasCond)
  {
    uv_mutex_lock(&pstCli->stLock);
    pstW->bDone = 1;
    uv_cond_signal(&pstW->stCond);
    uv_mutex_unlock(&pstCli->stLock);
  }
  else
  {
    pstW->bDone = 1;
  }
  return;
}

static void dm__plug_cli_on_plug_resp(dm_io void *pvUserdata, dm_in int iStatus,
                                      dm_in const uint8 *pu8Body, dm_in size_t uBodyLen)
{
  dm__plug_cli_waiter_st *pstW = (dm__plug_cli_waiter_st *)pvUserdata;
  dm_plug_client_t *pstCli = (NULL != pstW) ? pstW->pstCli : NULL;
  dm__plug_cli_res_st stRes;

  if (NULL == pstCli)
  {
    return;
  }
  stRes.iRet = DM_PLUG_OK;
  stRes.iStatus = iStatus;
  stRes.pu8Body = pu8Body;
  stRes.uBodyLen = uBodyLen;
  dm__plug_cli_waiter_finish(pstCli, pstW, &stRes);
  dm__plug_cli_timer_refresh(pstCli);
  return;
}

static void dm__plug_cli_fail_all_waiters(dm_io dm_plug_client_t *pstCli, dm_in int iErr)
{
  dm__plug_cli_res_st stRes;

  stRes.iRet = iErr;
  stRes.iStatus = iErr;
  stRes.pu8Body = NULL;
  stRes.uBodyLen = 0u;
  while (NULL != pstCli->pstWaitHead)
  {
    dm__plug_cli_waiter_st *pstW = pstCli->pstWaitHead;
    if (0u != pstW->u32ReqID)
    {
      (void)dm_plug_request_cancel(pstCli->pstPlug, pstW->u32ReqID);
    }
    dm__plug_cli_waiter_finish(pstCli, pstW, &stRes);
  }
  return;
}

/* ============================ 共享单定时器（建连/请求/轮询） ============================ */

static void dm__plug_cli_notify_open_done(dm_io dm_plug_client_t *pstCli, dm_in int iErr)
{
  if (0 != pstCli->bOpenFinished)
  {
    return;
  }
  pstCli->u64OpenDeadlineMs = 0u;
  if (0 != pstCli->bBgThread)
  {
    uv_mutex_lock(&pstCli->stLock);
    pstCli->bOpenFinished = 1;
    pstCli->iOpenErr = iErr;
    pstCli->bConnected = (DM_PLUG_OK == iErr) ? 1 : 0;
    uv_cond_signal(&pstCli->stOpenCond);
    uv_mutex_unlock(&pstCli->stLock);
  }
  else
  {
    pstCli->bOpenFinished = 1;
    pstCli->iOpenErr = iErr;
    pstCli->bConnected = (DM_PLUG_OK == iErr) ? 1 : 0;
  }
  if ((DM_PLUG_OK == iErr) && (NULL != pstCli->pfOnConn))
  {
    pstCli->pfOnConn(pstCli->pvUser, 1, DM_PLUG_OK);
  }
  return;
}

static void dm__plug_cli_on_timer(dm_in uv_timer_t *pstTimer)
{
  dm_plug_client_t *pstCli = (dm_plug_client_t *)pstTimer->data;
  uint64 u64Now = uv_now(&pstCli->stLoop);

  if ((0 == pstCli->bOpenFinished) && (0u != pstCli->u64OpenDeadlineMs) &&
      (u64Now >= pstCli->u64OpenDeadlineMs))
  {
    dm__plug_cli_begin_close(pstCli, DM_PLUG_ERR_TIMEOUT);
    return;
  }
  for (;;)
  {
    dm__plug_cli_waiter_st *pstCur = pstCli->pstWaitHead;
    dm__plug_cli_waiter_st *pstDue = NULL;

    while (NULL != pstCur)
    {
      if ((0u != pstCur->u64DeadlineMs) && (u64Now >= pstCur->u64DeadlineMs))
      {
        pstDue = pstCur;
        break;
      }
      pstCur = pstCur->pstNext;
    }
    if (NULL == pstDue)
    {
      break;
    }
    if (0u != pstDue->u32ReqID)
    {
      (void)dm_plug_request_cancel(pstCli->pstPlug, pstDue->u32ReqID);
    }
    {
      dm__plug_cli_res_st stRes = {DM_PLUG_ERR_TIMEOUT, DM_PLUG_ERR_TIMEOUT, NULL, 0u};
      dm__plug_cli_waiter_finish(pstCli, pstDue, &stRes);
    }
  }
  if ((0 != pstCli->bPollActive) && (u64Now >= pstCli->u64PollDeadlineMs))
  {
    pstCli->bPollActive = 0;
    pstCli->u64PollDeadlineMs = 0u;
  }
  dm__plug_cli_timer_refresh(pstCli);
  return;
}

static void dm__plug_cli_timer_refresh(dm_io dm_plug_client_t *pstCli)
{
  uint64 u64Min = 0u;
  int iHas = 0;
  dm__plug_cli_waiter_st *pstCur = NULL;

  if ((0 == pstCli->iTimerInit) || (0 != pstCli->bClosing))
  {
    return;
  }
  if ((0 == pstCli->bOpenFinished) && (0u != pstCli->u64OpenDeadlineMs))
  {
    u64Min = pstCli->u64OpenDeadlineMs;
    iHas = 1;
  }
  if ((0 != pstCli->bPollActive) && (0u != pstCli->u64PollDeadlineMs))
  {
    if ((!iHas) || (pstCli->u64PollDeadlineMs < u64Min))
    {
      u64Min = pstCli->u64PollDeadlineMs;
      iHas = 1;
    }
  }
  pstCur = pstCli->pstWaitHead;
  while (NULL != pstCur)
  {
    if (0u != pstCur->u64DeadlineMs)
    {
      if ((!iHas) || (pstCur->u64DeadlineMs < u64Min))
      {
        u64Min = pstCur->u64DeadlineMs;
        iHas = 1;
      }
    }
    pstCur = pstCur->pstNext;
  }
  if (!iHas)
  {
    (void)uv_timer_stop(&pstCli->stTimer);
    return;
  }
  {
    uint64 u64Now = uv_now(&pstCli->stLoop);
    uint64 u64Delay = (u64Min > u64Now) ? (u64Min - u64Now) : 0u;
    (void)uv_timer_start(&pstCli->stTimer, dm__plug_cli_on_timer, u64Delay, 0u);
  }
  return;
}

/* ============================ 底层流/UDP/TLS 发送 ============================ */

static void dm__plug_cli_zeroize(dm_io void *pvBuf, dm_in size_t uLen)
{
  volatile uint8 *pu8Cur = (volatile uint8 *)pvBuf;
  size_t uIdx = 0u;

  if ((NULL == pvBuf) || (0u == uLen))
  {
    return;
  }
  for (uIdx = 0u; uIdx < uLen; uIdx++)
  {
    pu8Cur[uIdx] = 0u;
  }
  return;
}

static void dm__plug_cli_on_write_done(dm_in uv_write_t *pstReq, dm_in int iStatus)
{
  dm__plug_cli_write_st *pstWr = (dm__plug_cli_write_st *)pstReq;

  (void)iStatus;
  if (0u != pstWr->u8Sensitive)
  {
    dm__plug_cli_zeroize(pstWr->au8Data, pstWr->uLen);
  }
  free(pstWr);
  return;
}

static int dm__plug_cli_stream_write(dm_io uv_stream_t *pstStream,
                                     dm_in const dm__plug_cli_tx_st *pstTx)
{
  size_t uTotal = pstTx->uLenA + pstTx->uLenB;
  dm__plug_cli_write_st *pstWr = NULL;
  uv_buf_t stBuf;

  if (0u == uTotal)
  {
    return 0;
  }
  if ((0u == pstStream->write_queue_size) && (uTotal <= DM__CLI_TX_FAST_MAX))
  {
    uint8 au8Stack[DM__CLI_TX_FAST_MAX];
    int iSent = 0;
    size_t uSkip = 0u;
    size_t uRem = 0u;

    if ((pstTx->uLenA > 0u) && (NULL != pstTx->pu8A))
    {
      memcpy(au8Stack, pstTx->pu8A, pstTx->uLenA);
    }
    if ((pstTx->uLenB > 0u) && (NULL != pstTx->pu8B))
    {
      memcpy(au8Stack + pstTx->uLenA, pstTx->pu8B, pstTx->uLenB);
    }
    stBuf = uv_buf_init((char *)au8Stack, (unsigned int)uTotal);
    iSent = uv_try_write(pstStream, &stBuf, 1u);
    if (iSent == (int)uTotal)
    {
      if (0u != pstTx->u8Sensitive)
      {
        dm__plug_cli_zeroize(au8Stack, uTotal);
      }
      return 0;
    }
    if (iSent >= 0)
    {
      uSkip = (size_t)iSent;
    }
    else if (UV_EAGAIN != iSent)
    {
      if (0u != pstTx->u8Sensitive)
      {
        dm__plug_cli_zeroize(au8Stack, uTotal);
      }
      return -1;
    }
    uRem = uTotal - uSkip;
    pstWr = (dm__plug_cli_write_st *)malloc(sizeof(dm__plug_cli_write_st) + uRem);
    if (NULL == pstWr)
    {
      if (0u != pstTx->u8Sensitive)
      {
        dm__plug_cli_zeroize(au8Stack, uTotal);
      }
      return -1;
    }
    pstWr->uLen = uRem;
    pstWr->u8Sensitive = pstTx->u8Sensitive;
    memcpy(pstWr->au8Data, au8Stack + uSkip, uRem);
    if (0u != pstTx->u8Sensitive)
    {
      dm__plug_cli_zeroize(au8Stack, uTotal);
    }
    stBuf = uv_buf_init((char *)pstWr->au8Data, (unsigned int)uRem);
    if (0 != uv_write(&pstWr->stReq, pstStream, &stBuf, 1u, dm__plug_cli_on_write_done))
    {
      if (0u != pstWr->u8Sensitive)
      {
        dm__plug_cli_zeroize(pstWr->au8Data, pstWr->uLen);
      }
      free(pstWr);
      return -1;
    }
    return 0;
  }
  pstWr = (dm__plug_cli_write_st *)malloc(sizeof(dm__plug_cli_write_st) + uTotal);
  if (NULL == pstWr)
  {
    return -1;
  }
  pstWr->uLen = uTotal;
  pstWr->u8Sensitive = pstTx->u8Sensitive;
  if ((pstTx->uLenA > 0u) && (NULL != pstTx->pu8A))
  {
    memcpy(pstWr->au8Data, pstTx->pu8A, pstTx->uLenA);
  }
  if ((pstTx->uLenB > 0u) && (NULL != pstTx->pu8B))
  {
    memcpy(pstWr->au8Data + pstTx->uLenA, pstTx->pu8B, pstTx->uLenB);
  }
  stBuf = uv_buf_init((char *)pstWr->au8Data, (unsigned int)uTotal);
  if (0 != uv_write(&pstWr->stReq, pstStream, &stBuf, 1u, dm__plug_cli_on_write_done))
  {
    if (0u != pstWr->u8Sensitive)
    {
      dm__plug_cli_zeroize(pstWr->au8Data, pstWr->uLen);
    }
    free(pstWr);
    return -1;
  }
  return 0;
}

static void dm__plug_cli_on_udp_close_check(dm_io dm_plug_client_t *pstCli)
{
  if ((0 != pstCli->bClosing) && (0u == pstCli->u32UdpInFlight) &&
      (0u != pstCli->u8TransportInit) && (0u == pstCli->u8TransportClosed))
  {
    pstCli->u8TransportClosed = 1u;
    uv_close((uv_handle_t *)&pstCli->stUdp, NULL);
  }
  return;
}

static void dm__plug_cli_on_udp_send_done(dm_in uv_udp_send_t *pstReq, dm_in int iStatus)
{
  dm__plug_cli_udp_send_st *pstWrap = (dm__plug_cli_udp_send_st *)pstReq;
  dm_plug_client_t *pstCli = pstWrap->pstCli;

  (void)iStatus;
  if (0u != pstWrap->u8Sensitive)
  {
    dm__plug_cli_zeroize(pstWrap->au8Data, pstWrap->uLen);
  }
  free(pstWrap);
  if (pstCli->u32UdpInFlight > 0u)
  {
    pstCli->u32UdpInFlight--;
  }
  dm__plug_cli_on_udp_close_check(pstCli);
  return;
}

static int dm__plug_cli_udp_write(dm_io dm_plug_client_t *pstCli,
                                  dm_in const dm__plug_cli_tx_st *pstTx)
{
  size_t uTotal = pstTx->uLenA + pstTx->uLenB;
  dm__plug_cli_udp_send_st *pstWrap = NULL;
  uv_buf_t stBuf;

  if (uTotal > DM__CLI_UDP_TOTAL_MAX)
  {
    return -1;
  }
  if (uTotal <= DM__CLI_TX_FAST_MAX)
  {
    uint8 au8Stack[DM__CLI_TX_FAST_MAX];
    int iSent = 0;

    if ((pstTx->uLenA > 0u) && (NULL != pstTx->pu8A))
    {
      memcpy(au8Stack, pstTx->pu8A, pstTx->uLenA);
    }
    if ((pstTx->uLenB > 0u) && (NULL != pstTx->pu8B))
    {
      memcpy(au8Stack + pstTx->uLenA, pstTx->pu8B, pstTx->uLenB);
    }
    stBuf = uv_buf_init((char *)au8Stack, (unsigned int)uTotal);
    iSent =
        uv_udp_try_send(&pstCli->stUdp, &stBuf, 1u, (const struct sockaddr *)&pstCli->stPeerAddr);
    if (0u != pstTx->u8Sensitive)
    {
      dm__plug_cli_zeroize(au8Stack, uTotal);
    }
    if (iSent >= 0)
    {
      return 0;
    }
    if (UV_EAGAIN != iSent)
    {
      return -1;
    }
  }
  pstWrap = (dm__plug_cli_udp_send_st *)malloc(sizeof(dm__plug_cli_udp_send_st) + uTotal);
  if (NULL == pstWrap)
  {
    return -1;
  }
  pstWrap->pstCli = pstCli;
  pstWrap->uLen = uTotal;
  pstWrap->u8Sensitive = pstTx->u8Sensitive;
  if ((pstTx->uLenA > 0u) && (NULL != pstTx->pu8A))
  {
    memcpy(pstWrap->au8Data, pstTx->pu8A, pstTx->uLenA);
  }
  if ((pstTx->uLenB > 0u) && (NULL != pstTx->pu8B))
  {
    memcpy(pstWrap->au8Data + pstTx->uLenA, pstTx->pu8B, pstTx->uLenB);
  }
  stBuf = uv_buf_init((char *)pstWrap->au8Data, (unsigned int)uTotal);
  pstCli->u32UdpInFlight++;
  if (0 != uv_udp_send(&pstWrap->stReq, &pstCli->stUdp, &stBuf, 1u,
                       (const struct sockaddr *)&pstCli->stPeerAddr, dm__plug_cli_on_udp_send_done))
  {
    pstCli->u32UdpInFlight--;
    if (0u != pstWrap->u8Sensitive)
    {
      dm__plug_cli_zeroize(pstWrap->au8Data, pstWrap->uLen);
    }
    free(pstWrap);
    return -1;
  }
  return 0;
}

/* ============================ TLS 客户端内存 BIO ============================ */
#ifdef DM_ENABLE_TLS
static int dm__plug_cli_tls_bio_send(dm_io void *pvCtx, dm_in const unsigned char *pu8Buf,
                                     dm_in size_t uLen)
{
  dm_plug_client_t *pstCli = (dm_plug_client_t *)pvCtx;
  dm__plug_cli_tx_st stTx;

  if (0 != pstCli->bClosing)
  {
    return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
  }
  memset(&stTx, 0, sizeof(stTx));
  stTx.pu8A = (const uint8 *)pu8Buf;
  stTx.uLenA = uLen;
  if (0 != dm__plug_cli_stream_write((uv_stream_t *)&pstCli->stTcp, &stTx))
  {
    return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
  }
  return (int)uLen;
}

static int dm__plug_cli_tls_bio_recv(dm_io void *pvCtx, dm_out unsigned char *pu8Buf,
                                     dm_in size_t uLen)
{
  dm_plug_client_t *pstCli = (dm_plug_client_t *)pvCtx;
  uint32 u32Avail = pstCli->u32EncLen - pstCli->u32EncOff;
  uint32 u32Take = 0u;

  if (0u == u32Avail)
  {
    return MBEDTLS_ERR_SSL_WANT_READ;
  }
  u32Take = (uLen < (size_t)u32Avail) ? (uint32)uLen : u32Avail;
  memcpy(pu8Buf, pstCli->pu8EncRx + pstCli->u32EncOff, (size_t)u32Take);
  pstCli->u32EncOff += u32Take;
  if (pstCli->u32EncOff == pstCli->u32EncLen)
  {
    pstCli->u32EncOff = 0u;
    pstCli->u32EncLen = 0u;
  }
  return (int)u32Take;
}

static int dm__plug_cli_tls_init(dm_io dm_plug_client_t *pstCli,
                                 dm_in const dm_plug_tls_opt_st *pstTls)
{
  int iRc = 0;

  /* P2-1 / P2-4: 拒绝半配 cert/key、开启校验却无 CA、以及超长 SNI */
  if (NULL != pstTls)
  {
    if ((NULL != pstTls->pcCertPem) != (NULL != pstTls->pcKeyPem))
    {
      return DM_PLUG_ERR_ARG;
    }
    if ((0u != pstTls->bVerifyPeer) && ((NULL == pstTls->pcCaPem) || ('\0' == pstTls->pcCaPem[0])))
    {
      return DM_PLUG_ERR_ARG;
    }
    if ((NULL != pstTls->pcServerName) && (strlen(pstTls->pcServerName) >= 254u))
    {
      return DM_PLUG_ERR_ARG;
    }
  }
  uv_once(&g_stPlugPsaOnce, dm__plug_cli_psa_init_once);
  if (0 == g_iPlugPsaOk)
  {
    return DM_PLUG_ERR_TLS;
  }
  mbedtls_ssl_init(&pstCli->stSsl);
  mbedtls_ssl_config_init(&pstCli->stSslConf);
  mbedtls_x509_crt_init(&pstCli->stCaCert);
  mbedtls_x509_crt_init(&pstCli->stOwnCert);
  mbedtls_pk_init(&pstCli->stOwnKey);
  mbedtls_entropy_init(&pstCli->stEntropy);
  mbedtls_ctr_drbg_init(&pstCli->stDrbg);
  pstCli->u8TlsInit = 1u;

  iRc = mbedtls_ctr_drbg_seed(&pstCli->stDrbg, mbedtls_entropy_func, &pstCli->stEntropy,
                              (const unsigned char *)"dm_plug_tls", 11u);
  if (0 != iRc)
  {
    return DM_PLUG_ERR_TLS;
  }
  iRc = mbedtls_ssl_config_defaults(&pstCli->stSslConf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
  if (0 != iRc)
  {
    return DM_PLUG_ERR_TLS;
  }
  mbedtls_ssl_conf_min_tls_version(&pstCli->stSslConf, MBEDTLS_SSL_VERSION_TLS1_2);
  mbedtls_ssl_conf_max_tls_version(&pstCli->stSslConf, MBEDTLS_SSL_VERSION_TLS1_3);
  mbedtls_ssl_conf_rng(&pstCli->stSslConf, mbedtls_ctr_drbg_random, &pstCli->stDrbg);

  if ((NULL != pstTls) && (NULL != pstTls->pcCaPem))
  {
    if (0 != mbedtls_x509_crt_parse_file(&pstCli->stCaCert, pstTls->pcCaPem))
    {
      return DM_PLUG_ERR_TLS;
    }
    mbedtls_ssl_conf_ca_chain(&pstCli->stSslConf, &pstCli->stCaCert, NULL);
  }
  pstCli->u8VerifyPeer = (NULL != pstTls) ? ((0u != pstTls->bVerifyPeer) ? 1u : 0u) : 1u;
  mbedtls_ssl_conf_authmode(&pstCli->stSslConf, (0u != pstCli->u8VerifyPeer)
                                                    ? MBEDTLS_SSL_VERIFY_REQUIRED
                                                    : MBEDTLS_SSL_VERIFY_NONE);
  if ((NULL != pstTls) && (NULL != pstTls->pcCertPem) && (NULL != pstTls->pcKeyPem))
  {
    if ((0 != mbedtls_x509_crt_parse_file(&pstCli->stOwnCert, pstTls->pcCertPem)) ||
        (0 != mbedtls_pk_parse_keyfile(&pstCli->stOwnKey, pstTls->pcKeyPem, NULL,
                                       mbedtls_ctr_drbg_random, &pstCli->stDrbg)) ||
        (0 != mbedtls_ssl_conf_own_cert(&pstCli->stSslConf, &pstCli->stOwnCert, &pstCli->stOwnKey)))
    {
      return DM_PLUG_ERR_TLS;
    }
  }
  if (0 != mbedtls_ssl_setup(&pstCli->stSsl, &pstCli->stSslConf))
  {
    return DM_PLUG_ERR_TLS;
  }
  if ((NULL != pstTls) && (NULL != pstTls->pcServerName) && ('\0' != pstTls->pcServerName[0]))
  {
    (void)snprintf(pstCli->acSni, sizeof(pstCli->acSni), "%s", pstTls->pcServerName);
    if (0 != mbedtls_ssl_set_hostname(&pstCli->stSsl, pstCli->acSni))
    {
      return DM_PLUG_ERR_TLS;
    }
  }
  mbedtls_ssl_set_bio(&pstCli->stSsl, pstCli, dm__plug_cli_tls_bio_send, dm__plug_cli_tls_bio_recv,
                      NULL);
  return DM_PLUG_OK;
}

static void dm__plug_cli_tls_fini(dm_io dm_plug_client_t *pstCli)
{
  if (NULL != pstCli->pu8EncRx)
  {
    free(pstCli->pu8EncRx);
    pstCli->pu8EncRx = NULL;
  }
  if (0u != pstCli->u8TlsInit)
  {
    mbedtls_ssl_free(&pstCli->stSsl);
    mbedtls_ssl_config_free(&pstCli->stSslConf);
    mbedtls_x509_crt_free(&pstCli->stCaCert);
    mbedtls_x509_crt_free(&pstCli->stOwnCert);
    mbedtls_pk_free(&pstCli->stOwnKey);
    mbedtls_ctr_drbg_free(&pstCli->stDrbg);
    mbedtls_entropy_free(&pstCli->stEntropy);
    mbedtls_platform_zeroize(&pstCli->stOwnKey, sizeof(pstCli->stOwnKey));
    pstCli->u8TlsInit = 0u;
  }
  return;
}

static int dm__plug_cli_tls_enc_append(dm_io dm_plug_client_t *pstCli, dm_in const uint8 *pu8In,
                                       dm_in uint32 u32Len)
{
  uint32 u32Avail = pstCli->u32EncLen - pstCli->u32EncOff;
  uint32 u32Need = 0u;

  if ((pstCli->u32EncOff > 0u) && (u32Avail > 0u))
  {
    memmove(pstCli->pu8EncRx, pstCli->pu8EncRx + pstCli->u32EncOff, (size_t)u32Avail);
  }
  pstCli->u32EncOff = 0u;
  pstCli->u32EncLen = u32Avail;
  if (u32Len > (DM__CLI_ENC_RX_MAX - pstCli->u32EncLen))
  {
    return DM_PLUG_ERR_WIRE;
  }
  u32Need = pstCli->u32EncLen + u32Len;
  if (u32Need > pstCli->u32EncCap)
  {
    uint32 u32NewCap = (0u == pstCli->u32EncCap) ? 16384u : (pstCli->u32EncCap * 2u);
    uint8 *pu8New = NULL;
    while (u32NewCap < u32Need)
    {
      u32NewCap *= 2u;
    }
    if (u32NewCap > DM__CLI_ENC_RX_MAX)
    {
      u32NewCap = DM__CLI_ENC_RX_MAX;
    }
    pu8New = (uint8 *)realloc(pstCli->pu8EncRx, (size_t)u32NewCap);
    if (NULL == pu8New)
    {
      return DM_PLUG_ERR_QUEUE;
    }
    pstCli->pu8EncRx = pu8New;
    pstCli->u32EncCap = u32NewCap;
  }
  memcpy(pstCli->pu8EncRx + pstCli->u32EncLen, pu8In, (size_t)u32Len);
  pstCli->u32EncLen = u32Need;
  return DM_PLUG_OK;
}

static void dm__plug_cli_tls_drain_plain(dm_io dm_plug_client_t *pstCli)
{
  uint8 au8Plain[DM__CLI_PLAIN_CHUNK];

  while (0 == pstCli->bClosing)
  {
    int iRet = mbedtls_ssl_read(&pstCli->stSsl, au8Plain, sizeof(au8Plain));
    if (iRet > 0)
    {
      (void)dm_plug_on_bytes(pstCli->pstPlug, au8Plain, (size_t)iRet);
      continue;
    }
    if (MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET == iRet)
    {
      continue;
    }
    if ((MBEDTLS_ERR_SSL_WANT_READ == iRet) || (MBEDTLS_ERR_SSL_WANT_WRITE == iRet))
    {
      break;
    }
    dm__plug_cli_begin_close(pstCli, (0 == iRet) ? DM_PLUG_ERR_NOT_CON : DM_PLUG_ERR_TLS);
    return;
  }
  return;
}

static void dm__plug_cli_tls_step_hs(dm_io dm_plug_client_t *pstCli)
{
  int iRet = mbedtls_ssl_handshake(&pstCli->stSsl);

  if (0 == iRet)
  {
    pstCli->u8TlsHsDone = 1u;
    (void)dm_plug_on_connected(pstCli->pstPlug);
    dm__plug_cli_notify_open_done(pstCli, DM_PLUG_OK);
    dm__plug_cli_timer_refresh(pstCli);
    dm__plug_cli_tls_drain_plain(pstCli);
    return;
  }
  if ((MBEDTLS_ERR_SSL_WANT_READ == iRet) || (MBEDTLS_ERR_SSL_WANT_WRITE == iRet))
  {
    return;
  }
  dm__plug_cli_begin_close(pstCli, DM_PLUG_ERR_TLS);
  return;
}

static int dm__plug_cli_tls_write(dm_io dm_plug_client_t *pstCli,
                                  dm_in const dm__plug_cli_tx_st *pstTx)
{
  size_t uTotal = pstTx->uLenA + pstTx->uLenB;
  uint8 au8Stack[DM__CLI_TX_FAST_MAX];
  uint8 *pu8Buf = au8Stack;
  size_t uOff = 0u;
  int iRc = 0;

  if (0u == pstCli->u8TlsHsDone)
  {
    return -1;
  }
  if (uTotal > sizeof(au8Stack))
  {
    pu8Buf = (uint8 *)malloc(uTotal);
    if (NULL == pu8Buf)
    {
      return -1;
    }
  }
  if ((pstTx->uLenA > 0u) && (NULL != pstTx->pu8A))
  {
    memcpy(pu8Buf, pstTx->pu8A, pstTx->uLenA);
  }
  if ((pstTx->uLenB > 0u) && (NULL != pstTx->pu8B))
  {
    memcpy(pu8Buf + pstTx->uLenA, pstTx->pu8B, pstTx->uLenB);
  }
  while (uOff < uTotal)
  {
    int iRet = mbedtls_ssl_write(&pstCli->stSsl, pu8Buf + uOff, uTotal - uOff);
    if (iRet > 0)
    {
      uOff += (size_t)iRet;
      continue;
    }
    iRc = -1;
    break;
  }
  if (0u != pstTx->u8Sensitive)
  {
    dm__plug_cli_zeroize(pu8Buf, uTotal);
  }
  if (pu8Buf != au8Stack)
  {
    free(pu8Buf);
  }
  return iRc;
}
#endif /* DM_ENABLE_TLS */

/* ============================ Tier A 传输桥接 ============================ */

static int dm__plug_cli_plug_send(dm_in void *pvUserdata, dm_in const void *pvHead,
                                  dm_in size_t uHeadLen, dm_in const void *pvBody,
                                  dm_in size_t uBodyLen)
{
  dm_plug_client_t *pstCli = (dm_plug_client_t *)pvUserdata;
  dm__plug_cli_tx_st stTx;

  if ((NULL == pstCli) || (0 != pstCli->bClosing) || ((uHeadLen > 0u) && (NULL == pvHead)) ||
      ((uBodyLen > 0u) && (NULL == pvBody)))
  {
    return -1;
  }
  memset(&stTx, 0, sizeof(stTx));
  stTx.pu8A = (const uint8 *)pvHead;
  stTx.uLenA = uHeadLen;
  stTx.pu8B = (const uint8 *)pvBody;
  stTx.uLenB = uBodyLen;
  if ((NULL != pvHead) && (uHeadLen >= DM_FRAME_HEAD) &&
      (0u != (((uint)((const uint8 *)pvHead)[3]) & (uint)DM_FRAME_F_SENSITIVE)))
  {
    stTx.u8Sensitive = 1u;
  }
  if (DM_PLUG_PROTO_TCP == pstCli->u16Proto)
  {
    return dm__plug_cli_stream_write((uv_stream_t *)&pstCli->stTcp, &stTx);
  }
  if (DM_PLUG_PROTO_IPC == pstCli->u16Proto)
  {
    return dm__plug_cli_stream_write((uv_stream_t *)&pstCli->stPipe, &stTx);
  }
  if (DM_PLUG_PROTO_UDP == pstCli->u16Proto)
  {
    return dm__plug_cli_udp_write(pstCli, &stTx);
  }
#ifdef DM_ENABLE_TLS
  if (DM_PLUG_PROTO_TLS == pstCli->u16Proto)
  {
    return dm__plug_cli_tls_write(pstCli, &stTx);
  }
#endif
  return -1;
}

static void dm__plug_cli_plug_wire_err(dm_io void *pvUserdata, dm_in int iErr)
{
  dm_plug_client_t *pstCli = (dm_plug_client_t *)pvUserdata;
  dm__plug_cli_begin_close(pstCli, iErr);
  return;
}

static void dm__plug_cli_plug_on_req(dm_io void *pvUserdata, dm_in const dm_plug_in_req_st *pstReq)
{
  dm_plug_client_t *pstCli = (dm_plug_client_t *)pvUserdata;
  if (NULL != pstCli->pfOnReq)
  {
    pstCli->pfOnReq(pstCli->pvUser, pstReq);
  }
  return;
}

static void dm__plug_cli_plug_on_notify(dm_io void *pvUserdata,
                                        dm_in const dm_plug_notify_st *pstNote)
{
  dm_plug_client_t *pstCli = (dm_plug_client_t *)pvUserdata;
  if (NULL != pstCli->pfOnNotify)
  {
    pstCli->pfOnNotify(pstCli->pvUser, pstNote);
  }
  return;
}

/* ============================ 底层读/连/关回调 ============================ */

static void dm__plug_cli_on_alloc(dm_in uv_handle_t *pstHandle, dm_in size_t uSuggested,
                                  dm_out uv_buf_t *pstBuf)
{
  dm_plug_client_t *pstCli = (dm_plug_client_t *)pstHandle->data;
  (void)uSuggested;
  pstBuf->base = (char *)pstCli->pu8Scratch;
  pstBuf->len = DM__CLI_SCRATCH_SIZE;
  return;
}

static void dm__plug_cli_on_stream_read(dm_in uv_stream_t *pstStream, dm_in ssize_t iNRead,
                                        dm_in const uv_buf_t *pstBuf)
{
  dm_plug_client_t *pstCli = (dm_plug_client_t *)pstStream->data;

  if (iNRead > 0)
  {
#ifdef DM_ENABLE_TLS
    if (DM_PLUG_PROTO_TLS == pstCli->u16Proto)
    {
      if (DM_PLUG_OK !=
          dm__plug_cli_tls_enc_append(pstCli, (const uint8 *)pstBuf->base, (uint32)iNRead))
      {
        dm__plug_cli_begin_close(pstCli, DM_PLUG_ERR_TLS);
        return;
      }
      if (0u == pstCli->u8TlsHsDone)
      {
        dm__plug_cli_tls_step_hs(pstCli);
      }
      else
      {
        dm__plug_cli_tls_drain_plain(pstCli);
      }
      return;
    }
#endif
    (void)dm_plug_on_bytes(pstCli->pstPlug, pstBuf->base, (size_t)iNRead);
  }
  else if (iNRead < 0)
  {
    dm__plug_cli_begin_close(pstCli, DM_PLUG_ERR_NOT_CON);
  }
  return;
}

static void dm__plug_cli_on_udp_recv(dm_in uv_udp_t *pstHandle, dm_in ssize_t iNRead,
                                     dm_in const uv_buf_t *pstBuf,
                                     dm_in const struct sockaddr *pstAddr, dm_in unsigned uiFlags)
{
  dm_plug_client_t *pstCli = (dm_plug_client_t *)pstHandle->data;
  dm_frame_head_st stHead;
  size_t uTotal = 0u;

  (void)uiFlags;
  if ((iNRead <= 0) || (NULL == pstAddr) || (0 != pstCli->bClosing))
  {
    return;
  }
  /* P1-4: 校验来源地址必须严格匹配目标对端，忽略第三方杂散数据报 */
  if (!dm__plug_cli_addr_equal(pstAddr, (const struct sockaddr *)&pstCli->stPeerAddr))
  {
    return;
  }
  /* P1-4: UDP 一包一帧独立校验，畸形/截断包静默丢弃，绝不污染流式半包缓冲或断开客户端 */
  if ((size_t)iNRead < DM_FRAME_HEAD)
  {
    return;
  }
  if (0 != dm_frame_get((const uint8 *)pstBuf->base, &stHead))
  {
    return;
  }
  uTotal = (size_t)dm_frame_head_bytes(&stHead) + (size_t)stHead.u32Len;
  if (uTotal != (size_t)iNRead)
  {
    return;
  }
  (void)dm_plug_on_bytes(pstCli->pstPlug, pstBuf->base, (size_t)iNRead);
  return;
}

static void dm__plug_cli_on_connect(dm_in uv_connect_t *pstReq, dm_in int iStatus)
{
  dm_plug_client_t *pstCli = (dm_plug_client_t *)pstReq->data;
  uv_stream_t *pstStream = (DM_PLUG_PROTO_IPC == pstCli->u16Proto) ? (uv_stream_t *)&pstCli->stPipe
                                                                   : (uv_stream_t *)&pstCli->stTcp;

  if (0 != pstCli->bClosing)
  {
    return;
  }
  if (0 != iStatus)
  {
    dm__plug_cli_begin_close(pstCli, DM_PLUG_ERR_NOT_CON);
    return;
  }
  if (DM_PLUG_PROTO_IPC != pstCli->u16Proto)
  {
    (void)uv_tcp_nodelay(&pstCli->stTcp, 1);
  }
  if (0 != uv_read_start(pstStream, dm__plug_cli_on_alloc, dm__plug_cli_on_stream_read))
  {
    dm__plug_cli_begin_close(pstCli, DM_PLUG_ERR_NOT_CON);
    return;
  }
#ifdef DM_ENABLE_TLS
  if (DM_PLUG_PROTO_TLS == pstCli->u16Proto)
  {
    dm__plug_cli_tls_step_hs(pstCli);
    return;
  }
#endif
  (void)dm_plug_on_connected(pstCli->pstPlug);
  dm__plug_cli_notify_open_done(pstCli, DM_PLUG_OK);
  dm__plug_cli_timer_refresh(pstCli);
  return;
}

static void dm__plug_cli_begin_close(dm_io dm_plug_client_t *pstCli, dm_in int iErr)
{
  int iWasConnected = pstCli->bConnected;

  if (0 != pstCli->bClosing)
  {
    return;
  }
  if (0 != pstCli->bBgThread)
  {
    uv_mutex_lock(&pstCli->stLock);
    pstCli->bClosing = 1;
    pstCli->bConnected = 0;
    uv_mutex_unlock(&pstCli->stLock);
  }
  else
  {
    pstCli->bClosing = 1;
    pstCli->bConnected = 0;
  }

  if (0 == pstCli->bOpenFinished)
  {
    dm__plug_cli_notify_open_done(pstCli, (DM_PLUG_OK != iErr) ? iErr : DM_PLUG_ERR_NOT_CON);
  }
  /* 必须先以真实传输错误失败所有在途 waiter，再调 dm_plug_on_disconnected（避免 Tier A 回调误填
   * DM_PLUG_OK） */
  dm__plug_cli_fail_all_waiters(pstCli, (DM_PLUG_OK != iErr) ? iErr : DM_PLUG_ERR_NOT_CON);
  if (NULL != pstCli->pstPlug)
  {
    dm_plug_on_disconnected(pstCli->pstPlug);
  }

  if (0 != pstCli->iTimerInit)
  {
    (void)uv_timer_stop(&pstCli->stTimer);
    if (!uv_is_closing((uv_handle_t *)&pstCli->stTimer))
    {
      uv_close((uv_handle_t *)&pstCli->stTimer, NULL);
    }
    pstCli->iTimerInit = 0;
  }
  if ((0u != pstCli->u8TransportInit) && (0u == pstCli->u8TransportClosed))
  {
    if (DM_PLUG_PROTO_UDP == pstCli->u16Proto)
    {
      (void)uv_udp_recv_stop(&pstCli->stUdp);
      dm__plug_cli_on_udp_close_check(pstCli);
    }
    else if (DM_PLUG_PROTO_IPC == pstCli->u16Proto)
    {
      pstCli->u8TransportClosed = 1u;
      uv_close((uv_handle_t *)&pstCli->stPipe, NULL);
    }
    else
    {
      pstCli->u8TransportClosed = 1u;
      uv_close((uv_handle_t *)&pstCli->stTcp, NULL);
    }
  }
  /* P0-3: 不在此处关 stAsync；stAsync 唯一由 dm__plug_cli_on_async 观测到 u8CloseReq!=0 后关闭 */
  if ((0 != iWasConnected) && (NULL != pstCli->pfOnConn))
  {
    pstCli->pfOnConn(pstCli->pvUser, 0, iErr);
  }
  return;
}

/* ============================ IO 线程命令队列处理 ============================ */

static void dm__plug_cli_exec_cmd(dm_io dm_plug_client_t *pstCli, dm_io dm__plug_cli_cmd_st *pstCmd)
{
  if (DM__CLI_CMD_REQ == pstCmd->u8Kind)
  {
    dm__plug_cli_waiter_st *pstW = pstCmd->pstWait;
    dm_plug_req_opt_st stOpt;
    uint32 u32TimeoutMs = 0u;
    int iRc = DM_PLUG_OK;

    if ((0 != pstCli->bClosing) || (0 == pstCli->bConnected))
    {
      dm__plug_cli_res_st stRes = {DM_PLUG_ERR_NOT_CON, DM_PLUG_ERR_NOT_CON, NULL, 0u};
      dm__plug_cli_waiter_finish(pstCli, pstW, &stRes);
      return;
    }
    u32TimeoutMs = (0u != pstCmd->u32TimeoutMs) ? pstCmd->u32TimeoutMs : DM_PLUG_DEFAULT_TIMEOUT_MS;
    uv_update_time(&pstCli->stLoop);
    pstW->pstCli = pstCli;
    pstW->u64DeadlineMs = uv_now(&pstCli->stLoop) + (uint64)u32TimeoutMs;
    dm__plug_cli_waiter_add(pstCli, pstW);

    memset(&stOpt, 0, sizeof(stOpt));
    stOpt.u16OpID = pstCmd->u16ID;
    stOpt.u16SubOp = pstCmd->u16SubID;
    stOpt.pvBody = pstCmd->pu8Borrow;
    stOpt.uBodyLen = pstCmd->uLen;
    stOpt.u32TimeoutMs = u32TimeoutMs;
    stOpt.pfOnResp = dm__plug_cli_on_plug_resp;
    stOpt.pvUserdata = pstW;
    stOpt.u8Flag = pstCmd->u8Flag;

    iRc = dm_plug_request(pstCli->pstPlug, &stOpt, &pstW->u32ReqID);
    if (DM_PLUG_OK != iRc)
    {
      dm__plug_cli_res_st stRes = {iRc, iRc, NULL, 0u};
      dm__plug_cli_waiter_finish(pstCli, pstW, &stRes);
      return;
    }
    dm__plug_cli_timer_refresh(pstCli);
    return;
  }
  if (DM__CLI_CMD_RESP == pstCmd->u8Kind)
  {
    if ((0 == pstCli->bClosing) && (0 != pstCli->bConnected))
    {
      (void)dm_plug_response(pstCli->pstPlug, pstCmd->u32ReqID, pstCmd->iStatus, pstCmd->pu8Owned,
                             pstCmd->uLen);
    }
    free(pstCmd->pu8Owned);
    free(pstCmd);
    return;
  }
  if (DM__CLI_CMD_NOTIFY == pstCmd->u8Kind)
  {
    if ((0 == pstCli->bClosing) && (0 != pstCli->bConnected))
    {
      (void)dm_plug_notify(pstCli->pstPlug, pstCmd->u16ID, pstCmd->pu8Owned, pstCmd->uLen);
    }
    free(pstCmd->pu8Owned);
    free(pstCmd);
  }
  return;
}

static void dm__plug_cli_on_async(dm_in uv_async_t *pstAsync)
{
  dm_plug_client_t *pstCli = (dm_plug_client_t *)pstAsync->data;
  dm__plug_cli_cmd_st *pstList = NULL;
  uint8 u8Close = 0u;

  uv_mutex_lock(&pstCli->stLock);
  pstList = pstCli->pstCmdHead;
  pstCli->pstCmdHead = NULL;
  pstCli->pstCmdTail = NULL;
  u8Close = pstCli->u8CloseReq;
  uv_mutex_unlock(&pstCli->stLock);

  while (NULL != pstList)
  {
    dm__plug_cli_cmd_st *pstNext = pstList->pstNext;
    pstList->pstNext = NULL;
    dm__plug_cli_exec_cmd(pstCli, pstList);
    pstList = pstNext;
  }
  if (0u != u8Close)
  {
    dm__plug_cli_begin_close(pstCli, DM_PLUG_OK);
    if ((0 != pstCli->iAsyncInit) && (!uv_is_closing((uv_handle_t *)&pstCli->stAsync)))
    {
      uv_close((uv_handle_t *)&pstCli->stAsync, NULL);
      pstCli->iAsyncInit = 0;
    }
  }
  return;
}

/* ============================ 启动底层连接与后台线程 ============================ */

static int dm__plug_cli_start_transport(dm_io dm_plug_client_t *pstCli)
{
  int iRc = 0;

  if (0 != uv_timer_init(&pstCli->stLoop, &pstCli->stTimer))
  {
    return DM_PLUG_ERR_QUEUE;
  }
  pstCli->stTimer.data = pstCli;
  pstCli->iTimerInit = 1;
  pstCli->u64OpenDeadlineMs = uv_now(&pstCli->stLoop) + (uint64)pstCli->u32ConnectMs;

  if (DM_PLUG_PROTO_UDP == pstCli->u16Proto)
  {
    if ((0 != dm__plug_cli_parse_ip(pstCli->acHost, pstCli->u16Port, &pstCli->stPeerAddr)) ||
        (0 != uv_udp_init(&pstCli->stLoop, &pstCli->stUdp)))
    {
      return DM_PLUG_ERR_NOT_CON;
    }
    pstCli->stUdp.data = pstCli;
    pstCli->u8TransportInit = 1u;
    /* P1-4: IPv6 目标必须先显式绑定 [::]:0，否则 libuv 在 recv_start 会把句柄锁死到 AF_INET */
    if (AF_INET6 == pstCli->stPeerAddr.ss_family)
    {
      struct sockaddr_in6 stBind6;
      memset(&stBind6, 0, sizeof(stBind6));
      (void)uv_ip6_addr("::", 0, &stBind6);
      if (0 != uv_udp_bind(&pstCli->stUdp, (const struct sockaddr *)&stBind6, 0u))
      {
        return DM_PLUG_ERR_NOT_CON;
      }
    }
    if (0 != uv_udp_recv_start(&pstCli->stUdp, dm__plug_cli_on_alloc, dm__plug_cli_on_udp_recv))
    {
      return DM_PLUG_ERR_NOT_CON;
    }
    (void)dm_plug_on_connected(pstCli->pstPlug);
    dm__plug_cli_notify_open_done(pstCli, DM_PLUG_OK);
    dm__plug_cli_timer_refresh(pstCli);
    return DM_PLUG_OK;
  }

  if (DM_PLUG_PROTO_IPC == pstCli->u16Proto)
  {
    if (0 != uv_pipe_init(&pstCli->stLoop, &pstCli->stPipe, 0))
    {
      return DM_PLUG_ERR_NOT_CON;
    }
    pstCli->stPipe.data = pstCli;
    pstCli->u8TransportInit = 1u;
    pstCli->stConnReq.data = pstCli;
    uv_pipe_connect(&pstCli->stConnReq, &pstCli->stPipe, pstCli->acHost, dm__plug_cli_on_connect);
    dm__plug_cli_timer_refresh(pstCli);
    return DM_PLUG_OK;
  }

  /* TCP / TLS */
  iRc = dm__plug_cli_parse_ip(pstCli->acHost, pstCli->u16Port, &pstCli->stPeerAddr);
  if ((0 != iRc) || (0 != uv_tcp_init(&pstCli->stLoop, &pstCli->stTcp)))
  {
    return DM_PLUG_ERR_NOT_CON;
  }
  pstCli->stTcp.data = pstCli;
  pstCli->u8TransportInit = 1u;
  pstCli->stConnReq.data = pstCli;
  if (0 != uv_tcp_connect(&pstCli->stConnReq, &pstCli->stTcp,
                          (const struct sockaddr *)&pstCli->stPeerAddr, dm__plug_cli_on_connect))
  {
    return DM_PLUG_ERR_NOT_CON;
  }
  dm__plug_cli_timer_refresh(pstCli);
  return DM_PLUG_OK;
}

static void dm__plug_cli_io_thread_main(dm_io void *pvArg)
{
  dm_plug_client_t *pstCli = (dm_plug_client_t *)pvArg;
  int iRc = DM_PLUG_OK;

  /* P0-3: 与 dm__plug_cli_open_bg 持锁建线程同步，确保任意回调运行前 stIoThread/iThreadStarted
   * 均已可见
   */
  uv_mutex_lock(&pstCli->stLock);
  uv_mutex_unlock(&pstCli->stLock);

  iRc = dm__plug_cli_start_transport(pstCli);

  if (DM_PLUG_OK != iRc)
  {
    dm__plug_cli_begin_close(pstCli, iRc);
  }
  (void)uv_run(&pstCli->stLoop, UV_RUN_DEFAULT);

  /* 确保任何遗留队列命令都得到失败清理，杜绝业务线程永久阻塞 */
  uv_mutex_lock(&pstCli->stLock);
  while (NULL != pstCli->pstCmdHead)
  {
    dm__plug_cli_cmd_st *pstC = pstCli->pstCmdHead;
    pstCli->pstCmdHead = pstC->pstNext;
    uv_mutex_unlock(&pstCli->stLock);
    if (DM__CLI_CMD_REQ == pstC->u8Kind)
    {
      dm__plug_cli_res_st stRes = {DM_PLUG_ERR_NOT_CON, DM_PLUG_ERR_NOT_CON, NULL, 0u};
      dm__plug_cli_waiter_finish(pstCli, pstC->pstWait, &stRes);
    }
    else
    {
      free(pstC->pu8Owned);
      free(pstC);
    }
    uv_mutex_lock(&pstCli->stLock);
  }
  pstCli->pstCmdTail = NULL;
  uv_mutex_unlock(&pstCli->stLock);
  return;
}

static void dm__plug_cli_destroy_resources(dm_io dm_plug_client_t *pstCli)
{
  if (NULL == pstCli)
  {
    return;
  }
  if (0 != pstCli->iLoopInit)
  {
    (void)uv_loop_close(&pstCli->stLoop);
    pstCli->iLoopInit = 0;
  }
#ifdef DM_ENABLE_TLS
  dm__plug_cli_tls_fini(pstCli);
#endif
  if (NULL != pstCli->pstPlug)
  {
    dm_plug_destroy(pstCli->pstPlug);
    pstCli->pstPlug = NULL;
  }
  if (0 != pstCli->iWaitersCondInit)
  {
    uv_cond_destroy(&pstCli->stWaitersZeroCond);
  }
  if (0 != pstCli->iOpenCondInit)
  {
    uv_cond_destroy(&pstCli->stOpenCond);
  }
  if (0 != pstCli->iLockInit)
  {
    uv_mutex_destroy(&pstCli->stLock);
  }
  free(pstCli->pu8Scratch);
  free(pstCli);
  return;
}

static int dm__plug_cli_open_bg(dm_io dm_plug_client_t *pstCli)
{
  int iErr = DM_PLUG_OK;

  if ((0 != uv_mutex_init(&pstCli->stLock)) || (0 != uv_cond_init(&pstCli->stOpenCond)))
  {
    return DM_PLUG_ERR_QUEUE;
  }
  pstCli->iLockInit = 1;
  pstCli->iOpenCondInit = 1;
  if (0 != uv_cond_init(&pstCli->stWaitersZeroCond))
  {
    return DM_PLUG_ERR_QUEUE;
  }
  pstCli->iWaitersCondInit = 1;
  if (0 != uv_async_init(&pstCli->stLoop, &pstCli->stAsync, dm__plug_cli_on_async))
  {
    return DM_PLUG_ERR_QUEUE;
  }
  pstCli->stAsync.data = pstCli;
  pstCli->iAsyncInit = 1;

  /* P0-3: 持锁创建 IO 线程并置 iThreadStarted，消除启动竞态 */
  uv_mutex_lock(&pstCli->stLock);
  if (0 != uv_thread_create(&pstCli->stIoThread, dm__plug_cli_io_thread_main, pstCli))
  {
    uv_mutex_unlock(&pstCli->stLock);
    uv_close((uv_handle_t *)&pstCli->stAsync, NULL);
    (void)uv_run(&pstCli->stLoop, UV_RUN_DEFAULT);
    return DM_PLUG_ERR_QUEUE;
  }
  pstCli->iThreadStarted = 1;

  while (0 == pstCli->bOpenFinished)
  {
    uv_cond_wait(&pstCli->stOpenCond, &pstCli->stLock);
  }
  iErr = pstCli->iOpenErr;
  uv_mutex_unlock(&pstCli->stLock);
  return iErr;
}

static int dm__plug_cli_open_fg(dm_io dm_plug_client_t *pstCli)
{
  int iErr = dm__plug_cli_start_transport(pstCli);
  if (DM_PLUG_OK != iErr)
  {
    dm__plug_cli_begin_close(pstCli, iErr);
    (void)uv_run(&pstCli->stLoop, UV_RUN_DEFAULT);
    return iErr;
  }
  while (0 == pstCli->bOpenFinished)
  {
    if (0 == uv_run(&pstCli->stLoop, UV_RUN_ONCE))
    {
      break;
    }
  }
  iErr = pstCli->iOpenErr;
  if (DM_PLUG_OK != iErr)
  {
    dm__plug_cli_begin_close(pstCli, iErr);
    (void)uv_run(&pstCli->stLoop, UV_RUN_DEFAULT);
  }
  return iErr;
}

/* ============================ 公开 API 实现 ============================ */

dm_plug_client_t *dm_plug_client_open(dm_in const dm_plug_client_opt_st *pstOpt, dm_out int *piErr)
{
  dm_plug_client_t *pstCli = NULL;
  dm_plug_transport_st stTr;
  uint16 u16Proto = 0u;
  const char *pcHost = NULL;
  int iErr = DM_PLUG_ERR_ARG;

  if (NULL == pstOpt)
  {
    goto fail;
  }
  u16Proto = (0u == pstOpt->u16Proto) ? DM_PLUG_PROTO_TCP : pstOpt->u16Proto;
  if ((DM_PLUG_PROTO_TCP != u16Proto) && (DM_PLUG_PROTO_UDP != u16Proto) &&
      (DM_PLUG_PROTO_IPC != u16Proto) && (DM_PLUG_PROTO_TLS != u16Proto))
  {
    goto fail;
  }
  pcHost = ((NULL != pstOpt->pcHost) && ('\0' != pstOpt->pcHost[0])) ? pstOpt->pcHost : "127.0.0.1";
  if ((DM_PLUG_PROTO_IPC == u16Proto) && ((NULL == pstOpt->pcHost) || ('\0' == pstOpt->pcHost[0])))
  {
    goto fail;
  }
  if (strlen(pcHost) >= DM__CLI_HOST_MAX)
  {
    goto fail;
  }

  pstCli = (dm_plug_client_t *)calloc(1u, sizeof(dm_plug_client_t));
  if (NULL == pstCli)
  {
    iErr = DM_PLUG_ERR_QUEUE;
    goto fail;
  }
  pstCli->pu8Scratch = (uint8 *)malloc(DM__CLI_SCRATCH_SIZE);
  if (NULL == pstCli->pu8Scratch)
  {
    iErr = DM_PLUG_ERR_QUEUE;
    goto fail;
  }
  pstCli->u16Proto = u16Proto;
  pstCli->u16Port = (0u != pstOpt->u16Port) ? pstOpt->u16Port : (uint16)DM_PLUG_DEFAULT_PORT;
  pstCli->u32ConnectMs =
      (0u != pstOpt->u32ConnectMs) ? pstOpt->u32ConnectMs : DM_PLUG_DEFAULT_CONNECT_MS;
  pstCli->bBgThread = (0 != pstOpt->bBgThread) ? 1 : 0;
  pstCli->pfOnReq = pstOpt->pfOnReq;
  pstCli->pfOnNotify = pstOpt->pfOnNotify;
  pstCli->pfOnConn = pstOpt->pfOnConn;
  pstCli->pvUser = pstOpt->pvUser;
  (void)snprintf(pstCli->acHost, sizeof(pstCli->acHost), "%s", pcHost);

  memset(&stTr, 0, sizeof(stTr));
  stTr.pfSend = dm__plug_cli_plug_send;
  stTr.pfOnWireError = dm__plug_cli_plug_wire_err;
  stTr.pfOnReq = (NULL != pstOpt->pfOnReq) ? dm__plug_cli_plug_on_req : NULL;
  stTr.pfOnNotify = (NULL != pstOpt->pfOnNotify) ? dm__plug_cli_plug_on_notify : NULL;
  stTr.pvUserdata = pstCli;
  pstCli->pstPlug = dm_plug_create(&stTr);
  if (NULL == pstCli->pstPlug)
  {
    iErr = DM_PLUG_ERR_QUEUE;
    goto fail;
  }

  if (DM_PLUG_PROTO_TLS == u16Proto)
  {
#ifdef DM_ENABLE_TLS
    iErr = dm__plug_cli_tls_init(pstCli, pstOpt->pstTls);
    if (DM_PLUG_OK != iErr)
    {
      goto fail;
    }
#else
    iErr = DM_PLUG_ERR_UNSUP;
    goto fail;
#endif
  }

  if (0 != uv_loop_init(&pstCli->stLoop))
  {
    iErr = DM_PLUG_ERR_QUEUE;
    goto fail;
  }
  pstCli->iLoopInit = 1;

  if (0 != pstCli->bBgThread)
  {
    iErr = dm__plug_cli_open_bg(pstCli);
    if (DM_PLUG_OK != iErr)
    {
      if (0 != pstCli->iThreadStarted)
      {
        dm_plug_client_close(pstCli);
        pstCli = NULL;
      }
      goto fail;
    }
  }
  else
  {
    iErr = dm__plug_cli_open_fg(pstCli);
    if (DM_PLUG_OK != iErr)
    {
      goto fail;
    }
  }

  if (NULL != piErr)
  {
    *piErr = DM_PLUG_OK;
  }
  return pstCli;

fail:
  dm__plug_cli_destroy_resources(pstCli);
  if (NULL != piErr)
  {
    *piErr = iErr;
  }
  return NULL;
}

static void dm__plug_cli_enqueue_cmd(dm_io dm_plug_client_t *pstCli,
                                     dm_io dm__plug_cli_cmd_st *pstCmd)
{
  pstCmd->pstNext = NULL;
  if (NULL == pstCli->pstCmdTail)
  {
    pstCli->pstCmdHead = pstCmd;
    pstCli->pstCmdTail = pstCmd;
  }
  else
  {
    pstCli->pstCmdTail->pstNext = pstCmd;
    pstCli->pstCmdTail = pstCmd;
  }
  return;
}

int dm_plug_client_request(dm_io dm_plug_client_t *pstCli, dm_in const dm_plug_req_st *pstReq,
                           dm_out dm_plug_resp_st *pstResp)
{
  dm__plug_cli_waiter_st stWait;
  dm__plug_cli_cmd_st stCmd;

  if ((NULL == pstCli) || (NULL == pstReq) || (NULL == pstResp) || (0u == pstReq->u16OpID))
  {
    return DM_PLUG_ERR_ARG;
  }
  if ((pstReq->uReqLen > 0u) && (NULL == pstReq->pvReq))
  {
    return DM_PLUG_ERR_ARG;
  }
  if (0u != ((uint)pstReq->u8Flag & (~(uint)DM_FRAME_F_SENSITIVE)))
  {
    return DM_PLUG_ERR_ARG;
  }
  memset(pstResp, 0, sizeof(*pstResp));
  memset(&stWait, 0, sizeof(stWait));
  memset(&stCmd, 0, sizeof(stCmd));
  stWait.pstRespOut = pstResp;

  stCmd.u8Kind = DM__CLI_CMD_REQ;
  stCmd.u8Flag = pstReq->u8Flag;
  stCmd.u16ID = pstReq->u16OpID;
  stCmd.u16SubID = pstReq->u16SubOp;
  stCmd.u32TimeoutMs = pstReq->u32TimeoutMs;
  stCmd.pu8Borrow = (const uint8 *)pstReq->pvReq;
  stCmd.uLen = pstReq->uReqLen;
  stCmd.pstWait = &stWait;

  if (0 != pstCli->bBgThread)
  {
    if (dm__plug_cli_is_io_thread(pstCli))
    {
      return DM_PLUG_ERR_BUSY; /* 禁止在 IO 回调线程内阻塞等同步请求 */
    }
    if (0 != uv_cond_init(&stWait.stCond))
    {
      return DM_PLUG_ERR_QUEUE;
    }
    stWait.bHasCond = 1;
    uv_mutex_lock(&pstCli->stLock);
    if ((0u != pstCli->u8CloseReq) || (0 != pstCli->bClosing))
    {
      uv_mutex_unlock(&pstCli->stLock);
      uv_cond_destroy(&stWait.stCond);
      return DM_PLUG_ERR_NOT_CON;
    }
    pstCli->u32Waiters++;
    dm__plug_cli_enqueue_cmd(pstCli, &stCmd);
    (void)uv_async_send(&pstCli->stAsync);
    while (0 == stWait.bDone)
    {
      uv_cond_wait(&stWait.stCond, &pstCli->stLock);
    }
    pstCli->u32Waiters--;
    if (0u == pstCli->u32Waiters)
    {
      uv_cond_broadcast(&pstCli->stWaitersZeroCond);
    }
    uv_mutex_unlock(&pstCli->stLock);
    uv_cond_destroy(&stWait.stCond);
    return stWait.iRet;
  }

  /* 单线程模式：当场发包并驱动独立 loop 等待完成（期间穿插推送正常回调） */
  dm__plug_cli_exec_cmd(pstCli, &stCmd);
  while (0 == stWait.bDone)
  {
    if (0 == uv_run(&pstCli->stLoop, UV_RUN_ONCE))
    {
      break;
    }
  }
  return (0 != stWait.bDone) ? stWait.iRet : DM_PLUG_ERR_NOT_CON;
}

int dm_plug_client_response(dm_io dm_plug_client_t *pstCli, dm_in uint32 u32ReqID,
                            dm_in int iStatus, dm_in const void *pvBody, dm_in size_t uBodyLen)
{
  dm__plug_cli_cmd_st *pstCmd = NULL;

  if ((NULL == pstCli) || ((uBodyLen > 0u) && (NULL == pvBody)))
  {
    return DM_PLUG_ERR_ARG;
  }
  /* 单线程模式或 IO 线程回调内：零锁直通 dm_plug_response */
  if ((0 == pstCli->bBgThread) || dm__plug_cli_is_io_thread(pstCli))
  {
    return dm_plug_response(pstCli->pstPlug, u32ReqID, iStatus, pvBody, uBodyLen);
  }
  pstCmd = (dm__plug_cli_cmd_st *)calloc(1u, sizeof(dm__plug_cli_cmd_st));
  if (NULL == pstCmd)
  {
    return DM_PLUG_ERR_QUEUE;
  }
  if (uBodyLen > 0u)
  {
    pstCmd->pu8Owned = (uint8 *)malloc(uBodyLen);
    if (NULL == pstCmd->pu8Owned)
    {
      free(pstCmd);
      return DM_PLUG_ERR_QUEUE;
    }
    memcpy(pstCmd->pu8Owned, pvBody, uBodyLen);
  }
  pstCmd->u8Kind = DM__CLI_CMD_RESP;
  pstCmd->u32ReqID = u32ReqID;
  pstCmd->iStatus = iStatus;
  pstCmd->uLen = uBodyLen;

  uv_mutex_lock(&pstCli->stLock);
  if ((0u != pstCli->u8CloseReq) || (0 != pstCli->bClosing))
  {
    uv_mutex_unlock(&pstCli->stLock);
    free(pstCmd->pu8Owned);
    free(pstCmd);
    return DM_PLUG_ERR_NOT_CON;
  }
  dm__plug_cli_enqueue_cmd(pstCli, pstCmd);
  (void)uv_async_send(&pstCli->stAsync);
  uv_mutex_unlock(&pstCli->stLock);
  return DM_PLUG_OK;
}

int dm_plug_client_notify(dm_io dm_plug_client_t *pstCli, dm_in uint16 u16TopicID,
                          dm_in const void *pvData, dm_in size_t uLen)
{
  dm__plug_cli_cmd_st *pstCmd = NULL;

  if ((NULL == pstCli) || (0u == u16TopicID) || ((uLen > 0u) && (NULL == pvData)))
  {
    return DM_PLUG_ERR_ARG;
  }
  if ((0 == pstCli->bBgThread) || dm__plug_cli_is_io_thread(pstCli))
  {
    return dm_plug_notify(pstCli->pstPlug, u16TopicID, pvData, uLen);
  }
  pstCmd = (dm__plug_cli_cmd_st *)calloc(1u, sizeof(dm__plug_cli_cmd_st));
  if (NULL == pstCmd)
  {
    return DM_PLUG_ERR_QUEUE;
  }
  if (uLen > 0u)
  {
    pstCmd->pu8Owned = (uint8 *)malloc(uLen);
    if (NULL == pstCmd->pu8Owned)
    {
      free(pstCmd);
      return DM_PLUG_ERR_QUEUE;
    }
    memcpy(pstCmd->pu8Owned, pvData, uLen);
  }
  pstCmd->u8Kind = DM__CLI_CMD_NOTIFY;
  pstCmd->u16ID = u16TopicID;
  pstCmd->uLen = uLen;

  uv_mutex_lock(&pstCli->stLock);
  if ((0u != pstCli->u8CloseReq) || (0 != pstCli->bClosing))
  {
    uv_mutex_unlock(&pstCli->stLock);
    free(pstCmd->pu8Owned);
    free(pstCmd);
    return DM_PLUG_ERR_NOT_CON;
  }
  dm__plug_cli_enqueue_cmd(pstCli, pstCmd);
  (void)uv_async_send(&pstCli->stAsync);
  uv_mutex_unlock(&pstCli->stLock);
  return DM_PLUG_OK;
}

int dm_plug_client_poll(dm_io dm_plug_client_t *pstCli, dm_in uint32 u32WaitMs)
{
  if (NULL == pstCli)
  {
    return DM_PLUG_ERR_ARG;
  }
  if (0 != pstCli->bBgThread)
  {
    int iConn = 0;
    uv_mutex_lock(&pstCli->stLock);
    iConn = pstCli->bConnected;
    uv_mutex_unlock(&pstCli->stLock);
    return (0 != iConn) ? DM_PLUG_OK : DM_PLUG_ERR_NOT_CON;
  }
  if (0 != pstCli->bClosing)
  {
    return DM_PLUG_ERR_NOT_CON;
  }
  if (0u == u32WaitMs)
  {
    (void)uv_run(&pstCli->stLoop, UV_RUN_NOWAIT);
    return (0 != pstCli->bConnected) ? DM_PLUG_OK : DM_PLUG_ERR_NOT_CON;
  }
  uv_update_time(&pstCli->stLoop);
  pstCli->bPollActive = 1;
  pstCli->u64PollDeadlineMs = uv_now(&pstCli->stLoop) + (uint64)u32WaitMs;
  dm__plug_cli_timer_refresh(pstCli);
  (void)uv_run(&pstCli->stLoop, UV_RUN_ONCE);
  pstCli->bPollActive = 0;
  pstCli->u64PollDeadlineMs = 0u;
  dm__plug_cli_timer_refresh(pstCli);
  return (0 != pstCli->bConnected) ? DM_PLUG_OK : DM_PLUG_ERR_NOT_CON;
}

void dm_plug_resp_free(dm_io dm_plug_resp_st *pstResp)
{
  if (NULL == pstResp)
  {
    return;
  }
  free(pstResp->pu8Body);
  memset(pstResp, 0, sizeof(*pstResp));
  return;
}

void dm_plug_client_close(dm_io dm_plug_client_t *pstCli)
{
  if (NULL == pstCli)
  {
    return;
  }
  if (dm__plug_cli_is_io_thread(pstCli))
  {
    /* 防在回调线程内自 join 死锁 */
    return;
  }
  if (0 != pstCli->bBgThread)
  {
    if (0 != pstCli->iThreadStarted)
    {
      uv_mutex_lock(&pstCli->stLock);
      pstCli->u8CloseReq = 1u;
      (void)uv_async_send(&pstCli->stAsync);
      uv_mutex_unlock(&pstCli->stLock);
      (void)uv_thread_join(&pstCli->stIoThread);
      pstCli->iThreadStarted = 0;
      /* P0-3: 等待全部并发 request 业务线程完成解锁退出，杜绝释放 stLock 时堆 UAF */
      uv_mutex_lock(&pstCli->stLock);
      while (pstCli->u32Waiters > 0u)
      {
        uv_cond_wait(&pstCli->stWaitersZeroCond, &pstCli->stLock);
      }
      uv_mutex_unlock(&pstCli->stLock);
    }
  }
  else
  {
    dm__plug_cli_begin_close(pstCli, DM_PLUG_OK);
    (void)uv_run(&pstCli->stLoop, UV_RUN_DEFAULT);
  }
  dm__plug_cli_destroy_resources(pstCli);
  return;
}
