/**
 ******************************************************************************
 * @file    gather.c
 * @brief   dm 第 3 层通用 N:1 汇聚服务实现（共享单 timer + 侵入式等待链 + 重入安全）。
 ******************************************************************************
 */

#define DM_LOG_MOD "gather"
#include <dm/gather.h>
#include <dm.h>
#include <dm/list.h>
#include <dm/log.h>
#include <dm/mem.h>

#include <string.h> /* memset / memcpy */

#define DM__GATHER_ST_IDLE 0u
#define DM__GATHER_ST_COLLECTING 1u
#define DM__GATHER_ST_EMITTING 2u
#define DM__GATHER_ST_DONE 3u

struct dm_gather
{
  dm_list_node_st stWaitNode;   /* 挂在模块共享等待链 g_stGatherWaitList */
  uint64 u64DeadlineMs;         /* 当前批次到期单调时间戳（ms） */
  dm_gather_done_cb pfOnDone;   /* 批次交付回调 */
  void *pvUser;                 /* 业务上下文 */
  dm_gather_item_st *pastItems; /* 条目数组（按需扩容，交付时整块摘到栈局部） */
  uint32 u32Count;              /* 当前已攒条数 */
  uint32 u32Cap;                /* pastItems 当前容量 */
  uint32 u32MaxItems;           /* 单批最大条数 */
  uint32 u32Bytes;              /* 当前已攒载荷总字节 */
  uint32 u32MaxBytes;           /* 单批最大载荷总字节 */
  uint32 u32TimeoutMs;          /* 窗口超时毫秒（0=不限时） */
  uint8 u8Mode;                 /* DM_GATHER_ONCE / DM_GATHER_WINDOW */
  uint8 u8Dedup;                /* 是否按 u64Key 覆盖去重 */
  uint8 u8State;                /* IDLE / COLLECTING / EMITTING / DONE */
  uint8 u8InWaitList;           /* 1=当前挂在等待链 */
  uint8 u8DestroyPending;       /* 1=回调内重入调用了 destroy，回调返回后立刻释放 */
};

static dm_timer_st *g_pstGatherTimer = NULL;
static dm_list_st g_stGatherWaitList;
static uint8 g_u8GatherListInit = 0u;

static void dm__gather_on_timer(dm_in dm_timer_st *pstTimer);

static void dm__gather_on_timer_close(dm_in dm_handle_st *pstHandle)
{
  dm_free_tag(pstHandle);
  return;
}

static void dm__gather_ensure_list(void)
{
  if (0u == g_u8GatherListInit)
  {
    dm_list_init(&g_stGatherWaitList);
    g_u8GatherListInit = 1u;
  }
  return;
}

static void dm__gather_free_items(dm_io dm_gather_item_st *pastItems, dm_in uint32 u32Count)
{
  uint32 u32I = 0u;

  if (NULL == pastItems)
  {
    return;
  }
  for (u32I = 0u; u32I < u32Count; u32I++)
  {
    if (NULL != pastItems[u32I].pu8Data)
    {
      dm_free_tag((void *)pastItems[u32I].pu8Data);
    }
  }
  dm_free_tag(pastItems);
  return;
}

/* 刷新唯一共享定时器：等待链空则停表（0 CPU 唤醒），非空则按最近到期点定时 */
static void dm__gather_timer_refresh(void)
{
  dm_loop_st *pstLoop = dm_default_loop();
  dm_list_node_st *pstNode = NULL;
  uint64 u64Now = 0u;
  uint64 u64Min = 0u;
  int iHasMin = 0;

  dm__gather_ensure_list();
  if (dm_list_is_empty(&g_stGatherWaitList))
  {
    if (NULL != g_pstGatherTimer)
    {
      (void)dm_timer_stop(g_pstGatherTimer);
    }
    return;
  }
  if (NULL == g_pstGatherTimer)
  {
    g_pstGatherTimer = (dm_timer_st *)dm_malloc_tag(sizeof(dm_timer_st), DM_MEM_TAG_UV_TIMER);
    if (NULL == g_pstGatherTimer)
    {
      return;
    }
    if (DM_SUCCESS != dm_timer_init(pstLoop, g_pstGatherTimer))
    {
      DM_LOG_ERROR("gather: shared timer init failed");
      dm_free_tag(g_pstGatherTimer);
      g_pstGatherTimer = NULL;
      return;
    }
  }

  DM_LIST_FOREACH(&g_stGatherWaitList, pstNode)
  {
    dm_gather_t *pstG = DM_LIST_ENTRY(pstNode, dm_gather_t, stWaitNode);
    if ((!iHasMin) || (pstG->u64DeadlineMs < u64Min))
    {
      u64Min = pstG->u64DeadlineMs;
      iHasMin = 1;
    }
  }
  u64Now = dm_now(pstLoop);
  {
    uint64 u64Delay = (u64Min > u64Now) ? (u64Min - u64Now) : 0u;
    (void)dm_timer_start(g_pstGatherTimer, dm__gather_on_timer, u64Delay, 0u);
  }
  return;
}

static void dm__gather_wait_detach(dm_io dm_gather_t *pstG)
{
  if (0u != pstG->u8InWaitList)
  {
    dm_list_del_node(&pstG->stWaitNode);
    dm_list_node_init(&pstG->stWaitNode);
    pstG->u8InWaitList = 0u;
  }
  return;
}

static void dm__gather_emit(dm_io dm_gather_t *pstG, dm_in int bTimedOut)
{
  int iTimedOut = bTimedOut;

  if (NULL == pstG)
  {
    return;
  }
  /* WINDOW 模式下若 pfOnDone 回调内重入 push 再次凑满整批，持续循环交付防止永久卡死 DM_BUSY */
  while (pstG->u32Count > 0u)
  {
    dm_gather_item_st *pastItems = NULL;
    uint32 u32Count = 0u;

    /* 交付前先摘等待链、把条目数组移至栈局部并清零原表，彻底免疫回调重入 */
    dm__gather_wait_detach(pstG);
    dm__gather_timer_refresh();

    pastItems = pstG->pastItems;
    u32Count = pstG->u32Count;
    pstG->pastItems = NULL;
    pstG->u32Count = 0u;
    pstG->u32Cap = 0u;
    pstG->u32Bytes = 0u;
    pstG->u8State = DM__GATHER_ST_EMITTING;

    pstG->pfOnDone(pastItems, u32Count, iTimedOut, pstG->pvUser);
    dm__gather_free_items(pastItems, u32Count);

    if (0u != pstG->u8DestroyPending)
    {
      dm__gather_wait_detach(pstG);
      dm__gather_free_items(pstG->pastItems, pstG->u32Count);
      dm_free_tag(pstG);
      dm__gather_timer_refresh();
      return;
    }
    if ((uint8)DM_GATHER_ONCE == pstG->u8Mode)
    {
      pstG->u8State = DM__GATHER_ST_DONE;
      return;
    }
    if (pstG->u32Count < pstG->u32MaxItems)
    {
      pstG->u8State = (pstG->u32Count > 0u) ? DM__GATHER_ST_COLLECTING : DM__GATHER_ST_IDLE;
      return;
    }
    iTimedOut = 0;
  }
  return;
}

static void dm__gather_on_timer(dm_in dm_timer_st *pstTimer)
{
  uint64 u64Now = dm_now(dm_default_loop());

  (void)pstTimer;
  dm__gather_ensure_list();
  /* 每触发一次回调都可能销毁兄弟汇聚器，故每次从链表头重新摘取 1 个已到期实例 */
  for (;;)
  {
    dm_list_node_st *pstNode = NULL;
    dm_gather_t *pstDue = NULL;

    DM_LIST_FOREACH(&g_stGatherWaitList, pstNode)
    {
      dm_gather_t *pstCand = DM_LIST_ENTRY(pstNode, dm_gather_t, stWaitNode);
      if (u64Now >= pstCand->u64DeadlineMs)
      {
        pstDue = pstCand;
        break;
      }
    }
    if (NULL == pstDue)
    {
      break;
    }
    dm__gather_emit(pstDue, 1);
  }
  dm__gather_timer_refresh();
  return;
}

static int dm__gather_ensure_cap(dm_io dm_gather_t *pstG)
{
  uint32 u32NewCap = 0u;
  dm_gather_item_st *pastNew = NULL;

  if (pstG->u32Count < pstG->u32Cap)
  {
    return DM_SUCCESS;
  }
  u32NewCap = (0u == pstG->u32Cap) ? 4u : (pstG->u32Cap * 2u);
  if (u32NewCap > pstG->u32MaxItems)
  {
    u32NewCap = pstG->u32MaxItems;
  }
  pastNew = (dm_gather_item_st *)dm_realloc_tag(pstG->pastItems,
                                                (size_t)u32NewCap * sizeof(dm_gather_item_st));
  if (NULL == pastNew)
  {
    if (NULL == pstG->pastItems)
    {
      pastNew = (dm_gather_item_st *)dm_malloc_tag((size_t)u32NewCap * sizeof(dm_gather_item_st),
                                                   DM_MEM_TAG_SERVICE_GATHER);
    }
    if (NULL == pastNew)
    {
      return DM_ALLOC;
    }
  }
  pstG->pastItems = pastNew;
  pstG->u32Cap = u32NewCap;
  return DM_SUCCESS;
}

static int dm__gather_replace_key(dm_io dm_gather_t *pstG, dm_in uint64 u64Key,
                                  dm_in const void *pvData, dm_in uint32 u32Len)
{
  uint32 u32I = 0u;

  for (u32I = 0u; u32I < pstG->u32Count; u32I++)
  {
    uint32 u32BaseBytes = 0u;
    uint8 *pu8Copy = NULL;

    if (pstG->pastItems[u32I].u64Key != u64Key)
    {
      continue;
    }
    u32BaseBytes = pstG->u32Bytes - pstG->pastItems[u32I].u32Len;
    if (u32Len > (pstG->u32MaxBytes - u32BaseBytes))
    {
      return DM_OVERFLOW;
    }
    if (u32Len > 0u)
    {
      pu8Copy = (uint8 *)dm_malloc_tag((size_t)u32Len, DM_MEM_TAG_SERVICE_GATHER);
      if (NULL == pu8Copy)
      {
        return DM_ALLOC;
      }
      memcpy(pu8Copy, pvData, (size_t)u32Len);
    }
    if (NULL != pstG->pastItems[u32I].pu8Data)
    {
      dm_free_tag((void *)pstG->pastItems[u32I].pu8Data);
    }
    pstG->pastItems[u32I].pu8Data = pu8Copy;
    pstG->pastItems[u32I].u32Len = u32Len;
    pstG->u32Bytes = u32BaseBytes + u32Len;
    return 1; /* 命中覆盖 */
  }
  return 0; /* 未命中，继续走追加路径 */
}

dm_gather_t *dm_gather_create(dm_in const dm_gather_opt_st *pstOpt)
{
  dm_gather_t *pstG = NULL;

  if ((NULL == pstOpt) || (NULL == pstOpt->pfOnDone))
  {
    return NULL;
  }
  if ((pstOpt->u8Mode > (uint8)DM_GATHER_WINDOW) || (0u == pstOpt->u32MaxItems) ||
      (pstOpt->u32MaxItems > DM_GATHER_MAX_ITEMS_LIMIT))
  {
    return NULL;
  }
  dm__gather_ensure_list();
  pstG = (dm_gather_t *)dm_malloc_tag(sizeof(dm_gather_t), DM_MEM_TAG_SERVICE_GATHER);
  if (NULL == pstG)
  {
    return NULL;
  }
  memset(pstG, 0, sizeof(*pstG));
  dm_list_node_init(&pstG->stWaitNode);
  pstG->pfOnDone = pstOpt->pfOnDone;
  pstG->pvUser = pstOpt->pvUser;
  pstG->u32MaxItems = pstOpt->u32MaxItems;
  pstG->u32MaxBytes =
      (0u != pstOpt->u32MaxBytes) ? pstOpt->u32MaxBytes : DM_GATHER_MAX_BYTES_DEFAULT;
  pstG->u32TimeoutMs = pstOpt->u32TimeoutMs;
  pstG->u8Mode = pstOpt->u8Mode;
  pstG->u8Dedup = (0u != pstOpt->bDedupByKey) ? 1u : 0u;
  pstG->u8State = DM__GATHER_ST_IDLE;
  return pstG;
}

int dm_gather_push(dm_io dm_gather_t *pstG, dm_in uint64 u64Key, dm_in const void *pvData,
                   dm_in uint32 u32Len)
{
  uint8 *pu8Copy = NULL;
  int iRc = DM_SUCCESS;

  if ((NULL == pstG) || ((u32Len > 0u) && (NULL == pvData)))
  {
    return DM_INVALID;
  }
  if ((0u != pstG->u8DestroyPending) || (DM__GATHER_ST_DONE == pstG->u8State) ||
      ((DM__GATHER_ST_EMITTING == pstG->u8State) && ((uint8)DM_GATHER_ONCE == pstG->u8Mode)))
  {
    return DM_BUSY;
  }
  if (0u != pstG->u8Dedup)
  {
    iRc = dm__gather_replace_key(pstG, u64Key, pvData, u32Len);
    if (iRc < 0)
    {
      return iRc;
    }
    if (1 == iRc)
    {
      return DM_SUCCESS;
    }
  }
  if (pstG->u32Count >= pstG->u32MaxItems)
  {
    return DM_BUSY;
  }
  if (u32Len > (pstG->u32MaxBytes - pstG->u32Bytes))
  {
    return DM_OVERFLOW;
  }
  if (0u == pstG->u32Cap)
  {
    uint32 u32InitCap = (pstG->u32MaxItems < 4u) ? pstG->u32MaxItems : 4u;
    pstG->pastItems = (dm_gather_item_st *)dm_malloc_tag(
        (size_t)u32InitCap * sizeof(dm_gather_item_st), DM_MEM_TAG_SERVICE_GATHER);
    if (NULL == pstG->pastItems)
    {
      return DM_ALLOC;
    }
    pstG->u32Cap = u32InitCap;
  }
  else
  {
    iRc = dm__gather_ensure_cap(pstG);
    if (DM_SUCCESS != iRc)
    {
      return iRc;
    }
  }
  if (u32Len > 0u)
  {
    pu8Copy = (uint8 *)dm_malloc_tag((size_t)u32Len, DM_MEM_TAG_SERVICE_GATHER);
    if (NULL == pu8Copy)
    {
      return DM_ALLOC;
    }
    memcpy(pu8Copy, pvData, (size_t)u32Len);
  }
  pstG->pastItems[pstG->u32Count].u64Key = u64Key;
  pstG->pastItems[pstG->u32Count].pu8Data = pu8Copy;
  pstG->pastItems[pstG->u32Count].u32Len = u32Len;
  pstG->u32Count++;
  pstG->u32Bytes += u32Len;
  if (DM__GATHER_ST_EMITTING != pstG->u8State)
  {
    pstG->u8State = DM__GATHER_ST_COLLECTING;
  }

  if ((pstG->u32Count >= pstG->u32MaxItems) && (DM__GATHER_ST_EMITTING != pstG->u8State))
  {
    dm__gather_emit(pstG, 0);
    return DM_SUCCESS;
  }
  if ((pstG->u32TimeoutMs > 0u) && (0u == pstG->u8InWaitList))
  {
    pstG->u64DeadlineMs = dm_now(dm_default_loop()) + (uint64)pstG->u32TimeoutMs;
    dm_list_add_tail(&g_stGatherWaitList, &pstG->stWaitNode);
    pstG->u8InWaitList = 1u;
    dm__gather_timer_refresh();
  }
  return DM_SUCCESS;
}

void dm_gather_flush(dm_io dm_gather_t *pstG)
{
  if ((NULL == pstG) || (0u == pstG->u32Count) || (DM__GATHER_ST_EMITTING == pstG->u8State) ||
      (DM__GATHER_ST_DONE == pstG->u8State))
  {
    return;
  }
  dm__gather_emit(pstG, 0);
  return;
}

void dm_gather_destroy(dm_io dm_gather_t *pstG)
{
  if (NULL == pstG)
  {
    return;
  }
  if (DM__GATHER_ST_EMITTING == pstG->u8State)
  {
    pstG->u8DestroyPending = 1u;
    return;
  }
  dm__gather_wait_detach(pstG);
  dm__gather_timer_refresh();
  dm__gather_free_items(pstG->pastItems, pstG->u32Count);
  dm_free_tag(pstG);
  return;
}

void dm_gather_fini(void)
{
  if (0u != g_u8GatherListInit)
  {
    dm_list_node_st *pstNode = NULL;
    dm_list_node_st *pstNext = NULL;

    DM_LIST_FOREACH_SAFE(&g_stGatherWaitList, pstNode, pstNext)
    {
      dm_gather_t *pstG = DM_LIST_ENTRY(pstNode, dm_gather_t, stWaitNode);
      dm__gather_wait_detach(pstG);
    }
  }
  if (NULL != g_pstGatherTimer)
  {
    dm_timer_st *pstTimer = g_pstGatherTimer;
    g_pstGatherTimer = NULL;
    (void)dm_timer_stop(pstTimer);
    dm_close((dm_handle_st *)pstTimer, dm__gather_on_timer_close);
  }
  return;
}
