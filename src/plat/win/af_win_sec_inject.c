/**
 ******************************************************************************
 * @file    af_win_sec_inject.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-047 Windows 安全桌面按需常驻干净注入线程、静态深拷贝槽与零泄漏退出。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_sec_inject"

#include "af_win_int.h"

#include <process.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AF_WIN_SEC_SEND_MAX 8u
#define AF_WIN_SEC_WAIT_MS  500u
#define AF_WIN_SEC_IDLE_MS  200u

typedef struct af__sec_slot
{
  uint32 u32Seq;
  uint32 u32DoneSeq;
  UINT uCount;
  INPUT astInputs[AF_WIN_SEC_SEND_MAX];
  UINT uSent;
  bool_t bPending;
} af__sec_slot_st;

typedef struct af__sec_handles
{
  HANDLE hThread;
  HANDLE hReqEv;
  HANDLE hDoneEv;
  HANDLE hStopEv;
} af__sec_handles_st;

typedef struct af__sec_inj_state
{
  SRWLOCK stCallLock;
  SRWLOCK stLock;
  af__sec_handles_st stH;
  af__sec_handles_st stWorkerEv;
  af__sec_slot_st stSlot;
  wchar_t awcBoundDesk[128];
  uint32 u32Spawns;
  uint32 u32LastTid;
  bool_t bRunning;
  bool_t bAtexitReg;
  af_win_sec_send_hook_fn pfSendHook;
  af_win_sec_desk_hook_fn pfDeskHook;
} af__sec_inj_state_st;

static af__sec_inj_state_st g_stSecInj = {
    .stCallLock = SRWLOCK_INIT,
    .stLock = SRWLOCK_INIT,
};

static void af__sec_warn(dm_in const char *pcStep, dm_in const char *pcDesk, dm_in DWORD dwErr)
{
  static _Atomic uint64 s_u64LastMs = 0u;
  uint64 u64Now = GetTickCount64();
  uint64 u64Prev = atomic_load(&s_u64LastMs);

  if ((0u == u64Prev) || ((u64Now >= u64Prev) && ((u64Now - u64Prev) >= 5000ULL)))
  {
    if (atomic_compare_exchange_strong(&s_u64LastMs, &u64Prev, (0u == u64Now) ? 1u : u64Now))
    {
      DM_LOG_WARN("sec_inject %s failed desk=%s err=%lu is_system=%d", pcStep, pcDesk,
                  (unsigned long)dwErr, af_win_is_local_system() ? 1 : 0);
    }
  }
}

static bool_t af__sec_query_desk_name(dm_out wchar_t *pwcOut, dm_in size_t uCap)
{
  af_win_sec_desk_hook_fn pfDesk = NULL;

  AcquireSRWLockShared(&g_stSecInj.stLock);
  pfDesk = g_stSecInj.pfDeskHook;
  ReleaseSRWLockShared(&g_stSecInj.stLock);
  if (NULL != pfDesk) { return pfDesk(pwcOut, uCap); }
  return af_win_input_desktop_name(pwcOut, uCap);
}

static UINT af__sec_deliver_local(dm_in UINT uCount, dm_io INPUT *pstInputs,
                                  dm_in const char *pcDesk)
{
  const DWORD dwMove = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
  const DWORD dwClick =
      MOUSEEVENTF_LEFTDOWN | MOUSEEVENTF_LEFTUP | MOUSEEVENTF_RIGHTDOWN | MOUSEEVENTF_RIGHTUP;
  af_win_sec_send_hook_fn pfSend = NULL;
  UINT uSent = 0u;

  AcquireSRWLockShared(&g_stSecInj.stLock);
  pfSend = g_stSecInj.pfSendHook;
  ReleaseSRWLockShared(&g_stSecInj.stLock);
  if (NULL != pfSend) { return pfSend(uCount, pstInputs); }
  if ((2u == uCount) && (INPUT_MOUSE == pstInputs[0].type) && (INPUT_MOUSE == pstInputs[1].type) &&
      (dwMove == (pstInputs[0].mi.dwFlags & dwMove)) &&
      (0u != (pstInputs[1].mi.dwFlags & dwClick)))
  {
    UINT uSent0 = SendInput(1u, &pstInputs[0], (int)sizeof(INPUT));
    Sleep(8u);
    uSent = uSent0 + SendInput(1u, &pstInputs[1], (int)sizeof(INPUT));
  }
  else { uSent = SendInput(uCount, pstInputs, (int)sizeof(INPUT)); }
  if (uSent < uCount) { af__sec_warn("SendInput", pcDesk, GetLastError()); }
  return uSent;
}

static bool_t af__sec_worker_attach(dm_out wchar_t awcBound[128], dm_out char acDesk[64])
{
  af_win_sec_desk_hook_fn pfDesk = NULL;
  bool_t bDef = DM_FALSE;

  memset(awcBound, 0, sizeof(wchar_t) * 128u);
  snprintf(acDesk, 64u, "unknown");
  AcquireSRWLockShared(&g_stSecInj.stLock);
  pfDesk = g_stSecInj.pfDeskHook;
  ReleaseSRWLockShared(&g_stSecInj.stLock);
  if (NULL != pfDesk)
  {
    if (!pfDesk(awcBound, 128u)) { return DM_FALSE; }
    (void)af_win_wide_to_utf8(awcBound, acDesk, 64u);
    return DM_TRUE;
  }
  if (!af_win_attach_input_desktop_ex(&bDef, awcBound, 128u))
  {
    if (L'\0' != awcBound[0]) { (void)af_win_wide_to_utf8(awcBound, acDesk, 64u); }
    af__sec_warn("attach_input_desktop", acDesk, GetLastError());
    return DM_FALSE;
  }
  if (L'\0' != awcBound[0]) { (void)af_win_wide_to_utf8(awcBound, acDesk, 64u); }
  return DM_TRUE;
}

static bool_t af__sec_pop_slot(dm_out uint32 *pu32Seq, dm_out UINT *puCount,
                               dm_out INPUT astLocal[AF_WIN_SEC_SEND_MAX])
{
  bool_t bGot = DM_FALSE;

  AcquireSRWLockExclusive(&g_stSecInj.stLock);
  if (g_stSecInj.stSlot.bPending && (g_stSecInj.stSlot.uCount > 0u) &&
      (g_stSecInj.stSlot.uCount <= AF_WIN_SEC_SEND_MAX))
  {
    *pu32Seq = g_stSecInj.stSlot.u32Seq;
    *puCount = g_stSecInj.stSlot.uCount;
    memcpy(astLocal, g_stSecInj.stSlot.astInputs, (size_t)g_stSecInj.stSlot.uCount * sizeof(INPUT));
    g_stSecInj.stSlot.bPending = DM_FALSE;
    bGot = DM_TRUE;
  }
  ReleaseSRWLockExclusive(&g_stSecInj.stLock);
  return bGot;
}

static unsigned __stdcall af__win_sec_worker_thread(void *pvArg)
{
  af__sec_handles_st stEv = *(const af__sec_handles_st *)pvArg;
  HANDLE ahWait[2] = {stEv.hStopEv, stEv.hReqEv};
  wchar_t awcBound[128];
  char acDesk[64];

  if (!af__sec_worker_attach(awcBound, acDesk))
  {
    AcquireSRWLockExclusive(&g_stSecInj.stLock);
    g_stSecInj.bRunning = DM_FALSE;
    ReleaseSRWLockExclusive(&g_stSecInj.stLock);
    return 0u;
  }
  AcquireSRWLockExclusive(&g_stSecInj.stLock);
  memcpy(g_stSecInj.awcBoundDesk, awcBound, sizeof(g_stSecInj.awcBoundDesk));
  g_stSecInj.u32LastTid = (uint32)GetCurrentThreadId();
  g_stSecInj.bRunning = DM_TRUE;
  ReleaseSRWLockExclusive(&g_stSecInj.stLock);

  for (;;)
  {
    DWORD dwW = WaitForMultipleObjects(2u, ahWait, FALSE, AF_WIN_SEC_IDLE_MS);
    if ((WAIT_OBJECT_0 == dwW) || (WAIT_FAILED == dwW)) { break; }
    if (WAIT_TIMEOUT == dwW)
    {
      wchar_t awcCur[128];
      if (!af__sec_query_desk_name(awcCur, sizeof(awcCur) / sizeof(awcCur[0]))) { continue; }
      if ((0 == _wcsicmp(awcCur, L"Default")) || (0 != _wcsicmp(awcCur, awcBound))) { break; }
      continue;
    }
    if ((WAIT_OBJECT_0 + 1u) == dwW)
    {
      uint32 u32Seq = 0u;
      UINT uCnt = 0u;
      INPUT astLocal[AF_WIN_SEC_SEND_MAX];
      if (af__sec_pop_slot(&u32Seq, &uCnt, astLocal))
      {
        UINT uSent = af__sec_deliver_local(uCnt, astLocal, acDesk);
        AcquireSRWLockExclusive(&g_stSecInj.stLock);
        g_stSecInj.stSlot.uSent = uSent;
        g_stSecInj.stSlot.u32DoneSeq = u32Seq;
        (void)SetEvent(stEv.hDoneEv);
        ReleaseSRWLockExclusive(&g_stSecInj.stLock);
      }
    }
  }
  AcquireSRWLockExclusive(&g_stSecInj.stLock);
  g_stSecInj.bRunning = DM_FALSE;
  ReleaseSRWLockExclusive(&g_stSecInj.stLock);
  return 0u;
}

static void af__sec_join_and_close(dm_io af__sec_handles_st *pstH)
{
  if (NULL != pstH->hStopEv) { (void)SetEvent(pstH->hStopEv); }
  if (NULL != pstH->hThread)
  {
    (void)WaitForSingleObject(pstH->hThread, INFINITE);
    (void)CloseHandle(pstH->hThread);
    pstH->hThread = NULL;
  }
  if (NULL != pstH->hReqEv) { (void)CloseHandle(pstH->hReqEv); pstH->hReqEv = NULL; }
  if (NULL != pstH->hDoneEv) { (void)CloseHandle(pstH->hDoneEv); pstH->hDoneEv = NULL; }
  if (NULL != pstH->hStopEv) { (void)CloseHandle(pstH->hStopEv); pstH->hStopEv = NULL; }
}

static bool_t af__sec_ensure_worker(dm_in const wchar_t awcCurDesk[128])
{
  af__sec_handles_st stOld = {NULL, NULL, NULL, NULL};
  bool_t bNeedRebuild = DM_FALSE;
  uintptr_t uTh = 0u;

  AcquireSRWLockExclusive(&g_stSecInj.stLock);
  if (NULL != g_stSecInj.stH.hThread)
  {
    bool_t bExited =
        (WAIT_TIMEOUT != WaitForSingleObject(g_stSecInj.stH.hThread, 0u)) ? DM_TRUE : DM_FALSE;
    bool_t bDeskChg = ((L'\0' != awcCurDesk[0]) && (L'\0' != g_stSecInj.awcBoundDesk[0]) &&
                       (0 != _wcsicmp(awcCurDesk, g_stSecInj.awcBoundDesk)))
                          ? DM_TRUE
                          : DM_FALSE;
    if (bExited || bDeskChg)
    {
      stOld = g_stSecInj.stH;
      memset(&g_stSecInj.stH, 0, sizeof(g_stSecInj.stH));
      g_stSecInj.bRunning = DM_FALSE;
      bNeedRebuild = DM_TRUE;
    }
  }
  ReleaseSRWLockExclusive(&g_stSecInj.stLock);
  if (bNeedRebuild) { af__sec_join_and_close(&stOld); }

  AcquireSRWLockExclusive(&g_stSecInj.stLock);
  if (NULL != g_stSecInj.stH.hThread)
  {
    ReleaseSRWLockExclusive(&g_stSecInj.stLock);
    return DM_TRUE;
  }
  g_stSecInj.stH.hReqEv = CreateEventW(NULL, FALSE, FALSE, NULL);
  g_stSecInj.stH.hDoneEv = CreateEventW(NULL, TRUE, FALSE, NULL);
  g_stSecInj.stH.hStopEv = CreateEventW(NULL, TRUE, FALSE, NULL);
  if ((NULL == g_stSecInj.stH.hReqEv) || (NULL == g_stSecInj.stH.hDoneEv) ||
      (NULL == g_stSecInj.stH.hStopEv))
  {
    stOld = g_stSecInj.stH;
    memset(&g_stSecInj.stH, 0, sizeof(g_stSecInj.stH));
    ReleaseSRWLockExclusive(&g_stSecInj.stLock);
    af__sec_join_and_close(&stOld);
    return DM_FALSE;
  }
  g_stSecInj.stSlot.bPending = DM_FALSE;
  memcpy(g_stSecInj.awcBoundDesk, awcCurDesk, sizeof(g_stSecInj.awcBoundDesk));
  g_stSecInj.stWorkerEv = g_stSecInj.stH;
  uTh = _beginthreadex(NULL, 0u, af__win_sec_worker_thread, &g_stSecInj.stWorkerEv, 0u, NULL);
  if (0u == uTh)
  {
    stOld = g_stSecInj.stH;
    memset(&g_stSecInj.stH, 0, sizeof(g_stSecInj.stH));
    ReleaseSRWLockExclusive(&g_stSecInj.stLock);
    af__sec_join_and_close(&stOld);
    return DM_FALSE;
  }
  g_stSecInj.stH.hThread = (HANDLE)uTh;
  g_stSecInj.u32Spawns++;
  if (!g_stSecInj.bAtexitReg)
  {
    (void)atexit(af_win_sec_inject_shutdown);
    g_stSecInj.bAtexitReg = DM_TRUE;
  }
  ReleaseSRWLockExclusive(&g_stSecInj.stLock);
  return DM_TRUE;
}

/* ============================ 公开安全桌面常驻注入与生命周期接口 ============================ */

UINT af_win_send_input_clean_thread(dm_in UINT uCount, dm_in const INPUT *pstInputs)
{
  wchar_t awcCurDesk[128];
  HANDLE ahWait[2];
  uint32 u32MySeq = 0u;
  UINT uSent = 0u;
  DWORD dwWait = WAIT_FAILED;

  if ((0u == uCount) || (NULL == pstInputs)) { return 0u; }
  if (uCount > AF_WIN_SEC_SEND_MAX)
  {
    UINT uOff = 0u;
    while (uOff < uCount)
    {
      UINT uChunk = ((uCount - uOff) > AF_WIN_SEC_SEND_MAX) ? AF_WIN_SEC_SEND_MAX : (uCount - uOff);
      uSent += af_win_send_input_clean_thread(uChunk, pstInputs + uOff);
      uOff += uChunk;
    }
    return uSent;
  }
  memset(awcCurDesk, 0, sizeof(awcCurDesk));
  (void)af__sec_query_desk_name(awcCurDesk, sizeof(awcCurDesk) / sizeof(awcCurDesk[0]));

  AcquireSRWLockExclusive(&g_stSecInj.stCallLock);
  if (!af__sec_ensure_worker(awcCurDesk))
  {
    ReleaseSRWLockExclusive(&g_stSecInj.stCallLock);
    return 0u;
  }
  AcquireSRWLockExclusive(&g_stSecInj.stLock);
  u32MySeq = ++g_stSecInj.stSlot.u32Seq;
  g_stSecInj.stSlot.uCount = uCount;
  memcpy(g_stSecInj.stSlot.astInputs, pstInputs, (size_t)uCount * sizeof(INPUT));
  g_stSecInj.stSlot.uSent = 0u;
  g_stSecInj.stSlot.bPending = DM_TRUE;
  (void)ResetEvent(g_stSecInj.stH.hDoneEv);
  ahWait[0] = g_stSecInj.stH.hDoneEv;
  ahWait[1] = g_stSecInj.stH.hThread;
  (void)SetEvent(g_stSecInj.stH.hReqEv);
  ReleaseSRWLockExclusive(&g_stSecInj.stLock);

  dwWait = WaitForMultipleObjects(2u, ahWait, FALSE, AF_WIN_SEC_WAIT_MS);
  if (WAIT_OBJECT_0 != dwWait)
  {
    char acDesk[64];
    snprintf(acDesk, sizeof(acDesk), "unknown");
    if (L'\0' != awcCurDesk[0]) { (void)af_win_wide_to_utf8(awcCurDesk, acDesk, sizeof(acDesk)); }
    af__sec_warn("worker_wait", acDesk, (WAIT_FAILED == dwWait) ? GetLastError() : dwWait);
  }
  AcquireSRWLockShared(&g_stSecInj.stLock);
  if (g_stSecInj.stSlot.u32DoneSeq == u32MySeq) { uSent = g_stSecInj.stSlot.uSent; }
  ReleaseSRWLockShared(&g_stSecInj.stLock);
  ReleaseSRWLockExclusive(&g_stSecInj.stCallLock);
  return uSent;
}

void af_win_sec_inject_shutdown(void)
{
  af__sec_handles_st stOld = {NULL, NULL, NULL, NULL};

  AcquireSRWLockExclusive(&g_stSecInj.stCallLock);
  AcquireSRWLockExclusive(&g_stSecInj.stLock);
  stOld = g_stSecInj.stH;
  memset(&g_stSecInj.stH, 0, sizeof(g_stSecInj.stH));
  g_stSecInj.stSlot.bPending = DM_FALSE;
  g_stSecInj.bRunning = DM_FALSE;
  g_stSecInj.awcBoundDesk[0] = L'\0';
  ReleaseSRWLockExclusive(&g_stSecInj.stLock);
  af__sec_join_and_close(&stOld);
  ReleaseSRWLockExclusive(&g_stSecInj.stCallLock);
}

void af_win_sec_inject_set_hooks(dm_in af_win_sec_send_hook_fn pfSend,
                                 dm_in af_win_sec_desk_hook_fn pfDesk)
{
  af_win_sec_inject_shutdown();
  AcquireSRWLockExclusive(&g_stSecInj.stLock);
  g_stSecInj.pfSendHook = pfSend;
  g_stSecInj.pfDeskHook = pfDesk;
  g_stSecInj.u32Spawns = 0u;
  g_stSecInj.u32LastTid = 0u;
  ReleaseSRWLockExclusive(&g_stSecInj.stLock);
}

void af_win_sec_inject_get_stats(dm_out uint32 *pu32Spawns, dm_out uint32 *pu32LastTid,
                                 dm_out bool_t *pbRunning)
{
  AcquireSRWLockShared(&g_stSecInj.stLock);
  if (NULL != pu32Spawns) { *pu32Spawns = g_stSecInj.u32Spawns; }
  if (NULL != pu32LastTid) { *pu32LastTid = g_stSecInj.u32LastTid; }
  if (NULL != pbRunning) { *pbRunning = g_stSecInj.bRunning; }
  ReleaseSRWLockShared(&g_stSecInj.stLock);
}
