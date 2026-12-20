/**
 * @file    af_client_http.c
 * @brief   纯 C11 HTTPS/1.1 短连接客户端（mbedTLS 1.3/1.2 + llhttp + DM 非阻塞 TCP + 指纹固定）。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "cli_http"

#include "af_client_internal.h"
#include <llhttp.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AF_CLI_HTTP_SCRATCH_SZ 8192u
#define AF_CLI_HTTP_HDR_MAX    1024u

#ifdef AF_CLIENT_TEST_HOOKS
static char g_acTestDialFrom[AF_CLI_ADDR_MAX];
static char g_acTestDialTo[AF_CLI_ADDR_MAX];

void af_cli_http_test_set_dial_alias(dm_in const char *pcFromHost, dm_in const char *pcToHost) {
  if ((NULL == pcFromHost) || ('\0' == pcFromHost[0]) || (NULL == pcToHost) || ('\0' == pcToHost[0])) {
    g_acTestDialFrom[0] = '\0';
    g_acTestDialTo[0] = '\0';
    return;
  }
  (void)snprintf(g_acTestDialFrom, sizeof(g_acTestDialFrom), "%s", pcFromHost);
  (void)snprintf(g_acTestDialTo, sizeof(g_acTestDialTo), "%s", pcToHost);
}
#endif

typedef struct af__http_buf { uint8 *pu8Data; uint32 u32Len, u32Cap, u32Off; } af__http_buf_st;
typedef struct af__http_wreq { dm_write_st stReq; uint8 *pu8Data; uint32 u32Len; } af__http_wreq_st;

typedef struct af__http_conn {
  dm_loop_st stLoop; dm_tcp_st stTcp; dm_timer_st stTimer;
  dm_connect_st stConnReq; dm_getaddrinfo_st stDnsReq;
  bool_t bTcpOpen, bTimerOpen, bConnected, bHandshook, bReqSent, bDone, bClosing, bTlsInit;
  int iErr;
  const af_cli_http_req_st *pstReq; af_cli_http_resp_st *pstResp;
  af_cli_http_addr_st stAddr;
  uint32 u32MaxResp, u32ReadMs, u32ReqLen, u32ReqOff;
  uint8 *pu8ReqBuf, au8RxScratch[AF_CLI_HTTP_SCRATCH_SZ];
  af__http_buf_st stBioIn, stBioOut;
  mbedtls_entropy_context stEnt; mbedtls_ctr_drbg_context stDrbg;
  mbedtls_ssl_config stSslCfg; mbedtls_ssl_context stSsl;
  llhttp_t stParser; llhttp_settings_t stParseSet;
} af__http_conn_st;

static bool_t af__has_crlf(dm_in const char *pcS) {
  size_t i = 0u;
  if (NULL == pcS) { return DM_FALSE; }
  for (i = 0u; '\0' != pcS[i]; i++) { if (('\r' == pcS[i]) || ('\n' == pcS[i])) { return DM_TRUE; } }
  return DM_FALSE;
}
static bool_t af__ieq(dm_in const char *pcA, dm_in const char *pcB) {
  size_t i = 0u;
  for (i = 0u; ('\0' != pcA[i]) && ('\0' != pcB[i]); i++) { if (tolower((unsigned char)pcA[i]) != tolower((unsigned char)pcB[i])) { return DM_FALSE; } }
  return (pcA[i] == pcB[i]) ? DM_TRUE : DM_FALSE;
}
static bool_t af__is_loopback(dm_in const char *pcH) {
  size_t uL = (NULL != pcH) ? strlen(pcH) : 0u;
  if (0u == uL) { return DM_FALSE; }
  if (af__ieq(pcH, "localhost") || (0 == strcmp(pcH, "::1")) || (0 == strcmp(pcH, "0:0:0:0:0:0:0:1")) ||
      (0 == strcmp(pcH, "0.0.0.0")) || (0 == strcmp(pcH, "::")) || (0 == strncmp(pcH, "127.", 4u))) { return DM_TRUE; }
  if ((uL > 10u) && af__ieq(pcH + uL - 10u, ".localhost")) { return DM_TRUE; }
  return ((uL > 11u) && (0 == strncmp(pcH, "::ffff:127.", 11u))) ? DM_TRUE : DM_FALSE;
}
static bool_t af__parse_port(dm_in const char *pcP, dm_out uint16 *pu16Out) {
  ulong uV = 0u; char *pcE = NULL;
  if ((NULL == pcP) || (!isdigit((unsigned char)pcP[0]))) { return DM_FALSE; }
  uV = strtoul(pcP, &pcE, 10);
  if ((NULL == pcE) || ('\0' != *pcE) || (0u == uV) || (uV > 65535u)) { return DM_FALSE; }
  *pu16Out = (uint16)uV;
  return DM_TRUE;
}
static bool_t af__norm_fp(dm_in const char *pcIn, dm_out char acOut[AF_CLI_FP_HEX_LEN + 1u]) {
  size_t i = 0u;
  if (NULL == pcIn) { return DM_FALSE; }
  for (i = 0u; i < AF_CLI_FP_HEX_LEN; i++) {
    if (0 == isxdigit((unsigned char)pcIn[i])) { return DM_FALSE; }
    acOut[i] = (char)tolower((unsigned char)pcIn[i]);
  }
  if ('\0' != pcIn[AF_CLI_FP_HEX_LEN]) { return DM_FALSE; }
  acOut[AF_CLI_FP_HEX_LEN] = '\0';
  return DM_TRUE;
}
int af_cli_http_parse_addr(dm_in const char *pcAddr, dm_out af_cli_http_addr_st *pstOut) {
  const char *pcBrk = NULL, *pcCol = NULL; size_t uL = 0u;
  if ((NULL == pcAddr) || ('\0' == pcAddr[0]) || (NULL == pstOut)) { return AF_ERR_CLI_BAD_ARG; }
  memset(pstOut, 0, sizeof(*pstOut)); pstOut->u16Port = AF_DEFAULT_PORT;
  if ('[' == pcAddr[0]) {
    pcBrk = strchr(pcAddr + 1, ']'); uL = (NULL != pcBrk) ? (size_t)(pcBrk - (pcAddr + 1)) : 0u;
    if ((0u == uL) || (uL >= sizeof(pstOut->acHost))) { return AF_ERR_CLI_BAD_ARG; }
    memcpy(pstOut->acHost, pcAddr + 1, uL); pstOut->bIsIpv6 = DM_TRUE;
    if ((':' == pcBrk[1]) && (!af__parse_port(pcBrk + 2, &pstOut->u16Port))) { return AF_ERR_CLI_BAD_ARG; }
    if ((':' != pcBrk[1]) && ('\0' != pcBrk[1])) { return AF_ERR_CLI_BAD_ARG; }
  } else {
    pcCol = strchr(pcAddr, ':');
    if ((NULL != pcCol) && (pcCol == strrchr(pcAddr, ':'))) {
      uL = (size_t)(pcCol - pcAddr);
      if ((0u == uL) || (uL >= sizeof(pstOut->acHost)) || (!af__parse_port(pcCol + 1, &pstOut->u16Port))) { return AF_ERR_CLI_BAD_ARG; }
      memcpy(pstOut->acHost, pcAddr, uL);
    } else {
      uL = strlen(pcAddr);
      if (uL >= sizeof(pstOut->acHost)) { return AF_ERR_CLI_BAD_ARG; }
      memcpy(pstOut->acHost, pcAddr, uL + 1u); pstOut->bIsIpv6 = (NULL != pcCol) ? DM_TRUE : DM_FALSE;
    }
  }
  pstOut->bIsLoopback = af__is_loopback(pstOut->acHost);
  return DM_SUCCESS;
}
int af_cli_http_verify_fp(dm_in const char *pcPeerFp, dm_in const char *pcPinFp, dm_in bool_t bCapture) {
  char acPeer[AF_CLI_FP_HEX_LEN + 1u], acPin[AF_CLI_FP_HEX_LEN + 1u]; bool_t bOk = DM_FALSE;
  if (!af__norm_fp(pcPeerFp, acPeer)) { return AF_ERR_CLI_MITM; }
  if (bCapture && ((NULL == pcPinFp) || ('\0' == pcPinFp[0]))) { dm_mem_zeroize(acPeer, sizeof(acPeer)); return DM_SUCCESS; }
  if (af__norm_fp(pcPinFp, acPin)) { bOk = dm_crypto_const_eq(acPeer, acPin, AF_CLI_FP_HEX_LEN); }
  dm_mem_zeroize(acPeer, sizeof(acPeer)); dm_mem_zeroize(acPin, sizeof(acPin));
  return bOk ? DM_SUCCESS : AF_ERR_CLI_MITM;
}

static int af__grow(dm_io uint8 **ppu8B, dm_io uint32 *pu32C, dm_in uint32 u32U, dm_in uint32 u32N) {
  uint32 u32C = (0u == *pu32C) ? 4096u : *pu32C;
  uint8 *pu8New = NULL;
  if (u32N <= *pu32C) { return DM_SUCCESS; }
  while (u32C < u32N) { u32C = (u32C > (0x7fffffffu / 2u)) ? u32N : (u32C * 2u); }
  pu8New = (uint8 *)dm_malloc_tag(u32C, AF_TAG_CLIENT_NET);
  if (NULL == pu8New) { return DM_ALLOC; }
  if (NULL != *ppu8B) { if (u32U > 0u) { memcpy(pu8New, *ppu8B, u32U); } dm_mem_zeroize(*ppu8B, *pu32C); dm_free_tag(*ppu8B); }
  *ppu8B = pu8New; *pu32C = u32C;
  return DM_SUCCESS;
}
static int af__buf_push(dm_io af__http_buf_st *pstB, dm_in const uint8 *pu8S, dm_in uint32 u32L) {
  uint32 u32A = pstB->u32Len - pstB->u32Off;
  if (0u == u32L) { return DM_SUCCESS; }
  if ((pstB->u32Off > 0u) && (u32L > (pstB->u32Cap - pstB->u32Len))) {
    if (u32A > 0u) { memmove(pstB->pu8Data, pstB->pu8Data + pstB->u32Off, u32A); }
    dm_mem_zeroize(pstB->pu8Data + u32A, pstB->u32Len - u32A);
    pstB->u32Off = 0u; pstB->u32Len = u32A;
  }
  if (DM_SUCCESS != af__grow(&pstB->pu8Data, &pstB->u32Cap, pstB->u32Len, pstB->u32Len + u32L)) { return DM_ALLOC; }
  memcpy(pstB->pu8Data + pstB->u32Len, pu8S, u32L);
  pstB->u32Len += u32L;
  return DM_SUCCESS;
}
static void af__close(dm_io af__http_conn_st *pstC, dm_in int iErr) {
  if ((DM_SUCCESS == pstC->iErr) && (DM_SUCCESS != iErr)) { pstC->iErr = iErr; }
  if (pstC->bClosing) { return; }
  pstC->bClosing = DM_TRUE;
  if (pstC->bTimerOpen) { (void)dm_timer_stop(&pstC->stTimer); if (!dm_is_closing((dm_handle_st *)&pstC->stTimer)) { dm_close((dm_handle_st *)&pstC->stTimer, NULL); } pstC->bTimerOpen = DM_FALSE; }
  if (pstC->bTcpOpen) { (void)dm_read_stop((dm_stream_st *)&pstC->stTcp); if (!dm_is_closing((dm_handle_st *)&pstC->stTcp)) { dm_close((dm_handle_st *)&pstC->stTcp, NULL); } pstC->bTcpOpen = DM_FALSE; }
}

static int af__bio_send(dm_io void *pvC, dm_in const unsigned char *pucB, dm_in size_t uL) {
  return (DM_SUCCESS == af__buf_push(&((af__http_conn_st *)pvC)->stBioOut, pucB, (uint32)uL)) ? (int)uL : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}
static int af__bio_recv(dm_io void *pvC, dm_out unsigned char *pucB, dm_in size_t uL) {
  af__http_conn_st *pstC = (af__http_conn_st *)pvC;
  uint32 u32A = pstC->stBioIn.u32Len - pstC->stBioIn.u32Off;
  uint32 u32T = (uL < (size_t)u32A) ? (uint32)uL : u32A;
  if (0u == u32A) { return MBEDTLS_ERR_SSL_WANT_READ; }
  memcpy(pucB, pstC->stBioIn.pu8Data + pstC->stBioIn.u32Off, u32T);
  pstC->stBioIn.u32Off += u32T;
  if (pstC->stBioIn.u32Off == pstC->stBioIn.u32Len) { pstC->stBioIn.u32Off = 0u; pstC->stBioIn.u32Len = 0u; }
  return (int)u32T;
}
static void af__on_write(dm_io dm_write_st *pstR, dm_in int iS) {
  af__http_wreq_st *pstW = (af__http_wreq_st *)pstR->data;
  (void)iS;
  if (NULL != pstW) { dm_mem_zeroize(pstW->pu8Data, pstW->u32Len); dm_free_tag(pstW); }
}

static void af__flush_out(dm_io af__http_conn_st *pstC) {
  uint32 u32A = pstC->stBioOut.u32Len - pstC->stBioOut.u32Off;
  af__http_wreq_st *pstW = NULL;
  dm_buf_st stBuf;
  if ((0u == u32A) || pstC->bClosing || (!pstC->bTcpOpen)) { return; }
  pstW = (af__http_wreq_st *)dm_malloc_tag(sizeof(*pstW) + u32A, AF_TAG_CLIENT_NET);
  if (NULL == pstW) { af__close(pstC, DM_ALLOC); return; }
  memset(pstW, 0, sizeof(*pstW));
  pstW->pu8Data = (uint8 *)(pstW + 1); pstW->u32Len = u32A; pstW->stReq.data = pstW;
  memcpy(pstW->pu8Data, pstC->stBioOut.pu8Data + pstC->stBioOut.u32Off, u32A);
  dm_mem_zeroize(pstC->stBioOut.pu8Data + pstC->stBioOut.u32Off, u32A);
  pstC->stBioOut.u32Off = 0u; pstC->stBioOut.u32Len = 0u;
  stBuf = dm_buf_init((char *)pstW->pu8Data, u32A);
  if (0 != dm_write(&pstW->stReq, (dm_stream_st *)&pstC->stTcp, &stBuf, 1u, af__on_write)) {
    dm_mem_zeroize(pstW->pu8Data, pstW->u32Len); dm_free_tag(pstW); af__close(pstC, AF_ERR_CLI_OFFLINE);
  }
}

static int af__on_body(dm_io llhttp_t *pstP, dm_in const char *pcAt, dm_in size_t uL) {
  af__http_conn_st *pstC = (af__http_conn_st *)pstP->data; af_cli_http_resp_st *pstR = pstC->pstResp;
  if (0u == uL) { return 0; }
  if ((uL > (size_t)pstC->u32MaxResp) || (pstR->u32BodyLen > (pstC->u32MaxResp - (uint32)uL))) { pstC->iErr = AF_ERR_CLI_CLIP_TOO_BIG; return HPE_USER; }
  if (DM_SUCCESS != af__grow(&pstR->pu8Body, &pstR->u32BodyCap, pstR->u32BodyLen, pstR->u32BodyLen + (uint32)uL + 1u)) { pstC->iErr = DM_ALLOC; return HPE_USER; }
  memcpy(pstR->pu8Body + pstR->u32BodyLen, pcAt, uL);
  pstR->u32BodyLen += (uint32)uL; pstR->pu8Body[pstR->u32BodyLen] = 0u;
  return 0;
}
static int af__on_complete(dm_io llhttp_t *pstP) {
  af__http_conn_st *pstC = (af__http_conn_st *)pstP->data;
  pstC->pstResp->u32Status = pstP->status_code; pstC->bDone = DM_TRUE;
  return 0;
}
static bool_t af__check_pin(dm_io af__http_conn_st *pstC) {
  const mbedtls_x509_crt *pstCert = mbedtls_ssl_get_peer_cert(&pstC->stSsl);
  uint8 au8Dig[DM_SHA256_DIGEST_SIZE]; bool_t bOk = DM_FALSE;
  if ((NULL != pstCert) && (NULL != pstCert->raw.p) && (pstCert->raw.len > 0u) &&
      (DM_OK == dm_sha256_buf(pstCert->raw.p, pstCert->raw.len, au8Dig)) &&
      (DM_OK == dm_sha256_to_hex(au8Dig, pstC->pstResp->acPeerFp, sizeof(pstC->pstResp->acPeerFp)))) {
    bOk = (DM_SUCCESS == af_cli_http_verify_fp(pstC->pstResp->acPeerFp, pstC->pstReq->pcPinFp, pstC->pstReq->bCaptureFp)) ? DM_TRUE : DM_FALSE;
  }
  dm_mem_zeroize(au8Dig, sizeof(au8Dig));
  if (!bOk) { af__close(pstC, AF_ERR_CLI_MITM); }
  return bOk;
}
static void af__finish_eof(dm_io af__http_conn_st *pstC) {
  if ((HPE_OK == llhttp_finish(&pstC->stParser)) && (pstC->stParser.status_code > 0u)) {
    pstC->pstResp->u32Status = pstC->stParser.status_code; pstC->bDone = DM_TRUE; af__close(pstC, DM_SUCCESS); return;
  }
  af__close(pstC, AF_ERR_CLI_OFFLINE);
}
static void af__drive_tls(dm_io af__http_conn_st *pstC) {
  int iRet = 0;
  if (!pstC->bHandshook) {
    iRet = mbedtls_ssl_handshake(&pstC->stSsl); af__flush_out(pstC);
    if ((MBEDTLS_ERR_SSL_WANT_READ == iRet) || (MBEDTLS_ERR_SSL_WANT_WRITE == iRet)) { return; }
    if (0 != iRet) { af__close(pstC, AF_ERR_CLI_OFFLINE); return; }
    pstC->bHandshook = DM_TRUE;
    if (!af__check_pin(pstC)) { return; }
  }
  while ((!pstC->bReqSent) && (!pstC->bClosing)) {
    iRet = mbedtls_ssl_write(&pstC->stSsl, pstC->pu8ReqBuf + pstC->u32ReqOff, (size_t)(pstC->u32ReqLen - pstC->u32ReqOff));
    af__flush_out(pstC);
    if (iRet > 0) {
      pstC->u32ReqOff += (uint32)iRet;
      if (pstC->u32ReqOff >= pstC->u32ReqLen) { dm_mem_zeroize(pstC->pu8ReqBuf, pstC->u32ReqLen); pstC->bReqSent = DM_TRUE; }
      continue;
    }
    if ((MBEDTLS_ERR_SSL_WANT_READ == iRet) || (MBEDTLS_ERR_SSL_WANT_WRITE == iRet)) { return; }
    af__close(pstC, AF_ERR_CLI_OFFLINE); return;
  }
  while ((!pstC->bDone) && (!pstC->bClosing)) {
    iRet = mbedtls_ssl_read(&pstC->stSsl, pstC->au8RxScratch, sizeof(pstC->au8RxScratch)); af__flush_out(pstC);
    if (iRet > 0) {
      if (HPE_OK != llhttp_execute(&pstC->stParser, (const char *)pstC->au8RxScratch, (size_t)iRet)) {
        af__close(pstC, (DM_SUCCESS != pstC->iErr) ? pstC->iErr : AF_ERR_CLI_OFFLINE); return;
      }
      if (pstC->bDone) { af__close(pstC, DM_SUCCESS); return; }
      continue;
    }
    if ((MBEDTLS_ERR_SSL_WANT_READ == iRet) || (MBEDTLS_ERR_SSL_WANT_WRITE == iRet)) { return; }
    if ((0 == iRet) || (MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY == iRet)) { af__finish_eof(pstC); return; }
    af__close(pstC, AF_ERR_CLI_OFFLINE); return;
  }
}

static void af__on_alloc(dm_io dm_handle_st *pstH, dm_in size_t uS, dm_out dm_buf_st *pstB) {
  (void)uS;
  *pstB = dm_buf_init((char *)((af__http_conn_st *)pstH->data)->au8RxScratch, AF_CLI_HTTP_SCRATCH_SZ);
}
static void af__on_read(dm_io dm_stream_st *pstS, dm_in ssize_t nR, dm_in const dm_buf_st *pstB) {
  af__http_conn_st *pstC = (af__http_conn_st *)pstS->data;
  if (nR > 0) {
    if (DM_SUCCESS != af__buf_push(&pstC->stBioIn, (const uint8 *)pstB->base, (uint32)nR)) { af__close(pstC, DM_ALLOC); return; }
    af__drive_tls(pstC);
  } else if (DM_EOF == nR) { af__finish_eof(pstC); }
  else if (nR < 0) { af__close(pstC, AF_ERR_CLI_OFFLINE); }
}
static void af__on_timer(dm_io dm_timer_st *pstT) {
  af__http_conn_st *pstC = (af__http_conn_st *)pstT->data;
  af__close(pstC, pstC->bConnected ? AF_ERR_CLI_TIMEOUT : AF_ERR_CLI_OFFLINE);
}
static void af__on_connect(dm_io dm_connect_st *pstR, dm_in int iS) {
  af__http_conn_st *pstC = (af__http_conn_st *)pstR->data;
  if (pstC->bClosing) { return; }
  if (0 != iS) { af__close(pstC, AF_ERR_CLI_OFFLINE); return; }
  pstC->bConnected = DM_TRUE;
  (void)dm_tcp_nodelay(&pstC->stTcp, 1);
  if (pstC->bTimerOpen) { (void)dm_timer_start(&pstC->stTimer, af__on_timer, pstC->u32ReadMs, 0u); }
  if (0 != dm_read_start((dm_stream_st *)&pstC->stTcp, af__on_alloc, af__on_read)) { af__close(pstC, AF_ERR_CLI_OFFLINE); return; }
  af__drive_tls(pstC);
}
static void af__on_dns(dm_io dm_getaddrinfo_st *pstR, dm_in int iS, dm_in struct addrinfo *pstRes) {
  af__http_conn_st *pstC = (af__http_conn_st *)pstR->data;
  if (pstC->bClosing || (0 != iS) || (NULL == pstRes)) { if (NULL != pstRes) { dm_freeaddrinfo(pstRes); } af__close(pstC, AF_ERR_CLI_OFFLINE); return; }
  if (0 != dm_tcp_connect(&pstC->stConnReq, &pstC->stTcp, pstRes->ai_addr, af__on_connect)) { af__close(pstC, AF_ERR_CLI_OFFLINE); }
  dm_freeaddrinfo(pstRes);
}

static int af__build_req(dm_io af__http_conn_st *pstC) {
  const af_cli_http_req_st *pstR = pstC->pstReq;
  char acHdr[AF_CLI_HTTP_HDR_MAX];
  const char *pcCt = (NULL != pstR->pcContentType) ? pstR->pcContentType : "application/json";
  int iOff = 0, iAdd = 0;
  if (af__has_crlf(pstR->pcMethod) || af__has_crlf(pstR->pcPath) || af__has_crlf(pstR->pcBearer) || af__has_crlf(pcCt)) { return AF_ERR_CLI_BAD_ARG; }
  iOff = snprintf(acHdr, sizeof(acHdr), pstC->stAddr.bIsIpv6 ? "%s %s HTTP/1.1\r\nHost: [%s]:%u\r\nConnection: close\r\n" : "%s %s HTTP/1.1\r\nHost: %s:%u\r\nConnection: close\r\n",
                  pstR->pcMethod, pstR->pcPath, pstC->stAddr.acHost, (unsigned)pstC->stAddr.u16Port);
  if ((iOff <= 0) || ((size_t)iOff >= sizeof(acHdr))) { return AF_ERR_CLI_BAD_ARG; }
  if ((NULL != pstR->pcBearer) && ('\0' != pstR->pcBearer[0])) {
    iAdd = snprintf(acHdr + iOff, sizeof(acHdr) - (size_t)iOff, "Authorization: Bearer %s\r\n", pstR->pcBearer);
    if ((iAdd <= 0) || ((size_t)(iOff + iAdd) >= sizeof(acHdr))) { dm_mem_zeroize(acHdr, sizeof(acHdr)); return AF_ERR_CLI_BAD_ARG; }
    iOff += iAdd;
  }
  iAdd = (pstR->u32BodyLen > 0u) ? snprintf(acHdr + iOff, sizeof(acHdr) - (size_t)iOff, "Content-Type: %s\r\nContent-Length: %u\r\n\r\n", pcCt, (unsigned)pstR->u32BodyLen)
                                 : snprintf(acHdr + iOff, sizeof(acHdr) - (size_t)iOff, "\r\n");
  if ((iAdd <= 0) || ((size_t)(iOff + iAdd) >= sizeof(acHdr))) { dm_mem_zeroize(acHdr, sizeof(acHdr)); return AF_ERR_CLI_BAD_ARG; }
  iOff += iAdd; pstC->u32ReqLen = (uint32)iOff + pstR->u32BodyLen;
  pstC->pu8ReqBuf = (uint8 *)dm_malloc_tag(pstC->u32ReqLen, AF_TAG_CLIENT_NET);
  if (NULL == pstC->pu8ReqBuf) { dm_mem_zeroize(acHdr, sizeof(acHdr)); return DM_ALLOC; }
  memcpy(pstC->pu8ReqBuf, acHdr, (size_t)iOff); dm_mem_zeroize(acHdr, sizeof(acHdr));
  if ((pstR->u32BodyLen > 0u) && (NULL != pstR->pu8Body)) { memcpy(pstC->pu8ReqBuf + iOff, pstR->pu8Body, pstR->u32BodyLen); }
  return DM_SUCCESS;
}
static int af__init_tls(dm_io af__http_conn_st *pstC) {
  (void)psa_crypto_init();
  mbedtls_entropy_init(&pstC->stEnt); mbedtls_ctr_drbg_init(&pstC->stDrbg);
  mbedtls_ssl_config_init(&pstC->stSslCfg); mbedtls_ssl_init(&pstC->stSsl); pstC->bTlsInit = DM_TRUE;
  if ((0 != mbedtls_ctr_drbg_seed(&pstC->stDrbg, mbedtls_entropy_func, &pstC->stEnt, (const unsigned char *)"af_cli_h", 8u)) ||
      (0 != mbedtls_ssl_config_defaults(&pstC->stSslCfg, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT))) { return DM_FAILD; }
  mbedtls_ssl_conf_authmode(&pstC->stSslCfg, MBEDTLS_SSL_VERIFY_NONE);
  mbedtls_ssl_conf_min_tls_version(&pstC->stSslCfg, MBEDTLS_SSL_VERSION_TLS1_2);
  mbedtls_ssl_conf_max_tls_version(&pstC->stSslCfg, MBEDTLS_SSL_VERSION_TLS1_3);
  mbedtls_ssl_conf_rng(&pstC->stSslCfg, mbedtls_ctr_drbg_random, &pstC->stDrbg);
  if (0 != mbedtls_ssl_setup(&pstC->stSsl, &pstC->stSslCfg)) { return DM_FAILD; }
  (void)mbedtls_ssl_set_hostname(&pstC->stSsl, "afar.local");
  mbedtls_ssl_set_bio(&pstC->stSsl, pstC, af__bio_send, af__bio_recv, NULL);
  return DM_SUCCESS;
}
static int af__run_loop(dm_io af__http_conn_st *pstC, dm_in uint32 u32ConnMs) {
  struct sockaddr_storage stSa;
  struct addrinfo stH;
  char acPort[16];
  int iRc = DM_SUCCESS;
  llhttp_settings_init(&pstC->stParseSet);
  pstC->stParseSet.on_body = af__on_body; pstC->stParseSet.on_message_complete = af__on_complete;
  llhttp_init(&pstC->stParser, HTTP_RESPONSE, &pstC->stParseSet);
  pstC->stParser.data = pstC;
  if (0 != dm_loop_init(&pstC->stLoop)) { return DM_ALLOC; }
  pstC->stTcp.data = pstC; pstC->stTimer.data = pstC; pstC->stConnReq.data = pstC; pstC->stDnsReq.data = pstC;
  if (0 != dm_tcp_init(&pstC->stLoop, &pstC->stTcp)) { iRc = DM_ALLOC; }
  else {
    pstC->bTcpOpen = DM_TRUE;
    if (0 != dm_timer_init(&pstC->stLoop, &pstC->stTimer)) { iRc = DM_ALLOC; }
    else {
      pstC->bTimerOpen = DM_TRUE;
      (void)dm_timer_start(&pstC->stTimer, af__on_timer, u32ConnMs, 0u);
      const char *pcDialHost = pstC->stAddr.acHost;
#ifdef AF_CLIENT_TEST_HOOKS
      if (('\0' != g_acTestDialFrom[0]) && (0 == strcmp(pcDialHost, g_acTestDialFrom))) {
        pcDialHost = g_acTestDialTo;
      }
#endif
      memset(&stSa, 0, sizeof(stSa));
      if ((0 == dm_ip4_addr(pcDialHost, (int)pstC->stAddr.u16Port, (struct sockaddr_in *)&stSa)) ||
          (0 == dm_ip6_addr(pcDialHost, (int)pstC->stAddr.u16Port, (struct sockaddr_in6 *)&stSa))) {
        iRc = (0 == dm_tcp_connect(&pstC->stConnReq, &pstC->stTcp, (const struct sockaddr *)&stSa, af__on_connect)) ? DM_SUCCESS : AF_ERR_CLI_OFFLINE;
      } else {
        memset(&stH, 0, sizeof(stH)); stH.ai_family = AF_UNSPEC; stH.ai_socktype = SOCK_STREAM;
        (void)snprintf(acPort, sizeof(acPort), "%u", (unsigned)pstC->stAddr.u16Port);
        iRc = (0 == dm_getaddrinfo(&pstC->stLoop, &pstC->stDnsReq, af__on_dns, pcDialHost, acPort, &stH)) ? DM_SUCCESS : AF_ERR_CLI_OFFLINE;
      }
      if (DM_SUCCESS == iRc) { (void)dm_run(&pstC->stLoop, DM_RUN_DEFAULT); iRc = pstC->bDone ? DM_SUCCESS : ((DM_SUCCESS != pstC->iErr) ? pstC->iErr : AF_ERR_CLI_OFFLINE); }
    }
  }
  af__close(pstC, iRc); (void)dm_run(&pstC->stLoop, DM_RUN_DEFAULT); (void)dm_loop_close(&pstC->stLoop);
  return iRc;
}
int af_cli_http_req_raw(dm_in const af_cli_http_req_st *pstReq, dm_out af_cli_http_resp_st *pstResp) {
  af__http_conn_st *pstC = NULL;
  uint32 u32ConnMs = AF_CLI_HTTP_CONN_MS;
  int iRc = DM_SUCCESS;
  if ((NULL == pstReq) || (NULL == pstResp) || (NULL == pstReq->pcMethod) || (NULL == pstReq->pcPath) ||
      (pstReq->u32BodyLen > AF_CLI_HTTP_BODY_MAX)) { return AF_ERR_CLI_BAD_ARG; }
  memset(pstResp, 0, sizeof(*pstResp));
  pstResp->bSensitive = pstReq->bSensitiveResp ? DM_TRUE : DM_FALSE;
  pstC = (af__http_conn_st *)dm_calloc_tag(1u, sizeof(*pstC), AF_TAG_CLIENT_NET);
  if (NULL == pstC) { return DM_ALLOC; }
  pstC->pstReq = pstReq; pstC->pstResp = pstResp;
  pstC->u32MaxResp = (0u == pstReq->u32MaxResp) ? AF_CLI_HTTP_JSON_MAX : pstReq->u32MaxResp;
  if (pstC->u32MaxResp > AF_CLI_HTTP_BODY_MAX) { pstC->u32MaxResp = AF_CLI_HTTP_BODY_MAX; }
  u32ConnMs = (0u == pstReq->u32ConnMs) ? AF_CLI_HTTP_CONN_MS : pstReq->u32ConnMs;
  pstC->u32ReadMs = (0u == pstReq->u32ReadMs) ? AF_CLI_HTTP_READ_MS : pstReq->u32ReadMs;
  iRc = af_cli_http_parse_addr(pstReq->pcAddr, &pstC->stAddr);
  if (DM_SUCCESS == iRc) { iRc = af__build_req(pstC); }
  if (DM_SUCCESS == iRc) { iRc = af__init_tls(pstC); }
  if (DM_SUCCESS == iRc) { iRc = af__run_loop(pstC, u32ConnMs); }
  if (pstC->bTlsInit) { mbedtls_ssl_free(&pstC->stSsl); mbedtls_ssl_config_free(&pstC->stSslCfg); mbedtls_ctr_drbg_free(&pstC->stDrbg); mbedtls_entropy_free(&pstC->stEnt); }
  if (NULL != pstC->pu8ReqBuf) { dm_mem_zeroize(pstC->pu8ReqBuf, pstC->u32ReqLen); dm_free_tag(pstC->pu8ReqBuf); }
  if (NULL != pstC->stBioIn.pu8Data) { dm_mem_zeroize(pstC->stBioIn.pu8Data, pstC->stBioIn.u32Cap); dm_free_tag(pstC->stBioIn.pu8Data); }
  if (NULL != pstC->stBioOut.pu8Data) { dm_mem_zeroize(pstC->stBioOut.pu8Data, pstC->stBioOut.u32Cap); dm_free_tag(pstC->stBioOut.pu8Data); }
  dm_mem_zeroize(pstC->au8RxScratch, sizeof(pstC->au8RxScratch)); dm_free_tag(pstC);
  if (DM_SUCCESS != iRc) { af_cli_http_resp_free(pstResp); }
  return iRc;
}
int af_cli_http_req(dm_in const af_cli_http_req_st *pstReq, dm_out af_cli_http_resp_st *pstResp) {
  af_cli_http_req_st stCopy;
  if (NULL == pstReq) { return AF_ERR_CLI_BAD_ARG; }
  stCopy = *pstReq;
  if (NULL == stCopy.pcContentType) { stCopy.pcContentType = "application/json"; }
  if (0u == stCopy.u32MaxResp) { stCopy.u32MaxResp = AF_CLI_HTTP_JSON_MAX; }
  return af_cli_http_req_raw(&stCopy, pstResp);
}
void af_cli_http_resp_free(dm_io af_cli_http_resp_st *pstResp) {
  if (NULL == pstResp) { return; }
  if (NULL != pstResp->pu8Body) { if (pstResp->bSensitive) { dm_mem_zeroize(pstResp->pu8Body, pstResp->u32BodyCap); } dm_free_tag(pstResp->pu8Body); }
  dm_mem_zeroize(pstResp, sizeof(*pstResp));
}
int af_cli_http_probe_wired(dm_in const char *const *ppcAddrs, dm_in uint32 u32Cnt,
                            dm_in const char *pcPinFp, dm_out af_cli_probe_res_st *pstOut) {
  bool_t bFound = DM_FALSE;
  uint32 i = 0u;
  if ((NULL == ppcAddrs) || (0u == u32Cnt) || (NULL == pstOut)) { return AF_ERR_CLI_BAD_ARG; }
  memset(pstOut, 0, sizeof(*pstOut)); pstOut->u32RttMs = 0xffffffffu;
  for (i = 0u; i < u32Cnt; i++) {
    af_cli_http_req_st stReq; af_cli_http_resp_st stResp; af_cli_http_addr_st stA;
    uint64 u64T0 = 0u; uint32 u32Rtt = 0u; bool_t bWired = DM_FALSE;
    if ((NULL == ppcAddrs[i]) || (DM_SUCCESS != af_cli_http_parse_addr(ppcAddrs[i], &stA))) { continue; }
    memset(&stReq, 0, sizeof(stReq));
    stReq.pcMethod = "GET"; stReq.pcAddr = ppcAddrs[i]; stReq.pcPath = "/info"; stReq.pcPinFp = pcPinFp;
    stReq.bCaptureFp = ((NULL == pcPinFp) || ('\0' == pcPinFp[0])) ? DM_TRUE : DM_FALSE;
    stReq.u32ConnMs = AF_CLI_HTTP_PROBE_MS; stReq.u32ReadMs = AF_CLI_HTTP_PROBE_MS;
    u64T0 = dm_hrtime();
    if (DM_SUCCESS != af_cli_http_req(&stReq, &stResp)) { continue; }
    u32Rtt = (uint32)((dm_hrtime() - u64T0) / 1000000ULL);
    af_cli_http_resp_free(&stResp);
    bWired = ((0 == strncmp(stA.acHost, "169.254.", 8u)) || (0 == strncmp(stA.acHost, "172.20.10.", 10u)) ||
              (0 == strncmp(stA.acHost, "fe80:", 5u)) || (0 == strncmp(stA.acHost, "FE80:", 5u))) ? DM_TRUE : DM_FALSE;
    if ((!bFound) || (bWired && (!pstOut->bIsWired)) || ((bWired == pstOut->bIsWired) && (u32Rtt < pstOut->u32RttMs))) {
      bFound = DM_TRUE; pstOut->bIsWired = bWired; pstOut->u32RttMs = u32Rtt;
      (void)snprintf(pstOut->acBestAddr, sizeof(pstOut->acBestAddr), "%s", ppcAddrs[i]);
    }
  }
  return bFound ? DM_SUCCESS : AF_ERR_CLI_OFFLINE;
}

#define AF_CLI_WIRED_BUDGET_MS 50u
#define AF_CLI_WIRED_SELECT_US 5000u
#define AF_CLI_WIRED_FAST_US   2000u

typedef struct af__wired_probe_ctx af__wired_probe_ctx_st;
typedef struct af__wired_slot {
  af__wired_probe_ctx_st *pstCtx;
  dm_tcp_st stTcp;
  dm_connect_st stReq;
  char acAddr[AF_CLI_ADDR_MAX];
  uint64 u64StartNs;
  bool_t bOpen, bPending;
} af__wired_slot_st;

struct af__wired_probe_ctx {
  dm_loop_st stLoop;
  dm_timer_st stTimer;
  bool_t bTimerOpen, bStopping, bHasBest;
  uint32 u32Cnt, u32Pending, u32BestIdx, u32BestRttUs;
  af__wired_slot_st astSlots[AF_CLI_MAX_ADDRS];
};

static void af__wired_stop_all(dm_io af__wired_probe_ctx_st *pstC) {
  uint32 i = 0u;
  if (pstC->bStopping) { return; }
  pstC->bStopping = DM_TRUE;
  if (pstC->bTimerOpen) {
    (void)dm_timer_stop(&pstC->stTimer);
    if (!dm_is_closing((dm_handle_st *)&pstC->stTimer)) { dm_close((dm_handle_st *)&pstC->stTimer, NULL); }
    pstC->bTimerOpen = DM_FALSE;
  }
  for (i = 0u; i < pstC->u32Cnt; i++) {
    if (pstC->astSlots[i].bOpen) {
      if (!dm_is_closing((dm_handle_st *)&pstC->astSlots[i].stTcp)) {
        dm_close((dm_handle_st *)&pstC->astSlots[i].stTcp, NULL);
      }
      pstC->astSlots[i].bOpen = DM_FALSE;
    }
  }
}

static void af__wired_on_timeout(dm_io dm_timer_st *pstT) {
  af__wired_stop_all((af__wired_probe_ctx_st *)pstT->data);
}

static void af__wired_on_connect(dm_io dm_connect_st *pstR, dm_in int iS) {
  af__wired_slot_st *pstS = (af__wired_slot_st *)pstR->data;
  af__wired_probe_ctx_st *pstC = (NULL != pstS) ? pstS->pstCtx : NULL;
  if ((NULL == pstS) || (NULL == pstC)) { return; }
  if (pstS->bOpen) {
    if (!dm_is_closing((dm_handle_st *)&pstS->stTcp)) { dm_close((dm_handle_st *)&pstS->stTcp, NULL); }
    pstS->bOpen = DM_FALSE;
  }
  if (pstS->bPending) {
    pstS->bPending = DM_FALSE;
    if (pstC->u32Pending > 0u) { pstC->u32Pending--; }
  }
  if ((0 == iS) && (!pstC->bStopping)) {
    uint64 u64Now = dm_hrtime();
    uint64 u64Us = (u64Now >= pstS->u64StartNs) ? ((u64Now - pstS->u64StartNs) / 1000ULL) : 0ULL;
    uint32 u32Us = (u64Us > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32)u64Us;
    uint32 u32Idx = (uint32)(pstS - pstC->astSlots);
    if ((!pstC->bHasBest) || (u32Us < pstC->u32BestRttUs)) {
      pstC->bHasBest = DM_TRUE; pstC->u32BestIdx = u32Idx; pstC->u32BestRttUs = u32Us;
    }
  }
  if ((0u == pstC->u32Pending) || (pstC->bHasBest && (pstC->u32BestRttUs < AF_CLI_WIRED_FAST_US))) {
    af__wired_stop_all(pstC);
  }
}

static void af__wired_launch_one(dm_io af__wired_probe_ctx_st *pstC, dm_in const char *pcAddr) {
  af_cli_http_addr_st stA;
  struct sockaddr_storage stSa;
  const char *pcDial = NULL;
  af__wired_slot_st *pstS = NULL;
  if ((pstC->u32Cnt >= AF_CLI_MAX_ADDRS) || (NULL == pcAddr) ||
      (DM_SUCCESS != af_cli_http_parse_addr(pcAddr, &stA))) { return; }
  pcDial = stA.acHost;
#ifdef AF_CLIENT_TEST_HOOKS
  if (('\0' != g_acTestDialFrom[0]) && (0 == strcmp(pcDial, g_acTestDialFrom))) { pcDial = g_acTestDialTo; }
#endif
  memset(&stSa, 0, sizeof(stSa));
  if ((0 != dm_ip4_addr(pcDial, (int)stA.u16Port, (struct sockaddr_in *)&stSa)) &&
      (0 != dm_ip6_addr(pcDial, (int)stA.u16Port, (struct sockaddr_in6 *)&stSa))) { return; }
  pstS = &pstC->astSlots[pstC->u32Cnt];
  pstS->pstCtx = pstC; pstS->stReq.data = pstS;
  (void)snprintf(pstS->acAddr, sizeof(pstS->acAddr), "%s", pcAddr);
  if (0 != dm_tcp_init(&pstC->stLoop, &pstS->stTcp)) { return; }
  pstS->bOpen = DM_TRUE;
  if (0 == dm_tcp_connect(&pstS->stReq, &pstS->stTcp, (const struct sockaddr *)&stSa, af__wired_on_connect)) {
    pstS->u64StartNs = dm_hrtime();
    pstS->bPending = DM_TRUE; pstC->u32Cnt++; pstC->u32Pending++;
  } else {
    dm_close((dm_handle_st *)&pstS->stTcp, NULL); pstS->bOpen = DM_FALSE;
  }
}

int af_cli_http_probe_wired_fast(dm_in const char *const *ppcAddrs, dm_in uint32 u32Cnt,
                                 dm_out char acWinner[AF_CLI_ADDR_MAX], dm_out uint32 *pu32RttUs) {
  af__wired_probe_ctx_st *pstC = NULL;
  uint32 i = 0u;
  int iRc = AF_ERR_CLI_OFFLINE;
  if ((NULL == ppcAddrs) || (0u == u32Cnt) || (NULL == acWinner) || (NULL == pu32RttUs)) {
    return AF_ERR_CLI_BAD_ARG;
  }
  acWinner[0] = '\0'; *pu32RttUs = 0xFFFFFFFFu;
  pstC = (af__wired_probe_ctx_st *)dm_calloc_tag(1u, sizeof(*pstC), AF_TAG_CLIENT_NET);
  if (NULL == pstC) { return DM_ALLOC; }
  if (0 != dm_loop_init(&pstC->stLoop)) { dm_free_tag(pstC); return DM_ALLOC; }
  if (0 == dm_timer_init(&pstC->stLoop, &pstC->stTimer)) {
    pstC->bTimerOpen = DM_TRUE; pstC->stTimer.data = pstC;
    for (i = 0u; (i < u32Cnt) && (pstC->u32Cnt < AF_CLI_MAX_ADDRS); i++) { af__wired_launch_one(pstC, ppcAddrs[i]); }
    if (pstC->u32Pending > 0u) {
      (void)dm_timer_start(&pstC->stTimer, af__wired_on_timeout, AF_CLI_WIRED_BUDGET_MS, 0u);
      (void)dm_run(&pstC->stLoop, DM_RUN_DEFAULT);
    }
  }
  af__wired_stop_all(pstC);
  (void)dm_run(&pstC->stLoop, DM_RUN_DEFAULT);
  (void)dm_loop_close(&pstC->stLoop);
  if (pstC->bHasBest && (pstC->u32BestRttUs < AF_CLI_WIRED_SELECT_US)) {
    (void)snprintf(acWinner, AF_CLI_ADDR_MAX, "%s", pstC->astSlots[pstC->u32BestIdx].acAddr);
    *pu32RttUs = pstC->u32BestRttUs;
    iRc = DM_SUCCESS;
  }
  dm_free_tag(pstC);
  return iRc;
}
