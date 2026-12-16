/**
 ******************************************************************************
 * @file    crypto.h
 * @brief   DM 密码学基础原语（零第三方头泄露，全线程安全，无全局可变状态）。
 *          覆盖：OS CSPRNG、防 DSE 安全擦零、常时间比对、HKDF-SHA256、
 *               AES-256-GCM、ChaCha20-Poly1305 (RFC 8439)、Ed25519 (RFC 8032)、X25519 (RFC 7748)。
 ******************************************************************************
 */
#ifndef DM_CRYPTO_H
#define DM_CRYPTO_H

#include <dm/errno.h>
#include <dm/type.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define DM_CRYPTO_AUTH (DM_ERR_EXT_BASE - 0)     /* -101000：认证标签或数字签名校验失败 */
#define DM_CRYPTO_WEAK_KEY (DM_ERR_EXT_BASE - 1) /* -101001：低阶/全零弱密钥（X25519 拒收） */

#define DM_CRYPTO_AES256_KEY_LEN 32u
#define DM_CRYPTO_GCM_NONCE_LEN 12u
#define DM_CRYPTO_GCM_TAG_LEN 16u
#define DM_CRYPTO_CHACHAPOLY_KEY_LEN 32u   /* RFC 8439 256-bit 密钥长度 */
#define DM_CRYPTO_CHACHAPOLY_NONCE_LEN 12u /* RFC 8439 96-bit Nonce 长度 */
#define DM_CRYPTO_CHACHAPOLY_TAG_LEN 16u   /* RFC 8439 128-bit Poly1305 标签长度 */
#define DM_CRYPTO_ED25519_PRIV_LEN 64u     /* seed(32) || pub(32)，与 Go/RFC 8032 一致 */
#define DM_CRYPTO_ED25519_PUB_LEN 32u
#define DM_CRYPTO_ED25519_SIG_LEN 64u
#define DM_CRYPTO_X25519_KEY_LEN 32u
#define DM_CRYPTO_HKDF_MAX_OUT (255u * 32u) /* RFC 5869 SHA-256 输出上限 8160B */

/* RFC 5869 HKDF-SHA256 输入参数包（满足单函数 <= 5 参数规范） */
typedef struct dm_crypto_hkdf_opt
{
  const uint8 *pu8Ikm;  /* 输入密钥材料（必填） */
  size_t uIkmLen;       /* IKM 长度 */
  const uint8 *pu8Salt; /* 可选盐值（可 NULL） */
  size_t uSaltLen;      /* 盐长度（pu8Salt==NULL 时须为 0） */
  const uint8 *pu8Info; /* 可选上下文绑定串（可 NULL） */
  size_t uInfoLen;      /* info 长度（pu8Info==NULL 时须为 0） */
} dm_crypto_hkdf_opt_st;

/* AES-256-GCM 认证加解密输入参数包（满足单函数 <= 5 参数规范） */
typedef struct dm_crypto_gcm_opt
{
  const uint8 *pu8Key;   /* 32 字节密钥（必填） */
  const uint8 *pu8Nonce; /* 12 字节唯一 Nonce（必填） */
  const uint8 *pu8Aad;   /* 可选关联认证数据（可 NULL） */
  size_t uAadLen;        /* AAD 字节数 */
  const uint8 *pu8Input; /* 明文（seal）或密文（open）输入缓冲 */
  size_t uInputLen;      /* 输入字节数 */
} dm_crypto_gcm_opt_st;

/* ChaCha20-Poly1305 (RFC 8439) 认证加解密输入参数包（满足单函数 <= 5 参数规范） */
typedef struct dm_crypto_chachapoly_opt
{
  const uint8 *pu8Key;   /* 32 字节密钥（必填） */
  const uint8 *pu8Nonce; /* 12 字节唯一 Nonce（必填） */
  const uint8 *pu8Aad;   /* 可选关联认证数据（可 NULL） */
  size_t uAadLen;        /* AAD 字节数（pu8Aad==NULL 时须为 0） */
  const uint8 *pu8Input; /* 明文（encrypt）或密文（decrypt）输入缓冲 */
  size_t uInputLen;      /* 输入字节数（上限 2^38 - 64 字节） */
} dm_crypto_chachapoly_opt_st;

/* 从操作系统加密级随机数源读取 uLen 字节（绝不退化为弱随机） */
int dm_crypto_random(dm_out uint8 *pu8Out, dm_in size_t uLen);

/* 防编译器死存储消除（DSE）的安全内存擦零（pvBuf==NULL 或 uLen==0 安全返回） */
void dm_crypto_zero(dm_io void *pvBuf, dm_in size_t uLen);

/* 常时间字节比对（防时序侧信道；两指针非空且全字节相等返回 DM_TRUE） */
bool_t dm_crypto_const_eq(dm_in const void *pvA, dm_in const void *pvB, dm_in size_t uLen);

/* RFC 5869 HKDF-SHA256 密钥派生（uOutLen 范围 1..8160） */
int dm_crypto_hkdf_sha256(dm_in const dm_crypto_hkdf_opt_st *pstOpt, dm_out uint8 *pu8Out,
                          dm_in size_t uOutLen);

/* AES-256-GCM 认证加密（支持原地加密 pu8Input==pu8Cipher；调用方须保证同一 key 下 nonce 唯一） */
int dm_crypto_aes256_gcm_seal(dm_in const dm_crypto_gcm_opt_st *pstOpt, dm_out uint8 *pu8Cipher,
                              dm_out uint8 au8Tag[DM_CRYPTO_GCM_TAG_LEN]);

/* AES-256-GCM 认证解密（标签不符时先安全擦零 pu8Plain 再返 DM_CRYPTO_AUTH） */
int dm_crypto_aes256_gcm_open(dm_in const dm_crypto_gcm_opt_st *pstOpt,
                              dm_in const uint8 au8Tag[DM_CRYPTO_GCM_TAG_LEN],
                              dm_out uint8 *pu8Plain);

/* RFC 8439 ChaCha20-Poly1305 认证加密（支持原地加密 pu8Input==pu8Cipher；同 key 下 nonce 须唯一）
 */
int dm_crypto_chacha20_poly1305_encrypt(dm_in const dm_crypto_chachapoly_opt_st *pstOpt,
                                        dm_out uint8 *pu8Cipher,
                                        dm_out uint8 au8Tag[DM_CRYPTO_CHACHAPOLY_TAG_LEN]);

/* RFC 8439 ChaCha20-Poly1305 认证解密（标签不符时先安全擦零 pu8Plain 再返 DM_CRYPTO_AUTH） */
int dm_crypto_chacha20_poly1305_decrypt(dm_in const dm_crypto_chachapoly_opt_st *pstOpt,
                                        dm_in const uint8 au8Tag[DM_CRYPTO_CHACHAPOLY_TAG_LEN],
                                        dm_out uint8 *pu8Plain);

/* 生成 Ed25519 密钥对（RFC 8032 SHA-512；内部取 32B 真随机种子后立刻擦零栈种子） */
int dm_crypto_ed25519_keygen(dm_out uint8 au8Priv[DM_CRYPTO_ED25519_PRIV_LEN],
                             dm_out uint8 au8Pub[DM_CRYPTO_ED25519_PUB_LEN]);

/* 使用 64B Ed25519 私钥对消息签名，输出 64B 签名 */
int dm_crypto_ed25519_sign(dm_in const uint8 au8Priv[DM_CRYPTO_ED25519_PRIV_LEN],
                           dm_in const uint8 *pu8Msg, dm_in size_t uLen,
                           dm_out uint8 au8Sig[DM_CRYPTO_ED25519_SIG_LEN]);

/* 校验 Ed25519 签名（通过返 DM_OK，失败返 DM_CRYPTO_AUTH） */
int dm_crypto_ed25519_verify(dm_in const uint8 au8Pub[DM_CRYPTO_ED25519_PUB_LEN],
                             dm_in const uint8 *pu8Msg, dm_in size_t uLen,
                             dm_in const uint8 au8Sig[DM_CRYPTO_ED25519_SIG_LEN]);

/* 生成 X25519 临时或长期密钥对（RFC 7748） */
int dm_crypto_x25519_keygen(dm_out uint8 au8Priv[DM_CRYPTO_X25519_KEY_LEN],
                            dm_out uint8 au8Pub[DM_CRYPTO_X25519_KEY_LEN]);

/* 计算 X25519 ECDH 共享密钥（全零低阶输出立即擦零并返 DM_CRYPTO_WEAK_KEY） */
int dm_crypto_x25519_shared(dm_in const uint8 au8MyPriv[DM_CRYPTO_X25519_KEY_LEN],
                            dm_in const uint8 au8PeerPub[DM_CRYPTO_X25519_KEY_LEN],
                            dm_out uint8 au8Secret[DM_CRYPTO_X25519_KEY_LEN]);

#ifdef __cplusplus
}
#endif

#endif /* DM_CRYPTO_H */
