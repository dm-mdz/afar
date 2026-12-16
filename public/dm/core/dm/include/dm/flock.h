/**
 ******************************************************************************
 * @file    flock.h
 * @author  MDZ
 * @version 0.1.0
 * @brief   dm 跨平台进程文件锁公开契约（POSIX flock / Windows LockFileEx）。
 ******************************************************************************
 */
#ifndef DM_FLOCK_H
#define DM_FLOCK_H

#include <dm/errno.h>
#include <dm/type.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* 不透明文件锁句柄（内部由 DM SLUB 分配并持有底层 FD / HANDLE） */
typedef struct dm_flock_s dm_flock_t;

/* 文件锁模式 */
typedef enum
{
  DM_FLOCK_SHARED = 0,   /* 共享读锁（多读并发） */
  DM_FLOCK_EXCLUSIVE = 1 /* 排他写锁（读写互斥） */
} dm_flock_mode_et;

/**
 * @brief 打开或创建锁文件句柄（不立即加锁）。
 *        内部经 DM SLUB 分配不透明句柄；锁文件不存在时以 0600 权限创建。
 *        POSIX 强制 O_CLOEXEC、Windows 强制不继承句柄，防子进程意外持有锁。
 * @return DM_OK 成功；DM_INVALID 参数错；DM_ALLOC 内存不足；DM_NOT_FOUND/DM_PERM/DM_IO 失败。
 */
int dm_flock_open(dm_in const char *pcPath, dm_out dm_flock_t **ppLock);

/**
 * @brief 尝试非阻塞加锁。
 * @return DM_OK 获得锁；DM_BUSY 锁被其他进程占用；DM_INVALID/DM_IO 失败。
 */
int dm_flock_try_lock(dm_io dm_flock_t *pLock, dm_in dm_flock_mode_et eMode);

/**
 * @brief 带超时加锁（uTimeoutMs == 0 等价 try_lock；UINT32_MAX 为无限等待）。
 *        采用退避轮询（5ms -> 10ms -> 20ms 封顶），避免忙等且支持精确超时。
 * @return DM_OK 获得锁；DM_TIMEOUT 超时未获锁；DM_INVALID/DM_IO 失败。
 */
int dm_flock_lock(dm_io dm_flock_t *pLock, dm_in dm_flock_mode_et eMode, dm_in uint32 uTimeoutMs);

/**
 * @brief 向已持有排他锁的文件覆写诊断元数据（如 "pid 12345\n"），不释放锁。
 *        未持有排他锁时返回 DM_INVALID。
 */
int dm_flock_write_info(dm_io dm_flock_t *pLock, dm_in const char *pcInfo);

/**
 * @brief 显式释放当前持有的锁（幂等：未持锁返回 DM_OK）。
 */
int dm_flock_unlock(dm_io dm_flock_t *pLock);

/**
 * @brief 释放锁（若仍持有）、关闭底层 OS 文件描述符并释放句柄内存（允许 NULL）。
 *        绝不 unlink 锁文件本身，防止并发进程锁到不同 inode 引发双写撕裂。
 */
void dm_flock_close(dm_io dm_flock_t *pLock);

#ifdef __cplusplus
}
#endif

#endif /* DM_FLOCK_H */
