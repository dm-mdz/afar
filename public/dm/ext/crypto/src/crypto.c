/**
 ******************************************************************************
 * @file    crypto.c
 * @brief   DM 密码学基础原语实现（全线程安全、无全局可变状态、零 OS 宏泄露）。
 *          覆盖：CSPRNG、常时间比对、HKDF-SHA256 (mbedTLS 3.6.8)、
 *               AES-256-GCM (mbedTLS 3.6.8)、ChaCha20-Poly1305 (RFC 8439, mbedTLS 3.6.8)、
 *               Ed25519 (RFC 8032 SHA-512)、X25519 (RFC 7748)。
 ******************************************************************************
 */

#define DM_LOG_MOD "crypto"
#include <dm/crypto.h>
#include <dm.h>
#include <dm/mem.h>
#include <mbedtls/chachapoly.h>
#include <mbedtls/gcm.h>
#include <mbedtls/hkdf.h>
#include <mbedtls/md.h>
#include <monocypher-ed25519.h>
#include <monocypher.h>

#include <string.h> /* memset */

#define DM_MEM_TAG_CRYPTO DM_MEM_TAG_EXT_4             /* "ext.crypto" */
#define DM__GCM_MAX_BYTES 0x0000000FFFFFFFE0ull        /* (2^39 - 256) / 8 字节 */
#define DM__CHACHAPOLY_MAX_BYTES 0x0000003FFFFFFFC0ull /* (2^32 - 1) * 64 字节 */

extern int dm__rand_plat_bytes(dm_out uint8 *pu8Out, dm_in size_t uLen);

/* ============================ CSPRNG 与常时间比对 ============================ */

int dm_crypto_random(dm_out uint8 *pu8Out, dm_in size_t uLen)
{
  if ((NULL == pu8Out) && (uLen > 0u))
  {
    return DM_INVALID;
  }
  if (0u == uLen)
  {
    return DM_OK;
  }
  dm_mem_tag_name(DM_MEM_TAG_CRYPTO, "ext.crypto");
  return dm__rand_plat_bytes(pu8Out, uLen);
}

void dm_crypto_zero(dm_io void *pvBuf, dm_in size_t uLen)
{
  dm_mem_zeroize(pvBuf, uLen);
  return;
}

bool_t dm_crypto_const_eq(dm_in const void *pvA, dm_in const void *pvB, dm_in size_t uLen)
{
  const uint8 *pu8A = (const uint8 *)pvA;
  const uint8 *pu8B = (const uint8 *)pvB;
  volatile uint8 u8Diff = 0u;
  size_t uIdx = 0u;

  if ((NULL == pvA) || (NULL == pvB))
  {
    return DM_FALSE;
  }
  for (uIdx = 0u; uIdx < uLen; uIdx++)
  {
    u8Diff = (uint8)(u8Diff | (uint8)(pu8A[uIdx] ^ pu8B[uIdx]));
  }
  return (0u == u8Diff) ? DM_TRUE : DM_FALSE;
}

/* ============================ RFC 5869 HKDF-SHA256 (mbedTLS) ============================ */

int dm_crypto_hkdf_sha256(dm_in const dm_crypto_hkdf_opt_st *pstOpt, dm_out uint8 *pu8Out,
                          dm_in size_t uOutLen)
{
  static const uint8 s_au8Empty[1] = {0u};
  const mbedtls_md_info_t *pstMd = NULL;
  const uint8 *pu8Ikm = NULL;
  const uint8 *pu8Salt = NULL;
  const uint8 *pu8Info = NULL;
  int iRc = 0;

  if ((NULL == pstOpt) || (NULL == pu8Out))
  {
    return DM_INVALID;
  }
  if ((NULL == pstOpt->pu8Ikm) && (pstOpt->uIkmLen > 0u))
  {
    return DM_INVALID;
  }
  if ((NULL == pstOpt->pu8Salt) && (pstOpt->uSaltLen > 0u))
  {
    return DM_INVALID;
  }
  if ((NULL == pstOpt->pu8Info) && (pstOpt->uInfoLen > 0u))
  {
    return DM_INVALID;
  }
  if ((0u == uOutLen) || (uOutLen > (size_t)DM_CRYPTO_HKDF_MAX_OUT))
  {
    return DM_RANGE;
  }

  pstMd = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (NULL == pstMd)
  {
    return DM_FAILD;
  }
  pu8Ikm = (pstOpt->uIkmLen > 0u) ? pstOpt->pu8Ikm : s_au8Empty;
  pu8Salt = (pstOpt->uSaltLen > 0u) ? pstOpt->pu8Salt : NULL;
  pu8Info = (pstOpt->uInfoLen > 0u) ? pstOpt->pu8Info : NULL;

  iRc = mbedtls_hkdf(pstMd, pu8Salt, pstOpt->uSaltLen, pu8Ikm, pstOpt->uIkmLen, pu8Info,
                     pstOpt->uInfoLen, pu8Out, uOutLen);
  if (0 != iRc)
  {
    dm_crypto_zero(pu8Out, uOutLen);
    return (MBEDTLS_ERR_HKDF_BAD_INPUT_DATA == iRc) ? DM_INVALID : DM_FAILD;
  }
  return DM_OK;
}

/* ============================ NIST SP 800-38D AES-256-GCM (mbedTLS) ============================
 */

static dm_once_t g_stCryptoAesWarmupOnce = DM_ONCE_INIT;

static void dm__crypto_aes_warmup_once(void)
{
  static const uint8 s_au8ZeroKey[DM_CRYPTO_AES256_KEY_LEN] = {0u};
  mbedtls_gcm_context stWarmGcm;

  mbedtls_gcm_init(&stWarmGcm);
  (void)mbedtls_gcm_setkey(&stWarmGcm, MBEDTLS_CIPHER_ID_AES, s_au8ZeroKey,
                           DM_CRYPTO_AES256_KEY_LEN * 8u);
  mbedtls_gcm_free(&stWarmGcm);
  dm_crypto_zero(&stWarmGcm, sizeof(stWarmGcm));
  return;
}

static int dm__gcm_validate_opt(dm_in const dm_crypto_gcm_opt_st *pstOpt, dm_in const void *pvOut,
                                dm_in const void *pvTag)
{
  if ((NULL == pstOpt) || (NULL == pstOpt->pu8Key) || (NULL == pstOpt->pu8Nonce) || (NULL == pvTag))
  {
    return DM_INVALID;
  }
  if ((pstOpt->uAadLen > 0u) && (NULL == pstOpt->pu8Aad))
  {
    return DM_INVALID;
  }
  if ((pstOpt->uInputLen > 0u) && ((NULL == pstOpt->pu8Input) || (NULL == pvOut)))
  {
    return DM_INVALID;
  }
  if (((uint64)pstOpt->uInputLen > DM__GCM_MAX_BYTES) ||
      ((uint64)pstOpt->uAadLen > 0x1FFFFFFFFFFFFFFFull))
  {
    return DM_RANGE;
  }
  return DM_OK;
}

int dm_crypto_aes256_gcm_seal(dm_in const dm_crypto_gcm_opt_st *pstOpt, dm_out uint8 *pu8Cipher,
                              dm_out uint8 au8Tag[DM_CRYPTO_GCM_TAG_LEN])
{
  static const uint8 s_au8DummyIn[1] = {0u};
  uint8 au8DummyOut[1] = {0u};
  mbedtls_gcm_context stGcm;
  const uint8 *pu8In = NULL;
  const uint8 *pu8Aad = NULL;
  uint8 *pu8Out = NULL;
  int iRc = dm__gcm_validate_opt(pstOpt, pu8Cipher, au8Tag);
  int iMbRc = 0;

  if (DM_OK != iRc)
  {
    return iRc;
  }
  pu8In = (pstOpt->uInputLen > 0u) ? pstOpt->pu8Input : s_au8DummyIn;
  pu8Aad = (pstOpt->uAadLen > 0u) ? pstOpt->pu8Aad : NULL;
  pu8Out = (pstOpt->uInputLen > 0u) ? pu8Cipher : au8DummyOut;

  dm_once(&g_stCryptoAesWarmupOnce, dm__crypto_aes_warmup_once);
  mbedtls_gcm_init(&stGcm);
  iMbRc = mbedtls_gcm_setkey(&stGcm, MBEDTLS_CIPHER_ID_AES, pstOpt->pu8Key,
                             DM_CRYPTO_AES256_KEY_LEN * 8u);
  if (0 == iMbRc)
  {
    iMbRc = mbedtls_gcm_crypt_and_tag(
        &stGcm, MBEDTLS_GCM_ENCRYPT, pstOpt->uInputLen, pstOpt->pu8Nonce, DM_CRYPTO_GCM_NONCE_LEN,
        pu8Aad, pstOpt->uAadLen, pu8In, pu8Out, DM_CRYPTO_GCM_TAG_LEN, au8Tag);
  }
  mbedtls_gcm_free(&stGcm);
  dm_crypto_zero(&stGcm, sizeof(stGcm));
  if (0 != iMbRc)
  {
    if (pstOpt->uInputLen > 0u)
    {
      dm_crypto_zero(pu8Cipher, pstOpt->uInputLen);
    }
    dm_crypto_zero(au8Tag, DM_CRYPTO_GCM_TAG_LEN);
    return (MBEDTLS_ERR_GCM_BAD_INPUT == iMbRc) ? DM_INVALID : DM_FAILD;
  }
  return DM_OK;
}

int dm_crypto_aes256_gcm_open(dm_in const dm_crypto_gcm_opt_st *pstOpt,
                              dm_in const uint8 au8Tag[DM_CRYPTO_GCM_TAG_LEN],
                              dm_out uint8 *pu8Plain)
{
  static const uint8 s_au8DummyIn[1] = {0u};
  uint8 au8DummyOut[1] = {0u};
  mbedtls_gcm_context stGcm;
  const uint8 *pu8In = NULL;
  const uint8 *pu8Aad = NULL;
  uint8 *pu8Out = NULL;
  int iRc = dm__gcm_validate_opt(pstOpt, pu8Plain, au8Tag);
  int iMbRc = 0;

  if (DM_OK != iRc)
  {
    return iRc;
  }
  pu8In = (pstOpt->uInputLen > 0u) ? pstOpt->pu8Input : s_au8DummyIn;
  pu8Aad = (pstOpt->uAadLen > 0u) ? pstOpt->pu8Aad : NULL;
  pu8Out = (pstOpt->uInputLen > 0u) ? pu8Plain : au8DummyOut;

  dm_once(&g_stCryptoAesWarmupOnce, dm__crypto_aes_warmup_once);
  mbedtls_gcm_init(&stGcm);
  iMbRc = mbedtls_gcm_setkey(&stGcm, MBEDTLS_CIPHER_ID_AES, pstOpt->pu8Key,
                             DM_CRYPTO_AES256_KEY_LEN * 8u);
  if (0 == iMbRc)
  {
    iMbRc = mbedtls_gcm_auth_decrypt(&stGcm, pstOpt->uInputLen, pstOpt->pu8Nonce,
                                     DM_CRYPTO_GCM_NONCE_LEN, pu8Aad, pstOpt->uAadLen, au8Tag,
                                     DM_CRYPTO_GCM_TAG_LEN, pu8In, pu8Out);
  }
  mbedtls_gcm_free(&stGcm);
  dm_crypto_zero(&stGcm, sizeof(stGcm));
  if (0 != iMbRc)
  {
    if (pstOpt->uInputLen > 0u)
    {
      dm_crypto_zero(pu8Plain, pstOpt->uInputLen);
    }
    if (MBEDTLS_ERR_GCM_AUTH_FAILED == iMbRc)
    {
      return DM_CRYPTO_AUTH;
    }
    return (MBEDTLS_ERR_GCM_BAD_INPUT == iMbRc) ? DM_INVALID : DM_FAILD;
  }
  return DM_OK;
}

/* ============================ RFC 8439 ChaCha20-Poly1305 (mbedTLS) ============================ */

static int dm__chachapoly_validate_opt(dm_in const dm_crypto_chachapoly_opt_st *pstOpt,
                                       dm_in const void *pvOut, dm_in const void *pvTag)
{
  if ((NULL == pstOpt) || (NULL == pstOpt->pu8Key) || (NULL == pstOpt->pu8Nonce) || (NULL == pvTag))
  {
    return DM_INVALID;
  }
  if ((pstOpt->uAadLen > 0u) && (NULL == pstOpt->pu8Aad))
  {
    return DM_INVALID;
  }
  if ((pstOpt->uInputLen > 0u) && ((NULL == pstOpt->pu8Input) || (NULL == pvOut)))
  {
    return DM_INVALID;
  }
  if ((uint64)pstOpt->uInputLen > DM__CHACHAPOLY_MAX_BYTES)
  {
    return DM_RANGE;
  }
  return DM_OK;
}

int dm_crypto_chacha20_poly1305_encrypt(dm_in const dm_crypto_chachapoly_opt_st *pstOpt,
                                        dm_out uint8 *pu8Cipher,
                                        dm_out uint8 au8Tag[DM_CRYPTO_CHACHAPOLY_TAG_LEN])
{
  static const uint8 s_au8DummyIn[1] = {0u};
  uint8 au8DummyOut[1] = {0u};
  mbedtls_chachapoly_context stCp;
  const uint8 *pu8In = NULL;
  const uint8 *pu8Aad = NULL;
  uint8 *pu8Out = NULL;
  int iRc = dm__chachapoly_validate_opt(pstOpt, pu8Cipher, au8Tag);
  int iMbRc = 0;

  if (DM_OK != iRc)
  {
    return iRc;
  }
  pu8In = (pstOpt->uInputLen > 0u) ? pstOpt->pu8Input : s_au8DummyIn;
  pu8Aad = (pstOpt->uAadLen > 0u) ? pstOpt->pu8Aad : s_au8DummyIn;
  pu8Out = (pstOpt->uInputLen > 0u) ? pu8Cipher : au8DummyOut;

  mbedtls_chachapoly_init(&stCp);
  iMbRc = mbedtls_chachapoly_setkey(&stCp, pstOpt->pu8Key);
  if (0 == iMbRc)
  {
    iMbRc = mbedtls_chachapoly_encrypt_and_tag(&stCp, pstOpt->uInputLen, pstOpt->pu8Nonce, pu8Aad,
                                               pstOpt->uAadLen, pu8In, pu8Out, au8Tag);
  }
  mbedtls_chachapoly_free(&stCp);
  dm_crypto_zero(&stCp, sizeof(stCp));
  if (0 != iMbRc)
  {
    if (pstOpt->uInputLen > 0u)
    {
      dm_crypto_zero(pu8Cipher, pstOpt->uInputLen);
    }
    dm_crypto_zero(au8Tag, DM_CRYPTO_CHACHAPOLY_TAG_LEN);
    return (MBEDTLS_ERR_CHACHAPOLY_BAD_STATE == iMbRc) ? DM_INVALID : DM_FAILD;
  }
  return DM_OK;
}

int dm_crypto_chacha20_poly1305_decrypt(dm_in const dm_crypto_chachapoly_opt_st *pstOpt,
                                        dm_in const uint8 au8Tag[DM_CRYPTO_CHACHAPOLY_TAG_LEN],
                                        dm_out uint8 *pu8Plain)
{
  static const uint8 s_au8DummyIn[1] = {0u};
  uint8 au8DummyOut[1] = {0u};
  mbedtls_chachapoly_context stCp;
  const uint8 *pu8In = NULL;
  const uint8 *pu8Aad = NULL;
  uint8 *pu8Out = NULL;
  int iRc = dm__chachapoly_validate_opt(pstOpt, pu8Plain, au8Tag);
  int iMbRc = 0;

  if (DM_OK != iRc)
  {
    return iRc;
  }
  pu8In = (pstOpt->uInputLen > 0u) ? pstOpt->pu8Input : s_au8DummyIn;
  pu8Aad = (pstOpt->uAadLen > 0u) ? pstOpt->pu8Aad : s_au8DummyIn;
  pu8Out = (pstOpt->uInputLen > 0u) ? pu8Plain : au8DummyOut;

  mbedtls_chachapoly_init(&stCp);
  iMbRc = mbedtls_chachapoly_setkey(&stCp, pstOpt->pu8Key);
  if (0 == iMbRc)
  {
    iMbRc = mbedtls_chachapoly_auth_decrypt(&stCp, pstOpt->uInputLen, pstOpt->pu8Nonce, pu8Aad,
                                            pstOpt->uAadLen, au8Tag, pu8In, pu8Out);
  }
  mbedtls_chachapoly_free(&stCp);
  dm_crypto_zero(&stCp, sizeof(stCp));
  if (0 != iMbRc)
  {
    if (pstOpt->uInputLen > 0u)
    {
      dm_crypto_zero(pu8Plain, pstOpt->uInputLen);
    }
    if (MBEDTLS_ERR_CHACHAPOLY_AUTH_FAILED == iMbRc)
    {
      return DM_CRYPTO_AUTH;
    }
    return (MBEDTLS_ERR_CHACHAPOLY_BAD_STATE == iMbRc) ? DM_INVALID : DM_FAILD;
  }
  return DM_OK;
}

/* ============================ Ed25519 (RFC 8032 SHA-512) ============================ */

int dm_crypto_ed25519_keygen(dm_out uint8 au8Priv[DM_CRYPTO_ED25519_PRIV_LEN],
                             dm_out uint8 au8Pub[DM_CRYPTO_ED25519_PUB_LEN])
{
  uint8 au8Seed[32];
  int iRc = DM_OK;

  if ((NULL == au8Priv) || (NULL == au8Pub))
  {
    return DM_INVALID;
  }
  iRc = dm_crypto_random(au8Seed, sizeof(au8Seed));
  if (DM_OK != iRc)
  {
    dm_crypto_zero(au8Seed, sizeof(au8Seed));
    return iRc;
  }
  crypto_ed25519_key_pair(au8Priv, au8Pub, au8Seed);
  dm_crypto_zero(au8Seed, sizeof(au8Seed));
  return DM_OK;
}

int dm_crypto_ed25519_sign(dm_in const uint8 au8Priv[DM_CRYPTO_ED25519_PRIV_LEN],
                           dm_in const uint8 *pu8Msg, dm_in size_t uLen,
                           dm_out uint8 au8Sig[DM_CRYPTO_ED25519_SIG_LEN])
{
  if ((NULL == au8Priv) || (NULL == au8Sig) || ((uLen > 0u) && (NULL == pu8Msg)))
  {
    return DM_INVALID;
  }
  crypto_ed25519_sign(au8Sig, au8Priv, pu8Msg, uLen);
  return DM_OK;
}

int dm_crypto_ed25519_verify(dm_in const uint8 au8Pub[DM_CRYPTO_ED25519_PUB_LEN],
                             dm_in const uint8 *pu8Msg, dm_in size_t uLen,
                             dm_in const uint8 au8Sig[DM_CRYPTO_ED25519_SIG_LEN])
{
  int iCheck = -1;

  if ((NULL == au8Pub) || (NULL == au8Sig) || ((uLen > 0u) && (NULL == pu8Msg)))
  {
    return DM_INVALID;
  }
  iCheck = crypto_ed25519_check(au8Sig, au8Pub, pu8Msg, uLen);
  return (0 == iCheck) ? DM_OK : DM_CRYPTO_AUTH;
}

/* ============================ X25519 (RFC 7748) ============================ */

int dm_crypto_x25519_keygen(dm_out uint8 au8Priv[DM_CRYPTO_X25519_KEY_LEN],
                            dm_out uint8 au8Pub[DM_CRYPTO_X25519_KEY_LEN])
{
  int iRc = DM_OK;

  if ((NULL == au8Priv) || (NULL == au8Pub))
  {
    return DM_INVALID;
  }
  iRc = dm_crypto_random(au8Priv, DM_CRYPTO_X25519_KEY_LEN);
  if (DM_OK != iRc)
  {
    return iRc;
  }
  crypto_x25519_public_key(au8Pub, au8Priv);
  return DM_OK;
}

int dm_crypto_x25519_shared(dm_in const uint8 au8MyPriv[DM_CRYPTO_X25519_KEY_LEN],
                            dm_in const uint8 au8PeerPub[DM_CRYPTO_X25519_KEY_LEN],
                            dm_out uint8 au8Secret[DM_CRYPTO_X25519_KEY_LEN])
{
  volatile uint8 u8Or = 0u;
  size_t uIdx = 0u;

  if ((NULL == au8MyPriv) || (NULL == au8PeerPub) || (NULL == au8Secret))
  {
    return DM_INVALID;
  }
  crypto_x25519(au8Secret, au8MyPriv, au8PeerPub);
  for (uIdx = 0u; uIdx < DM_CRYPTO_X25519_KEY_LEN; uIdx++)
  {
    u8Or = (uint8)(u8Or | au8Secret[uIdx]);
  }
  if (0u == u8Or)
  {
    dm_crypto_zero(au8Secret, DM_CRYPTO_X25519_KEY_LEN);
    return DM_CRYPTO_WEAK_KEY;
  }
  return DM_OK;
}
