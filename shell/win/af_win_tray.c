/**
 ******************************************************************************
 * @file    af_win_tray.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows 系统托盘图标、动态选屏菜单、开机自启与无竞态提权重启壳实现。
 ******************************************************************************
 */

#include "base/af_rt.h"
#include "af_modules.h"
#include "af_ui_ipc.h"
#include "plat/af_plat.h"
#include "af_shell_menu.h"
#include "af_shell_win.h"
#include "af_win_wnd_ui.h"

#include <windows.h>
#include <shellapi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WM_AF_TRAY_ICON     (WM_APP + 3u)
#define AF_TRAY_ICON_ID     1u
#define IDI_AFAR_APP        101u

#define IDM_OPEN_SETUP      1001u
#define IDM_PAIR_NEW        1002u
#define IDM_TOGGLE_CONN     1003u
#define IDM_AUTOSTART       1004u
#define IDM_ELEVATE         1005u
#define IDM_LANG_SYS        1006u
#define IDM_LANG_ZH         1007u
#define IDM_LANG_EN         1008u
#define IDM_QUIT            1009u
#define IDM_OPEN_CONTROLLER 1010u
#define IDM_DISP_BASE       1100u

#define AF_REG_APP_KEY      L"Software\\Afar"
#define AF_REG_RUN_KEY      L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define AF_REG_RUN_NAME     L"Afar"

extern HWND af_win_app_msg_hwnd(void);
extern bool_t af_win_app_is_ui_thread(void);
extern void af_win_app_request_quit(void);
extern HANDLE af_win_svc_stop_event(void);
extern void af_win_wnd_on_menu_snap(const af_menu_snap_st *pstSnap);
extern void af_win_open_controller(void);

static af_menu_snap_st g_stTraySnap;
static bool_t g_bTrayEnabled = DM_FALSE;
static bool_t g_bTrayAdded = DM_FALSE;
static bool_t g_bLangLoaded = DM_FALSE;
static bool_t g_bLastBalloonPaired = DM_FALSE;
static char g_acLangPref[8] = "";
static HICON g_hTrayIcon = NULL;
static bool_t g_bTrayIconOwned = DM_FALSE;
static uint32 g_au32MenuDisps[AF_DISP_MAX];
static uint32 g_u32MenuDispCnt = 0u;

/* ============================ UTF-8 / 语言 / 注册表辅助 ============================ */

static void af__tray_utf8_to_wide(const char *pcUtf8, wchar_t *pwcOut, size_t uCap)
{
  int iRc = 0;

  if ((NULL == pwcOut) || (0u == uCap))
  {
    return;
  }
  pwcOut[0] = L'\0';
  if ((NULL == pcUtf8) || ('\0' == pcUtf8[0]))
  {
    return;
  }
  iRc = MultiByteToWideChar(CP_UTF8, 0u, pcUtf8, -1, pwcOut, (int)uCap);
  if (iRc <= 0)
  {
    pwcOut[uCap - 1u] = L'\0';
  }
}

static void af__lang_load_once(void)
{
  HKEY hKey = NULL;
  wchar_t awcBuf[16];
  DWORD dwType = 0u;
  DWORD dwSz = sizeof(awcBuf);

  if (g_bLangLoaded)
  {
    return;
  }
  g_bLangLoaded = DM_TRUE;
  g_acLangPref[0] = '\0';
  if (ERROR_SUCCESS != RegOpenKeyExW(HKEY_CURRENT_USER, AF_REG_APP_KEY, 0u, KEY_READ, &hKey))
  {
    return;
  }
  memset(awcBuf, 0, sizeof(awcBuf));
  if ((ERROR_SUCCESS == RegQueryValueExW(hKey, L"Lang", NULL, &dwType, (LPBYTE)awcBuf, &dwSz)) &&
      (REG_SZ == dwType))
  {
    if (0 == wcscmp(awcBuf, L"zh"))
    {
      snprintf(g_acLangPref, sizeof(g_acLangPref), "zh");
    }
    else if (0 == wcscmp(awcBuf, L"en"))
    {
      snprintf(g_acLangPref, sizeof(g_acLangPref), "en");
    }
  }
  (void)RegCloseKey(hKey);
}

bool_t af_shell_lang_is_zh(void)
{
  af__lang_load_once();
  if (0 == strcmp(g_acLangPref, "zh"))
  {
    return DM_TRUE;
  }
  if (0 == strcmp(g_acLangPref, "en"))
  {
    return DM_FALSE;
  }
  return (LANG_CHINESE == PRIMARYLANGID(GetUserDefaultUILanguage())) ? DM_TRUE : DM_FALSE;
}

void af_shell_lang_set(const char *pcLang)
{
  HKEY hKey = NULL;
  const wchar_t *pwcVal = L"";

  g_bLangLoaded = DM_TRUE;
  if ((NULL != pcLang) && (0 == strcmp(pcLang, "zh")))
  {
    snprintf(g_acLangPref, sizeof(g_acLangPref), "zh");
    pwcVal = L"zh";
  }
  else if ((NULL != pcLang) && (0 == strcmp(pcLang, "en")))
  {
    snprintf(g_acLangPref, sizeof(g_acLangPref), "en");
    pwcVal = L"en";
  }
  else
  {
    g_acLangPref[0] = '\0';
    pwcVal = L"";
  }
  if (ERROR_SUCCESS == RegCreateKeyExW(HKEY_CURRENT_USER, AF_REG_APP_KEY, 0u, NULL, 0u,
                                       KEY_WRITE, NULL, &hKey, NULL))
  {
    if (L'\0' == pwcVal[0])
    {
      (void)RegDeleteValueW(hKey, L"Lang");
    }
    else
    {
      DWORD dwBytes = (DWORD)((wcslen(pwcVal) + 1u) * sizeof(wchar_t));
      (void)RegSetValueExW(hKey, L"Lang", 0u, REG_SZ, (const BYTE *)pwcVal, dwBytes);
    }
    (void)RegCloseKey(hKey);
  }
}

static bool_t af__autostart_is_enabled(void)
{
  HKEY hKey = NULL;
  wchar_t awcVal[AF_PATH_MAX];
  DWORD dwType = 0u;
  DWORD dwSz = sizeof(awcVal);
  bool_t bOn = DM_FALSE;

  if (ERROR_SUCCESS == RegOpenKeyExW(HKEY_CURRENT_USER, AF_REG_RUN_KEY, 0u, KEY_READ, &hKey))
  {
    if ((ERROR_SUCCESS == RegQueryValueExW(hKey, AF_REG_RUN_NAME, NULL, &dwType, (LPBYTE)awcVal,
                                           &dwSz)) &&
        (REG_SZ == dwType) && (L'\0' != awcVal[0]))
    {
      bOn = DM_TRUE;
    }
    (void)RegCloseKey(hKey);
  }
  return bOn;
}

static void af__autostart_toggle(void)
{
  HKEY hKey = NULL;
  bool_t bEnable = af__autostart_is_enabled() ? DM_FALSE : DM_TRUE;

  if (ERROR_SUCCESS != RegCreateKeyExW(HKEY_CURRENT_USER, AF_REG_RUN_KEY, 0u, NULL, 0u,
                                       KEY_WRITE, NULL, &hKey, NULL))
  {
    return;
  }
  if (!bEnable)
  {
    (void)RegDeleteValueW(hKey, AF_REG_RUN_NAME);
  }
  else
  {
    char acExe[AF_PATH_MAX];
    wchar_t awcExe[AF_PATH_MAX];
    wchar_t awcCmd[AF_PATH_MAX + 16u];
    if (DM_SUCCESS == af_plat_exe_path(acExe, sizeof(acExe)))
    {
      DWORD dwBytes = 0u;
      af__tray_utf8_to_wide(acExe, awcExe, AF_PATH_MAX);
      (void)swprintf(awcCmd, AF_PATH_MAX + 16u, L"\"%ls\" run", awcExe);
      dwBytes = (DWORD)((wcslen(awcCmd) + 1u) * sizeof(wchar_t));
      (void)RegSetValueExW(hKey, AF_REG_RUN_NAME, 0u, REG_SZ, (const BYTE *)awcCmd, dwBytes);
    }
  }
  (void)RegCloseKey(hKey);
}

bool_t af_win_tray_is_autostart(void)
{
  return af__autostart_is_enabled();
}

void af_win_tray_toggle_autostart(void)
{
  af__autostart_toggle();
}

bool_t af_win_tray_relaunch_elevated(void)
{
  char acExe[AF_PATH_MAX];
  wchar_t awcExe[AF_PATH_MAX];
  wchar_t awcArgs[64];
  HINSTANCE hRes = NULL;

  if (af_plat_is_elevated())
  {
    return DM_FALSE;
  }
  if (DM_SUCCESS != af_plat_exe_path(acExe, sizeof(acExe)))
  {
    return DM_FALSE;
  }
  af__tray_utf8_to_wide(acExe, awcExe, AF_PATH_MAX);
  (void)swprintf(awcArgs, sizeof(awcArgs) / sizeof(awcArgs[0]), L"run --wait-pid %lu",
                 (unsigned long)GetCurrentProcessId());
  /* m1 闭环：先以 runas 拉起带 --wait-pid 的新实例，仅 UAC 放行(>32)才退旧实例 */
  hRes = ShellExecuteW(NULL, L"runas", awcExe, awcArgs, NULL, SW_SHOWNORMAL);
  if ((INT_PTR)hRes > 32)
  {
    af_win_app_request_quit();
    return DM_TRUE;
  }
  return DM_FALSE;
}

/* ============================ 托盘图标加载与管理 ============================ */

static void af__ensure_icons(void)
{
  HINSTANCE hInst = GetModuleHandleW(NULL);
  int iCx = GetSystemMetrics(SM_CXSMICON);
  int iCy = GetSystemMetrics(SM_CYSMICON);

  if (NULL != g_hTrayIcon)
  {
    return;
  }
  g_hTrayIcon = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_AFAR_APP), IMAGE_ICON,
                                  (iCx > 0) ? iCx : 16, (iCy > 0) ? iCy : 16,
                                  LR_DEFAULTCOLOR);
  if (NULL != g_hTrayIcon)
  {
    g_bTrayIconOwned = DM_TRUE;
    return;
  }
  g_hTrayIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_AFAR_APP));
  if (NULL == g_hTrayIcon)
  {
    g_hTrayIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
  }
  g_bTrayIconOwned = DM_FALSE;
}

static void af__tr_status_line(const char *pcLine, bool_t bZh, char *pcOut, size_t uCap)
{
  unsigned uCnt = 0u;

  if (bZh)
  {
    snprintf(pcOut, uCap, "%s", ((NULL != pcLine) && ('\0' != pcLine[0])) ? pcLine : "未连接");
    return;
  }
  if ((NULL == pcLine) || ('\0' == pcLine[0]) || (0 == strcmp(pcLine, "未连接")))
  {
    snprintf(pcOut, uCap, "Not Connected");
  }
  else if (0 == strncmp(pcLine, "正在直连显示到 ", 22u))
  {
    snprintf(pcOut, uCap, "Streaming to %s", pcLine + 22u);
  }
  else if (0 == strncmp(pcLine, "正在显示到 ", 16u))
  {
    snprintf(pcOut, uCap, "Showing on %s", pcLine + 16u);
  }
  else if (0 == strncmp(pcLine, "正在连接", 12u))
  {
    snprintf(pcOut, uCap, "Connecting...");
  }
  else if (0 == strcmp(pcLine, "需要处理"))
  {
    snprintf(pcOut, uCap, "Needs Attention");
  }
  else if (0 == strcmp(pcLine, "已就绪，未连接"))
  {
    snprintf(pcOut, uCap, "Ready - Not Connected");
  }
  else if (1 == sscanf(pcLine, "还有 %u 项待配置", &uCnt))
  {
    snprintf(pcOut, uCap, "%u setup item(s) left", uCnt);
  }
  else if (1 == sscanf(pcLine, "已就绪，附近有 %u 台 iPad", &uCnt))
  {
    snprintf(pcOut, uCap, "Ready - %u iPad(s) nearby", uCnt);
  }
  else
  {
    snprintf(pcOut, uCap, "%s", pcLine);
  }
}

static void af__tray_apply_icon_and_tip(DWORD dwMsg)
{
  HWND hWnd = af_win_app_msg_hwnd();
  NOTIFYICONDATAW stNid;
  char acStatus[96];
  char acTip[128];

  if (NULL == hWnd)
  {
    return;
  }
  af__ensure_icons();
  memset(&stNid, 0, sizeof(stNid));
  stNid.cbSize = sizeof(stNid);
  stNid.hWnd = hWnd;
  stNid.uID = AF_TRAY_ICON_ID;
  stNid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
  stNid.uCallbackMessage = WM_AF_TRAY_ICON;
  stNid.hIcon = g_hTrayIcon;
  af__tr_status_line(g_stTraySnap.acStatusLine, af_shell_lang_is_zh(), acStatus, sizeof(acStatus));
  snprintf(acTip, sizeof(acTip), "Afar - %s", acStatus);
  af__tray_utf8_to_wide(acTip, stNid.szTip, sizeof(stNid.szTip) / sizeof(stNid.szTip[0]));
  if (Shell_NotifyIconW(dwMsg, &stNid))
  {
    if (NIM_ADD == dwMsg)
    {
      g_bTrayAdded = DM_TRUE;
    }
  }
}

/* ============================ 右键菜单与命令分发 ============================ */

static void af__post_ui_action(af_menu_act_et eAct, bool_t bVal, uint32 u32Val)
{
  af_ui_action_msg_st stMsg;

  memset(&stMsg, 0, sizeof(stMsg));
  stMsg.eAct = eAct;
  stMsg.bVal = bVal;
  stMsg.u32Val = u32Val;
  (void)af_rt_post_async(AF_LINK_UI_ACTION, &stMsg, (uint32)sizeof(stMsg));
}

static HMENU af__build_disp_submenu(bool_t bZh)
{
  HMENU hSub = CreatePopupMenu();
  af_disp_info_st astDisps[AF_DISP_MAX];
  uint32 u32Cnt = 0u;
  uint32 i = 0u;

  g_u32MenuDispCnt = 0u;
  if (NULL == hSub)
  {
    return NULL;
  }
  u32Cnt = af_plat_disp_online(astDisps, AF_DISP_MAX);
  if (0u == u32Cnt)
  {
    (void)AppendMenuW(hSub, MF_STRING | MF_GRAYED, 0u,
                      bZh ? L"未检测到显示器" : L"No displays detected");
    return hSub;
  }
  for (i = 0u; (i < u32Cnt) && (i < AF_DISP_MAX); i++)
  {
    char acLabel[128];
    wchar_t awcLabel[128];
    uint32 u32W = (astDisps[i].stCur.u32Pw > 0u) ? astDisps[i].stCur.u32Pw : astDisps[i].stCur.u32W;
    uint32 u32H = (astDisps[i].stCur.u32Ph > 0u) ? astDisps[i].stCur.u32Ph : astDisps[i].stCur.u32H;
    bool_t bActive = ((0u != g_stTraySnap.u32ActiveDispId)
                          ? (astDisps[i].u32Id == g_stTraySnap.u32ActiveDispId)
                          : (0u == i))
                         ? DM_TRUE
                         : DM_FALSE;
    UINT uFlags = MF_STRING | (bActive ? MF_CHECKED : MF_UNCHECKED);
    g_au32MenuDisps[i] = astDisps[i].u32Id;
    g_u32MenuDispCnt = i + 1u;
    snprintf(acLabel, sizeof(acLabel),
             bZh ? "显示器 %u (%ux%u)%s" : "Display %u (%ux%u)%s",
             (unsigned)(i + 1u), (unsigned)u32W, (unsigned)u32H,
             (0u == i) ? (bZh ? " [主屏]" : " [Primary]") : "");
    af__tray_utf8_to_wide(acLabel, awcLabel, sizeof(awcLabel) / sizeof(awcLabel[0]));
    (void)AppendMenuW(hSub, uFlags, (UINT_PTR)(IDM_DISP_BASE + i), awcLabel);
  }
  return hSub;
}

static HMENU af__build_lang_submenu(bool_t bZh)
{
  HMENU hSub = CreatePopupMenu();

  if (NULL == hSub)
  {
    return NULL;
  }
  af__lang_load_once();
  (void)AppendMenuW(hSub, MF_STRING | (('\0' == g_acLangPref[0]) ? MF_CHECKED : MF_UNCHECKED),
                    IDM_LANG_SYS, bZh ? L"跟随系统" : L"Follow System");
  (void)AppendMenuW(hSub, MF_STRING | ((0 == strcmp(g_acLangPref, "zh")) ? MF_CHECKED : MF_UNCHECKED),
                    IDM_LANG_ZH, L"中文");
  (void)AppendMenuW(hSub, MF_STRING | ((0 == strcmp(g_acLangPref, "en")) ? MF_CHECKED : MF_UNCHECKED),
                    IDM_LANG_EN, L"English");
  return hSub;
}

static void af__show_context_menu(void)
{
  HWND hWnd = af_win_app_msg_hwnd();
  HMENU hMenu = NULL;
  HMENU hDisp = NULL;
  HMENU hLang = NULL;
  POINT stPt;
  bool_t bZh = af_shell_lang_is_zh();
  bool_t bAdmin = af_plat_is_elevated();
  char acStatus[96];
  char acHeader[140];
  char acVer[64];
  wchar_t awcHeader[140];
  wchar_t awcVer[64];

  if (NULL == hWnd)
  {
    return;
  }
  hMenu = CreatePopupMenu();
  if (NULL == hMenu)
  {
    return;
  }
  af__tr_status_line(g_stTraySnap.acStatusLine, bZh, acStatus, sizeof(acStatus));
  snprintf(acHeader, sizeof(acHeader), "%s  [%s]", acStatus,
           bAdmin ? (bZh ? "管理员" : "Admin") : (bZh ? "普通权限" : "Standard"));
  af__tray_utf8_to_wide(acHeader, awcHeader, sizeof(awcHeader) / sizeof(awcHeader[0]));
  (void)AppendMenuW(hMenu, MF_STRING | MF_GRAYED, 0u, awcHeader);
  (void)AppendMenuW(hMenu, MF_SEPARATOR, 0u, NULL);

  (void)AppendMenuW(hMenu, MF_STRING, IDM_OPEN_CONTROLLER,
                    bZh ? L"打开主控台" : L"Open Controller");
  (void)SetMenuDefaultItem(hMenu, IDM_OPEN_CONTROLLER, FALSE);
  (void)AppendMenuW(hMenu, MF_STRING, IDM_OPEN_SETUP,
                    bZh ? L"打开状态与配对窗…" : L"Status & Pairing…");
  (void)AppendMenuW(hMenu, MF_STRING, IDM_PAIR_NEW,
                    bZh ? L"配对新 iPad…" : L"Pair New iPad…");
  if (g_stTraySnap.bShowing)
  {
    (void)AppendMenuW(hMenu, MF_STRING, IDM_TOGGLE_CONN,
                      bZh ? L"断开当前 iPad" : L"Disconnect iPad");
  }
  hDisp = af__build_disp_submenu(bZh);
  if (NULL != hDisp)
  {
    (void)AppendMenuW(hMenu, MF_POPUP, (UINT_PTR)hDisp,
                      bZh ? L"选择投屏显示器" : L"Select Display");
  }
  (void)AppendMenuW(hMenu, MF_SEPARATOR, 0u, NULL);

  (void)AppendMenuW(hMenu, MF_STRING | (af__autostart_is_enabled() ? MF_CHECKED : MF_UNCHECKED),
                    IDM_AUTOSTART, bZh ? L"开机自启动" : L"Launch at Startup");
  if (!bAdmin)
  {
    (void)AppendMenuW(hMenu, MF_STRING, IDM_ELEVATE,
                      bZh ? L"以管理员权限重启…" : L"Restart as Administrator…");
  }
  hLang = af__build_lang_submenu(bZh);
  if (NULL != hLang)
  {
    (void)AppendMenuW(hMenu, MF_POPUP, (UINT_PTR)hLang,
                      bZh ? L"语言 / Language" : L"Language / 语言");
  }
  (void)AppendMenuW(hMenu, MF_SEPARATOR, 0u, NULL);

  snprintf(acVer, sizeof(acVer), "Afar %s",
           ('\0' != g_stTraySnap.acVersion[0]) ? g_stTraySnap.acVersion : AF_VERSION);
  af__tray_utf8_to_wide(acVer, awcVer, sizeof(awcVer) / sizeof(awcVer[0]));
  (void)AppendMenuW(hMenu, MF_STRING | MF_GRAYED, 0u, awcVer);
  (void)AppendMenuW(hMenu, MF_STRING, IDM_QUIT, bZh ? L"退出" : L"Quit");

  (void)GetCursorPos(&stPt);
  (void)SetForegroundWindow(hWnd);
  (void)TrackPopupMenuEx(hMenu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, stPt.x, stPt.y, hWnd, NULL);
  (void)PostMessageW(hWnd, WM_NULL, 0u, 0);
  (void)DestroyMenu(hMenu);
}

static void af__tray_stop_service(void)
{
  SC_HANDLE hScm = NULL;
  SC_HANDLE hSvc = NULL;
  SERVICE_STATUS stSt;

  if (NULL == af_win_svc_stop_event()) { return; }
  hScm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
  if (NULL == hScm) { return; }
  hSvc = OpenServiceW(hScm, L"AfarService", SERVICE_STOP);
  if (NULL != hSvc)
  {
    memset(&stSt, 0, sizeof(stSt));
    (void)ControlService(hSvc, SERVICE_CONTROL_STOP, &stSt);
    (void)CloseServiceHandle(hSvc);
  }
  (void)CloseServiceHandle(hScm);
}

void af_win_tray_on_command(UINT uCmdId)
{
  if ((uCmdId >= IDM_DISP_BASE) && (uCmdId < (IDM_DISP_BASE + g_u32MenuDispCnt)))
  {
    uint32 u32Idx = (uint32)(uCmdId - IDM_DISP_BASE);
    af__post_ui_action(AF_MENU_SELECT_DISP, DM_FALSE, g_au32MenuDisps[u32Idx]);
    return;
  }
  switch (uCmdId)
  {
    case IDM_OPEN_CONTROLLER:
      af_win_open_controller();
      break;
    case IDM_OPEN_SETUP:
      af__post_ui_action(AF_MENU_OPEN_SETUP, DM_FALSE, 0u);
      break;
    case IDM_PAIR_NEW:
      af__post_ui_action(AF_MENU_PAIR_NEW, DM_FALSE, 0u);
      break;
    case IDM_TOGGLE_CONN:
      af__post_ui_action(g_stTraySnap.bShowing ? AF_MENU_DISCONNECT : AF_MENU_CONNECT, DM_FALSE, 0u);
      break;
    case IDM_AUTOSTART:
      af__autostart_toggle();
      break;
    case IDM_ELEVATE:
      (void)af_win_tray_relaunch_elevated();
      break;
    case IDM_LANG_SYS:
      af_shell_lang_set("");
      af_shell_menu_refresh_lang();
      af_shell_win_refresh_lang();
      break;
    case IDM_LANG_ZH:
      af_shell_lang_set("zh");
      af_shell_menu_refresh_lang();
      af_shell_win_refresh_lang();
      break;
    case IDM_LANG_EN:
      af_shell_lang_set("en");
      af_shell_menu_refresh_lang();
      af_shell_win_refresh_lang();
      break;
    case IDM_QUIT:
      af__tray_stop_service();
      af_win_app_request_quit();
      break;
    default:
      break;
  }
}

void af_win_tray_on_icon_msg(WPARAM wParam, LPARAM lParam)
{
  (void)wParam;
  if ((WM_RBUTTONUP == lParam) || (WM_CONTEXTMENU == lParam))
  {
    af__show_context_menu();
  }
  else if (WM_LBUTTONDBLCLK == lParam)
  {
    af_win_open_controller();
  }
  else if (NIN_BALLOONUSERCLICK == lParam)
  {
    if (g_bLastBalloonPaired)
    {
      af__post_ui_action(AF_MENU_NOTIFY_DEVICES, DM_FALSE, 0u);
    }
  }
}

void af_win_tray_on_taskbar_created(void)
{
  if (!g_bTrayEnabled) { return; }
  g_bTrayAdded = DM_FALSE;
  af__tray_apply_icon_and_tip(NIM_ADD);
}

bool_t af_win_tray_retry_add(void)
{
  if (!g_bTrayEnabled) { return DM_TRUE; }
  if (!g_bTrayAdded) { af__tray_apply_icon_and_tip(NIM_ADD); }
  return g_bTrayAdded;
}

void af_win_tray_show_balloon(const char *pcTitle, const char *pcBody, const char *pcTag)
{
  HWND hWnd = af_win_app_msg_hwnd();
  NOTIFYICONDATAW stNid;

  if ((!g_bTrayAdded) || (NULL == hWnd))
  {
    return;
  }
  g_bLastBalloonPaired = ((NULL != pcTag) && (0 == strncmp(pcTag, "paired", 6u)))
                             ? DM_TRUE
                             : DM_FALSE;
  memset(&stNid, 0, sizeof(stNid));
  stNid.cbSize = sizeof(stNid);
  stNid.hWnd = hWnd;
  stNid.uID = AF_TRAY_ICON_ID;
  stNid.uFlags = NIF_INFO;
  stNid.dwInfoFlags = NIIF_INFO;
  af__tray_utf8_to_wide((NULL != pcTitle) ? pcTitle : "Afar", stNid.szInfoTitle,
                        sizeof(stNid.szInfoTitle) / sizeof(stNid.szInfoTitle[0]));
  af__tray_utf8_to_wide((NULL != pcBody) ? pcBody : "", stNid.szInfo,
                        sizeof(stNid.szInfo) / sizeof(stNid.szInfo[0]));
  (void)Shell_NotifyIconW(NIM_MODIFY, &stNid);
}

void af_win_tray_get_snap(af_menu_snap_st *pstOut)
{
  if (NULL != pstOut)
  {
    *pstOut = g_stTraySnap;
  }
}

void af_win_tray_quit_viewer(void)
{
  char acCfgDir[AF_PATH_MAX];
  char acDataDir[AF_PATH_MAX];
  char acResp[128];
  HANDLE hUserTok = NULL;

  acCfgDir[0] = '\0';
  acDataDir[0] = '\0';
  (void)af_plat_default_data_dir(acCfgDir, sizeof(acCfgDir));
  (void)af_win_query_session_user_token(&hUserTok);
  if ((DM_SUCCESS == af_win_resolve_viewer_data_dir(acCfgDir, hUserTok, acDataDir, sizeof(acDataDir))) &&
      ('\0' != acDataDir[0]) && (!af_win_path_is_systemprofile(acDataDir)))
  {
    af_rt_ipc_req_st stReq;
    memset(&stReq, 0, sizeof(stReq));
    stReq.pcDataDir = acDataDir;
    stReq.pcIpcName = "viewer";
    stReq.pcIface = "viewer.quit";
    stReq.u16OpID = AF_IPC_OP_VIEWER_QUIT;
    stReq.pcJsonBody = "{}";
    stReq.u32TimeoutMs = 300u;
    (void)af_rt_ipc_call(&stReq, acResp, sizeof(acResp));
  }
  if (NULL != hUserTok)
  {
    (void)CloseHandle(hUserTok);
  }
}

/* ============================ af_shell_menu.h 公开契约 ============================ */

static void af__menu_apply_snap_on_ui(void *pvCtx)
{
  af_menu_snap_st *pstCopy = (af_menu_snap_st *)pvCtx;

  if (NULL == pstCopy)
  {
    return;
  }
  g_stTraySnap = *pstCopy;
  dm_free_tag(pstCopy);
  if (g_bTrayEnabled) { af__tray_apply_icon_and_tip(g_bTrayAdded ? NIM_MODIFY : NIM_ADD); }
  af_win_wnd_on_menu_snap(&g_stTraySnap);
}

void af_shell_menu_init(void)
{
  memset(&g_stTraySnap, 0, sizeof(g_stTraySnap));
  g_stTraySnap.bPermSc = DM_TRUE;
  g_stTraySnap.bPermAx = DM_TRUE;
  snprintf(g_stTraySnap.acStatusLine, sizeof(g_stTraySnap.acStatusLine), "已就绪，未连接");
  snprintf(g_stTraySnap.acVersion, sizeof(g_stTraySnap.acVersion), "%s", AF_VERSION);
  g_bTrayEnabled = DM_TRUE;
  if (!g_bTrayAdded)
  {
    af__tray_apply_icon_and_tip(NIM_ADD);
  }
}

void af_shell_menu_update(const af_menu_snap_st *pstSnap)
{
  af_menu_snap_st *pstCopy = NULL;

  if (NULL == pstSnap)
  {
    return;
  }
  if (af_win_app_is_ui_thread())
  {
    g_stTraySnap = *pstSnap;
    if (g_bTrayEnabled) { af__tray_apply_icon_and_tip(g_bTrayAdded ? NIM_MODIFY : NIM_ADD); }
    af_win_wnd_on_menu_snap(&g_stTraySnap);
    return;
  }
  pstCopy = (af_menu_snap_st *)dm_calloc_tag(1u, sizeof(*pstCopy), AF_TAG_JSON);
  if (NULL != pstCopy)
  {
    *pstCopy = *pstSnap;
    af_plat_run_on_main(af__menu_apply_snap_on_ui, pstCopy);
  }
}

void af_shell_menu_destroy(void)
{
  HWND hWnd = af_win_app_msg_hwnd();

  if (g_bTrayAdded && (NULL != hWnd))
  {
    NOTIFYICONDATAW stNid;
    memset(&stNid, 0, sizeof(stNid));
    stNid.cbSize = sizeof(stNid);
    stNid.hWnd = hWnd;
    stNid.uID = AF_TRAY_ICON_ID;
    (void)Shell_NotifyIconW(NIM_DELETE, &stNid);
  }
  g_bTrayAdded = DM_FALSE;
  g_bTrayEnabled = DM_FALSE;
  if (NULL != g_hTrayIcon)
  {
    if (g_bTrayIconOwned)
    {
      (void)DestroyIcon(g_hTrayIcon);
    }
    g_hTrayIcon = NULL;
    g_bTrayIconOwned = DM_FALSE;
  }
}

void af_shell_menu_trigger_quit(void)
{
  af_win_app_request_quit();
}

void af_shell_menu_refresh_lang(void)
{
  if (g_bTrayAdded)
  {
    af__tray_apply_icon_and_tip(NIM_MODIFY);
  }
}
