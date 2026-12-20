/**
 * @file    af_vw_win_app.c
 * @brief   Windows 控端主循环、主控台窗口、隐藏消息窗生命周期与公开契约入口。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "vw_win_app"

#include "af_vw_win_internal.h"

#include <dwmapi.h>
#include <objbase.h>
#include <shlobj.h>
#include <stdio.h>
#include <string.h>
#include <windowsx.h>

#define AF_VW_MSG_CLASS         L"AfarViewerMsgWnd"
#define AF_VW_CON_CLASS         L"AfarViewerConsoleWnd"
#define AF_VW_CON_W_DIP         760
#define AF_VW_CON_H_DIP         560
#define AF_VW_CON_MIN_W_DIP     520
#define AF_VW_CON_MIN_H_DIP     400
#define AF_VW_CORNER_RESIZE_PX  12
#define AF_VW_DWMWA_CORNER_PREF 33u
#define AF_VW_DWMWCP_ROUND      2u

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

typedef struct af__win_app_ctx {
  bool_t bInited, bCoInit, bConsoleOpen, bQuitPosted;
  bool_t bConsoleVisible, bUiReady, bColdShowPending;
  _Atomic bool_t abWarmResident, abQuitting;
  int32 i32OpenWins;
  DWORD dwUiTid;
  HWND hMsgWnd, hConsoleWnd;
  char acUiDir[AF_VW_WIN_PATH_MAX], acDataDir[AF_VW_WIN_PATH_MAX], acDevName[65];
  void (*pfOnAllWindowsClosed)(void);
  _Atomic uint64 a64WakeTickMs;
  uint64 u64OpenStartNs, u64Wv2ReadyNs;
} af__win_app_ctx_st;

static af__win_app_ctx_st g_stVwApp;

/* ---- 1. UTF-8 / UTF-16 与窗口引用计数 ---- */

int af_vw_win_u8_to_w(dm_in const char *pcU8, dm_out wchar_t *pwcOut, dm_in size_t uCap) {
  int iNeed = 0;
  if ((NULL == pcU8) || (NULL == pwcOut) || (0u == uCap)) { return DM_INVALID; }
  if ('\0' == pcU8[0]) { pwcOut[0] = L'\0'; return DM_SUCCESS; }
  iNeed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pcU8, -1, NULL, 0);
  if (iNeed <= 0) { return DM_INVALID; }
  if ((size_t)iNeed > uCap) { return DM_OVERFLOW; }
  return (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pcU8, -1, pwcOut, (int)uCap) > 0)
             ? DM_SUCCESS
             : DM_INVALID;
}

int af_vw_win_w_to_u8(dm_in const wchar_t *pwcIn, dm_out char *pcOut, dm_in size_t uCap) {
  int iNeed = 0;
  if ((NULL == pwcIn) || (NULL == pcOut) || (0u == uCap)) { return DM_INVALID; }
  if (L'\0' == pwcIn[0]) { pcOut[0] = '\0'; return DM_SUCCESS; }
  iNeed = WideCharToMultiByte(CP_UTF8, 0u, pwcIn, -1, NULL, 0, NULL, NULL);
  if (iNeed <= 0) { return DM_INVALID; }
  if ((size_t)iNeed > uCap) { return DM_OVERFLOW; }
  return (WideCharToMultiByte(CP_UTF8, 0u, pwcIn, -1, pcOut, (int)uCap, NULL, NULL) > 0)
             ? DM_SUCCESS
             : DM_INVALID;
}

wchar_t *af_vw_win_u8_to_w_alloc(dm_in const char *pcU8) {
  int iNeed = 0;
  wchar_t *pwcBuf = NULL;
  if (NULL == pcU8) { return NULL; }
  iNeed = MultiByteToWideChar(CP_UTF8, 0u, pcU8, -1, NULL, 0);
  if (iNeed <= 0) { return NULL; }
  pwcBuf = (wchar_t *)dm_malloc_tag((size_t)iNeed * sizeof(wchar_t), AF_TAG_VIEWER_UI);
  if ((NULL != pwcBuf) && (0 == MultiByteToWideChar(CP_UTF8, 0u, pcU8, -1, pwcBuf, iNeed))) {
    dm_free_tag(pwcBuf);
    return NULL;
  }
  return pwcBuf;
}

HWND af_vw_win_msg_hwnd(void) { return g_stVwApp.hMsgWnd; }
HWND af_vw_win_console_hwnd(void) { return g_stVwApp.hConsoleWnd; }
const char *af_vw_win_ui_dir(void) { return g_stVwApp.acUiDir; }
const char *af_vw_win_data_dir(void) { return g_stVwApp.acDataDir; }
void af_vw_win_note_wv2_ready_ns(dm_in uint64 u64Ns) { g_stVwApp.u64Wv2ReadyNs = u64Ns; }

HICON af_vw_win_load_app_icon(dm_in HINSTANCE hInst, dm_in int iCx, dm_in int iCy) {
  HICON hIcon = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(AF_VW_IDI_APP), IMAGE_ICON,
                                  (iCx > 0) ? iCx : 0, (iCy > 0) ? iCy : 0,
                                  LR_DEFAULTCOLOR | LR_SHARED);
  if (NULL == hIcon) { hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(AF_VW_IDI_APP)); }
  if (NULL == hIcon) { hIcon = LoadIconW(NULL, MAKEINTRESOURCEW(32512)); }
  return hIcon;
}

void af_vw_win_win_cnt_delta(dm_in int32 i32Delta) {
  g_stVwApp.i32OpenWins += i32Delta;
  if (g_stVwApp.i32OpenWins < 0) { g_stVwApp.i32OpenWins = 0; }
  if ((i32Delta < 0) && (0 == g_stVwApp.i32OpenWins) && (NULL != g_stVwApp.pfOnAllWindowsClosed)) {
    g_stVwApp.pfOnAllWindowsClosed();
  }
}

/* ---- 2. 主控台窗口、隐藏消息窗与热驻留控制 ---- */

static void af__hide_console_on_ui(dm_in HWND hWnd) {
  if (NULL != g_stVwApp.hMsgWnd) { (void)KillTimer(g_stVwApp.hMsgWnd, AF_VW_IDT_COLD_SHOW); }
  g_stVwApp.bColdShowPending = DM_FALSE;
  g_stVwApp.bConsoleVisible = DM_FALSE;
  (void)ShowWindow(hWnd, SW_HIDE);
  af_vw_win_wv2_set_con_ctrl_vis(DM_FALSE, hWnd);
  af_vw_win_wv2_notify_console_vis(DM_FALSE);
}

static void af__reveal_console_on_ui(dm_in bool_t bWarm) {
  uint64 u64WakeMs = atomic_exchange_explicit(&g_stVwApp.a64WakeTickMs, 0ULL, memory_order_acq_rel);
  uint64 u64NowTick = (uint64)GetTickCount64();
  uint64 u64IpcMs = ((0ULL != u64WakeMs) && (u64NowTick >= u64WakeMs)) ? (u64NowTick - u64WakeMs) : 0ULL;
  uint64 u64NowNs = 0ULL, u64Wv2Ms = 0ULL, u64ShowMs = 0ULL;
  if (NULL == g_stVwApp.hConsoleWnd) { return; }
  if (NULL != g_stVwApp.hMsgWnd) { (void)KillTimer(g_stVwApp.hMsgWnd, AF_VW_IDT_COLD_SHOW); }
  g_stVwApp.bColdShowPending = DM_FALSE;
  g_stVwApp.bUiReady = DM_TRUE;
  g_stVwApp.bConsoleVisible = DM_TRUE;
  af_vw_win_wv2_set_con_ctrl_vis(DM_TRUE, g_stVwApp.hConsoleWnd);
  if (IsIconic(g_stVwApp.hConsoleWnd)) { (void)ShowWindow(g_stVwApp.hConsoleWnd, SW_RESTORE); }
  (void)ShowWindow(g_stVwApp.hConsoleWnd, SW_SHOW);
  (void)UpdateWindow(g_stVwApp.hConsoleWnd);
  (void)SetForegroundWindow(g_stVwApp.hConsoleWnd);
  if (bWarm) { af_vw_win_wv2_notify_console_vis(DM_TRUE); }
  u64NowNs = dm_hrtime();
  if ((!bWarm) && (g_stVwApp.u64Wv2ReadyNs > g_stVwApp.u64OpenStartNs)) {
    u64Wv2Ms = (g_stVwApp.u64Wv2ReadyNs - g_stVwApp.u64OpenStartNs) / 1000000ULL;
  }
  if (u64NowNs > g_stVwApp.u64OpenStartNs) {
    u64ShowMs = (u64NowNs - g_stVwApp.u64OpenStartNs) / 1000000ULL;
  }
  DM_LOG_INFO("[vw_win_app] console_open %s ipc_ms=%llu wv2_ms=%llu show_ms=%llu",
              bWarm ? "warm" : "cold", (unsigned long long)u64IpcMs,
              (unsigned long long)u64Wv2Ms, (unsigned long long)u64ShowMs);
}

void af_vw_win_on_ui_ready(void) {
  if (g_stVwApp.bColdShowPending || ((!g_stVwApp.bConsoleVisible) && (!g_stVwApp.bUiReady))) {
    af__reveal_console_on_ui(DM_FALSE);
  }
}

static void af__do_quit_on_ui(void) {
  atomic_store(&g_stVwApp.abQuitting, DM_TRUE);
  atomic_store(&g_stVwApp.abWarmResident, DM_FALSE);
  g_stVwApp.pfOnAllWindowsClosed = NULL;
  if (NULL != g_stVwApp.hMsgWnd) { (void)KillTimer(g_stVwApp.hMsgWnd, AF_VW_IDT_COLD_SHOW); }
  g_stVwApp.bColdShowPending = DM_FALSE;
  af_vw_win_wv2_close_console();
  if (NULL != g_stVwApp.hConsoleWnd) { (void)DestroyWindow(g_stVwApp.hConsoleWnd); }
  af_vw_win_gfx_close_on_ui(0ULL);
  if (!g_stVwApp.bQuitPosted) { g_stVwApp.bQuitPosted = DM_TRUE; PostQuitMessage(0); }
}

static LRESULT af__con_nccalcsize(dm_in HWND hWnd, dm_in WPARAM wParam, dm_in LPARAM lParam) {
  NCCALCSIZE_PARAMS *pstNc = NULL;
  if ((TRUE != (BOOL)wParam) || (0 == lParam)) { return DefWindowProcW(hWnd, WM_NCCALCSIZE, wParam, lParam); }
  pstNc = (NCCALCSIZE_PARAMS *)lParam;
  if (IsZoomed(hWnd)) {
    HMONITOR hMon = MonitorFromWindow(hWnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO stMi;
    memset(&stMi, 0, sizeof(stMi)); stMi.cbSize = (DWORD)sizeof(stMi);
    if ((NULL != hMon) && GetMonitorInfoW(hMon, &stMi)) { pstNc->rgrc[0] = stMi.rcWork; }
  } else {
    UINT uDpi = GetDpiForWindow(hWnd);
    int iFx = 0, iFy = 0;
    if (0u == uDpi) { uDpi = 96u; }
    iFx = GetSystemMetricsForDpi(SM_CXFRAME, uDpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, uDpi);
    iFy = GetSystemMetricsForDpi(SM_CYFRAME, uDpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, uDpi);
    pstNc->rgrc[0].left += iFx; pstNc->rgrc[0].right -= iFx; pstNc->rgrc[0].bottom -= iFy;
  }
  return 0;
}

static LRESULT CALLBACK af__con_wnd_proc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
  switch (uMsg) {
    case WM_NCCALCSIZE:
      return af__con_nccalcsize(hWnd, wParam, lParam);
    case WM_NCHITTEST: {
      LRESULT lHit = DefWindowProcW(hWnd, uMsg, wParam, lParam);
      if ((HTCLIENT == lHit) && (!IsZoomed(hWnd))) {
        POINT stPt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        RECT stRc;
        GetClientRect(hWnd, &stRc);
        if (ScreenToClient(hWnd, &stPt) && (stPt.y >= 0) && (stPt.y < AF_VW_TOP_RESIZE_PX)) {
          if (stPt.x < AF_VW_CORNER_RESIZE_PX) { return HTTOPLEFT; }
          if (stPt.x >= (stRc.right - AF_VW_CORNER_RESIZE_PX)) { return HTTOPRIGHT; }
          return HTTOP;
        }
      }
      return lHit;
    }
    case WM_GETMINMAXINFO: {
      MINMAXINFO *pstMmi = (MINMAXINFO *)lParam;
      if (NULL != pstMmi) {
        UINT uDpi = GetDpiForWindow(hWnd);
        if (0u == uDpi) { uDpi = 96u; }
        pstMmi->ptMinTrackSize.x = MulDiv(AF_VW_CON_MIN_W_DIP, (int)uDpi, 96);
        pstMmi->ptMinTrackSize.y = MulDiv(AF_VW_CON_MIN_H_DIP, (int)uDpi, 96);
      }
      return 0;
    }
    case WM_SIZE:
      af_vw_win_wv2_layout_console(hWnd);
      if (SIZE_MINIMIZED != wParam) { af_vw_win_wv2_notify_win_state(hWnd); }
      return 0;
    case WM_MOVE:
      af_vw_win_wv2_notify_parent_pos();
      return 0;
    case WM_DPICHANGED: {
      const RECT *pstNew = (const RECT *)lParam;
      if (NULL != pstNew) {
        (void)SetWindowPos(hWnd, NULL, pstNew->left, pstNew->top,
                           pstNew->right - pstNew->left, pstNew->bottom - pstNew->top, SWP_NOZORDER | SWP_NOACTIVATE);
      }
      return 0;
    }
    case WM_CLOSE:
      if (atomic_load(&g_stVwApp.abWarmResident) && (!atomic_load(&g_stVwApp.abQuitting))) {
        af__hide_console_on_ui(hWnd);
        return 0;
      }
      (void)DestroyWindow(hWnd);
      return 0;
    case WM_DESTROY:
      if (NULL != g_stVwApp.hMsgWnd) { (void)KillTimer(g_stVwApp.hMsgWnd, AF_VW_IDT_COLD_SHOW); }
      af_vw_win_wv2_close_console();
      af_vw_win_wv2_reset_con_max();
      g_stVwApp.hConsoleWnd = NULL;
      g_stVwApp.bConsoleVisible = DM_FALSE; g_stVwApp.bUiReady = DM_FALSE; g_stVwApp.bColdShowPending = DM_FALSE;
      if (g_stVwApp.bConsoleOpen) { g_stVwApp.bConsoleOpen = DM_FALSE; af_vw_win_win_cnt_delta(-1); }
      return 0;
    default: return DefWindowProcW(hWnd, uMsg, wParam, lParam);
  }
}

bool_t af_vw_win_open_console_shell(void) {
  HINSTANCE hInst = GetModuleHandleW(NULL);
  HICON hIconBig = NULL, hIconSm = NULL;
  BOOL bDark = FALSE;
  DWORD dwCorner = AF_VW_DWMWCP_ROUND;
  MARGINS stMargins = {0, 0, 0, 1};
  UINT uDpi = 96u;
  int iW = AF_VW_CON_W_DIP, iH = AF_VW_CON_H_DIP;
  if (NULL != g_stVwApp.hConsoleWnd) {
    if (IsIconic(g_stVwApp.hConsoleWnd)) { (void)ShowWindow(g_stVwApp.hConsoleWnd, SW_RESTORE); }
    (void)ShowWindow(g_stVwApp.hConsoleWnd, SW_SHOW);
    (void)SetForegroundWindow(g_stVwApp.hConsoleWnd);
    return DM_FALSE;
  }
  af_vw_win_wv2_reset_con_max();
  g_stVwApp.hConsoleWnd = CreateWindowExW(
      0u, AF_VW_CON_CLASS, L"Afar", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, iW, iH,
      NULL, NULL, hInst, NULL);
  if (NULL == g_stVwApp.hConsoleWnd) { return DM_FALSE; }
  hIconBig = af_vw_win_load_app_icon(hInst, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
  hIconSm = af_vw_win_load_app_icon(hInst, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON));
  if (NULL != hIconBig) { (void)SendMessageW(g_stVwApp.hConsoleWnd, WM_SETICON, ICON_BIG, (LPARAM)hIconBig); }
  if (NULL != hIconSm) { (void)SendMessageW(g_stVwApp.hConsoleWnd, WM_SETICON, ICON_SMALL, (LPARAM)hIconSm); }
  (void)DwmSetWindowAttribute(g_stVwApp.hConsoleWnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &bDark, (DWORD)sizeof(bDark));
  (void)DwmSetWindowAttribute(g_stVwApp.hConsoleWnd, AF_VW_DWMWA_CORNER_PREF, &dwCorner, (DWORD)sizeof(dwCorner));
  (void)DwmExtendFrameIntoClientArea(g_stVwApp.hConsoleWnd, &stMargins);
  uDpi = GetDpiForWindow(g_stVwApp.hConsoleWnd);
  if (uDpi > 0u) {
    (void)SetWindowPos(g_stVwApp.hConsoleWnd, NULL, 0, 0, MulDiv(iW, (int)uDpi, 96),
                       MulDiv(iH, (int)uDpi, 96), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
  } else {
    (void)SetWindowPos(g_stVwApp.hConsoleWnd, NULL, 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
  }
  g_stVwApp.bConsoleOpen = DM_TRUE; af_vw_win_win_cnt_delta(1);
  return DM_TRUE;
}

static void af__show_console_on_ui(void) {
  if (NULL != g_stVwApp.hConsoleWnd) {
    g_stVwApp.u64OpenStartNs = dm_hrtime();
    if (g_stVwApp.bUiReady || (!g_stVwApp.bColdShowPending)) {
      af__reveal_console_on_ui(DM_TRUE);
    }
    return;
  }
  g_stVwApp.u64OpenStartNs = dm_hrtime();
  g_stVwApp.u64Wv2ReadyNs = 0ULL;
  if (!af_vw_win_open_console_shell()) { return; }
  g_stVwApp.bColdShowPending = DM_TRUE;
  g_stVwApp.bUiReady = DM_FALSE;
  g_stVwApp.bConsoleVisible = DM_FALSE;
  if (NULL != g_stVwApp.hMsgWnd) {
    (void)SetTimer(g_stVwApp.hMsgWnd, AF_VW_IDT_COLD_SHOW, AF_VW_COLD_SHOW_TIMEOUT_MS, NULL);
  }
  af_vw_win_wv2_ensure_env_on_ui();
}

static LRESULT CALLBACK af__msg_wnd_proc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
  switch (uMsg) {
    case WM_AF_VW_SHOW_CONSOLE: af__show_console_on_ui(); return 0;
    case WM_AF_VW_STREAM_OPEN: af_vw_win_gfx_open_on_ui((af_vw_win_open_req_st *)lParam); return 0;
    case WM_AF_VW_STREAM_CLOSE: af_vw_win_gfx_close_on_ui((uint64)wParam); return 0;
    case WM_AF_VW_VIDEO_PRESENT: af_vw_win_gfx_present_on_ui(); return 0;
    case WM_AF_VW_EVAL_JS: af_vw_win_wv2_handle_eval_msg((void *)lParam); return 0;
    case WM_AF_VW_CMD_REPLY: af_vw_win_wv2_handle_reply_msg((void *)lParam); return 0;
    case WM_AF_VW_HOTKEY_INHIBIT: af_vw_win_input_set_inhibit((0u != wParam) ? DM_TRUE : DM_FALSE); return 0;
    case WM_AF_VW_TOGGLE_FULLSCREEN: af_vw_win_gfx_toggle_fullscreen_on_ui(); return 0;
    case WM_AF_VW_PASTE_LOCAL: af_vw_win_input_paste_local(hWnd); return 0;
    case WM_AF_VW_CURSOR_UPDATE: af_vw_win_gfx_update_cursor_on_ui(); return 0;
    case WM_AF_VW_CONSOLE_READY:
      if (g_stVwApp.bColdShowPending) { af__reveal_console_on_ui(DM_FALSE); }
      return 0;
    case WM_AF_VW_QUIT:
      af__do_quit_on_ui();
      return 0;
    case WM_TIMER:
      if (AF_VW_IDT_COLD_SHOW == wParam) {
        (void)KillTimer(hWnd, AF_VW_IDT_COLD_SHOW);
        if (g_stVwApp.bColdShowPending) { af__reveal_console_on_ui(DM_FALSE); }
      }
      return 0;
    case WM_QUERYENDSESSION: return TRUE;
    case WM_ENDSESSION:
      if (0u != wParam) { af__do_quit_on_ui(); }
      return 0;
    case WM_POWERBROADCAST: af_vw_win_on_power_broadcast(wParam); return TRUE;
    case WM_CLIPBOARDUPDATE: af_vw_win_input_on_clipboard(hWnd); return 0;
    default: return DefWindowProcW(hWnd, uMsg, wParam, lParam);
  }
}

void af_vw_win_request_toggle_fullscreen(void) {
  if (NULL != g_stVwApp.hMsgWnd) {
    (void)PostMessageW(g_stVwApp.hMsgWnd, WM_AF_VW_TOGGLE_FULLSCREEN, 0u, 0);
  }
}

void af_vw_win_set_warm_resident(dm_in bool_t bEnable) {
  atomic_store(&g_stVwApp.abWarmResident, bEnable);
}

void af_vw_win_request_quit(void) {
  atomic_store(&g_stVwApp.abWarmResident, DM_FALSE);
  atomic_store(&g_stVwApp.abQuitting, DM_TRUE);
  if (NULL != g_stVwApp.hMsgWnd) { (void)PostMessageW(g_stVwApp.hMsgWnd, WM_AF_VW_QUIT, 0u, 0); }
}

static void af__win_request_paste_local(void) {
  if (NULL != g_stVwApp.hMsgWnd) {
    (void)PostMessageW(g_stVwApp.hMsgWnd, WM_AF_VW_PASTE_LOCAL, 0u, 0);
  }
}

/* ---- 3. 公开契约 af_vw_plat_* 实现 ---- */

static bool_t af__dir_has_index(dm_in const char *pcDir) {
  char acIdx[AF_VW_WIN_PATH_MAX];
  wchar_t awcIdx[AF_VW_WIN_PATH_MAX];
  DWORD dwAttr = 0u;
  (void)snprintf(acIdx, sizeof(acIdx), "%s\\index.html", pcDir);
  if (DM_SUCCESS != af_vw_win_u8_to_w(acIdx, awcIdx, AF_VW_WIN_PATH_MAX)) { return DM_FALSE; }
  dwAttr = GetFileAttributesW(awcIdx);
  return ((INVALID_FILE_ATTRIBUTES != dwAttr) && (0u == (dwAttr & FILE_ATTRIBUTE_DIRECTORY))) ? DM_TRUE : DM_FALSE;
}

static void af__resolve_ui_dir(dm_out char *pcUiDir, dm_in size_t uUiCap) {
  static const char *const kRel[5] = {"ui", "share\\ui", "..\\..\\ui", "..\\..\\..\\ui", "..\\..\\..\\..\\ui"};
  wchar_t awcEnv[AF_VW_WIN_PATH_MAX], awcExe[AF_VW_WIN_PATH_MAX];
  char acExeDir[AF_VW_WIN_PATH_MAX];
  DWORD dwLen = GetEnvironmentVariableW(L"AFAR_UI_DIR", awcEnv, AF_VW_WIN_PATH_MAX);
  uint32 i = 0u;
  if ((dwLen > 0u) && (dwLen < AF_VW_WIN_PATH_MAX) &&
      (DM_SUCCESS == af_vw_win_w_to_u8(awcEnv, pcUiDir, uUiCap))) { return; }
  if ((GetModuleFileNameW(NULL, awcExe, AF_VW_WIN_PATH_MAX) > 0u) &&
      (DM_SUCCESS == af_vw_win_w_to_u8(awcExe, acExeDir, sizeof(acExeDir)))) {
    char *pcSlash = strrchr(acExeDir, '\\');
    if (NULL != pcSlash) { *pcSlash = '\0'; }
    for (i = 0u; i < 5u; i++) {
      char acCand[AF_VW_WIN_PATH_MAX];
      (void)snprintf(acCand, sizeof(acCand), "%s\\%s", acExeDir, kRel[i]);
      if (af__dir_has_index(acCand)) { (void)snprintf(pcUiDir, uUiCap, "%s", acCand); return; }
    }
  }
  (void)snprintf(pcUiDir, uUiCap, "ui");
}

int af_vw_plat_default_paths(dm_out char *pcDataDir, dm_in size_t uDataCap,
                             dm_out char *pcUiDir, dm_in size_t uUiCap) {
  wchar_t awcEnv[AF_VW_WIN_PATH_MAX];
  PWSTR pwcLocal = NULL;
  DWORD dwEnv = 0u;
  if ((NULL == pcDataDir) || (0u == uDataCap) || (NULL == pcUiDir) || (0u == uUiCap)) { return DM_INVALID; }
  pcDataDir[0] = '\0';
  dwEnv = GetEnvironmentVariableW(L"AFAR_DATA_DIR", awcEnv, AF_VW_WIN_PATH_MAX);
  if ((dwEnv > 0u) && (dwEnv < AF_VW_WIN_PATH_MAX)) { (void)af_vw_win_w_to_u8(awcEnv, pcDataDir, uDataCap); }
  if (('\0' == pcDataDir[0]) && SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0u, NULL, &pwcLocal)) &&
      (NULL != pwcLocal)) {
    char acBase[AF_VW_WIN_PATH_MAX];
    if (DM_SUCCESS == af_vw_win_w_to_u8(pwcLocal, acBase, sizeof(acBase))) {
      (void)snprintf(pcDataDir, uDataCap, "%s\\Afar", acBase);
    }
    CoTaskMemFree(pwcLocal);
  }
  if ('\0' == pcDataDir[0]) { (void)snprintf(pcDataDir, uDataCap, "."); }
  af__resolve_ui_dir(pcUiDir, uUiCap);
  return DM_SUCCESS;
}

int af_vw_plat_hostname(dm_out char *pcOut, dm_in size_t uCap) {
  wchar_t awcHost[256];
  DWORD dwSz = 256u;
  if ((NULL == pcOut) || (0u == uCap)) { return DM_INVALID; }
  if (GetComputerNameExW(ComputerNameDnsHostname, awcHost, &dwSz) &&
      (DM_SUCCESS == af_vw_win_w_to_u8(awcHost, pcOut, uCap)) && ('\0' != pcOut[0])) { return DM_SUCCESS; }
  (void)snprintf(pcOut, uCap, "Windows-PC");
  return DM_SUCCESS;
}

int af_vw_plat_init(dm_in const af_vw_app_cfg_st *pstCfg, dm_out af_cli_plat_ops_st *pstOpsOut) {
  HINSTANCE hInst = GetModuleHandleW(NULL);
  WNDCLASSEXW stMsgWc, stConWc;
  HRESULT hrCo = S_OK;
  if ((NULL == pstCfg) || (NULL == pstOpsOut)) { return DM_INVALID; }
  if (g_stVwApp.bInited) { return DM_SUCCESS; }
  memset(&g_stVwApp, 0, sizeof(g_stVwApp));
  atomic_init(&g_stVwApp.a64WakeTickMs, 0ULL);
  atomic_init(&g_stVwApp.abWarmResident, DM_TRUE); atomic_init(&g_stVwApp.abQuitting, DM_FALSE);
  af_vw_win_wv2_init();
  (void)SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  hrCo = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
  g_stVwApp.bCoInit = SUCCEEDED(hrCo) ? DM_TRUE : DM_FALSE;
  g_stVwApp.dwUiTid = GetCurrentThreadId();
  (void)snprintf(g_stVwApp.acUiDir, sizeof(g_stVwApp.acUiDir), "%s", (NULL != pstCfg->pcUiDir) ? pstCfg->pcUiDir : "ui");
  (void)snprintf(g_stVwApp.acDataDir, sizeof(g_stVwApp.acDataDir), "%s", (NULL != pstCfg->pcDataDir) ? pstCfg->pcDataDir : ".");
  (void)snprintf(g_stVwApp.acDevName, sizeof(g_stVwApp.acDevName), "%s", (NULL != pstCfg->pcDeviceName) ? pstCfg->pcDeviceName : "Windows-PC");
  g_stVwApp.pfOnAllWindowsClosed = pstCfg->pfOnAllWindowsClosed;
  memset(&stMsgWc, 0, sizeof(stMsgWc)); stMsgWc.cbSize = (UINT)sizeof(stMsgWc);
  stMsgWc.lpfnWndProc = af__msg_wnd_proc; stMsgWc.hInstance = hInst; stMsgWc.lpszClassName = AF_VW_MSG_CLASS;
  (void)RegisterClassExW(&stMsgWc);
  memset(&stConWc, 0, sizeof(stConWc)); stConWc.cbSize = (UINT)sizeof(stConWc);
  stConWc.lpfnWndProc = af__con_wnd_proc; stConWc.hInstance = hInst;
  stConWc.hIcon = af_vw_win_load_app_icon(hInst, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
  stConWc.hIconSm = af_vw_win_load_app_icon(hInst, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON));
  stConWc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
  stConWc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH); stConWc.lpszClassName = AF_VW_CON_CLASS;
  (void)RegisterClassExW(&stConWc);
  g_stVwApp.hMsgWnd = CreateWindowExW(0u, AF_VW_MSG_CLASS, L"AfarViewer", WS_OVERLAPPED, 0, 0, 0, 0, NULL, NULL, hInst, NULL);
  if (NULL == g_stVwApp.hMsgWnd) {
    if (g_stVwApp.bCoInit) { CoUninitialize(); g_stVwApp.bCoInit = DM_FALSE; }
    return DM_FAILD;
  }
  af_vw_win_input_init(g_stVwApp.hMsgWnd);
  memset(pstOpsOut, 0, sizeof(*pstOpsOut));
  pstOpsOut->pfSecretSet = af_vw_win_secret_set; pstOpsOut->pfSecretGet = af_vw_win_secret_get;
  pstOpsOut->pfSecretDel = af_vw_win_secret_del; pstOpsOut->pfMdnsBrowse = af_vw_win_mdns_browse;
  pstOpsOut->pfProbeCaps = af_vw_win_probe_caps; pstOpsOut->pfBiometricAuth = af_vw_win_biometric_auth;
  pstOpsOut->pfStreamOpen = af_vw_win_gfx_open; pstOpsOut->pfStreamClose = af_vw_win_gfx_close;
  pstOpsOut->pfVideoSubmit = af_vw_win_gfx_submit; pstOpsOut->pfAudioPlay = af_vw_win_audio_play;
  pstOpsOut->pfAudioMicCtrl = af_vw_win_audio_mic_ctrl; pstOpsOut->pfSetHudHitRects = af_vw_plat_set_hud_hit_rects;
  pstOpsOut->pfSetHotkeyInhibit = af_vw_plat_set_hotkey_inhibit;
  pstOpsOut->pfUiEvalJs = af_vw_win_ui_eval_js; pstOpsOut->pfCmdReply = af_vw_win_cmd_reply;
  pstOpsOut->pfRequestPasteLocal = af__win_request_paste_local;
  g_stVwApp.bInited = DM_TRUE;
  return DM_SUCCESS;
}

int af_vw_plat_run_loop(void) {
  MSG stMsg;
  if (!g_stVwApp.bInited) { return 1; }
  while (GetMessageW(&stMsg, NULL, 0u, 0u) > 0) { TranslateMessage(&stMsg); DispatchMessageW(&stMsg); }
  return 0;
}

void af_vw_plat_quit(void) { af_vw_win_request_quit(); }

void af_vw_plat_note_wake_tick(dm_in uint64 u64TickMs) {
  atomic_store_explicit(&g_stVwApp.a64WakeTickMs, u64TickMs, memory_order_release);
}

void af_vw_plat_request_quit(void) { af_vw_plat_quit(); }

void af_vw_plat_fini(void) {
  HINSTANCE hInst = GetModuleHandleW(NULL);
  if (!g_stVwApp.bInited) { return; }
  atomic_store(&g_stVwApp.abQuitting, DM_TRUE);
  atomic_store(&g_stVwApp.abWarmResident, DM_FALSE);
  g_stVwApp.pfOnAllWindowsClosed = NULL;
  if (NULL != g_stVwApp.hMsgWnd) { (void)KillTimer(g_stVwApp.hMsgWnd, AF_VW_IDT_COLD_SHOW); }
  g_stVwApp.bColdShowPending = DM_FALSE;
  af_vw_win_input_fini(); af_vw_win_gfx_fini(); af_vw_win_audio_fini();
  af_vw_win_bind_hud_wv(NULL, NULL, NULL); af_vw_win_wv2_close_console();
  if (NULL != g_stVwApp.hConsoleWnd) { (void)DestroyWindow(g_stVwApp.hConsoleWnd); g_stVwApp.hConsoleWnd = NULL; }
  if (NULL != g_stVwApp.hMsgWnd) { (void)DestroyWindow(g_stVwApp.hMsgWnd); g_stVwApp.hMsgWnd = NULL; }
  (void)UnregisterClassW(AF_VW_CON_CLASS, hInst); (void)UnregisterClassW(AF_VW_MSG_CLASS, hInst);
  af_vw_win_wv2_fini();
  if (g_stVwApp.bCoInit) { CoUninitialize(); g_stVwApp.bCoInit = DM_FALSE; }
  g_stVwApp.bInited = DM_FALSE;
}

void af_vw_plat_show_console(void) {
  if (NULL != g_stVwApp.hMsgWnd) { (void)PostMessageW(g_stVwApp.hMsgWnd, WM_AF_VW_SHOW_CONSOLE, 0u, 0); }
}
void af_vw_plat_set_hud_hit_rects(dm_in const af_vw_hit_rect_st *pastRects, dm_in uint32 u32Cnt) {
  af_vw_win_gfx_set_hit_rects(pastRects, u32Cnt);
}
void af_vw_plat_set_hotkey_inhibit(dm_in bool_t bEnable) {
  if (NULL != g_stVwApp.hMsgWnd) { (void)PostMessageW(g_stVwApp.hMsgWnd, WM_AF_VW_HOTKEY_INHIBIT, bEnable ? 1u : 0u, 0); }
  else { af_vw_win_input_set_inhibit(bEnable); }
}
void af_vw_plat_probe_codec(dm_out af_vw_codec_probe_st *pstOut) { af_vw_win_gfx_probe(pstOut); }
