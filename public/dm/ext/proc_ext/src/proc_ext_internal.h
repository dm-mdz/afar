/**
 ******************************************************************************
 * @file    proc_ext_internal.h
 * @brief   public/ext/proc_ext 模块私有桥接声明（仅 proc_ext.c 与 plat/{posix,win}/ 内部包含）。
 ******************************************************************************
 */
#ifndef DM_PROC_EXT_INTERNAL_H
#define DM_PROC_EXT_INTERNAL_H

#include <dm/mem.h>
#include <dm/proc_ext.h>
#include <dm/pty.h>

/* 本扩展私有内存标签（映射到核心预留槽，不污染公共头文件） */
#define DM_MEM_TAG_PROC_EXT DM_MEM_TAG_EXT_0 /* "ext.proc" */
#define DM_MEM_TAG_PTY DM_MEM_TAG_EXT_1      /* "ext.pty" */

void dm__plat_cancel_set(dm_io dm_proc_cancel_st *pstCancel);
void dm__plat_cancel_reset(dm_io dm_proc_cancel_st *pstCancel);
bool_t dm__plat_cancel_is_set(dm_in const dm_proc_cancel_st *pstCancel);

int dm__plat_proc_run_isolated(dm_in const dm_proc_opt_st *pstOpt, dm_out char *pcOut,
                               dm_in size_t uCap, dm_out size_t *puOutLen,
                               dm_out dm_proc_res_st *pstRes);
int dm__plat_proc_spawn(dm_in const dm_proc_opt_st *pstOpt, dm_out void **ppvHandle,
                        dm_out int *piPidOut);
int dm__plat_proc_read(dm_io void *pvHandle, dm_out uint8 *pu8Buf, dm_in uint32 u32Cap,
                       dm_out uint32 *pu32ReadOut, dm_out bool_t *pbEofOut);
int dm__plat_proc_write(dm_io void *pvHandle, dm_in const uint8 *pu8Data, dm_in uint32 u32Len,
                        dm_out uint32 *pu32WrittenOut);
int dm__plat_proc_try_wait(dm_io void *pvHandle, dm_out bool_t *pbExitedOut,
                           dm_out int *piExitCodeOut, dm_out int *piSigOut);
int dm__plat_proc_term(dm_io void *pvHandle);
int dm__plat_proc_kill(dm_io void *pvHandle);
void dm__plat_proc_close(dm_io void *pvHandle);
bool_t dm__plat_proc_is_alive(dm_in int iPid);
int dm__plat_proc_start_ms(dm_in int iPid, dm_out uint64 *pu64StartMsOut);
int dm__plat_proc_kill_tree(dm_in int iPid);

int dm__plat_pty_open(dm_in const dm_pty_opt_st *pstOpt, dm_in uint16 u16Cols, dm_in uint16 u16Rows,
                      dm_out void **ppvHandle, dm_out int *piPidOut);
int dm__plat_pty_read(dm_io void *pvHandle, dm_out uint8 *pu8Buf, dm_in uint32 u32Cap,
                      dm_out uint32 *pu32ReadOut, dm_out bool_t *pbEofOut);
int dm__plat_pty_write(dm_io void *pvHandle, dm_in const uint8 *pu8Data, dm_in uint32 u32Len,
                       dm_out uint32 *pu32WrittenOut);
int dm__plat_pty_resize(dm_io void *pvHandle, dm_in uint16 u16Cols, dm_in uint16 u16Rows);
int dm__plat_pty_try_wait(dm_io void *pvHandle, dm_out bool_t *pbExitedOut,
                          dm_out int *piExitCodeOut, dm_out int *piSigOut);
void dm__plat_pty_close(dm_io void *pvHandle);

#endif /* DM_PROC_EXT_INTERNAL_H */
