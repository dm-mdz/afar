/**
 ******************************************************************************
 * @file    fs_util.h
 * @author  MDZ
 * @version 0.1.0
 * @brief   dm 跨平台文件系统高层安全原语（mkdir_p / rm_rf / read_file / write_atomic /
 * append_line）。
 ******************************************************************************
 */
#ifndef DM_FS_UTIL_H
#define DM_FS_UTIL_H

#include <dm/errno.h>
#include <dm/type.h>

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 递归创建目录（类似 mkdir -p）；目录已存在返回 DM_OK；
 *        目标路径已存在且为普通文件时返回 DM_EXISTS。
 *        Windows 下当 iMode 为私有权限（iMode > 0 且 (iMode & 0077) == 0，如 0700）时，
 *        自动对新建中间目录与末级目标目录施加当前用户 owner-only 受保护 DACL（不改已有父目录）。
 * @return DM_OK 成功；DM_INVALID/DM_EXISTS/DM_PERM/DM_OVERFLOW/DM_IO 失败。
 */
int dm_fs_mkdir_p(dm_in const char *pcDir, dm_in int iMode);

/**
 * @brief 安全递归删除目录或文件（类似 rm -rf）：
 *        1. 路径不存在返回 DM_OK（幂等）；
 *        2. 严禁删除 NULL、""、"."、".."、"/"、"\\" 或盘符根（如 "C:\\" / "C:/"），返回
 * DM_INVALID；
 *        3. 遇符号链接（lstat）仅删除链接本身，绝不递归穿透进入外部目录。
 * @return DM_OK 成功；DM_INVALID/DM_RANGE/DM_PERM/DM_IO 失败。
 */
int dm_fs_rm_rf(dm_in const char *pcPath);

/**
 * @brief 一次性读取整文件到 DM 分配器分配的 NUL 结尾缓冲区（多分配 1 字节放 '\0'）。
 *        uMaxBytes == 0 使用默认上限 64 MiB；超限返回 DM_RANGE 且 *ppData 置 NULL。
 *        调用方须使用 dm_free(*ppData) 释放。
 * @return DM_OK 成功；DM_INVALID/DM_NOT_FOUND/DM_RANGE/DM_ALLOC/DM_PERM/DM_IO 失败。
 */
int dm_fs_read_file(dm_in const char *pcPath, dm_in size_t uMaxBytes, dm_out char **ppData,
                    dm_out size_t *puLen);

/**
 * @brief 原子写替换文件（同目录临时文件 -> 写满 -> fsync -> chmod -> 原子 rename 覆盖）：
 *        1. 临时文件名含 pid + dm_random 随机数，防并发撞名；
 *        2. POSIX 按 iMode 设置权限（0 走默认 0644）；Windows 下私有模式（如 0600）在写入正文前
 *           立即施加当前用户 owner-only 受保护 DACL，全程 0 暴露窗口；
 *        3. 任一步失败必 unlink 清理临时文件，保证原文件完好无损。
 * @return DM_OK 成功；DM_INVALID/DM_OVERFLOW/DM_PERM/DM_IO 失败。
 */
int dm_fs_write_atomic(dm_in const char *pcPath, dm_in const void *pData, dm_in size_t uLen,
                       dm_in int iMode);

/**
 * @brief 只追加写一行记录并 fsync（专供 .jsonl 等行日志）：
 *        1. 文件非空且末尾非 '\n'（断电半行残留）时自动先补 '\n' 再写本行；
 *        2. pcLine 内部严禁包含 '\n' 或 '\r'（返回 DM_INVALID，防行注入），自动在末尾补 '\n'；
 *        3. 建议调用方外部持 dm_flock_t 排他锁以防多进程交错。
 * @return DM_OK 成功；DM_INVALID/DM_PERM/DM_IO 失败。
 */
int dm_fs_append_line(dm_in const char *pcPath, dm_in const char *pcLine, dm_in size_t uLen);

#ifdef __cplusplus
}
#endif

#endif /* DM_FS_UTIL_H */
