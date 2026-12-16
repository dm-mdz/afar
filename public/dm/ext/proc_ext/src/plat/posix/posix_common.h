/**
 ******************************************************************************
 * @file    posix_common.h
 * @brief   proc_ext POSIX 平台层（proc_plat.c / pty_plat.c）共用内部辅助声明。
 ******************************************************************************
 */
#ifndef DM_PROC_EXT_POSIX_COMMON_H
#define DM_PROC_EXT_POSIX_COMMON_H

#include "../../proc_ext_internal.h"
#include <dm.h>
#include <dm/mem.h>

#include <sys/types.h>

typedef struct dm__posix_env
{
  char **ppcEnv;   /* NULL 结尾环境变量指针数组 */
  char *pcBlob;    /* 连续字符串存储块（释放前安全擦零） */
  size_t uBlobLen; /* 连续块总字节数 */
  bool_t bSens;    /* 是否需要安全擦零 */
} dm__posix_env_st;

void dm__posix_close_fd(dm_io int *piFd);
int dm__posix_set_cloexec(dm_in int iFd);
int dm__posix_set_nonblock(dm_in int iFd);
int dm__posix_pipe_cloexec(dm_out int aiFds[2]);
int dm__posix_map_errno(dm_in int iSysErr);
void dm__posix_close_extra_fds(dm_in int iKeepFd);
void dm__posix_lift_fd(dm_io int *piFd);
void dm__posix_clear_cloexec(dm_in int iFd);
void dm__posix_free_env(dm_io dm__posix_env_st *pstEnv);
int dm__posix_build_env(dm_in const char *const *ppcInEnv, dm_in bool_t bEnsureTerm,
                        dm_in int iMemTag, dm_out dm__posix_env_st *pstOut);
int dm__posix_read_errpipe(dm_in int iErrReadFd);
void dm__posix_parse_wait_status(dm_in int iStatus, dm_out int *piExitCode, dm_out int *piSig);
void dm__posix_wait_blocking(dm_in pid_t tPid, dm_out int *piExitCode, dm_out int *piSig);
void dm__posix_wait_pgid_gone(dm_in pid_t tPid);
int dm__posix_fd_read(dm_in int iFd, dm_out uint8 *pu8Buf, dm_in uint32 u32Cap,
                      dm_out uint32 *pu32ReadOut, dm_out bool_t *pbEofOut);
int dm__posix_fd_write(dm_in int iFd, dm_in const uint8 *pu8Data, dm_in uint32 u32Len,
                       dm_out uint32 *pu32WrittenOut);

#endif /* DM_PROC_EXT_POSIX_COMMON_H */
