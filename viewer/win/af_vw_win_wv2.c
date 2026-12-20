/**
 * @file    af_vw_win_wv2.c
 * @brief   Windows 控端 WebView2 运行时动态探测、缺失引导弹窗、异步控制器创建与双向 JS 桥接。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "vw_win_app"

#include "af_vw_win_internal.h"
#include "base/af_json.h"

#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <stdio.h>
#include <string.h>

#define AF_VW_WV2_URL       L"https://developer.microsoft.com/microsoft-edge/webview2/"
#define AF_VW_CON_URL       L"https://afar.local/index.html"
#define AF_VW_REQ_RING_SZ   64u
#define AF_VW_TD_BTN_DL     1001
#define AF_VW_TD_BTN_CANCEL 1002

typedef HRESULT(STDAPICALLTYPE *af_wv2_ver_fn)(LPCWSTR pwcDir, LPWSTR *ppwcVer);
typedef HRESULT(STDAPICALLTYPE *af_wv2_env_fn)(LPCWSTR pwcDir, LPCWSTR pwcUserData,
                                               IUnknown *pOpts, IAfWv2EnvDone *pDone);
typedef HRESULT(WINAPI *af_td_indirect_fn)(const TASKDIALOGCONFIG *pCfg, int *pnBtn, int *pnRadio,
                                           BOOL *pfVerif);

static const GUID kAfIidWv2_3 = {0xa0d6df20u, 0x3b92u, 0x416du, {0xaau, 0x0cu, 0x43u, 0x7au, 0x9cu, 0x72u, 0x78u, 0x57u}};
static const GUID kAfIidWv2Ctrl2 = {0xc979903eu, 0xd4cau, 0x4228u, {0x92u, 0xebu, 0x47u, 0xeeu, 0x3fu, 0xa9u, 0x6eu, 0xabu}};
static const GUID kAfIidWv2EnvDone = {0x4e8a3389u, 0xc9d8u, 0x4bd2u, {0xb6u, 0xb5u, 0x12u, 0x4fu, 0xeeu, 0x6cu, 0xc1u, 0x4du}};
static const GUID kAfIidWv2CtrlDone = {0x6c4819f3u, 0xc9b7u, 0x4260u, {0x81u, 0x27u, 0xc9u, 0xf5u, 0xbdu, 0xe7u, 0xf6u, 0x8cu}};
static const GUID kAfIidWv2MsgHandler = {0x57213f19u, 0x00e6u, 0x49fau, {0x8eu, 0x07u, 0x89u, 0x8eu, 0xa0u, 0x1eu, 0xcbu, 0xd2u}};

typedef struct af__eval_msg { bool_t bHud; wchar_t *pwcJs; } af__eval_msg_st;
typedef struct af__reply_msg { uint64 u64ReqId; bool_t bHud; wchar_t *pwcJson; } af__reply_msg_st;
typedef struct af__req_route { uint64 u64NativeId, u64JsId; bool_t bHud, bUsed; } af__req_route_st;
typedef struct af__wv2_cb { const void *lpVtbl; _Atomic LONG lRef; bool_t bFromHud; } af__wv2_cb_st;

typedef struct af__win_wv2_ctx {
  bool_t bConMaximized, bEnvCreating, bDlgShown;
  HMODULE hWv2Mod;
  af_wv2_ver_fn pfWv2Ver;
  af_wv2_env_fn pfWv2Env;
  IAfWv2Env *pWvEnv;
  IAfWv2Ctrl *pConCtrl, *pHudCtrl;
  IAfWv2CompCtrl *pHudComp;
  IAfWv2 *pConWv, *pHudWv;
  SRWLOCK stRouteLock;
  af__req_route_st astRoutes[AF_VW_REQ_RING_SZ];
  uint32 u32RouteHead;
  _Atomic uint64 a64NextReqId;
} af__win_wv2_ctx_st;

static af__win_wv2_ctx_st g_stWv2 = {.stRouteLock = SRWLOCK_INIT};

static bool_t af__is_zh_ui(void) {
  return (LANG_CHINESE == PRIMARYLANGID(GetUserDefaultUILanguage())) ? DM_TRUE : DM_FALSE;
}

IAfWv2Env *af_vw_win_wv2_env(void) { return g_stWv2.pWvEnv; }

void af_vw_win_wv2_init(void) {
  memset(&g_stWv2, 0, sizeof(g_stWv2));
  InitializeSRWLock(&g_stWv2.stRouteLock);
  atomic_init(&g_stWv2.a64NextReqId, 0ULL);
}

void af_vw_win_wv2_fini(void) {
  if (NULL != g_stWv2.pWvEnv) {
    g_stWv2.pWvEnv->lpVtbl->Release(g_stWv2.pWvEnv);
    g_stWv2.pWvEnv = NULL;
  }
  if (NULL != g_stWv2.hWv2Mod) {
    (void)FreeLibrary(g_stWv2.hWv2Mod);
    g_stWv2.hWv2Mod = NULL;
  }
}

void af_vw_win_wv2_reset_con_max(void) { g_stWv2.bConMaximized = DM_FALSE; }

/* ---- 1. WebView2Loader.dll 动态探测与缺失引导弹窗 ---- */

static bool_t af__probe_wv2_registry(dm_out char *pcVer, dm_in size_t uCap) {
  static const HKEY kRoots[3] = {HKEY_LOCAL_MACHINE, HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER};
  static const wchar_t *const kPaths[3] = {
      L"SOFTWARE\\WOW6432Node\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}",
      L"SOFTWARE\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}",
      L"Software\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}",
  };
  uint32 i = 0u;
  for (i = 0u; i < 3u; i++) {
    HKEY hKey = NULL;
    wchar_t awcVal[64];
    DWORD dwType = 0u, dwSz = (DWORD)sizeof(awcVal);
    if (ERROR_SUCCESS != RegOpenKeyExW(kRoots[i], kPaths[i], 0u, KEY_READ, &hKey)) { continue; }
    memset(awcVal, 0, sizeof(awcVal));
    if ((ERROR_SUCCESS == RegQueryValueExW(hKey, L"pv", NULL, &dwType, (LPBYTE)awcVal, &dwSz)) &&
        (REG_SZ == dwType) && (L'\0' != awcVal[0]) && (0 != wcscmp(awcVal, L"0.0.0.0"))) {
      (void)RegCloseKey(hKey);
      if ((NULL != pcVer) && (uCap > 0u)) { (void)af_vw_win_w_to_u8(awcVal, pcVer, uCap); }
      return DM_TRUE;
    }
    (void)RegCloseKey(hKey);
  }
  return DM_FALSE;
}

static bool_t af__ensure_wv2_loader(void) {
  if (NULL != g_stWv2.hWv2Mod) { return (NULL != g_stWv2.pfWv2Ver) ? DM_TRUE : DM_FALSE; }
  g_stWv2.hWv2Mod = LoadLibraryExW(
      L"WebView2Loader.dll", NULL, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (NULL == g_stWv2.hWv2Mod) { return DM_FALSE; }
  g_stWv2.pfWv2Ver = (af_wv2_ver_fn)(void *)GetProcAddress(
      g_stWv2.hWv2Mod, "GetAvailableCoreWebView2BrowserVersionString");
  g_stWv2.pfWv2Env = (af_wv2_env_fn)(void *)GetProcAddress(
      g_stWv2.hWv2Mod, "CreateCoreWebView2EnvironmentWithOptions");
  return ((NULL != g_stWv2.pfWv2Ver) && (NULL != g_stWv2.pfWv2Env)) ? DM_TRUE : DM_FALSE;
}

bool_t af_vw_win_probe_webview(dm_out char *pcVer, dm_in size_t uCap) {
  LPWSTR pwcVer = NULL;
  if ((NULL != pcVer) && (uCap > 0u)) { pcVer[0] = '\0'; }
  if (af__ensure_wv2_loader() && (NULL != g_stWv2.pfWv2Ver)) {
    HRESULT hr = g_stWv2.pfWv2Ver(NULL, &pwcVer);
    if (SUCCEEDED(hr) && (NULL != pwcVer) && (L'\0' != pwcVer[0])) {
      if ((NULL != pcVer) && (uCap > 0u)) { (void)af_vw_win_w_to_u8(pwcVer, pcVer, uCap); }
      CoTaskMemFree(pwcVer);
      return DM_TRUE;
    }
    if (NULL != pwcVer) { CoTaskMemFree(pwcVer); }
    return DM_FALSE;
  }
  return af__probe_wv2_registry(pcVer, uCap);
}

static void af__show_missing_wv2_dialog(dm_in HWND hOwner) {
  bool_t bZh = af__is_zh_ui();
  HMODULE hComCtl = LoadLibraryW(L"comctl32.dll");
  af_td_indirect_fn pfTd =
      (NULL != hComCtl) ? (af_td_indirect_fn)(void *)GetProcAddress(hComCtl, "TaskDialogIndirect") : NULL;
  int iBtn = AF_VW_TD_BTN_CANCEL;
  if (g_stWv2.bDlgShown) {
    if (NULL != hComCtl) { (void)FreeLibrary(hComCtl); }
    return;
  }
  g_stWv2.bDlgShown = DM_TRUE;
  if (NULL != pfTd) {
    TASKDIALOG_BUTTON astBtns[2] = {
        {AF_VW_TD_BTN_DL, bZh ? L"前往微软官方下载页" : L"Download from Microsoft"},
        {AF_VW_TD_BTN_CANCEL, bZh ? L"暂不打开" : L"Not Now"},
    };
    TASKDIALOGCONFIG stCfg;
    memset(&stCfg, 0, sizeof(stCfg));
    stCfg.cbSize = (UINT)sizeof(stCfg);
    stCfg.hwndParent = hOwner;
    stCfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    stCfg.pszWindowTitle = bZh ? L"需要安装 WebView2" : L"WebView2 Runtime Required";
    stCfg.pszMainIcon = TD_INFORMATION_ICON;
    stCfg.pszMainInstruction = bZh ? L"需要安装 Microsoft Edge WebView2 运行时以打开主控台"
                                   : L"Microsoft Edge WebView2 Runtime is required to open the Controller";
    stCfg.pszContent =
        bZh ? L"当前系统缺少 WebView2 运行时，暂无法打开主控台。本机仍可正常被其他设备连接，不影响托盘服务。"
            : L"WebView2 Runtime is missing. This PC can still be controlled via the system tray.";
    stCfg.cButtons = 2u; stCfg.pButtons = astBtns; stCfg.nDefaultButton = AF_VW_TD_BTN_DL;
    if (FAILED(pfTd(&stCfg, &iBtn, NULL, NULL))) { iBtn = AF_VW_TD_BTN_CANCEL; }
  } else {
    int iRes = MessageBoxW(
        hOwner,
        bZh ? L"需要安装 Microsoft Edge WebView2 运行时以打开主控台。是否前往微软官方下载页？"
            : L"Microsoft Edge WebView2 Runtime is required. Open the Microsoft download page?",
        bZh ? L"需要安装 WebView2" : L"WebView2 Runtime Required", MB_YESNO | MB_ICONINFORMATION);
    iBtn = (IDYES == iRes) ? AF_VW_TD_BTN_DL : AF_VW_TD_BTN_CANCEL;
  }
  if (NULL != hComCtl) { (void)FreeLibrary(hComCtl); }
  if (AF_VW_TD_BTN_DL == iBtn) { (void)ShellExecuteW(NULL, L"open", AF_VW_WV2_URL, NULL, NULL, SW_SHOWNORMAL); }
}

/* ---- 2. WebView2 双向消息桥接、脚本注入与回调 ---- */

static uint64 af__req_route_alloc(dm_in uint64 u64JsId, dm_in bool_t bHud) {
  uint64 u64NativeId = atomic_fetch_add(&g_stWv2.a64NextReqId, 1ULL) + 1ULL;
  uint32 i = 0u, u32Slot = 0u;
  AcquireSRWLockExclusive(&g_stWv2.stRouteLock);
  u32Slot = g_stWv2.u32RouteHead;
  for (i = 0u; i < AF_VW_REQ_RING_SZ; i++) {
    uint32 u32Idx = (u32Slot + i) % AF_VW_REQ_RING_SZ;
    if (!g_stWv2.astRoutes[u32Idx].bUsed) { u32Slot = u32Idx; break; }
  }
  g_stWv2.astRoutes[u32Slot].u64NativeId = u64NativeId;
  g_stWv2.astRoutes[u32Slot].u64JsId = u64JsId;
  g_stWv2.astRoutes[u32Slot].bHud = bHud;
  g_stWv2.astRoutes[u32Slot].bUsed = DM_TRUE;
  g_stWv2.u32RouteHead = (u32Slot + 1u) % AF_VW_REQ_RING_SZ;
  ReleaseSRWLockExclusive(&g_stWv2.stRouteLock);
  return u64NativeId;
}

static bool_t af__req_route_take(dm_in uint64 u64NativeId, dm_out uint64 *pu64JsId, dm_out bool_t *pbHud) {
  uint32 i = 0u;
  bool_t bFound = DM_FALSE;
  if ((NULL == pu64JsId) || (NULL == pbHud)) { return DM_FALSE; }
  *pu64JsId = 0u; *pbHud = DM_FALSE;
  AcquireSRWLockExclusive(&g_stWv2.stRouteLock);
  for (i = 0u; i < AF_VW_REQ_RING_SZ; i++) {
    if (g_stWv2.astRoutes[i].bUsed && (g_stWv2.astRoutes[i].u64NativeId == u64NativeId)) {
      *pu64JsId = g_stWv2.astRoutes[i].u64JsId;
      *pbHud = g_stWv2.astRoutes[i].bHud;
      g_stWv2.astRoutes[i].bUsed = DM_FALSE;
      g_stWv2.astRoutes[i].u64NativeId = 0u;
      g_stWv2.astRoutes[i].u64JsId = 0u;
      bFound = DM_TRUE;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_stWv2.stRouteLock);
  return bFound;
}

static void af__handle_win_chrome(dm_in uint64 u64ReqId, dm_in yyjson_val *pstArgs, dm_in bool_t bFromHud) {
  const char *pcAct = yyjson_is_obj(pstArgs) ? yyjson_get_str(yyjson_obj_get(pstArgs, "action")) : NULL;
  IAfWv2 *pTarget = bFromHud ? g_stWv2.pHudWv : g_stWv2.pConWv;
  HWND hWnd = af_vw_win_console_hwnd();
  bool_t bMax = ((NULL != hWnd) && IsZoomed(hWnd)) ? DM_TRUE : DM_FALSE;
  bool_t bDrag = DM_FALSE;
  char acReply[128];
  wchar_t awcReply[128];
  if ((NULL != pcAct) && ((0 == strcmp(pcAct, "toggle_fullscreen")) || (0 == strcmp(pcAct, "fullscreen_state")))) {
    bool_t bFs = DM_FALSE;
    if (0 == strcmp(pcAct, "toggle_fullscreen")) { af_vw_win_gfx_toggle_fullscreen_on_ui(); }
    bFs = af_vw_win_gfx_is_fullscreen();
    (void)snprintf(acReply, sizeof(acReply), "{\"id\":%llu,\"ok\":true,\"data\":{\"fullscreen\":%s}}",
                   (unsigned long long)u64ReqId, bFs ? "true" : "false");
    if ((NULL != pTarget) && (DM_SUCCESS == af_vw_win_u8_to_w(acReply, awcReply, 128u))) {
      (void)pTarget->lpVtbl->PostWebMessageAsJson(pTarget, awcReply);
    }
    return;
  }
  if ((!bFromHud) && (NULL != hWnd) && (NULL != pcAct)) {
    if (0 == strcmp(pcAct, "drag")) {
      bDrag = DM_TRUE;
    } else if (0 == strcmp(pcAct, "minimize")) {
      (void)ShowWindow(hWnd, SW_MINIMIZE);
    } else if (0 == strcmp(pcAct, "toggle_maximize")) {
      (void)ShowWindow(hWnd, bMax ? SW_RESTORE : SW_MAXIMIZE);
      bMax = IsZoomed(hWnd) ? DM_TRUE : DM_FALSE;
    } else if (0 == strcmp(pcAct, "close")) {
      (void)PostMessageW(hWnd, WM_CLOSE, 0u, 0);
    } else if (0 == strcmp(pcAct, "ui_ready")) {
      af_vw_win_on_ui_ready();
    }
  }
  if ((NULL != pcAct) && (0 == strcmp(pcAct, "state"))) {
    (void)snprintf(acReply, sizeof(acReply), "{\"id\":%llu,\"ok\":true,\"data\":{\"maximized\":%s}}",
                   (unsigned long long)u64ReqId, bMax ? "true" : "false");
  } else {
    (void)snprintf(acReply, sizeof(acReply), "{\"id\":%llu,\"ok\":true,\"data\":{}}",
                   (unsigned long long)u64ReqId);
  }
  if ((NULL != pTarget) && (DM_SUCCESS == af_vw_win_u8_to_w(acReply, awcReply, 128u))) {
    (void)pTarget->lpVtbl->PostWebMessageAsJson(pTarget, awcReply);
  }
  if (bDrag && (NULL != af_vw_win_console_hwnd())) {
    (void)ReleaseCapture();
    (void)SendMessageW(af_vw_win_console_hwnd(), WM_NCLBUTTONDOWN, HTCAPTION, 0);
  }
}

static void af__dispatch_web_msg_json(dm_in const char *pcJson, dm_in bool_t bFromHud) {
  yyjson_doc *pstDoc = NULL;
  yyjson_val *pstRoot = NULL, *pstId = NULL, *pstArgs = NULL;
  const char *pcCmd = NULL;
  char *pcArgsJson = NULL;
  uint64 u64JsId = 0u, u64NativeId = 0u;
  if ((NULL == pcJson) || ('\0' == pcJson[0])) { return; }
  pstDoc = af_json_read_sensitive(pcJson, strlen(pcJson), 131072u, NULL);
  pstRoot = (NULL != pstDoc) ? yyjson_doc_get_root(pstDoc) : NULL;
  if (!yyjson_is_obj(pstRoot)) {
    if (NULL != pstDoc) { yyjson_doc_free(pstDoc); }
    return;
  }
  pstId = yyjson_obj_get(pstRoot, "id");
  pcCmd = yyjson_get_str(yyjson_obj_get(pstRoot, "cmd"));
  pstArgs = yyjson_obj_get(pstRoot, "args");
  if ((NULL != pcCmd) && ('\0' != pcCmd[0])) {
    u64JsId = yyjson_is_uint(pstId) ? yyjson_get_uint(pstId) : (uint64)yyjson_get_sint(pstId);
    if (0 == strcmp(pcCmd, "win_chrome")) {
      af__handle_win_chrome(u64JsId, pstArgs, bFromHud);
      yyjson_doc_free(pstDoc);
      return;
    }
    u64NativeId = af__req_route_alloc(u64JsId, bFromHud);
    if (yyjson_is_obj(pstArgs)) {
      yyjson_mut_doc *pstMut = yyjson_mut_doc_new(af_json_alc_sensitive());
      if (NULL != pstMut) {
        yyjson_mut_doc_set_root(pstMut, yyjson_val_mut_copy(pstMut, pstArgs));
        pcArgsJson = af_json_write_mut_sensitive(pstMut, NULL);
        yyjson_mut_doc_free(pstMut);
      }
    }
    if (DM_SUCCESS != af_client_invoke_async(
            u64NativeId, pcCmd, ((NULL != pcArgsJson) && ('\0' != pcArgsJson[0])) ? pcArgsJson : "{}")) {
      af_vw_win_cmd_reply(u64NativeId, "{\"ok\":false,\"err\":{\"code\":\"internal\",\"message\":\"invoke failed\"}}");
    }
    if (NULL != pcArgsJson) { af_json_free_str_sensitive(pcArgsJson); }
  }
  yyjson_doc_free(pstDoc);
}

static ULONG STDMETHODCALLTYPE af__cb_addref(void *pThis) {
  return (ULONG)(atomic_fetch_add(&((af__wv2_cb_st *)pThis)->lRef, 1) + 1);
}
static ULONG STDMETHODCALLTYPE af__cb_release(void *pThis) {
  af__wv2_cb_st *pstCb = (af__wv2_cb_st *)pThis;
  LONG lRem = atomic_fetch_sub(&pstCb->lRef, 1) - 1;
  if (0 == lRem) { dm_free_tag(pstCb); }
  return (ULONG)lRem;
}
static HRESULT STDMETHODCALLTYPE af__msg_qi(IAfWv2MsgHandler *pT, REFIID r, void **pp) {
  if (NULL == pp) { return E_POINTER; }
  if (IsEqualIID(r, &IID_IUnknown) || IsEqualIID(r, &kAfIidWv2MsgHandler)) { *pp = pT; af__cb_addref(pT); return S_OK; }
  *pp = NULL; return E_NOINTERFACE;
}
static HRESULT STDMETHODCALLTYPE af__msg_invoke(IAfWv2MsgHandler *pT, IAfWv2 *pS, IAfWv2MsgArgs *pArgs) {
  af__wv2_cb_st *pstCb = (af__wv2_cb_st *)(void *)pT;
  LPWSTR pwcJson = NULL;
  int iNeed = 0;
  char *pcU8 = NULL;
  (void)pS;
  if ((NULL == pArgs) || FAILED(pArgs->lpVtbl->get_WebMessageAsJson(pArgs, &pwcJson)) || (NULL == pwcJson)) { return S_OK; }
  iNeed = WideCharToMultiByte(CP_UTF8, 0u, pwcJson, -1, NULL, 0, NULL, NULL);
  if ((iNeed > 1) && (NULL != (pcU8 = (char *)dm_malloc_tag((size_t)iNeed, AF_TAG_VIEWER_UI)))) {
    if (WideCharToMultiByte(CP_UTF8, 0u, pwcJson, -1, pcU8, iNeed, NULL, NULL) > 0) {
      af__dispatch_web_msg_json(pcU8, pstCb->bFromHud);
    }
    dm_mem_zeroize(pcU8, (size_t)iNeed); dm_free_tag(pcU8);
  }
  CoTaskMemFree(pwcJson);
  return S_OK;
}
static const IAfWv2MsgHandlerVtbl g_stWv2MsgVtbl = {
    af__msg_qi, (ULONG(STDMETHODCALLTYPE *)(IAfWv2MsgHandler *))(void *)af__cb_addref,
    (ULONG(STDMETHODCALLTYPE *)(IAfWv2MsgHandler *))(void *)af__cb_release, af__msg_invoke};

static wchar_t *af__read_shim_wide(void) {
  char acShimPath[AF_VW_WIN_PATH_MAX];
  wchar_t awcPath[AF_VW_WIN_PATH_MAX];
  HANDLE hFile = INVALID_HANDLE_VALUE;
  LARGE_INTEGER stSz;
  char *pcRaw = NULL;
  DWORD dwRead = 0u;
  wchar_t *pwcOut = NULL;
  (void)snprintf(acShimPath, sizeof(acShimPath), "%s\\shim_desktop.js", af_vw_win_ui_dir());
  if (DM_SUCCESS != af_vw_win_u8_to_w(acShimPath, awcPath, AF_VW_WIN_PATH_MAX)) { return NULL; }
  hFile = CreateFileW(awcPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (INVALID_HANDLE_VALUE == hFile) { return NULL; }
  memset(&stSz, 0, sizeof(stSz));
  if (GetFileSizeEx(hFile, &stSz) && (stSz.QuadPart > 0) && (stSz.QuadPart < 262144)) {
    size_t uLen = (size_t)stSz.QuadPart;
    pcRaw = (char *)dm_malloc_tag(uLen + 1u, AF_TAG_VIEWER_UI);
    if ((NULL != pcRaw) && ReadFile(hFile, pcRaw, (DWORD)uLen, &dwRead, NULL)) {
      pcRaw[dwRead] = '\0';
      pwcOut = af_vw_win_u8_to_w_alloc(pcRaw);
    }
    if (NULL != pcRaw) { dm_free_tag(pcRaw); }
  }
  (void)CloseHandle(hFile);
  return pwcOut;
}

int af_vw_win_setup_wv2(dm_io IAfWv2 *pWv, dm_in bool_t bIsHud, dm_in const wchar_t *pwcUrl) {
  IAfWv2_3 *pWv3 = NULL;
  wchar_t awcUiDir[AF_VW_WIN_PATH_MAX];
  wchar_t *pwcShim = NULL;
  af__wv2_cb_st *pstCb = NULL;
  af_wv2_reg_token_st stTok;
  if ((NULL == pWv) || (NULL == pwcUrl)) { return DM_INVALID; }
  if ((DM_SUCCESS == af_vw_win_u8_to_w(af_vw_win_ui_dir(), awcUiDir, AF_VW_WIN_PATH_MAX)) &&
      SUCCEEDED(pWv->lpVtbl->QueryInterface(pWv, &kAfIidWv2_3, (void **)&pWv3)) && (NULL != pWv3)) {
    (void)pWv3->lpVtbl->SetVirtualHostNameToFolderMapping(pWv3, L"afar.local", awcUiDir, 1);
    pWv3->lpVtbl->stBase.Release((IAfWv2 *)(void *)pWv3);
  }
  pwcShim = af__read_shim_wide();
  if (NULL != pwcShim) {
    (void)pWv->lpVtbl->AddScriptToExecuteOnDocumentCreated(pWv, pwcShim, NULL);
    dm_free_tag(pwcShim);
  }
  pstCb = (af__wv2_cb_st *)dm_calloc_tag(1u, sizeof(*pstCb), AF_TAG_VIEWER_UI);
  if (NULL != pstCb) {
    pstCb->lpVtbl = &g_stWv2MsgVtbl; atomic_init(&pstCb->lRef, 1); pstCb->bFromHud = bIsHud;
    memset(&stTok, 0, sizeof(stTok));
    (void)pWv->lpVtbl->add_WebMessageReceived(pWv, (IAfWv2MsgHandler *)(void *)pstCb, &stTok);
    (void)af__cb_release(pstCb);
  }
  (void)pWv->lpVtbl->Navigate(pWv, pwcUrl);
  return DM_SUCCESS;
}

void af_vw_win_bind_hud_wv(dm_io IAfWv2 *pWv, dm_io IAfWv2Ctrl *pCtrl, dm_io IAfWv2CompCtrl *pComp) {
  if (NULL != g_stWv2.pHudWv) { g_stWv2.pHudWv->lpVtbl->Release(g_stWv2.pHudWv); }
  if (NULL != g_stWv2.pHudComp) { g_stWv2.pHudComp->lpVtbl->Release(g_stWv2.pHudComp); }
  if (NULL != g_stWv2.pHudCtrl) {
    (void)g_stWv2.pHudCtrl->lpVtbl->Close(g_stWv2.pHudCtrl);
    g_stWv2.pHudCtrl->lpVtbl->Release(g_stWv2.pHudCtrl);
  }
  g_stWv2.pHudWv = pWv; g_stWv2.pHudCtrl = pCtrl; g_stWv2.pHudComp = pComp;
}

/* ---- 3. Environment & Controller 异步创建与控制台 WebView 管理 ---- */

void af_vw_win_wv2_layout_console(dm_in HWND hWnd) {
  RECT stRc;
  if ((NULL == hWnd) || (NULL == g_stWv2.pConCtrl)) { return; }
  GetClientRect(hWnd, &stRc);
  if (!IsZoomed(hWnd)) {
    stRc.top = (stRc.bottom > AF_VW_TOP_RESIZE_PX) ? AF_VW_TOP_RESIZE_PX : 0;
  }
  (void)g_stWv2.pConCtrl->lpVtbl->put_Bounds(g_stWv2.pConCtrl, stRc);
}

void af_vw_win_wv2_notify_win_state(dm_in HWND hWnd) {
  bool_t bMax = ((NULL != hWnd) && IsZoomed(hWnd)) ? DM_TRUE : DM_FALSE;
  if (bMax == g_stWv2.bConMaximized) { return; }
  g_stWv2.bConMaximized = bMax;
  if (NULL != g_stWv2.pConWv) {
    (void)g_stWv2.pConWv->lpVtbl->ExecuteScript(
        g_stWv2.pConWv,
        bMax ? L"window.__afarWinState&&window.__afarWinState({maximized:true});"
             : L"window.__afarWinState&&window.__afarWinState({maximized:false});",
        NULL);
  }
}

void af_vw_win_wv2_set_con_ctrl_vis(dm_in bool_t bVisible, dm_in HWND hWnd) {
  if (NULL == g_stWv2.pConCtrl) { return; }
  (void)g_stWv2.pConCtrl->lpVtbl->put_IsVisible(g_stWv2.pConCtrl, bVisible ? TRUE : FALSE);
  if (bVisible) { af_vw_win_wv2_layout_console(hWnd); }
}

void af_vw_win_wv2_notify_console_vis(dm_in bool_t bVisible) {
  if (NULL == g_stWv2.pConWv) { return; }
  (void)g_stWv2.pConWv->lpVtbl->ExecuteScript(
      g_stWv2.pConWv,
      bVisible ? L"window.__afarConsoleVis&&window.__afarConsoleVis(true);"
               : L"window.__afarConsoleVis&&window.__afarConsoleVis(false);",
      NULL);
}

void af_vw_win_wv2_notify_parent_pos(void) {
  if (NULL != g_stWv2.pConCtrl) {
    (void)g_stWv2.pConCtrl->lpVtbl->NotifyParentWindowPositionChanged(g_stWv2.pConCtrl);
  }
}

void af_vw_win_wv2_close_console(void) {
  if (NULL != g_stWv2.pConWv) { g_stWv2.pConWv->lpVtbl->Release(g_stWv2.pConWv); g_stWv2.pConWv = NULL; }
  if (NULL != g_stWv2.pConCtrl) {
    (void)g_stWv2.pConCtrl->lpVtbl->Close(g_stWv2.pConCtrl);
    g_stWv2.pConCtrl->lpVtbl->Release(g_stWv2.pConCtrl);
    g_stWv2.pConCtrl = NULL;
  }
}

static void af__show_wv2_ctrl_err_dialog(dm_in HWND hOwner, dm_in HRESULT hrRes) {
  bool_t bZh = af__is_zh_ui();
  wchar_t awcMsg[320];
  if (g_stWv2.bDlgShown) { return; }
  g_stWv2.bDlgShown = DM_TRUE;
  (void)_snwprintf(
      awcMsg, sizeof(awcMsg) / sizeof(awcMsg[0]),
      bZh ? L"主控台 WebView2 视图初始化失败（hr=0x%08lX）。请确认以当前登录用户运行并已安装 Microsoft Edge WebView2 运行时。"
          : L"Failed to initialize the Controller WebView2 view (hr=0x%08lX). Ensure Microsoft Edge WebView2 Runtime is installed and Afar runs under your user session.",
      (unsigned long)hrRes);
  awcMsg[(sizeof(awcMsg) / sizeof(awcMsg[0])) - 1u] = L'\0';
  (void)MessageBoxW(hOwner, awcMsg, bZh ? L"主控台初始化失败" : L"Controller Initialization Failed",
                    MB_OK | MB_ICONWARNING);
}

bool_t af_vw_win_handle_ctrl_done(dm_in HRESULT hrRes, dm_io IAfWv2Ctrl *pCtrl,
                                  dm_in bool_t bAllowDialog) {
  HWND hConWnd = af_vw_win_console_hwnd();
  IAfWv2 *pWv = NULL;
  if (FAILED(hrRes) || (NULL == pCtrl)) {
    DM_LOG_WARN("WebView2 controller failed hr=0x%08lx ctrl=%p data_dir=%s",
                (unsigned long)hrRes, (const void *)pCtrl, af_vw_win_data_dir());
    if (bAllowDialog) { af__show_wv2_ctrl_err_dialog(hConWnd, hrRes); }
    if (NULL != hConWnd) { (void)DestroyWindow(hConWnd); }
    return DM_FALSE;
  }
  if (NULL == hConWnd) {
    (void)pCtrl->lpVtbl->Close(pCtrl);
    return DM_FALSE;
  }
  pCtrl->lpVtbl->AddRef(pCtrl);
  g_stWv2.pConCtrl = pCtrl;
  {
    IAfWv2Ctrl2 *pCtrl2 = NULL;
    if (SUCCEEDED(pCtrl->lpVtbl->QueryInterface(pCtrl, &kAfIidWv2Ctrl2, (void **)&pCtrl2)) &&
        (NULL != pCtrl2)) {
      af_wv2_color_st stWhite = {255u, 255u, 255u, 255u};
      (void)pCtrl2->lpVtbl->put_DefaultBackgroundColor(pCtrl2, stWhite);
      pCtrl2->lpVtbl->stBase.Release((IAfWv2Ctrl *)(void *)pCtrl2);
    }
  }
  af_vw_win_note_wv2_ready_ns(dm_hrtime());
  {
    HRESULT hrWv = pCtrl->lpVtbl->get_CoreWebView2(pCtrl, &pWv);
    if (SUCCEEDED(hrWv) && (NULL != pWv)) {
      g_stWv2.pConWv = pWv;
      (void)af_vw_win_setup_wv2(pWv, DM_FALSE, AF_VW_CON_URL);
    } else {
      HRESULT hrRep = FAILED(hrWv) ? hrWv : E_POINTER;
      DM_LOG_WARN("WebView2 get_CoreWebView2 failed hr=0x%08lx wv=%p data_dir=%s",
                  (unsigned long)hrRep, (const void *)pWv, af_vw_win_data_dir());
      if (bAllowDialog) { af__show_wv2_ctrl_err_dialog(hConWnd, hrRep); }
      if (NULL != hConWnd) { (void)DestroyWindow(hConWnd); }
      return DM_FALSE;
    }
  }
  af_vw_win_wv2_layout_console(hConWnd);
  (void)pCtrl->lpVtbl->put_IsVisible(pCtrl, TRUE);
  return DM_TRUE;
}

static HRESULT STDMETHODCALLTYPE af__ctrl_qi(IAfWv2CtrlDone *pT, REFIID r, void **pp) {
  if (NULL == pp) { return E_POINTER; }
  if (IsEqualIID(r, &IID_IUnknown) || IsEqualIID(r, &kAfIidWv2CtrlDone)) { *pp = pT; af__cb_addref(pT); return S_OK; }
  *pp = NULL; return E_NOINTERFACE;
}
static HRESULT STDMETHODCALLTYPE af__ctrl_invoke(IAfWv2CtrlDone *pT, HRESULT hrRes, IAfWv2Ctrl *pCtrl) {
  (void)pT;
  (void)af_vw_win_handle_ctrl_done(hrRes, pCtrl, DM_TRUE);
  return S_OK;
}
static const IAfWv2CtrlDoneVtbl g_stCtrlCbVtbl = {
    af__ctrl_qi, (ULONG(STDMETHODCALLTYPE *)(IAfWv2CtrlDone *))(void *)af__cb_addref,
    (ULONG(STDMETHODCALLTYPE *)(IAfWv2CtrlDone *))(void *)af__cb_release, af__ctrl_invoke};

static void af__start_console_ctrl(void) {
  HWND hConWnd = af_vw_win_console_hwnd();
  af__wv2_cb_st *pstCb = NULL;
  HRESULT hr = S_OK;
  if ((NULL == g_stWv2.pWvEnv) || (NULL == hConWnd) || (NULL != g_stWv2.pConCtrl)) { return; }
  pstCb = (af__wv2_cb_st *)dm_calloc_tag(1u, sizeof(*pstCb), AF_TAG_VIEWER_UI);
  if (NULL == pstCb) { return; }
  pstCb->lpVtbl = &g_stCtrlCbVtbl; atomic_init(&pstCb->lRef, 1);
  hr = g_stWv2.pWvEnv->lpVtbl->CreateCoreWebView2Controller(
      g_stWv2.pWvEnv, hConWnd, (IAfWv2CtrlDone *)(void *)pstCb);
  (void)af__cb_release(pstCb);
  if (FAILED(hr)) { (void)af_vw_win_handle_ctrl_done(hr, NULL, DM_TRUE); }
}

static HRESULT STDMETHODCALLTYPE af__env_qi(IAfWv2EnvDone *pT, REFIID r, void **pp) {
  if (NULL == pp) { return E_POINTER; }
  if (IsEqualIID(r, &IID_IUnknown) || IsEqualIID(r, &kAfIidWv2EnvDone)) { *pp = pT; af__cb_addref(pT); return S_OK; }
  *pp = NULL; return E_NOINTERFACE;
}
static HRESULT STDMETHODCALLTYPE af__env_invoke(IAfWv2EnvDone *pT, HRESULT hrRes, IAfWv2Env *pEnv) {
  HWND hConWnd = af_vw_win_console_hwnd();
  (void)pT;
  g_stWv2.bEnvCreating = DM_FALSE;
  if (FAILED(hrRes) || (NULL == pEnv)) {
    DM_LOG_WARN("WebView2 env failed hr=0x%08lx", (unsigned long)hrRes);
    af__show_missing_wv2_dialog(hConWnd);
    if (NULL != hConWnd) { (void)DestroyWindow(hConWnd); }
    return S_OK;
  }
  pEnv->lpVtbl->AddRef(pEnv); g_stWv2.pWvEnv = pEnv;
  af__start_console_ctrl();
  if (NULL != af_vw_win_gfx_hwnd()) { af_vw_win_gfx_attach_hud_wv(pEnv); }
  return S_OK;
}
static const IAfWv2EnvDoneVtbl g_stEnvCbVtbl = {
    af__env_qi, (ULONG(STDMETHODCALLTYPE *)(IAfWv2EnvDone *))(void *)af__cb_addref,
    (ULONG(STDMETHODCALLTYPE *)(IAfWv2EnvDone *))(void *)af__cb_release, af__env_invoke};

void af_vw_win_wv2_ensure_env_on_ui(void) {
  char acUserData[AF_VW_WIN_PATH_MAX], acVer[48];
  wchar_t awcUserData[AF_VW_WIN_PATH_MAX];
  HWND hConWnd = af_vw_win_console_hwnd();
  af__wv2_cb_st *pstCb = NULL;
  HRESULT hr = S_OK;
  DM_LOG_INFO("WebView2 env init data_dir=%s ui_dir=%s", af_vw_win_data_dir(), af_vw_win_ui_dir());
  if (NULL != g_stWv2.pWvEnv) { af__start_console_ctrl(); return; }
  if (g_stWv2.bEnvCreating) { return; }
  if ((!af__ensure_wv2_loader()) || (!af_vw_win_probe_webview(acVer, sizeof(acVer)))) {
    DM_LOG_WARN("WebView2 runtime unavailable data_dir=%s ui_dir=%s",
                af_vw_win_data_dir(), af_vw_win_ui_dir());
    af__show_missing_wv2_dialog(hConWnd);
    if (NULL != hConWnd) { (void)DestroyWindow(hConWnd); }
    return;
  }
  (void)snprintf(acUserData, sizeof(acUserData), "%s\\webview2", af_vw_win_data_dir());
  if (DM_SUCCESS != af_vw_win_u8_to_w(acUserData, awcUserData, AF_VW_WIN_PATH_MAX)) { return; }
  pstCb = (af__wv2_cb_st *)dm_calloc_tag(1u, sizeof(*pstCb), AF_TAG_VIEWER_UI);
  if (NULL == pstCb) { return; }
  pstCb->lpVtbl = &g_stEnvCbVtbl; atomic_init(&pstCb->lRef, 1);
  g_stWv2.bEnvCreating = DM_TRUE;
  hr = g_stWv2.pfWv2Env(NULL, awcUserData, NULL, (IAfWv2EnvDone *)(void *)pstCb);
  if (FAILED(hr)) {
    g_stWv2.bEnvCreating = DM_FALSE;
    DM_LOG_WARN("CreateCoreWebView2EnvironmentWithOptions failed hr=0x%08lx user_data=%s",
                (unsigned long)hr, acUserData);
    af__show_missing_wv2_dialog(hConWnd);
    if (NULL != hConWnd) { (void)DestroyWindow(hConWnd); }
  }
  (void)af__cb_release(pstCb);
}

/* ---- 4. 跨线程 JS 执行、命令回包封装与 IID 导出 ---- */

void af_vw_win_wv2_handle_eval_msg(dm_io void *pvMsg) {
  af__eval_msg_st *pstM = (af__eval_msg_st *)pvMsg;
  IAfWv2 *pT = (NULL != pstM) ? (pstM->bHud ? g_stWv2.pHudWv : g_stWv2.pConWv) : NULL;
  if (NULL == pstM) { return; }
  if ((NULL != pT) && (NULL != pstM->pwcJs)) { (void)pT->lpVtbl->ExecuteScript(pT, pstM->pwcJs, NULL); }
  if (NULL != pstM->pwcJs) { dm_free_tag(pstM->pwcJs); }
  dm_free_tag(pstM);
}

void af_vw_win_wv2_handle_reply_msg(dm_io void *pvMsg) {
  af__reply_msg_st *pstM = (af__reply_msg_st *)pvMsg;
  IAfWv2 *pT = (NULL != pstM) ? (pstM->bHud ? g_stWv2.pHudWv : g_stWv2.pConWv) : NULL;
  if (NULL == pstM) { return; }
  if ((NULL != pT) && (NULL != pstM->pwcJson)) { (void)pT->lpVtbl->PostWebMessageAsJson(pT, pstM->pwcJson); }
  if (NULL != pstM->pwcJson) {
    dm_mem_zeroize(pstM->pwcJson, wcslen(pstM->pwcJson) * sizeof(wchar_t));
    dm_free_tag(pstM->pwcJson);
  }
  dm_free_tag(pstM);
}

void af_vw_win_ui_eval_js(dm_in const char *pcTarget, dm_in const char *pcJs) {
  HWND hMsgWnd = af_vw_win_msg_hwnd();
  af__eval_msg_st *pstM = NULL;
  if ((NULL == pcJs) || (NULL == hMsgWnd)) { return; }
  pstM = (af__eval_msg_st *)dm_calloc_tag(1u, sizeof(*pstM), AF_TAG_VIEWER_UI);
  if (NULL == pstM) { return; }
  pstM->bHud = ((NULL != pcTarget) && (0 == strcmp(pcTarget, "hud"))) ? DM_TRUE : DM_FALSE;
  pstM->pwcJs = af_vw_win_u8_to_w_alloc(pcJs);
  if ((NULL == pstM->pwcJs) || (!PostMessageW(hMsgWnd, WM_AF_VW_EVAL_JS, 0u, (LPARAM)pstM))) {
    if (NULL != pstM->pwcJs) { dm_free_tag(pstM->pwcJs); }
    dm_free_tag(pstM);
  }
}

const GUID *af_vw_win_app_iid(dm_in uint32 u32Kind) {
  static const GUID *const apstIds[4] = {&kAfIidWv2MsgHandler, &kAfIidWv2_3, &kAfIidWv2EnvDone, &kAfIidWv2CtrlDone};
  return (u32Kind < 4u) ? apstIds[u32Kind] : NULL;
}

int af_vw_win_wrap_reply_json(dm_in uint64 u64ReqId, dm_in const char *pcJson,
                              dm_out char *pcOut, dm_in size_t uCap) {
  const char *pcBody = NULL;
  if ((NULL == pcOut) || (uCap < 32u)) { return DM_INVALID; }
  if ((NULL == pcJson) || ('{' != pcJson[0])) {
    (void)snprintf(pcOut, uCap, "{\"id\":%llu,\"ok\":false}", (unsigned long long)u64ReqId);
    return DM_SUCCESS;
  }
  pcBody = pcJson + 1;
  while ((' ' == *pcBody) || ('\t' == *pcBody) || ('\r' == *pcBody) || ('\n' == *pcBody)) { pcBody++; }
  if ('}' == *pcBody) { (void)snprintf(pcOut, uCap, "{\"id\":%llu}", (unsigned long long)u64ReqId); }
  else { (void)snprintf(pcOut, uCap, "{\"id\":%llu,%s", (unsigned long long)u64ReqId, pcBody); }
  return DM_SUCCESS;
}

void af_vw_win_cmd_reply(dm_in uint64 u64ReqId, dm_in const char *pcJson) {
  HWND hMsgWnd = af_vw_win_msg_hwnd();
  size_t uCap = ((NULL != pcJson) ? strlen(pcJson) : 16u) + 48u;
  char *pcWrap = NULL;
  af__reply_msg_st *pstM = NULL;
  uint64 u64JsId = 0u;
  bool_t bHud = DM_FALSE;
  if (!af__req_route_take(u64ReqId, &u64JsId, &bHud)) { return; }
  if (NULL == hMsgWnd) { return; }
  pcWrap = (char *)dm_malloc_tag(uCap, AF_TAG_VIEWER_UI);
  if (NULL == pcWrap) { return; }
  (void)af_vw_win_wrap_reply_json(u64JsId, pcJson, pcWrap, uCap);
  pstM = (af__reply_msg_st *)dm_calloc_tag(1u, sizeof(*pstM), AF_TAG_VIEWER_UI);
  if (NULL != pstM) {
    pstM->u64ReqId = u64JsId; pstM->bHud = bHud;
    pstM->pwcJson = af_vw_win_u8_to_w_alloc(pcWrap);
    if ((NULL == pstM->pwcJson) || (!PostMessageW(hMsgWnd, WM_AF_VW_CMD_REPLY, 0u, (LPARAM)pstM))) {
      if (NULL != pstM->pwcJson) { dm_free_tag(pstM->pwcJson); }
      dm_free_tag(pstM);
    }
  }
  dm_mem_zeroize(pcWrap, uCap); dm_free_tag(pcWrap);
}
