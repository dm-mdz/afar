/**
 ******************************************************************************
 * @file    proc_ext.c
 * @brief   DM 跨平台高级子进程与交互式 PTY 公共层实现（状态机、背压、共享单定时器与线程护栏）。
 *          本文件严禁出现任何 OS 平台宏或 OS 头文件，全部平台差异隔离在 src/plat/{posix,win}/。
 ******************************************************************************
 */

#define DM_LOG_MOD "proc_ext"
#include "proc_ext_internal.h"
#include <dm/proc_ext.h>
#include <dm/pty.h>
#include <dm.h>
#include <dm/list.h>
#include <dm/log.h>
#include <dm/mem.h>

#include <string.h> /* memcpy / memmove / memset */

/* ============================ 常量与状态定义 ============================ */

#define DM__PROC_WATCH_INTERVAL_MS 10u
#define DM__PROC_TX_MAX_BYTES (256u * 1024u)
#define DM__PROC_NS_PER_MS 1000000ull
#define DM__PROC_READ_MAX_LOOPS 16u

#define DM__TIMER_ST_CLOSED 0u
#define DM__TIMER_ST_OPEN 1u
#define DM__TIMER_ST_CLOSING 2u

typedef enum dm__proc_state
{
  DM__PROC_ST_RUNNING = 0,
  DM__PROC_ST_STOPPING = 1,
  DM__PROC_ST_KILLING = 2
} dm__proc_state_et;

/* ============================ 内部对象结构 ============================ */

typedef struct dm__tx_queue
{
  uint8 *pu8Buf; /* 动态待发缓冲（空闲时为 NULL） */
  uint32 u32Off; /* 已发送偏移 */
  uint32 u32Len; /* 总有效字节数 */
  uint32 u32Cap; /* 已分配容量 */
  int iMemTag;   /* 内存统计标签 */
} dm__tx_queue_st;

typedef struct dm__stream dm__stream_st;

typedef int (*dm__plat_read_fn)(dm_io void *pvHandle, dm_out uint8 *pu8Buf, dm_in uint32 u32Cap,
                                dm_out uint32 *pu32ReadOut, dm_out bool_t *pbEofOut);
typedef int (*dm__plat_write_fn)(dm_io void *pvHandle, dm_in const uint8 *pu8Data,
                                 dm_in uint32 u32Len, dm_out uint32 *pu32WrittenOut);
typedef int (*dm__plat_try_wait_fn)(dm_io void *pvHandle, dm_out bool_t *pbExitedOut,
                                    dm_out int *piExitCodeOut, dm_out int *piSigOut);
typedef void (*dm__plat_close_fn)(dm_io void *pvHandle);
typedef int (*dm__plat_kill_fn)(dm_io void *pvHandle);
typedef void (*dm__stream_hook_fn)(dm_io dm__stream_st *pstStream, dm_in uint64 u64Now);

typedef struct dm__stream_ops
{
  dm__plat_read_fn pfRead;
  dm__plat_write_fn pfWrite;
  dm__plat_try_wait_fn pfTryWait;
  dm__plat_close_fn pfClose;
  dm__plat_kill_fn pfKill;
  dm__stream_hook_fn pfOnRead;
  dm__stream_hook_fn pfPreWait;
} dm__stream_ops_st;

struct dm__stream
{
  dm_list_node_st stNode; /* 挂在 g_stStreamList */
  const dm__stream_ops_st *pstOps;
  void *pvPlat;           /* 平台句柄 */
  int iPid;               /* 系统 PID */
  dm_proc_out_cb pfOut;   /* 输出回调 */
  dm_proc_exit_cb pfExit; /* 退出回调 */
  void *pvUser;           /* 用户上下文 */
  dm__tx_queue_st stTx;   /* 写背压队列 */
  bool_t bExited;         /* 是否已退出 */
  bool_t bExitNotified;   /* pfExit 是否已触发 */
  bool_t bInList;         /* 是否挂在链表中 */
  bool_t bInCallback;     /* 是否正处于回调内（重入保护） */
  bool_t bFreePending;    /* 回调内重入调用了 free/close */
};

struct dm_proc
{
  dm__stream_st stBase;     /* 必须位于首成员以支持统一释放 */
  dm__proc_state_et eState; /* 运行/停止/强杀状态 */
  uint32 u32SilenceMs;      /* 无输出静默超时（0=关闭） */
  uint32 u32GraceMs;        /* 优雅停止宽限毫秒 */
  uint64 u64LastOutMs;      /* 最近一次收到输出的单调毫秒 */
  uint64 u64StopStartMs;    /* 进入 STOPPING 的单调毫秒 */
};

struct dm_pty
{
  dm__stream_st stBase; /* 必须位于首成员以支持统一释放 */
};

/* ============================ 模块共享单定时器 ============================ */

static dm_timer_st g_stWatchTimer;
static uint8 g_u8TimerState = DM__TIMER_ST_CLOSED;
static dm_list_st g_stStreamList;
static uint8 g_u8ListInited = 0u;
static uint32 g_u32WatchIterDepth = 0u;

static void dm__watch_on_timer(dm_in dm_timer_st *pstTimer);
static void dm__watch_timer_sync(void);

static uint64 dm__proc_now_ms(void)
{
  return dm_hrtime() / DM__PROC_NS_PER_MS;
}

static void dm__list_ensure(void)
{
  if (0u == g_u8ListInited)
  {
    dm_list_init(&g_stStreamList);
    g_u8ListInited = 1u;
  }
  return;
}

static bool_t dm__list_has_active(void)
{
  dm__list_ensure();
  return dm_list_is_empty(&g_stStreamList) ? DM_FALSE : DM_TRUE;
}

static void dm__watch_on_timer_close(dm_in dm_handle_st *pstHandle)
{
  (void)pstHandle;
  g_u8TimerState = DM__TIMER_ST_CLOSED;
  if (DM_TRUE == dm__list_has_active())
  {
    dm__watch_timer_sync();
  }
  return;
}

static void dm__watch_timer_sync(void)
{
  dm_loop_st *pstLoop = dm_default_loop();
  bool_t bNeed = dm__list_has_active();

  if (DM_TRUE == bNeed)
  {
    if (DM__TIMER_ST_CLOSED == g_u8TimerState)
    {
      if (DM_SUCCESS != dm_timer_init(pstLoop, &g_stWatchTimer))
      {
        DM_LOG_ERROR("proc_ext: shared timer init failed");
        return;
      }
      g_u8TimerState = DM__TIMER_ST_OPEN;
      (void)dm_timer_start(&g_stWatchTimer, dm__watch_on_timer, DM__PROC_WATCH_INTERVAL_MS,
                           DM__PROC_WATCH_INTERVAL_MS);
    }
    else if ((DM__TIMER_ST_OPEN == g_u8TimerState) &&
             (0 == dm_is_active((const dm_handle_st *)&g_stWatchTimer)))
    {
      (void)dm_timer_start(&g_stWatchTimer, dm__watch_on_timer, DM__PROC_WATCH_INTERVAL_MS,
                           DM__PROC_WATCH_INTERVAL_MS);
    }
    return;
  }

  if (DM__TIMER_ST_OPEN == g_u8TimerState)
  {
    (void)dm_timer_stop(&g_stWatchTimer);
    if (0 == dm_is_closing((const dm_handle_st *)&g_stWatchTimer))
    {
      g_u8TimerState = DM__TIMER_ST_CLOSING;
      dm_close((dm_handle_st *)&g_stWatchTimer, dm__watch_on_timer_close);
    }
  }
  return;
}

/* ============================ 背压写队列辅助 ============================ */

static void dm__tx_reset(dm_io dm__tx_queue_st *pstTx)
{
  if (NULL != pstTx->pu8Buf)
  {
    dm_free_tag(pstTx->pu8Buf);
    pstTx->pu8Buf = NULL;
  }
  pstTx->u32Off = 0u;
  pstTx->u32Len = 0u;
  pstTx->u32Cap = 0u;
  return;
}

static uint32 dm__tx_pending(dm_in const dm__tx_queue_st *pstTx)
{
  if (pstTx->u32Len <= pstTx->u32Off)
  {
    return 0u;
  }
  return pstTx->u32Len - pstTx->u32Off;
}

static int dm__tx_append(dm_io dm__tx_queue_st *pstTx, dm_in const uint8 *pu8Data,
                         dm_in uint32 u32Len)
{
  uint32 u32Pend = dm__tx_pending(pstTx);
  uint32 u32Need = 0u;
  uint8 *pu8New = NULL;

  if (0u == u32Len)
  {
    return DM_OK;
  }
  if ((u32Len > DM__PROC_TX_MAX_BYTES) || (u32Pend > (DM__PROC_TX_MAX_BYTES - u32Len)))
  {
    return DM_BUSY;
  }
  if (pstTx->u32Off > 0u)
  {
    if (u32Pend > 0u)
    {
      memmove(pstTx->pu8Buf, pstTx->pu8Buf + pstTx->u32Off, (size_t)u32Pend);
    }
    pstTx->u32Off = 0u;
    pstTx->u32Len = u32Pend;
  }
  u32Need = pstTx->u32Len + u32Len;
  if (u32Need > pstTx->u32Cap)
  {
    uint32 u32NewCap = (0u == pstTx->u32Cap) ? 1024u : pstTx->u32Cap;
    while (u32NewCap < u32Need)
    {
      if (u32NewCap >= (DM__PROC_TX_MAX_BYTES / 2u))
      {
        u32NewCap = DM__PROC_TX_MAX_BYTES;
        break;
      }
      u32NewCap *= 2u;
    }
    if (NULL == pstTx->pu8Buf)
    {
      pu8New = (uint8 *)dm_malloc_tag((size_t)u32NewCap, pstTx->iMemTag);
    }
    else
    {
      pu8New = (uint8 *)dm_realloc_tag(pstTx->pu8Buf, (size_t)u32NewCap);
    }
    if (NULL == pu8New)
    {
      return DM_ALLOC;
    }
    pstTx->pu8Buf = pu8New;
    pstTx->u32Cap = u32NewCap;
  }
  memcpy(pstTx->pu8Buf + pstTx->u32Len, pu8Data, (size_t)u32Len);
  pstTx->u32Len += u32Len;
  return DM_OK;
}

static int dm__tx_flush(dm_io dm__tx_queue_st *pstTx, dm_io void *pvHandle,
                        dm_in dm__plat_write_fn pfWrite)
{
  uint32 u32Pend = dm__tx_pending(pstTx);
  uint32 u32Written = 0u;
  int iRc = DM_OK;

  if ((0u == u32Pend) || (NULL == pvHandle))
  {
    return DM_OK;
  }
  iRc = pfWrite(pvHandle, pstTx->pu8Buf + pstTx->u32Off, u32Pend, &u32Written);
  if (u32Written > 0u)
  {
    pstTx->u32Off += u32Written;
    if (pstTx->u32Off >= pstTx->u32Len)
    {
      dm__tx_reset(pstTx);
    }
  }
  return iRc;
}

/* ============================ 统一流对象驱动 ============================ */

static void dm__proc_on_read(dm_io dm__stream_st *pstStream, dm_in uint64 u64Now)
{
  dm_proc_st *pstProc = (dm_proc_st *)pstStream;

  pstProc->u64LastOutMs = u64Now;
  return;
}

static void dm__proc_pre_wait(dm_io dm__stream_st *pstStream, dm_in uint64 u64Now)
{
  dm_proc_st *pstProc = (dm_proc_st *)pstStream;
  bool_t bStopExpired = ((DM__PROC_ST_STOPPING == pstProc->eState) &&
                         ((u64Now - pstProc->u64StopStartMs) >= (uint64)pstProc->u32GraceMs));
  bool_t bSilenceExpired =
      ((DM__PROC_ST_RUNNING == pstProc->eState) && (pstProc->u32SilenceMs > 0u) &&
       ((u64Now - pstProc->u64LastOutMs) >= (uint64)pstProc->u32SilenceMs));

  if ((DM_TRUE == bStopExpired) || (DM_TRUE == bSilenceExpired))
  {
    pstProc->eState = DM__PROC_ST_KILLING;
    (void)dm__plat_proc_kill(pstStream->pvPlat);
  }
  return;
}

static const dm__stream_ops_st g_stProcOps = {
    dm__plat_proc_read, dm__plat_proc_write, dm__plat_proc_try_wait, dm__plat_proc_close,
    dm__plat_proc_kill, dm__proc_on_read,    dm__proc_pre_wait,
};

static const dm__stream_ops_st g_stPtyOps = {
    dm__plat_pty_read,
    dm__plat_pty_write,
    dm__plat_pty_try_wait,
    dm__plat_pty_close,
    NULL,
    NULL,
    NULL,
};

static void dm__stream_destroy_now(dm_io dm__stream_st *pstStream)
{
  if (DM_TRUE == pstStream->bInList)
  {
    dm_list_del_node(&pstStream->stNode);
    pstStream->bInList = DM_FALSE;
  }
  if (NULL != pstStream->pvPlat)
  {
    pstStream->pstOps->pfClose(pstStream->pvPlat);
    pstStream->pvPlat = NULL;
  }
  dm__tx_reset(&pstStream->stTx);
  dm_free_tag(pstStream);
  return;
}

static void dm__stream_emit_exit(dm_io dm__stream_st *pstStream, dm_in int iExitCode,
                                 dm_in int iSig)
{
  dm_proc_exit_cb pfExit = pstStream->pfExit;
  void *pvUser = pstStream->pvUser;

  pstStream->bExited = DM_TRUE;
  pstStream->iPid = 0;
  dm__tx_reset(&pstStream->stTx);
  if ((0u == g_u32WatchIterDepth) && (DM_TRUE == pstStream->bInList))
  {
    dm_list_del_node(&pstStream->stNode);
    pstStream->bInList = DM_FALSE;
  }
  if ((DM_FALSE == pstStream->bExitNotified) && (NULL != pfExit))
  {
    pstStream->bExitNotified = DM_TRUE;
    pstStream->bInCallback = DM_TRUE;
    pfExit(iExitCode, iSig, pvUser);
    pstStream->bInCallback = DM_FALSE;
  }
  return;
}

static bool_t dm__stream_drain_output(dm_io dm__stream_st *pstStream, dm_in uint64 u64Now)
{
  uint8 au8Buf[DM_PROC_READ_CHUNK_BYTES];
  uint32 u32Loops = 0u;
  bool_t bEof = DM_FALSE;

  for (u32Loops = 0u; u32Loops < DM__PROC_READ_MAX_LOOPS; u32Loops++)
  {
    uint32 u32Read = 0u;
    int iRc = DM_OK;

    if (NULL == pstStream->pvPlat)
    {
      return DM_TRUE;
    }
    iRc = pstStream->pstOps->pfRead(pstStream->pvPlat, au8Buf, (uint32)sizeof(au8Buf), &u32Read,
                                    &bEof);
    if (u32Read > 0u)
    {
      if (NULL != pstStream->pstOps->pfOnRead)
      {
        pstStream->pstOps->pfOnRead(pstStream, u64Now);
      }
      if (NULL != pstStream->pfOut)
      {
        pstStream->bInCallback = DM_TRUE;
        pstStream->pfOut(au8Buf, u32Read, pstStream->pvUser);
        pstStream->bInCallback = DM_FALSE;
        if (DM_TRUE == pstStream->bFreePending)
        {
          return DM_TRUE;
        }
      }
    }
    if ((DM_OK != iRc) || (DM_TRUE == bEof) || (0u == u32Read))
    {
      break;
    }
  }
  return bEof;
}

static void dm__stream_tick_one(dm_io dm__stream_st *pstStream, dm_in uint64 u64Now)
{
  bool_t bExited = DM_FALSE;
  int iExitCode = 0;
  int iSig = 0;

  if ((NULL == pstStream->pvPlat) || (DM_TRUE == pstStream->bFreePending) ||
      (DM_TRUE == pstStream->bExited))
  {
    return;
  }
  (void)dm__tx_flush(&pstStream->stTx, pstStream->pvPlat, pstStream->pstOps->pfWrite);
  (void)dm__stream_drain_output(pstStream, u64Now);
  if (DM_TRUE == pstStream->bFreePending)
  {
    return;
  }
  if (NULL != pstStream->pstOps->pfPreWait)
  {
    pstStream->pstOps->pfPreWait(pstStream, u64Now);
  }
  if (DM_OK == pstStream->pstOps->pfTryWait(pstStream->pvPlat, &bExited, &iExitCode, &iSig))
  {
    if (DM_TRUE == bExited)
    {
      (void)dm__stream_drain_output(pstStream, u64Now);
      if (DM_TRUE == pstStream->bFreePending)
      {
        return;
      }
      dm__stream_emit_exit(pstStream, iExitCode, iSig);
    }
  }
  return;
}

static int dm__stream_write(dm_io dm__stream_st *pstStream, dm_in const void *pvData,
                            dm_in uint32 u32Len, dm_in bool_t bAllowWrite)
{
  const uint8 *pu8Bytes = (const uint8 *)pvData;
  uint32 u32Written = 0u;
  int iRc = DM_OK;

  if ((NULL == pstStream) || ((u32Len > 0u) && (NULL == pvData)))
  {
    return DM_INVALID;
  }
  if (0u == u32Len)
  {
    return DM_OK;
  }
  if ((DM_FALSE == bAllowWrite) || (DM_TRUE == pstStream->bExited) || (NULL == pstStream->pvPlat))
  {
    return DM_IO;
  }
  if (0u == dm__tx_pending(&pstStream->stTx))
  {
    iRc = pstStream->pstOps->pfWrite(pstStream->pvPlat, pu8Bytes, u32Len, &u32Written);
    if (DM_OK != iRc)
    {
      return iRc;
    }
    if (u32Written >= u32Len)
    {
      return DM_OK;
    }
    pu8Bytes += u32Written;
    u32Len -= u32Written;
  }
  return dm__tx_append(&pstStream->stTx, pu8Bytes, u32Len);
}

static void dm__stream_free(dm_io dm__stream_st *pstStream)
{
  if ((DM_TRUE == pstStream->bInCallback) ||
      ((g_u32WatchIterDepth > 0u) && (DM_TRUE == pstStream->bInList)))
  {
    pstStream->bFreePending = DM_TRUE;
    if ((NULL != pstStream->pstOps->pfKill) && (NULL != pstStream->pvPlat))
    {
      (void)pstStream->pstOps->pfKill(pstStream->pvPlat);
    }
    return;
  }
  dm__stream_destroy_now(pstStream);
  dm__watch_timer_sync();
  return;
}

static void dm__stream_attach(dm_io dm__stream_st *pstStream, dm_in const dm__stream_ops_st *pstOps,
                              dm_io void *pvPlat, dm_in int iPid, dm_in int iMemTag)
{
  pstStream->pstOps = pstOps;
  pstStream->pvPlat = pvPlat;
  pstStream->iPid = iPid;
  pstStream->stTx.iMemTag = iMemTag;

  dm__list_ensure();
  dm_list_add_tail(&g_stStreamList, &pstStream->stNode);
  pstStream->bInList = DM_TRUE;
  dm__watch_timer_sync();
  return;
}

static void dm__watch_sweep_pending(void)
{
  dm_list_node_st *pstNode = NULL;
  dm_list_node_st *pstNext = NULL;

  DM_LIST_FOREACH_SAFE(&g_stStreamList, pstNode, pstNext)
  {
    dm__stream_st *pstStream = DM_LIST_ENTRY(pstNode, dm__stream_st, stNode);
    if (DM_TRUE == pstStream->bFreePending)
    {
      dm__stream_destroy_now(pstStream);
    }
    else if (DM_TRUE == pstStream->bExited)
    {
      dm_list_del_node(&pstStream->stNode);
      pstStream->bInList = DM_FALSE;
    }
  }
  return;
}

static void dm__watch_on_timer(dm_in dm_timer_st *pstTimer)
{
  uint64 u64Now = dm__proc_now_ms();
  dm_list_node_st *pstNode = NULL;
  dm_list_node_st *pstNext = NULL;

  (void)pstTimer;
  dm__list_ensure();

  g_u32WatchIterDepth++;
  pstNode = g_stStreamList.stHead.pstNext;
  while (pstNode != &g_stStreamList.stHead)
  {
    dm__stream_st *pstStream = DM_LIST_ENTRY(pstNode, dm__stream_st, stNode);
    pstNext = pstNode->pstNext;
    dm__stream_tick_one(pstStream, u64Now);
    pstNode = pstNext;
  }
  g_u32WatchIterDepth--;

  if (0u == g_u32WatchIterDepth)
  {
    dm__watch_sweep_pending();
    dm__watch_timer_sync();
  }
  return;
}

/* ============================ 公开 API：进程扩展 ============================ */

static dm_once_t g_stProcTagsOnce = DM_ONCE_INIT;

static void dm__proc_tags_init_once(void)
{
  dm_mem_tag_name(DM_MEM_TAG_PROC_EXT, "ext.proc");
  dm_mem_tag_name(DM_MEM_TAG_PTY, "ext.pty");
  return;
}

static void dm__proc_tags_register(void)
{
  dm_once(&g_stProcTagsOnce, dm__proc_tags_init_once);
  return;
}

void dm_proc_cancel_set(dm_io dm_proc_cancel_st *pstCancel)
{
  if (NULL == pstCancel)
  {
    return;
  }
  dm__plat_cancel_set(pstCancel);
  return;
}

void dm_proc_cancel_reset(dm_io dm_proc_cancel_st *pstCancel)
{
  if (NULL == pstCancel)
  {
    return;
  }
  dm__plat_cancel_reset(pstCancel);
  return;
}

bool_t dm_proc_cancel_is_set(dm_in const dm_proc_cancel_st *pstCancel)
{
  if (NULL == pstCancel)
  {
    return DM_FALSE;
  }
  return dm__plat_cancel_is_set(pstCancel);
}

int dm_proc_run_isolated(dm_in const dm_proc_opt_st *pstOpt, dm_out char *pcOut, dm_in size_t uCap,
                         dm_out size_t *puOutLen, dm_out dm_proc_res_st *pstRes)
{
  dm_proc_opt_st stEff;

  dm__proc_tags_register();
  if (DM_TRUE == dm_in_loop())
  {
    DM_LOG_ERROR("proc_ext: dm_proc_run_isolated forbidden on main loop thread");
    return DM_PERM;
  }
  if ((NULL == pstOpt) || (NULL == pstOpt->pcExe) || ('\0' == pstOpt->pcExe[0]) || (NULL == pstRes))
  {
    return DM_INVALID;
  }
  if ((uCap > 0u) && (NULL == pcOut))
  {
    return DM_INVALID;
  }

  memset(pstRes, 0, sizeof(*pstRes));
  if (NULL != puOutLen)
  {
    *puOutLen = 0u;
  }
  if (DM_TRUE == dm_proc_cancel_is_set(pstOpt->pstCancel))
  {
    pstRes->bCancelled = DM_TRUE;
    if ((NULL != pcOut) && (uCap > 0u))
    {
      pcOut[0] = '\0';
    }
    return DM_CANCELLED;
  }

  stEff = *pstOpt;
  if (0u == stEff.u32TimeoutMs)
  {
    stEff.u32TimeoutMs = DM_PROC_DEFAULT_TIMEOUT_MS;
  }
  if (0u == stEff.u32MaxOutBytes)
  {
    stEff.u32MaxOutBytes = DM_PROC_DEFAULT_MAX_OUT;
  }
  return dm__plat_proc_run_isolated(&stEff, pcOut, uCap, puOutLen, pstRes);
}

int dm_proc_spawn(dm_in const dm_proc_opt_st *pstOpt, dm_in dm_proc_out_cb pfOut,
                  dm_in dm_proc_exit_cb pfExit, dm_io void *pvUser, dm_out dm_proc_st **ppstOut)
{
  dm_proc_st *pstProc = NULL;
  void *pvPlat = NULL;
  int iPid = 0;
  int iRc = DM_FAILD;

  dm__proc_tags_register();
  if ((NULL == pstOpt) || (NULL == pstOpt->pcExe) || ('\0' == pstOpt->pcExe[0]) ||
      (NULL == ppstOut))
  {
    return DM_INVALID;
  }
  *ppstOut = NULL;

  pstProc = (dm_proc_st *)dm_calloc_tag(1u, sizeof(dm_proc_st), DM_MEM_TAG_PROC_EXT);
  if (NULL == pstProc)
  {
    return DM_ALLOC;
  }

  iRc = dm__plat_proc_spawn(pstOpt, &pvPlat, &iPid);
  if (DM_OK != iRc)
  {
    dm_free_tag(pstProc);
    return iRc;
  }

  pstProc->stBase.pfOut = pfOut;
  pstProc->stBase.pfExit = pfExit;
  pstProc->stBase.pvUser = pvUser;
  pstProc->eState = DM__PROC_ST_RUNNING;
  pstProc->u32SilenceMs = pstOpt->u32SilenceMs;
  pstProc->u64LastOutMs = dm__proc_now_ms();
  dm__stream_attach(&pstProc->stBase, &g_stProcOps, pvPlat, iPid, DM_MEM_TAG_PROC_EXT);

  *ppstOut = pstProc;
  return DM_OK;
}

int dm_proc_write(dm_io dm_proc_st *pstProc, dm_in const void *pvData, dm_in uint32 u32Len)
{
  bool_t bRunning =
      ((NULL != pstProc) && (DM__PROC_ST_RUNNING == pstProc->eState)) ? DM_TRUE : DM_FALSE;

  return dm__stream_write((NULL != pstProc) ? &pstProc->stBase : NULL, pvData, u32Len, bRunning);
}

int dm_proc_pid(dm_in const dm_proc_st *pstProc)
{
  if ((NULL == pstProc) || (DM_TRUE == pstProc->stBase.bExited))
  {
    return 0;
  }
  return pstProc->stBase.iPid;
}

bool_t dm_proc_is_alive(dm_in int iPid)
{
  if (iPid <= 0)
  {
    return DM_FALSE;
  }
  return dm__plat_proc_is_alive(iPid);
}

int dm_proc_start_ms(dm_in int iPid, dm_out uint64 *pu64StartMsOut)
{
  if ((iPid <= 0) || (NULL == pu64StartMsOut))
  {
    return DM_INVALID;
  }
  *pu64StartMsOut = 0u;
  return dm__plat_proc_start_ms(iPid, pu64StartMsOut);
}

int dm_proc_stop(dm_io dm_proc_st *pstProc, dm_in uint32 u32GraceMs)
{
  if (NULL == pstProc)
  {
    return DM_INVALID;
  }
  if ((DM_TRUE == pstProc->stBase.bExited) || (NULL == pstProc->stBase.pvPlat))
  {
    return DM_OK;
  }
  if (0u == u32GraceMs)
  {
    pstProc->eState = DM__PROC_ST_KILLING;
    return dm__plat_proc_kill(pstProc->stBase.pvPlat);
  }
  if (DM__PROC_ST_RUNNING == pstProc->eState)
  {
    pstProc->eState = DM__PROC_ST_STOPPING;
    pstProc->u32GraceMs = u32GraceMs;
    pstProc->u64StopStartMs = dm__proc_now_ms();
    return dm__plat_proc_term(pstProc->stBase.pvPlat);
  }
  return DM_OK;
}

int dm_proc_kill_tree(dm_in int iPid)
{
  if (iPid <= 1)
  {
    return DM_INVALID;
  }
  return dm__plat_proc_kill_tree(iPid);
}

void dm_proc_free(dm_io dm_proc_st *pstProc)
{
  if (NULL == pstProc)
  {
    return;
  }
  dm__stream_free(&pstProc->stBase);
  return;
}

/* ============================ 公开 API：伪终端 PTY ============================ */

static int dm__pty_validate_size(dm_in uint16 u16Cols, dm_in uint16 u16Rows,
                                 dm_in bool_t bAllowZero, dm_out uint16 *pu16OutCols,
                                 dm_out uint16 *pu16OutRows)
{
  uint16 u16C = u16Cols;
  uint16 u16R = u16Rows;

  if ((DM_TRUE == bAllowZero) && (0u == u16C))
  {
    u16C = (uint16)DM_PTY_DEFAULT_COLS;
  }
  if ((DM_TRUE == bAllowZero) && (0u == u16R))
  {
    u16R = (uint16)DM_PTY_DEFAULT_ROWS;
  }
  if ((u16C < DM_PTY_COLS_MIN) || (u16C > DM_PTY_COLS_MAX) || (u16R < DM_PTY_ROWS_MIN) ||
      (u16R > DM_PTY_ROWS_MAX))
  {
    return DM_RANGE;
  }
  *pu16OutCols = u16C;
  *pu16OutRows = u16R;
  return DM_OK;
}

int dm_pty_open(dm_in const dm_pty_opt_st *pstOpt, dm_in dm_proc_out_cb pfOut,
                dm_in dm_proc_exit_cb pfExit, dm_io void *pvUser, dm_out dm_pty_st **ppstOut)
{
  dm_pty_opt_st stDef;
  const dm_pty_opt_st *pstUse = pstOpt;
  dm_pty_st *pstPty = NULL;
  void *pvPlat = NULL;
  uint16 u16Cols = 0u;
  uint16 u16Rows = 0u;
  int iPid = 0;
  int iRc = DM_FAILD;

  dm__proc_tags_register();
  if (NULL == ppstOut)
  {
    return DM_INVALID;
  }
  *ppstOut = NULL;

  memset(&stDef, 0, sizeof(stDef));
  if (NULL == pstUse)
  {
    pstUse = &stDef;
  }
  iRc = dm__pty_validate_size(pstUse->u16Cols, pstUse->u16Rows, DM_TRUE, &u16Cols, &u16Rows);
  if (DM_OK != iRc)
  {
    return iRc;
  }

  pstPty = (dm_pty_st *)dm_calloc_tag(1u, sizeof(dm_pty_st), DM_MEM_TAG_PTY);
  if (NULL == pstPty)
  {
    return DM_ALLOC;
  }

  iRc = dm__plat_pty_open(pstUse, u16Cols, u16Rows, &pvPlat, &iPid);
  if (DM_OK != iRc)
  {
    dm_free_tag(pstPty);
    return iRc;
  }

  pstPty->stBase.pfOut = pfOut;
  pstPty->stBase.pfExit = pfExit;
  pstPty->stBase.pvUser = pvUser;
  dm__stream_attach(&pstPty->stBase, &g_stPtyOps, pvPlat, iPid, DM_MEM_TAG_PTY);

  *ppstOut = pstPty;
  return DM_OK;
}

int dm_pty_write(dm_io dm_pty_st *pstPty, dm_in const void *pvData, dm_in uint32 u32Len)
{
  return dm__stream_write((NULL != pstPty) ? &pstPty->stBase : NULL, pvData, u32Len, DM_TRUE);
}

int dm_pty_resize(dm_io dm_pty_st *pstPty, dm_in uint16 u16Cols, dm_in uint16 u16Rows)
{
  uint16 u16C = 0u;
  uint16 u16R = 0u;
  int iRc = DM_OK;

  if (NULL == pstPty)
  {
    return DM_INVALID;
  }
  iRc = dm__pty_validate_size(u16Cols, u16Rows, DM_FALSE, &u16C, &u16R);
  if (DM_OK != iRc)
  {
    return iRc;
  }
  if ((DM_TRUE == pstPty->stBase.bExited) || (NULL == pstPty->stBase.pvPlat))
  {
    return DM_IO;
  }
  return dm__plat_pty_resize(pstPty->stBase.pvPlat, u16C, u16R);
}

int dm_pty_pid(dm_in const dm_pty_st *pstPty)
{
  if ((NULL == pstPty) || (DM_TRUE == pstPty->stBase.bExited))
  {
    return 0;
  }
  return pstPty->stBase.iPid;
}

int dm_pty_close(dm_io dm_pty_st *pstPty)
{
  if (NULL == pstPty)
  {
    return DM_INVALID;
  }
  dm__stream_free(&pstPty->stBase);
  return DM_OK;
}
