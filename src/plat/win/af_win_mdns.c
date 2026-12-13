/**
 ******************************************************************************
 * @file    af_win_mdns.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows Win10+ WinDNS mDNS (_afar._tcp.local) 广播、安全取消与重入状态机（M6 闭环）。
 ******************************************************************************
 */

#include "af_win_int.h"

#include <windns.h>

#include <stdio.h>
#include <string.h>

#define AF_WIN_MDNS_MEMTAG      DM_MEM_TAG_JSON
#define AF_WIN_MDNS_WAIT_MS     500u
#define AF_WIN_MDNS_NAME_MAX    63u

typedef enum af_win_mdns_state
{
  AF_WIN_MDNS_IDLE = 0,
  AF_WIN_MDNS_REGISTERING = 1,
  AF_WIN_MDNS_REGISTERED = 2,
  AF_WIN_MDNS_DEREGISTERING = 3
} af_win_mdns_state_et;

typedef struct af_win_mdns_ctx
{
  _Atomic uint32 u32Ref;
  _Atomic int32 i32State;
  _Atomic uint32 u32LastStatus;
  PDNS_SERVICE_INSTANCE pstInitInst;
  PDNS_SERVICE_INSTANCE pstRegInst;
  HANDLE hRegDone;
  HANDLE hDeregDone;
} af_win_mdns_ctx_st;

static INIT_ONCE g_stMdnsOnce = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_stMdnsMtx;
static af_win_mdns_ctx_st *g_pstMdnsActive = NULL;
static DNS_SERVICE_CANCEL g_stMdnsCancel;

static BOOL CALLBACK af__mdns_once_cb(PINIT_ONCE pOnce, PVOID pvParam, PVOID *ppvCtx)
{
  (void)pOnce;
  (void)pvParam;
  (void)ppvCtx;
  InitializeCriticalSection(&g_stMdnsMtx);
  memset(&g_stMdnsCancel, 0, sizeof(g_stMdnsCancel));
  return TRUE;
}

static void af__mdns_ensure_init(void)
{
  (void)InitOnceExecuteOnce(&g_stMdnsOnce, af__mdns_once_cb, NULL, NULL);
}

static void af__mdns_ctx_release(dm_io af_win_mdns_ctx_st *pstCtx)
{
  uint32 u32Prev = 0u;

  if (NULL == pstCtx)
  {
    return;
  }
  u32Prev = atomic_fetch_sub_explicit(&pstCtx->u32Ref, 1u, memory_order_acq_rel);
  if (1u != u32Prev)
  {
    return;
  }
  if (NULL != pstCtx->pstRegInst)
  {
    DnsServiceFreeInstance(pstCtx->pstRegInst);
    pstCtx->pstRegInst = NULL;
  }
  if (NULL != pstCtx->pstInitInst)
  {
    DnsServiceFreeInstance(pstCtx->pstInitInst);
    pstCtx->pstInitInst = NULL;
  }
  if (NULL != pstCtx->hRegDone)
  {
    (void)CloseHandle(pstCtx->hRegDone);
    pstCtx->hRegDone = NULL;
  }
  if (NULL != pstCtx->hDeregDone)
  {
    (void)CloseHandle(pstCtx->hDeregDone);
    pstCtx->hDeregDone = NULL;
  }
  dm_free_tag(pstCtx);
}

static void af__mdns_sanitize_name(dm_in const char *pcName, dm_out char *pcOut, dm_in size_t uCap)
{
  size_t uLen = 0u;
  size_t i = 0u;
  size_t uOut = 0u;

  if ((NULL == pcOut) || (0u == uCap))
  {
    return;
  }
  if ((NULL == pcName) || ('\0' == pcName[0]))
  {
    snprintf(pcOut, uCap, "Afar");
    return;
  }
  uLen = strlen(pcName);
  if (uLen > AF_WIN_MDNS_NAME_MAX)
  {
    uLen = AF_WIN_MDNS_NAME_MAX;
    while ((uLen > 0u) && (0x80u == (((unsigned char)pcName[uLen]) & 0xC0u)))
    {
      uLen--;
    }
  }
  for (i = 0u; (i < uLen) && ((uOut + 1u) < uCap); i++)
  {
    unsigned char uc = (unsigned char)pcName[i];
    if ((uc < 0x20u) || ('.' == pcName[i]))
    {
      pcOut[uOut++] = '-';
    }
    else
    {
      pcOut[uOut++] = pcName[i];
    }
  }
  pcOut[uOut] = '\0';
  if ('\0' == pcOut[0])
  {
    snprintf(pcOut, uCap, "Afar");
  }
}

static VOID WINAPI af__mdns_reg_cb(DWORD dwStatus, PVOID pvCtx, PDNS_SERVICE_INSTANCE pstInst)
{
  af_win_mdns_ctx_st *pstCtx = (af_win_mdns_ctx_st *)pvCtx;
  PDNS_SERVICE_INSTANCE pstToFree = pstInst;

  if (NULL == pstCtx)
  {
    if (NULL != pstToFree)
    {
      DnsServiceFreeInstance(pstToFree);
    }
    return;
  }
  atomic_store_explicit(&pstCtx->u32LastStatus, (uint32)dwStatus, memory_order_release);
  if (ERROR_SUCCESS == dwStatus)
  {
    EnterCriticalSection(&g_stMdnsMtx);
    pstCtx->pstRegInst = pstInst;
    pstToFree = NULL;
    atomic_store_explicit(&pstCtx->i32State, (int32)AF_WIN_MDNS_REGISTERED, memory_order_release);
    LeaveCriticalSection(&g_stMdnsMtx);
  }
  else
  {
    atomic_store_explicit(&pstCtx->i32State, (int32)AF_WIN_MDNS_IDLE, memory_order_release);
  }
  if (NULL != pstToFree)
  {
    DnsServiceFreeInstance(pstToFree);
  }
  if (NULL != pstCtx->hRegDone)
  {
    (void)SetEvent(pstCtx->hRegDone);
  }
  af__mdns_ctx_release(pstCtx);
}

static VOID WINAPI af__mdns_dereg_cb(DWORD dwStatus, PVOID pvCtx, PDNS_SERVICE_INSTANCE pstInst)
{
  af_win_mdns_ctx_st *pstCtx = (af_win_mdns_ctx_st *)pvCtx;

  (void)dwStatus;
  if (NULL != pstInst)
  {
    DnsServiceFreeInstance(pstInst);
  }
  if (NULL == pstCtx)
  {
    return;
  }
  atomic_store_explicit(&pstCtx->i32State, (int32)AF_WIN_MDNS_IDLE, memory_order_release);
  if (NULL != pstCtx->hDeregDone)
  {
    (void)SetEvent(pstCtx->hDeregDone);
  }
  af__mdns_ctx_release(pstCtx);
}

static af_win_mdns_ctx_st *af__mdns_alloc_ctx(dm_in const char *pcName, dm_in uint16 u16Port)
{
  char acSafe[AF_WIN_MDNS_NAME_MAX + 1u];
  char acHost[256];
  char acSvcUtf8[256];
  char acHostUtf8[300];
  wchar_t awcSvc[256];
  wchar_t awcHost[300];
  PCWSTR apwcKeys[1] = {L"os"};
  PCWSTR apwcVals[1] = {L"windows"};
  af_win_mdns_ctx_st *pstCtx = NULL;

  af__mdns_sanitize_name(pcName, acSafe, sizeof(acSafe));
  af_plat_host_name(acHost, sizeof(acHost));
  snprintf(acSvcUtf8, sizeof(acSvcUtf8), "%s._afar._tcp.local", acSafe);
  snprintf(acHostUtf8, sizeof(acHostUtf8), "%s.local", acHost);
  if ((DM_SUCCESS != af_win_utf8_to_wide(acSvcUtf8, awcSvc, sizeof(awcSvc) / sizeof(awcSvc[0]))) ||
      (DM_SUCCESS != af_win_utf8_to_wide(acHostUtf8, awcHost, sizeof(awcHost) / sizeof(awcHost[0]))))
  {
    return NULL;
  }
  pstCtx = (af_win_mdns_ctx_st *)dm_calloc_tag(1u, sizeof(*pstCtx), AF_WIN_MDNS_MEMTAG);
  if (NULL == pstCtx)
  {
    return NULL;
  }
  atomic_init(&pstCtx->u32Ref, 1u);
  atomic_init(&pstCtx->i32State, (int32)AF_WIN_MDNS_IDLE);
  atomic_init(&pstCtx->u32LastStatus, 0u);
  pstCtx->hRegDone = CreateEventW(NULL, TRUE, FALSE, NULL);
  pstCtx->hDeregDone = CreateEventW(NULL, TRUE, FALSE, NULL);
  pstCtx->pstInitInst = DnsServiceConstructInstance(awcSvc, awcHost, NULL, NULL, u16Port, 0u, 0u,
                                                    1u, apwcKeys, apwcVals);
  if ((NULL == pstCtx->hRegDone) || (NULL == pstCtx->hDeregDone) || (NULL == pstCtx->pstInitInst))
  {
    af__mdns_ctx_release(pstCtx);
    return NULL;
  }
  return pstCtx;
}

int af_plat_bonjour_start(dm_in const char *pcName, dm_in uint16 u16Port)
{
  af_win_mdns_ctx_st *pstCtx = NULL;
  DNS_SERVICE_REGISTER_REQUEST stReq;
  DWORD dwRc = 0u;

  if (0u == u16Port)
  {
    return DM_INVALID;
  }
  af__mdns_ensure_init();
  af_plat_bonjour_stop();

  pstCtx = af__mdns_alloc_ctx(pcName, u16Port);
  if (NULL == pstCtx)
  {
    return DM_ALLOC;
  }
  /* 2 个引用：1 归属 g_pstMdnsActive，1 归属异步注册回调，防止取消/超时 UAF */
  atomic_store_explicit(&pstCtx->u32Ref, 2u, memory_order_release);
  atomic_store_explicit(&pstCtx->i32State, (int32)AF_WIN_MDNS_REGISTERING, memory_order_release);

  memset(&stReq, 0, sizeof(stReq));
  stReq.Version = DNS_QUERY_REQUEST_VERSION1;
  stReq.InterfaceIndex = 0u;
  stReq.pServiceInstance = pstCtx->pstInitInst;
  stReq.pRegisterCompletionCallback = af__mdns_reg_cb;
  stReq.pQueryContext = pstCtx;
  stReq.unicastEnabled = FALSE;

  EnterCriticalSection(&g_stMdnsMtx);
  memset(&g_stMdnsCancel, 0, sizeof(g_stMdnsCancel));
  g_pstMdnsActive = pstCtx;
  LeaveCriticalSection(&g_stMdnsMtx);

  dwRc = DnsServiceRegister(&stReq, &g_stMdnsCancel);
  if (DNS_REQUEST_PENDING != dwRc)
  {
    DM_LOG_WARN("win mdns register degraded status=%lu", (unsigned long)dwRc);
    EnterCriticalSection(&g_stMdnsMtx);
    if (g_pstMdnsActive == pstCtx)
    {
      g_pstMdnsActive = NULL;
    }
    LeaveCriticalSection(&g_stMdnsMtx);
    atomic_store_explicit(&pstCtx->i32State, (int32)AF_WIN_MDNS_IDLE, memory_order_release);
    /* 未进入异步挂起状态，回调不会触发：释放回调引用 + 所有者引用 */
    af__mdns_ctx_release(pstCtx);
    af__mdns_ctx_release(pstCtx);
  }
  return DM_SUCCESS;
}

static void af__mdns_deregister_sync(dm_io af_win_mdns_ctx_st *pstCtx)
{
  PDNS_SERVICE_INSTANCE pstInst = NULL;
  DNS_SERVICE_REGISTER_REQUEST stReq;
  DNS_SERVICE_CANCEL stDeregCancel;
  DWORD dwRc = 0u;

  EnterCriticalSection(&g_stMdnsMtx);
  pstInst = (NULL != pstCtx->pstRegInst) ? pstCtx->pstRegInst : pstCtx->pstInitInst;
  LeaveCriticalSection(&g_stMdnsMtx);
  if (NULL == pstInst)
  {
    return;
  }
  atomic_fetch_add_explicit(&pstCtx->u32Ref, 1u, memory_order_acq_rel);
  atomic_store_explicit(&pstCtx->i32State, (int32)AF_WIN_MDNS_DEREGISTERING, memory_order_release);
  memset(&stReq, 0, sizeof(stReq));
  memset(&stDeregCancel, 0, sizeof(stDeregCancel));
  stReq.Version = DNS_QUERY_REQUEST_VERSION1;
  stReq.InterfaceIndex = 0u;
  stReq.pServiceInstance = pstInst;
  stReq.pRegisterCompletionCallback = af__mdns_dereg_cb;
  stReq.pQueryContext = pstCtx;
  stReq.unicastEnabled = FALSE;

  dwRc = DnsServiceDeRegister(&stReq, &stDeregCancel);
  if (DNS_REQUEST_PENDING == dwRc)
  {
    (void)WaitForSingleObject(pstCtx->hDeregDone, AF_WIN_MDNS_WAIT_MS);
    if (NULL != stDeregCancel.reserved)
    {
      (void)DnsServiceRegisterCancel(&stDeregCancel);
    }
  }
  else
  {
    atomic_store_explicit(&pstCtx->i32State, (int32)AF_WIN_MDNS_IDLE, memory_order_release);
    af__mdns_ctx_release(pstCtx);
  }
}

void af_plat_bonjour_stop(void)
{
  af_win_mdns_ctx_st *pstCtx = NULL;
  DNS_SERVICE_CANCEL stCancel;
  int32 i32State = (int32)AF_WIN_MDNS_IDLE;

  af__mdns_ensure_init();
  EnterCriticalSection(&g_stMdnsMtx);
  pstCtx = g_pstMdnsActive;
  g_pstMdnsActive = NULL;
  stCancel = g_stMdnsCancel;
  memset(&g_stMdnsCancel, 0, sizeof(g_stMdnsCancel));
  LeaveCriticalSection(&g_stMdnsMtx);

  if (NULL == pstCtx)
  {
    return;
  }
  i32State = atomic_load_explicit(&pstCtx->i32State, memory_order_acquire);
  if ((int32)AF_WIN_MDNS_REGISTERING == i32State)
  {
    (void)DnsServiceRegisterCancel(&stCancel);
    (void)WaitForSingleObject(pstCtx->hRegDone, AF_WIN_MDNS_WAIT_MS);
    i32State = atomic_load_explicit(&pstCtx->i32State, memory_order_acquire);
  }
  if ((int32)AF_WIN_MDNS_REGISTERED == i32State)
  {
    af__mdns_deregister_sync(pstCtx);
    if (NULL != stCancel.reserved)
    {
      (void)DnsServiceRegisterCancel(&stCancel);
    }
  }
  af__mdns_ctx_release(pstCtx);
}

/* ============================ 测试观测辅助接口 ============================ */

int af_win_mdns_get_state(void)
{
  int iState = (int)AF_WIN_MDNS_IDLE;

  af__mdns_ensure_init();
  EnterCriticalSection(&g_stMdnsMtx);
  if (NULL != g_pstMdnsActive)
  {
    iState = (int)atomic_load_explicit(&g_pstMdnsActive->i32State, memory_order_acquire);
  }
  LeaveCriticalSection(&g_stMdnsMtx);
  return iState;
}

bool_t af_win_mdns_wait_registered(dm_in uint32 u32TimeoutMs)
{
  af_win_mdns_ctx_st *pstCtx = NULL;
  bool_t bOk = DM_FALSE;

  af__mdns_ensure_init();
  EnterCriticalSection(&g_stMdnsMtx);
  pstCtx = g_pstMdnsActive;
  if (NULL != pstCtx)
  {
    atomic_fetch_add_explicit(&pstCtx->u32Ref, 1u, memory_order_acq_rel);
  }
  LeaveCriticalSection(&g_stMdnsMtx);

  if (NULL == pstCtx)
  {
    return DM_FALSE;
  }
  (void)WaitForSingleObject(pstCtx->hRegDone, u32TimeoutMs);
  bOk = ((int32)AF_WIN_MDNS_REGISTERED ==
         atomic_load_explicit(&pstCtx->i32State, memory_order_acquire))
            ? DM_TRUE
            : DM_FALSE;
  af__mdns_ctx_release(pstCtx);
  return bOk;
}
