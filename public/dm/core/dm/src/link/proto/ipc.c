/**
 ******************************************************************************
 * @file    ipc.c
 * @brief   dm 内置 IPC(3) 跨平台本地流协议（UDS 0600/0660 / Win Overlapped Named Pipe
 *          与 AppContainer/LPAC 原子建管 DACL，复用 stream.h）。
 ******************************************************************************
 */

#define DM_LOG_MOD "link.ipc"
#include "../link_internal.h"
#include "stream.h"
#include <dm.h>
#include <dm/link.h>
#include <dm/link_ipc.h>
#include <dm/log.h>
#include <dm/mem.h>

#include <stdio.h>  /* snprintf */
#include <string.h> /* memset / strlen */
#if defined(_WIN32)
#include <fcntl.h>   /* _O_RDWR / _O_BINARY */
#include <io.h>      /* _open_osfhandle / _close */
#include <wchar.h>   /* swprintf */
#include <windows.h> /* CreateNamedPipeW / ConnectNamedPipe / OpenProcessToken / OVERLAPPED */
#include <sddl.h> /* ConvertStringSecurityDescriptorToSecurityDescriptorW / ConvertSidToStringSidW */
#else
#include <sys/stat.h> /* S_ISSOCK */
#endif

#define DM__IPC_BACKLOG 128
#define DM__IPC_PATH_MAX 256u
#define DM__IPC_UDS_MODE_0600 0600u
#define DM__IPC_UDS_MODE_0660 0660u

#if defined(_WIN32)
#define DM__IPC_WIN_PIPE_BUF 65536u
#define DM__IPC_WIN_ACCEPT_Q_MAX 64u
#define DM__IPC_WIN_RETRY_MS 50u
#define DM__IPC_WIN_SDDL_MAX 256u
#define DM__IPC_WIN_TOKEN_BUF 512u
#ifndef PIPE_REJECT_REMOTE_CLIENTS
#define PIPE_REJECT_REMOTE_CLIENTS 0x00000008u
#endif
#endif

typedef struct dm__ipc_ep
{
  dm_pipe_st stServer;
  dm_loop_st *pstLoop;
  const dm_link_proto_up_st *pstUp;
  char acPath[DM__IPC_PATH_MAX];
  uint8 u8WinCustom;
#if defined(_WIN32)
  dm_async_st stAsync;
  dm_thread_t stThread;
  dm_mutex_t stLock;
  HANDLE hStopEvent;
  HANDLE hConnEvent;
  HANDLE hFirstPipe;
  HANDLE ahAcceptQ[DM__IPC_WIN_ACCEPT_Q_MAX];
  uint32 u32QHead;
  uint32 u32QTail;
  uint32 u32QCount;
  dm_link_ipc_opts_st stCfg;
  wchar_t awPath[DM__IPC_PATH_MAX];
  uint8 u8Stopped;
  uint8 u8ThreadStarted;
  uint8 u8LockInited;
  uint8 u8AsyncInited;
#endif
} dm__ipc_ep_st;

typedef struct dm__ipc_conn
{
  dm_pipe_st stPipe;
  dm__stream_rx_st stRx;
  const dm_link_proto_up_st *pstUp;
  dm_conn_id_t u64ConnID;
  int iCloseReason;
  uint8 u8Opened;
} dm__ipc_conn_st;

typedef struct dm__ipc_dial
{
  dm_connect_st stReq;
  dm__ipc_conn_st *pstConn;
  void *pvUser;
} dm__ipc_dial_st;

static uint8 g_au8IpcScratch[DM__STREAM_SCRATCH_SIZE];
static dm_link_ipc_opts_st g_stIpcCfg;
static uint8 g_u8IpcCfgSet = 0u;

static void dm__ipc_config_snapshot(dm_out dm_link_ipc_opts_st *pstOut)
{
  memset(pstOut, 0, sizeof(*pstOut));
  if (0u == g_u8IpcCfgSet)
  {
    pstOut->eAcl = DM_IPC_ACL_OWNER_ONLY;
    pstOut->u32UnixMode = DM__IPC_UDS_MODE_0600;
    pstOut->bRejectRemote = 0u;
    return;
  }
  *pstOut = g_stIpcCfg;
  return;
}

int dm_link_ipc_config_set(dm_in const dm_link_ipc_opts_st *pstOpts)
{
  uint32 u32Mode = DM__IPC_UDS_MODE_0600;

  if (NULL == pstOpts)
  {
    return DM_INVALID;
  }
  if ((DM_IPC_ACL_OWNER_ONLY != pstOpts->eAcl) && (DM_IPC_ACL_APPCONTAINER != pstOpts->eAcl))
  {
    return DM_INVALID;
  }
  if (pstOpts->bRejectRemote > 1u)
  {
    return DM_INVALID;
  }
  if ((0u != pstOpts->au8Pad[0]) || (0u != pstOpts->au8Pad[1]) || (0u != pstOpts->au8Pad[2]))
  {
    return DM_INVALID;
  }
  u32Mode = (0u == pstOpts->u32UnixMode) ? DM__IPC_UDS_MODE_0600 : pstOpts->u32UnixMode;
  if ((DM__IPC_UDS_MODE_0600 != u32Mode) && (DM__IPC_UDS_MODE_0660 != u32Mode))
  {
    return DM_INVALID;
  }
  /* AppContainer 模式在 Unix 端维持 0600 不放宽 */
  if ((DM_IPC_ACL_APPCONTAINER == pstOpts->eAcl) && (DM__IPC_UDS_MODE_0600 != u32Mode))
  {
    return DM_INVALID;
  }

  memset(&g_stIpcCfg, 0, sizeof(g_stIpcCfg));
  g_stIpcCfg.eAcl = pstOpts->eAcl;
  g_stIpcCfg.u32UnixMode = u32Mode;
  g_stIpcCfg.bRejectRemote =
      (DM_IPC_ACL_APPCONTAINER == pstOpts->eAcl) ? 1u : pstOpts->bRejectRemote;
  g_u8IpcCfgSet = 1u;
  return DM_SUCCESS;
}

int dm_link_ipc_config_get(dm_out dm_link_ipc_opts_st *pstOut)
{
  if (NULL == pstOut)
  {
    return DM_INVALID;
  }
  dm__ipc_config_snapshot(pstOut);
  return DM_SUCCESS;
}

void dm__link_ipc_fini(void)
{
  memset(&g_stIpcCfg, 0, sizeof(g_stIpcCfg));
  g_u8IpcCfgSet = 0u;
  return;
}

static void dm__ipc_unlink_if_unix_path(dm_in const char *pcPath)
{
  dm_fs_st stFs;

  if ((NULL == pcPath) || ('\0' == pcPath[0]) || ('\\' == pcPath[0]))
  {
    return;
  }
#if !defined(_WIN32)
  /* P2-3: 仅在目标确实是 Unix Domain Socket 时才 unlink，严禁误删普通文件或目录 */
  memset(&stFs, 0, sizeof(stFs));
  if ((0 != dm_fs_lstat(NULL, &stFs, pcPath, NULL)) || (!S_ISSOCK(stFs.statbuf.st_mode)))
  {
    dm_fs_req_cleanup(&stFs);
    return;
  }
  dm_fs_req_cleanup(&stFs);
#endif
  memset(&stFs, 0, sizeof(stFs));
  (void)dm_fs_unlink(NULL, &stFs, pcPath, NULL);
  dm_fs_req_cleanup(&stFs);
  return;
}

static int dm__ipc_chmod_if_unix_path(dm_in const char *pcPath, dm_in uint32 u32Mode)
{
  dm_fs_st stFs;
  int iRc = DM_SUCCESS;

  if ((NULL == pcPath) || ('\0' == pcPath[0]) || ('\\' == pcPath[0]))
  {
    return DM_SUCCESS;
  }
  memset(&stFs, 0, sizeof(stFs));
  iRc = dm_fs_chmod(NULL, &stFs, pcPath, (int)u32Mode, NULL);
  dm_fs_req_cleanup(&stFs);
  return (iRc < 0) ? iRc : DM_SUCCESS;
}

static void dm__ipc_on_ep_close(dm_in dm_handle_st *pstHandle)
{
  dm__ipc_ep_st *pstEp = (dm__ipc_ep_st *)pstHandle->data;
  if (NULL == pstEp)
  {
    return;
  }
  if (0u == pstEp->u8WinCustom)
  {
    dm__ipc_unlink_if_unix_path(pstEp->acPath);
  }
  dm_free_tag(pstEp);
  return;
}

static void dm__ipc_on_conn_close(dm_in dm_handle_st *pstHandle)
{
  dm__ipc_conn_st *pstConn = (dm__ipc_conn_st *)pstHandle;
  dm_conn_id_t u64ID = pstConn->u64ConnID;
  const dm_link_proto_up_st *pstUp = pstConn->pstUp;
  int iReason = pstConn->iCloseReason;
  uint8 u8Opened = pstConn->u8Opened;

  dm__stream_rx_free(&pstConn->stRx);
  dm_free_tag(pstConn);
  if ((0u != u8Opened) && (NULL != pstUp) && (NULL != pstUp->pfOnClose))
  {
    pstUp->pfOnClose(u64ID, iReason);
  }
  return;
}

static void dm__ipc_close_conn_inner(dm_io dm__ipc_conn_st *pstConn, dm_in int iReason)
{
  if ((NULL == pstConn) || (0u != pstConn->stRx.u8Closing))
  {
    return;
  }
  pstConn->stRx.u8Closing = 1u;
  pstConn->iCloseReason = iReason;
  if (!dm_is_closing((dm_handle_st *)&pstConn->stPipe))
  {
    dm_close((dm_handle_st *)&pstConn->stPipe, dm__ipc_on_conn_close);
  }
  return;
}

static void dm__ipc_on_alloc(dm_in dm_handle_st *pstHandle, dm_in size_t uSuggested,
                             dm_out dm_buf_st *pstBuf)
{
  (void)pstHandle;
  (void)uSuggested;
  pstBuf->base = (char *)g_au8IpcScratch;
  pstBuf->len = sizeof(g_au8IpcScratch);
  return;
}

static void dm__ipc_on_read(dm_in dm_stream_st *pstStream, dm_in ssize_t iNRead,
                            dm_in const dm_buf_st *pstBuf)
{
  dm__ipc_conn_st *pstConn = (dm__ipc_conn_st *)pstStream;

  if (iNRead > 0)
  {
    dm__stream_rx_ctx_st stCtx;
    int iRc = DM_SUCCESS;

    stCtx.pstRx = &pstConn->stRx;
    stCtx.u64ConnID = pstConn->u64ConnID;
    stCtx.pstUp = pstConn->pstUp;
    iRc = dm__stream_rx_feed(&stCtx, (const uint8 *)pstBuf->base, (uint32)iNRead);
    if (DM_SUCCESS != iRc)
    {
      if (DM_LINK_ERR_WIRE == iRc)
      {
        dm_link_wire_err_inc();
      }
      dm__ipc_close_conn_inner(pstConn, iRc);
    }
  }
  else if (iNRead < 0)
  {
    dm__ipc_close_conn_inner(pstConn, (int)iNRead);
  }
  return;
}

#if defined(_WIN32)
/* ============================ Windows Overlapped Named Pipe 原子建管 ============================
 * R-03 约束：监听期仅使用事件驱动 OVERLAPPED（hEvent），严禁提前绑定私有 IOCP；
 * 建连成功后通过 dm_async_st 移交回 dm_default_loop 主线程，再经 _open_osfhandle + dm_pipe_open
 * 接入 libuv 主循环 IOCP，复用统一 stream.h 收发管线。
 */

static int dm__ipc_win_map_err(dm_in DWORD dwErr)
{
  if (ERROR_ACCESS_DENIED == dwErr)
  {
    return DM_PERM;
  }
  if ((ERROR_INVALID_NAME == dwErr) || (ERROR_INVALID_PARAMETER == dwErr))
  {
    return DM_LINK_ERR_ARG;
  }
  if (ERROR_PIPE_BUSY == dwErr)
  {
    return DM_BUSY;
  }
  return DM_IO;
}

static int dm__ipc_win_utf8_to_wide(dm_in const char *pcUtf8, dm_out wchar_t *pwOut,
                                    dm_in size_t uCap)
{
  int iNeed = 0;

  if ((NULL == pcUtf8) || (NULL == pwOut) || (0u == uCap))
  {
    return DM_INVALID;
  }
  iNeed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pcUtf8, -1, NULL, 0);
  if (iNeed <= 0)
  {
    return DM_INVALID;
  }
  if ((size_t)iNeed > uCap)
  {
    return DM_RANGE;
  }
  if (0 == MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pcUtf8, -1, pwOut, (int)uCap))
  {
    return DM_INVALID;
  }
  return DM_SUCCESS;
}

/* 动态拼接当前进程真实用户 SID 的 Windows Named Pipe SDDL：
 * - 不使用 OW（S-1-3-4 为所有者权限限制伪 SID，不授予 CreateFileW 读写）；
 * - 不使用 (D;;GA;;;NU) 避免误拦 Windows OpenSSH 本机登录令牌，远端拦截交由 NPFS 内核级
 *   PIPE_REJECT_REMOTE_CLIENTS 强制执行。 */
static int dm__ipc_win_build_sddl(dm_in dm_ipc_acl_et eAcl, dm_out wchar_t *pwOut,
                                  dm_in size_t uCap, dm_out DWORD *pdwErr)
{
  union
  {
    TOKEN_USER stUser;
    uint8 au8Raw[DM__IPC_WIN_TOKEN_BUF];
  } uTokBuf;
  HANDLE hTok = NULL;
  DWORD dwNeed = 0u;
  LPWSTR pwszSid = NULL;
  int iWr = -1;

  if ((NULL == pwOut) || (0u == uCap))
  {
    return DM_INVALID;
  }
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hTok))
  {
    if (NULL != pdwErr)
    {
      *pdwErr = GetLastError();
    }
    return DM_PERM;
  }
  memset(&uTokBuf, 0, sizeof(uTokBuf));
  if (!GetTokenInformation(hTok, TokenUser, uTokBuf.au8Raw, (DWORD)sizeof(uTokBuf.au8Raw), &dwNeed))
  {
    if (NULL != pdwErr)
    {
      *pdwErr = GetLastError();
    }
    (void)CloseHandle(hTok);
    return DM_PERM;
  }
  (void)CloseHandle(hTok);
  if ((!ConvertSidToStringSidW(uTokBuf.stUser.User.Sid, &pwszSid)) || (NULL == pwszSid))
  {
    if (NULL != pdwErr)
    {
      *pdwErr = GetLastError();
    }
    return DM_PERM;
  }
  if (DM_IPC_ACL_APPCONTAINER == eAcl)
  {
    iWr = swprintf(pwOut, uCap,
                   L"D:(D;;GA;;;AN)(A;;GA;;;%ls)(A;;GA;;;SY)(A;;GRGW;;;AC)(A;;GRGW;;;S-1-15-2-2)S:("
                   L"ML;;NW;;;LW)",
                   pwszSid);
  }
  else
  {
    iWr = swprintf(pwOut, uCap, L"D:(D;;GA;;;AN)(A;;GA;;;%ls)(A;;GA;;;SY)", pwszSid);
  }
  (void)LocalFree(pwszSid);
  if ((iWr <= 0) || ((size_t)iWr >= uCap))
  {
    if (NULL != pdwErr)
    {
      *pdwErr = ERROR_INSUFFICIENT_BUFFER;
    }
    return DM_RANGE;
  }
  return DM_SUCCESS;
}

static HANDLE dm__ipc_win_create_pipe(dm_in const dm__ipc_ep_st *pstEp, dm_in int iFirst,
                                      dm_out DWORD *pdwErr)
{
  wchar_t awSddl[DM__IPC_WIN_SDDL_MAX];
  PSECURITY_DESCRIPTOR pvSd = NULL;
  SECURITY_ATTRIBUTES stSa;
  DWORD dwOpenMode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
  DWORD dwPipeMode = PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS;
  HANDLE hPipe = INVALID_HANDLE_VALUE;

  if (NULL != pdwErr)
  {
    *pdwErr = 0u;
  }
  if (0 != iFirst)
  {
    dwOpenMode |= FILE_FLAG_FIRST_PIPE_INSTANCE;
  }
  if (DM_SUCCESS != dm__ipc_win_build_sddl(pstEp->stCfg.eAcl, awSddl, DM__IPC_WIN_SDDL_MAX, pdwErr))
  {
    return INVALID_HANDLE_VALUE;
  }
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(awSddl, SDDL_REVISION_1, &pvSd, NULL))
  {
    if (NULL != pdwErr)
    {
      *pdwErr = GetLastError();
    }
    return INVALID_HANDLE_VALUE;
  }

  memset(&stSa, 0, sizeof(stSa));
  stSa.nLength = (DWORD)sizeof(stSa);
  stSa.lpSecurityDescriptor = pvSd;
  stSa.bInheritHandle = FALSE;

  hPipe = CreateNamedPipeW(pstEp->awPath, dwOpenMode, dwPipeMode, PIPE_UNLIMITED_INSTANCES,
                           DM__IPC_WIN_PIPE_BUF, DM__IPC_WIN_PIPE_BUF, 0u, &stSa);
  if ((INVALID_HANDLE_VALUE == hPipe) && (NULL != pdwErr))
  {
    *pdwErr = GetLastError();
  }
  (void)LocalFree(pvSd);
  return hPipe;
}

static void dm__ipc_win_adopt_pipe(dm_io dm__ipc_ep_st *pstEp, dm_in HANDLE hPipe)
{
  int iFd = -1;
  int iRc = DM_SUCCESS;
  dm__ipc_conn_st *pstConn = NULL;

  iFd = _open_osfhandle((intptr_t)hPipe, _O_RDWR | _O_BINARY);
  if (iFd < 0)
  {
    (void)DisconnectNamedPipe(hPipe);
    (void)CloseHandle(hPipe);
    return;
  }
  pstConn = (dm__ipc_conn_st *)dm_malloc_tag(sizeof(dm__ipc_conn_st), DM_MEM_TAG_LINK_CONN);
  if (NULL == pstConn)
  {
    (void)_close(iFd);
    return;
  }
  memset(pstConn, 0, sizeof(*pstConn));
  pstConn->pstUp = pstEp->pstUp;

  iRc = dm_pipe_init(pstEp->pstLoop, &pstConn->stPipe, 0);
  if (DM_SUCCESS != iRc)
  {
    (void)_close(iFd);
    dm_free_tag(pstConn);
    return;
  }
  iRc = dm_pipe_open(&pstConn->stPipe, iFd);
  if (DM_SUCCESS != iRc)
  {
    (void)_close(iFd);
    dm__ipc_close_conn_inner(pstConn, iRc);
    return;
  }
  /* P1-1: libuv 在 file <= 2 时内部 DuplicateHandle 且设 u.fd=-1，须立即关闭原 CRT fd 防泄漏 */
  if (iFd <= 2)
  {
    (void)_close(iFd);
  }
  pstConn->u64ConnID = pstEp->pstUp->pfOnOpen(DM_LINK_PROTO_IPC, pstConn, NULL);
  if (DM_CONN_ID_INVALID == pstConn->u64ConnID)
  {
    dm__ipc_close_conn_inner(pstConn, DM_BUSY);
    return;
  }
  pstConn->u8Opened = 1u;
  if (0u != pstConn->stRx.u8Closing)
  {
    return;
  }
  iRc = dm_read_start((dm_stream_st *)&pstConn->stPipe, dm__ipc_on_alloc, dm__ipc_on_read);
  if (DM_SUCCESS != iRc)
  {
    dm__ipc_close_conn_inner(pstConn, iRc);
  }
  return;
}

static void dm__ipc_win_on_async(dm_io dm_async_st *pstAsync)
{
  dm__ipc_ep_st *pstEp = (dm__ipc_ep_st *)pstAsync->data;

  if (NULL == pstEp)
  {
    return;
  }
  for (;;)
  {
    HANDLE hPipe = INVALID_HANDLE_VALUE;

    if ((0u != pstEp->u8Stopped) || (0u == pstEp->u8LockInited))
    {
      break;
    }
    dm_mutex_lock(&pstEp->stLock);
    if ((0u == pstEp->u8Stopped) && (pstEp->u32QCount > 0u))
    {
      hPipe = pstEp->ahAcceptQ[pstEp->u32QHead];
      pstEp->ahAcceptQ[pstEp->u32QHead] = INVALID_HANDLE_VALUE;
      pstEp->u32QHead = (pstEp->u32QHead + 1u) % DM__IPC_WIN_ACCEPT_Q_MAX;
      pstEp->u32QCount--;
    }
    dm_mutex_unlock(&pstEp->stLock);

    if (INVALID_HANDLE_VALUE == hPipe)
    {
      break;
    }
    dm__ipc_win_adopt_pipe(pstEp, hPipe);
  }
  return;
}

static void dm__ipc_win_enqueue(dm_io dm__ipc_ep_st *pstEp, dm_in HANDLE hPipe)
{
  int iNotify = 0;

  dm_mutex_lock(&pstEp->stLock);
  if ((0u == pstEp->u8Stopped) && (pstEp->u32QCount < DM__IPC_WIN_ACCEPT_Q_MAX))
  {
    pstEp->ahAcceptQ[pstEp->u32QTail] = hPipe;
    pstEp->u32QTail = (pstEp->u32QTail + 1u) % DM__IPC_WIN_ACCEPT_Q_MAX;
    pstEp->u32QCount++;
    iNotify = 1;
  }
  dm_mutex_unlock(&pstEp->stLock);

  if (0 != iNotify)
  {
    (void)dm_async_send(&pstEp->stAsync);
  }
  else
  {
    (void)DisconnectNamedPipe(hPipe);
    (void)CloseHandle(hPipe);
  }
  return;
}

/* 返回值：1=已接通 hPipe，0=重试，-1=收到停止信号需退出 */
static int dm__ipc_win_wait_connect(dm_io dm__ipc_ep_st *pstEp, dm_in HANDLE hPipe)
{
  OVERLAPPED stOv;
  HANDLE ahWait[2];
  DWORD dwErr = 0u;
  DWORD dwWait = 0u;
  DWORD dwDummy = 0u;

  (void)ResetEvent(pstEp->hConnEvent);
  memset(&stOv, 0, sizeof(stOv));
  stOv.hEvent = pstEp->hConnEvent;

  if (ConnectNamedPipe(hPipe, &stOv))
  {
    return 1;
  }
  dwErr = GetLastError();
  if (ERROR_PIPE_CONNECTED == dwErr)
  {
    return 1;
  }
  if (ERROR_IO_PENDING != dwErr)
  {
    return (WAIT_OBJECT_0 == WaitForSingleObject(pstEp->hStopEvent, 0u)) ? -1 : 0;
  }

  ahWait[0] = pstEp->hStopEvent;
  ahWait[1] = pstEp->hConnEvent;
  dwWait = WaitForMultipleObjects(2u, ahWait, FALSE, INFINITE);
  if ((WAIT_OBJECT_0 + 1u) != dwWait)
  {
    (void)CancelIoEx(hPipe, &stOv);
    (void)GetOverlappedResult(hPipe, &stOv, &dwDummy, TRUE);
    return -1;
  }
  if (!GetOverlappedResult(hPipe, &stOv, &dwDummy, FALSE))
  {
    return (WAIT_OBJECT_0 == WaitForSingleObject(pstEp->hStopEvent, 0u)) ? -1 : 0;
  }
  return 1;
}

static void dm__ipc_win_accept_thread(dm_io void *pvArg)
{
  dm__ipc_ep_st *pstEp = (dm__ipc_ep_st *)pvArg;
  HANDLE hPipe = pstEp->hFirstPipe;

  pstEp->hFirstPipe = INVALID_HANDLE_VALUE;
  for (;;)
  {
    int iState = 0;

    if (WAIT_OBJECT_0 == WaitForSingleObject(pstEp->hStopEvent, 0u))
    {
      break;
    }
    if (INVALID_HANDLE_VALUE == hPipe)
    {
      hPipe = dm__ipc_win_create_pipe(pstEp, 0, NULL);
      if (INVALID_HANDLE_VALUE == hPipe)
      {
        if (WAIT_OBJECT_0 == WaitForSingleObject(pstEp->hStopEvent, DM__IPC_WIN_RETRY_MS))
        {
          break;
        }
        continue;
      }
    }

    iState = dm__ipc_win_wait_connect(pstEp, hPipe);
    if (1 == iState)
    {
      HANDLE hNext = INVALID_HANDLE_VALUE;
      if (WAIT_OBJECT_0 != WaitForSingleObject(pstEp->hStopEvent, 0u))
      {
        hNext = dm__ipc_win_create_pipe(pstEp, 0, NULL);
      }
      dm__ipc_win_enqueue(pstEp, hPipe);
      hPipe = hNext;
      continue;
    }
    if (iState < 0)
    {
      break;
    }
    /* P1-2: 瞬态错误绝不先关唯一尾实例，复用原句柄或先建新实例再替换，确保 >=1 活跃管道与 DACL */
    if (!DisconnectNamedPipe(hPipe))
    {
      HANDLE hNext = dm__ipc_win_create_pipe(pstEp, 0, NULL);
      if (INVALID_HANDLE_VALUE != hNext)
      {
        (void)CloseHandle(hPipe);
        hPipe = hNext;
      }
      else if (WAIT_OBJECT_0 == WaitForSingleObject(pstEp->hStopEvent, DM__IPC_WIN_RETRY_MS))
      {
        break;
      }
    }
  }
  if (INVALID_HANDLE_VALUE != hPipe)
  {
    (void)CloseHandle(hPipe);
  }
  return;
}

static void dm__ipc_win_cleanup_ep_sync(dm_io dm__ipc_ep_st *pstEp)
{
  if (0u != pstEp->u8ThreadStarted)
  {
    (void)SetEvent(pstEp->hStopEvent);
    (void)dm_thread_join(&pstEp->stThread);
    pstEp->u8ThreadStarted = 0u;
  }
  if (INVALID_HANDLE_VALUE != pstEp->hFirstPipe)
  {
    (void)CloseHandle(pstEp->hFirstPipe);
    pstEp->hFirstPipe = INVALID_HANDLE_VALUE;
  }
  while (pstEp->u32QCount > 0u)
  {
    HANDLE hPipe = pstEp->ahAcceptQ[pstEp->u32QHead];
    pstEp->ahAcceptQ[pstEp->u32QHead] = INVALID_HANDLE_VALUE;
    pstEp->u32QHead = (pstEp->u32QHead + 1u) % DM__IPC_WIN_ACCEPT_Q_MAX;
    pstEp->u32QCount--;
    if (INVALID_HANDLE_VALUE != hPipe)
    {
      (void)DisconnectNamedPipe(hPipe);
      (void)CloseHandle(hPipe);
    }
  }
  if (NULL != pstEp->hConnEvent)
  {
    (void)CloseHandle(pstEp->hConnEvent);
    pstEp->hConnEvent = NULL;
  }
  if (NULL != pstEp->hStopEvent)
  {
    (void)CloseHandle(pstEp->hStopEvent);
    pstEp->hStopEvent = NULL;
  }
  if (0u != pstEp->u8LockInited)
  {
    dm_mutex_destroy(&pstEp->stLock);
    pstEp->u8LockInited = 0u;
  }
  return;
}

static void dm__ipc_win_stop_ep(dm_io dm__ipc_ep_st *pstEp)
{
  if (0u != pstEp->u8Stopped)
  {
    return;
  }
  if (0u != pstEp->u8LockInited)
  {
    dm_mutex_lock(&pstEp->stLock);
    pstEp->u8Stopped = 1u;
    dm_mutex_unlock(&pstEp->stLock);
  }
  else
  {
    pstEp->u8Stopped = 1u;
  }
  dm__ipc_win_cleanup_ep_sync(pstEp);
  if ((0u != pstEp->u8AsyncInited) && (!dm_is_closing((dm_handle_st *)&pstEp->stAsync)))
  {
    dm_close((dm_handle_st *)&pstEp->stAsync, dm__ipc_on_ep_close);
  }
  else if (0u == pstEp->u8AsyncInited)
  {
    dm_free_tag(pstEp);
  }
  return;
}

static int dm__ipc_win_listen(dm_io dm__ipc_ep_st *pstEp, dm_in const char *pcAddr,
                              dm_in const dm_link_ipc_opts_st *pstCfg)
{
  DWORD dwErr = 0u;
  int iRc = DM_SUCCESS;
  uint32 u32I = 0u;

  pstEp->u8WinCustom = 1u;
  pstEp->stCfg = *pstCfg;
  pstEp->hFirstPipe = INVALID_HANDLE_VALUE;
  for (u32I = 0u; u32I < DM__IPC_WIN_ACCEPT_Q_MAX; u32I++)
  {
    pstEp->ahAcceptQ[u32I] = INVALID_HANDLE_VALUE;
  }

  iRc = dm__ipc_win_utf8_to_wide(pcAddr, pstEp->awPath, DM__IPC_PATH_MAX);
  if (DM_SUCCESS != iRc)
  {
    goto cleanup;
  }
  pstEp->hFirstPipe = dm__ipc_win_create_pipe(pstEp, 1, &dwErr);
  if (INVALID_HANDLE_VALUE == pstEp->hFirstPipe)
  {
    iRc = dm__ipc_win_map_err(dwErr);
    goto cleanup;
  }
  pstEp->hStopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
  pstEp->hConnEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
  if ((NULL == pstEp->hStopEvent) || (NULL == pstEp->hConnEvent))
  {
    iRc = DM_ALLOC;
    goto cleanup;
  }
  iRc = dm_mutex_init(&pstEp->stLock);
  if (DM_SUCCESS != iRc)
  {
    goto cleanup;
  }
  pstEp->u8LockInited = 1u;
  iRc = dm_async_init(pstEp->pstLoop, &pstEp->stAsync, dm__ipc_win_on_async);
  if (DM_SUCCESS != iRc)
  {
    goto cleanup;
  }
  pstEp->stAsync.data = pstEp;
  pstEp->u8AsyncInited = 1u;

  iRc = dm_thread_create(&pstEp->stThread, dm__ipc_win_accept_thread, pstEp);
  if (DM_SUCCESS != iRc)
  {
    goto cleanup;
  }
  pstEp->u8ThreadStarted = 1u;
  return DM_SUCCESS;

cleanup:
  dm__ipc_win_stop_ep(pstEp);
  return iRc;
}
#endif /* _WIN32 */

static void dm__ipc_on_accept(dm_in dm_stream_st *pstServer, dm_in int iStatus)
{
  dm__ipc_ep_st *pstEp = (dm__ipc_ep_st *)pstServer->data;
  dm__ipc_conn_st *pstConn = NULL;
  int iRc = DM_SUCCESS;

  if ((DM_SUCCESS != iStatus) || (NULL == pstEp))
  {
    return;
  }
  pstConn = (dm__ipc_conn_st *)dm_malloc_tag(sizeof(dm__ipc_conn_st), DM_MEM_TAG_LINK_CONN);
  if (NULL == pstConn)
  {
    return;
  }
  memset(pstConn, 0, sizeof(*pstConn));
  pstConn->pstUp = pstEp->pstUp;

  iRc = dm_pipe_init(pstEp->pstLoop, &pstConn->stPipe, 0);
  if (DM_SUCCESS != iRc)
  {
    dm_free_tag(pstConn);
    return;
  }
  iRc = dm_accept(pstServer, (dm_stream_st *)&pstConn->stPipe);
  if (DM_SUCCESS != iRc)
  {
    dm__ipc_close_conn_inner(pstConn, iRc);
    return;
  }
  pstConn->u64ConnID = pstEp->pstUp->pfOnOpen(DM_LINK_PROTO_IPC, pstConn, NULL);
  if (DM_CONN_ID_INVALID == pstConn->u64ConnID)
  {
    dm__ipc_close_conn_inner(pstConn, DM_BUSY);
    return;
  }
  pstConn->u8Opened = 1u;
  if (0u != pstConn->stRx.u8Closing)
  {
    return;
  }
  iRc = dm_read_start((dm_stream_st *)&pstConn->stPipe, dm__ipc_on_alloc, dm__ipc_on_read);
  if (DM_SUCCESS != iRc)
  {
    dm__ipc_close_conn_inner(pstConn, iRc);
  }
  return;
}

static int dm__ipc_listen(dm_io dm_loop_st *pstLoop, dm_in const char *pcAddr, dm_in uint16 u16Port,
                          dm_in const dm_link_proto_up_st *pstUp, dm_out void **ppvEp)
{
  dm__ipc_ep_st *pstEp = NULL;
  dm_link_ipc_opts_st stCfg;
  int iRc = DM_SUCCESS;

  (void)u16Port;
  if ((NULL == pstLoop) || (NULL == pcAddr) || ('\0' == pcAddr[0]) || (NULL == pstUp) ||
      (NULL == ppvEp))
  {
    return DM_LINK_ERR_ARG;
  }
  if (strlen(pcAddr) >= DM__IPC_PATH_MAX)
  {
    return DM_RANGE;
  }
  dm__ipc_config_snapshot(&stCfg);
  pstEp = (dm__ipc_ep_st *)dm_malloc_tag(sizeof(dm__ipc_ep_st), DM_MEM_TAG_LINK_CONN);
  if (NULL == pstEp)
  {
    return DM_ALLOC;
  }
  memset(pstEp, 0, sizeof(*pstEp));
  pstEp->pstLoop = pstLoop;
  pstEp->pstUp = pstUp;
  (void)snprintf(pstEp->acPath, sizeof(pstEp->acPath), "%s", pcAddr);

#if defined(_WIN32)
  if ((DM_IPC_ACL_APPCONTAINER == stCfg.eAcl) ||
      ((0u != g_u8IpcCfgSet) && (0u != stCfg.bRejectRemote)))
  {
    iRc = dm__ipc_win_listen(pstEp, pcAddr, &stCfg);
    if (DM_SUCCESS != iRc)
    {
      return iRc;
    }
    *ppvEp = pstEp;
    return DM_SUCCESS;
  }
#endif

  iRc = dm_pipe_init(pstLoop, &pstEp->stServer, 0);
  if (DM_SUCCESS != iRc)
  {
    dm_free_tag(pstEp);
    return iRc;
  }
  pstEp->stServer.data = pstEp;
  dm__ipc_unlink_if_unix_path(pcAddr);
  iRc = dm_pipe_bind(&pstEp->stServer, pcAddr);
  if (DM_SUCCESS == iRc)
  {
    iRc = dm__ipc_chmod_if_unix_path(pcAddr, stCfg.u32UnixMode);
  }
  if (DM_SUCCESS == iRc)
  {
    iRc = dm_listen((dm_stream_st *)&pstEp->stServer, DM__IPC_BACKLOG, dm__ipc_on_accept);
  }
  if (DM_SUCCESS != iRc)
  {
    dm_close((dm_handle_st *)&pstEp->stServer, dm__ipc_on_ep_close);
    return iRc;
  }
  *ppvEp = pstEp;
  return DM_SUCCESS;
}

static void dm__ipc_on_dial(dm_in dm_connect_st *pstReq, dm_in int iStatus)
{
  dm__ipc_dial_st *pstDial = (dm__ipc_dial_st *)pstReq;
  dm__ipc_conn_st *pstConn = pstDial->pstConn;
  const dm_link_proto_up_st *pstUp = pstConn->pstUp;
  void *pvUser = pstDial->pvUser;
  int iRc = DM_SUCCESS;

  dm_free_tag(pstDial);
  if (DM_SUCCESS != iStatus)
  {
    dm__ipc_close_conn_inner(pstConn, iStatus);
    if (NULL != pstUp->pfOnOpenFail)
    {
      pstUp->pfOnOpenFail(DM_LINK_PROTO_IPC, iStatus, pvUser);
    }
    return;
  }
  pstConn->u64ConnID = pstUp->pfOnOpen(DM_LINK_PROTO_IPC, pstConn, pvUser);
  if (DM_CONN_ID_INVALID == pstConn->u64ConnID)
  {
    dm__ipc_close_conn_inner(pstConn, DM_BUSY);
    if (NULL != pstUp->pfOnOpenFail)
    {
      pstUp->pfOnOpenFail(DM_LINK_PROTO_IPC, DM_BUSY, pvUser);
    }
    return;
  }
  pstConn->u8Opened = 1u;
  if (0u != pstConn->stRx.u8Closing)
  {
    return;
  }
  iRc = dm_read_start((dm_stream_st *)&pstConn->stPipe, dm__ipc_on_alloc, dm__ipc_on_read);
  if (DM_SUCCESS != iRc)
  {
    dm__ipc_close_conn_inner(pstConn, iRc);
  }
  return;
}

static int dm__ipc_dial(dm_io dm_loop_st *pstLoop, dm_in const char *pcAddr, dm_in uint16 u16Port,
                        dm_in const dm_link_proto_up_st *pstUp, dm_in void *pvUser)
{
  dm__ipc_conn_st *pstConn = NULL;
  dm__ipc_dial_st *pstDial = NULL;
  int iRc = DM_SUCCESS;

  (void)u16Port;
  if ((NULL == pstLoop) || (NULL == pcAddr) || ('\0' == pcAddr[0]) || (NULL == pstUp))
  {
    return DM_LINK_ERR_ARG;
  }
  pstConn = (dm__ipc_conn_st *)dm_malloc_tag(sizeof(dm__ipc_conn_st), DM_MEM_TAG_LINK_CONN);
  pstDial = (dm__ipc_dial_st *)dm_malloc_tag(sizeof(dm__ipc_dial_st), DM_MEM_TAG_LINK_CONN);
  if ((NULL == pstConn) || (NULL == pstDial))
  {
    dm_free_tag(pstConn);
    dm_free_tag(pstDial);
    return DM_ALLOC;
  }
  memset(pstConn, 0, sizeof(*pstConn));
  memset(pstDial, 0, sizeof(*pstDial));
  pstConn->pstUp = pstUp;
  pstDial->pstConn = pstConn;
  pstDial->pvUser = pvUser;

  iRc = dm_pipe_init(pstLoop, &pstConn->stPipe, 0);
  if (DM_SUCCESS != iRc)
  {
    dm_free_tag(pstConn);
    dm_free_tag(pstDial);
    return iRc;
  }
  dm_pipe_connect(&pstDial->stReq, &pstConn->stPipe, pcAddr, dm__ipc_on_dial);
  return DM_SUCCESS;
}

static int dm__ipc_send(dm_io void *pvProtoConn, dm_in const dm_link_out_msg_st *pstOut)
{
  dm__ipc_conn_st *pstConn = (dm__ipc_conn_st *)pvProtoConn;
  if ((NULL == pstConn) || (0u != pstConn->stRx.u8Closing))
  {
    return DM_LINK_ERR_STATE;
  }
  return dm__stream_send_msg((dm_stream_st *)&pstConn->stPipe, pstOut);
}

static void dm__ipc_close_conn(dm_io void *pvProtoConn)
{
  dm__ipc_close_conn_inner((dm__ipc_conn_st *)pvProtoConn, DM_SUCCESS);
  return;
}

static void dm__ipc_stop_ep(dm_io void *pvEp)
{
  dm__ipc_ep_st *pstEp = (dm__ipc_ep_st *)pvEp;
  if (NULL == pstEp)
  {
    return;
  }
#if defined(_WIN32)
  if (0u != pstEp->u8WinCustom)
  {
    dm__ipc_win_stop_ep(pstEp);
    return;
  }
#endif
  if (!dm_is_closing((dm_handle_st *)&pstEp->stServer))
  {
    dm_close((dm_handle_st *)&pstEp->stServer, dm__ipc_on_ep_close);
  }
  return;
}

int dm__link_ipc_register(void)
{
  static const dm_link_proto_st s_stIpcProto = {
      DM_LINK_PROTO_IPC,  "ipc",           dm__ipc_listen, dm__ipc_dial, dm__ipc_send,
      dm__ipc_close_conn, dm__ipc_stop_ep,
  };
  return dm_link_proto_register(&s_stIpcProto);
}
