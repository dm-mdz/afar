/**
 ******************************************************************************
 * @file    sha256.c
 * @author  MDZ
 * @version 0.1.0
 * @brief   dm 零依赖 RFC 6234 SHA-256 摘要实现（纯 C11，零 mbedTLS 依赖，16KB 流式文件计算）。
 ******************************************************************************
 */

#include <dm/sha256.h>
#include <dm.h>
#include <dm/mem.h>

#include <fcntl.h>
#include <string.h>

#define DM__SHA256_BLOCK_SIZE 64u
#define DM__SHA256_FILE_CHUNK 16384u
#define DM__SHA256_MAX_BYTES 0x1FFFFFFFFFFFFFFFull /* 2^61 - 1 字节，保证 bit 计数不溢出 64 位 */

/* RFC 6234 64 轮标准常量（前 64 个素数立方根的小数部分前 32 位） */
static const uint32 g_au32Sha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
    0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
    0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
    0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
    0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
    0xc67178f2u,
};

static inline uint32 dm__sha256_rotr(dm_in uint32 u32Val, dm_in uint32 u32Bits)
{
  return (u32Val >> u32Bits) | (u32Val << (32u - u32Bits));
}

static inline uint32 dm__sha256_be32_read(dm_in const uint8 *pu8Src)
{
  return ((uint32)pu8Src[0] << 24u) | ((uint32)pu8Src[1] << 16u) | ((uint32)pu8Src[2] << 8u) |
         (uint32)pu8Src[3];
}

static inline void dm__sha256_be32_write(dm_out uint8 *pu8Dst, dm_in uint32 u32Val)
{
  pu8Dst[0] = (uint8)((u32Val >> 24u) & 0xFFu);
  pu8Dst[1] = (uint8)((u32Val >> 16u) & 0xFFu);
  pu8Dst[2] = (uint8)((u32Val >> 8u) & 0xFFu);
  pu8Dst[3] = (uint8)(u32Val & 0xFFu);
  return;
}

static void dm__sha256_transform(dm_io uint32 auState[8],
                                 dm_in const uint8 auBlock[DM__SHA256_BLOCK_SIZE])
{
  uint32 auW[64];
  uint32 uA = auState[0];
  uint32 uB = auState[1];
  uint32 uC = auState[2];
  uint32 uD = auState[3];
  uint32 uE = auState[4];
  uint32 uF = auState[5];
  uint32 uG = auState[6];
  uint32 uH = auState[7];
  uint32 uIdx = 0u;

  for (uIdx = 0u; uIdx < 16u; uIdx++)
  {
    auW[uIdx] = dm__sha256_be32_read(auBlock + ((size_t)uIdx * 4u));
  }
  for (uIdx = 16u; uIdx < 64u; uIdx++)
  {
    uint32 uS0 = dm__sha256_rotr(auW[uIdx - 15u], 7u) ^ dm__sha256_rotr(auW[uIdx - 15u], 18u) ^
                 (auW[uIdx - 15u] >> 3u);
    uint32 uS1 = dm__sha256_rotr(auW[uIdx - 2u], 17u) ^ dm__sha256_rotr(auW[uIdx - 2u], 19u) ^
                 (auW[uIdx - 2u] >> 10u);
    auW[uIdx] = auW[uIdx - 16u] + uS0 + auW[uIdx - 7u] + uS1;
  }

  for (uIdx = 0u; uIdx < 64u; uIdx++)
  {
    uint32 uSig1 = dm__sha256_rotr(uE, 6u) ^ dm__sha256_rotr(uE, 11u) ^ dm__sha256_rotr(uE, 25u);
    uint32 uCh = (uE & uF) ^ ((~uE) & uG);
    uint32 uT1 = uH + uSig1 + uCh + g_au32Sha256K[uIdx] + auW[uIdx];
    uint32 uSig0 = dm__sha256_rotr(uA, 2u) ^ dm__sha256_rotr(uA, 13u) ^ dm__sha256_rotr(uA, 22u);
    uint32 uMaj = (uA & uB) ^ (uA & uC) ^ (uB & uC);
    uint32 uT2 = uSig0 + uMaj;

    uH = uG;
    uG = uF;
    uF = uE;
    uE = uD + uT1;
    uD = uC;
    uC = uB;
    uB = uA;
    uA = uT1 + uT2;
  }

  auState[0] += uA;
  auState[1] += uB;
  auState[2] += uC;
  auState[3] += uD;
  auState[4] += uE;
  auState[5] += uF;
  auState[6] += uG;
  auState[7] += uH;

  dm_mem_zeroize(auW, sizeof(auW));
  return;
}

static int dm__sha256_map_fs_err(dm_in int iFsRc)
{
  if ((DM_ENOENT == iFsRc) || (DM_ENOTDIR == iFsRc))
  {
    return DM_NOT_FOUND;
  }
  if ((DM_EACCES == iFsRc) || (DM_EPERM == iFsRc))
  {
    return DM_PERM;
  }
  if (DM_ENAMETOOLONG == iFsRc)
  {
    return DM_OVERFLOW;
  }
  return DM_IO;
}

void dm_sha256_init(dm_out dm_sha256_ctx_t *pCtx)
{
  if (NULL == pCtx)
  {
    return;
  }
  pCtx->auState[0] = 0x6a09e667u;
  pCtx->auState[1] = 0xbb67ae85u;
  pCtx->auState[2] = 0x3c6ef372u;
  pCtx->auState[3] = 0xa54ff53au;
  pCtx->auState[4] = 0x510e527fu;
  pCtx->auState[5] = 0x9b05688cu;
  pCtx->auState[6] = 0x1f83d9abu;
  pCtx->auState[7] = 0x5be0cd19u;
  pCtx->uTotalBytes = 0u;
  pCtx->uBufLen = 0u;
  memset(pCtx->auBuf, 0, sizeof(pCtx->auBuf));
  return;
}

int dm_sha256_update(dm_io dm_sha256_ctx_t *pCtx, dm_in const void *pData, dm_in size_t uLen)
{
  const uint8 *pu8Cur = (const uint8 *)pData;
  size_t uRem = uLen;

  if (NULL == pCtx)
  {
    return DM_INVALID;
  }
  if (0u == uLen)
  {
    return DM_OK;
  }
  if (NULL == pData)
  {
    return DM_INVALID;
  }
  if ((uint64)uLen > (DM__SHA256_MAX_BYTES - pCtx->uTotalBytes))
  {
    return DM_OVERFLOW;
  }
  pCtx->uTotalBytes += (uint64)uLen;

  if (pCtx->uBufLen > 0u)
  {
    size_t uNeed = DM__SHA256_BLOCK_SIZE - pCtx->uBufLen;
    size_t uTake = (uRem < uNeed) ? uRem : uNeed;
    memcpy(pCtx->auBuf + pCtx->uBufLen, pu8Cur, uTake);
    pCtx->uBufLen += (uint32)uTake;
    pu8Cur += uTake;
    uRem -= uTake;
    if (DM__SHA256_BLOCK_SIZE == pCtx->uBufLen)
    {
      dm__sha256_transform(pCtx->auState, pCtx->auBuf);
      pCtx->uBufLen = 0u;
    }
  }

  while (uRem >= DM__SHA256_BLOCK_SIZE)
  {
    dm__sha256_transform(pCtx->auState, pu8Cur);
    pu8Cur += DM__SHA256_BLOCK_SIZE;
    uRem -= DM__SHA256_BLOCK_SIZE;
  }

  if (uRem > 0u)
  {
    memcpy(pCtx->auBuf, pu8Cur, uRem);
    pCtx->uBufLen = (uint32)uRem;
  }
  return DM_OK;
}

int dm_sha256_final(dm_io dm_sha256_ctx_t *pCtx, dm_out uint8 auDigest[DM_SHA256_DIGEST_SIZE])
{
  uint64 u64Bits = 0u;
  uint32 uIdx = 0u;

  if ((NULL == pCtx) || (NULL == auDigest))
  {
    return DM_INVALID;
  }

  u64Bits = pCtx->uTotalBytes * 8ull;
  pCtx->auBuf[pCtx->uBufLen++] = 0x80u;

  if (pCtx->uBufLen > 56u)
  {
    memset(pCtx->auBuf + pCtx->uBufLen, 0, DM__SHA256_BLOCK_SIZE - pCtx->uBufLen);
    dm__sha256_transform(pCtx->auState, pCtx->auBuf);
    pCtx->uBufLen = 0u;
  }
  memset(pCtx->auBuf + pCtx->uBufLen, 0, 56u - pCtx->uBufLen);

  dm__sha256_be32_write(pCtx->auBuf + 56u, (uint32)(u64Bits >> 32u));
  dm__sha256_be32_write(pCtx->auBuf + 60u, (uint32)(u64Bits & 0xFFFFFFFFu));
  dm__sha256_transform(pCtx->auState, pCtx->auBuf);

  for (uIdx = 0u; uIdx < 8u; uIdx++)
  {
    dm__sha256_be32_write(auDigest + ((size_t)uIdx * 4u), pCtx->auState[uIdx]);
  }

  dm_mem_zeroize(pCtx, sizeof(*pCtx));
  return DM_OK;
}

int dm_sha256_buf(dm_in const void *pData, dm_in size_t uLen,
                  dm_out uint8 auDigest[DM_SHA256_DIGEST_SIZE])
{
  dm_sha256_ctx_st stCtx;
  int iRc = DM_OK;

  if ((NULL == auDigest) || ((NULL == pData) && (uLen > 0u)))
  {
    return DM_INVALID;
  }
  dm_sha256_init(&stCtx);
  iRc = dm_sha256_update(&stCtx, pData, uLen);
  if (DM_OK != iRc)
  {
    dm_mem_zeroize(&stCtx, sizeof(stCtx));
    return iRc;
  }
  return dm_sha256_final(&stCtx, auDigest);
}

int dm_sha256_file(dm_in const char *pcPath, dm_out uint8 auDigest[DM_SHA256_DIGEST_SIZE])
{
  uint8 au8Chunk[DM__SHA256_FILE_CHUNK];
  dm_sha256_ctx_st stCtx;
  dm_fs_st stReq;
  dm_file iFd = -1;
  int iRc = DM_OK;
  int iOpenRc = 0;

  if ((NULL == pcPath) || ('\0' == pcPath[0]) || (NULL == auDigest))
  {
    return DM_INVALID;
  }

  memset(&stReq, 0, sizeof(stReq));
  iOpenRc = dm_fs_open(NULL, &stReq, pcPath, O_RDONLY, 0, NULL);
  dm_fs_req_cleanup(&stReq);
  if (iOpenRc < 0)
  {
    return dm__sha256_map_fs_err(iOpenRc);
  }
  iFd = (dm_file)iOpenRc;

  dm_sha256_init(&stCtx);
  for (;;)
  {
    dm_buf_st stBuf = dm_buf_init((char *)au8Chunk, (unsigned int)sizeof(au8Chunk));
    int iReadRc = 0;

    memset(&stReq, 0, sizeof(stReq));
    iReadRc = dm_fs_read(NULL, &stReq, iFd, &stBuf, 1u, -1, NULL);
    dm_fs_req_cleanup(&stReq);
    if (iReadRc < 0)
    {
      iRc = dm__sha256_map_fs_err(iReadRc);
      break;
    }
    if (0 == iReadRc)
    {
      iRc = dm_sha256_final(&stCtx, auDigest);
      break;
    }
    iRc = dm_sha256_update(&stCtx, au8Chunk, (size_t)iReadRc);
    if (DM_OK != iRc)
    {
      break;
    }
  }

  memset(&stReq, 0, sizeof(stReq));
  (void)dm_fs_close(NULL, &stReq, iFd, NULL);
  dm_fs_req_cleanup(&stReq);

  if (DM_OK != iRc)
  {
    dm_mem_zeroize(&stCtx, sizeof(stCtx));
  }
  dm_mem_zeroize(au8Chunk, sizeof(au8Chunk));
  return iRc;
}

int dm_sha256_to_hex(dm_in const uint8 auDigest[DM_SHA256_DIGEST_SIZE], dm_out char *pcHex,
                     dm_in size_t uHexCap)
{
  static const char s_acHex[] = "0123456789abcdef";
  size_t uIdx = 0u;

  if ((NULL == auDigest) || (NULL == pcHex))
  {
    return DM_INVALID;
  }
  if (uHexCap < DM_SHA256_HEX_SIZE)
  {
    return DM_OVERFLOW;
  }
  for (uIdx = 0u; uIdx < (size_t)DM_SHA256_DIGEST_SIZE; uIdx++)
  {
    uint32 u32Byte = (uint32)auDigest[uIdx];
    pcHex[uIdx * 2u] = s_acHex[(u32Byte >> 4u) & 0x0Fu];
    pcHex[(uIdx * 2u) + 1u] = s_acHex[u32Byte & 0x0Fu];
  }
  pcHex[(size_t)DM_SHA256_DIGEST_SIZE * 2u] = '\0';
  return DM_OK;
}
