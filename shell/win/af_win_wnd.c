/**
 ******************************************************************************
 * @file    af_win_wnd.c
 * @author  Afar_C
 * @version 2.0.0
 * @brief   AF-031 Windows 现代纯白线稿卡片状态与配对窗口壳（GDI+ 抗锯齿 + DWM 浅色窗框 + 100%~250% DPI）。
 ******************************************************************************
 */

#include <dm/link.h>
#include <dm/module.h>
#include "af_modules.h"
#include "af_ui_ipc.h"
#include "plat/af_plat.h"
#include "af_shell_menu.h"
#include "af_shell_win.h"
#include "af_win_wnd_ui.h"

#include <dwmapi.h>
#include <windowsx.h>

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define AF_WIN_WND_CLASS   L"AfarWinSetupWindow"
#define IDI_AFAR_APP       101u
#define IDT_PROBE_REFRESH  4001u
#define IDM_WND_DISP_BASE  5100u

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_CAPTION_COLOR
#define DWMWA_CAPTION_COLOR 35
#endif
#ifndef DWMWA_TEXT_COLOR
#define DWMWA_TEXT_COLOR 36
#endif

extern bool_t af_win_app_is_ui_thread(void);

static HWND g_hWnd = NULL;
static _Atomic bool_t g_bWinVisible = DM_FALSE;
static bool_t g_bTrackingMouse = DM_FALSE;
static bool_t g_bGdipStarted = DM_FALSE;
static char g_acHtmlPath[512] = "";
static af_win_ui_state_st g_stUi;
static af_win_ui_layout_st g_stLay;
static uint32 g_u32ActiveDispId = 0u;
static uint32 g_au32PopupDisps[AF_DISP_MAX];
static uint32 g_u32PopupDispCnt = 0u;

/* ============================ IPC、DWM 与 DPI 辅助 ============================ */

static void af__wnd_u8_to_w(const char *pcUtf8, wchar_t *pwcOut, size_t uCap)
{
  if ((NULL == pwcOut) || (0u == uCap))
  {
    return;
  }
  pwcOut[0] = L'\0';
  if ((NULL == pcUtf8) || ('\0' == pcUtf8[0]))
  {
    return;
  }
  if (MultiByteToWideChar(CP_UTF8, 0u, pcUtf8, -1, pwcOut, (int)uCap) <= 0)
  {
    pwcOut[uCap - 1u] = L'\0';
  }
}

static void af__wnd_post_setup_json(const char *pcJson)
{
  if ((NULL != pcJson) && ('\0' != pcJson[0]))
  {
    (void)dm_queue_post_async(AF_LINK_UI_SETUP_MSG, pcJson, (uint32)strlen(pcJson));
  }
}

static void af__wnd_post_ui_action(af_menu_act_et eAct, uint32 u32Val)
{
  af_ui_action_msg_st stMsg;

  memset(&stMsg, 0, sizeof(stMsg));
  stMsg.eAct = eAct;
  stMsg.u32Val = u32Val;
  (void)dm_queue_post_async(AF_LINK_UI_ACTION, &stMsg, (uint32)sizeof(stMsg));
}

static UINT af__wnd_dpi(HWND hWnd)
{
  UINT uDpi = (NULL != hWnd) ? GetDpiForWindow(hWnd) : 96u;
  return (uDpi > 0u) ? uDpi : 96u;
}

static int32 af__wnd_view_h_dip(HWND hWnd)
{
  RECT stCl;
  UINT uDpi = af__wnd_dpi(hWnd);

  if ((NULL == hWnd) || (!GetClientRect(hWnd, &stCl)))
  {
    return 0;
  }
  return MulDiv(stCl.bottom - stCl.top, 96, (int)uDpi);
}

static void af__wnd_clamp_scroll(HWND hWnd)
{
  int32 iViewH = af__wnd_view_h_dip(hWnd);
  int32 iMaxScroll = (iViewH > 0) ? (g_stLay.i32ContentH - iViewH) : 0;

  if (iMaxScroll < 0)
  {
    iMaxScroll = 0;
  }
  if (g_stUi.i32ScrollDip < 0)
  {
    g_stUi.i32ScrollDip = 0;
  }
  if (g_stUi.i32ScrollDip > iMaxScroll)
  {
    g_stUi.i32ScrollDip = iMaxScroll;
  }
}

static void af__wnd_apply_dwm_light(HWND hWnd)
{
  BOOL bDark = FALSE;
  DWORD dwCorner = 2u; /* DWMWCP_ROUND */
  COLORREF uCap = RGB(255, 255, 255);
  COLORREF uTxt = RGB(17, 17, 17);

  (void)DwmSetWindowAttribute(hWnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &bDark, (DWORD)sizeof(bDark));
  (void)DwmSetWindowAttribute(hWnd, DWMWA_WINDOW_CORNER_PREFERENCE, &dwCorner,
                              (DWORD)sizeof(dwCorner));
  (void)DwmSetWindowAttribute(hWnd, DWMWA_CAPTION_COLOR, &uCap, (DWORD)sizeof(uCap));
  (void)DwmSetWindowAttribute(hWnd, DWMWA_TEXT_COLOR, &uTxt, (DWORD)sizeof(uTxt));
}

static void af__wnd_sync_size(HWND hWnd, bool_t bCenter)
{
  UINT uDpi = af__wnd_dpi(hWnd);
  DWORD dwStyle = (DWORD)GetWindowLongPtrW(hWnd, GWL_STYLE);
  DWORD dwExStyle = (DWORD)GetWindowLongPtrW(hWnd, GWL_EXSTYLE);
  HMONITOR hMon = MonitorFromWindow(hWnd, MONITOR_DEFAULTTONEAREST);
  MONITORINFO stMi;
  RECT stWork = {0, 0, 1920, 1080};
  RECT stAdj = {0, 0, 0, 0};
  int iMaxWinH = 0;
  int iW = 0;
  int iH = 0;

  memset(&stMi, 0, sizeof(stMi));
  stMi.cbSize = (DWORD)sizeof(stMi);
  if ((NULL != hMon) && GetMonitorInfoW(hMon, &stMi))
  {
    stWork = stMi.rcWork;
  }
  else
  {
    (void)SystemParametersInfoW(SPI_GETWORKAREA, 0u, &stWork, 0u);
  }
  stAdj.right = MulDiv(AF_WIN_UI_CLIENT_W, (int)uDpi, 96);
  stAdj.bottom = MulDiv(g_stLay.i32ContentH, (int)uDpi, 96);
  (void)AdjustWindowRectExForDpi(&stAdj, dwStyle, FALSE, dwExStyle, uDpi);
  iW = stAdj.right - stAdj.left;
  iH = stAdj.bottom - stAdj.top;
  iMaxWinH = (stWork.bottom - stWork.top) - MulDiv(36, (int)uDpi, 96);
  if ((iMaxWinH > 320) && (iH > iMaxWinH))
  {
    iH = iMaxWinH;
  }
  if (bCenter)
  {
    int iX = stWork.left + ((stWork.right - stWork.left - iW) / 2);
    int iY = stWork.top + ((stWork.bottom - stWork.top - iH) / 2);
    (void)SetWindowPos(hWnd, NULL, iX, iY, iW, iH, SWP_NOZORDER | SWP_NOACTIVATE);
  }
  else
  {
    (void)SetWindowPos(hWnd, NULL, 0, 0, iW, iH, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  }
  af_win_ui_compute_layout(&g_stUi, AF_WIN_UI_CLIENT_W, af__wnd_view_h_dip(hWnd), &g_stLay);
  af__wnd_clamp_scroll(hWnd);
}

static void af__wnd_refresh_all(bool_t bReprobe, bool_t bCenter)
{
  wchar_t awcTitle[64];
  af_menu_snap_st stSnap;

  g_stUi.bZh = af_shell_lang_is_zh();
  af_win_tray_get_snap(&stSnap);
  if (0u != stSnap.u32ActiveDispId)
  {
    g_u32ActiveDispId = stSnap.u32ActiveDispId;
  }
  if (bReprobe)
  {
    af_win_ui_probe_sys(&g_stUi.stSys, g_u32ActiveDispId);
  }
  else
  {
    g_stUi.stSys.u32ActiveDispId = g_u32ActiveDispId;
    g_stUi.stSys.bAutostart = af_win_tray_is_autostart();
  }
  if (NULL == g_hWnd)
  {
    return;
  }
  af__wnd_u8_to_w(g_stUi.bZh ? "Afar 状态与配对" : "Afar Status & Pairing", awcTitle, 64u);
  (void)SetWindowTextW(g_hWnd, awcTitle);
  af_win_ui_compute_layout(&g_stUi, AF_WIN_UI_CLIENT_W, af__wnd_view_h_dip(g_hWnd), &g_stLay);
  af__wnd_sync_size(g_hWnd, bCenter);
  (void)InvalidateRect(g_hWnd, NULL, FALSE);
}

/* ============================ 交互事件与原生显示器菜单 ============================ */

static void af__wnd_show_disp_popup(HWND hWnd)
{
  HMENU hMenu = CreatePopupMenu();
  UINT uDpi = af__wnd_dpi(hWnd);
  POINT stPt;
  uint32 i = 0u;
  UINT uPick = 0u;

  if (NULL == hMenu)
  {
    return;
  }
  g_u32PopupDispCnt = 0u;
  if (0u == g_stUi.stSys.u32DispCnt)
  {
    (void)AppendMenuW(hMenu, MF_STRING | MF_GRAYED, 0u,
                      g_stUi.bZh ? L"未检测到显示器" : L"No displays detected");
  }
  else
  {
    for (i = 0u; (i < g_stUi.stSys.u32DispCnt) && (i < AF_DISP_MAX); i++)
    {
      char acLbl[128];
      wchar_t awcLbl[128];
      bool_t bAct = ((0u != g_u32ActiveDispId)
                         ? (g_stUi.stSys.astDisps[i].u32Id == g_u32ActiveDispId)
                         : (0u == i))
                        ? DM_TRUE
                        : DM_FALSE;
      g_au32PopupDisps[i] = g_stUi.stSys.astDisps[i].u32Id;
      g_u32PopupDispCnt = i + 1u;
      af_win_ui_disp_label(&g_stUi.stSys.astDisps[i], i, g_stUi.bZh, acLbl, sizeof(acLbl));
      af__wnd_u8_to_w(acLbl, awcLbl, 128u);
      (void)AppendMenuW(hMenu, MF_STRING | (bAct ? MF_CHECKED : MF_UNCHECKED),
                        (UINT_PTR)(IDM_WND_DISP_BASE + i), awcLbl);
    }
  }
  stPt.x = MulDiv(g_stLay.stDispBtnRc.left, (int)uDpi, 96);
  stPt.y = MulDiv(g_stLay.stDispBtnRc.bottom - g_stUi.i32ScrollDip + 2, (int)uDpi, 96);
  (void)ClientToScreen(hWnd, &stPt);
  uPick = (UINT)TrackPopupMenuEx(hMenu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD, stPt.x,
                                 stPt.y, hWnd, NULL);
  (void)DestroyMenu(hMenu);
  if ((uPick >= IDM_WND_DISP_BASE) && (uPick < (IDM_WND_DISP_BASE + g_u32PopupDispCnt)))
  {
    uint32 u32Id = g_au32PopupDisps[uPick - IDM_WND_DISP_BASE];
    g_u32ActiveDispId = u32Id;
    g_stUi.stSys.u32ActiveDispId = u32Id;
    af__wnd_post_ui_action(AF_MENU_SELECT_DISP, u32Id);
    (void)InvalidateRect(hWnd, NULL, FALSE);
  }
}

static void af__wnd_exec_hit(HWND hWnd, const af_win_hit_rect_st *pstHit)
{
  if (AF_HIT_PAIR_TOGGLE == pstHit->eKind)
  {
    bool_t bOpen =
        ((g_stUi.stView.u64PairLeft > 0u) && ('\0' != g_stUi.stView.acCode[0])) ? DM_TRUE : DM_FALSE;
    af__wnd_post_setup_json(bOpen ? "{\"cmd\":\"pair_close\"}" : "{\"cmd\":\"pair_open\"}");
  }
  else if (AF_HIT_PAIR_ROTATE == pstHit->eKind)
  {
    af__wnd_post_setup_json("{\"cmd\":\"pair_close\"}");
    af__wnd_post_setup_json("{\"cmd\":\"pair_open\"}");
  }
  else if (AF_HIT_DEV_DISCONNECT == pstHit->eKind)
  {
    af__wnd_post_ui_action(AF_MENU_DISCONNECT, 0u);
  }
  else if (AF_HIT_DEV_UNPAIR == pstHit->eKind)
  {
    if ((pstHit->i32Index >= 0) && ((uint32)pstHit->i32Index < g_stUi.stView.u32DevCnt))
    {
      const af_win_dev_item_st *pstD = &g_stUi.stView.astDevs[pstHit->i32Index];
      snprintf(g_stUi.acModalDevId, sizeof(g_stUi.acModalDevId), "%s", pstD->acId);
      snprintf(g_stUi.acModalDevName, sizeof(g_stUi.acModalDevName), "%s", pstD->acName);
      g_stUi.bModalOpen = DM_TRUE;
      af_win_ui_compute_layout(&g_stUi, AF_WIN_UI_CLIENT_W, af__wnd_view_h_dip(hWnd), &g_stLay);
      (void)InvalidateRect(hWnd, NULL, FALSE);
    }
  }
  else if (AF_HIT_MODAL_YES == pstHit->eKind)
  {
    char acJson[128];
    snprintf(acJson, sizeof(acJson), "{\"cmd\":\"unpair\",\"id\":\"%s\"}", g_stUi.acModalDevId);
    g_stUi.bModalOpen = DM_FALSE;
    af__wnd_post_setup_json(acJson);
    af_win_ui_compute_layout(&g_stUi, AF_WIN_UI_CLIENT_W, af__wnd_view_h_dip(hWnd), &g_stLay);
    (void)InvalidateRect(hWnd, NULL, FALSE);
  }
  else if (AF_HIT_MODAL_NO == pstHit->eKind)
  {
    g_stUi.bModalOpen = DM_FALSE;
    af_win_ui_compute_layout(&g_stUi, AF_WIN_UI_CLIENT_W, af__wnd_view_h_dip(hWnd), &g_stLay);
    (void)InvalidateRect(hWnd, NULL, FALSE);
  }
  else if (AF_HIT_ELEVATE == pstHit->eKind)
  {
    (void)af_win_tray_relaunch_elevated();
  }
  else if (AF_HIT_DISP_SELECT == pstHit->eKind)
  {
    af__wnd_show_disp_popup(hWnd);
  }
  else if (AF_HIT_AUTOSTART == pstHit->eKind)
  {
    af_win_tray_toggle_autostart();
    g_stUi.stSys.bAutostart = af_win_tray_is_autostart();
    (void)InvalidateRect(hWnd, NULL, FALSE);
  }
  else if (AF_HIT_REFRESH == pstHit->eKind)
  {
    af__wnd_post_setup_json("{\"cmd\":\"ready\"}");
    af__wnd_refresh_all(DM_TRUE, DM_FALSE);
  }
}

static int32 af__wnd_hit_from_lparam(HWND hWnd, LPARAM lParam)
{
  UINT uDpi = af__wnd_dpi(hWnd);
  int32 iDipX = MulDiv(GET_X_LPARAM(lParam), 96, (int)uDpi);
  int32 iDipY = MulDiv(GET_Y_LPARAM(lParam), 96, (int)uDpi);

  if (!g_stUi.bModalOpen)
  {
    iDipY += g_stUi.i32ScrollDip;
  }
  return af_win_ui_hit_test(&g_stLay, iDipX, iDipY, g_stUi.bModalOpen);
}

static void af__wnd_paint(HWND hWnd)
{
  PAINTSTRUCT stPs;
  HDC hDc = BeginPaint(hWnd, &stPs);
  RECT stCl;
  int iW = 0;
  int iH = 0;
  BITMAPINFO stBi;
  void *pvBits = NULL;
  HDC hMemDc = NULL;
  HBITMAP hBmp = NULL;
  HGDIOBJ hOld = NULL;

  if ((NULL == hDc) || (!GetClientRect(hWnd, &stCl)))
  {
    (void)EndPaint(hWnd, &stPs);
    return;
  }
  iW = stCl.right - stCl.left;
  iH = stCl.bottom - stCl.top;
  if ((iW > 0) && (iH > 0))
  {
    memset(&stBi, 0, sizeof(stBi));
    stBi.bmiHeader.biSize = (DWORD)sizeof(BITMAPINFOHEADER);
    stBi.bmiHeader.biWidth = iW;
    stBi.bmiHeader.biHeight = -iH;
    stBi.bmiHeader.biPlanes = 1u;
    stBi.bmiHeader.biBitCount = 32u;
    stBi.bmiHeader.biCompression = BI_RGB;
    hMemDc = CreateCompatibleDC(hDc);
    hBmp = (NULL != hMemDc) ? CreateDIBSection(hMemDc, &stBi, DIB_RGB_COLORS, &pvBits, NULL, 0u)
                            : NULL;
    if (NULL != hBmp)
    {
      hOld = SelectObject(hMemDc, hBmp);
      af_win_draw_render(hMemDc, iW, iH, af__wnd_dpi(hWnd), &g_stUi, &g_stLay);
      (void)BitBlt(hDc, 0, 0, iW, iH, hMemDc, 0, 0, SRCCOPY);
      if (NULL != hOld) { (void)SelectObject(hMemDc, hOld); }
      (void)DeleteObject(hBmp);
    }
    if (NULL != hMemDc) { (void)DeleteDC(hMemDc); }
  }
  (void)EndPaint(hWnd, &stPs);
}

static void af__wnd_on_mousemove(HWND hWnd, LPARAM lParam)
{
  int32 iHit = af__wnd_hit_from_lparam(hWnd, lParam);

  if (!g_bTrackingMouse)
  {
    TRACKMOUSEEVENT stTme;
    memset(&stTme, 0, sizeof(stTme));
    stTme.cbSize = (DWORD)sizeof(stTme);
    stTme.dwFlags = TME_LEAVE;
    stTme.hwndTrack = hWnd;
    g_bTrackingMouse = TrackMouseEvent(&stTme) ? DM_TRUE : DM_FALSE;
  }
  if (iHit != g_stUi.i32HoverIdx)
  {
    g_stUi.i32HoverIdx = iHit;
    (void)InvalidateRect(hWnd, NULL, FALSE);
  }
}

static void af__wnd_on_lbuttonup(HWND hWnd, LPARAM lParam)
{
  int32 iHit = af__wnd_hit_from_lparam(hWnd, lParam);
  int32 iPressed = g_stUi.i32PressIdx;

  if (GetCapture() == hWnd)
  {
    (void)ReleaseCapture();
  }
  g_stUi.i32PressIdx = -1;
  (void)InvalidateRect(hWnd, NULL, FALSE);
  if ((iHit >= 0) && (iHit == iPressed) && ((uint32)iHit < g_stLay.u32HitCnt))
  {
    af__wnd_exec_hit(hWnd, &g_stLay.astHits[iHit]);
  }
  else if (g_stUi.bModalOpen && (iHit < 0) && (iPressed < 0))
  {
    g_stUi.bModalOpen = DM_FALSE;
    af_win_ui_compute_layout(&g_stUi, AF_WIN_UI_CLIENT_W, af__wnd_view_h_dip(hWnd), &g_stLay);
    (void)InvalidateRect(hWnd, NULL, FALSE);
  }
}

static void af__wnd_on_keydown(HWND hWnd, WPARAM wParam)
{
  if (VK_ESCAPE == wParam)
  {
    if (g_stUi.bModalOpen)
    {
      g_stUi.bModalOpen = DM_FALSE;
      af_win_ui_compute_layout(&g_stUi, AF_WIN_UI_CLIENT_W, af__wnd_view_h_dip(hWnd), &g_stLay);
      (void)InvalidateRect(hWnd, NULL, FALSE);
    }
    else
    {
      (void)PostMessageW(hWnd, WM_CLOSE, 0u, 0);
    }
  }
  else if (VK_F5 == wParam)
  {
    af__wnd_post_setup_json("{\"cmd\":\"ready\"}");
    af__wnd_refresh_all(DM_TRUE, DM_FALSE);
  }
}

static LRESULT CALLBACK af__wnd_proc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
  switch (uMsg)
  {
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT:
      af__wnd_paint(hWnd);
      return 0;
    case WM_SETCURSOR:
      if (HTCLIENT == LOWORD(lParam))
      {
        (void)SetCursor(LoadCursorW(NULL, (g_stUi.i32HoverIdx >= 0) ? (LPCWSTR)IDC_HAND
                                                                    : (LPCWSTR)IDC_ARROW));
        return TRUE;
      }
      return DefWindowProcW(hWnd, uMsg, wParam, lParam);
    case WM_MOUSEMOVE:
      af__wnd_on_mousemove(hWnd, lParam);
      return 0;
    case WM_MOUSELEAVE:
      g_bTrackingMouse = DM_FALSE;
      if (g_stUi.i32HoverIdx >= 0)
      {
        g_stUi.i32HoverIdx = -1;
        (void)InvalidateRect(hWnd, NULL, FALSE);
      }
      return 0;
    case WM_LBUTTONDOWN:
      g_stUi.i32PressIdx = af__wnd_hit_from_lparam(hWnd, lParam);
      (void)SetCapture(hWnd);
      (void)InvalidateRect(hWnd, NULL, FALSE);
      return 0;
    case WM_LBUTTONUP:
      af__wnd_on_lbuttonup(hWnd, lParam);
      return 0;
    case WM_MOUSEWHEEL:
      if (!g_stUi.bModalOpen)
      {
        g_stUi.i32ScrollDip -= (GET_WHEEL_DELTA_WPARAM(wParam) / 3);
        af__wnd_clamp_scroll(hWnd);
        (void)InvalidateRect(hWnd, NULL, FALSE);
      }
      return 0;
    case WM_KEYDOWN:
      af__wnd_on_keydown(hWnd, wParam);
      return 0;
    case WM_DPICHANGED:
      af__wnd_sync_size(hWnd, DM_FALSE);
      (void)InvalidateRect(hWnd, NULL, FALSE);
      return 0;
    case WM_TIMER:
      if ((IDT_PROBE_REFRESH == wParam) && atomic_load(&g_bWinVisible))
      {
        af_win_ui_probe_sys(&g_stUi.stSys, g_u32ActiveDispId);
        af_win_ui_compute_layout(&g_stUi, AF_WIN_UI_CLIENT_W, af__wnd_view_h_dip(hWnd), &g_stLay);
        (void)InvalidateRect(hWnd, NULL, FALSE);
      }
      return 0;
    case WM_CLOSE:
      (void)KillTimer(hWnd, IDT_PROBE_REFRESH);
      g_stUi.bModalOpen = DM_FALSE;
      (void)ShowWindow(hWnd, SW_HIDE);
      atomic_store(&g_bWinVisible, DM_FALSE);
      af__wnd_post_setup_json("{\"cmd\":\"close\"}");
      return 0;
    default:
      return DefWindowProcW(hWnd, uMsg, wParam, lParam);
  }
}

/* ============================ 窗口创建、销毁与 UI 线程投递 ============================ */

static HICON af__wnd_load_icon(HINSTANCE hInst, int iCx, int iCy)
{
  HICON hIcon = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_AFAR_APP), IMAGE_ICON,
                                  (iCx > 0) ? iCx : 0, (iCy > 0) ? iCy : 0,
                                  LR_DEFAULTCOLOR | LR_SHARED);

  if (NULL == hIcon) { hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_AFAR_APP)); }
  if (NULL == hIcon) { hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION); }
  return hIcon;
}

static void af__wnd_ensure_created(void)
{
  HINSTANCE hInst = GetModuleHandleW(NULL);
  HICON hIconBig = NULL;
  HICON hIconSm = NULL;
  WNDCLASSEXW stWc;

  if (NULL != g_hWnd)
  {
    return;
  }
  if (!g_bGdipStarted)
  {
    g_bGdipStarted = af_win_draw_startup();
  }
  g_stUi.i32HoverIdx = -1;
  g_stUi.i32PressIdx = -1;
  hIconBig = af__wnd_load_icon(hInst, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
  hIconSm = af__wnd_load_icon(hInst, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON));
  memset(&stWc, 0, sizeof(stWc));
  stWc.cbSize = (UINT)sizeof(stWc);
  stWc.style = CS_HREDRAW | CS_VREDRAW;
  stWc.lpfnWndProc = af__wnd_proc;
  stWc.hInstance = hInst;
  stWc.hIcon = hIconBig;
  stWc.hIconSm = hIconSm;
  stWc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
  stWc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
  stWc.lpszClassName = AF_WIN_WND_CLASS;
  (void)RegisterClassExW(&stWc);

  g_hWnd = CreateWindowExW(0u, AF_WIN_WND_CLASS, L"Afar",
                           WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, CW_USEDEFAULT,
                           CW_USEDEFAULT, AF_WIN_UI_CLIENT_W, 640, NULL, NULL, hInst, NULL);
  if (NULL != g_hWnd)
  {
    if (NULL != hIconBig) { (void)SendMessageW(g_hWnd, WM_SETICON, ICON_BIG, (LPARAM)hIconBig); }
    if (NULL != hIconSm) { (void)SendMessageW(g_hWnd, WM_SETICON, ICON_SMALL, (LPARAM)hIconSm); }
    af__wnd_apply_dwm_light(g_hWnd);
    af__wnd_refresh_all(DM_TRUE, DM_TRUE);
  }
}

static void af__wnd_destroy_on_ui(void *pvCtx)
{
  (void)pvCtx;
  atomic_store(&g_bWinVisible, DM_FALSE);
  if (NULL != g_hWnd)
  {
    (void)KillTimer(g_hWnd, IDT_PROBE_REFRESH);
    (void)DestroyWindow(g_hWnd);
    g_hWnd = NULL;
  }
  (void)UnregisterClassW(AF_WIN_WND_CLASS, GetModuleHandleW(NULL));
  if (g_bGdipStarted)
  {
    af_win_draw_shutdown();
    g_bGdipStarted = DM_FALSE;
  }
}

static void af__wnd_show_on_ui(void *pvCtx)
{
  bool_t bShow = (0u != (uintptr_t)pvCtx) ? DM_TRUE : DM_FALSE;

  if (bShow)
  {
    bool_t bWasCreated = (NULL != g_hWnd) ? DM_TRUE : DM_FALSE;
    af__wnd_ensure_created();
    if (NULL != g_hWnd)
    {
      g_stUi.i32HoverIdx = -1;
      g_stUi.i32PressIdx = -1;
      af__wnd_refresh_all(DM_TRUE, !bWasCreated);
      (void)SetTimer(g_hWnd, IDT_PROBE_REFRESH, 3000u, NULL);
      (void)ShowWindow(g_hWnd, SW_SHOWNORMAL);
      (void)SetForegroundWindow(g_hWnd);
      atomic_store(&g_bWinVisible, DM_TRUE);
    }
  }
  else
  {
    atomic_store(&g_bWinVisible, DM_FALSE);
    if (NULL != g_hWnd)
    {
      (void)KillTimer(g_hWnd, IDT_PROBE_REFRESH);
      g_stUi.bModalOpen = DM_FALSE;
      (void)ShowWindow(g_hWnd, SW_HIDE);
    }
  }
}

static void af__wnd_push_on_ui(void *pvCtx)
{
  char *pcCopy = (char *)pvCtx;

  if (NULL == pcCopy)
  {
    return;
  }
  af_win_ui_parse_view(pcCopy, &g_stUi.stView);
  dm_free_tag(pcCopy);
  if (NULL != g_hWnd)
  {
    af__wnd_refresh_all(DM_FALSE, DM_FALSE);
  }
}

static void af__wnd_refresh_lang_on_ui(void *pvCtx)
{
  (void)pvCtx;
  if (NULL != g_hWnd)
  {
    af__wnd_refresh_all(DM_FALSE, DM_FALSE);
  }
}

/* ============================ 内部联动与 af_shell_win.h 公开契约 ============================ */

void af_win_wnd_force_close_webview(void *pvWebView)
{
  (void)pvWebView;
}

void af_win_wnd_on_disp_changed(void)
{
  if ((NULL != g_hWnd) && atomic_load(&g_bWinVisible))
  {
    af__wnd_refresh_all(DM_TRUE, DM_FALSE);
  }
}

void af_win_wnd_on_menu_snap(const af_menu_snap_st *pstSnap)
{
  if ((NULL != pstSnap) && (0u != pstSnap->u32ActiveDispId))
  {
    g_u32ActiveDispId = pstSnap->u32ActiveDispId;
    if ((NULL != g_hWnd) && atomic_load(&g_bWinVisible))
    {
      af__wnd_refresh_all(DM_FALSE, DM_FALSE);
    }
  }
}

void af_shell_win_set_html_path(const char *pcPath)
{
  if (NULL == pcPath)
  {
    g_acHtmlPath[0] = '\0';
  }
  else
  {
    snprintf(g_acHtmlPath, sizeof(g_acHtmlPath), "%s", pcPath);
  }
}

void af_shell_win_show(bool_t bShow)
{
  void *pvArg = (void *)(uintptr_t)(bShow ? 1u : 0u);

  if (af_win_app_is_ui_thread())
  {
    af__wnd_show_on_ui(pvArg);
  }
  else
  {
    af_plat_run_on_main(af__wnd_show_on_ui, pvArg);
  }
}

void af_shell_win_push(const char *pcViewJson)
{
  size_t uLen = 0u;
  char *pcCopy = NULL;

  if (NULL == pcViewJson)
  {
    return;
  }
  if (af_win_app_is_ui_thread())
  {
    af_win_ui_parse_view(pcViewJson, &g_stUi.stView);
    if (NULL != g_hWnd)
    {
      af__wnd_refresh_all(DM_FALSE, DM_FALSE);
    }
    return;
  }
  uLen = strlen(pcViewJson) + 1u;
  pcCopy = (char *)dm_malloc_tag(uLen, DM_MEM_TAG_JSON);
  if (NULL != pcCopy)
  {
    memcpy(pcCopy, pcViewJson, uLen);
    af_plat_run_on_main(af__wnd_push_on_ui, pcCopy);
  }
}

void af_shell_win_destroy(void)
{
  if (af_win_app_is_ui_thread())
  {
    af__wnd_destroy_on_ui(NULL);
  }
  else
  {
    af_plat_run_on_main(af__wnd_destroy_on_ui, NULL);
  }
}

bool_t af_shell_win_is_visible(void)
{
  return atomic_load(&g_bWinVisible);
}

void af_shell_win_refresh_lang(void)
{
  if (af_win_app_is_ui_thread())
  {
    af__wnd_refresh_lang_on_ui(NULL);
  }
  else
  {
    af_plat_run_on_main(af__wnd_refresh_lang_on_ui, NULL);
  }
}
