/**
 ******************************************************************************
 * @file    af_win_app.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows 壳层主循环、隐藏顶层消息窗、_beginthreadex 托管 T_core 与 UI 钩子注入。
 ******************************************************************************
 */

#include <dm/link.h>
#include <dm/module.h>
#include "af_modules.h"
#include "af_ui_ipc.h"
#include "af_store.h"
#include "plat/af_plat.h"
#include "af_shell_app.h"
#include "af_shell_arrange.h"
#include "af_shell_menu.h"
#include "af_shell_win.h"

#include <windows.h>
#include <objbase.h>
#include <process.h>
#include <wtsapi32.h>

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
  aiOut[0] = 0;
  aiOut[1] = 0;
  aiOut[2] = 0;
  if (NULL == pcVer)
  {
    return;
  }
  if (('v' == pcVer[0]) || ('V' == pcVer[0]))
  {
    pcVer++;
  }
  (void)sscanf(pcVer, "%d.%d.%d", &aiOut[0], &aiOut[1], &aiOut[2]);
}

bool_t af_shell_ver_newer(const char *pcNewVer, const char *pcCurVer)
{
  int aiNew[3];
  int aiCur[3];
  int i = 0;

  af__parse_ver3(pcNewVer, aiNew);
  af__parse_ver3(pcCurVer, aiCur);
  for (i = 0; i < 3; i++)
  {
    if (aiNew[i] != aiCur[i])
    {
      return (aiNew[i] > aiCur[i]) ? DM_TRUE : DM_FALSE;
    }
  }
  return DM_FALSE;
}

bool_t af_shell_in_applications(const char *pcAppPath)
{
  (void)pcAppPath;
  return DM_FALSE;
}

bool_t af_shell_find_app_bundle(const char *pcExePath, char *pcAppOut, size_t uCap)
{
  (void)pcExePath;
  if ((NULL != pcAppOut) && (uCap > 0u))
  {
    pcAppOut[0] = '\0';
  }
  return DM_FALSE;
}

af_bundle_action_et af_shell_launch_bundle_ex(const char *pcAppPath, const char *pcExePath,
                                              const char *pcNewVer, const af_bundle_ops_st *pstOps,
                                              void *pvCtx)
{
  (void)pcAppPath;
  (void)pcExePath;
  (void)pcNewVer;
  (void)pstOps;
  (void)pvCtx;
  return AF_BUNDLE_ACT_NONE;
}

af_bundle_action_et af_shell_launch_bundle(const char *pcAppPath, const char *pcExePath,
                                           const char *pcNewVer,
                                           const af_bundle_launch_cb_st *pstCb)
{
  (void)pcAppPath;
  (void)pcExePath;
  (void)pcNewVer;
  (void)pstCb;
  return AF_BUNDLE_ACT_NONE;
}

/* ============================ 内部协作接口与 UI 钩子 ============================ */

HWND af_win_app_msg_hwnd(void)
{
  return g_hMsgWnd;
}

bool_t af_win_app_is_ui_thread(void)
{
  return ((0u != g_dwUiTid) && (GetCurrentThreadId() == g_dwUiTid)) ? DM_TRUE : DM_FALSE;
}

static void af__begin_quit_on_ui(void)
{
  if (g_bTerminating)
  {
    return;
  }
  g_bTerminating = DM_TRUE;
  atomic_store(&g_bAfQuitRequested, DM_TRUE);
  if (NULL == g_hCoreThread)
  {
    PostQuitMessage(g_iDmExit);
    return;
  }
  (void)dm_queue_post_async(AF_LINK_QUIT, NULL, 0u);
}

void af_win_app_request_quit(void)
{
  if (af_win_app_is_ui_thread())
  {
    af__begin_quit_on_ui();
    return;
  }
  atomic_store(&g_bAfQuitRequested, DM_TRUE);
  if (NULL != g_hMsgWnd)
  {
    (void)PostMessageW(g_hMsgWnd, WM_AF_REQ_QUIT, 0u, 0);
  }
  else
  {
    (void)dm_queue_post_async(AF_LINK_QUIT, NULL, 0u);
  }
}

static void af__hook_wake_main(void)
{
  HWND hWnd = g_hMsgWnd;
  if (NULL != hWnd)
  {
    (void)PostMessageW(hWnd, WM_AF_RUN_MAIN, 0u, 0);
  }
}

static void af__hook_tray_notify(const char *pcTitle, const char *pcBody, const char *pcTag)
{
  HWND hWnd = g_hMsgWnd;
  af__win_notify_msg_st *pstMsg = NULL;

  if (NULL == hWnd)
  {
    return;
  }
  pstMsg = (af__win_notify_msg_st *)calloc(1u, sizeof(*pstMsg));
  if (NULL == pstMsg)
  {
    return;
  }
  snprintf(pstMsg->acTitle, sizeof(pstMsg->acTitle), "%s", (NULL != pcTitle) ? pcTitle : "Afar");
  snprintf(pstMsg->acBody, sizeof(pstMsg->acBody), "%s", (NULL != pcBody) ? pcBody : "");
  snprintf(pstMsg->acTag, sizeof(pstMsg->acTag), "%s", (NULL != pcTag) ? pcTag : "afar");
  if (!PostMessageW(hWnd, WM_AF_TRAY_NOTIFY, 0u, (LPARAM)pstMsg))
  {
    free(pstMsg);
  }
}

static void af__hook_webview_close(void *pvWebView)
{
  af_win_wnd_force_close_webview(pvWebView);
}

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
  int iRc = 1;
  int iLastErr = DM_FAILD;

  if ((NULL != pstC) && (NULL != pstC->pstDmCfg))
  {
    iRc = dm_main_ex(pstC->argc, pstC->argv, pstC->pstDmCfg, pstC->pastMods, pstC->uiModCount);
    iLastErr = dm_main_last_err();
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
  if (0u == wParam)
  {
    return;
  }
  af__begin_quit_on_ui();
  if (NULL != g_hCoreThread)
  {
    (void)WaitForSingleObject(g_hCoreThread, 4000u);
  }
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
