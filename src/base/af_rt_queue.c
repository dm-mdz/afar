/**
 * @file    af_rt_queue.c
 * @brief   af_rt MPSC 异步队列、事件发布订阅总线与防 UAF 单调 ID 定时器。
 */
#include "base/af_rt_int.h"

#include <dm/mem.h>

#include <stdatomic.h>
#include <string.h>

#define AF_RT_Q_REG_MAX 256u
#define AF_RT_EV_SUB_MAX 128u

typedef struct af__rt_qreg { uint uiLinkID; af_rt_msg_cb pfCb; bool_t bUsed; } af__rt_qreg_st;
typedef struct af__rt_ev_sub { uint uiEventID; af_rt_msg_cb pfCb; bool_t bUsed; } af__rt_ev_sub_st;

typedef struct af__rt_qnode {
  struct af__rt_qnode *pstNext;
  uint uiLinkID;
  uint32 u32Len;
  uint8 u8Src;
  uint8 au8Pad[15];
  uint8 au8Data[];
} af__rt_qnode_st;

typedef struct af__rt_timer_node {
  dm_timer_st stTimer;
  struct af__rt_timer_node *pstNext;
  uint32 u32Id;
  uint uiLinkID;
  uint64 u64Tag;
  bool_t bRepeat;
  bool_t bCanceled;
  bool_t bClosing;
} af__rt_timer_node_st;

typedef struct af__rt_queue_state {
  dm_loop_st *pstLoop;
  dm_async_st stAsync;
  dm_mutex_t stLock;
  af__rt_qnode_st *pstHead;
  af__rt_qnode_st *pstTail;
  af__rt_timer_node_st *pstTimers;
  af__rt_qreg_st astRegs[AF_RT_Q_REG_MAX];
  af__rt_ev_sub_st astSubs[AF_RT_EV_SUB_MAX];
  uint32 u32NextTimerId;
  atomic_int aLockInited;
  bool_t bAsyncInited;
  bool_t bAsyncArmed;
} af__rt_queue_state_st;

static af__rt_queue_state_st g_stQ;

static void af__rt_ev_dispatch(uint uiEventID, uint8 *pu8Data, uint32 u32Len) {
  af_rt_msg_cb apfSnap[AF_RT_EV_SUB_MAX];
  af_rt_msg_st stMsg;
  uint uiCnt = 0u, uiIdx = 0u;

  for (uiIdx = 0u; uiIdx < AF_RT_EV_SUB_MAX; uiIdx++) {
    if (g_stQ.astSubs[uiIdx].bUsed && (g_stQ.astSubs[uiIdx].uiEventID == uiEventID)) {
      apfSnap[uiCnt++] = g_stQ.astSubs[uiIdx].pfCb;
    }
  }
  for (uiIdx = 0u; uiIdx < uiCnt; uiIdx++) {
    memset(&stMsg, 0, sizeof(stMsg));
    stMsg.uiLinkID = uiEventID; stMsg.pu8Data = pu8Data;
    stMsg.u32Len = u32Len; stMsg.u8Src = (uint8)AF_RT_SRC_EVENT;
    (void)apfSnap[uiIdx](&stMsg);
  }
}

static void af__rt_drain_queue(void) {
  af__rt_qnode_st *pstBatch = NULL, *pstCur = NULL, *pstNext = NULL;
  af_rt_msg_st stMsg;

  dm_mutex_lock(&g_stQ.stLock);
  pstBatch = g_stQ.pstHead;
  g_stQ.pstHead = NULL;
  g_stQ.pstTail = NULL;
  dm_mutex_unlock(&g_stQ.stLock);

  for (pstCur = pstBatch; NULL != pstCur; pstCur = pstNext) {
    pstNext = pstCur->pstNext;
    if ((uint8)AF_RT_SRC_EVENT == pstCur->u8Src) {
      af__rt_ev_dispatch(pstCur->uiLinkID, (pstCur->u32Len > 0u) ? pstCur->au8Data : NULL, pstCur->u32Len);
    } else {
      memset(&stMsg, 0, sizeof(stMsg));
      stMsg.uiLinkID = pstCur->uiLinkID; stMsg.u32Len = pstCur->u32Len;
      stMsg.pu8Data = (pstCur->u32Len > 0u) ? pstCur->au8Data : NULL;
      stMsg.u8Src = pstCur->u8Src;
      (void)af_rt__queue_dispatch(&stMsg);
    }
    dm_free_tag(pstCur);
  }
}

static void af__rt_on_async(dm_async_st *pstAsync) {
  (void)pstAsync; af__rt_drain_queue(); af_rt__on_quit_wakeup();
}

static int af__rt_enqueue(uint uiLinkID, uint8 u8Src, const void *pvData, uint32 u32Len) {
  af__rt_qnode_st *pstNode = NULL;
  bool_t bArmed = DM_FALSE;

  if ((u32Len > 0u) && (NULL == pvData)) { return DM_INVALID; }
  if (0 == atomic_load(&g_stQ.aLockInited)) { return AF_ERR_SHUTTING_DOWN; }
  pstNode = (af__rt_qnode_st *)dm_malloc_tag(sizeof(*pstNode) + (size_t)u32Len + 1u, AF_TAG_RT);
  if (NULL == pstNode) { return DM_ALLOC; }
  pstNode->pstNext = NULL; pstNode->uiLinkID = uiLinkID;
  pstNode->u32Len = u32Len; pstNode->u8Src = u8Src;
  if (u32Len > 0u) { memcpy(pstNode->au8Data, pvData, (size_t)u32Len); }
  pstNode->au8Data[u32Len] = 0u;

  dm_mutex_lock(&g_stQ.stLock);
  bArmed = g_stQ.bAsyncArmed;
  if (bArmed) {
    if (NULL == g_stQ.pstTail) { g_stQ.pstHead = pstNode; g_stQ.pstTail = pstNode; }
    else { g_stQ.pstTail->pstNext = pstNode; g_stQ.pstTail = pstNode; }
    (void)dm_async_send(&g_stQ.stAsync);
  }
  dm_mutex_unlock(&g_stQ.stLock);
  if (!bArmed) { dm_free_tag(pstNode); return AF_ERR_SHUTTING_DOWN; }
  return DM_SUCCESS;
}

static void af__rt_on_timer_closed(dm_handle_st *pstHandle) {
  if ((NULL != pstHandle) && (NULL != pstHandle->data)) { dm_free_tag(pstHandle->data); }
}

static void af__rt_timer_close_once(af__rt_timer_node_st *pstNode) {
  if ((NULL == pstNode) || pstNode->bClosing) { return; }
  pstNode->bClosing = DM_TRUE;
  (void)dm_timer_stop(&pstNode->stTimer);
  dm_close((dm_handle_st *)&pstNode->stTimer, af__rt_on_timer_closed);
}

static void af__rt_timer_unlink(af__rt_timer_node_st *pstTarget) {
  af__rt_timer_node_st **ppCur = &g_stQ.pstTimers;

  while (NULL != *ppCur) {
    if (*ppCur == pstTarget) { *ppCur = pstTarget->pstNext; pstTarget->pstNext = NULL; return; }
    ppCur = &(*ppCur)->pstNext;
  }
}

static void af__rt_on_timer_fire(dm_timer_st *pstHandle) {
  af__rt_timer_node_st *pstNode = NULL;
  af_rt_msg_st stMsg;

  if ((NULL == pstHandle) || (NULL == pstHandle->data)) { return; }
  pstNode = (af__rt_timer_node_st *)pstHandle->data;
  if (pstNode->bCanceled || pstNode->bClosing) { return; }

  memset(&stMsg, 0, sizeof(stMsg));
  stMsg.uiLinkID = pstNode->uiLinkID;
  stMsg.u8Src = (uint8)AF_RT_SRC_TIMER;
  stMsg.u64Tag = pstNode->u64Tag;
  if (!pstNode->bRepeat) {
    pstNode->bCanceled = DM_TRUE;
    af__rt_timer_unlink(pstNode);
    af__rt_timer_close_once(pstNode);
  }
  (void)af_rt__queue_dispatch(&stMsg);
}

int af_rt__queue_init(dm_io dm_loop_st *pstLoop) {
  int iRc = DM_SUCCESS;

  memset(&g_stQ, 0, sizeof(g_stQ));
  g_stQ.pstLoop = pstLoop;
  g_stQ.u32NextTimerId = 1u;
  iRc = dm_mutex_init(&g_stQ.stLock);
  if (DM_SUCCESS != iRc) { return iRc; }
  atomic_store(&g_stQ.aLockInited, 1);
  iRc = dm_async_init(pstLoop, &g_stQ.stAsync, af__rt_on_async);
  if (DM_SUCCESS != iRc) { return iRc; }
  g_stQ.bAsyncInited = DM_TRUE;
  dm_mutex_lock(&g_stQ.stLock);
  g_stQ.bAsyncArmed = DM_TRUE;
  dm_mutex_unlock(&g_stQ.stLock);
  return DM_SUCCESS;
}

void af_rt__queue_wake(void) {
  if (0 == atomic_load(&g_stQ.aLockInited)) { return; }
  dm_mutex_lock(&g_stQ.stLock);
  if (g_stQ.bAsyncArmed) { (void)dm_async_send(&g_stQ.stAsync); }
  dm_mutex_unlock(&g_stQ.stLock);
}

int af_rt__queue_dispatch(dm_io af_rt_msg_st *pstMsg) {
  uint uiIdx = 0u;

  if (NULL == pstMsg) { return DM_INVALID; }
  for (uiIdx = 0u; uiIdx < AF_RT_Q_REG_MAX; uiIdx++) {
    if (g_stQ.astRegs[uiIdx].bUsed && (g_stQ.astRegs[uiIdx].uiLinkID == pstMsg->uiLinkID)) {
      return g_stQ.astRegs[uiIdx].pfCb(pstMsg);
    }
  }
  return DM_NOT_FOUND;
}

void af_rt__timers_stop(void) {
  af__rt_timer_node_st *pstCur = g_stQ.pstTimers;
  af__rt_timer_node_st *pstNext = NULL;

  g_stQ.pstTimers = NULL;
  for (; NULL != pstCur; pstCur = pstNext) {
    pstNext = pstCur->pstNext;
    pstCur->pstNext = NULL;
    pstCur->bCanceled = DM_TRUE;
    af__rt_timer_close_once(pstCur);
  }
}

void af_rt__queue_stop(void) {
  if (0 != atomic_load(&g_stQ.aLockInited)) {
    af__rt_drain_queue();
    dm_mutex_lock(&g_stQ.stLock);
    g_stQ.bAsyncArmed = DM_FALSE;
    dm_mutex_unlock(&g_stQ.stLock);
  }
  if (g_stQ.bAsyncInited) {
    if (!dm_is_closing((dm_handle_st *)&g_stQ.stAsync)) { dm_close((dm_handle_st *)&g_stQ.stAsync, NULL); }
    g_stQ.bAsyncInited = DM_FALSE;
  }
}

void af_rt__queue_fini(void) {
  af__rt_qnode_st *pstCur = NULL;
  af__rt_qnode_st *pstNext = NULL;

  if (0 != atomic_load(&g_stQ.aLockInited)) {
    atomic_store(&g_stQ.aLockInited, 0);
    dm_mutex_lock(&g_stQ.stLock);
    pstCur = g_stQ.pstHead;
    g_stQ.pstHead = NULL;
    g_stQ.pstTail = NULL;
    dm_mutex_unlock(&g_stQ.stLock);
    for (; NULL != pstCur; pstCur = pstNext) { pstNext = pstCur->pstNext; dm_free_tag(pstCur); }
    dm_mutex_destroy(&g_stQ.stLock);
  }
  memset(g_stQ.astRegs, 0, sizeof(g_stQ.astRegs));
  memset(g_stQ.astSubs, 0, sizeof(g_stQ.astSubs));
  g_stQ.pstLoop = NULL;
}

int af_rt_queue_reg(dm_in uint uiLinkID, dm_in af_rt_msg_cb pfCb) {
  uint uiIdx = 0u;
  uint uiFree = AF_RT_Q_REG_MAX;

  if (NULL == pfCb) { return DM_INVALID; }
  for (uiIdx = 0u; uiIdx < AF_RT_Q_REG_MAX; uiIdx++) {
    if (g_stQ.astRegs[uiIdx].bUsed) {
      if (g_stQ.astRegs[uiIdx].uiLinkID == uiLinkID) { return DM_EXISTS; }
    } else if (AF_RT_Q_REG_MAX == uiFree) {
      uiFree = uiIdx;
    }
  }
  if (AF_RT_Q_REG_MAX == uiFree) { return DM_RANGE; }
  g_stQ.astRegs[uiFree].uiLinkID = uiLinkID;
  g_stQ.astRegs[uiFree].pfCb = pfCb;
  g_stQ.astRegs[uiFree].bUsed = DM_TRUE;
  return DM_SUCCESS;
}

bool_t af_rt_queue_has(dm_in uint uiLinkID) {
  uint uiIdx = 0u;

  for (uiIdx = 0u; uiIdx < AF_RT_Q_REG_MAX; uiIdx++) {
    if (g_stQ.astRegs[uiIdx].bUsed && (g_stQ.astRegs[uiIdx].uiLinkID == uiLinkID)) { return DM_TRUE; }
  }
  return DM_FALSE;
}

int af_rt_post_async(dm_in uint uiLinkID, dm_in const void *pvData, dm_in uint32 u32Len) {
  return af__rt_enqueue(uiLinkID, (uint8)AF_RT_SRC_LOCAL, pvData, u32Len);
}

int af_rt_ev_sub(dm_in uint uiEventID, dm_in af_rt_msg_cb pfCb) {
  uint uiIdx = 0u;
  uint uiFree = AF_RT_EV_SUB_MAX;

  if (NULL == pfCb) { return DM_INVALID; }
  for (uiIdx = 0u; uiIdx < AF_RT_EV_SUB_MAX; uiIdx++) {
    if (g_stQ.astSubs[uiIdx].bUsed) {
      if ((g_stQ.astSubs[uiIdx].uiEventID == uiEventID) && (g_stQ.astSubs[uiIdx].pfCb == pfCb)) { return DM_EXISTS; }
    } else if (AF_RT_EV_SUB_MAX == uiFree) {
      uiFree = uiIdx;
    }
  }
  if (AF_RT_EV_SUB_MAX == uiFree) { return DM_RANGE; }
  g_stQ.astSubs[uiFree].uiEventID = uiEventID;
  g_stQ.astSubs[uiFree].pfCb = pfCb;
  g_stQ.astSubs[uiFree].bUsed = DM_TRUE;
  return DM_SUCCESS;
}

int af_rt_ev_unsub(dm_in uint uiEventID, dm_in af_rt_msg_cb pfCb) {
  uint uiIdx = 0u;

  if (NULL == pfCb) { return DM_INVALID; }
  for (uiIdx = 0u; uiIdx < AF_RT_EV_SUB_MAX; uiIdx++) {
    if (g_stQ.astSubs[uiIdx].bUsed && (g_stQ.astSubs[uiIdx].uiEventID == uiEventID) &&
        (g_stQ.astSubs[uiIdx].pfCb == pfCb)) {
      g_stQ.astSubs[uiIdx].bUsed = DM_FALSE;
      g_stQ.astSubs[uiIdx].pfCb = NULL;
      return DM_SUCCESS;
    }
  }
  return DM_NOT_FOUND;
}

int af_rt_ev_pub(dm_in uint uiEventID, dm_in const void *pvData, dm_in uint32 u32Len) {
  if (af_rt_is_quitting()) { return AF_ERR_SHUTTING_DOWN; }
  return af__rt_enqueue(uiEventID, (uint8)AF_RT_SRC_EVENT, pvData, u32Len);
}

int af_rt_ev_pub_sync(dm_in uint uiEventID, dm_in const void *pvData, dm_in uint32 u32Len) {
  uint8 *pu8Copy = NULL;

  if (!dm_in_loop()) { return AF_ERR_WRONG_THREAD; }
  if (af_rt_is_quitting()) { return AF_ERR_SHUTTING_DOWN; }
  if ((u32Len > 0u) && (NULL == pvData)) { return DM_INVALID; }
  if (u32Len > 0u) {
    pu8Copy = (uint8 *)dm_malloc_tag((size_t)u32Len + 1u, AF_TAG_RT);
    if (NULL == pu8Copy) { return DM_ALLOC; }
    memcpy(pu8Copy, pvData, (size_t)u32Len);
    pu8Copy[u32Len] = 0u;
  }
  af__rt_ev_dispatch(uiEventID, pu8Copy, u32Len);
  if (NULL != pu8Copy) { dm_free_tag(pu8Copy); }
  return DM_SUCCESS;
}

int af_rt_timer_add(dm_in uint32 u32DelayMs, dm_in uint32 u32RepeatMs, dm_in uint uiLinkID,
                    dm_in uint64 u64Tag, dm_out uint32 *pu32Timer) {
  af__rt_timer_node_st *pstNode = NULL;
  int iRc = DM_SUCCESS;

  if (!dm_in_loop()) { return AF_ERR_WRONG_THREAD; }
  if (af_rt_is_quitting()) { return AF_ERR_SHUTTING_DOWN; }
  if ((NULL == pu32Timer) || (NULL == g_stQ.pstLoop)) { return DM_INVALID; }
  pstNode = (af__rt_timer_node_st *)dm_calloc_tag(1u, sizeof(*pstNode), AF_TAG_RT);
  if (NULL == pstNode) { return DM_ALLOC; }
  iRc = dm_timer_init(g_stQ.pstLoop, &pstNode->stTimer);
  if (DM_SUCCESS != iRc) { dm_free_tag(pstNode); return iRc; }
  pstNode->stTimer.data = pstNode;
  pstNode->u32Id = g_stQ.u32NextTimerId++;
  if (0u == g_stQ.u32NextTimerId) { g_stQ.u32NextTimerId = 1u; }
  pstNode->uiLinkID = uiLinkID;
  pstNode->u64Tag = u64Tag;
  pstNode->bRepeat = (u32RepeatMs > 0u) ? DM_TRUE : DM_FALSE;
  iRc = dm_timer_start(&pstNode->stTimer, af__rt_on_timer_fire, (uint64)u32DelayMs, (uint64)u32RepeatMs);
  if (DM_SUCCESS != iRc) { af__rt_timer_close_once(pstNode); return iRc; }
  pstNode->pstNext = g_stQ.pstTimers;
  g_stQ.pstTimers = pstNode;
  *pu32Timer = pstNode->u32Id;
  return DM_SUCCESS;
}

int af_rt_timer_del(dm_in uint32 u32Timer) {
  af__rt_timer_node_st *pstCur = g_stQ.pstTimers;

  if (!dm_in_loop()) { return AF_ERR_WRONG_THREAD; }
  if (0u == u32Timer) { return DM_INVALID; }
  for (; NULL != pstCur; pstCur = pstCur->pstNext) {
    if (pstCur->u32Id == u32Timer) {
      pstCur->bCanceled = DM_TRUE;
      af__rt_timer_unlink(pstCur);
      af__rt_timer_close_once(pstCur);
      return DM_SUCCESS;
    }
  }
  return DM_NOT_FOUND;
}
