/**
 ******************************************************************************
 * @file    sha256.h
 * @author  MDZ
 * @version 0.1.0
 * @brief   dm 零依赖 RFC 6234 SHA-256 摘要公开契约（纯 C11，无第三方加密库依赖）。
 ******************************************************************************
 */
#ifndef DM_SHA256_H
#define DM_SHA256_H

#include <dm/errno.h>
#include <dm/type.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define DM_SHA256_DIGEST_SIZE 32u /* 原始摘要字节数 */
#define DM_SHA256_HEX_SIZE 65u    /* 64 位小写十六进制 + '\0' */

/* 纯栈上下文（零堆分配，无任何 OS / 第三方类型泄露） */
typedef struct dm_sha256_ctx
{
  uint32 auState[8];  /* 256-bit 哈希状态字 */
  uint64 uTotalBytes; /* 累计已处理字节数（支持至 2^61 - 1 字节） */
  uint8 auBuf[64];    /* 64 字节分块尾缓冲 */
  uint32 uBufLen;     /* auBuf 当前有效字节数（0..63） */
} dm_sha256_ctx_st;

/* 兼容别名（与 dm_sha256_ctx_st 完全同类型） */
typedef struct dm_sha256_ctx dm_sha256_ctx_t;

/**
 * @brief 初始化 SHA-256 流式计算上下文（允许重复复用）。
 */
void dm_sha256_init(dm_out dm_sha256_ctx_t *pCtx);

/**
 * @brief 向流式上下文追加任意长度输入数据（uLen == 0 且 pData == NULL 合法）。
 * @return DM_OK 成功；DM_INVALID 参数非法；DM_OVERFLOW 长度溢出。
 */
int dm_sha256_update(dm_io dm_sha256_ctx_t *pCtx, dm_in const void *pData, dm_in size_t uLen);

/**
 * @brief 输出 32 字节摘要并用 volatile 立即擦零 pCtx 内部状态（防敏感明文残留）。
 * @return DM_OK 成功；DM_INVALID 参数非法。
 */
int dm_sha256_final(dm_io dm_sha256_ctx_t *pCtx, dm_out uint8 auDigest[DM_SHA256_DIGEST_SIZE]);

/**
 * @brief 一次性计算内存缓冲区 SHA-256 摘要（NULL + 0 合法返回空串标准摘要）。
 * @return DM_OK 成功；DM_INVALID 参数非法。
 */
int dm_sha256_buf(dm_in const void *pData, dm_in size_t uLen,
                  dm_out uint8 auDigest[DM_SHA256_DIGEST_SIZE]);

/**
 * @brief 流式分块（16 KB 栈缓冲）计算文件完整 SHA-256，支持大文件零堆分配。
 * @return DM_OK 成功；DM_INVALID 路径非法；DM_NOT_FOUND 不存在；DM_PERM/DM_IO 读取失败。
 */
int dm_sha256_file(dm_in const char *pcPath, dm_out uint8 auDigest[DM_SHA256_DIGEST_SIZE]);

/**
 * @brief 将 32 字节摘要转为 64 位小写十六进制字符串（要求 uHexCap >= DM_SHA256_HEX_SIZE）。
 * @return DM_OK 成功；DM_INVALID 参数非法；DM_OVERFLOW 缓冲区不足。
 */
int dm_sha256_to_hex(dm_in const uint8 auDigest[DM_SHA256_DIGEST_SIZE], dm_out char *pcHex,
                     dm_in size_t uHexCap);

#ifdef __cplusplus
}
#endif

#endif /* DM_SHA256_H */
