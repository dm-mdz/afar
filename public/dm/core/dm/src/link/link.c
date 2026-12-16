/**
 ******************************************************************************
 * @file    link.c
 * @brief   dm 第 4 层协议无关通信内核（协议表 / 4096 连接代次表 / 双 256 路由表与事务 /
 *          256 出站在途表与共享单 timer / 1:N 订阅扇出）。
 ******************************************************************************
 */

#define DM_LOG_MOD "link"
#include "link_internal.h"
#include <dm.h>
#include <dm/link.h>
#include <dm/list.h>
#include <dm/log.h>

#include <string.h> /* memset / memcpy */

#define DM__LINK_PROTO_MAX 8u   /* 传输协议插件槽位上限 */
#define DM__LINK_EP_MAX 32u     /* 并发监听端点槽位上限 */
#define DM__LINK_CONN_MAX 4096u /* 并发活跃连接槽位上限 */
#define DM__LINK_ROUTE_CAP 256u /* 开放寻址路由表槽数（须为 2 的幂） */
#define DM__LINK_ROUTE_MASK (DM__LINK_ROUTE_CAP - 1u)
#define DM__LINK_PEND_MAX 256u /* 出站在途请求槽位上限（须为 2 的幂） */
#define DM__LINK_PEND_MASK (DM__LINK_PEND_MAX - 1u)
#define DM__LINK_OWNER_MAX                                                                         \
  128u /* 同时跟踪在途计数的动态归属槽位上限（匹配 64 ACTIVE + 64 DRAINING） */

#define DM__LINK_CONN_FREE 0u
#define DM__LINK_CONN_OPEN 1u
#define DM__LINK_CONN_CLOSING 2u

typedef struct dm__link_ep
{
  uint8 u8Used;
  uint16 u16ProtoID;
  const dm_link_proto_st *pstProto;
  void *pvEp;
} dm__link_ep_st;

typedef struct dm__link_conn_slot
{
  dm_list_node_st stNode;
  const dm_link_proto_st *pstProto;
  void *pvProtoConn;
  void *pvUser;
  uint32 u32Slot;
  uint32 u32Gen;
  uint16 u16ProtoID;
  uint8 u8State;
  uint8 u8SubCount;
  uint16 au16Subs[DM_LINK_CONN_SUB_MAX];
} dm__link_conn_slot_st;

typedef struct dm__link_route_slot
{
  uint8 u8Used;
  uint16 u16Key;
  uint32 u32OwnerID;
  dm_link_before_cb pfBefore;
  dm_link_work_cb pfWork;
  dm_link_after_cb pfAfter;
} dm__link_route_slot_st;

typedef struct dm__link_pend_slot
{
  uint8 u8Used;
  uint32 u32ReqID;
  uint32 u32OwnerID;
  dm_conn_id_t u64ConnID;
  uint64 u64DeadlineMs;
  dm_link_resp_cb pfOnResp;
  void *pvUser;
} dm__link_pend_slot_st;

typedef struct dm__link_owner_cnt
{
  uint32 u32OwnerID;
  uint32 u32InFlight;
} dm__link_owner_cnt_st;

typedef struct dm__link_work
{
  dm_work_st stReq;
  dm_link_work_cb pfWork;
  dm_link_after_cb pfAfter;
  void *pvArg;
  uint32 u32OwnerID;
} dm__link_work_st;

/* ---- 核心零分配静态表 ---- */
static dm_link_proto_st g_astProtos[DM__LINK_PROTO_MAX];
static uint32 g_u32ProtoCount = 0u;

static dm__link_ep_st g_astEps[DM__LINK_EP_MAX];

static dm__link_conn_slot_st g_astConns[DM__LINK_CONN_MAX];
static uint32 g_au32ConnGen[DM__LINK_CONN_MAX];
static dm_list_st g_stActiveConns;
static uint32 g_u32ConnCursor = 0u;
static uint32 g_u32ConnOpenCount = 0u;

static dm__link_route_slot_st g_astReqRoutes[DM__LINK_ROUTE_CAP];
static dm__link_route_slot_st g_astNtfRoutes[DM__LINK_ROUTE_CAP];
static uint32 g_u32ReqRouteCount = 0u;
static uint32 g_u32NtfRouteCount = 0u;

/* S2 #2: 静态快照双路由表（~20KB BSS，0 堆分配），支持事务原子回滚 */
static dm__link_route_slot_st g_astReqBackup[DM__LINK_ROUTE_CAP];
static dm__link_route_slot_st g_astNtfBackup[DM__LINK_ROUTE_CAP];
static uint32 g_u32ReqBackupCount = 0u;
static uint32 g_u32NtfBackupCount = 0u;
static uint8 g_u8RouteTxActive = 0u;
static uint32 g_u32RouteTxOldOwner = 0u;
static uint32 g_u32RouteTxNewOwner = 0u;
static uint32 g_u32RouteTxSavedExecOwner = 0u;

static dm__link_pend_slot_st g_astPendReqs[DM__LINK_PEND_MAX];
static uint32 g_u32PendCount = 0u;
static uint32 g_u32NextReqID = 0u;
static uint32 g_u32PubSeq = 0u;
static dm_timer_st *g_pstPendTimer = NULL;

static dm__link_owner_cnt_st g_astOwnerInFlight[DM__LINK_OWNER_MAX];
static uint32 g_u32TotalInFlight = 0u;
static uint32 g_u32CurExecOwner = 0u;

static dm_link_conn_cb g_pfConnCb = NULL;
static void *g_pvConnCbUser = NULL;
static dm_link_stats_st g_stStats;
static uint8 g_u8AcceptStopped = 0u;
static int g_iLinkInited = 0;

/* 前向声明 */
static void dm__link_pend_timer_refresh(void);
static void dm__link_pend_fail_conn(dm_in dm_conn_id_t u64ConnID, dm_in int iStatus);

/* ============================ 代次句柄与归属在途计数 ============================ */

static dm_conn_id_t dm__link_make_conn_id(dm_in uint32 u32Slot, dm_in uint32 u32Gen)
{
  return ((uint64)u32Gen << 32u) | (uint64)u32Slot;
}

static uint32 dm__link_bump_gen(dm_in uint32 u32Slot)
{
  uint32 u32Next = g_au32ConnGen[u32Slot] + 1u;
  if (0u == u32Next)
  {
    u32Next = 1u;
  }
  g_au32ConnGen[u32Slot] = u32Next;
  return u32Next;
}

static dm__link_conn_slot_st *dm__link_slot_find_open(dm_in dm_conn_id_t u64ConnID)
{
  uint32 u32Slot = 0u;
  uint32 u32Gen = 0u;
  dm__link_conn_slot_st *pstSlot = NULL;

  if (DM_CONN_ID_INVALID == u64ConnID)
  {
    return NULL;
  }
  u32Slot = (uint32)(u64ConnID & 0xFFFFFFFFu);
  u32Gen = (uint32)(u64ConnID >> 32u);
  if ((u32Slot >= DM__LINK_CONN_MAX) || (0u == u32Gen))
  {
    return NULL;
  }
  pstSlot = &g_astConns[u32Slot];
  if ((DM__LINK_CONN_OPEN != pstSlot->u8State) || (pstSlot->u32Gen != u32Gen))
  {
    return NULL;
  }
  return pstSlot;
}

static dm__link_conn_slot_st *dm__link_slot_find_any(dm_in dm_conn_id_t u64ConnID)
{
  uint32 u32Slot = 0u;
  uint32 u32Gen = 0u;
  dm__link_conn_slot_st *pstSlot = NULL;

  if (DM_CONN_ID_INVALID == u64ConnID)
  {
    return NULL;
  }
  u32Slot = (uint32)(u64ConnID & 0xFFFFFFFFu);
  u32Gen = (uint32)(u64ConnID >> 32u);
  if ((u32Slot >= DM__LINK_CONN_MAX) || (0u == u32Gen))
  {
    return NULL;
  }
  pstSlot = &g_astConns[u32Slot];
  if ((DM__LINK_CONN_FREE == pstSlot->u8State) || (pstSlot->u32Gen != u32Gen))
  {
    return NULL;
  }
  return pstSlot;
}

static int dm__link_inflight_inc(dm_in uint32 u32OwnerID)
{
  uint32 u32I = 0u;
  uint32 u32FreeIdx = DM__LINK_OWNER_MAX;

  if (0u == u32OwnerID)
  {
    g_u32TotalInFlight++;
    return DM_SUCCESS;
  }
  for (u32I = 0u; u32I < DM__LINK_OWNER_MAX; u32I++)
  {
    if (g_astOwnerInFlight[u32I].u32OwnerID == u32OwnerID)
    {
      g_astOwnerInFlight[u32I].u32InFlight++;
      g_u32TotalInFlight++;
      return DM_SUCCESS;
    }
    if ((0u == g_astOwnerInFlight[u32I].u32OwnerID) && (DM__LINK_OWNER_MAX == u32FreeIdx))
    {
      u32FreeIdx = u32I;
    }
  }
  if (DM__LINK_OWNER_MAX == u32FreeIdx)
  {
    return DM_BUSY;
  }
  g_astOwnerInFlight[u32FreeIdx].u32OwnerID = u32OwnerID;
  g_astOwnerInFlight[u32FreeIdx].u32InFlight = 1u;
  g_u32TotalInFlight++;
  return DM_SUCCESS;
}

static void dm__link_inflight_dec(dm_in uint32 u32OwnerID)
{
  uint32 u32I = 0u;

  if (g_u32TotalInFlight > 0u)
  {
    g_u32TotalInFlight--;
  }
  if (0u == u32OwnerID)
  {
    return;
  }
  for (u32I = 0u; u32I < DM__LINK_OWNER_MAX; u32I++)
  {
    if (g_astOwnerInFlight[u32I].u32OwnerID == u32OwnerID)
    {
      if (g_astOwnerInFlight[u32I].u32InFlight > 0u)
      {
        g_astOwnerInFlight[u32I].u32InFlight--;
      }
      if (0u == g_astOwnerInFlight[u32I].u32InFlight)
      {
        g_astOwnerInFlight[u32I].u32OwnerID = 0u;
      }
      return;
    }
  }
  return;
}

/* ============================ 路由表（开放寻址 + 事务） ============================ */

static uint32 dm__link_route_hash(dm_in uint16 u16Key)
{
  return ((uint32)u16Key * 2654435761u) & DM__LINK_ROUTE_MASK;
}

static dm__link_route_slot_st *dm__link_route_find(dm_io dm__link_route_slot_st *pastTable,
                                                   dm_in uint16 u16Key)
{
  uint32 u32Base = dm__link_route_hash(u16Key);
  uint32 u32I = 0u;

  for (u32I = 0u; u32I < DM__LINK_ROUTE_CAP; u32I++)
  {
    dm__link_route_slot_st *pstSlot = &pastTable[(u32Base + u32I) & DM__LINK_ROUTE_MASK];
    if (0u == pstSlot->u8Used)
    {
      return NULL;
    }
    if (pstSlot->u16Key == u16Key)
    {
      return pstSlot;
    }
  }
  return NULL;
}

static int dm__link_route_insert(dm_io dm__link_route_slot_st *pastTable, dm_io uint32 *pu32Count,
                                 dm_in uint uiID, dm_in const dm__link_route_slot_st *pstNew)
{
  uint32 u32Base = 0u;
  uint32 u32I = 0u;

  if ((0u == uiID) || (uiID > 0xFFFFu) || (NULL == pstNew->pfBefore))
  {
    return DM_LINK_ERR_ARG;
  }
  if (!g_iLinkInited)
  {
    return DM_LINK_ERR_STATE;
  }

  u32Base = dm__link_route_hash((uint16)uiID);
  for (u32I = 0u; u32I < DM__LINK_ROUTE_CAP; u32I++)
  {
    dm__link_route_slot_st *pstSlot = &pastTable[(u32Base + u32I) & DM__LINK_ROUTE_MASK];
    if (0u == pstSlot->u8Used)
    {
      *pstSlot = *pstNew;
      pstSlot->u8Used = 1u;
      pstSlot->u16Key = (uint16)uiID;
      pstSlot->u32OwnerID = (0u != g_u8RouteTxActive) ? g_u32RouteTxNewOwner : 0u;
      (*pu32Count)++;
      return DM_SUCCESS;
    }
    if (pstSlot->u16Key == (uint16)uiID)
    {
      if (0u != g_u8RouteTxActive)
      {
        /* 事务中仅允许覆写 oldOwner 持有的槽位，防止越权覆盖系统路由或其他动态模块 */
        if ((0u != g_u32RouteTxOldOwner) && (pstSlot->u32OwnerID == g_u32RouteTxOldOwner))
        {
          pstSlot->u32OwnerID = g_u32RouteTxNewOwner;
          pstSlot->pfBefore = pstNew->pfBefore;
          pstSlot->pfWork = pstNew->pfWork;
          pstSlot->pfAfter = pstNew->pfAfter;
          return DM_SUCCESS;
        }
        return DM_EXISTS;
      }
      DM_LOG_WARN("link: route id=0x%04x registered twice, previous overwritten", uiID);
      DMASSERT(!"duplicate link route registration");
      pstSlot->pfBefore = pstNew->pfBefore;
      pstSlot->pfWork = pstNew->pfWork;
      pstSlot->pfAfter = pstNew->pfAfter;
      return DM_LINK_ERR_REREGIST;
    }
  }
  return DM_BUSY;
}

/* 按归属代次摘除并无墓碑重建开放寻址表（256 槽栈上搬移，0 堆分配） */
static void dm__link_route_purge_owner(dm_io dm__link_route_slot_st *pastTable,
                                       dm_io uint32 *pu32Count, dm_in uint32 u32OwnerID)
{
  dm__link_route_slot_st astKeep[DM__LINK_ROUTE_CAP];
  uint32 u32Keep = 0u;
  uint32 u32I = 0u;

  for (u32I = 0u; u32I < DM__LINK_ROUTE_CAP; u32I++)
  {
    if ((0u != pastTable[u32I].u8Used) && (pastTable[u32I].u32OwnerID != u32OwnerID))
    {
      astKeep[u32Keep++] = pastTable[u32I];
    }
  }
  memset(pastTable, 0, sizeof(dm__link_route_slot_st) * DM__LINK_ROUTE_CAP);
  *pu32Count = 0u;
  for (u32I = 0u; u32I < u32Keep; u32I++)
  {
    uint32 u32Base = dm__link_route_hash(astKeep[u32I].u16Key);
    uint32 u32J = 0u;
    for (u32J = 0u; u32J < DM__LINK_ROUTE_CAP; u32J++)
    {
      dm__link_route_slot_st *pstDst = &pastTable[(u32Base + u32J) & DM__LINK_ROUTE_MASK];
      if (0u == pstDst->u8Used)
      {
        *pstDst = astKeep[u32I];
        (*pu32Count)++;
        break;
      }
    }
  }
  return;
}

/* ============================ 出站在途表与共享单 timer ============================ */

static void dm__link_pend_on_timer(dm_in dm_timer_st *pstTimer)
{
  uint64 u64Now = dm_now(dm_default_loop());
  uint32 u32I = 0u;

  (void)pstTimer;
  for (u32I = 0u; u32I < DM__LINK_PEND_MAX; u32I++)
  {
    if ((0u != g_astPendReqs[u32I].u8Used) && (u64Now >= g_astPendReqs[u32I].u64DeadlineMs))
    {
      dm__link_pend_slot_st stCopy = g_astPendReqs[u32I];
      dm_link_resp_st stResp;
      uint32 u32SavedOwner = g_u32CurExecOwner;

      memset(&g_astPendReqs[u32I], 0, sizeof(g_astPendReqs[u32I]));
      if (g_u32PendCount > 0u)
      {
        g_u32PendCount--;
      }
      memset(&stResp, 0, sizeof(stResp));
      stResp.i32Status = DM_TIMEOUT;
      stResp.u32ReqID = stCopy.u32ReqID;
      stResp.u64ConnID = stCopy.u64ConnID;
      if (NULL != stCopy.pfOnResp)
      {
        int iIncOk = (DM_SUCCESS == dm__link_inflight_inc(stCopy.u32OwnerID));
        g_u32CurExecOwner = stCopy.u32OwnerID;
        stCopy.pfOnResp(&stResp, stCopy.pvUser);
        if (iIncOk)
        {
          dm__link_inflight_dec(stCopy.u32OwnerID);
        }
        g_u32CurExecOwner = u32SavedOwner;
      }
    }
  }
  dm__link_pend_timer_refresh();
  return;
}

static void dm__link_on_pend_timer_close(dm_in dm_handle_st *pstHandle)
{
  dm_free_tag(pstHandle);
  return;
}

static void dm__link_pend_timer_refresh(void)
{
  dm_loop_st *pstLoop = dm_default_loop();
  uint32 u32I = 0u;
  uint64 u64Min = 0u;
  int iHas = 0;

  if (0u == g_u32PendCount)
  {
    if (NULL != g_pstPendTimer)
    {
      (void)dm_timer_stop(g_pstPendTimer);
    }
    return;
  }
  if (NULL == g_pstPendTimer)
  {
    g_pstPendTimer = (dm_timer_st *)dm_malloc_tag(sizeof(dm_timer_st), DM_MEM_TAG_UV_TIMER);
    if (NULL == g_pstPendTimer)
    {
      return;
    }
    if (DM_SUCCESS != dm_timer_init(pstLoop, g_pstPendTimer))
    {
      DM_LOG_ERROR("link: pending req shared timer init failed");
      dm_free_tag(g_pstPendTimer);
      g_pstPendTimer = NULL;
      return;
    }
  }
  for (u32I = 0u; u32I < DM__LINK_PEND_MAX; u32I++)
  {
    if (0u != g_astPendReqs[u32I].u8Used)
    {
      if ((!iHas) || (g_astPendReqs[u32I].u64DeadlineMs < u64Min))
      {
        u64Min = g_astPendReqs[u32I].u64DeadlineMs;
        iHas = 1;
      }
    }
  }
  if (iHas)
  {
    uint64 u64Now = dm_now(pstLoop);
    uint64 u64Delay = (u64Min > u64Now) ? (u64Min - u64Now) : 0u;
    (void)dm_timer_start(g_pstPendTimer, dm__link_pend_on_timer, u64Delay, 0u);
  }
  return;
}

static void dm__link_pend_fail_conn(dm_in dm_conn_id_t u64ConnID, dm_in int iStatus)
{
  uint32 u32I = 0u;
  int iChanged = 0;

  for (u32I = 0u; u32I < DM__LINK_PEND_MAX; u32I++)
  {
    if ((0u != g_astPendReqs[u32I].u8Used) &&
        ((DM_CONN_ID_INVALID == u64ConnID) || (g_astPendReqs[u32I].u64ConnID == u64ConnID)))
    {
      dm__link_pend_slot_st stCopy = g_astPendReqs[u32I];
      dm_link_resp_st stResp;
      uint32 u32SavedOwner = g_u32CurExecOwner;

      memset(&g_astPendReqs[u32I], 0, sizeof(g_astPendReqs[u32I]));
      if (g_u32PendCount > 0u)
      {
        g_u32PendCount--;
      }
      iChanged = 1;
      memset(&stResp, 0, sizeof(stResp));
      stResp.i32Status = iStatus;
      stResp.u32ReqID = stCopy.u32ReqID;
      stResp.u64ConnID = stCopy.u64ConnID;
      if (NULL != stCopy.pfOnResp)
      {
        int iIncOk = (DM_SUCCESS == dm__link_inflight_inc(stCopy.u32OwnerID));
        g_u32CurExecOwner = stCopy.u32OwnerID;
        stCopy.pfOnResp(&stResp, stCopy.pvUser);
        if (iIncOk)
        {
          dm__link_inflight_dec(stCopy.u32OwnerID);
        }
        g_u32CurExecOwner = u32SavedOwner;
      }
    }
  }
  if (iChanged)
  {
    dm__link_pend_timer_refresh();
  }
  return;
}

static void dm__link_pend_on_resp(dm_in dm_conn_id_t u64ConnID,
                                  dm_in const dm_link_in_msg_st *pstIn)
{
  uint32 u32Base = pstIn->u32Seq & DM__LINK_PEND_MASK;
  uint32 u32I = 0u;

  for (u32I = 0u; u32I < DM__LINK_PEND_MAX; u32I++)
  {
    uint32 u32Idx = (u32Base + u32I) & DM__LINK_PEND_MASK;
    dm__link_pend_slot_st *pstSlot = &g_astPendReqs[u32Idx];
    if ((0u != pstSlot->u8Used) && (pstSlot->u32ReqID == pstIn->u32Seq) &&
        (pstSlot->u64ConnID == u64ConnID))
    {
      dm__link_pend_slot_st stCopy = *pstSlot;
      dm_link_resp_st stResp;
      uint32 u32SavedOwner = g_u32CurExecOwner;

      /* 先摘槽刷新 timer 再触发用户回调，彻底防重入 UAF */
      memset(pstSlot, 0, sizeof(*pstSlot));
      if (g_u32PendCount > 0u)
      {
        g_u32PendCount--;
      }
      dm__link_pend_timer_refresh();

      memset(&stResp, 0, sizeof(stResp));
      stResp.i32Status = pstIn->i32Status;
      stResp.u32ReqID = pstIn->u32Seq;
      stResp.u64ConnID = u64ConnID;
      stResp.pu8Data = pstIn->pu8Body;
      stResp.u32Len = pstIn->u32BodyLen;
      if (NULL != stCopy.pfOnResp)
      {
        int iIncOk = (DM_SUCCESS == dm__link_inflight_inc(stCopy.u32OwnerID));
        g_u32CurExecOwner = stCopy.u32OwnerID;
        stCopy.pfOnResp(&stResp, stCopy.pvUser);
        if (iIncOk)
        {
          dm__link_inflight_dec(stCopy.u32OwnerID);
        }
        g_u32CurExecOwner = u32SavedOwner;
      }
      return;
    }
  }
  /* 迟到或已取消的 RESP 静默丢弃 */
  return;
}

/* ============================ 协议插件上行回调 ============================ */

static dm_conn_id_t dm__link_up_on_open(dm_in uint16 u16ProtoID, dm_io void *pvProtoConn,
                                        dm_in void *pvDialUser)
{
  const dm_link_proto_st *pstProto = NULL;
  uint32 u32I = 0u;

  if ((!g_iLinkInited) || (NULL == pvProtoConn) || (g_u32ConnOpenCount >= DM__LINK_CONN_MAX))
  {
    return DM_CONN_ID_INVALID;
  }
  pstProto = dm_link_proto_find(u16ProtoID);
  if (NULL == pstProto)
  {
    return DM_CONN_ID_INVALID;
  }
  for (u32I = 0u; u32I < DM__LINK_CONN_MAX; u32I++)
  {
    uint32 u32Slot = (g_u32ConnCursor + u32I) % DM__LINK_CONN_MAX;
    dm__link_conn_slot_st *pstSlot = &g_astConns[u32Slot];
    if (DM__LINK_CONN_FREE == pstSlot->u8State)
    {
      dm_conn_id_t u64ID = DM_CONN_ID_INVALID;

      memset(pstSlot, 0, sizeof(*pstSlot));
      dm_list_node_init(&pstSlot->stNode);
      pstSlot->pstProto = pstProto;
      pstSlot->pvProtoConn = pvProtoConn;
      pstSlot->pvUser = pvDialUser;
      pstSlot->u32Slot = u32Slot;
      pstSlot->u32Gen = dm__link_bump_gen(u32Slot);
      pstSlot->u16ProtoID = u16ProtoID;
      pstSlot->u8State = DM__LINK_CONN_OPEN;
      dm_list_add_tail(&g_stActiveConns, &pstSlot->stNode);

      g_u32ConnCursor = (u32Slot + 1u) % DM__LINK_CONN_MAX;
      g_u32ConnOpenCount++;
      g_stStats.u64ConnsCur = (uint64)g_u32ConnOpenCount;
      g_stStats.u64ConnsTotal++;
      u64ID = dm__link_make_conn_id(u32Slot, pstSlot->u32Gen);
      if (NULL != g_pfConnCb)
      {
        g_pfConnCb(DM_LINK_EV_OPEN, u64ID, DM_SUCCESS, g_pvConnCbUser);
      }
      return u64ID;
    }
  }
  return DM_CONN_ID_INVALID;
}

static void dm__link_up_on_open_fail(dm_in uint16 u16ProtoID, dm_in int iErr,
                                     dm_in void *pvDialUser)
{
  (void)u16ProtoID;
  if (NULL != g_pfConnCb)
  {
    g_pfConnCb(DM_LINK_EV_OPEN_FAIL, DM_CONN_ID_INVALID, iErr,
               (NULL != pvDialUser) ? pvDialUser : g_pvConnCbUser);
  }
  return;
}

static int dm__link_dispatch_in(dm_in dm_conn_id_t u64ConnID, dm_in const dm_link_in_msg_st *pstIn,
                                dm_in const dm__link_route_slot_st *pstRoute)
{
  dm_link_msg_st stMsg;
  uint32 u32Owner = pstRoute->u32OwnerID;
  uint32 u32SavedOwner = g_u32CurExecOwner;
  int iRc = DM_SUCCESS;

  memset(&stMsg, 0, sizeof(stMsg));
  stMsg.u16ID = pstIn->u16ID;
  stMsg.u16SubID = pstIn->u16SubID;
  stMsg.u8Type = pstIn->u8Type;
  stMsg.u8Flag = pstIn->u8Flag;
  stMsg.u32Seq = pstIn->u32Seq;
  stMsg.u64ConnID = u64ConnID;
  stMsg.pu8Data = pstIn->pu8Body;
  stMsg.u32Len = pstIn->u32BodyLen;
  stMsg.u32OwnerID = u32Owner;
  stMsg.pfWork = pstRoute->pfWork;
  stMsg.pfAfter = pstRoute->pfAfter;

  /* S2 #1: 全周期包夹 pfBefore 在途计数，防重入热卸载导致栈上代码页失效 */
  if (DM_SUCCESS != dm__link_inflight_inc(u32Owner))
  {
    if ((uint8)DM_FRAME_T_REQ == pstIn->u8Type)
    {
      (void)dm_link_response(u64ConnID, pstIn->u32Seq, DM_BUSY, NULL, 0u);
    }
    return DM_BUSY;
  }
  g_u32CurExecOwner = u32Owner;
  iRc = pstRoute->pfBefore(&stMsg);
  dm__link_inflight_dec(u32Owner);
  g_u32CurExecOwner = u32SavedOwner;
  return iRc;
}

static int dm__link_up_on_msg(dm_in dm_conn_id_t u64ConnID, dm_in const dm_link_in_msg_st *pstIn)
{
  dm__link_route_slot_st *pstRoute = NULL;

  if ((!g_iLinkInited) || (NULL == pstIn))
  {
    return DM_LINK_ERR_STATE;
  }
  if (NULL == dm__link_slot_find_open(u64ConnID))
  {
    return DM_LINK_ERR_STATE;
  }
  g_stStats.u64RxFrames++;
  g_stStats.u64RxBytes += (uint64)pstIn->u32BodyLen;

  if ((uint8)DM_FRAME_T_REQ == pstIn->u8Type)
  {
    if (0u != g_u8AcceptStopped)
    {
      (void)dm_link_response(u64ConnID, pstIn->u32Seq, DM_BUSY, NULL, 0u);
      return DM_BUSY;
    }
    pstRoute = dm__link_route_find(g_astReqRoutes, pstIn->u16ID);
    if (NULL == pstRoute)
    {
      (void)dm_link_response(u64ConnID, pstIn->u32Seq, DM_LINK_ERR_NOT_FOUND, NULL, 0u);
      return DM_LINK_ERR_NOT_FOUND;
    }
    return dm__link_dispatch_in(u64ConnID, pstIn, pstRoute);
  }
  if ((uint8)DM_FRAME_T_RESP == pstIn->u8Type)
  {
    dm__link_pend_on_resp(u64ConnID, pstIn);
    return DM_SUCCESS;
  }
  if ((uint8)DM_FRAME_T_NOTIFY == pstIn->u8Type)
  {
    pstRoute = dm__link_route_find(g_astNtfRoutes, pstIn->u16ID);
    if (NULL == pstRoute)
    {
      return DM_LINK_ERR_NOT_FOUND;
    }
    return dm__link_dispatch_in(u64ConnID, pstIn, pstRoute);
  }
  return DM_LINK_ERR_WIRE;
}

static void dm__link_up_on_close(dm_in dm_conn_id_t u64ConnID, dm_in int iReason)
{
  dm__link_conn_slot_st *pstSlot = dm__link_slot_find_any(u64ConnID);
  int iWasOpen = 0;

  if (NULL == pstSlot)
  {
    return;
  }
  iWasOpen = (DM__LINK_CONN_OPEN == pstSlot->u8State);
  if (iWasOpen)
  {
    dm_list_del_node(&pstSlot->stNode);
    dm_list_node_init(&pstSlot->stNode);
    if (g_u32ConnOpenCount > 0u)
    {
      g_u32ConnOpenCount--;
    }
    g_stStats.u64ConnsCur = (uint64)g_u32ConnOpenCount;
  }
  pstSlot->u8State = DM__LINK_CONN_FREE;
  pstSlot->u8SubCount = 0u;
  pstSlot->pstProto = NULL;
  pstSlot->pvProtoConn = NULL;
  pstSlot->pvUser = NULL;
  (void)dm__link_bump_gen(pstSlot->u32Slot);

  if (iWasOpen)
  {
    dm__link_pend_fail_conn(u64ConnID, DM_LINK_ERR_STATE);
  }
  if (NULL != g_pfConnCb)
  {
    g_pfConnCb(DM_LINK_EV_CLOSE, u64ConnID, iReason, g_pvConnCbUser);
  }
  return;
}

static const dm_link_proto_up_st g_stLinkUp = {
    dm__link_up_on_open,
    dm__link_up_on_open_fail,
    dm__link_up_on_msg,
    dm__link_up_on_close,
};

/* ============================ 内部辅助与线程池 ============================ */

static void dm__link_work_cb(dm_in dm_work_st *pstReq)
{
  dm__link_work_st *pstWork = (dm__link_work_st *)pstReq->data;
  if ((NULL != pstWork) && (NULL != pstWork->pfWork))
  {
    pstWork->pfWork(pstWork->pvArg);
  }
  return;
}

static void dm__link_after_work_cb(dm_in dm_work_st *pstReq, dm_in int iStatus)
{
  dm__link_work_st *pstWork = (dm__link_work_st *)pstReq->data;
  uint32 u32Owner = 0u;
  uint32 u32SavedOwner = g_u32CurExecOwner;

  if (NULL == pstWork)
  {
    return;
  }
  u32Owner = pstWork->u32OwnerID;
  if (NULL != pstWork->pfAfter)
  {
    g_u32CurExecOwner = u32Owner;
    pstWork->pfAfter(pstWork->pvArg, iStatus);
    g_u32CurExecOwner = u32SavedOwner;
  }
  dm__link_inflight_dec(u32Owner);
  dm_free_tag(pstWork);
  return;
}

static int dm__link_send_out(dm_in dm_conn_id_t u64ConnID, dm_in const dm_link_out_msg_st *pstOut)
{
  dm__link_conn_slot_st *pstSlot = NULL;
  int iRc = DM_SUCCESS;

  if ((DM_CONN_ID_INVALID == u64ConnID) || (NULL == pstOut))
  {
    return DM_LINK_ERR_ARG;
  }
  if ((pstOut->u32BodyLen > 0u) && (NULL == pstOut->pu8Body))
  {
    return DM_LINK_ERR_ARG;
  }
  if (pstOut->u32BodyLen > DM_LINK_FRAME_MAX)
  {
    return DM_RANGE;
  }
  pstSlot = dm__link_slot_find_open(u64ConnID);
  if ((NULL == pstSlot) || (NULL == pstSlot->pstProto) || (NULL == pstSlot->pstProto->pfSend))
  {
    return DM_LINK_ERR_STATE;
  }
  iRc = pstSlot->pstProto->pfSend(pstSlot->pvProtoConn, pstOut);
  if (DM_SUCCESS == iRc)
  {
    g_stStats.u64TxFrames++;
    g_stStats.u64TxBytes += (uint64)pstOut->u32BodyLen;
  }
  else if (DM_BUSY == iRc)
  {
    g_stStats.u64Backpress++;
  }
  return iRc;
}

/* ============================ 内部私有接口（link_internal.h） ============================ */

void dm_link_wire_err_inc(void)
{
  g_stStats.u64WireErrs++;
  return;
}

int dm__link_route_tx_begin(dm_in uint32 u32OldOwner, dm_in uint32 u32NewOwner)
{
  if (!g_iLinkInited)
  {
    return DM_LINK_ERR_STATE;
  }
  if (0u != g_u8RouteTxActive)
  {
    return DM_BUSY;
  }
  memcpy(g_astReqBackup, g_astReqRoutes, sizeof(g_astReqRoutes));
  memcpy(g_astNtfBackup, g_astNtfRoutes, sizeof(g_astNtfRoutes));
  g_u32ReqBackupCount = g_u32ReqRouteCount;
  g_u32NtfBackupCount = g_u32NtfRouteCount;
  g_u32RouteTxOldOwner = u32OldOwner;
  g_u32RouteTxNewOwner = u32NewOwner;
  /* P1-3: pfInit 执行期间将当前执行归属设为新模块，确保其发起的出站请求可被精准归属与回滚 */
  g_u32RouteTxSavedExecOwner = g_u32CurExecOwner;
  g_u32CurExecOwner = u32NewOwner;
  g_u8RouteTxActive = 1u;
  return DM_SUCCESS;
}

void dm__link_route_tx_commit(void)
{
  if (0u == g_u8RouteTxActive)
  {
    return;
  }
  if (0u != g_u32RouteTxOldOwner)
  {
    dm__link_route_purge_owner(g_astReqRoutes, &g_u32ReqRouteCount, g_u32RouteTxOldOwner);
    dm__link_route_purge_owner(g_astNtfRoutes, &g_u32NtfRouteCount, g_u32RouteTxOldOwner);
  }
  g_u32CurExecOwner = g_u32RouteTxSavedExecOwner;
  g_u32RouteTxSavedExecOwner = 0u;
  g_u8RouteTxActive = 0u;
  g_u32RouteTxOldOwner = 0u;
  g_u32RouteTxNewOwner = 0u;
  return;
}

static void dm__link_pend_cancel_owner(dm_in uint32 u32OwnerID)
{
  uint32 u32I = 0u;
  int iChanged = 0;

  if (0u == u32OwnerID)
  {
    return;
  }
  for (u32I = 0u; u32I < DM__LINK_PEND_MAX; u32I++)
  {
    if ((0u != g_astPendReqs[u32I].u8Used) && (g_astPendReqs[u32I].u32OwnerID == u32OwnerID))
    {
      memset(&g_astPendReqs[u32I], 0, sizeof(g_astPendReqs[u32I]));
      if (g_u32PendCount > 0u)
      {
        g_u32PendCount--;
      }
      iChanged = 1;
    }
  }
  if (iChanged)
  {
    dm__link_pend_timer_refresh();
  }
  return;
}

void dm__link_route_tx_rollback(void)
{
  uint32 u32NewOwner = g_u32RouteTxNewOwner;

  if (0u == g_u8RouteTxActive)
  {
    return;
  }
  memcpy(g_astReqRoutes, g_astReqBackup, sizeof(g_astReqRoutes));
  memcpy(g_astNtfRoutes, g_astNtfBackup, sizeof(g_astNtfRoutes));
  g_u32ReqRouteCount = g_u32ReqBackupCount;
  g_u32NtfRouteCount = g_u32NtfBackupCount;
  g_u32CurExecOwner = g_u32RouteTxSavedExecOwner;
  g_u32RouteTxSavedExecOwner = 0u;
  g_u8RouteTxActive = 0u;
  g_u32RouteTxOldOwner = 0u;
  g_u32RouteTxNewOwner = 0u;
  /* P1-3: 静默取消失败 pfInit 期间注册的出站请求，彻底杜绝 dlclose 后悬垂回包 UAF */
  dm__link_pend_cancel_owner(u32NewOwner);
  return;
}

uint32 dm__link_owner_inflight_get(dm_in uint32 u32OwnerID)
{
  uint32 u32Cnt = 0u;
  uint32 u32I = 0u;

  if (0u == u32OwnerID)
  {
    return 0u;
  }
  for (u32I = 0u; u32I < DM__LINK_OWNER_MAX; u32I++)
  {
    if (g_astOwnerInFlight[u32I].u32OwnerID == u32OwnerID)
    {
      u32Cnt += g_astOwnerInFlight[u32I].u32InFlight;
      break;
    }
  }
  for (u32I = 0u; u32I < DM__LINK_PEND_MAX; u32I++)
  {
    if ((0u != g_astPendReqs[u32I].u8Used) && (g_astPendReqs[u32I].u32OwnerID == u32OwnerID))
    {
      u32Cnt++;
    }
  }
  return u32Cnt;
}

void dm__link_owner_unregister(dm_in uint32 u32OwnerID)
{
  uint32 u32I = 0u;
  int iChanged = 0;

  if (0u == u32OwnerID)
  {
    return;
  }
  dm__link_route_purge_owner(g_astReqRoutes, &g_u32ReqRouteCount, u32OwnerID);
  dm__link_route_purge_owner(g_astNtfRoutes, &g_u32NtfRouteCount, u32OwnerID);
  /* 静默取消该模块发出的在途出站请求，防止 dlclose 后回包踩到已卸载代码页 */
  for (u32I = 0u; u32I < DM__LINK_PEND_MAX; u32I++)
  {
    if ((0u != g_astPendReqs[u32I].u8Used) && (g_astPendReqs[u32I].u32OwnerID == u32OwnerID))
    {
      memset(&g_astPendReqs[u32I], 0, sizeof(g_astPendReqs[u32I]));
      if (g_u32PendCount > 0u)
      {
        g_u32PendCount--;
      }
      iChanged = 1;
    }
  }
  if (iChanged)
  {
    dm__link_pend_timer_refresh();
  }
  return;
}

uint32 dm__link_total_inflight_get(void)
{
  return g_u32TotalInFlight + g_u32PendCount;
}

void dm__link_stop_accept(void)
{
  uint32 u32I = 0u;

  g_u8AcceptStopped = 1u;
  for (u32I = 0u; u32I < DM__LINK_EP_MAX; u32I++)
  {
    if (0u != g_astEps[u32I].u8Used)
    {
      const dm_link_proto_st *pstProto = g_astEps[u32I].pstProto;
      void *pvEp = g_astEps[u32I].pvEp;
      memset(&g_astEps[u32I], 0, sizeof(g_astEps[u32I]));
      if ((NULL != pstProto) && (NULL != pstProto->pfStopEp) && (NULL != pvEp))
      {
        pstProto->pfStopEp(pvEp);
      }
    }
  }
  return;
}

/* ============================ 公开 API 实现 ============================ */

int dm_link_init(void)
{
  int iRc = DM_SUCCESS;

  if (g_iLinkInited)
  {
    return DM_SUCCESS;
  }
  memset(g_astProtos, 0, sizeof(g_astProtos));
  g_u32ProtoCount = 0u;
  memset(g_astEps, 0, sizeof(g_astEps));
  memset(g_astConns, 0, sizeof(g_astConns));
  dm_list_init(&g_stActiveConns);
  g_u32ConnOpenCount = 0u;
  memset(g_astReqRoutes, 0, sizeof(g_astReqRoutes));
  memset(g_astNtfRoutes, 0, sizeof(g_astNtfRoutes));
  g_u32ReqRouteCount = 0u;
  g_u32NtfRouteCount = 0u;
  g_u8RouteTxActive = 0u;
  memset(g_astPendReqs, 0, sizeof(g_astPendReqs));
  g_u32PendCount = 0u;
  memset(g_astOwnerInFlight, 0, sizeof(g_astOwnerInFlight));
  g_u32TotalInFlight = 0u;
  g_u32CurExecOwner = 0u;
  memset(&g_stStats, 0, sizeof(g_stStats));
  g_u8AcceptStopped = 0u;
  g_iLinkInited = 1;

  /* 仅注册内置传输协议，不自动绑定端口（默认 37373 监听归属 dm_main，防多实例与测试撞端口） */
#ifdef DM_ENABLE_PROTO_TCP
  iRc = dm__link_tcp_register();
#endif
#ifdef DM_ENABLE_PROTO_UDP
  if (DM_SUCCESS == iRc)
  {
    iRc = dm__link_udp_register();
  }
#endif
#ifdef DM_ENABLE_PROTO_IPC
  if (DM_SUCCESS == iRc)
  {
    iRc = dm__link_ipc_register();
  }
#endif
#ifdef DM_ENABLE_TLS
  if (DM_SUCCESS == iRc)
  {
    iRc = dm__link_tls_register();
  }
#endif
  if (DM_SUCCESS != iRc)
  {
    dm_link_fini();
    return iRc;
  }
  return DM_SUCCESS;
}

void dm_link_fini(void)
{
  g_pfConnCb = NULL;
  g_pvConnCbUser = NULL;
  dm__link_stop_accept();

  if (NULL != g_stActiveConns.stHead.pstNext)
  {
    /* P0-1: 每次从表头摘取，防止连接关闭期间兄弟连接被同步关闭导致悬垂 next 指针 */
    while (!dm_list_is_empty(&g_stActiveConns))
    {
      dm_list_node_st *pstHead = dm_list_first(&g_stActiveConns);
      dm__link_conn_slot_st *pstSlot = DM_LIST_ENTRY(pstHead, dm__link_conn_slot_st, stNode);
      dm_conn_id_t u64ID = dm__link_make_conn_id(pstSlot->u32Slot, pstSlot->u32Gen);
      (void)dm_link_close(u64ID);
    }
  }
  dm__link_pend_fail_conn(DM_CONN_ID_INVALID, DM_LINK_ERR_STATE);

  if (NULL != g_pstPendTimer)
  {
    dm_timer_st *pstTimer = g_pstPendTimer;
    g_pstPendTimer = NULL;
    (void)dm_timer_stop(pstTimer);
    dm_close((dm_handle_st *)pstTimer, dm__link_on_pend_timer_close);
  }
#ifdef DM_ENABLE_PROTO_UDP
  dm__link_udp_fini();
#endif
#ifdef DM_ENABLE_PROTO_IPC
  dm__link_ipc_fini();
#endif
#ifdef DM_ENABLE_TLS
  dm__link_tls_fini();
#endif

  memset(g_astReqRoutes, 0, sizeof(g_astReqRoutes));
  memset(g_astNtfRoutes, 0, sizeof(g_astNtfRoutes));
  g_u32ReqRouteCount = 0u;
  g_u32NtfRouteCount = 0u;
  g_u8RouteTxActive = 0u;
  memset(g_astProtos, 0, sizeof(g_astProtos));
  g_u32ProtoCount = 0u;
  g_u8AcceptStopped = 0u;
  g_iLinkInited = 0;
  return;
}

int dm_link_proto_register(dm_in const dm_link_proto_st *pstProto)
{
  uint32 u32I = 0u;

  if ((NULL == pstProto) || (0u == pstProto->u16ProtoID) || (NULL == pstProto->pfSend) ||
      (NULL == pstProto->pfCloseConn))
  {
    return DM_LINK_ERR_ARG;
  }
  if (!g_iLinkInited)
  {
    return DM_LINK_ERR_STATE;
  }
  for (u32I = 0u; u32I < g_u32ProtoCount; u32I++)
  {
    if (g_astProtos[u32I].u16ProtoID == pstProto->u16ProtoID)
    {
      return DM_EXISTS;
    }
  }
  if (g_u32ProtoCount >= DM__LINK_PROTO_MAX)
  {
    return DM_LINK_ERR_PROTO_FULL;
  }
  g_astProtos[g_u32ProtoCount++] = *pstProto;
  return DM_SUCCESS;
}

const dm_link_proto_st *dm_link_proto_find(dm_in uint16 u16ProtoID)
{
  uint32 u32I = 0u;

  for (u32I = 0u; u32I < g_u32ProtoCount; u32I++)
  {
    if (g_astProtos[u32I].u16ProtoID == u16ProtoID)
    {
      return &g_astProtos[u32I];
    }
  }
  return NULL;
}

int dm_link_listen(dm_in uint16 u16ProtoID, dm_in const char *pcAddr, dm_in uint16 u16Port)
{
  const dm_link_proto_st *pstProto = NULL;
  void *pvEp = NULL;
  uint32 u32Slot = DM__LINK_EP_MAX;
  uint32 u32I = 0u;
  int iRc = DM_SUCCESS;

  if (!g_iLinkInited)
  {
    return DM_LINK_ERR_STATE;
  }
  pstProto = dm_link_proto_find(u16ProtoID);
  if ((NULL == pstProto) || (NULL == pstProto->pfListen))
  {
    return DM_LINK_ERR_PROTO_UNREG;
  }
  for (u32I = 0u; u32I < DM__LINK_EP_MAX; u32I++)
  {
    if (0u == g_astEps[u32I].u8Used)
    {
      u32Slot = u32I;
      break;
    }
  }
  if (DM__LINK_EP_MAX == u32Slot)
  {
    return DM_BUSY;
  }
  iRc = pstProto->pfListen(dm_default_loop(), pcAddr, u16Port, &g_stLinkUp, &pvEp);
  if (DM_SUCCESS != iRc)
  {
    return iRc;
  }
  g_astEps[u32Slot].u8Used = 1u;
  g_astEps[u32Slot].u16ProtoID = u16ProtoID;
  g_astEps[u32Slot].pstProto = pstProto;
  g_astEps[u32Slot].pvEp = pvEp;
  return DM_SUCCESS;
}

int dm_link_dial(dm_in uint16 u16ProtoID, dm_in const char *pcAddr, dm_in uint16 u16Port,
                 dm_in void *pvUser)
{
  const dm_link_proto_st *pstProto = NULL;

  if (!g_iLinkInited)
  {
    return DM_LINK_ERR_STATE;
  }
  pstProto = dm_link_proto_find(u16ProtoID);
  if ((NULL == pstProto) || (NULL == pstProto->pfDial))
  {
    return DM_LINK_ERR_PROTO_UNREG;
  }
  return pstProto->pfDial(dm_default_loop(), pcAddr, u16Port, &g_stLinkUp, pvUser);
}

int dm_link_close(dm_in dm_conn_id_t u64ConnID)
{
  dm__link_conn_slot_st *pstSlot = dm__link_slot_find_open(u64ConnID);
  const dm_link_proto_st *pstProto = NULL;
  void *pvProtoConn = NULL;

  if (NULL == pstSlot)
  {
    return DM_LINK_ERR_STATE;
  }
  /* 两段关闭：先置 CLOSING 并摘活链、清订阅、失败在途请求，再交给协议异步关闭 */
  pstSlot->u8State = DM__LINK_CONN_CLOSING;
  pstSlot->u8SubCount = 0u;
  dm_list_del_node(&pstSlot->stNode);
  dm_list_node_init(&pstSlot->stNode);
  if (g_u32ConnOpenCount > 0u)
  {
    g_u32ConnOpenCount--;
  }
  g_stStats.u64ConnsCur = (uint64)g_u32ConnOpenCount;

  pstProto = pstSlot->pstProto;
  pvProtoConn = pstSlot->pvProtoConn;
  dm__link_pend_fail_conn(u64ConnID, DM_LINK_ERR_STATE);

  if ((NULL != pstProto) && (NULL != pstProto->pfCloseConn) && (NULL != pvProtoConn))
  {
    pstProto->pfCloseConn(pvProtoConn);
  }
  return DM_SUCCESS;
}

void dm_link_conn_cb_set(dm_in dm_link_conn_cb pfOnConn, dm_in void *pvUser)
{
  g_pfConnCb = pfOnConn;
  g_pvConnCbUser = pvUser;
  return;
}

int dm_link_conn_user_set(dm_in dm_conn_id_t u64ConnID, dm_in void *pvUser)
{
  dm__link_conn_slot_st *pstSlot = dm__link_slot_find_open(u64ConnID);
  if (NULL == pstSlot)
  {
    return DM_LINK_ERR_STATE;
  }
  pstSlot->pvUser = pvUser;
  return DM_SUCCESS;
}

void *dm_link_conn_user_get(dm_in dm_conn_id_t u64ConnID)
{
  dm__link_conn_slot_st *pstSlot = dm__link_slot_find_open(u64ConnID);
  return (NULL != pstSlot) ? pstSlot->pvUser : NULL;
}

int dm_link_request_register(dm_in uint uiOpID, dm_in dm_link_before_cb pfBefore,
                             dm_in dm_link_work_cb pfWork, dm_in dm_link_after_cb pfAfter)
{
  dm__link_route_slot_st stNew;

  memset(&stNew, 0, sizeof(stNew));
  stNew.pfBefore = pfBefore;
  stNew.pfWork = pfWork;
  stNew.pfAfter = pfAfter;
  return dm__link_route_insert(g_astReqRoutes, &g_u32ReqRouteCount, uiOpID, &stNew);
}

int dm_link_notify_register(dm_in uint uiTopicID, dm_in dm_link_before_cb pfBefore,
                            dm_in dm_link_work_cb pfWork, dm_in dm_link_after_cb pfAfter)
{
  dm__link_route_slot_st stNew;

  memset(&stNew, 0, sizeof(stNew));
  stNew.pfBefore = pfBefore;
  stNew.pfWork = pfWork;
  stNew.pfAfter = pfAfter;
  return dm__link_route_insert(g_astNtfRoutes, &g_u32NtfRouteCount, uiTopicID, &stNew);
}

int dm_link_request_is_registered(dm_in uint uiOpID)
{
  if ((!g_iLinkInited) || (0u == uiOpID) || (uiOpID > 0xFFFFu))
  {
    return 0;
  }
  return (NULL != dm__link_route_find(g_astReqRoutes, (uint16)uiOpID)) ? 1 : 0;
}

int dm_link_work_submit(dm_in dm_link_msg_st *pstMsg, dm_in void *pvArg)
{
  dm__link_work_st *pstWork = NULL;
  int iRc = DM_SUCCESS;

  if (NULL == pstMsg)
  {
    return DM_LINK_ERR_ARG;
  }
  pstWork = (dm__link_work_st *)dm_malloc_tag(sizeof(dm__link_work_st), DM_MEM_TAG_LINK_CALLBACK);
  if (NULL == pstWork)
  {
    return DM_ALLOC;
  }
  memset(pstWork, 0, sizeof(*pstWork));
  pstWork->pfWork = pstMsg->pfWork;
  pstWork->pfAfter = pstMsg->pfAfter;
  pstWork->pvArg = pvArg;
  pstWork->u32OwnerID = pstMsg->u32OwnerID;
  pstWork->stReq.data = pstWork;

  if (DM_SUCCESS != dm__link_inflight_inc(pstWork->u32OwnerID))
  {
    dm_free_tag(pstWork);
    return DM_BUSY;
  }
  iRc = dm_queue_work(dm_default_loop(), &pstWork->stReq, dm__link_work_cb, dm__link_after_work_cb);
  if (DM_SUCCESS != iRc)
  {
    dm__link_inflight_dec(pstWork->u32OwnerID);
    dm_free_tag(pstWork);
    return iRc;
  }
  return DM_SUCCESS;
}

int dm_link_request(dm_in const dm_link_req_opt_st *pstOpt)
{
  dm_link_out_msg_st stOut;
  uint32 u32ReqID = 0u;
  uint32 u32Base = 0u;
  uint32 u32Slot = DM__LINK_PEND_MAX;
  uint32 u32I = 0u;
  uint32 u32TimeoutMs = 0u;
  int iRc = DM_SUCCESS;

  if ((NULL == pstOpt) || (NULL == pstOpt->pfOnResp) || (0u == pstOpt->u16OpID) ||
      (DM_CONN_ID_INVALID == pstOpt->u64ConnID))
  {
    return DM_LINK_ERR_ARG;
  }
  if ((pstOpt->u32Len > 0u) && (NULL == pstOpt->pvData))
  {
    return DM_LINK_ERR_ARG;
  }
  if (NULL == dm__link_slot_find_open(pstOpt->u64ConnID))
  {
    return DM_LINK_ERR_STATE;
  }
  if (g_u32PendCount >= DM__LINK_PEND_MAX)
  {
    g_stStats.u64Backpress++;
    return DM_BUSY;
  }

  u32ReqID = ++g_u32NextReqID;
  if (0u == u32ReqID)
  {
    u32ReqID = ++g_u32NextReqID;
  }
  u32Base = u32ReqID & DM__LINK_PEND_MASK;
  for (u32I = 0u; u32I < DM__LINK_PEND_MAX; u32I++)
  {
    uint32 u32Idx = (u32Base + u32I) & DM__LINK_PEND_MASK;
    if (0u == g_astPendReqs[u32Idx].u8Used)
    {
      u32Slot = u32Idx;
      break;
    }
  }
  if (DM__LINK_PEND_MAX == u32Slot)
  {
    g_stStats.u64Backpress++;
    return DM_BUSY;
  }

  u32TimeoutMs =
      (0u != pstOpt->u32TimeoutMs) ? pstOpt->u32TimeoutMs : DM_LINK_REQ_TIMEOUT_DEFAULT_MS;
  g_astPendReqs[u32Slot].u8Used = 1u;
  g_astPendReqs[u32Slot].u32ReqID = u32ReqID;
  g_astPendReqs[u32Slot].u32OwnerID = g_u32CurExecOwner;
  g_astPendReqs[u32Slot].u64ConnID = pstOpt->u64ConnID;
  g_astPendReqs[u32Slot].u64DeadlineMs = dm_now(dm_default_loop()) + (uint64)u32TimeoutMs;
  g_astPendReqs[u32Slot].pfOnResp = pstOpt->pfOnResp;
  g_astPendReqs[u32Slot].pvUser = pstOpt->pvUser;
  g_u32PendCount++;

  memset(&stOut, 0, sizeof(stOut));
  stOut.u8Type = (uint8)DM_FRAME_T_REQ;
  stOut.u16ID = pstOpt->u16OpID;
  stOut.u16SubID = pstOpt->u16SubOp;
  stOut.u32Seq = u32ReqID;
  stOut.pu8Body = (const uint8 *)pstOpt->pvData;
  stOut.u32BodyLen = pstOpt->u32Len;

  iRc = dm__link_send_out(pstOpt->u64ConnID, &stOut);
  if (DM_SUCCESS != iRc)
  {
    if ((0u != g_astPendReqs[u32Slot].u8Used) && (g_astPendReqs[u32Slot].u32ReqID == u32ReqID))
    {
      memset(&g_astPendReqs[u32Slot], 0, sizeof(g_astPendReqs[u32Slot]));
      if (g_u32PendCount > 0u)
      {
        g_u32PendCount--;
      }
    }
    return iRc;
  }
  if (NULL != pstOpt->pu32ReqIDOut)
  {
    *pstOpt->pu32ReqIDOut = u32ReqID;
  }
  dm__link_pend_timer_refresh();
  return DM_SUCCESS;
}

int dm_link_request_cancel(dm_in uint32 u32ReqID)
{
  uint32 u32Base = u32ReqID & DM__LINK_PEND_MASK;
  uint32 u32I = 0u;

  if (0u == u32ReqID)
  {
    return DM_LINK_ERR_ARG;
  }
  for (u32I = 0u; u32I < DM__LINK_PEND_MAX; u32I++)
  {
    uint32 u32Idx = (u32Base + u32I) & DM__LINK_PEND_MASK;
    if ((0u != g_astPendReqs[u32Idx].u8Used) && (g_astPendReqs[u32Idx].u32ReqID == u32ReqID))
    {
      memset(&g_astPendReqs[u32Idx], 0, sizeof(g_astPendReqs[u32Idx]));
      if (g_u32PendCount > 0u)
      {
        g_u32PendCount--;
      }
      dm__link_pend_timer_refresh();
      return DM_SUCCESS;
    }
  }
  return DM_NOT_FOUND;
}

int dm_link_response(dm_in dm_conn_id_t u64ConnID, dm_in uint32 u32ReqID, dm_in int iStatus,
                     dm_in const void *pvData, dm_in uint32 u32Len)
{
  dm_link_out_msg_st stOut;

  memset(&stOut, 0, sizeof(stOut));
  stOut.u8Type = (uint8)DM_FRAME_T_RESP;
  stOut.i32Status = (int32)iStatus;
  stOut.u32Seq = u32ReqID;
  stOut.pu8Body = (const uint8 *)pvData;
  stOut.u32BodyLen = u32Len;
  return dm__link_send_out(u64ConnID, &stOut);
}

int dm_link_notify(dm_in dm_conn_id_t u64ConnID, dm_in uint16 u16TopicID, dm_in const void *pvData,
                   dm_in uint32 u32Len)
{
  dm_link_out_msg_st stOut;

  if (0u == u16TopicID)
  {
    return DM_LINK_ERR_ARG;
  }
  memset(&stOut, 0, sizeof(stOut));
  stOut.u8Type = (uint8)DM_FRAME_T_NOTIFY;
  stOut.u16ID = u16TopicID;
  stOut.pu8Body = (const uint8 *)pvData;
  stOut.u32BodyLen = u32Len;
  return dm__link_send_out(u64ConnID, &stOut);
}

int dm_link_sub(dm_in dm_conn_id_t u64ConnID, dm_in uint16 u16TopicID)
{
  dm__link_conn_slot_st *pstSlot = dm__link_slot_find_open(u64ConnID);
  uint8 u8I = 0u;

  if (0u == u16TopicID)
  {
    return DM_LINK_ERR_ARG;
  }
  if (NULL == pstSlot)
  {
    return DM_LINK_ERR_STATE;
  }
  for (u8I = 0u; u8I < pstSlot->u8SubCount; u8I++)
  {
    if (pstSlot->au16Subs[u8I] == u16TopicID)
    {
      return DM_SUCCESS; /* 幂等 */
    }
  }
  if (pstSlot->u8SubCount >= DM_LINK_CONN_SUB_MAX)
  {
    return DM_BUSY;
  }
  pstSlot->au16Subs[pstSlot->u8SubCount++] = u16TopicID;
  return DM_SUCCESS;
}

int dm_link_unsub(dm_in dm_conn_id_t u64ConnID, dm_in uint16 u16TopicID)
{
  dm__link_conn_slot_st *pstSlot = dm__link_slot_find_open(u64ConnID);
  uint8 u8I = 0u;

  if (0u == u16TopicID)
  {
    return DM_LINK_ERR_ARG;
  }
  if (NULL == pstSlot)
  {
    return DM_LINK_ERR_STATE;
  }
  for (u8I = 0u; u8I < pstSlot->u8SubCount; u8I++)
  {
    if (pstSlot->au16Subs[u8I] == u16TopicID)
    {
      pstSlot->u8SubCount--;
      pstSlot->au16Subs[u8I] = pstSlot->au16Subs[pstSlot->u8SubCount];
      return DM_SUCCESS;
    }
  }
  return DM_NOT_FOUND;
}

int dm_link_publish(dm_in uint16 u16TopicID, dm_in const void *pvData, dm_in uint32 u32Len)
{
  dm_list_node_st *pstNode = NULL;
  dm_list_node_st *pstNext = NULL;
  dm_link_out_msg_st stOut;
  uint32 u32Seq = 0u;

  if ((0u == u16TopicID) || ((u32Len > 0u) && (NULL == pvData)))
  {
    return DM_LINK_ERR_ARG;
  }
  if (u32Len > DM_LINK_FRAME_MAX)
  {
    return DM_RANGE;
  }
  if (!g_iLinkInited)
  {
    return DM_LINK_ERR_STATE;
  }

  u32Seq = ++g_u32PubSeq;
  if (0u == u32Seq)
  {
    u32Seq = ++g_u32PubSeq;
  }
  memset(&stOut, 0, sizeof(stOut));
  stOut.u8Type = (uint8)DM_FRAME_T_NOTIFY;
  stOut.u16ID = u16TopicID;
  stOut.u32Seq = u32Seq;
  stOut.pu8Body = (const uint8 *)pvData;
  stOut.u32BodyLen = u32Len;

  DM_LIST_FOREACH_SAFE(&g_stActiveConns, pstNode, pstNext)
  {
    dm__link_conn_slot_st *pstSlot = DM_LIST_ENTRY(pstNode, dm__link_conn_slot_st, stNode);
    uint8 u8I = 0u;
    int iMatch = 0;

    for (u8I = 0u; u8I < pstSlot->u8SubCount; u8I++)
    {
      if (pstSlot->au16Subs[u8I] == u16TopicID)
      {
        iMatch = 1;
        break;
      }
    }
    if (iMatch)
    {
      dm_conn_id_t u64ID = dm__link_make_conn_id(pstSlot->u32Slot, pstSlot->u32Gen);
      (void)dm__link_send_out(u64ID, &stOut); /* 单连背压在 send_out 计数，不中断其余订阅者 */
    }
  }
  return DM_SUCCESS;
}

void dm_link_stats_get(dm_out dm_link_stats_st *pstOut)
{
  if (NULL == pstOut)
  {
    return;
  }
  *pstOut = g_stStats;
  pstOut->u64ConnsCur = (uint64)g_u32ConnOpenCount;
  pstOut->u64PendingReqs = (uint64)g_u32PendCount;
  return;
}
