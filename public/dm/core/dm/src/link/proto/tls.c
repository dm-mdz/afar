/**
 ******************************************************************************
 * @file    tls.c
 * @brief   dm 内置 TLS(5) 传输协议插件（dm_tcp + mbedTLS 3.6.8 内存 BIO，
 *          引用计数不可变双端配置热更新、TLS 1.2/1.3、mTLS、5s 共享握手超时与 zeroize）。
 ******************************************************************************
 */

#define DM_LOG_MOD "link.tls"
#include "../link_internal.h"
#include "stream.h"
#include <dm.h>
#include <dm/link.h>
#include <dm/link_tls.h>
#include <dm/list.h>
#include <dm/log.h>
#include <dm/mem.h>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/pk.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

#include <stdio.h>  /* snprintf */
#include <string.h> /* memset / memcpy / memmove / strchr */

#if defined(_WIN32)
extern void dm__tls_win_lock_ensure(void);
#endif

#define DM__TLS_BACKLOG 128
#define DM__TLS_KEEPALIVE_DELAY 60u
#define DM__TLS_HS_TIMEOUT_MS 5000u
#define DM__TLS_ENC_RX_MAX ((uint32)2u * 1024u * 1024u)
#define DM__TLS_PLAIN_CHUNK 16384u
#define DM__TLS_SNI_MAX 256u
#define DM__TLS_SNI_LIMIT 254u

/* S2 #3: 引用计数不可变双端 TLS 配置，支持运行期证书热更新且活跃连接 0 UAF */
typedef struct dm__tls_cfg
{
  uint32 u32Ref;
  uint8 u8HasServer;
  uint8 u8HasClient;
  uint8 bVerifyPeer;
  char acServerName[DM__TLS_SNI_MAX];
  mbedtls_ssl_config stServerConf;
  mbedtls_ssl_config stClientConf;
  mbedtls_x509_crt stOwnCert;
  mbedtls_pk_context stOwnKey;
  mbedtls_x509_crt stCaCert;
  mbedtls_entropy_context stEntropy;
  mbedtls_ctr_drbg_context stDrbg;
} dm__tls_cfg_st;

typedef struct dm__tls_ep
{
  dm_tcp_st stServer;
  dm_loop_st *pstLoop;
  const dm_link_proto_up_st *pstUp;
} dm__tls_ep_st;

typedef struct dm__tls_conn
{
  dm_tcp_st stTcp;
  dm_list_node_st stHsNode;
  dm__tls_cfg_st *pstCfg;
  mbedtls_ssl_context stSsl;
  dm__stream_rx_st stPlainRx;
  const dm_link_proto_up_st *pstUp;
  void *pvDialUser;
  dm_conn_id_t u64ConnID;
  uint64 u64HsDeadlineMs;
  uint8 *pu8EncRx;
  uint32 u32EncOff;
  uint32 u32EncLen;
  uint32 u32EncCap;
  int iCloseReason;
  uint8 u8IsServer;
  uint8 u8SslReady;
  uint8 u8HsDone;
  uint8 u8Opened;
  uint8 u8InHsList;
} dm__tls_conn_st;

typedef struct dm__tls_dial
{
  dm_connect_st stReq;
  dm__tls_conn_st *pstConn;
} dm__tls_dial_st;

static dm__tls_cfg_st *g_pstTlsCfg = NULL;
static uint8 g_u8PsaInited = 0u;
static uint8 g_au8TlsScratch[DM__STREAM_SCRATCH_SIZE];
static dm_list_st g_stTlsHsList;
static uint8 g_u8TlsHsListInit = 0u;
static dm_timer_st *g_pstTlsHsTimer = NULL;

static void dm__tls_hs_timer_refresh(void);
static void dm__tls_close_conn_inner(dm_io dm__tls_conn_st *pstConn, dm_in int iReason);

static void dm__tls_on_timer_close(dm_in dm_handle_st *pstHandle)
{
  dm_free_tag(pstHandle);
  return;
}

/* ============================ 引用计数不可变配置 ============================ */

static void dm__tls_cfg_destroy(dm_io dm__tls_cfg_st *pstCfg)
{
  if (NULL == pstCfg)
  {
    return;
  }
  mbedtls_ssl_config_free(&pstCfg->stServerConf);
  mbedtls_ssl_config_free(&pstCfg->stClientConf);
  mbedtls_x509_crt_free(&pstCfg->stOwnCert);
  mbedtls_pk_free(&pstCfg->stOwnKey);
  mbedtls_x509_crt_free(&pstCfg->stCaCert);
  mbedtls_ctr_drbg_free(&pstCfg->stDrbg);
  mbedtls_entropy_free(&pstCfg->stEntropy);
  mbedtls_platform_zeroize(pstCfg, sizeof(*pstCfg));
  dm_free_tag(pstCfg);
  return;
}

static dm__tls_cfg_st *dm__tls_cfg_ref(dm_io dm__tls_cfg_st *pstCfg)
{
  if (NULL != pstCfg)
  {
    pstCfg->u32Ref++;
  }
  return pstCfg;
}

static void dm__tls_cfg_unref(dm_io dm__tls_cfg_st *pstCfg)
{
  if (NULL == pstCfg)
  {
    return;
  }
  if (pstCfg->u32Ref > 0u)
  {
    pstCfg->u32Ref--;
  }
  if (0u == pstCfg->u32Ref)
  {
    dm__tls_cfg_destroy(pstCfg);
  }
  return;
}

static int dm__tls_cfg_init_server(dm_io dm__tls_cfg_st *pstCfg, dm_in int iHasCa)
{
  int iRc = mbedtls_ssl_config_defaults(&pstCfg->stServerConf, MBEDTLS_SSL_IS_SERVER,
                                        MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
  if (0 != iRc)
  {
    return iRc;
  }
  mbedtls_ssl_conf_min_tls_version(&pstCfg->stServerConf, MBEDTLS_SSL_VERSION_TLS1_2);
  mbedtls_ssl_conf_max_tls_version(&pstCfg->stServerConf, MBEDTLS_SSL_VERSION_TLS1_3);
  mbedtls_ssl_conf_rng(&pstCfg->stServerConf, mbedtls_ctr_drbg_random, &pstCfg->stDrbg);
  iRc = mbedtls_ssl_conf_own_cert(&pstCfg->stServerConf, &pstCfg->stOwnCert, &pstCfg->stOwnKey);
  if (0 != iRc)
  {
    return iRc;
  }
  if (iHasCa)
  {
    mbedtls_ssl_conf_ca_chain(&pstCfg->stServerConf, &pstCfg->stCaCert, NULL);
    mbedtls_ssl_conf_authmode(&pstCfg->stServerConf, (0u != pstCfg->bVerifyPeer)
                                                         ? MBEDTLS_SSL_VERIFY_REQUIRED
                                                         : MBEDTLS_SSL_VERIFY_NONE);
  }
  else
  {
    mbedtls_ssl_conf_authmode(&pstCfg->stServerConf, MBEDTLS_SSL_VERIFY_NONE);
  }
  pstCfg->u8HasServer = 1u;
  return 0;
}

static int dm__tls_cfg_init_client(dm_io dm__tls_cfg_st *pstCfg, dm_in int iHasCert,
                                   dm_in int iHasCa)
{
  int iRc = mbedtls_ssl_config_defaults(&pstCfg->stClientConf, MBEDTLS_SSL_IS_CLIENT,
                                        MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
  if (0 != iRc)
  {
    return iRc;
  }
  mbedtls_ssl_conf_min_tls_version(&pstCfg->stClientConf, MBEDTLS_SSL_VERSION_TLS1_2);
  mbedtls_ssl_conf_max_tls_version(&pstCfg->stClientConf, MBEDTLS_SSL_VERSION_TLS1_3);
  mbedtls_ssl_conf_rng(&pstCfg->stClientConf, mbedtls_ctr_drbg_random, &pstCfg->stDrbg);
  if (iHasCa)
  {
    mbedtls_ssl_conf_ca_chain(&pstCfg->stClientConf, &pstCfg->stCaCert, NULL);
  }
  mbedtls_ssl_conf_authmode(&pstCfg->stClientConf, (0u != pstCfg->bVerifyPeer)
                                                       ? MBEDTLS_SSL_VERIFY_REQUIRED
                                                       : MBEDTLS_SSL_VERIFY_NONE);
  if (iHasCert)
  {
    iRc = mbedtls_ssl_conf_own_cert(&pstCfg->stClientConf, &pstCfg->stOwnCert, &pstCfg->stOwnKey);
    if (0 != iRc)
    {
      return iRc;
    }
  }
  pstCfg->u8HasClient = 1u;
  return 0;
}

int dm_link_tls_config_set(dm_in const dm_link_tls_opt_st *pstOpt)
{
  dm__tls_cfg_st *pstNew = NULL;
  dm__tls_cfg_st *pstOld = NULL;
  int iHasCert = 0;
  int iHasCa = 0;
  int iMbRc = 0;

  if (NULL == pstOpt)
  {
    return DM_LINK_ERR_ARG;
  }
  if ((NULL != pstOpt->pcCertPem) != (NULL != pstOpt->pcKeyPem))
  {
    return DM_LINK_ERR_ARG;
  }
  /* P1-2: fail-closed，开启对端校验但未提供 CA 证书链时严禁静默降级为 VERIFY_NONE */
  if ((0u != pstOpt->bVerifyPeer) && ((NULL == pstOpt->pcCaPem) || ('\0' == pstOpt->pcCaPem[0])))
  {
    return DM_LINK_ERR_ARG;
  }
  /* P2-4: RFC 6066 SNI 上限校验，拒绝超长截断 */
  if ((NULL != pstOpt->pcServerName) && (strlen(pstOpt->pcServerName) >= DM__TLS_SNI_LIMIT))
  {
    return DM_LINK_ERR_ARG;
  }
  if (0u == g_u8PsaInited)
  {
#if defined(_WIN32)
    dm__tls_win_lock_ensure();
#endif
    if (PSA_SUCCESS != psa_crypto_init())
    {
      return DM_LINK_ERR_TLS;
    }
    g_u8PsaInited = 1u;
  }
  pstNew = (dm__tls_cfg_st *)dm_malloc_tag(sizeof(dm__tls_cfg_st), DM_MEM_TAG_LINK_SESSION);
  if (NULL == pstNew)
  {
    return DM_ALLOC;
  }
  memset(pstNew, 0, sizeof(*pstNew));
  pstNew->u32Ref = 1u;
  pstNew->bVerifyPeer = (0u != pstOpt->bVerifyPeer) ? 1u : 0u;
  if ((NULL != pstOpt->pcServerName) && ('\0' != pstOpt->pcServerName[0]))
  {
    (void)snprintf(pstNew->acServerName, sizeof(pstNew->acServerName), "%s", pstOpt->pcServerName);
  }

  mbedtls_ssl_config_init(&pstNew->stServerConf);
  mbedtls_ssl_config_init(&pstNew->stClientConf);
  mbedtls_x509_crt_init(&pstNew->stOwnCert);
  mbedtls_pk_init(&pstNew->stOwnKey);
  mbedtls_x509_crt_init(&pstNew->stCaCert);
  mbedtls_entropy_init(&pstNew->stEntropy);
  mbedtls_ctr_drbg_init(&pstNew->stDrbg);

  iMbRc = mbedtls_ctr_drbg_seed(&pstNew->stDrbg, mbedtls_entropy_func, &pstNew->stEntropy,
                                (const unsigned char *)"dm_tls", 6u);
  if (0 != iMbRc)
  {
    goto fail;
  }
  if (NULL != pstOpt->pcCaPem)
  {
    iMbRc = mbedtls_x509_crt_parse_file(&pstNew->stCaCert, pstOpt->pcCaPem);
    if (0 != iMbRc)
    {
      goto fail;
    }
    iHasCa = 1;
  }
  if (NULL != pstOpt->pcCertPem)
  {
    iMbRc = mbedtls_x509_crt_parse_file(&pstNew->stOwnCert, pstOpt->pcCertPem);
    if (0 != iMbRc)
    {
      goto fail;
    }
    iMbRc = mbedtls_pk_parse_keyfile(&pstNew->stOwnKey, pstOpt->pcKeyPem, NULL,
                                     mbedtls_ctr_drbg_random, &pstNew->stDrbg);
    if (0 != iMbRc)
    {
      goto fail;
    }
    iHasCert = 1;
  }
  if (iHasCert)
  {
    iMbRc = dm__tls_cfg_init_server(pstNew, iHasCa);
    if (0 != iMbRc)
    {
      goto fail;
    }
  }
  iMbRc = dm__tls_cfg_init_client(pstNew, iHasCert, iHasCa);
  if (0 != iMbRc)
  {
    goto fail;
  }

  pstOld = g_pstTlsCfg;
  g_pstTlsCfg = pstNew;
  dm__tls_cfg_unref(pstOld);
  return DM_SUCCESS;

fail:
  DM_LOG_WARN("tls: config setup failed (mbedtls=%d)", iMbRc);
  dm__tls_cfg_destroy(pstNew);
  return DM_LINK_ERR_TLS;
}

/* ============================ 共享握手超时定时器 ============================ */

static void dm__tls_ensure_hs_list(void)
{
  if (0u == g_u8TlsHsListInit)
  {
    dm_list_init(&g_stTlsHsList);
    g_u8TlsHsListInit = 1u;
  }
  return;
}

static void dm__tls_hs_detach(dm_io dm__tls_conn_st *pstConn)
{
  if (0u != pstConn->u8InHsList)
  {
    dm_list_del_node(&pstConn->stHsNode);
    dm_list_node_init(&pstConn->stHsNode);
    pstConn->u8InHsList = 0u;
    dm__tls_hs_timer_refresh();
  }
  return;
}

static void dm__tls_on_hs_timer(dm_in dm_timer_st *pstTimer)
{
  uint64 u64Now = dm_now(dm_default_loop());

  (void)pstTimer;
  dm__tls_ensure_hs_list();
  for (;;)
  {
    dm_list_node_st *pstNode = NULL;
    dm__tls_conn_st *pstDue = NULL;

    DM_LIST_FOREACH(&g_stTlsHsList, pstNode)
    {
      dm__tls_conn_st *pstCand = DM_LIST_ENTRY(pstNode, dm__tls_conn_st, stHsNode);
      if (u64Now >= pstCand->u64HsDeadlineMs)
      {
        pstDue = pstCand;
        break;
      }
    }
    if (NULL == pstDue)
    {
      break;
    }
    DM_LOG_WARN("tls: handshake timeout, closing connection");
    dm_link_wire_err_inc();
    {
      const dm_link_proto_up_st *pstUp = pstDue->pstUp;
      void *pvDialUser = pstDue->pvDialUser;
      int iNotifyFail = ((0u == pstDue->u8IsServer) && (0u == pstDue->u8Opened));

      dm__tls_close_conn_inner(pstDue, DM_TIMEOUT);
      if (iNotifyFail && (NULL != pstUp) && (NULL != pstUp->pfOnOpenFail))
      {
        pstUp->pfOnOpenFail(DM_LINK_PROTO_TLS, DM_TIMEOUT, pvDialUser);
      }
    }
  }
  dm__tls_hs_timer_refresh();
  return;
}

static void dm__tls_hs_timer_refresh(void)
{
  dm_loop_st *pstLoop = dm_default_loop();
  dm_list_node_st *pstNode = NULL;
  uint64 u64Min = 0u;
  int iHas = 0;

  dm__tls_ensure_hs_list();
  if (dm_list_is_empty(&g_stTlsHsList))
  {
    if (NULL != g_pstTlsHsTimer)
    {
      (void)dm_timer_stop(g_pstTlsHsTimer);
    }
    return;
  }
  if (NULL == g_pstTlsHsTimer)
  {
    g_pstTlsHsTimer = (dm_timer_st *)dm_malloc_tag(sizeof(dm_timer_st), DM_MEM_TAG_UV_TIMER);
    if (NULL == g_pstTlsHsTimer)
    {
      return;
    }
    if (DM_SUCCESS != dm_timer_init(pstLoop, g_pstTlsHsTimer))
    {
      dm_free_tag(g_pstTlsHsTimer);
      g_pstTlsHsTimer = NULL;
      return;
    }
  }
  DM_LIST_FOREACH(&g_stTlsHsList, pstNode)
  {
    dm__tls_conn_st *pstC = DM_LIST_ENTRY(pstNode, dm__tls_conn_st, stHsNode);
    if ((!iHas) || (pstC->u64HsDeadlineMs < u64Min))
    {
      u64Min = pstC->u64HsDeadlineMs;
      iHas = 1;
    }
  }
  if (iHas)
  {
    uint64 u64Now = dm_now(pstLoop);
    uint64 u64Delay = (u64Min > u64Now) ? (u64Min - u64Now) : 0u;
    (void)dm_timer_start(g_pstTlsHsTimer, dm__tls_on_hs_timer, u64Delay, 0u);
  }
  return;
}

static void dm__tls_hs_attach(dm_io dm__tls_conn_st *pstConn)
{
  dm__tls_ensure_hs_list();
  pstConn->u64HsDeadlineMs = dm_now(dm_default_loop()) + DM__TLS_HS_TIMEOUT_MS;
  dm_list_add_tail(&g_stTlsHsList, &pstConn->stHsNode);
  pstConn->u8InHsList = 1u;
  dm__tls_hs_timer_refresh();
  return;
}

/* ============================ 内存 BIO 与读写驱动 ============================ */

static int dm__tls_bio_send(dm_io void *pvCtx, dm_in const unsigned char *pu8Buf, dm_in size_t uLen)
{
  dm__tls_conn_st *pstConn = (dm__tls_conn_st *)pvCtx;
  int iRc = DM_SUCCESS;

  if ((NULL == pstConn) || (0u != pstConn->stPlainRx.u8Closing))
  {
    return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
  }
  if (0u == uLen)
  {
    return 0;
  }
  iRc = dm__stream_write_raw((dm_stream_st *)&pstConn->stTcp, (const uint8 *)pu8Buf, (uint32)uLen,
                             NULL, 0u);
  if (DM_BUSY == iRc)
  {
    return MBEDTLS_ERR_SSL_WANT_WRITE;
  }
  if (DM_SUCCESS != iRc)
  {
    return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
  }
  return (int)uLen;
}

static int dm__tls_bio_recv(dm_io void *pvCtx, dm_out unsigned char *pu8Buf, dm_in size_t uLen)
{
  dm__tls_conn_st *pstConn = (dm__tls_conn_st *)pvCtx;
  uint32 u32Avail = 0u;
  uint32 u32Take = 0u;

  if (NULL == pstConn)
  {
    return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
  }
  u32Avail = pstConn->u32EncLen - pstConn->u32EncOff;
  if (0u == u32Avail)
  {
    return MBEDTLS_ERR_SSL_WANT_READ;
  }
  u32Take = (uLen < (size_t)u32Avail) ? (uint32)uLen : u32Avail;
  memcpy(pu8Buf, pstConn->pu8EncRx + pstConn->u32EncOff, (size_t)u32Take);
  pstConn->u32EncOff += u32Take;
  if (pstConn->u32EncOff == pstConn->u32EncLen)
  {
    pstConn->u32EncOff = 0u;
    pstConn->u32EncLen = 0u;
  }
  return (int)u32Take;
}

static int dm__tls_enc_append(dm_io dm__tls_conn_st *pstConn, dm_in const uint8 *pu8Data,
                              dm_in uint32 u32Len)
{
  uint32 u32Avail = pstConn->u32EncLen - pstConn->u32EncOff;
  uint32 u32Need = 0u;

  if ((pstConn->u32EncOff > 0u) && (u32Avail > 0u))
  {
    memmove(pstConn->pu8EncRx, pstConn->pu8EncRx + pstConn->u32EncOff, (size_t)u32Avail);
  }
  pstConn->u32EncOff = 0u;
  pstConn->u32EncLen = u32Avail;
  if (u32Len > (DM__TLS_ENC_RX_MAX - pstConn->u32EncLen))
  {
    return DM_LINK_ERR_WIRE;
  }
  u32Need = pstConn->u32EncLen + u32Len;
  if (u32Need > pstConn->u32EncCap)
  {
    uint32 u32NewCap = (0u == pstConn->u32EncCap) ? 16384u : (pstConn->u32EncCap * 2u);
    uint8 *pu8New = NULL;

    while (u32NewCap < u32Need)
    {
      u32NewCap *= 2u;
    }
    if (u32NewCap > DM__TLS_ENC_RX_MAX)
    {
      u32NewCap = DM__TLS_ENC_RX_MAX;
    }
    pu8New = (NULL == pstConn->pu8EncRx)
                 ? (uint8 *)dm_malloc_tag((size_t)u32NewCap, DM_MEM_TAG_LINK_RX)
                 : (uint8 *)dm_realloc_tag(pstConn->pu8EncRx, (size_t)u32NewCap);
    if (NULL == pu8New)
    {
      return DM_ALLOC;
    }
    pstConn->pu8EncRx = pu8New;
    pstConn->u32EncCap = u32NewCap;
  }
  memcpy(pstConn->pu8EncRx + pstConn->u32EncLen, pu8Data, (size_t)u32Len);
  pstConn->u32EncLen = u32Need;
  return DM_SUCCESS;
}

static void dm__tls_on_handle_free(dm_in dm_handle_st *pstHandle)
{
  dm_free_tag(pstHandle);
  return;
}

static void dm__tls_on_conn_close(dm_in dm_handle_st *pstHandle)
{
  dm__tls_conn_st *pstConn = (dm__tls_conn_st *)pstHandle;
  dm_conn_id_t u64ID = pstConn->u64ConnID;
  const dm_link_proto_up_st *pstUp = pstConn->pstUp;
  int iReason = pstConn->iCloseReason;
  uint8 u8Opened = pstConn->u8Opened;

  dm__tls_hs_detach(pstConn);
  if (0u != pstConn->u8SslReady)
  {
    mbedtls_ssl_free(&pstConn->stSsl);
    pstConn->u8SslReady = 0u;
  }
  dm__tls_cfg_unref(pstConn->pstCfg);
  if (NULL != pstConn->pu8EncRx)
  {
    dm_free_tag(pstConn->pu8EncRx);
    pstConn->pu8EncRx = NULL;
  }
  dm__stream_rx_free(&pstConn->stPlainRx);
  mbedtls_platform_zeroize(pstConn, sizeof(*pstConn));
  dm_free_tag(pstConn);

  if ((0u != u8Opened) && (NULL != pstUp) && (NULL != pstUp->pfOnClose))
  {
    pstUp->pfOnClose(u64ID, iReason);
  }
  return;
}

static void dm__tls_close_conn_inner(dm_io dm__tls_conn_st *pstConn, dm_in int iReason)
{
  if ((NULL == pstConn) || (0u != pstConn->stPlainRx.u8Closing))
  {
    return;
  }
  pstConn->stPlainRx.u8Closing = 1u;
  pstConn->iCloseReason = iReason;
  dm__tls_hs_detach(pstConn);
  if (!dm_is_closing((dm_handle_st *)&pstConn->stTcp))
  {
    dm_close((dm_handle_st *)&pstConn->stTcp, dm__tls_on_conn_close);
  }
  return;
}

static void dm__tls_drain_plain(dm_io dm__tls_conn_st *pstConn)
{
  uint8 au8Plain[DM__TLS_PLAIN_CHUNK];

  while (0u == pstConn->stPlainRx.u8Closing)
  {
    int iRet = mbedtls_ssl_read(&pstConn->stSsl, au8Plain, sizeof(au8Plain));
    if (iRet > 0)
    {
      dm__stream_rx_ctx_st stCtx;
      int iRc = DM_SUCCESS;

      stCtx.pstRx = &pstConn->stPlainRx;
      stCtx.u64ConnID = pstConn->u64ConnID;
      stCtx.pstUp = pstConn->pstUp;
      iRc = dm__stream_rx_feed(&stCtx, au8Plain, (uint32)iRet);
      if (DM_SUCCESS != iRc)
      {
        if (DM_LINK_ERR_WIRE == iRc)
        {
          dm_link_wire_err_inc();
        }
        dm__tls_close_conn_inner(pstConn, iRc);
        return;
      }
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
    if ((0 == iRet) || (MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY == iRet))
    {
      dm__tls_close_conn_inner(pstConn, DM_SUCCESS);
    }
    else
    {
      dm_link_wire_err_inc();
      dm__tls_close_conn_inner(pstConn, DM_LINK_ERR_TLS);
    }
    return;
  }
  return;
}

static void dm__tls_step_handshake(dm_io dm__tls_conn_st *pstConn)
{
  int iRet = mbedtls_ssl_handshake(&pstConn->stSsl);

  if (0 == iRet)
  {
    pstConn->u8HsDone = 1u;
    dm__tls_hs_detach(pstConn);
    pstConn->u64ConnID = pstConn->pstUp->pfOnOpen(DM_LINK_PROTO_TLS, pstConn, pstConn->pvDialUser);
    if (DM_CONN_ID_INVALID == pstConn->u64ConnID)
    {
      if ((0u == pstConn->u8IsServer) && (NULL != pstConn->pstUp->pfOnOpenFail))
      {
        pstConn->pstUp->pfOnOpenFail(DM_LINK_PROTO_TLS, DM_BUSY, pstConn->pvDialUser);
      }
      dm__tls_close_conn_inner(pstConn, DM_BUSY);
      return;
    }
    pstConn->u8Opened = 1u;
    dm__tls_drain_plain(pstConn);
    return;
  }
  if ((MBEDTLS_ERR_SSL_WANT_READ == iRet) || (MBEDTLS_ERR_SSL_WANT_WRITE == iRet))
  {
    return;
  }
  DM_LOG_WARN("tls: handshake failed (mbedtls=-0x%04x)", (unsigned)(-iRet));
  dm_link_wire_err_inc();
  {
    const dm_link_proto_up_st *pstUp = pstConn->pstUp;
    void *pvDialUser = pstConn->pvDialUser;
    int iNotifyFail = ((0u == pstConn->u8IsServer) && (0u == pstConn->u8Opened));

    dm__tls_close_conn_inner(pstConn, DM_LINK_ERR_TLS);
    if (iNotifyFail && (NULL != pstUp) && (NULL != pstUp->pfOnOpenFail))
    {
      pstUp->pfOnOpenFail(DM_LINK_PROTO_TLS, DM_LINK_ERR_TLS, pvDialUser);
    }
  }
  return;
}

static void dm__tls_on_alloc(dm_in dm_handle_st *pstHandle, dm_in size_t uSuggested,
                             dm_out dm_buf_st *pstBuf)
{
  (void)pstHandle;
  (void)uSuggested;
  pstBuf->base = (char *)g_au8TlsScratch;
  pstBuf->len = sizeof(g_au8TlsScratch);
  return;
}

static void dm__tls_on_read(dm_in dm_stream_st *pstStream, dm_in ssize_t iNRead,
                            dm_in const dm_buf_st *pstBuf)
{
  dm__tls_conn_st *pstConn = (dm__tls_conn_st *)pstStream;

  if (iNRead > 0)
  {
    int iRc = dm__tls_enc_append(pstConn, (const uint8 *)pstBuf->base, (uint32)iNRead);
    if (DM_SUCCESS != iRc)
    {
      if (DM_LINK_ERR_WIRE == iRc)
      {
        dm_link_wire_err_inc();
      }
      dm__tls_close_conn_inner(pstConn, iRc);
      return;
    }
    if (0u == pstConn->u8HsDone)
    {
      dm__tls_step_handshake(pstConn);
    }
    else
    {
      dm__tls_drain_plain(pstConn);
    }
  }
  else if (iNRead < 0)
  {
    const dm_link_proto_up_st *pstUp = pstConn->pstUp;
    void *pvDialUser = pstConn->pvDialUser;
    int iNotifyFail = ((0u == pstConn->u8IsServer) && (0u == pstConn->u8Opened));

    dm__tls_close_conn_inner(pstConn, (int)iNRead);
    if (iNotifyFail && (NULL != pstUp) && (NULL != pstUp->pfOnOpenFail))
    {
      pstUp->pfOnOpenFail(DM_LINK_PROTO_TLS, (int)iNRead, pvDialUser);
    }
  }
  return;
}

/* ============================ listen / dial / send ============================ */

static int dm__tls_parse_addr(dm_in const char *pcAddr, dm_in uint16 u16Port,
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

static int dm__tls_setup_ssl(dm_io dm__tls_conn_st *pstConn, dm_in int iIsServer)
{
  const mbedtls_ssl_config *pstConf = NULL;
  int iRet = 0;

  if (NULL == g_pstTlsCfg)
  {
    return DM_LINK_ERR_TLS;
  }
  if ((0 != iIsServer) && (0u == g_pstTlsCfg->u8HasServer))
  {
    return DM_LINK_ERR_TLS;
  }
  pstConn->pstCfg = dm__tls_cfg_ref(g_pstTlsCfg);
  pstConf = (0 != iIsServer) ? &pstConn->pstCfg->stServerConf : &pstConn->pstCfg->stClientConf;
  mbedtls_ssl_init(&pstConn->stSsl);
  pstConn->u8SslReady = 1u;

  iRet = mbedtls_ssl_setup(&pstConn->stSsl, pstConf);
  if (0 != iRet)
  {
    return DM_LINK_ERR_TLS;
  }
  if ((0 == iIsServer) && ('\0' != pstConn->pstCfg->acServerName[0]))
  {
    iRet = mbedtls_ssl_set_hostname(&pstConn->stSsl, pstConn->pstCfg->acServerName);
    if (0 != iRet)
    {
      return DM_LINK_ERR_TLS;
    }
  }
  mbedtls_ssl_set_bio(&pstConn->stSsl, pstConn, dm__tls_bio_send, dm__tls_bio_recv, NULL);
  return DM_SUCCESS;
}

static void dm__tls_on_accept(dm_in dm_stream_st *pstServer, dm_in int iStatus)
{
  dm__tls_ep_st *pstEp = (dm__tls_ep_st *)pstServer;
  dm__tls_conn_st *pstConn = NULL;
  int iRc = DM_SUCCESS;

  if (DM_SUCCESS != iStatus)
  {
    return;
  }
  pstConn = (dm__tls_conn_st *)dm_malloc_tag(sizeof(dm__tls_conn_st), DM_MEM_TAG_LINK_CONN);
  if (NULL == pstConn)
  {
    return;
  }
  memset(pstConn, 0, sizeof(*pstConn));
  dm_list_node_init(&pstConn->stHsNode);
  pstConn->pstUp = pstEp->pstUp;
  pstConn->u8IsServer = 1u;

  iRc = dm_tcp_init(pstEp->pstLoop, &pstConn->stTcp);
  if (DM_SUCCESS != iRc)
  {
    dm_free_tag(pstConn);
    return;
  }
  iRc = dm_accept(pstServer, (dm_stream_st *)&pstConn->stTcp);
  if (DM_SUCCESS == iRc)
  {
    (void)dm_tcp_nodelay(&pstConn->stTcp, 1);
    (void)dm_tcp_keepalive(&pstConn->stTcp, 1, DM__TLS_KEEPALIVE_DELAY);
    iRc = dm__tls_setup_ssl(pstConn, 1);
  }
  if (DM_SUCCESS == iRc)
  {
    dm__tls_hs_attach(pstConn);
    iRc = dm_read_start((dm_stream_st *)&pstConn->stTcp, dm__tls_on_alloc, dm__tls_on_read);
  }
  if (DM_SUCCESS != iRc)
  {
    dm__tls_close_conn_inner(pstConn, iRc);
  }
  return;
}

static int dm__tls_listen(dm_io dm_loop_st *pstLoop, dm_in const char *pcAddr, dm_in uint16 u16Port,
                          dm_in const dm_link_proto_up_st *pstUp, dm_out void **ppvEp)
{
  struct sockaddr_storage stAddr;
  dm__tls_ep_st *pstEp = NULL;
  int iIsV6 = 0;
  int iRc = DM_SUCCESS;

  if ((NULL == pstLoop) || (NULL == pstUp) || (NULL == ppvEp))
  {
    return DM_LINK_ERR_ARG;
  }
  if ((NULL == g_pstTlsCfg) || (0u == g_pstTlsCfg->u8HasServer))
  {
    return DM_LINK_ERR_TLS;
  }
  iRc = dm__tls_parse_addr(pcAddr, u16Port, &stAddr, &iIsV6);
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  pstEp = (dm__tls_ep_st *)dm_malloc_tag(sizeof(dm__tls_ep_st), DM_MEM_TAG_LINK_CONN);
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
    iRc = dm_listen((dm_stream_st *)&pstEp->stServer, DM__TLS_BACKLOG, dm__tls_on_accept);
  }
  if (DM_SUCCESS != iRc)
  {
    dm_close((dm_handle_st *)&pstEp->stServer, dm__tls_on_handle_free);
    return iRc;
  }
  *ppvEp = pstEp;
  return DM_SUCCESS;
}

static void dm__tls_on_dial(dm_in dm_connect_st *pstReq, dm_in int iStatus)
{
  dm__tls_dial_st *pstDial = (dm__tls_dial_st *)pstReq;
  dm__tls_conn_st *pstConn = pstDial->pstConn;
  const dm_link_proto_up_st *pstUp = pstConn->pstUp;
  void *pvUser = pstConn->pvDialUser;
  int iRc = DM_SUCCESS;

  dm_free_tag(pstDial);
  if (DM_SUCCESS != iStatus)
  {
    dm__tls_close_conn_inner(pstConn, iStatus);
    if (NULL != pstUp->pfOnOpenFail)
    {
      pstUp->pfOnOpenFail(DM_LINK_PROTO_TLS, iStatus, pvUser);
    }
    return;
  }
  (void)dm_tcp_nodelay(&pstConn->stTcp, 1);
  (void)dm_tcp_keepalive(&pstConn->stTcp, 1, DM__TLS_KEEPALIVE_DELAY);
  iRc = dm__tls_setup_ssl(pstConn, 0);
  if (DM_SUCCESS != iRc)
  {
    dm__tls_close_conn_inner(pstConn, iRc);
    if (NULL != pstUp->pfOnOpenFail)
    {
      pstUp->pfOnOpenFail(DM_LINK_PROTO_TLS, iRc, pvUser);
    }
    return;
  }
  dm__tls_hs_attach(pstConn);
  iRc = dm_read_start((dm_stream_st *)&pstConn->stTcp, dm__tls_on_alloc, dm__tls_on_read);
  if (DM_SUCCESS != iRc)
  {
    dm__tls_close_conn_inner(pstConn, iRc);
    if (NULL != pstUp->pfOnOpenFail)
    {
      pstUp->pfOnOpenFail(DM_LINK_PROTO_TLS, iRc, pvUser);
    }
    return;
  }
  dm__tls_step_handshake(pstConn);
  return;
}

static int dm__tls_dial(dm_io dm_loop_st *pstLoop, dm_in const char *pcAddr, dm_in uint16 u16Port,
                        dm_in const dm_link_proto_up_st *pstUp, dm_in void *pvUser)
{
  struct sockaddr_storage stAddr;
  dm__tls_conn_st *pstConn = NULL;
  dm__tls_dial_st *pstDial = NULL;
  int iIsV6 = 0;
  int iRc = DM_SUCCESS;

  if ((NULL == pstLoop) || (NULL == pstUp) || (0u == u16Port))
  {
    return DM_LINK_ERR_ARG;
  }
  if ((NULL == g_pstTlsCfg) || (0u == g_pstTlsCfg->u8HasClient))
  {
    return DM_LINK_ERR_TLS;
  }
  iRc = dm__tls_parse_addr(pcAddr, u16Port, &stAddr, &iIsV6);
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  pstConn = (dm__tls_conn_st *)dm_malloc_tag(sizeof(dm__tls_conn_st), DM_MEM_TAG_LINK_CONN);
  pstDial = (dm__tls_dial_st *)dm_malloc_tag(sizeof(dm__tls_dial_st), DM_MEM_TAG_LINK_CONN);
  if ((NULL == pstConn) || (NULL == pstDial))
  {
    dm_free_tag(pstConn);
    dm_free_tag(pstDial);
    return DM_ALLOC;
  }
  memset(pstConn, 0, sizeof(*pstConn));
  memset(pstDial, 0, sizeof(*pstDial));
  dm_list_node_init(&pstConn->stHsNode);
  pstConn->pstUp = pstUp;
  pstConn->pvDialUser = pvUser;
  pstDial->pstConn = pstConn;

  iRc = dm_tcp_init(pstLoop, &pstConn->stTcp);
  if (DM_SUCCESS != iRc)
  {
    dm_free_tag(pstConn);
    dm_free_tag(pstDial);
    return iRc;
  }
  iRc = dm_tcp_connect(&pstDial->stReq, &pstConn->stTcp, (const struct sockaddr *)&stAddr,
                       dm__tls_on_dial);
  if (DM_SUCCESS != iRc)
  {
    dm_free_tag(pstDial);
    dm__tls_close_conn_inner(pstConn, iRc);
    return iRc;
  }
  return DM_SUCCESS;
}

static int dm__tls_ssl_write_all(dm_io dm__tls_conn_st *pstConn, dm_in const uint8 *pu8Buf,
                                 dm_in uint32 u32Len)
{
  uint32 u32Off = 0u;

  while (u32Off < u32Len)
  {
    int iRet = mbedtls_ssl_write(&pstConn->stSsl, pu8Buf + u32Off, (size_t)(u32Len - u32Off));
    if (iRet > 0)
    {
      u32Off += (uint32)iRet;
      continue;
    }
    /* P0-2: 一旦进入 mbedtls_ssl_write 后遇 WANT_WRITE 或错误，严禁返回 DM_BUSY 遗留半帧/脏
     * out_left */
    dm__tls_close_conn_inner(pstConn, DM_IO);
    return DM_IO;
  }
  return DM_SUCCESS;
}

static int dm__tls_send(dm_io void *pvProtoConn, dm_in const dm_link_out_msg_st *pstOut)
{
  dm__tls_conn_st *pstConn = (dm__tls_conn_st *)pvProtoConn;
  uint8 au8Head[DM_FRAME_HEAD];
  uint32 u32Total = 0u;
  size_t uEstWire = 0u;
  int iRc = DM_SUCCESS;

  if ((NULL == pstConn) || (0u != pstConn->stPlainRx.u8Closing) || (0u == pstConn->u8HsDone))
  {
    return DM_LINK_ERR_STATE;
  }
  iRc = dm__stream_encode_head(pstOut, au8Head);
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  u32Total = DM_FRAME_HEAD + pstOut->u32BodyLen;
  /* P0-2: 发包前先按整帧密文估算开销校验高水位，超限时 0 字节写入并干净返回 DM_BUSY */
  uEstWire = (size_t)u32Total + ((((size_t)u32Total / DM__TLS_PLAIN_CHUNK) + 2u) * 64u);
  if ((pstConn->stTcp.write_queue_size + uEstWire) >= DM__STREAM_TX_HIGH_WATER)
  {
    return DM_BUSY;
  }
  if (u32Total <= DM__STREAM_TX_FAST_MAX)
  {
    uint8 au8Stack[DM__STREAM_TX_FAST_MAX];
    memcpy(au8Stack, au8Head, DM_FRAME_HEAD);
    if (pstOut->u32BodyLen > 0u)
    {
      memcpy(au8Stack + DM_FRAME_HEAD, pstOut->pu8Body, (size_t)pstOut->u32BodyLen);
    }
    return dm__tls_ssl_write_all(pstConn, au8Stack, u32Total);
  }
  {
    uint8 *pu8Tmp = (uint8 *)dm_malloc_tag((size_t)u32Total, DM_MEM_TAG_LINK_TX);
    if (NULL == pu8Tmp)
    {
      return DM_ALLOC;
    }
    memcpy(pu8Tmp, au8Head, DM_FRAME_HEAD);
    if (pstOut->u32BodyLen > 0u)
    {
      memcpy(pu8Tmp + DM_FRAME_HEAD, pstOut->pu8Body, (size_t)pstOut->u32BodyLen);
    }
    iRc = dm__tls_ssl_write_all(pstConn, pu8Tmp, u32Total);
    dm_free_tag(pu8Tmp);
    return iRc;
  }
}

static void dm__tls_close_conn(dm_io void *pvProtoConn)
{
  dm__tls_close_conn_inner((dm__tls_conn_st *)pvProtoConn, DM_SUCCESS);
  return;
}

static void dm__tls_stop_ep(dm_io void *pvEp)
{
  dm__tls_ep_st *pstEp = (dm__tls_ep_st *)pvEp;
  if ((NULL != pstEp) && (!dm_is_closing((dm_handle_st *)&pstEp->stServer)))
  {
    dm_close((dm_handle_st *)&pstEp->stServer, dm__tls_on_handle_free);
  }
  return;
}

void dm__link_tls_fini(void)
{
  if (0u != g_u8TlsHsListInit)
  {
    while (!dm_list_is_empty(&g_stTlsHsList))
    {
      dm_list_node_st *pstHead = dm_list_first(&g_stTlsHsList);
      dm__tls_conn_st *pstConn = DM_LIST_ENTRY(pstHead, dm__tls_conn_st, stHsNode);
      dm__tls_close_conn_inner(pstConn, DM_LINK_ERR_STATE);
    }
  }
  if (NULL != g_pstTlsHsTimer)
  {
    dm_timer_st *pstTimer = g_pstTlsHsTimer;
    g_pstTlsHsTimer = NULL;
    (void)dm_timer_stop(pstTimer);
    dm_close((dm_handle_st *)pstTimer, dm__tls_on_timer_close);
  }
  if (NULL != g_pstTlsCfg)
  {
    dm__tls_cfg_unref(g_pstTlsCfg);
    g_pstTlsCfg = NULL;
  }
  return;
}

int dm__link_tls_register(void)
{
  static const dm_link_proto_st s_stTlsProto = {
      DM_LINK_PROTO_TLS,  "tls",           dm__tls_listen, dm__tls_dial, dm__tls_send,
      dm__tls_close_conn, dm__tls_stop_ep,
  };
  return dm_link_proto_register(&s_stTlsProto);
}
