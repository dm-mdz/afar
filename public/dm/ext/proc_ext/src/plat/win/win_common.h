/**
 ******************************************************************************
 * @file    win_common.h
 * @brief   proc_ext Win32 平台层（proc_plat.c / pty_plat.c）共用内部辅助声明。
 ******************************************************************************
 */
#ifndef DM_PROC_EXT_WIN_COMMON_H
#define DM_PROC_EXT_WIN_COMMON_H

#if defined(_WIN32)

#include "../../proc_ext_internal.h"
#include <dm.h>
#include <dm/mem.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <wchar.h>

#define DM__WIN_PIPE_BUF_BYTES 65536u
#define DM__WIN_KILL_EXIT_CODE 137u

typedef struct dm__win_tx
{
  HANDLE hInWrite;
  HANDLE hWriteEv;
  OVERLAPPED stWriteOv;
  uint8 *pu8TxFlight;
  bool_t bWritePending;
  int iMemTag;
} dm__win_tx_st;

void dm__win_close_handle(dm_io HANDLE *phObj);
int dm__win_map_err(dm_in DWORD dwErr);
wchar_t *dm__win_utf8_to_wide(dm_in const char *pcUtf8, dm_in int iMemTag);
wchar_t *dm__win_build_cmdline(dm_in const wchar_t *pwExe, dm_in const char *const *ppcArgs,
                               dm_in int iMemTag);
wchar_t *dm__win_build_env_block(dm_in const char *const *ppcEnv, dm_in bool_t bEnsureTerm,
                                 dm_in int iMemTag, dm_out size_t *puBytesOut);
HANDLE dm__win_create_job(void);
int dm__win_create_overlapped_pipe(dm_out HANDLE *phInRead, dm_out HANDLE *phInWrite);
int dm__win_pipe_read(dm_in HANDLE hOutRead, dm_out uint8 *pu8Buf, dm_in uint32 u32Cap,
                      dm_out uint32 *pu32ReadOut, dm_out bool_t *pbEofOut);
int dm__win_tx_write(dm_io dm__win_tx_st *pstTx, dm_in const uint8 *pu8Data, dm_in uint32 u32Len,
                     dm_out uint32 *pu32WrittenOut);
void dm__win_tx_cancel_and_free(dm_io dm__win_tx_st *pstTx);
int dm__win_try_wait(dm_in HANDLE hProc, dm_io bool_t *pbExited, dm_out bool_t *pbExitedOut,
                     dm_out int *piExitCodeOut, dm_out int *piSigOut);

#endif /* _WIN32 */

#endif /* DM_PROC_EXT_WIN_COMMON_H */
