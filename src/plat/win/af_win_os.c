/**
 ******************************************************************************
 * @file    af_win_os.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows 基础 OS 原语、mbedTLS 线程锁自动注册、主线程队列与 UTF-8 原子文件（W0 基础版，W2 独占扩展）。
 ******************************************************************************
 */

#include "af_win_int.h"

#include <mbedtls/threading.h>
#include <objbase.h>
#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wtsapi32.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(CRITICAL_SECTION) <= 64u, "CRITICAL_SECTION exceeds threading_alt cs_buf");

#define AF_WIN_MEMTAG DM_MEM_TAG_JSON

_Atomic bool_t g_bAfQuitting = DM_FALSE;
_Atomic bool_t g_bAfQuitRequested = DM_FALSE;

typedef struct af__win_main_node
{
  af_main_fn pfFn;
  void *pvCtx;
  struct af__win_main_node *pstNext;
} af__win_main_node_st;

static INIT_ONCE g_stMbedOnce = INIT_ONCE_STATIC_INIT;
static INIT_ONCE g_stMainQOnce = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_stMainQMtx;
static af__win_main_node_st *g_pstMainQHead = NULL;
static af__win_main_node_st *g_pstMainQTail = NULL;
static af_plat_ui_hooks_st g_stUiHooks;
static bool_t g_bHasUiHooks = DM_FALSE;
static _Atomic uint32 g_u32WinTmpSeq = 0u;
static _Atomic bool_t g_bWinPowerHeld = DM_FALSE;
static _Atomic uint32 g_u32WinPowerTid = 0u;
static INIT_ONCE g_stLocalSysOnce = INIT_ONCE_STATIC_INIT;
static bool_t g_bIsLocalSystem = DM_FALSE;
static SRWLOCK g_stDataDirLock = SRWLOCK_INIT;
static char g_acDataDirOverride[AF_PATH_MAX];

/* ============================ mbedTLS 线程安全层（NB1 闭环） ============================ */

static void af__win_mbedtls_mtx_init(mbedtls_threading_mutex_t *pstMtx)
{
  if (NULL == pstMtx) { return; }
  InitializeCriticalSection((CRITICAL_SECTION *)(void *)pstMtx->cs_buf);
  pstMtx->is_valid = 1;
}

static void af__win_mbedtls_mtx_free(mbedtls_threading_mutex_t *pstMtx)
{
  if ((NULL == pstMtx) || (0 == pstMtx->is_valid)) { return; }
  DeleteCriticalSection((CRITICAL_SECTION *)(void *)pstMtx->cs_buf);
  pstMtx->is_valid = 0;
}

static int af__win_mbedtls_mtx_lock(mbedtls_threading_mutex_t *pstMtx)
{
  if ((NULL == pstMtx) || (0 == pstMtx->is_valid)) { return MBEDTLS_ERR_THREADING_BAD_INPUT_DATA; }
  EnterCriticalSection((CRITICAL_SECTION *)(void *)pstMtx->cs_buf);
  return 0;
}

static int af__win_mbedtls_mtx_unlock(mbedtls_threading_mutex_t *pstMtx)
{
  if ((NULL == pstMtx) || (0 == pstMtx->is_valid)) { return MBEDTLS_ERR_THREADING_BAD_INPUT_DATA; }
  LeaveCriticalSection((CRITICAL_SECTION *)(void *)pstMtx->cs_buf);
  return 0;
}

static BOOL CALLBACK af__win_mbedtls_init_cb(PINIT_ONCE pOnce, PVOID pvParam, PVOID *ppvCtx)
{
  mbedtls_threading_mutex_t stProbe;
  (void)pOnce;
  (void)pvParam;
  (void)ppvCtx;
  memset(&stProbe, 0, sizeof(stProbe));
  mbedtls_mutex_init(&stProbe);
  if (0 == mbedtls_mutex_lock(&stProbe))
  {
    (void)mbedtls_mutex_unlock(&stProbe);
    mbedtls_mutex_free(&stProbe);
    return TRUE;
  }
  mbedtls_threading_set_alt(af__win_mbedtls_mtx_init, af__win_mbedtls_mtx_free,
                            af__win_mbedtls_mtx_lock, af__win_mbedtls_mtx_unlock);
  (void)atexit(mbedtls_threading_free_alt);
  return TRUE;
}

void af_win_mbedtls_threading_init_once(void)
{
  (void)InitOnceExecuteOnce(&g_stMbedOnce, af__win_mbedtls_init_cb, NULL, NULL);
}

#ifdef _MSC_VER
#pragma section(".CRT$XCU", read)
static void af__win_mbedtls_crt_init(void) { af_win_mbedtls_threading_init_once(); }
__declspec(allocate(".CRT$XCU")) static void (*const g_pfAfWinMbedInit)(void) =
    af__win_mbedtls_crt_init;
#endif

/* ============================ UTF-8 <-> UTF-16 与早期初始化 ============================ */

int af_win_utf8_to_wide(const char *pcUtf8, wchar_t *pwcOut, size_t uCap)
{
  int iNeed = 0;

  if ((NULL == pcUtf8) || (NULL == pwcOut) || (0u == uCap)) { return DM_INVALID; }
  if ('\0' == pcUtf8[0]) { pwcOut[0] = L'\0'; return DM_SUCCESS; }
  iNeed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pcUtf8, -1, NULL, 0);
  if (iNeed <= 0) { return DM_INVALID; }
  if ((size_t)iNeed > uCap) { return DM_TOO_BIG; }
  if (0 == MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pcUtf8, -1, pwcOut, (int)uCap))
  {
    return DM_INVALID;
  }
  return DM_SUCCESS;
}

int af_win_wide_to_utf8(const wchar_t *pwcIn, char *pcOut, size_t uCap)
{
  int iNeed = 0;

  if ((NULL == pwcIn) || (NULL == pcOut) || (0u == uCap)) { return DM_INVALID; }
  if (L'\0' == pwcIn[0]) { pcOut[0] = '\0'; return DM_SUCCESS; }
  iNeed = WideCharToMultiByte(CP_UTF8, 0u, pwcIn, -1, NULL, 0, NULL, NULL);
  if (iNeed <= 0) { return DM_INVALID; }
  if ((size_t)iNeed > uCap) { return DM_TOO_BIG; }
  if (0 == WideCharToMultiByte(CP_UTF8, 0u, pwcIn, -1, pcOut, (int)uCap, NULL, NULL))
  {
    return DM_INVALID;
  }
  return DM_SUCCESS;
}

static void af__win_parse_early_args(int argc, char **argv)
{
  int i = 0;

  if (NULL == argv) { return; }
  for (i = 1; i < argc; i++)
  {
    if (NULL == argv[i]) { continue; }
    if ((0 == strcmp(argv[i], "--wait-pid")) && ((i + 1) < argc) && (NULL != argv[i + 1]))
    {
      unsigned long ulPid = strtoul(argv[i + 1], NULL, 10);
      if (ulPid > 0ul)
      {
        HANDLE hOld = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)ulPid);
        if (NULL != hOld) { (void)WaitForSingleObject(hOld, 10000u); (void)CloseHandle(hOld); }
      }
      i++;
    }
    else if ((0 == strcmp(argv[i], "--stop-event")) && ((i + 1) < argc) && (NULL != argv[i + 1]))
    {
      unsigned long long ullEv = strtoull(argv[i + 1], NULL, 10);
      if (ullEv > 0ULL) { af_win_svc_set_stop_event((uintptr_t)ullEv); }
      i++;
    }
    else if (0 == strncmp(argv[i], "--stop-event=", 13u))
    {
      unsigned long long ullEv = strtoull(argv[i] + 13u, NULL, 10);
      if (ullEv > 0ULL) { af_win_svc_set_stop_event((uintptr_t)ullEv); }
    }
  }
}

void af_plat_early_init(int argc, char **argv)
{
  (void)SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  (void)CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
  af_win_mbedtls_threading_init_once();
  af__win_parse_early_args(argc, argv);
}

/* ============================ 主线程队列与 UI 钩子 ============================ */

static BOOL CALLBACK af__win_mainq_init_cb(PINIT_ONCE pOnce, PVOID pvParam, PVOID *ppvCtx)
{
  (void)pOnce;
  (void)pvParam;
  (void)ppvCtx;
  InitializeCriticalSection(&g_stMainQMtx);
  return TRUE;
}

static void af__win_mainq_ensure(void)
{
  (void)InitOnceExecuteOnce(&g_stMainQOnce, af__win_mainq_init_cb, NULL, NULL);
}

void af_plat_set_ui_hooks(const af_plat_ui_hooks_st *pstHooks)
{
  af__win_mainq_ensure();
  EnterCriticalSection(&g_stMainQMtx);
  if (NULL == pstHooks) { memset(&g_stUiHooks, 0, sizeof(g_stUiHooks)); g_bHasUiHooks = DM_FALSE; }
  else { g_stUiHooks = *pstHooks; g_bHasUiHooks = DM_TRUE; }
  LeaveCriticalSection(&g_stMainQMtx);
}

void af_plat_run_on_main(af_main_fn pfFn, void *pvCtx)
{
  void (*pfWake)(void) = NULL;
  af__win_main_node_st *pstNode = NULL;

  if (NULL == pfFn) { return; }
  af__win_mainq_ensure();
  EnterCriticalSection(&g_stMainQMtx);
  pfWake = g_bHasUiHooks ? g_stUiHooks.pfWakeMain : NULL;
  if (NULL == pfWake)
  {
    LeaveCriticalSection(&g_stMainQMtx);
    pfFn(pvCtx);
    return;
  }
  pstNode = (af__win_main_node_st *)dm_malloc_tag(sizeof(*pstNode), AF_WIN_MEMTAG);
  if (NULL != pstNode)
  {
    pstNode->pfFn = pfFn;
    pstNode->pvCtx = pvCtx;
    pstNode->pstNext = NULL;
    if (NULL == g_pstMainQTail) { g_pstMainQHead = pstNode; g_pstMainQTail = pstNode; }
    else { g_pstMainQTail->pstNext = pstNode; g_pstMainQTail = pstNode; }
  }
  LeaveCriticalSection(&g_stMainQMtx);
  if (NULL != pstNode) { pfWake(); }
}

void af_plat_drain_main_queue(void)
{
  af__win_main_node_st *pstList = NULL;

  af__win_mainq_ensure();
  EnterCriticalSection(&g_stMainQMtx);
  pstList = g_pstMainQHead;
  g_pstMainQHead = NULL;
  g_pstMainQTail = NULL;
  LeaveCriticalSection(&g_stMainQMtx);
  while (NULL != pstList)
  {
    af__win_main_node_st *pstNext = pstList->pstNext;
    af_main_fn pfFn = pstList->pfFn;
    void *pvCtx = pstList->pvCtx;
    dm_free_tag(pstList);
    if (NULL != pfFn) { pfFn(pvCtx); }
    pstList = pstNext;
  }
}

int af_plat_open_url(const char *pcUrl)
{
  wchar_t awcUrl[1024];
  HINSTANCE hRes = NULL;

  if ((NULL == pcUrl) || ('\0' == pcUrl[0])) { return DM_INVALID; }
  if ((0 != strncmp(pcUrl, "http://", 7u)) && (0 != strncmp(pcUrl, "https://", 8u)) &&
      (0 != strncmp(pcUrl, "ms-settings:", 12u)))
  {
    return DM_INVALID;
  }
  if (DM_SUCCESS != af_win_utf8_to_wide(pcUrl, awcUrl, sizeof(awcUrl) / sizeof(awcUrl[0])))
  {
    return DM_INVALID;
  }
  hRes = ShellExecuteW(NULL, L"open", awcUrl, NULL, NULL, SW_SHOWNORMAL);
  return ((INT_PTR)hRes > 32) ? DM_SUCCESS : DM_FAILD;
}

void af_plat_notify(const char *pcTitle, const char *pcBody, const char *pcTag)
{
  void (*pfNotify)(dm_in const char *, dm_in const char *, dm_in const char *) = NULL;

  af__win_mainq_ensure();
  EnterCriticalSection(&g_stMainQMtx);
  pfNotify = g_bHasUiHooks ? g_stUiHooks.pfTrayNotify : NULL;
  LeaveCriticalSection(&g_stMainQMtx);
  if (NULL != pfNotify) { pfNotify(pcTitle, pcBody, pcTag); }
}

void af_plat_webview_force_close(void *pvWebView)
{
  void (*pfClose)(dm_io void *) = NULL;

  af__win_mainq_ensure();
  EnterCriticalSection(&g_stMainQMtx);
  pfClose = g_bHasUiHooks ? g_stUiHooks.pfWebViewClose : NULL;
  LeaveCriticalSection(&g_stMainQMtx);
  if (NULL != pfClose) { pfClose(pvWebView); }
}

/* ============================ 电源与默认数据目录 ============================ */

int af_plat_power_hold(bool_t bHold)
{
  uint32 u32CurTid = (uint32)GetCurrentThreadId();
  uint32 u32Owner = atomic_load_explicit(&g_u32WinPowerTid, memory_order_acquire);
  EXECUTION_STATE u32Flags =
      bHold ? (ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED) : ES_CONTINUOUS;

  if ((0u != u32Owner) && (u32Owner != u32CurTid))
  {
    DM_LOG_WARN("af_plat_power_hold thread mismatch: owner=%u cur=%u", u32Owner, u32CurTid);
  }
  if (0u == SetThreadExecutionState(u32Flags)) { return DM_FAILD; }
  atomic_store_explicit(&g_bWinPowerHeld, bHold, memory_order_release);
  atomic_store_explicit(&g_u32WinPowerTid, bHold ? u32CurTid : 0u, memory_order_release);
  return DM_SUCCESS;
}

bool_t af_win_power_is_held(void)
{
  return atomic_load_explicit(&g_bWinPowerHeld, memory_order_acquire);
}

uint32 af_win_power_owner_tid(void)
{
  return atomic_load_explicit(&g_u32WinPowerTid, memory_order_acquire);
}

/* ============================ LocalSystem 身份与安全桌面切换（AF-018） ============================ */

static BOOL CALLBACK af__win_local_sys_cb(PINIT_ONCE pOnce, PVOID pvParam, PVOID *ppvCtx)
{
  HANDLE hTok = NULL;
  _Alignas(8) uint8 au8Buf[256];
  DWORD dwSz = 0u;

  (void)pOnce;
  (void)pvParam;
  (void)ppvCtx;
  g_bIsLocalSystem = DM_FALSE;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hTok) || (NULL == hTok))
  {
    return TRUE;
  }
  if (GetTokenInformation(hTok, TokenUser, au8Buf, (DWORD)sizeof(au8Buf), &dwSz))
  {
    const TOKEN_USER *pstUsr = (const TOKEN_USER *)(const void *)au8Buf;
    if ((NULL != pstUsr->User.Sid) && IsWellKnownSid(pstUsr->User.Sid, WinLocalSystemSid))
    {
      g_bIsLocalSystem = DM_TRUE;
    }
  }
  (void)CloseHandle(hTok);
  return TRUE;
}

bool_t af_win_is_local_system(void)
{
  (void)InitOnceExecuteOnce(&g_stLocalSysOnce, af__win_local_sys_cb, NULL, NULL);
  return g_bIsLocalSystem;
}

bool_t af_plat_is_local_system(void)
{
  return af_win_is_local_system();
}

static void af__win_desk_warn(dm_in const char *pcStep, dm_in const wchar_t *pwcDesk,
                              dm_in DWORD dwErr)
{
  static _Atomic uint64 s_u64LastMs = 0u;
  uint64 u64Now = GetTickCount64();
  uint64 u64Prev = atomic_load(&s_u64LastMs);

  if ((0u == u64Prev) || ((u64Now >= u64Prev) && ((u64Now - u64Prev) >= 5000ULL)))
  {
    if (atomic_compare_exchange_strong(&s_u64LastMs, &u64Prev, (0u == u64Now) ? 1u : u64Now))
    {
      char acDesk[64] = "unknown";
      if ((NULL != pwcDesk) && (L'\0' != pwcDesk[0]))
      {
        (void)af_win_wide_to_utf8(pwcDesk, acDesk, sizeof(acDesk));
      }
      DM_LOG_WARN("desktop %s failed desk=%s err=%lu is_system=%d", pcStep, acDesk,
                  (unsigned long)dwErr, af_win_is_local_system() ? 1 : 0);
    }
  }
}

bool_t af_win_attach_input_desktop_ex(dm_out bool_t *pbIsDefaultOut, dm_out wchar_t *pwcNameOut,
                                      dm_in size_t uNameCap)
{
  HDESK hInput = NULL;
  HDESK hCur = NULL;
  wchar_t awcInName[128];
  wchar_t awcCurName[128];
  DWORD dwNeed = 0u;
  BOOL bGotIn = FALSE;
  BOOL bGotCur = FALSE;
  bool_t bOk = DM_FALSE;

  if ((NULL != pwcNameOut) && (uNameCap > 0u)) { pwcNameOut[0] = L'\0'; }
  hInput = OpenInputDesktop(0u, FALSE, GENERIC_ALL);
  if (NULL == hInput)
  {
    hInput = OpenInputDesktop(0u, FALSE,
                              DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS | DESKTOP_SWITCHDESKTOP |
                                  DESKTOP_CREATEWINDOW | DESKTOP_HOOKCONTROL);
  }
  if (NULL == hInput) { hInput = OpenInputDesktop(0u, FALSE, MAXIMUM_ALLOWED); }
  if (NULL == hInput)
  {
    af__win_desk_warn("OpenInputDesktop", L"none", GetLastError());
    if (NULL != pbIsDefaultOut) { *pbIsDefaultOut = DM_FALSE; }
    return DM_FALSE;
  }
  memset(awcInName, 0, sizeof(awcInName));
  memset(awcCurName, 0, sizeof(awcCurName));
  bGotIn = GetUserObjectInformationW(hInput, UOI_NAME, awcInName, (DWORD)sizeof(awcInName), &dwNeed);
  if (bGotIn && (NULL != pwcNameOut) && (uNameCap > 0u))
  {
    _snwprintf(pwcNameOut, uNameCap, L"%ls", awcInName);
    pwcNameOut[uNameCap - 1u] = L'\0';
  }
  if (NULL != pbIsDefaultOut)
  {
    *pbIsDefaultOut = (bGotIn && (0 == _wcsicmp(awcInName, L"Default"))) ? DM_TRUE : DM_FALSE;
  }
  hCur = GetThreadDesktop(GetCurrentThreadId());
  if (NULL != hCur)
  {
    bGotCur =
        GetUserObjectInformationW(hCur, UOI_NAME, awcCurName, (DWORD)sizeof(awcCurName), &dwNeed);
  }
  if (bGotIn && bGotCur && (0 == _wcsicmp(awcInName, awcCurName)))
  {
    (void)CloseDesktop(hInput);
    return DM_TRUE;
  }
  bOk = SetThreadDesktop(hInput) ? DM_TRUE : DM_FALSE;
  if (!bOk) { af__win_desk_warn("SetThreadDesktop", bGotIn ? awcInName : L"unknown", GetLastError()); }
  (void)CloseDesktop(hInput);
  return bOk;
}

bool_t af_win_input_desktop_name(dm_out wchar_t *pwcNameOut, dm_in size_t uNameCap)
{
  HDESK hDesk = NULL;
  DWORD dwNeed = 0u;
  BOOL bOk = FALSE;

  if ((NULL == pwcNameOut) || (0u == uNameCap)) { return DM_FALSE; }
  pwcNameOut[0] = L'\0';
  hDesk = OpenInputDesktop(0u, FALSE, DESKTOP_READOBJECTS);
  if (NULL == hDesk) { return DM_FALSE; }
  bOk = GetUserObjectInformationW(hDesk, UOI_NAME, pwcNameOut,
                                  (DWORD)(uNameCap * sizeof(wchar_t)), &dwNeed);
  (void)CloseDesktop(hDesk);
  pwcNameOut[uNameCap - 1u] = L'\0';
  return (bOk && (L'\0' != pwcNameOut[0])) ? DM_TRUE : DM_FALSE;
}

bool_t af_win_input_desktop_is_default(void)
{
  wchar_t awcName[64];

  if (!af_win_input_desktop_name(awcName, sizeof(awcName) / sizeof(awcName[0]))) { return DM_FALSE; }
  return (0 == _wcsicmp(awcName, L"Default")) ? DM_TRUE : DM_FALSE;
}

void af_plat_set_data_dir_override(dm_in const char *pcDir)
{
  AcquireSRWLockExclusive(&g_stDataDirLock);
  if ((NULL == pcDir) || ('\0' == pcDir[0]))
  {
    g_acDataDirOverride[0] = '\0';
  }
  else
  {
    snprintf(g_acDataDirOverride, sizeof(g_acDataDirOverride), "%s", pcDir);
  }
  ReleaseSRWLockExclusive(&g_stDataDirLock);
}

int af_plat_default_data_dir(char *pcBuf, size_t uCap)
{
  wchar_t awcEnv[AF_PATH_MAX];
  DWORD dwEnvLen = 0u;
  PWSTR pwcLocal = NULL;
  char acBase[AF_PATH_MAX];
  int iRc = DM_FAILD;

  if ((NULL == pcBuf) || (0u == uCap)) { return DM_INVALID; }
  AcquireSRWLockShared(&g_stDataDirLock);
  if ('\0' != g_acDataDirOverride[0])
  {
    snprintf(pcBuf, uCap, "%s", g_acDataDirOverride);
    ReleaseSRWLockShared(&g_stDataDirLock);
    return DM_SUCCESS;
  }
  ReleaseSRWLockShared(&g_stDataDirLock);
  dwEnvLen = GetEnvironmentVariableW(L"AFAR_DATA_DIR", awcEnv, AF_PATH_MAX);
  if ((dwEnvLen > 0u) && (dwEnvLen < AF_PATH_MAX) &&
      (DM_SUCCESS == af_win_wide_to_utf8(awcEnv, pcBuf, uCap)) && ('\0' != pcBuf[0]))
  {
    return DM_SUCCESS;
  }
  if (SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0u, NULL, &pwcLocal)) &&
      (NULL != pwcLocal))
  {
    if (DM_SUCCESS == af_win_wide_to_utf8(pwcLocal, acBase, sizeof(acBase)))
    {
      snprintf(pcBuf, uCap, "%s\\Afar", acBase);
      iRc = DM_SUCCESS;
    }
    CoTaskMemFree(pwcLocal);
    if (DM_SUCCESS == iRc) { return DM_SUCCESS; }
  }
  snprintf(pcBuf, uCap, ".\\Afar");
  return DM_SUCCESS;
}

/* ============================ UTF-8 宽字符文件系统与工具原语 ============================ */

static bool_t af__win_token_sid_str(dm_in HANDLE hTok, dm_out wchar_t *pwcOut, dm_in size_t uCap)
{
  _Alignas(8) uint8 au8Buf[256];
  DWORD dwSz = 0u;
  LPWSTR pwcSid = NULL;
  const TOKEN_USER *pstUsr = NULL;

  if ((NULL == hTok) || (NULL == pwcOut) || (0u == uCap)) { return DM_FALSE; }
  if (!GetTokenInformation(hTok, TokenUser, au8Buf, (DWORD)sizeof(au8Buf), &dwSz))
  {
    return DM_FALSE;
  }
  pstUsr = (const TOKEN_USER *)(const void *)au8Buf;
  if ((NULL == pstUsr->User.Sid) || (!ConvertSidToStringSidW(pstUsr->User.Sid, &pwcSid)))
  {
    return DM_FALSE;
  }
  _snwprintf(pwcOut, uCap, L"%ls", pwcSid);
  pwcOut[uCap - 1u] = L'\0';
  LocalFree(pwcSid);
  return (L'\0' != pwcOut[0]) ? DM_TRUE : DM_FALSE;
}

static bool_t af__win_get_user_sid_str(dm_out wchar_t *pwcOut, dm_in size_t uCap)
{
  HANDLE hTok = NULL;
  bool_t bOk = DM_FALSE;

  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hTok) || (NULL == hTok)) { return DM_FALSE; }
  bOk = af__win_token_sid_str(hTok, pwcOut, uCap);
  (void)CloseHandle(hTok);
  return bOk;
}

static bool_t af__win_get_console_user_sid_str(dm_out wchar_t *pwcOut, dm_in size_t uCap)
{
  DWORD dwSess = WTSGetActiveConsoleSessionId();
  HANDLE hTok = NULL;
  bool_t bOk = DM_FALSE;

  if (0xFFFFFFFFu == dwSess) { return DM_FALSE; }
  if (!WTSQueryUserToken(dwSess, &hTok) || (NULL == hTok)) { return DM_FALSE; }
  bOk = af__win_token_sid_str(hTok, pwcOut, uCap);
  (void)CloseHandle(hTok);
  return bOk;
}

static bool_t af__win_create_system_sd(dm_in bool_t bDir, dm_out PSECURITY_DESCRIPTOR *ppSd)
{
  wchar_t awcConSid[128];
  wchar_t awcSddl[320];
  const wchar_t *pwcWithUsr = bDir ? L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;%ls)"
                                   : L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;%ls)";
  const wchar_t *pwcBase = bDir ? L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)"
                                : L"D:P(A;;FA;;;SY)(A;;FA;;;BA)";

  if (af__win_get_console_user_sid_str(awcConSid, sizeof(awcConSid) / sizeof(awcConSid[0])))
  {
    int iN = _snwprintf(awcSddl, sizeof(awcSddl) / sizeof(awcSddl[0]), pwcWithUsr, awcConSid);
    if ((iN > 0) && ((size_t)iN < (sizeof(awcSddl) / sizeof(awcSddl[0]))) &&
        ConvertStringSecurityDescriptorToSecurityDescriptorW(awcSddl, SDDL_REVISION_1, ppSd, NULL) &&
        (NULL != *ppSd))
    {
      return DM_TRUE;
    }
  }
  return (ConvertStringSecurityDescriptorToSecurityDescriptorW(pwcBase, SDDL_REVISION_1, ppSd,
                                                               NULL) &&
          (NULL != *ppSd))
             ? DM_TRUE
             : DM_FALSE;
}

static bool_t af__win_create_private_sd(dm_in bool_t bDir, dm_out PSECURITY_DESCRIPTOR *ppSd)
{
  wchar_t awcSid[128];
  wchar_t awcSddl[256];
  const wchar_t *pwcFmt = bDir ? L"D:P(A;OICI;FA;;;%ls)(A;OICI;FA;;;SY)"
                               : L"D:P(A;;FA;;;%ls)(A;;FA;;;SY)";
  const wchar_t *pwcFb = bDir ? L"D:P(A;OICI;FA;;;OW)(A;OICI;FA;;;SY)"
                              : L"D:P(A;;FA;;;OW)(A;;FA;;;SY)";

  *ppSd = NULL;
  if (af_win_is_local_system())
  {
    return af__win_create_system_sd(bDir, ppSd);
  }
  if (af__win_get_user_sid_str(awcSid, sizeof(awcSid) / sizeof(awcSid[0])))
  {
    int iN = _snwprintf(awcSddl, sizeof(awcSddl) / sizeof(awcSddl[0]), pwcFmt, awcSid);
    if ((iN > 0) && ((size_t)iN < (sizeof(awcSddl) / sizeof(awcSddl[0]))) &&
        ConvertStringSecurityDescriptorToSecurityDescriptorW(awcSddl, SDDL_REVISION_1, ppSd, NULL) &&
        (NULL != *ppSd))
    {
      return DM_TRUE;
    }
  }
  return (ConvertStringSecurityDescriptorToSecurityDescriptorW(pwcFb, SDDL_REVISION_1, ppSd, NULL) &&
          (NULL != *ppSd))
             ? DM_TRUE
             : DM_FALSE;
}

int af_plat_mkdir_private(const char *pcDir)
{
  wchar_t awcDir[AF_PATH_MAX];
  PSECURITY_DESCRIPTOR pSd = NULL;
  int iRc = DM_SUCCESS;

  if ((NULL == pcDir) || ('\0' == pcDir[0])) { return DM_INVALID; }
  iRc = af_win_utf8_to_wide(pcDir, awcDir, AF_PATH_MAX);
  if (DM_SUCCESS != iRc) { return iRc; }
  iRc = dm_fs_mkdirs(pcDir, 0700u);
  if ((DM_SUCCESS != iRc) && (DM_EXISTS != iRc)) { return iRc; }
  if (af__win_create_private_sd(DM_TRUE, &pSd))
  {
    (void)SetFileSecurityW(awcDir, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                           pSd);
    LocalFree(pSd);
  }
  return DM_SUCCESS;
}

int af_plat_write_atomic(const char *pcPath, const void *pvData, size_t uLen)
{
  char acTmp[AF_PATH_MAX];
  wchar_t awcTmp[AF_PATH_MAX];
  wchar_t awcDst[AF_PATH_MAX];
  PSECURITY_DESCRIPTOR pSd = NULL;
  SECURITY_ATTRIBUTES stSa;
  HANDLE hFile = INVALID_HANDLE_VALUE;
  const uint8 *pu8 = (const uint8 *)pvData;
  size_t uOff = 0u;
  uint32 u32Seq = 0u;
  int iN = 0;

  if ((NULL == pcPath) || ((uLen > 0u) && (NULL == pvData))) { return DM_INVALID; }
  u32Seq = atomic_fetch_add(&g_u32WinTmpSeq, 1u) + 1u;
  iN = snprintf(acTmp, sizeof(acTmp), "%s.tmp.%lu.%u", pcPath, (unsigned long)GetCurrentProcessId(),
                u32Seq);
  if ((iN <= 0) || ((size_t)iN >= sizeof(acTmp))) { return DM_TOO_BIG; }
  if ((DM_SUCCESS != af_win_utf8_to_wide(acTmp, awcTmp, AF_PATH_MAX)) ||
      (DM_SUCCESS != af_win_utf8_to_wide(pcPath, awcDst, AF_PATH_MAX)))
  {
    return DM_INVALID;
  }
  memset(&stSa, 0, sizeof(stSa));
  stSa.nLength = (DWORD)sizeof(stSa);
  if (af__win_create_private_sd(DM_FALSE, &pSd)) { stSa.lpSecurityDescriptor = pSd; }
  hFile = CreateFileW(awcTmp, GENERIC_WRITE, 0u, (NULL != pSd) ? &stSa : NULL, CREATE_ALWAYS,
                      FILE_ATTRIBUTE_NORMAL, NULL);
  if (NULL != pSd) { LocalFree(pSd); }
  if (INVALID_HANDLE_VALUE == hFile) { return DM_IO; }
  while (uOff < uLen)
  {
    DWORD dwChunk = ((uLen - uOff) > 0x40000000u) ? 0x40000000u : (DWORD)(uLen - uOff);
    DWORD dwWritten = 0u;
    if ((!WriteFile(hFile, pu8 + uOff, dwChunk, &dwWritten, NULL)) || (0u == dwWritten))
    {
      (void)CloseHandle(hFile);
      (void)DeleteFileW(awcTmp);
      return DM_IO;
    }
    uOff += (size_t)dwWritten;
  }
  if (!FlushFileBuffers(hFile)) { (void)CloseHandle(hFile); (void)DeleteFileW(awcTmp); return DM_IO; }
  (void)CloseHandle(hFile);
  if (!MoveFileExW(awcTmp, awcDst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
  {
    (void)DeleteFileW(awcTmp);
    return DM_IO;
  }
  return DM_SUCCESS;
}

int af_plat_read_file(const char *pcPath, size_t uMaxBytes, uint8 **ppu8Out, size_t *puLen)
{
  wchar_t awcPath[AF_PATH_MAX];
  HANDLE hFile = INVALID_HANDLE_VALUE;
  LARGE_INTEGER stSz;
  uint8 *pu8Buf = NULL;
  size_t uTotal = 0u;
  size_t uOff = 0u;
  int iRc = DM_SUCCESS;

  if ((NULL == pcPath) || (NULL == ppu8Out) || (NULL == puLen) || (0u == uMaxBytes)) { return DM_INVALID; }
  *ppu8Out = NULL;
  *puLen = 0u;
  iRc = af_win_utf8_to_wide(pcPath, awcPath, AF_PATH_MAX);
  if (DM_SUCCESS != iRc) { return iRc; }
  hFile = CreateFileW(awcPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (INVALID_HANDLE_VALUE == hFile)
  {
    DWORD dwErr = GetLastError();
    return ((ERROR_FILE_NOT_FOUND == dwErr) || (ERROR_PATH_NOT_FOUND == dwErr)) ? DM_NOT_FOUND : DM_IO;
  }
  if ((!GetFileSizeEx(hFile, &stSz)) || (stSz.QuadPart < 0)) { (void)CloseHandle(hFile); return DM_IO; }
  if ((uint64)stSz.QuadPart > (uint64)uMaxBytes) { (void)CloseHandle(hFile); return DM_TOO_BIG; }
  uTotal = (size_t)stSz.QuadPart;
  pu8Buf = (uint8 *)dm_malloc_tag(uTotal + 1u, AF_WIN_MEMTAG);
  if (NULL == pu8Buf) { (void)CloseHandle(hFile); return DM_ALLOC; }
  while (uOff < uTotal)
  {
    DWORD dwWant = (DWORD)(uTotal - uOff);
    DWORD dwRead = 0u;
    if ((!ReadFile(hFile, pu8Buf + uOff, dwWant, &dwRead, NULL)) || (0u == dwRead))
    {
      dm_secure_zero(pu8Buf, uTotal + 1u);
      dm_free_tag(pu8Buf);
      (void)CloseHandle(hFile);
      return DM_IO;
    }
    uOff += (size_t)dwRead;
  }
  pu8Buf[uTotal] = '\0';
  (void)CloseHandle(hFile);
  *ppu8Out = pu8Buf;
  *puLen = uTotal;
  return DM_SUCCESS;
}

bool_t af_plat_file_exists(const char *pcPath)
{
  wchar_t awcPath[AF_PATH_MAX];
  if ((NULL == pcPath) || ('\0' == pcPath[0])) { return DM_FALSE; }
  if (DM_SUCCESS != af_win_utf8_to_wide(pcPath, awcPath, AF_PATH_MAX)) { return DM_FALSE; }
  return (INVALID_FILE_ATTRIBUTES != GetFileAttributesW(awcPath)) ? DM_TRUE : DM_FALSE;
}

int af_plat_file_rename(const char *pcOld, const char *pcNew)
{
  wchar_t awcOld[AF_PATH_MAX];
  wchar_t awcNew[AF_PATH_MAX];
  if ((NULL == pcOld) || (NULL == pcNew)) { return DM_INVALID; }
  if ((DM_SUCCESS != af_win_utf8_to_wide(pcOld, awcOld, AF_PATH_MAX)) ||
      (DM_SUCCESS != af_win_utf8_to_wide(pcNew, awcNew, AF_PATH_MAX)))
  {
    return DM_INVALID;
  }
  return MoveFileExW(awcOld, awcNew, MOVEFILE_REPLACE_EXISTING) ? DM_SUCCESS : DM_IO;
}
