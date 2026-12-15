/**
 ******************************************************************************
 * @file    af_win_touch.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-040 Windows 原生多点触控透传（动态解析 SyntheticPointer API、10 指帧同步与防鬼触点）。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_touch"

#include "af_win_int.h"
#include "af_direct_proto.h"
#include "base/af_diag.h"

#include <math.h>
#include <process.h>
#include <stdlib.h>
#include <string.h>

#define AF_WIN_TOUCH_CONTACT_HALF_PX 4L
#define AF_WIN_TOUCH_PRESSURE        512u
#define AF_WIN_TOUCH_RELEASE_ALL_ID  0xFFu
#define AF_WIN_TOUCH_HB_INTERVAL_MS  50u
#define AF_WIN_TOUCH_HB_MIN_ELAPSED  45ULL

typedef HSYNTHETICPOINTERDEVICE(WINAPI *af_win_create_syn_ptr_fn)(POINTER_INPUT_TYPE uType,
                                                                  ULONG uMaxCnt,
                                                                  POINTER_FEEDBACK_MODE uMode);
typedef BOOL(WINAPI *af_win_inject_syn_ptr_fn)(HSYNTHETICPOINTERDEVICE hDev,
                                               const POINTER_TYPE_INFO *pstInfo, UINT32 u32Cnt);
typedef VOID(WINAPI *af_win_destroy_syn_ptr_fn)(HSYNTHETICPOINTERDEVICE hDev);
typedef BOOL (*af_win_touch_cursor_hook_fn)(dm_in int iX, dm_in int iY);

typedef struct af__win_touch_slot
{
  bool_t bActive;
  LONG lX;
  LONG lY;
} af__win_touch_slot_st;

typedef struct af__win_touch_hb_arg
{
  HANDLE hStop;
  HANDLE hWake;
} af__win_touch_hb_arg_st;

typedef struct af__win_touch_state
{
  SRWLOCK stLock;
  bool_t bApisResolved;
  bool_t bAtexitReg;
  af_win_create_syn_ptr_fn pfCreateSynPtr;
  af_win_inject_syn_ptr_fn pfInjectSynPtr;
  af_win_destroy_syn_ptr_fn pfDestroySynPtr;
  HSYNTHETICPOINTERDEVICE hDev;
  af__win_touch_slot_st astSlots[AF_DP_TOUCH_MAX_CONTACTS];
  af_win_touch_inject_hook_fn pfInjectHook;
  af_win_touch_avail_hook_fn pfAvailHook;
  af_win_touch_desk_hook_fn pfDeskHook;
  af_win_touch_cursor_hook_fn pfCursorHook;
  bool_t bVDeskOriginOverride;
  LONG lVDeskOriginX;
  LONG lVDeskOriginY;
  bool_t bSecMode;
  uint8 u8SecId;
  HANDLE hHbThread;
  HANDLE hHbStopEv;
  HANDLE hHbWakeEv;
  uint64 u64LastSubmitMs;
} af__win_touch_state_st;

static af__win_touch_state_st g_stTouch = {
    .stLock = SRWLOCK_INIT,
    .u8SecId = AF_WIN_TOUCH_RELEASE_ALL_ID,
};
static _Atomic uint64 g_u64WinTouchEv = 0ULL;
static _Atomic uint64 g_u64WinTouchFail = 0ULL;

static void af__win_touch_log_summary(dm_in const char *pcTag)
{
  uint64 u64Ev = af_diag_load(&g_u64WinTouchEv);
  uint64 u64Fail = af_diag_load(&g_u64WinTouchFail);

  if ((u64Ev > 0ULL) || (u64Fail > 0ULL))
  {
    DM_LOG_INFO("win_touch %s: touch=%llu fail=%llu", pcTag, (unsigned long long)u64Ev,
                (unsigned long long)u64Fail);
  }
}

static void af__win_touch_fill_entry(dm_out POINTER_TYPE_INFO *pstOut, dm_in uint32 u32Id,
                                     dm_in LONG lX, dm_in LONG lY, dm_in POINTER_FLAGS u32Flags);

/* ============================ 动态 API 解析与生命周期管理 ============================ */

static void af__win_touch_resolve_locked(void)
{
  HMODULE hUser32 = NULL;

  if (g_stTouch.bApisResolved) { return; }
  g_stTouch.bApisResolved = DM_TRUE;
  hUser32 = GetModuleHandleW(L"user32.dll");
  if (NULL == hUser32) { return; }
  g_stTouch.pfCreateSynPtr =
      (af_win_create_syn_ptr_fn)GetProcAddress(hUser32, "CreateSyntheticPointerDevice");
  g_stTouch.pfInjectSynPtr =
      (af_win_inject_syn_ptr_fn)GetProcAddress(hUser32, "InjectSyntheticPointerInput");
  g_stTouch.pfDestroySynPtr =
      (af_win_destroy_syn_ptr_fn)GetProcAddress(hUser32, "DestroySyntheticPointerDevice");
}

static bool_t af__win_touch_apis_ready_locked(void)
{
  af__win_touch_resolve_locked();
  return ((NULL != g_stTouch.pfCreateSynPtr) && (NULL != g_stTouch.pfInjectSynPtr) &&
          (NULL != g_stTouch.pfDestroySynPtr))
             ? DM_TRUE
             : DM_FALSE;
}

static void af__win_touch_destroy_dev_locked(void)
{
  if ((NULL != g_stTouch.hDev) && (NULL != g_stTouch.pfDestroySynPtr))
  {
    g_stTouch.pfDestroySynPtr(g_stTouch.hDev);
  }
  g_stTouch.hDev = NULL;
}

static bool_t af__win_touch_is_default_desktop(void)
{
  if (NULL != g_stTouch.pfDeskHook) { return g_stTouch.pfDeskHook(); }
  return af_win_input_desktop_is_default();
}

static bool_t af__win_touch_has_active_locked(void)
{
  uint32 i = 0u;

  for (i = 0u; i < AF_DP_TOUCH_MAX_CONTACTS; i++)
  {
    if (g_stTouch.astSlots[i].bActive) { return DM_TRUE; }
  }
  return DM_FALSE;
}

static void af__win_touch_join_close_hb(dm_in HANDLE hTh, dm_in HANDLE hStop, dm_in HANDLE hWake)
{
  if (NULL != hTh) { (void)WaitForSingleObject(hTh, INFINITE); (void)CloseHandle(hTh); }
  if (NULL != hStop) { (void)CloseHandle(hStop); }
  if (NULL != hWake) { (void)CloseHandle(hWake); }
}

static DWORD af__win_touch_hb_step_locked(dm_in bool_t bForceTick)
{
  POINTER_TYPE_INFO astFrame[AF_DP_TOUCH_MAX_CONTACTS];
  uint32 u32Cnt = 0u;
  uint32 i = 0u;
  uint64 u64Now = 0u;

  if (g_stTouch.bSecMode) { return INFINITE; }
  for (i = 0u; i < AF_DP_TOUCH_MAX_CONTACTS; i++)
  {
    if (g_stTouch.astSlots[i].bActive)
    {
      af__win_touch_fill_entry(&astFrame[u32Cnt++], i, g_stTouch.astSlots[i].lX,
                               g_stTouch.astSlots[i].lY,
                               POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT);
    }
  }
  if (0u == u32Cnt) { return INFINITE; }
  u64Now = GetTickCount64();
  if (!bForceTick)
  {
    uint64 u64El = (u64Now >= g_stTouch.u64LastSubmitMs)
                       ? (u64Now - g_stTouch.u64LastSubmitMs)
                       : (uint64)AF_WIN_TOUCH_HB_INTERVAL_MS;
    if (u64El < AF_WIN_TOUCH_HB_MIN_ELAPSED)
    {
      return (DWORD)((uint64)AF_WIN_TOUCH_HB_INTERVAL_MS - u64El);
    }
  }
  if (NULL != g_stTouch.pfInjectHook)
  {
    (void)g_stTouch.pfInjectHook(astFrame, (UINT32)u32Cnt);
    g_stTouch.u64LastSubmitMs = u64Now;
    return AF_WIN_TOUCH_HB_INTERVAL_MS;
  }
  if ((NULL == g_stTouch.hDev) || (NULL == g_stTouch.pfInjectSynPtr) ||
      (!g_stTouch.pfInjectSynPtr(g_stTouch.hDev, astFrame, (UINT32)u32Cnt)))
  {
    af_diag_inc(&g_u64WinTouchFail);
    DM_LOG_WARN("touch heartbeat inject failed contacts=%u err=%lu, resetting dev", u32Cnt,
                (unsigned long)GetLastError());
    af__win_touch_destroy_dev_locked();
    memset(g_stTouch.astSlots, 0, sizeof(g_stTouch.astSlots));
    return INFINITE;
  }
  g_stTouch.u64LastSubmitMs = u64Now;
  return AF_WIN_TOUCH_HB_INTERVAL_MS;
}

static unsigned __stdcall af__win_touch_hb_thread(void *pvArg)
{
  af__win_touch_hb_arg_st stArg = *(af__win_touch_hb_arg_st *)pvArg;
  HANDLE ahWait[2] = {stArg.hStop, stArg.hWake};
  DWORD dwWait = INFINITE;

  (void)HeapFree(GetProcessHeap(), 0u, pvArg);
  for (;;)
  {
    DWORD dwW = WaitForMultipleObjects(2u, ahWait, FALSE, dwWait);
    if ((WAIT_OBJECT_0 == dwW) || (WAIT_FAILED == dwW)) { break; }
    AcquireSRWLockExclusive(&g_stTouch.stLock);
    if (WAIT_OBJECT_0 == WaitForSingleObject(stArg.hStop, 0u))
    {
      ReleaseSRWLockExclusive(&g_stTouch.stLock);
      break;
    }
    dwWait = af__win_touch_hb_step_locked(DM_FALSE);
    ReleaseSRWLockExclusive(&g_stTouch.stLock);
  }
  return 0u;
}

static void af__win_touch_atexit(void)
{
  HANDLE hTh = NULL;
  HANDLE hStop = NULL;
  HANDLE hWake = NULL;

  AcquireSRWLockExclusive(&g_stTouch.stLock);
  hTh = g_stTouch.hHbThread;
  hStop = g_stTouch.hHbStopEv;
  hWake = g_stTouch.hHbWakeEv;
  g_stTouch.hHbThread = NULL;
  g_stTouch.hHbStopEv = NULL;
  g_stTouch.hHbWakeEv = NULL;
  if (NULL != hStop) { (void)SetEvent(hStop); }
  af__win_touch_destroy_dev_locked();
  memset(g_stTouch.astSlots, 0, sizeof(g_stTouch.astSlots));
  g_stTouch.u64LastSubmitMs = 0u;
  ReleaseSRWLockExclusive(&g_stTouch.stLock);
  af__win_touch_join_close_hb(hTh, hStop, hWake);
}

static void af__win_touch_ensure_hb_locked(void)
{
  HANDLE hStop = NULL;
  HANDLE hWake = NULL;
  af__win_touch_hb_arg_st *pstArg = NULL;
  uintptr_t uTh = 0u;

  if ((NULL != g_stTouch.hHbThread) || (NULL != g_stTouch.pfInjectHook)) { return; }
  hStop = CreateEventW(NULL, TRUE, FALSE, NULL);
  hWake = CreateEventW(NULL, FALSE, FALSE, NULL);
  pstArg = (af__win_touch_hb_arg_st *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*pstArg));
  if ((NULL == hStop) || (NULL == hWake) || (NULL == pstArg))
  {
    if (NULL != pstArg) { (void)HeapFree(GetProcessHeap(), 0u, pstArg); }
    if (NULL != hStop) { (void)CloseHandle(hStop); }
    if (NULL != hWake) { (void)CloseHandle(hWake); }
    return;
  }
  pstArg->hStop = hStop;
  pstArg->hWake = hWake;
  uTh = _beginthreadex(NULL, 0u, af__win_touch_hb_thread, pstArg, 0u, NULL);
  if (0u == uTh)
  {
    (void)HeapFree(GetProcessHeap(), 0u, pstArg);
    (void)CloseHandle(hStop);
    (void)CloseHandle(hWake);
    return;
  }
  g_stTouch.hHbThread = (HANDLE)uTh;
  g_stTouch.hHbStopEv = hStop;
  g_stTouch.hHbWakeEv = hWake;
  if (!g_stTouch.bAtexitReg)
  {
    (void)atexit(af__win_touch_atexit);
    g_stTouch.bAtexitReg = DM_TRUE;
  }
}

static bool_t af__win_touch_ensure_dev_locked(void)
{
  if (NULL != g_stTouch.hDev) { return DM_TRUE; }
  if ((!af__win_touch_apis_ready_locked()) || (!af__win_touch_is_default_desktop()))
  {
    return DM_FALSE;
  }
  g_stTouch.hDev =
      g_stTouch.pfCreateSynPtr(PT_TOUCH, AF_DP_TOUCH_MAX_CONTACTS, POINTER_FEEDBACK_DEFAULT);
  if (NULL == g_stTouch.hDev)
  {
    DM_LOG_WARN("CreateSyntheticPointerDevice(PT_TOUCH) failed err=%lu",
                (unsigned long)GetLastError());
    return DM_FALSE;
  }
  if (!g_stTouch.bAtexitReg)
  {
    (void)atexit(af__win_touch_atexit);
    g_stTouch.bAtexitReg = DM_TRUE;
  }
  return DM_TRUE;
}

/* ============================ 测试钩子与状态观测 ============================ */

void af_win_touch_set_inject_hook(dm_in af_win_touch_inject_hook_fn pfHook)
{
  AcquireSRWLockExclusive(&g_stTouch.stLock);
  g_stTouch.pfInjectHook = pfHook;
  ReleaseSRWLockExclusive(&g_stTouch.stLock);
}

void af_win_touch_set_avail_hook(dm_in af_win_touch_avail_hook_fn pfHook)
{
  AcquireSRWLockExclusive(&g_stTouch.stLock);
  g_stTouch.pfAvailHook = pfHook;
  ReleaseSRWLockExclusive(&g_stTouch.stLock);
}

void af_win_touch_set_desk_hook(dm_in af_win_touch_desk_hook_fn pfHook)
{
  AcquireSRWLockExclusive(&g_stTouch.stLock);
  g_stTouch.pfDeskHook = pfHook;
  ReleaseSRWLockExclusive(&g_stTouch.stLock);
}

void af_win_touch_set_cursor_hook(dm_in af_win_touch_cursor_hook_fn pfHook)
{
  AcquireSRWLockExclusive(&g_stTouch.stLock);
  g_stTouch.pfCursorHook = pfHook;
  ReleaseSRWLockExclusive(&g_stTouch.stLock);
}

void af_win_touch_set_vdesk_origin_override(dm_in bool_t bEnable, dm_in LONG lOriginX,
                                            dm_in LONG lOriginY)
{
  AcquireSRWLockExclusive(&g_stTouch.stLock);
  g_stTouch.bVDeskOriginOverride = bEnable;
  g_stTouch.lVDeskOriginX = bEnable ? lOriginX : 0L;
  g_stTouch.lVDeskOriginY = bEnable ? lOriginY : 0L;
  ReleaseSRWLockExclusive(&g_stTouch.stLock);
}

void af_win_touch_heartbeat_tick_for_test(void)
{
  AcquireSRWLockExclusive(&g_stTouch.stLock);
  (void)af__win_touch_hb_step_locked(DM_TRUE);
  ReleaseSRWLockExclusive(&g_stTouch.stLock);
}

void af_win_touch_reset_state(void)
{
  HANDLE hTh = NULL;
  HANDLE hStop = NULL;
  HANDLE hWake = NULL;

  AcquireSRWLockExclusive(&g_stTouch.stLock);
  hTh = g_stTouch.hHbThread;
  hStop = g_stTouch.hHbStopEv;
  hWake = g_stTouch.hHbWakeEv;
  g_stTouch.hHbThread = NULL;
  g_stTouch.hHbStopEv = NULL;
  g_stTouch.hHbWakeEv = NULL;
  if (NULL != hStop) { (void)SetEvent(hStop); }
  af__win_touch_destroy_dev_locked();
  memset(g_stTouch.astSlots, 0, sizeof(g_stTouch.astSlots));
  g_stTouch.pfInjectHook = NULL;
  g_stTouch.pfAvailHook = NULL;
  g_stTouch.pfDeskHook = NULL;
  g_stTouch.pfCursorHook = NULL;
  g_stTouch.bVDeskOriginOverride = DM_FALSE;
  g_stTouch.lVDeskOriginX = 0L;
  g_stTouch.lVDeskOriginY = 0L;
  g_stTouch.bSecMode = DM_FALSE;
  g_stTouch.u8SecId = AF_WIN_TOUCH_RELEASE_ALL_ID;
  g_stTouch.u64LastSubmitMs = 0u;
  ReleaseSRWLockExclusive(&g_stTouch.stLock);
  af__win_touch_join_close_hb(hTh, hStop, hWake);
  af__win_touch_log_summary("reset");
  atomic_store_explicit(&g_u64WinTouchEv, 0ULL, memory_order_relaxed);
  atomic_store_explicit(&g_u64WinTouchFail, 0ULL, memory_order_relaxed);
}

void af_win_touch_diag_get(dm_out af_plat_input_diag_st *pstOut)
{
  if (NULL == pstOut)
  {
    return;
  }
  memset(pstOut, 0, sizeof(*pstOut));
  pstOut->u64TouchEv = af_diag_load(&g_u64WinTouchEv);
  pstOut->u64InjectFail = af_diag_load(&g_u64WinTouchFail);
}

uint32 af_win_touch_active_count(void)
{
  uint32 u32Cnt = 0u;
  uint32 i = 0u;

  AcquireSRWLockShared(&g_stTouch.stLock);
  for (i = 0u; i < AF_DP_TOUCH_MAX_CONTACTS; i++)
  {
    if (g_stTouch.astSlots[i].bActive) { u32Cnt++; }
  }
  ReleaseSRWLockShared(&g_stTouch.stLock);
  return u32Cnt;
}

/* ============================ 触控帧组装与原生多指注入 ============================ */

static void af__win_touch_vdesk_origin_locked(dm_out LONG *plOriginX, dm_out LONG *plOriginY)
{
  if (g_stTouch.bVDeskOriginOverride)
  {
    *plOriginX = g_stTouch.lVDeskOriginX;
    *plOriginY = g_stTouch.lVDeskOriginY;
    return;
  }
  *plOriginX = (LONG)GetSystemMetrics(SM_XVIRTUALSCREEN);
  *plOriginY = (LONG)GetSystemMetrics(SM_YVIRTUALSCREEN);
}

static void af__win_touch_fill_entry(dm_out POINTER_TYPE_INFO *pstOut, dm_in uint32 u32Id,
                                     dm_in LONG lX, dm_in LONG lY, dm_in POINTER_FLAGS u32Flags)
{
  LONG lVdeskX = 0L;
  LONG lVdeskY = 0L;
  int64 i64RelX = 0;
  int64 i64RelY = 0;
  LONG lRelX = 0L;
  LONG lRelY = 0L;
  LONG lLeft = 0L;
  LONG lTop = 0L;
  LONG lRight = 0L;
  LONG lBottom = 0L;

  /* AF-077: InjectSyntheticPointerInput 要求 ptPixelLocation/rcContact 为相对虚拟桌面原点的非负偏移 */
  af__win_touch_vdesk_origin_locked(&lVdeskX, &lVdeskY);
  i64RelX = (int64)lX - (int64)lVdeskX;
  i64RelY = (int64)lY - (int64)lVdeskY;
  lRelX = (i64RelX > 0) ? (LONG)i64RelX : 0L;
  lRelY = (i64RelY > 0) ? (LONG)i64RelY : 0L;
  lLeft = (lRelX > AF_WIN_TOUCH_CONTACT_HALF_PX) ? (lRelX - AF_WIN_TOUCH_CONTACT_HALF_PX) : 0L;
  lTop = (lRelY > AF_WIN_TOUCH_CONTACT_HALF_PX) ? (lRelY - AF_WIN_TOUCH_CONTACT_HALF_PX) : 0L;
  lRight = lRelX + AF_WIN_TOUCH_CONTACT_HALF_PX;
  lBottom = lRelY + AF_WIN_TOUCH_CONTACT_HALF_PX;
  if (lRight < lLeft) { lRight = lLeft; }
  if (lBottom < lTop) { lBottom = lTop; }

  memset(pstOut, 0, sizeof(*pstOut));
  pstOut->type = PT_TOUCH;
  pstOut->touchInfo.pointerInfo.pointerType = PT_TOUCH;
  pstOut->touchInfo.pointerInfo.pointerId = u32Id;
  pstOut->touchInfo.pointerInfo.pointerFlags = u32Flags;
  pstOut->touchInfo.pointerInfo.ptPixelLocation.x = lRelX;
  pstOut->touchInfo.pointerInfo.ptPixelLocation.y = lRelY;
  pstOut->touchInfo.touchFlags = TOUCH_FLAG_NONE;
  pstOut->touchInfo.touchMask = TOUCH_MASK_CONTACTAREA | TOUCH_MASK_PRESSURE;
  pstOut->touchInfo.rcContact.left = lLeft;
  pstOut->touchInfo.rcContact.right = lRight;
  pstOut->touchInfo.rcContact.top = lTop;
  pstOut->touchInfo.rcContact.bottom = lBottom;
  pstOut->touchInfo.pressure = AF_WIN_TOUCH_PRESSURE;
}

static bool_t af__win_touch_submit_locked(dm_in const POINTER_TYPE_INFO *pastFrame,
                                          dm_in uint32 u32Cnt)
{
  bool_t bIsDef = DM_TRUE;

  if ((NULL == pastFrame) || (0u == u32Cnt)) { return DM_TRUE; }
  if (NULL != g_stTouch.pfInjectHook)
  {
    (void)g_stTouch.pfInjectHook(pastFrame, (UINT32)u32Cnt);
    return DM_TRUE;
  }
  if (!af__win_touch_ensure_dev_locked()) { af_diag_inc(&g_u64WinTouchFail); return DM_FALSE; }
  if (g_stTouch.pfInjectSynPtr(g_stTouch.hDev, pastFrame, (UINT32)u32Cnt)) { return DM_TRUE; }
  /* Desktop switched (UAC/Lockscreen) or handle went stale: check desktop without tainting thread */
  bIsDef = af__win_touch_is_default_desktop();
  af__win_touch_destroy_dev_locked();
  if (!bIsDef) { af_diag_inc(&g_u64WinTouchFail); return DM_FALSE; }
  if (af__win_touch_ensure_dev_locked() &&
      g_stTouch.pfInjectSynPtr(g_stTouch.hDev, pastFrame, (UINT32)u32Cnt))
  {
    return DM_TRUE;
  }
  af_diag_inc(&g_u64WinTouchFail);
  DM_LOG_WARN("InjectSyntheticPointerInput failed after recreate cnt=%u err=%lu", u32Cnt,
              (unsigned long)GetLastError());
  return DM_FALSE;
}

static void af__win_touch_dispatch_mouse_fallback(dm_in const af_inject_touch_st *pstEv)
{
  af_inject_mouse_st stM;

  if (!isfinite(pstEv->dX) || !isfinite(pstEv->dY)) { return; }
  memset(&stM, 0, sizeof(stM));
  stM.dX = pstEv->dX;
  stM.dY = pstEv->dY;
  stM.u8Btn = 0u;
  if (AF_TOUCH_DOWN == pstEv->u8Phase) { stM.u8Kind = 1u; }
  else if (AF_TOUCH_MOVE == pstEv->u8Phase) { stM.u8Kind = 3u; }
  else { stM.u8Kind = 2u; }
  af_plat_inject_mouse(&stM);
}

static void af__win_touch_cancel_all_locked(void)
{
  POINTER_TYPE_INFO astFrame[AF_DP_TOUCH_MAX_CONTACTS];
  uint32 u32Cnt = 0u;
  uint32 i = 0u;

  for (i = 0u; i < AF_DP_TOUCH_MAX_CONTACTS; i++)
  {
    if (g_stTouch.astSlots[i].bActive)
    {
      af__win_touch_fill_entry(&astFrame[u32Cnt], i, g_stTouch.astSlots[i].lX,
                               g_stTouch.astSlots[i].lY, POINTER_FLAG_UP | POINTER_FLAG_CANCELED);
      g_stTouch.astSlots[i].bActive = DM_FALSE;
      u32Cnt++;
    }
  }
  if ((u32Cnt > 0u) && (!af__win_touch_submit_locked(astFrame, u32Cnt)))
  {
    DM_LOG_WARN("touch RELEASE_ALL cancel submit failed contacts=%u err=%lu", u32Cnt,
                (unsigned long)GetLastError());
  }
}

static bool_t af__win_touch_step_slot(dm_in const af_inject_touch_st *pstEv,
                                      dm_out POINTER_FLAGS *pu32ChangedFlags,
                                      dm_out bool_t *pbDeactivateAfter)
{
  uint8 u8Id = pstEv->u8ContactId;
  af__win_touch_slot_st *pstSlot = &g_stTouch.astSlots[u8Id];
  bool_t bFinite = (isfinite(pstEv->dX) && isfinite(pstEv->dY)) ? DM_TRUE : DM_FALSE;

  *pbDeactivateAfter = DM_FALSE;
  if (AF_TOUCH_DOWN == pstEv->u8Phase)
  {
    if (!bFinite) { return DM_FALSE; }
    pstSlot->lX = (LONG)llround(pstEv->dX);
    pstSlot->lY = (LONG)llround(pstEv->dY);
    *pu32ChangedFlags = pstSlot->bActive
                            ? (POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT)
                            : (POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT);
    pstSlot->bActive = DM_TRUE;
    return DM_TRUE;
  }
  if (!pstSlot->bActive) { return DM_FALSE; }
  if (bFinite)
  {
    pstSlot->lX = (LONG)llround(pstEv->dX);
    pstSlot->lY = (LONG)llround(pstEv->dY);
  }
  if (AF_TOUCH_MOVE == pstEv->u8Phase)
  {
    *pu32ChangedFlags = POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
    return DM_TRUE;
  }
  *pu32ChangedFlags = (AF_TOUCH_CANCEL == pstEv->u8Phase)
                          ? (POINTER_FLAG_UP | POINTER_FLAG_CANCELED)
                          : POINTER_FLAG_UP;
  *pbDeactivateAfter = DM_TRUE;
  return DM_TRUE;
}

bool_t af_plat_has_native_touch(void)
{
  bool_t bAvail = DM_FALSE;

  AcquireSRWLockExclusive(&g_stTouch.stLock);
  bAvail = (NULL != g_stTouch.pfAvailHook) ? g_stTouch.pfAvailHook()
                                           : af__win_touch_apis_ready_locked();
  ReleaseSRWLockExclusive(&g_stTouch.stLock);
  return bAvail;
}

static bool_t af__win_touch_try_sec_desk_locked(dm_in const af_inject_touch_st *pstEv,
                                                dm_out bool_t *pbMouseFallback,
                                                dm_out bool_t *pbNeedSecUp)
{
  bool_t bIsDef = DM_TRUE;

  *pbMouseFallback = DM_FALSE;
  *pbNeedSecUp = DM_FALSE;
  if ((NULL != g_stTouch.pfInjectHook) && (NULL == g_stTouch.pfDeskHook)) { return DM_FALSE; }
  bIsDef = af__win_touch_is_default_desktop();
  if (!bIsDef)
  {
    if (!g_stTouch.bSecMode)
    {
      bool_t bWasAct = g_stTouch.astSlots[pstEv->u8ContactId].bActive;
      memset(g_stTouch.astSlots, 0, sizeof(g_stTouch.astSlots));
      af__win_touch_destroy_dev_locked();
      g_stTouch.bSecMode = DM_TRUE;
      if (bWasAct && (AF_TOUCH_MOVE == pstEv->u8Phase))
      {
        g_stTouch.u8SecId = pstEv->u8ContactId;
        *pbMouseFallback = DM_TRUE;
        return DM_TRUE;
      }
      if (bWasAct && ((AF_TOUCH_UP == pstEv->u8Phase) || (AF_TOUCH_CANCEL == pstEv->u8Phase)))
      {
        *pbMouseFallback = DM_TRUE;
        return DM_TRUE;
      }
    }
    if ((AF_TOUCH_DOWN == pstEv->u8Phase) && (AF_WIN_TOUCH_RELEASE_ALL_ID == g_stTouch.u8SecId))
    {
      g_stTouch.u8SecId = pstEv->u8ContactId;
      *pbMouseFallback = DM_TRUE;
    }
    else if (g_stTouch.u8SecId == pstEv->u8ContactId)
    {
      *pbMouseFallback = DM_TRUE;
      if ((AF_TOUCH_UP == pstEv->u8Phase) || (AF_TOUCH_CANCEL == pstEv->u8Phase))
      {
        g_stTouch.u8SecId = AF_WIN_TOUCH_RELEASE_ALL_ID;
      }
    }
    return DM_TRUE;
  }
  if (g_stTouch.bSecMode)
  {
    if (AF_WIN_TOUCH_RELEASE_ALL_ID != g_stTouch.u8SecId) { *pbNeedSecUp = DM_TRUE; }
    g_stTouch.bSecMode = DM_FALSE;
    g_stTouch.u8SecId = AF_WIN_TOUCH_RELEASE_ALL_ID;
    af__win_touch_destroy_dev_locked();
  }
  return DM_FALSE;
}

static void af__win_touch_send_left_up(dm_in double dX, dm_in double dY)
{
  af_inject_mouse_st stUp;

  memset(&stUp, 0, sizeof(stUp));
  stUp.dX = isfinite(dX) ? dX : 0.0;
  stUp.dY = isfinite(dY) ? dY : 0.0;
  stUp.u8Kind = 2u;
  stUp.u8Btn = 0u;
  af_plat_inject_mouse(&stUp);
}

static uint32 af__win_touch_build_frame_locked(dm_in uint8 u8ChangedId,
                                               dm_in POINTER_FLAGS u32ChangedFlags,
                                               dm_out POINTER_TYPE_INFO astFrame[AF_DP_TOUCH_MAX_CONTACTS])
{
  uint32 u32Cnt = 0u;
  uint32 i = 0u;

  for (i = 0u; i < AF_DP_TOUCH_MAX_CONTACTS; i++)
  {
    if (g_stTouch.astSlots[i].bActive)
    {
      POINTER_FLAGS u32Fl =
          (i == u8ChangedId)
              ? u32ChangedFlags
              : (POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT);
      af__win_touch_fill_entry(&astFrame[u32Cnt++], i, g_stTouch.astSlots[i].lX,
                               g_stTouch.astSlots[i].lY, u32Fl);
    }
  }
  return u32Cnt;
}

static bool_t af__win_touch_should_sync_cursor(dm_in bool_t bWasIdle, dm_in uint8 u8Phase,
                                               dm_in POINTER_FLAGS u32ChangedFlags,
                                               dm_in uint32 u32Cnt)
{
  return (bWasIdle && (AF_TOUCH_DOWN == u8Phase) && (1u == u32Cnt) &&
          (0u != (u32ChangedFlags & POINTER_FLAG_DOWN)))
             ? DM_TRUE
             : DM_FALSE;
}

static void af__win_touch_sync_cursor_locked(dm_in LONG lX, dm_in LONG lY)
{
  if (NULL != g_stTouch.pfCursorHook)
  {
    af_plat_stream_note_remote_input();
    (void)g_stTouch.pfCursorHook((int)lX, (int)lY);
    return;
  }
  if ((NULL == g_stTouch.pfInjectHook) && af__win_touch_ensure_dev_locked())
  {
    /* AF-068: 单指主触点 DOWN 同步系统逻辑光标坐标，供 Electron/Chromium 长按菜单定位；
     * 先刷新远端输入时间戳避免触发 AF-027 物理鼠标唤醒，SetCursorPos 不会解除触控光标隐藏。 */
    af_plat_stream_note_remote_input();
    (void)SetCursorPos((int)lX, (int)lY);
  }
}

void af_plat_inject_touch(dm_in const af_inject_touch_st *pstEv)
{
  POINTER_TYPE_INFO astFrame[AF_DP_TOUCH_MAX_CONTACTS];
  POINTER_FLAGS u32ChangedFlags = 0u;
  bool_t bDeactivate = DM_FALSE;
  bool_t bMouseFallback = DM_FALSE;
  bool_t bNeedSecUp = DM_FALSE;
  bool_t bWasIdle = DM_FALSE;
  uint32 u32Cnt = 0u;

  if (NULL == pstEv) { return; }
  AcquireSRWLockExclusive(&g_stTouch.stLock);
  bWasIdle = (!af__win_touch_has_active_locked()) ? DM_TRUE : DM_FALSE;
  if ((AF_WIN_TOUCH_RELEASE_ALL_ID == pstEv->u8ContactId) && (AF_TOUCH_CANCEL == pstEv->u8Phase))
  {
    bool_t bHadSec = (AF_WIN_TOUCH_RELEASE_ALL_ID != g_stTouch.u8SecId) ? DM_TRUE : DM_FALSE;
    af__win_touch_cancel_all_locked();
    g_stTouch.u8SecId = AF_WIN_TOUCH_RELEASE_ALL_ID;
    g_stTouch.bSecMode = DM_FALSE;
    ReleaseSRWLockExclusive(&g_stTouch.stLock);
    af__win_touch_log_summary("stop");
    if (bHadSec) { af__win_touch_send_left_up(0.0, 0.0); }
    return;
  }
  if ((pstEv->u8ContactId >= AF_DP_TOUCH_MAX_CONTACTS) || (pstEv->u8Phase > AF_TOUCH_CANCEL))
  {
    ReleaseSRWLockExclusive(&g_stTouch.stLock);
    return;
  }
  af_diag_inc(&g_u64WinTouchEv);
  if (af__win_touch_try_sec_desk_locked(pstEv, &bMouseFallback, &bNeedSecUp))
  {
    ReleaseSRWLockExclusive(&g_stTouch.stLock);
    if (bMouseFallback) { af__win_touch_dispatch_mouse_fallback(pstEv); }
    return;
  }
  if (bNeedSecUp)
  {
    ReleaseSRWLockExclusive(&g_stTouch.stLock);
    af__win_touch_send_left_up(pstEv->dX, pstEv->dY);
    if ((AF_TOUCH_UP == pstEv->u8Phase) || (AF_TOUCH_CANCEL == pstEv->u8Phase)) { return; }
    AcquireSRWLockExclusive(&g_stTouch.stLock);
    bWasIdle = (!af__win_touch_has_active_locked()) ? DM_TRUE : DM_FALSE;
  }
  if (!af__win_touch_step_slot(pstEv, &u32ChangedFlags, &bDeactivate))
  {
    ReleaseSRWLockExclusive(&g_stTouch.stLock);
    return;
  }
  u32Cnt = af__win_touch_build_frame_locked(pstEv->u8ContactId, u32ChangedFlags, astFrame);
  if (bDeactivate) { g_stTouch.astSlots[pstEv->u8ContactId].bActive = DM_FALSE; }
  if (af__win_touch_should_sync_cursor(bWasIdle, pstEv->u8Phase, u32ChangedFlags, u32Cnt))
  {
    /* AF-068/AF-077: SetCursorPos 须使用未偏移的原始全局桌面坐标，严禁传偏移后的 ptPixelLocation */
    af__win_touch_sync_cursor_locked(g_stTouch.astSlots[pstEv->u8ContactId].lX,
                                     g_stTouch.astSlots[pstEv->u8ContactId].lY);
  }
  if (!af__win_touch_submit_locked(astFrame, u32Cnt))
  {
    memset(g_stTouch.astSlots, 0, sizeof(g_stTouch.astSlots));
    bMouseFallback = DM_TRUE;
  }
  else
  {
    g_stTouch.u64LastSubmitMs = GetTickCount64();
    if (af__win_touch_has_active_locked() && (NULL == g_stTouch.pfInjectHook))
    {
      af__win_touch_ensure_hb_locked();
      if (bWasIdle && (NULL != g_stTouch.hHbWakeEv)) { (void)SetEvent(g_stTouch.hHbWakeEv); }
    }
  }
  ReleaseSRWLockExclusive(&g_stTouch.stLock);
  if (bMouseFallback) { af__win_touch_dispatch_mouse_fallback(pstEv); }
}
