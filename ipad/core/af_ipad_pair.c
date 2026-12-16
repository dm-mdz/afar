/**
 ******************************************************************************
 * @file    af_ipad_pair.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端 EC-JPAKE v:2 配对客户端（mbedTLS 3.6.8 SECP256R1 + SHA-256）
 *          与服务端证书指纹 HMAC 双向确认；所有共享密钥与中间缓冲在退出前使用
 *          mbedtls_platform_zeroize 擦零。纯 C11 零 libdm / Apple 框架依赖。
 ******************************************************************************
 */

#include "af_ipad_core.h"

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecjpake.h>
#include <mbedtls/entropy.h>
#include <mbedtls/md.h>
#include <mbedtls/platform_util.h>

#include <stdlib.h>
#include <string.h>

#define AF_PAIR_CODE_LEN   6u
#define AF_PAIR_FP_LEN     32u
#define AF_PAIR_SECRET_LEN 32u
#define AF_PAIR_TAG_LEN    6u
#define AF_PAIR_MSG_LEN    (AF_PAIR_TAG_LEN + AF_PAIR_FP_LEN)

struct af_ipad_pair_ctx
{
  mbedtls_ecjpake_context  stJpake;
  mbedtls_entropy_context  stEntropy;
  mbedtls_ctr_drbg_context stDrbg;
  uint8_t                  au8ExpectedS[AF_PAIR_SECRET_LEN];
  bool                     bStep1Done;
  bool                     bStep2Done;
};

static bool af__is_valid_code6(in const char *pcCode6)
{
  size_t uI = 0u;

  if (NULL == pcCode6)
  {
    return false;
  }
  for (uI = 0u; uI < AF_PAIR_CODE_LEN; uI++)
  {
    if ((pcCode6[uI] < '0') || (pcCode6[uI] > '9'))
    {
      return false;
    }
  }
  return ('\0' == pcCode6[AF_PAIR_CODE_LEN]);
}

static int af__hmac_confirm(in const uint8_t au8Key[AF_PAIR_SECRET_LEN],
                            in const char *pcRoleTag,
                            in const uint8_t au8SeenFp[AF_PAIR_FP_LEN],
                            out uint8_t au8Out[AF_PAIR_SECRET_LEN])
{
  const mbedtls_md_info_t *pstMd = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  uint8_t au8Msg[AF_PAIR_MSG_LEN];
  int iRet = -1;

  if (NULL == pstMd)
  {
    return -1;
  }
  memcpy(au8Msg, pcRoleTag, AF_PAIR_TAG_LEN);
  memcpy(au8Msg + AF_PAIR_TAG_LEN, au8SeenFp, AF_PAIR_FP_LEN);
  iRet = mbedtls_md_hmac(pstMd, au8Key, AF_PAIR_SECRET_LEN,
                         au8Msg, sizeof(au8Msg), au8Out);
  mbedtls_platform_zeroize(au8Msg, sizeof(au8Msg));
  return iRet;
}

af_ipad_pair_ctx_st *af_ipad_pair_new(in const char *pcCode6)
{
  static const unsigned char s_au8Pers[] = "af_ipad_pair_v2";
  af_ipad_pair_ctx_st *pstCtx = NULL;
  int iRet = -1;

  if (!af__is_valid_code6(pcCode6))
  {
    return NULL;
  }

  pstCtx = (af_ipad_pair_ctx_st *)calloc(1u, sizeof(*pstCtx));
  if (NULL == pstCtx)
  {
    return NULL;
  }
  mbedtls_ecjpake_init(&pstCtx->stJpake);
  mbedtls_entropy_init(&pstCtx->stEntropy);
  mbedtls_ctr_drbg_init(&pstCtx->stDrbg);

  iRet = mbedtls_ctr_drbg_seed(&pstCtx->stDrbg, mbedtls_entropy_func,
                               &pstCtx->stEntropy, s_au8Pers, sizeof(s_au8Pers) - 1u);
  if (0 != iRet)
  {
    af_ipad_pair_free(pstCtx);
    return NULL;
  }

  iRet = mbedtls_ecjpake_setup(&pstCtx->stJpake, MBEDTLS_ECJPAKE_CLIENT,
                               MBEDTLS_MD_SHA256, MBEDTLS_ECP_DP_SECP256R1,
                               (const unsigned char *)pcCode6, AF_PAIR_CODE_LEN);
  if (0 != iRet)
  {
    af_ipad_pair_free(pstCtx);
    return NULL;
  }

  return pstCtx;
}

int af_ipad_pair_step1(io af_ipad_pair_ctx_st *pstCtx, out uint8_t *pu8CR1, io size_t *puLen)
{
  size_t uOutLen = 0u;
  int iRet = -1;

  if ((NULL == pstCtx) || (NULL == pu8CR1) || (NULL == puLen) ||
      (0u == *puLen) || pstCtx->bStep1Done)
  {
    return -1;
  }

  iRet = mbedtls_ecjpake_write_round_one(&pstCtx->stJpake, pu8CR1, *puLen, &uOutLen,
                                         mbedtls_ctr_drbg_random, &pstCtx->stDrbg);
  if (0 != iRet)
  {
    return iRet;
  }

  *puLen = uOutLen;
  pstCtx->bStep1Done = true;
  return 0;
}

int af_ipad_pair_step2(io af_ipad_pair_ctx_st *pstCtx,
                       in const uint8_t au8SeenFp[32],
                       in const uint8_t *pu8SR1, in size_t uSR1Len,
                       in const uint8_t *pu8SR2, in size_t uSR2Len,
                       out uint8_t *pu8CR2, io size_t *puCR2Len,
                       out uint8_t au8ConfirmC[32])
{
  uint8_t au8Secret[AF_PAIR_SECRET_LEN];
  size_t uOutLen = 0u;
  size_t uSecLen = 0u;
  int iRet = -1;

  memset(au8Secret, 0, sizeof(au8Secret));
  if ((NULL == pstCtx) || (NULL == au8SeenFp) || (NULL == pu8SR1) || (0u == uSR1Len) ||
      (NULL == pu8SR2) || (0u == uSR2Len) || (NULL == pu8CR2) || (NULL == puCR2Len) ||
      (0u == *puCR2Len) || (NULL == au8ConfirmC) || !pstCtx->bStep1Done || pstCtx->bStep2Done)
  {
    return -1;
  }

  iRet = mbedtls_ecjpake_read_round_one(&pstCtx->stJpake, pu8SR1, uSR1Len);
  if (0 != iRet)
  {
    goto cleanup;
  }
  iRet = mbedtls_ecjpake_read_round_two(&pstCtx->stJpake, pu8SR2, uSR2Len);
  if (0 != iRet)
  {
    goto cleanup;
  }
  iRet = mbedtls_ecjpake_write_round_two(&pstCtx->stJpake, pu8CR2, *puCR2Len, &uOutLen,
                                         mbedtls_ctr_drbg_random, &pstCtx->stDrbg);
  if (0 != iRet)
  {
    goto cleanup;
  }
  iRet = mbedtls_ecjpake_derive_secret(&pstCtx->stJpake, au8Secret, sizeof(au8Secret), &uSecLen,
                                       mbedtls_ctr_drbg_random, &pstCtx->stDrbg);
  if ((0 != iRet) || (AF_PAIR_SECRET_LEN != uSecLen))
  {
    iRet = (0 != iRet) ? iRet : -1;
    goto cleanup;
  }
  iRet = af__hmac_confirm(au8Secret, "client", au8SeenFp, au8ConfirmC);
  if (0 != iRet)
  {
    goto cleanup;
  }
  iRet = af__hmac_confirm(au8Secret, "server", au8SeenFp, pstCtx->au8ExpectedS);
  if (0 != iRet)
  {
    goto cleanup;
  }

  *puCR2Len = uOutLen;
  pstCtx->bStep2Done = true;
  iRet = 0;

cleanup:
  mbedtls_platform_zeroize(au8Secret, sizeof(au8Secret));
  if (0 != iRet)
  {
    mbedtls_platform_zeroize(pstCtx->au8ExpectedS, sizeof(pstCtx->au8ExpectedS));
    mbedtls_platform_zeroize(au8ConfirmC, AF_PAIR_SECRET_LEN);
  }
  return iRet;
}

bool af_ipad_pair_verify_s(in const af_ipad_pair_ctx_st *pstCtx,
                           in const uint8_t au8ConfirmS[32])
{
  uint8_t u8Diff = 0u;
  size_t uI = 0u;

  if ((NULL == pstCtx) || (NULL == au8ConfirmS) || !pstCtx->bStep2Done)
  {
    return false;
  }
  /* 常数时间比较 32B 服务端确认 MAC */
  for (uI = 0u; uI < AF_PAIR_SECRET_LEN; uI++)
  {
    u8Diff |= (uint8_t)(pstCtx->au8ExpectedS[uI] ^ au8ConfirmS[uI]);
  }
  return (0u == u8Diff);
}

void af_ipad_pair_free(io af_ipad_pair_ctx_st *pstCtx)
{
  if (NULL == pstCtx)
  {
    return;
  }
  mbedtls_ecjpake_free(&pstCtx->stJpake);
  mbedtls_ctr_drbg_free(&pstCtx->stDrbg);
  mbedtls_entropy_free(&pstCtx->stEntropy);
  mbedtls_platform_zeroize(pstCtx, sizeof(*pstCtx));
  free(pstCtx);
  return;
}
