/**
 ******************************************************************************
 * @file    af_win_app.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows 壳层主循环、隐藏顶层消息窗、_beginthreadex 托管 T_core 与 UI 钩子注入。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_app"

#include "base/af_rt.h"
#include "af_modules.h"
#include "af_ui_ipc.h"
#include "af_store.h"
#include "plat/af_plat.h"
#include "af_shell_app.h"
#include "af_shell_arrange.h"
#include "af_shell_menu.h"
#include "af_shell_win.h"
#include "af_win_wnd_ui.h"

#include <dm/log.h>

#include <windows.h>
#include <objbase.h>
#include <process.h>
#include <shlobj.h>
#include <userenv.h>
#include <wtsapi32.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WM_AF_RUN_MAIN    (WM_APP + 1u)
#define WM_AF_DM_EXITED   (WM_APP + 2u)
#define WM_AF_TRAY_ICON   (WM_APP + 3u)
#define WM_AF_TRAY_NOTIFY (WM_APP + 4u)
#define WM_AF_REQ_QUIT    (WM_APP + 5u)
#define AF_IDT_TRAY_RETRY 1u
#define AF_TRAY_RETRY_MS  2000u

#define AF_WIN_MSG_CLASS L"AfarWinMsgWindow"

#ifndef PROCESS_POWER_THROTTLING_EXECUTION_SPEED
#define PROCESS_POWER_THROTTLING_EXECUTION_SPEED 0x1u
#endif
#ifndef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
#define PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION 0x4u
#endif

typedef struct af__win_notify_msg
{
  char acTitle[96];
  char acBody[256];
  char acTag[48];
} af__win_notify_msg_st;

extern void af_win_tray_on_taskbar_created(void);
extern bool_t af_win_tray_retry_add(void);
extern void af_win_tray_on_icon_msg(WPARAM wParam, LPARAM lParam);
extern void af_win_tray_on_command(UINT uCmdId);
extern void af_win_tray_show_balloon(const char *pcTitle, const char *pcBody, const char *pcTag);
extern void af_win_wnd_force_close_webview(void *pvWebView);
extern void af_win_wnd_on_disp_changed(void);
extern HANDLE af_win_svc_stop_event(void);

static HWND g_hMsgWnd = NULL;
static DWORD g_dwUiTid = 0u;
static UINT g_uTaskbarCreatedMsg = 0u;
static HANDLE g_hCoreThread = NULL;
static bool_t g_bTerminating = DM_FALSE;
static int g_iDmExit = 0;
static int g_iDmLastErr = 0;

/* ============================ Mac 壳兼容符号 ============================ */

static void af__parse_ver3(const char *pcVer, int aiOut[3])
{
  aiOut[0] = 0; aiOut[1] = 0; aiOut[2] = 0;
  if (NULL == pcVer) { return; }
  if (('v' == pcVer[0]) || ('V' == pcVer[0])) { pcVer++; }
  (void)sscanf(pcVer, "%d.%d.%d", &aiOut[0], &aiOut[1], &aiOut[2]);
}

bool_t af_shell_ver_newer(const char *pcNewVer, const char *pcCurVer)
{
  int aiNew[3], aiCur[3], i = 0;
  af__parse_ver3(pcNewVer, aiNew);
  af__parse_ver3(pcCurVer, aiCur);
  for (i = 0; i < 3; i++)
  {
    if (aiNew[i] != aiCur[i]) { return (aiNew[i] > aiCur[i]) ? DM_TRUE : DM_FALSE; }
  }
  return DM_FALSE;
}

bool_t af_shell_in_applications(const char *pcAppPath) { (void)pcAppPath; return DM_FALSE; }

bool_t af_shell_find_app_bundle(const char *pcExePath, char *pcAppOut, size_t uCap)
{
  (void)pcExePath;
  if ((NULL != pcAppOut) && (uCap > 0u)) { pcAppOut[0] = '\0'; }
  return DM_FALSE;
}

af_bundle_action_et af_shell_launch_bundle_ex(const char *pcAppPath, const char *pcExePath,
                                              const char *pcNewVer, const af_bundle_ops_st *pstOps,
                                              void *pvCtx)
{
  (void)pcAppPath; (void)pcExePath; (void)pcNewVer; (void)pstOps; (void)pvCtx;
  return AF_BUNDLE_ACT_NONE;
}

af_bundle_action_et af_shell_launch_bundle(const char *pcAppPath, const char *pcExePath,
                                           const char *pcNewVer,
                                           const af_bundle_launch_cb_st *pstCb)
{
  (void)pcAppPath; (void)pcExePath; (void)pcNewVer; (void)pstCb;
  return AF_BUNDLE_ACT_NONE;
}

/* ============================ 内部协作接口与 UI 钩子 ============================ */

HWND af_win_app_msg_hwnd(void) { return g_hMsgWnd; }

bool_t af_win_app_is_ui_thread(void)
{
  return ((0u != g_dwUiTid) && (GetCurrentThreadId() == g_dwUiTid)) ? DM_TRUE : DM_FALSE;
}

static void af__begin_quit_on_ui(void)
{
  if (g_bTerminating) { return; }
  g_bTerminating = DM_TRUE;
  atomic_store(&g_bAfQuitRequested, DM_TRUE);
  af_win_tray_quit_viewer();
  if (NULL == g_hCoreThread) { PostQuitMessage(g_iDmExit); return; }
  (void)af_rt_post_async(AF_LINK_QUIT, NULL, 0u);
}

void af_win_app_request_quit(void)
{
  if (af_win_app_is_ui_thread()) { af__begin_quit_on_ui(); return; }
  atomic_store(&g_bAfQuitRequested, DM_TRUE);
  if (NULL != g_hMsgWnd) { (void)PostMessageW(g_hMsgWnd, WM_AF_REQ_QUIT, 0u, 0); }
  else { (void)af_rt_post_async(AF_LINK_QUIT, NULL, 0u); }
}

static void af__hook_wake_main(void)
{
  HWND hWnd = g_hMsgWnd;
  if (NULL != hWnd) { (void)PostMessageW(hWnd, WM_AF_RUN_MAIN, 0u, 0); }
}

static void af__hook_tray_notify(const char *pcTitle, const char *pcBody, const char *pcTag)
{
  HWND hWnd = g_hMsgWnd;
  af__win_notify_msg_st *pstMsg = NULL;
  if (NULL == hWnd) { return; }
  pstMsg = (af__win_notify_msg_st *)calloc(1u, sizeof(*pstMsg));
  if (NULL == pstMsg) { return; }
  snprintf(pstMsg->acTitle, sizeof(pstMsg->acTitle), "%s", (NULL != pcTitle) ? pcTitle : "Afar");
  snprintf(pstMsg->acBody, sizeof(pstMsg->acBody), "%s", (NULL != pcBody) ? pcBody : "");
  snprintf(pstMsg->acTag, sizeof(pstMsg->acTag), "%s", (NULL != pcTag) ? pcTag : "afar");
  if (!PostMessageW(hWnd, WM_AF_TRAY_NOTIFY, 0u, (LPARAM)pstMsg)) { free(pstMsg); }
}

static void af__hook_webview_close(void *pvWebView) { af_win_wnd_force_close_webview(pvWebView); }

static BOOL WINAPI af__console_ctrl_handler(DWORD dwCtrlType)
{
  if ((CTRL_C_EVENT == dwCtrlType) || (CTRL_BREAK_EVENT == dwCtrlType) ||
      (CTRL_CLOSE_EVENT == dwCtrlType) || (CTRL_LOGOFF_EVENT == dwCtrlType) ||
      (CTRL_SHUTDOWN_EVENT == dwCtrlType))
  {
    af_win_app_request_quit();
    return TRUE;
  }
  return FALSE;
}

/* ============================ T_core 线程与消息窗 ============================ */

static unsigned __stdcall af__core_thread_entry(void *pvArg)
{
  const af_shell_run_cfg_st *pstC = (const af_shell_run_cfg_st *)pvArg;
  int iRc = 1, iLastErr = DM_FAILD;
  if ((NULL != pstC) && (NULL != pstC->pstDmCfg))
  {
    iRc = af_rt_run(pstC->pstDmCfg, pstC->pastMods, pstC->uiModCount);
    iLastErr = af_rt_last_err();
  }
  if (NULL != g_hMsgWnd)
  {
    (void)PostMessageW(g_hMsgWnd, WM_AF_DM_EXITED, (WPARAM)(INT_PTR)iRc, (LPARAM)(INT_PTR)iLastErr);
  }
  return 0u;
}

static void af__join_core_thread(void)
{
  if (NULL != g_hCoreThread)
  {
    (void)WaitForSingleObject(g_hCoreThread, INFINITE);
    (void)CloseHandle(g_hCoreThread);
    g_hCoreThread = NULL;
  }
}

static void af__handle_dm_exited(WPARAM wParam, LPARAM lParam)
{
  g_iDmExit = (int)(INT_PTR)wParam;
  g_iDmLastErr = (int)(INT_PTR)lParam;
  af__join_core_thread();
  af_plat_drain_main_queue();
  af_plat_set_ui_hooks(NULL);
  af_shell_win_destroy();
  af_shell_menu_destroy();
  PostQuitMessage(g_iDmExit);
}

static void af__handle_endsession(WPARAM wParam)
{
  if (0u == wParam) { return; }
  af__begin_quit_on_ui();
  if (NULL != g_hCoreThread) { (void)WaitForSingleObject(g_hCoreThread, 4000u); }
}

static LRESULT CALLBACK af__msg_wnd_proc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
  if ((0u != g_uTaskbarCreatedMsg) && (uMsg == g_uTaskbarCreatedMsg))
  {
    af_win_tray_on_taskbar_created();
    return 0;
  }
  switch (uMsg)
  {
    case WM_AF_RUN_MAIN:
      af_plat_drain_main_queue();
      return 0;
    case WM_AF_DM_EXITED:
      af__handle_dm_exited(wParam, lParam);
      return 0;
    case WM_AF_REQ_QUIT:
      af__begin_quit_on_ui();
      return 0;
    case WM_AF_TRAY_ICON:
      af_win_tray_on_icon_msg(wParam, lParam);
      return 0;
    case WM_AF_TRAY_NOTIFY:
    {
      af__win_notify_msg_st *pstN = (af__win_notify_msg_st *)lParam;
      if (NULL != pstN)
      {
        af_win_tray_show_balloon(pstN->acTitle, pstN->acBody, pstN->acTag);
        free(pstN);
      }
      return 0;
    }
    case WM_COMMAND:
      af_win_tray_on_command((UINT)LOWORD(wParam));
      return 0;
    case WM_TIMER:
      if (AF_IDT_TRAY_RETRY == wParam)
      {
        if (af_win_tray_retry_add()) { (void)KillTimer(hWnd, AF_IDT_TRAY_RETRY); }
      }
      return 0;
    case WM_DISPLAYCHANGE:
      af_plat_notify_disp_changed();
      af_win_wnd_on_disp_changed();
      return 0;
    case WM_POWERBROADCAST:
      if ((PBT_APMRESUMEAUTOMATIC == wParam) || (PBT_APMRESUMESUSPEND == wParam))
      {
        af_plat_notify_disp_changed();
      }
      return TRUE;
    case WM_WTSSESSION_CHANGE:
      if (WTS_SESSION_UNLOCK == wParam)
      {
        af_plat_notify_disp_changed();
      }
      return 0;
    case WM_QUERYENDSESSION:
      return TRUE;
    case WM_ENDSESSION:
      af__handle_endsession(wParam);
      return 0;
    default:
      return DefWindowProcW(hWnd, uMsg, wParam, lParam);
  }
}

static void af__wait_pid_handoff(int argc, char **argv)
{
  int i = 0;

  if (NULL == argv)
  {
    return;
  }
  for (i = 1; (i + 1) < argc; i++)
  {
    if ((NULL != argv[i]) && (0 == strcmp(argv[i], "--wait-pid")) && (NULL != argv[i + 1]))
    {
      unsigned long ulPid = strtoul(argv[i + 1], NULL, 10);
      if (ulPid > 0ul)
      {
        HANDLE hOld = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)ulPid);
        if (NULL != hOld)
        {
          (void)WaitForSingleObject(hOld, 10000u);
          (void)CloseHandle(hOld);
        }
      }
      break;
    }
  }
}

static bool_t af__create_msg_window(HINSTANCE hInst)
{
  WNDCLASSEXW stWc;

  memset(&stWc, 0, sizeof(stWc));
  stWc.cbSize = sizeof(stWc);
  stWc.lpfnWndProc = af__msg_wnd_proc;
  stWc.hInstance = hInst;
  stWc.lpszClassName = AF_WIN_MSG_CLASS;
  (void)RegisterClassExW(&stWc);

  /* 使用常规隐藏顶层窗（非 HWND_MESSAGE）以接收系统广播消息 */
  g_hMsgWnd = CreateWindowExW(0u, AF_WIN_MSG_CLASS, L"Afar", WS_OVERLAPPED, 0, 0, 0, 0, NULL, NULL,
                              hInst, NULL);
  if (NULL == g_hMsgWnd)
  {
    return DM_FALSE;
  }
  g_uTaskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");
  (void)ChangeWindowMessageFilterEx(g_hMsgWnd, g_uTaskbarCreatedMsg, MSGFLT_ALLOW, NULL);
  (void)ChangeWindowMessageFilterEx(g_hMsgWnd, WM_AF_TRAY_ICON, MSGFLT_ALLOW, NULL);
  (void)WTSRegisterSessionNotification(g_hMsgWnd, NOTIFY_FOR_THIS_SESSION);
  return DM_TRUE;
}

static void af__teardown_ui(HINSTANCE hInst)
{
  (void)SetConsoleCtrlHandler(af__console_ctrl_handler, FALSE);
  af__join_core_thread();
  af_plat_drain_main_queue();
  af_plat_set_ui_hooks(NULL);
  af_shell_win_destroy();
  af_shell_menu_destroy();
  if (NULL != g_hMsgWnd)
  {
    (void)WTSUnRegisterSessionNotification(g_hMsgWnd);
    (void)DestroyWindow(g_hMsgWnd);
    g_hMsgWnd = NULL;
  }
  (void)UnregisterClassW(AF_WIN_MSG_CLASS, hInst);
  g_dwUiTid = 0u;
  CoUninitialize();
}

static void af__disable_power_throttling(void)
{
  PROCESS_POWER_THROTTLING_STATE stPt;

  memset(&stPt, 0, sizeof(stPt));
  stPt.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
  stPt.ControlMask =
      PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
  stPt.StateMask = 0u;
  if (!SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &stPt,
                             (DWORD)sizeof(stPt)))
  {
    stPt.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    stPt.StateMask = 0u;
    (void)SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &stPt,
                                (DWORD)sizeof(stPt));
  }
}

static void af__run_msg_loop(void)
{
  HANDLE hStop = af_win_svc_stop_event();
  MSG stMsg;

  for (;;)
  {
    if (NULL == hStop)
    {
      if (GetMessageW(&stMsg, NULL, 0u, 0u) <= 0)
      {
        break;
      }
      TranslateMessage(&stMsg);
      DispatchMessageW(&stMsg);
      continue;
    }
    while (PeekMessageW(&stMsg, NULL, 0u, 0u, PM_REMOVE))
    {
      if (WM_QUIT == stMsg.message)
      {
        return;
      }
      TranslateMessage(&stMsg);
      DispatchMessageW(&stMsg);
    }
    {
      DWORD dwW = MsgWaitForMultipleObjects(1u, &hStop, FALSE, INFINITE, QS_ALLINPUT);
      if (WAIT_OBJECT_0 == dwW)
      {
        af__begin_quit_on_ui();
        hStop = NULL;
      }
      else if (WAIT_FAILED == dwW)
      {
        hStop = NULL;
      }
    }
  }
}

int af_shell_run_app(const af_shell_run_cfg_st *pstCfg)
{
  HINSTANCE hInst = GetModuleHandleW(NULL);
  af_plat_ui_hooks_st stHooks;
  uintptr_t uThread = 0u;

  if ((NULL == pstCfg) || (NULL == pstCfg->pstDmCfg))
  {
    return 1;
  }
  af__disable_power_throttling();
  af__wait_pid_handoff(pstCfg->argc, pstCfg->argv);
  atomic_store(&g_bAfQuitting, DM_FALSE);
  atomic_store(&g_bAfQuitRequested, DM_FALSE);
  g_bTerminating = DM_FALSE;
  g_iDmExit = 0;
  g_iDmLastErr = 0;
  g_dwUiTid = GetCurrentThreadId();

  if (!pstCfg->bNoMenubar)
  {
    DWORD adwPids[2];
    if (1u == GetConsoleProcessList(adwPids, 2u))
    {
      (void)FreeConsole();
    }
  }

  if (!af__create_msg_window(hInst))
  {
    g_dwUiTid = 0u;
    return 1;
  }
  stHooks.pfWakeMain = af__hook_wake_main;
  stHooks.pfTrayNotify = af__hook_tray_notify;
  stHooks.pfWebViewClose = af__hook_webview_close;
  af_plat_set_ui_hooks(&stHooks);
  if (!pstCfg->bNoMenubar)
  {
    af_shell_menu_init();
    if (!af_win_tray_retry_add())
    {
      (void)SetTimer(g_hMsgWnd, AF_IDT_TRAY_RETRY, AF_TRAY_RETRY_MS, NULL);
    }
  }
  (void)SetConsoleCtrlHandler(af__console_ctrl_handler, TRUE);

  uThread = _beginthreadex(NULL, 0u, af__core_thread_entry, (void *)(uintptr_t)pstCfg, 0u, NULL);
  if (0u == uThread)
  {
    af__teardown_ui(hInst);
    return 1;
  }
  g_hCoreThread = (HANDLE)uThread;
  af__run_msg_loop();
  af__teardown_ui(hInst);

  if ((0 != g_iDmExit) && (DM_BUSY == g_iDmLastErr))
  {
    if (NULL != pstCfg->pfOnWakeExisting)
    {
      pstCfg->pfOnWakeExisting();
    }
    return 0;
  }
  return g_iDmExit;
}

void af_shell_arrange_push(dm_in const char *pcLayoutJson)
{
  (void)pcLayoutJson;
}

static bool_t af__match_sysprof_at(dm_in const char *pcPos)
{
  static const char kSeg[] = "systemprofile";
  size_t i = 0u;
  char cEnd = '\0';
  for (i = 0u; i < (sizeof(kSeg) - 1u); i++)
  {
    if (tolower((unsigned char)pcPos[i]) != (int)kSeg[i]) { return DM_FALSE; }
  }
  cEnd = pcPos[sizeof(kSeg) - 1u];
  return (('\0' == cEnd) || ('\\' == cEnd) || ('/' == cEnd)) ? DM_TRUE : DM_FALSE;
}

bool_t af_win_path_is_systemprofile(dm_in const char *pcPath)
{
  const char *pcP = pcPath;
  if ((NULL == pcPath) || ('\0' == pcPath[0])) { return DM_TRUE; }
  while ('\0' != *pcP)
  {
    if ((('\\' == *pcP) || ('/' == *pcP)) && af__match_sysprof_at(pcP + 1)) { return DM_TRUE; }
    pcP++;
  }
  return DM_FALSE;
}

static void af__trim_trailing_seps(dm_io char *pcPath)
{
  size_t uLen = 0u;
  if (NULL == pcPath) { return; }
  uLen = strlen(pcPath);
  while ((uLen > 1u) && (('\\' == pcPath[uLen - 1u]) || ('/' == pcPath[uLen - 1u])))
  {
    if ((3u == uLen) && (':' == pcPath[1])) { break; }
    pcPath[--uLen] = '\0';
  }
}

static int af__sanitize_win_arg(dm_in const char *pcIn, dm_out char *pcOut, dm_in size_t uCap)
{
  const char *pcP = pcIn;
  size_t uLen = 0u;
  int iN = 0;
  if ((NULL == pcIn) || (NULL == pcOut) || (0u == uCap)) { return DM_INVALID; }
  while ('\0' != *pcP)
  {
    if (('"' == *pcP) || ('\r' == *pcP) || ('\n' == *pcP)) { return DM_INVALID; }
    pcP++;
  }
  iN = snprintf(pcOut, uCap, "%s", pcIn);
  if ((iN < 0) || ((size_t)iN >= uCap)) { pcOut[0] = '\0'; return AF_ERR_TOO_BIG; }
  af__trim_trailing_seps(pcOut);
  uLen = strlen(pcOut);
  if ((uLen > 0u) && ('\\' == pcOut[uLen - 1u]))
  {
    if ((uLen + 1u) >= uCap) { pcOut[0] = '\0'; return AF_ERR_TOO_BIG; }
    pcOut[uLen] = '\\';
    pcOut[uLen + 1u] = '\0';
  }
  return DM_SUCCESS;
}

int af_win_format_viewer_cmd(dm_in const char *pcViewerExe, dm_in const char *pcDataDir,
                             dm_out wchar_t *pwcOut, dm_in size_t uCap)
{
  char acExe[AF_PATH_MAX], acDir[AF_PATH_MAX], acCmd[2560];
  int iRc = DM_SUCCESS, iN = 0;
  if ((NULL == pcViewerExe) || ('\0' == pcViewerExe[0]) || (NULL == pwcOut) || (0u == uCap))
  {
    return DM_INVALID;
  }
  iRc = af__sanitize_win_arg(pcViewerExe, acExe, sizeof(acExe));
  if (DM_SUCCESS != iRc) { return iRc; }
  if ((NULL != pcDataDir) && ('\0' != pcDataDir[0]))
  {
    iRc = af__sanitize_win_arg(pcDataDir, acDir, sizeof(acDir));
    if (DM_SUCCESS != iRc) { return iRc; }
    iN = snprintf(acCmd, sizeof(acCmd), "\"%s\" --data-dir \"%s\"", acExe, acDir);
  }
  else { iN = snprintf(acCmd, sizeof(acCmd), "\"%s\"", acExe); }
  if ((iN <= 0) || ((size_t)iN >= sizeof(acCmd))) { return AF_ERR_TOO_BIG; }
  return (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, acCmd, -1, pwcOut, (int)uCap) > 0)
             ? DM_SUCCESS
             : DM_INVALID;
}

bool_t af_win_query_session_user_token(dm_out HANDLE *phTokOut)
{
  DWORD dwSess = 0u;
  HANDLE hTok = NULL;
  if (NULL == phTokOut) { return DM_FALSE; }
  *phTokOut = NULL;
  if ((!ProcessIdToSessionId(GetCurrentProcessId(), &dwSess)) || (0u == dwSess))
  {
    dwSess = WTSGetActiveConsoleSessionId();
  }
  if (0xFFFFFFFFu == dwSess) { return DM_FALSE; }
  if ((!WTSQueryUserToken(dwSess, &hTok)) || (NULL == hTok))
  {
    if (af_plat_is_local_system())
    {
      DM_LOG_WARN("WTSQueryUserToken failed sess=%lu err=%lu", (unsigned long)dwSess,
                  (unsigned long)GetLastError());
    }
    return DM_FALSE;
  }
  *phTokOut = hTok;
  return DM_TRUE;
}

static bool_t af__user_token_data_dir(dm_in HANDLE hUserTok, dm_out char *pcOut, dm_in size_t uCap)
{
  PWSTR pwcLocal = NULL;
  wchar_t awcExp[AF_PATH_MAX];
  char acBase[AF_PATH_MAX];
  if ((NULL == hUserTok) || (NULL == pcOut) || (0u == uCap)) { return DM_FALSE; }
  pcOut[0] = '\0';
  if (SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0u, hUserTok, &pwcLocal)) &&
      (NULL != pwcLocal))
  {
    int iN = WideCharToMultiByte(CP_UTF8, 0u, pwcLocal, -1, acBase, (int)sizeof(acBase), NULL, NULL);
    CoTaskMemFree(pwcLocal);
    if ((iN > 1) && (!af_win_path_is_systemprofile(acBase)))
    {
      (void)snprintf(pcOut, uCap, "%s\\Afar", acBase);
      af__trim_trailing_seps(pcOut);
      return DM_TRUE;
    }
  }
  if (ExpandEnvironmentStringsForUserW(hUserTok, L"%LOCALAPPDATA%\\Afar", awcExp, AF_PATH_MAX) &&
      (L'\0' != awcExp[0]) && (NULL == wcschr(awcExp, L'%')))
  {
    if ((WideCharToMultiByte(CP_UTF8, 0u, awcExp, -1, pcOut, (int)uCap, NULL, NULL) > 1) &&
        (!af_win_path_is_systemprofile(pcOut)))
    {
      af__trim_trailing_seps(pcOut);
      return DM_TRUE;
    }
    pcOut[0] = '\0';
  }
  return DM_FALSE;
}

int af_win_resolve_viewer_data_dir(dm_in const char *pcConfigured, dm_in HANDLE hUserTok,
                                   dm_out char *pcOut, dm_in size_t uCap)
{
  char acDef[AF_PATH_MAX];
  if ((NULL == pcOut) || (0u == uCap)) { return DM_INVALID; }
  pcOut[0] = '\0';
  if ((NULL != pcConfigured) && ('\0' != pcConfigured[0]) &&
      (!af_win_path_is_systemprofile(pcConfigured)))
  {
    (void)snprintf(pcOut, uCap, "%s", pcConfigured);
    af__trim_trailing_seps(pcOut);
    return DM_SUCCESS;
  }
  if ((NULL != hUserTok) && af__user_token_data_dir(hUserTok, pcOut, uCap)) { return DM_SUCCESS; }
  acDef[0] = '\0';
  if ((DM_SUCCESS == af_plat_default_data_dir(acDef, sizeof(acDef))) && ('\0' != acDef[0]))
  {
    if ((NULL == hUserTok) || (!af_win_path_is_systemprofile(acDef)))
    {
      (void)snprintf(pcOut, uCap, "%s", acDef);
      af__trim_trailing_seps(pcOut);
      return DM_SUCCESS;
    }
  }
  if ((NULL == hUserTok) && (NULL != pcConfigured) && ('\0' != pcConfigured[0]))
  {
    (void)snprintf(pcOut, uCap, "%s", pcConfigured);
    af__trim_trailing_seps(pcOut);
    return DM_SUCCESS;
  }
  return DM_NOT_FOUND;
}

static bool_t af__spawn_viewer_as_user(dm_in HANDLE hUserTok, dm_in const wchar_t *pwcViewer,
                                       dm_io wchar_t *pwcCmd, dm_in const wchar_t *pwcDir)
{
  HANDLE hPrimary = NULL;
  LPVOID pvEnv = NULL;
  wchar_t awcDesk[] = L"winsta0\\default";
  STARTUPINFOW stSi;
  PROCESS_INFORMATION stPi;
  BOOL bOk = FALSE;
  if (!DuplicateTokenEx(hUserTok, MAXIMUM_ALLOWED, NULL, SecurityIdentification, TokenPrimary,
                        &hPrimary) || (NULL == hPrimary))
  {
    DM_LOG_WARN("DuplicateTokenEx(viewer) failed err=%lu", (unsigned long)GetLastError());
    return DM_FALSE;
  }
  if ((!CreateEnvironmentBlock(&pvEnv, hPrimary, FALSE)) || (NULL == pvEnv))
  {
    DM_LOG_WARN("CreateEnvironmentBlock(viewer) failed err=%lu", (unsigned long)GetLastError());
    (void)CloseHandle(hPrimary);
    return DM_FALSE;
  }
  memset(&stSi, 0, sizeof(stSi));
  memset(&stPi, 0, sizeof(stPi));
  stSi.cb = (DWORD)sizeof(stSi);
  stSi.lpDesktop = awcDesk;
  bOk = CreateProcessAsUserW(hPrimary, pwcViewer, pwcCmd, NULL, NULL, FALSE,
                             CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW, pvEnv, pwcDir, &stSi, &stPi);
  if (bOk)
  {
    DM_LOG_INFO("spawned afar-viewer as user pid=%lu", (unsigned long)stPi.dwProcessId);
    (void)CloseHandle(stPi.hThread);
    (void)CloseHandle(stPi.hProcess);
  }
  else { DM_LOG_WARN("CreateProcessAsUserW(afar-viewer) failed err=%lu", (unsigned long)GetLastError()); }
  (void)DestroyEnvironmentBlock(pvEnv);
  (void)CloseHandle(hPrimary);
  return bOk ? DM_TRUE : DM_FALSE;
}

static void af__spawn_viewer_direct(dm_in const wchar_t *pwcViewer, dm_io wchar_t *pwcCmd,
                                    dm_in const wchar_t *pwcDir, dm_in const char *pcDataDir)
{
  STARTUPINFOW stSi;
  PROCESS_INFORMATION stPi;
  memset(&stSi, 0, sizeof(stSi));
  memset(&stPi, 0, sizeof(stPi));
  stSi.cb = (DWORD)sizeof(stSi);
  if (CreateProcessW(pwcViewer, pwcCmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, pwcDir, &stSi, &stPi))
  {
    DM_LOG_INFO("spawned afar-viewer pid=%lu dir=%s", (unsigned long)stPi.dwProcessId, pcDataDir);
    (void)CloseHandle(stPi.hThread);
    (void)CloseHandle(stPi.hProcess);
  }
  else { DM_LOG_WARN("CreateProcessW(afar-viewer) failed err=%lu", (unsigned long)GetLastError()); }
}

void af_win_open_controller(void)
{
  char acCfgDir[AF_PATH_MAX], acDataDir[AF_PATH_MAX], acExe[AF_PATH_MAX], acViewer[AF_PATH_MAX], acResp[256], acBody[64];
  wchar_t awcViewer[AF_PATH_MAX], awcDir[AF_PATH_MAX], awcCmd[2560];
  HANDLE hUserTok = NULL;
  char *pcSlash = NULL;
  const char *pcArgDir = "";
  int iViewerN = 0;
  acCfgDir[0] = '\0'; acDataDir[0] = '\0';
  (void)af_plat_default_data_dir(acCfgDir, sizeof(acCfgDir));
  (void)af_win_query_session_user_token(&hUserTok);
  if ((DM_SUCCESS == af_win_resolve_viewer_data_dir(acCfgDir, hUserTok, acDataDir, sizeof(acDataDir))) &&
      ('\0' != acDataDir[0]) && (!af_win_path_is_systemprofile(acDataDir)))
  {
    af_rt_ipc_req_st stReq;
    memset(&stReq, 0, sizeof(stReq));
    (void)snprintf(acBody, sizeof(acBody), "{\"wake_tick_ms\":%llu}", (unsigned long long)GetTickCount64());
    stReq.pcDataDir = acDataDir; stReq.pcIpcName = "viewer"; stReq.pcIface = "viewer.window_wake";
    stReq.u16OpID = AF_IPC_OP_VIEWER_WAKE; stReq.pcJsonBody = acBody; stReq.u32TimeoutMs = 800u;
    if (DM_SUCCESS == af_rt_ipc_call(&stReq, acResp, sizeof(acResp)))
    {
      DM_LOG_INFO("woke existing afar-viewer via IPC dir=%s", acDataDir);
      if (NULL != hUserTok) { (void)CloseHandle(hUserTok); }
      return;
    }
  }
  if ((NULL != hUserTok) && af_win_path_is_systemprofile(acDataDir)) { acDataDir[0] = '\0'; }
  pcArgDir = ('\0' != acDataDir[0]) ? acDataDir : "";
  if (DM_SUCCESS != af_plat_exe_path(acExe, sizeof(acExe)))
  {
    if (NULL != hUserTok) { (void)CloseHandle(hUserTok); }
    return;
  }
  pcSlash = strrchr(acExe, '\\');
  if (NULL == pcSlash) { pcSlash = strrchr(acExe, '/'); }
  if (NULL != pcSlash) { *pcSlash = '\0'; }
  iViewerN = snprintf(acViewer, sizeof(acViewer), "%s\\afar-viewer.exe", acExe);
  if ((iViewerN <= 0) || ((size_t)iViewerN >= sizeof(acViewer)) ||
      (MultiByteToWideChar(CP_UTF8, 0u, acViewer, -1, awcViewer, AF_PATH_MAX) <= 0) ||
      (MultiByteToWideChar(CP_UTF8, 0u, acExe, -1, awcDir, AF_PATH_MAX) <= 0) ||
      (DM_SUCCESS != af_win_format_viewer_cmd(acViewer, pcArgDir, awcCmd,
                                              sizeof(awcCmd) / sizeof(awcCmd[0]))))
  {
    if (NULL != hUserTok) { (void)CloseHandle(hUserTok); }
    return;
  }
  if (NULL != hUserTok)
  {
    (void)af__spawn_viewer_as_user(hUserTok, awcViewer, awcCmd, awcDir);
    (void)CloseHandle(hUserTok);
    return;
  }
  if (af_plat_is_local_system())
  {
    DM_LOG_WARN("skip spawning afar-viewer as LocalSystem without interactive user token");
    return;
  }
  af__spawn_viewer_direct(awcViewer, awcCmd, awcDir, pcArgDir);
}
