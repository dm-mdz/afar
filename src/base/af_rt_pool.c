/**
 * @file    af_rt_pool.c
 * @brief   af_rt 3 车道固定线程池（DEFAULT / DB 严格 FIFO 串行 / HEAVY）。
 */
#include "base/af_rt_int.h"

#include <dm/mem.h>

#include <stdatomic.h>
#include <string.h>

#define AF_RT_LANE_THREADS_MAX 16u
#define AF_RT_LANE_QCAP_DEFAULT 4096u

typedef struct af__rt_task {
  struct af__rt_task *pstNext;
  af_rt_work_cb pfWork;
  af_rt_after_cb pfAfter;
  void *pvArg;
  int iStatus;
} af__rt_task_st;

typedef struct af__rt_lane {
  dm_mutex_t stLock;
  dm_cond_t stCond;
  dm_thread_t aThreads[AF_RT_LANE_THREADS_MAX];
  af__rt_task_st *pstHead;
  af__rt_task_st *pstTail;
  uint32 u32Queued;
  uint32 u32QueueCap;
  uint16 u16LiveThreads;
  uint16 u16BusyThreads;
  uint16 u16ThreadCnt;
  uint64 u64DoneCount;
  bool_t bLockInited;
  bool_t bCondInited;
  bool_t bStop;
} af__rt_lane_st;

typedef struct af__rt_pool_state {
  af__rt_lane_st astLanes[AF_LANE_MAX];
  dm_async_st stDoneAsync;
  dm_mutex_t stDoneLock;
  af__rt_task_st *pstDoneHead;
  af__rt_task_st *pstDoneTail;
  bool_t bDoneLockInited;
  bool_t bAsyncInited;
  bool_t bAsyncArmed;
  atomic_int aRunning;
} af__rt_pool_state_st;

static af_rt_lane_cfg_st g_astLaneCfgs[AF_LANE_MAX] = {
  { 1u, 4u, 0u, AF_RT_LANE_QCAP_DEFAULT },
  { 1u, 1u, 0u, AF_RT_LANE_QCAP_DEFAULT },
  { 1u, 3u, 0u, AF_RT_LANE_QCAP_DEFAULT }
};

static af__rt_pool_state_st g_stPool;

static void af__pool_push_done(af__rt_task_st *pstTask) {
  dm_mutex_lock(&g_stPool.stDoneLock);
  pstTask->pstNext = NULL;
  if (NULL == g_stPool.pstDoneTail) {
    g_stPool.pstDoneHead = pstTask;
    g_stPool.pstDoneTail = pstTask;
  } else {
    g_stPool.pstDoneTail->pstNext = pstTask;
    g_stPool.pstDoneTail = pstTask;
  }
  if (g_stPool.bAsyncArmed) { (void)dm_async_send(&g_stPool.stDoneAsync); }
  dm_mutex_unlock(&g_stPool.stDoneLock);
}

static void af__pool_worker(void *pvArg) {
  af__rt_lane_st *pstLane = (af__rt_lane_st *)pvArg;
  af__rt_task_st *pstTask = NULL;

  for (;;) {
    dm_mutex_lock(&pstLane->stLock);
    while ((NULL == pstLane->pstHead) && !pstLane->bStop) {
      dm_cond_wait(&pstLane->stCond, &pstLane->stLock);
    }
    if ((NULL == pstLane->pstHead) && pstLane->bStop) {
      dm_mutex_unlock(&pstLane->stLock);
      return;
    }
    pstTask = pstLane->pstHead;
    pstLane->pstHead = pstTask->pstNext;
    if (NULL == pstLane->pstHead) { pstLane->pstTail = NULL; }
    pstTask->pstNext = NULL;
    pstLane->u32Queued--;
    pstLane->u16BusyThreads++;
    dm_mutex_unlock(&pstLane->stLock);

    if (NULL != pstTask->pfWork) { pstTask->pfWork(pstTask->pvArg); }
    pstTask->iStatus = DM_SUCCESS;

    dm_mutex_lock(&pstLane->stLock);
    pstLane->u16BusyThreads--;
    pstLane->u64DoneCount++;
    dm_mutex_unlock(&pstLane->stLock);

    af__pool_push_done(pstTask);
  }
}

static void af__pool_drain_done(void) {
  af__rt_task_st *pstBatch = NULL;
  af__rt_task_st *pstCur = NULL;
  af__rt_task_st *pstNext = NULL;

  if (!g_stPool.bDoneLockInited) { return; }
  dm_mutex_lock(&g_stPool.stDoneLock);
  pstBatch = g_stPool.pstDoneHead;
  g_stPool.pstDoneHead = NULL;
  g_stPool.pstDoneTail = NULL;
  dm_mutex_unlock(&g_stPool.stDoneLock);

  for (pstCur = pstBatch; NULL != pstCur; pstCur = pstNext) {
    pstNext = pstCur->pstNext;
    if (NULL != pstCur->pfAfter) { pstCur->pfAfter(pstCur->pvArg, pstCur->iStatus); }
    dm_free_tag(pstCur);
  }
}

static void af__pool_on_async(dm_async_st *pstAsync) {
  (void)pstAsync;
  af__pool_drain_done();
}

static int af__pool_init_lane(af__rt_lane_st *pstLane, const af_rt_lane_cfg_st *pstCfg) {
  uint16 u16Cnt = (pstCfg->u16MaxThreads > 0u) ? pstCfg->u16MaxThreads : 1u;
  uint16 u16Idx = 0u;
  int iRc = DM_SUCCESS;

  iRc = dm_mutex_init(&pstLane->stLock);
  if (DM_SUCCESS != iRc) { return iRc; }
  pstLane->bLockInited = DM_TRUE;
  iRc = dm_cond_init(&pstLane->stCond);
  if (DM_SUCCESS != iRc) { return iRc; }
  pstLane->bCondInited = DM_TRUE;
  pstLane->u32QueueCap = (pstCfg->u32QueueCap > 0u) ? pstCfg->u32QueueCap : AF_RT_LANE_QCAP_DEFAULT;

  if (u16Cnt > AF_RT_LANE_THREADS_MAX) { u16Cnt = AF_RT_LANE_THREADS_MAX; }
  for (u16Idx = 0u; u16Idx < u16Cnt; u16Idx++) {
    iRc = dm_thread_create(&pstLane->aThreads[u16Idx], af__pool_worker, pstLane);
    if (DM_SUCCESS != iRc) { return iRc; }
    pstLane->u16ThreadCnt++;
    dm_mutex_lock(&pstLane->stLock);
    pstLane->u16LiveThreads++;
    dm_mutex_unlock(&pstLane->stLock);
  }
  return DM_SUCCESS;
}

int af_rt__pool_init(dm_io dm_loop_st *pstLoop) {
  int iLane = 0;
  int iRc = DM_SUCCESS;

  memset(&g_stPool, 0, sizeof(g_stPool));
  iRc = dm_mutex_init(&g_stPool.stDoneLock);
  if (DM_SUCCESS != iRc) { return iRc; }
  g_stPool.bDoneLockInited = DM_TRUE;
  iRc = dm_async_init(pstLoop, &g_stPool.stDoneAsync, af__pool_on_async);
  if (DM_SUCCESS != iRc) { return iRc; }
  g_stPool.bAsyncInited = DM_TRUE;
  dm_mutex_lock(&g_stPool.stDoneLock);
  g_stPool.bAsyncArmed = DM_TRUE;
  dm_mutex_unlock(&g_stPool.stDoneLock);

  for (iLane = 0; iLane < (int)AF_LANE_MAX; iLane++) {
    iRc = af__pool_init_lane(&g_stPool.astLanes[iLane], &g_astLaneCfgs[iLane]);
    if (DM_SUCCESS != iRc) { return iRc; }
  }
  atomic_store(&g_stPool.aRunning, 1);
  return DM_SUCCESS;
}

void af_rt__pool_stop(void) {
  int iLane = 0;
  uint16 u16Idx = 0u;
  af__rt_lane_st *pstLane = NULL;

  atomic_store(&g_stPool.aRunning, 0);
  for (iLane = 0; iLane < (int)AF_LANE_MAX; iLane++) {
    pstLane = &g_stPool.astLanes[iLane];
    if (pstLane->bLockInited) {
      dm_mutex_lock(&pstLane->stLock);
      pstLane->bStop = DM_TRUE;
      if (pstLane->bCondInited) { dm_cond_broadcast(&pstLane->stCond); }
      dm_mutex_unlock(&pstLane->stLock);
    }
  }
  for (iLane = 0; iLane < (int)AF_LANE_MAX; iLane++) {
    pstLane = &g_stPool.astLanes[iLane];
    for (u16Idx = 0u; u16Idx < pstLane->u16ThreadCnt; u16Idx++) {
      (void)dm_thread_join(&pstLane->aThreads[u16Idx]);
    }
    pstLane->u16ThreadCnt = 0u;
    if (pstLane->bLockInited) {
      dm_mutex_lock(&pstLane->stLock);
      pstLane->u16LiveThreads = 0u;
      dm_mutex_unlock(&pstLane->stLock);
    }
  }
  af__pool_drain_done();
  if (g_stPool.bDoneLockInited) {
    dm_mutex_lock(&g_stPool.stDoneLock);
    g_stPool.bAsyncArmed = DM_FALSE;
    dm_mutex_unlock(&g_stPool.stDoneLock);
  }
  if (g_stPool.bAsyncInited) {
    if (!dm_is_closing((dm_handle_st *)&g_stPool.stDoneAsync)) {
      dm_close((dm_handle_st *)&g_stPool.stDoneAsync, NULL);
    }
    g_stPool.bAsyncInited = DM_FALSE;
  }
}

void af_rt__pool_fini(void) {
  int iLane = 0;
  af__rt_lane_st *pstLane = NULL;
  af__rt_task_st *pstCur = NULL;
  af__rt_task_st *pstNext = NULL;

  for (iLane = 0; iLane < (int)AF_LANE_MAX; iLane++) {
    pstLane = &g_stPool.astLanes[iLane];
    pstCur = pstLane->pstHead;
    pstLane->pstHead = NULL;
    pstLane->pstTail = NULL;
    for (; NULL != pstCur; pstCur = pstNext) {
      pstNext = pstCur->pstNext;
      dm_free_tag(pstCur);
    }
    if (pstLane->bCondInited) {
      dm_cond_destroy(&pstLane->stCond);
      pstLane->bCondInited = DM_FALSE;
    }
    if (pstLane->bLockInited) {
      dm_mutex_destroy(&pstLane->stLock);
      pstLane->bLockInited = DM_FALSE;
    }
  }
  if (g_stPool.bDoneLockInited) {
    af__pool_drain_done();
    dm_mutex_destroy(&g_stPool.stDoneLock);
    g_stPool.bDoneLockInited = DM_FALSE;
  }
}

int af_rt_pool_set_lane(dm_in af_rt_lane_et eLane, dm_in const af_rt_lane_cfg_st *pstCfg) {
  if (((int)eLane < 0) || (eLane >= AF_LANE_MAX) || (NULL == pstCfg)) { return DM_INVALID; }
  if (0 != atomic_load(&g_stPool.aRunning)) { return DM_BUSY; }
  if ((0u == pstCfg->u16MaxThreads) || (pstCfg->u16MaxThreads > AF_RT_LANE_THREADS_MAX)) {
    return DM_INVALID;
  }
  if ((AF_LANE_DB == eLane) && (1u != pstCfg->u16MaxThreads)) { return DM_INVALID; }
  g_astLaneCfgs[eLane] = *pstCfg;
  return DM_SUCCESS;
}

int af_rt_pool_submit(dm_in af_rt_lane_et eLane, dm_in af_rt_work_cb pfWork,
                      dm_in af_rt_after_cb pfAfter, dm_io void *pvArg) {
  af__rt_lane_st *pstLane = NULL;
  af__rt_task_st *pstTask = NULL;

  if (((int)eLane < 0) || (eLane >= AF_LANE_MAX) || (NULL == pfWork)) { return DM_INVALID; }
  if (0 == atomic_load(&g_stPool.aRunning)) {
    return AF_ERR_SHUTTING_DOWN;
  }
  pstLane = &g_stPool.astLanes[eLane];
  pstTask = (af__rt_task_st *)dm_calloc_tag(1u, sizeof(*pstTask), AF_TAG_RT);
  if (NULL == pstTask) { return DM_ALLOC; }
  pstTask->pfWork = pfWork;
  pstTask->pfAfter = pfAfter;
  pstTask->pvArg = pvArg;

  dm_mutex_lock(&pstLane->stLock);
  if (pstLane->bStop || (pstLane->u32Queued >= pstLane->u32QueueCap)) {
    int iErr = pstLane->bStop ? AF_ERR_SHUTTING_DOWN : DM_BUSY;
    dm_mutex_unlock(&pstLane->stLock);
    dm_free_tag(pstTask);
    return iErr;
  }
  if (NULL == pstLane->pstTail) {
    pstLane->pstHead = pstTask;
    pstLane->pstTail = pstTask;
  } else {
    pstLane->pstTail->pstNext = pstTask;
    pstLane->pstTail = pstTask;
  }
  pstLane->u32Queued++;
  dm_cond_signal(&pstLane->stCond);
  dm_mutex_unlock(&pstLane->stLock);
  return DM_SUCCESS;
}

int af_rt_pool_stat(dm_in af_rt_lane_et eLane, dm_out af_rt_lane_stat_st *pstOut) {
  af__rt_lane_st *pstLane = NULL;

  if (((int)eLane < 0) || (eLane >= AF_LANE_MAX) || (NULL == pstOut)) { return DM_INVALID; }
  memset(pstOut, 0, sizeof(*pstOut));
  pstLane = &g_stPool.astLanes[eLane];
  if (!pstLane->bLockInited) { return DM_SUCCESS; }
  dm_mutex_lock(&pstLane->stLock);
  pstOut->u16LiveThreads = pstLane->u16LiveThreads;
  pstOut->u16BusyThreads = pstLane->u16BusyThreads;
  pstOut->u32Queued = pstLane->u32Queued;
  pstOut->u64DoneCount = pstLane->u64DoneCount;
  dm_mutex_unlock(&pstLane->stLock);
  return DM_SUCCESS;
}
