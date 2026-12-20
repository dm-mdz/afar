/**
 * @file    af_vw_win_gfx_hud.c
 * @brief   Windows 控端 DirectComposition HUD 透明穿透、命中矩形、全屏切换、光标同步与串流窗消息分发。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "vw_win_gfx"

#include "af_vw_win_gfx_internal.h"

#include <string.h>
#include <windowsx.h>

static const GUID kAfIidWv2Env3 = {0x80a22ae3u, 0xbe7cu, 0x4ce2u, {0xafu, 0xe1u, 0x5au, 0x50u, 0x05u, 0x6cu, 0xdeu, 0xebu}};
static const GUID kAfIidWv2Ctrl2 = {0xc979903eu, 0xd4cau, 0x4228u, {0x92u, 0xebu, 0x47u, 0xeeu, 0x3fu, 0xa9u, 0x6eu, 0xabu}};

typedef struct af__comp_cb {
  const IAfWv2CompDoneVtbl *lpVtbl;
  _Atomic LONG lRef;
  uint64 u64Gen;
} af__comp_cb_st;

/* ---- 1. DirectComposition HUD WebView2 CompositionController（纯 UI 线程） ---- */

static HRESULT STDMETHODCALLTYPE af__comp_qi(IAfWv2CompDone *pT, REFIID r, void **pp) {
  if (NULL == pp) { return E_POINTER; }
  if (IsEqualIID(r, &IID_IUnknown) || IsEqualIID(r, &kAfGfxIidWv2CompDone)) {
    *pp = pT;
    pT->lpVtbl->AddRef(pT);
    return S_OK;
  }
  *pp = NULL;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE af__comp_addref(IAfWv2CompDone *pT) {
  return (ULONG)(atomic_fetch_add(&((af__comp_cb_st *)(void *)pT)->lRef, 1) + 1);
}

static ULONG STDMETHODCALLTYPE af__comp_release(IAfWv2CompDone *pT) {
  af__comp_cb_st *pstCb = (af__comp_cb_st *)(void *)pT;
  LONG lRem = atomic_fetch_sub(&pstCb->lRef, 1) - 1;
  if (0 == lRem) { dm_free_tag(pstCb); }
  return (ULONG)lRem;
}

static HRESULT STDMETHODCALLTYPE af__comp_invoke(IAfWv2CompDone *pT, HRESULT hrRes, IAfWv2CompCtrl *pComp) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  af__comp_cb_st *pstCb = (af__comp_cb_st *)(void *)pT;
  IAfWv2Ctrl *pCtrl = NULL;
  IAfWv2Ctrl2 *pCtrl2 = NULL;
  IAfWv2 *pWv = NULL;
  RECT stRc;
  if (FAILED(hrRes) || (NULL == pComp) || (!pstG->bStreamOpen) || (pstCb->u64Gen != pstG->u64UiGen) ||
      (NULL == pstG->pHudVis)) {
    return S_OK;
  }
  pComp->lpVtbl->AddRef(pComp);
  (void)pComp->lpVtbl->put_RootVisualTarget(pComp, (IUnknown *)(void *)pstG->pHudVis);
  if (SUCCEEDED(pComp->lpVtbl->QueryInterface(pComp, &kAfGfxIidWv2Ctrl, (void **)&pCtrl)) && (NULL != pCtrl)) {
    if (SUCCEEDED(pCtrl->lpVtbl->QueryInterface(pCtrl, &kAfIidWv2Ctrl2, (void **)&pCtrl2)) && (NULL != pCtrl2)) {
      af_wv2_color_st stTrans = {0u, 0u, 0u, 0u};
      (void)pCtrl2->lpVtbl->put_DefaultBackgroundColor(pCtrl2, stTrans);
      pCtrl2->lpVtbl->stBase.Release((IAfWv2Ctrl *)(void *)pCtrl2);
    }
    GetClientRect(pstG->hStreamWnd, &stRc);
    (void)pCtrl->lpVtbl->put_Bounds(pCtrl, stRc);
    (void)pCtrl->lpVtbl->put_IsVisible(pCtrl, TRUE);
    if (SUCCEEDED(pCtrl->lpVtbl->get_CoreWebView2(pCtrl, &pWv)) && (NULL != pWv)) {
      (void)af_vw_win_setup_wv2(pWv, DM_TRUE, AF_VW_HUD_URL);
    }
  }
  pstG->pHudComp = pComp;
  pstG->pHudCtrl = pCtrl;
  af_vw_win_bind_hud_wv(pWv, pCtrl, pComp);
  if (NULL != pstG->pDcomp) { (void)pstG->pDcomp->lpVtbl->Commit(pstG->pDcomp); }
  return S_OK;
}

static const IAfWv2CompDoneVtbl g_stCompCbVtbl = {af__comp_qi, af__comp_addref, af__comp_release, af__comp_invoke};

void af_vw_win_gfx_attach_hud_wv(dm_io IAfWv2Env *pEnv) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  IAfWv2Env3 *pEnv3 = NULL;
  af__comp_cb_st *pstCb = NULL;
  if ((NULL == pEnv) || (!pstG->bStreamOpen) || (NULL == pstG->hStreamWnd) || (NULL != pstG->pHudComp)) {
    return;
  }
  if (FAILED(pEnv->lpVtbl->QueryInterface(pEnv, &kAfIidWv2Env3, (void **)&pEnv3)) || (NULL == pEnv3)) { return; }
  pstCb = (af__comp_cb_st *)dm_calloc_tag(1u, sizeof(*pstCb), AF_TAG_VIEWER_GFX);
  if (NULL != pstCb) {
    pstCb->lpVtbl = &g_stCompCbVtbl;
    atomic_init(&pstCb->lRef, 1);
    pstCb->u64Gen = pstG->u64UiGen;
    (void)pEnv3->lpVtbl->CreateCoreWebView2CompositionController(
        pEnv3, pstG->hStreamWnd, (IAfWv2CompDone *)(void *)pstCb);
    pstCb->lpVtbl->Release((IAfWv2CompDone *)(void *)pstCb);
  }
  pEnv3->lpVtbl->stBase.Release((IAfWv2Env *)(void *)pEnv3);
}

/* ---- 2. 命中矩形、去黑边内容区与初始窗口几何 ---- */

void af_vw_win_gfx_set_hit_rects(dm_in const af_vw_hit_rect_st *pastRects, dm_in uint32 u32Cnt) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  uint32 u32Copy = (u32Cnt > AF_VW_WIN_HIT_RECT_MAX) ? AF_VW_WIN_HIT_RECT_MAX : u32Cnt;
  AcquireSRWLockExclusive(&pstG->stHitLock);
  pstG->u32HitCnt = 0u;
  if ((NULL != pastRects) && (u32Copy > 0u)) {
    memcpy(pstG->astHitRects, pastRects, (size_t)u32Copy * sizeof(af_vw_hit_rect_st));
    pstG->u32HitCnt = u32Copy;
  }
  ReleaseSRWLockExclusive(&pstG->stHitLock);
  {
    HWND hMsg = af_vw_win_msg_hwnd();
    if (NULL != hMsg) { (void)PostMessageW(hMsg, WM_AF_VW_CURSOR_UPDATE, 0u, 0); }
  }
}

bool_t af_vw_win_gfx_hit_test_hud(dm_in int32 i32Px, dm_in int32 i32Py) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  UINT uDpi = (NULL != pstG->hStreamWnd) ? GetDpiForWindow(pstG->hStreamWnd) : 96u;
  int32 i32DipX = (uDpi > 0u) ? MulDiv(i32Px, 96, (int)uDpi) : i32Px;
  int32 i32DipY = (uDpi > 0u) ? MulDiv(i32Py, 96, (int)uDpi) : i32Py;
  uint32 i = 0u;
  bool_t bHit = DM_FALSE;
  AcquireSRWLockShared(&pstG->stHitLock);
  for (i = 0u; i < pstG->u32HitCnt; i++) {
    const af_vw_hit_rect_st *pstR = &pstG->astHitRects[i];
    if ((i32DipX >= pstR->i32X) && (i32DipX < (pstR->i32X + pstR->i32W)) &&
        (i32DipY >= pstR->i32Y) && (i32DipY < (pstR->i32Y + pstR->i32H))) {
      bHit = DM_TRUE;
      break;
    }
  }
  ReleaseSRWLockShared(&pstG->stHitLock);
  return bHit;
}

void af_vw_win_gfx_calc_content_rect(dm_in uint32 u32Ww, dm_in uint32 u32Wh, dm_in uint32 u32Sw,
                                     dm_in uint32 u32Sh, dm_out af_cli_hit_rect_st *pstRect) {
  if ((0u == u32Sw) || (0u == u32Sh)) {
    pstRect->i32X = 0;
    pstRect->i32Y = 0;
    pstRect->i32W = (int32)u32Ww;
    pstRect->i32H = (int32)u32Wh;
    return;
  }
  if (((uint64)u32Ww * (uint64)u32Sh) >= ((uint64)u32Wh * (uint64)u32Sw)) {
    int32 i32Cw = (int32)(((uint64)u32Wh * (uint64)u32Sw) / (uint64)u32Sh);
    pstRect->i32X = ((int32)u32Ww - i32Cw) / 2;
    pstRect->i32Y = 0;
    pstRect->i32W = (i32Cw > 0) ? i32Cw : 1;
    pstRect->i32H = (int32)u32Wh;
  } else {
    int32 i32Ch = (int32)(((uint64)u32Ww * (uint64)u32Sh) / (uint64)u32Sw);
    pstRect->i32X = 0;
    pstRect->i32Y = ((int32)u32Wh - i32Ch) / 2;
    pstRect->i32W = (int32)u32Ww;
    pstRect->i32H = (i32Ch > 0) ? i32Ch : 1;
  }
}

bool_t af_vw_win_gfx_content_rect(dm_out af_cli_hit_rect_st *pstRect) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  uint32 u32Ww = atomic_load_explicit(&pstG->a32TargetWinW, memory_order_relaxed);
  uint32 u32Wh = atomic_load_explicit(&pstG->a32TargetWinH, memory_order_relaxed);
  uint32 u32Sw = atomic_load_explicit(&pstG->a32SrcW, memory_order_relaxed);
  uint32 u32Sh = atomic_load_explicit(&pstG->a32SrcH, memory_order_relaxed);
  if ((NULL == pstRect) || (0u == u32Ww) || (0u == u32Wh)) { return DM_FALSE; }
  af_vw_win_gfx_calc_content_rect(u32Ww, u32Wh, u32Sw, u32Sh, pstRect);
  return DM_TRUE;
}

void af_vw_win_gfx_calc_initial_rect(dm_in uint16 u16SrcW, dm_in uint16 u16SrcH, dm_out RECT *pstOut) {
  HWND hRef = af_vw_win_console_hwnd();
  HMONITOR hMon = NULL;
  MONITORINFO stMi;
  RECT stWork = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
  RECT stAdj = {0, 0, 1280, 720};
  int iWorkW = 0, iWorkH = 0, iMaxW = 0, iMaxH = 0, iFrameW = 0, iFrameH = 0;
  int iCw = (u16SrcW > 0u) ? (int)u16SrcW : 1280;
  int iCh = (u16SrcH > 0u) ? (int)u16SrcH : 720;
  int iBudW = 0, iBudH = 0, iOutW = 0, iOutH = 0;
  if (NULL != hRef) { hMon = MonitorFromWindow(hRef, MONITOR_DEFAULTTONEAREST); }
  else {
    POINT stPt = {0, 0};
    (void)GetCursorPos(&stPt);
    hMon = MonitorFromPoint(stPt, MONITOR_DEFAULTTONEAREST);
  }
  memset(&stMi, 0, sizeof(stMi));
  stMi.cbSize = (DWORD)sizeof(stMi);
  if ((NULL != hMon) && GetMonitorInfoW(hMon, &stMi)) { stWork = stMi.rcWork; }
  iWorkW = (stWork.right > stWork.left) ? (stWork.right - stWork.left) : 1280;
  iWorkH = (stWork.bottom > stWork.top) ? (stWork.bottom - stWork.top) : 720;
  iMaxW = ((iWorkW * 88) / 100 > 320) ? ((iWorkW * 88) / 100) : iWorkW;
  iMaxH = ((iWorkH * 88) / 100 > 240) ? ((iWorkH * 88) / 100) : iWorkH;
  stAdj.right = iCw;
  stAdj.bottom = iCh;
  if (AdjustWindowRectEx(&stAdj, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_NOREDIRECTIONBITMAP)) {
    iFrameW = (stAdj.right - stAdj.left) - iCw;
    iFrameH = (stAdj.bottom - stAdj.top) - iCh;
  }
  iBudW = (iMaxW > (iFrameW + 320)) ? (iMaxW - iFrameW) : 320;
  iBudH = (iMaxH > (iFrameH + 240)) ? (iMaxH - iFrameH) : 240;
  if ((iCw > iBudW) || (iCh > iBudH)) {
    if (((int64)iCw * (int64)iBudH) >= ((int64)iCh * (int64)iBudW)) {
      iCh = (int)(((int64)iCh * (int64)iBudW) / (int64)iCw);
      iCw = iBudW;
    } else {
      iCw = (int)(((int64)iCw * (int64)iBudH) / (int64)iCh);
      iCh = iBudH;
    }
  }
  if (iCw < 160) { iCw = 160; }
  if (iCh < 120) { iCh = 120; }
  iOutW = ((iCw + iFrameW) <= iWorkW) ? (iCw + iFrameW) : iWorkW;
  iOutH = ((iCh + iFrameH) <= iWorkH) ? (iCh + iFrameH) : iWorkH;
  pstOut->left = stWork.left + ((iWorkW - iOutW) / 2);
  pstOut->top = stWork.top + ((iWorkH - iOutH) / 2);
  pstOut->right = pstOut->left + iOutW;
  pstOut->bottom = pstOut->top + iOutH;
}

/* ---- 3. 缩放、全屏切换与远端光标显隐（纯 UI 线程提交 DComp） ---- */

static bool_t af__try_forward_hud_mouse(dm_in HWND hWnd, dm_in UINT uMsg, dm_in WPARAM wParam, dm_in LPARAM lParam) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  POINT stPt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
  bool_t bWheel = ((WM_MOUSEWHEEL == uMsg) || (WM_MOUSEHWHEEL == uMsg)) ? DM_TRUE : DM_FALSE;
  UINT32 u32Data = bWheel ? (UINT32)GET_WHEEL_DELTA_WPARAM(wParam) : 0u;
  if (bWheel) { (void)ScreenToClient(hWnd, &stPt); }
  if ((NULL == pstG->pHudComp) || (!af_vw_win_gfx_hit_test_hud(stPt.x, stPt.y))) { return DM_FALSE; }
  (void)pstG->pHudComp->lpVtbl->SendMouseInput(
      pstG->pHudComp, (int)uMsg, (int)GET_KEYSTATE_WPARAM(wParam), u32Data, stPt);
  return DM_TRUE;
}

static void af__resize_stream_on_ui(dm_in HWND hWnd) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  RECT stRc;
  uint32 u32W = 1u, u32H = 1u;
  GetClientRect(hWnd, &stRc);
  u32W = (stRc.right > stRc.left) ? (uint32)(stRc.right - stRc.left) : 1u;
  u32H = (stRc.bottom > stRc.top) ? (uint32)(stRc.bottom - stRc.top) : 1u;
  atomic_store_explicit(&pstG->a32TargetWinW, u32W, memory_order_relaxed);
  atomic_store_explicit(&pstG->a32TargetWinH, u32H, memory_order_relaxed);
  atomic_store_explicit(&pstG->abResizeDirty, DM_TRUE, memory_order_release);
  af_vw_win_gfx_signal_wake();
  if (NULL != pstG->pHudCtrl) {
    (void)pstG->pHudCtrl->lpVtbl->put_Bounds(pstG->pHudCtrl, stRc);
    (void)pstG->pHudCtrl->lpVtbl->NotifyParentWindowPositionChanged(pstG->pHudCtrl);
  }
  if (NULL != pstG->pDcomp) { (void)pstG->pDcomp->lpVtbl->Commit(pstG->pDcomp); }
}

bool_t af_vw_win_gfx_is_fullscreen(void) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  return ((NULL != pstG->hStreamWnd) && pstG->bFullscreen) ? DM_TRUE : DM_FALSE;
}

static void af__query_monitor_rect(dm_in HWND hWnd, dm_out RECT *pstMon) {
  HMONITOR hMon = MonitorFromWindow(hWnd, MONITOR_DEFAULTTONEAREST);
  MONITORINFO stMi;
  memset(&stMi, 0, sizeof(stMi));
  stMi.cbSize = (DWORD)sizeof(stMi);
  if ((NULL != hMon) && GetMonitorInfoW(hMon, &stMi)) {
    *pstMon = stMi.rcMonitor;
    return;
  }
  pstMon->left = 0;
  pstMon->top = 0;
  pstMon->right = GetSystemMetrics(SM_CXSCREEN);
  pstMon->bottom = GetSystemMetrics(SM_CYSCREEN);
}

static void af__enter_fullscreen_on_ui(dm_in HWND hWnd) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  RECT stMon;
  DWORD dwStyle = 0u, dwExStyle = 0u;
  LONG lMonW = 0, lMonH = 0;
  memset(&pstG->stSavedPlace, 0, sizeof(pstG->stSavedPlace));
  pstG->stSavedPlace.length = (UINT)sizeof(WINDOWPLACEMENT);
  pstG->bHasSavedPlace = GetWindowPlacement(hWnd, &pstG->stSavedPlace) ? DM_TRUE : DM_FALSE;
  pstG->dwSavedStyle = (DWORD)GetWindowLongW(hWnd, GWL_STYLE);
  pstG->dwSavedExStyle = (DWORD)GetWindowLongW(hWnd, GWL_EXSTYLE);
  if (IsZoomed(hWnd)) { (void)ShowWindow(hWnd, SW_RESTORE); }
  af__query_monitor_rect(hWnd, &stMon);
  lMonW = stMon.right - stMon.left;
  lMonH = stMon.bottom - stMon.top;
  dwStyle = (pstG->dwSavedStyle &
             ~(DWORD)(WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX |
                      WS_SYSMENU | WS_MAXIMIZE | WS_DLGFRAME | WS_BORDER)) |
            WS_POPUP | WS_VISIBLE;
  dwExStyle = pstG->dwSavedExStyle &
              ~(DWORD)(WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE);
  (void)SetWindowLongW(hWnd, GWL_STYLE, (LONG)dwStyle);
  (void)SetWindowLongW(hWnd, GWL_EXSTYLE, (LONG)dwExStyle);
  (void)SetWindowPos(hWnd, HWND_TOP, stMon.left, stMon.top, lMonW, lMonH,
                     SWP_FRAMECHANGED | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
  (void)SetForegroundWindow(hWnd);
  (void)SetActiveWindow(hWnd);
  (void)SetFocus(hWnd);
  pstG->bFullscreen = DM_TRUE;
  af__resize_stream_on_ui(hWnd);
  af_vw_win_input_on_fs_changed();
  af_vw_win_ui_eval_js("hud", "window.__afarHudFullscreen&&window.__afarHudFullscreen(true);");
  DM_LOG_INFO("[vw_win_gfx] fullscreen toggle -> full=1 mon=%ldx%ld cur_win=%ux%u",
              (long)lMonW, (long)lMonH,
              (unsigned)atomic_load_explicit(&pstG->a32TargetWinW, memory_order_relaxed),
              (unsigned)atomic_load_explicit(&pstG->a32TargetWinH, memory_order_relaxed));
}

static void af__exit_fullscreen_on_ui(dm_in HWND hWnd) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  RECT stMon;
  DWORD dwRestore = (0u != pstG->dwSavedStyle) ? pstG->dwSavedStyle : (WS_OVERLAPPEDWINDOW | WS_VISIBLE);
  (void)SetWindowLongW(hWnd, GWL_STYLE, (LONG)dwRestore);
  if (0u != pstG->dwSavedExStyle) {
    (void)SetWindowLongW(hWnd, GWL_EXSTYLE, (LONG)pstG->dwSavedExStyle);
  }
  if (pstG->bHasSavedPlace) { (void)SetWindowPlacement(hWnd, &pstG->stSavedPlace); }
  (void)SetWindowPos(hWnd, NULL, 0, 0, 0, 0,
                     SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
  (void)SetForegroundWindow(hWnd);
  pstG->bFullscreen = DM_FALSE;
  af__resize_stream_on_ui(hWnd);
  af_vw_win_input_on_fs_changed();
  af_vw_win_ui_eval_js("hud", "window.__afarHudFullscreen&&window.__afarHudFullscreen(false);");
  af__query_monitor_rect(hWnd, &stMon);
  DM_LOG_INFO("[vw_win_gfx] fullscreen toggle -> full=0 mon=%ldx%ld cur_win=%ux%u",
              (long)(stMon.right - stMon.left), (long)(stMon.bottom - stMon.top),
              (unsigned)atomic_load_explicit(&pstG->a32TargetWinW, memory_order_relaxed),
              (unsigned)atomic_load_explicit(&pstG->a32TargetWinH, memory_order_relaxed));
}

void af_vw_win_gfx_set_fullscreen_on_ui(dm_in bool_t bFull) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  HWND hWnd = pstG->hStreamWnd;
  if ((NULL == hWnd) || (!IsWindow(hWnd))) {
    pstG->bFullscreen = DM_FALSE;
    return;
  }
  if (bFull == pstG->bFullscreen) {
    af_vw_win_ui_eval_js("hud", bFull
                                    ? "window.__afarHudFullscreen&&window.__afarHudFullscreen(true);"
                                    : "window.__afarHudFullscreen&&window.__afarHudFullscreen(false);");
    return;
  }
  if (bFull) { af__enter_fullscreen_on_ui(hWnd); }
  else { af__exit_fullscreen_on_ui(hWnd); }
}

void af_vw_win_gfx_toggle_fullscreen_on_ui(void) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  ULONGLONG u64Now = GetTickCount64();
  if ((0ULL != pstG->u64LastFsToggleMs) && ((u64Now - pstG->u64LastFsToggleMs) < 200ULL)) {
    return;
  }
  pstG->u64LastFsToggleMs = u64Now;
  af_vw_win_gfx_set_fullscreen_on_ui(pstG->bFullscreen ? DM_FALSE : DM_TRUE);
}

static bool_t af__should_hide_local_cursor(dm_in HWND hWnd) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  POINT stPt;
  af_cli_hit_rect_st stC;
  if (!atomic_load_explicit(&pstG->abRemoteCursorBaked, memory_order_acquire)) { return DM_FALSE; }
  if ((!GetCursorPos(&stPt)) || (!ScreenToClient(hWnd, &stPt))) { return DM_FALSE; }
  if (af_vw_win_gfx_hit_test_hud(stPt.x, stPt.y)) { return DM_FALSE; }
  if (!af_vw_win_gfx_content_rect(&stC)) { return DM_FALSE; }
  return ((stPt.x >= stC.i32X) && (stPt.x < (stC.i32X + stC.i32W)) &&
          (stPt.y >= stC.i32Y) && (stPt.y < (stC.i32Y + stC.i32H)))
             ? DM_TRUE
             : DM_FALSE;
}

void af_vw_win_gfx_update_cursor_on_ui(void) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  HWND hWnd = pstG->hStreamWnd;
  POINT stPt;
  RECT stRc;
  if ((NULL == hWnd) || (!IsWindow(hWnd))) { return; }
  if ((!GetCursorPos(&stPt)) || (WindowFromPoint(stPt) != hWnd)) { return; }
  if ((!ScreenToClient(hWnd, &stPt)) || (!GetClientRect(hWnd, &stRc)) || (!PtInRect(&stRc, stPt))) {
    return;
  }
  (void)SetCursor(af__should_hide_local_cursor(hWnd) ? NULL : LoadCursorW(NULL, MAKEINTRESOURCEW(32512)));
}

void af_vw_win_gfx_update_remote_cursor_flag(dm_in uint32 u32Flags) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  bool_t bBaked = DM_FALSE;
  bool_t bPrev = DM_FALSE;
  if (0u == (u32Flags & AF_VFLAG_CURSOR_VALID)) { return; }
  bBaked = (0u == (u32Flags & AF_VFLAG_NO_CURSOR)) ? DM_TRUE : DM_FALSE;
  bPrev = atomic_exchange_explicit(&pstG->abRemoteCursorBaked, bBaked, memory_order_acq_rel);
  if (bPrev != bBaked) {
    HWND hMsg = af_vw_win_msg_hwnd();
    if (NULL != hMsg) { (void)PostMessageW(hMsg, WM_AF_VW_CURSOR_UPDATE, 0u, 0); }
  }
}

/* ---- 4. 串流窗鼠标与窗口过程分发（无阻塞 UI 线程） ---- */

static bool_t af__stream_wnd_mouse_msg(dm_in HWND hWnd, dm_in UINT uMsg, dm_in WPARAM wParam,
                                       dm_in LPARAM lParam, dm_out LRESULT *plOut) {
  bool_t bHeld = af_vw_win_input_has_btn_held();
  *plOut = 0;
  if (WM_MOUSEMOVE == uMsg) {
    if (bHeld || (!af__try_forward_hud_mouse(hWnd, uMsg, wParam, lParam))) {
      af_vw_win_input_on_mouse_move(hWnd, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
    }
    return DM_TRUE;
  }
  if ((WM_LBUTTONDOWN == uMsg) || (WM_LBUTTONUP == uMsg) || (WM_RBUTTONDOWN == uMsg) ||
      (WM_RBUTTONUP == uMsg) || (WM_MBUTTONDOWN == uMsg) || (WM_MBUTTONUP == uMsg)) {
    bool_t bDn = ((WM_LBUTTONDOWN == uMsg) || (WM_RBUTTONDOWN == uMsg) || (WM_MBUTTONDOWN == uMsg))
                     ? DM_TRUE
                     : DM_FALSE;
    if ((bHeld && (!bDn)) || (!af__try_forward_hud_mouse(hWnd, uMsg, wParam, lParam))) {
      uint8 u8Btn = ((WM_LBUTTONDOWN == uMsg) || (WM_LBUTTONUP == uMsg)) ? 0u
                    : (((WM_RBUTTONDOWN == uMsg) || (WM_RBUTTONUP == uMsg)) ? 1u : 2u);
      af_vw_win_input_on_mouse_btn(hWnd, u8Btn, bDn, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
    }
    return DM_TRUE;
  }
  if ((WM_XBUTTONDOWN == uMsg) || (WM_XBUTTONUP == uMsg)) {
    WORD wXb = GET_XBUTTON_WPARAM(wParam);
    *plOut = TRUE;
    if ((XBUTTON1 == wXb) || (XBUTTON2 == wXb)) {
      bool_t bDn = (WM_XBUTTONDOWN == uMsg) ? DM_TRUE : DM_FALSE;
      if ((bHeld && (!bDn)) || (!af__try_forward_hud_mouse(hWnd, uMsg, wParam, lParam))) {
        af_vw_win_input_on_mouse_btn(hWnd, (XBUTTON1 == wXb) ? 3u : 4u, bDn,
                                     GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
      }
    }
    return DM_TRUE;
  }
  if ((WM_MOUSEWHEEL == uMsg) || (WM_MOUSEHWHEEL == uMsg)) {
    if (!af__try_forward_hud_mouse(hWnd, uMsg, wParam, lParam)) {
      af_vw_win_input_on_wheel((WM_MOUSEHWHEEL == uMsg) ? DM_TRUE : DM_FALSE,
                               (int32)GET_WHEEL_DELTA_WPARAM(wParam));
    }
    return DM_TRUE;
  }
  return DM_FALSE;
}

LRESULT CALLBACK af_vw_win_gfx_stream_wnd_proc(dm_in HWND hWnd, dm_in UINT uMsg,
                                               dm_in WPARAM wParam, dm_in LPARAM lParam) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  LRESULT lMouse = 0;
  if (af__stream_wnd_mouse_msg(hWnd, uMsg, wParam, lParam, &lMouse)) { return lMouse; }
  switch (uMsg) {
    case WM_SIZE: af__resize_stream_on_ui(hWnd); return 0;
    case WM_SYSCOMMAND:
      if (((wParam & 0xFFF0u) == SC_MAXIMIZE) && (!pstG->bFullscreen)) {
        af_vw_win_gfx_set_fullscreen_on_ui(DM_TRUE);
        return 0;
      }
      return DefWindowProcW(hWnd, uMsg, wParam, lParam);
    case WM_SETCURSOR:
      if (HTCLIENT == LOWORD(lParam)) {
        (void)SetCursor(af__should_hide_local_cursor(hWnd) ? NULL
                                                           : LoadCursorW(NULL, MAKEINTRESOURCEW(32512)));
        return TRUE;
      }
      return DefWindowProcW(hWnd, uMsg, wParam, lParam);
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYUP:
      if (af_vw_win_input_on_wnd_key(uMsg, wParam, lParam)) { return 0; }
      return DefWindowProcW(hWnd, uMsg, wParam, lParam);
    case WM_ACTIVATE:
      if (WA_INACTIVE == LOWORD(wParam)) { af_vw_win_input_on_focus_lost(); }
      else { af_vw_win_input_on_focus_gain(hWnd); }
      return DefWindowProcW(hWnd, uMsg, wParam, lParam);
    case WM_SETFOCUS: af_vw_win_input_on_focus_gain(hWnd); return 0;
    case WM_KILLFOCUS: af_vw_win_input_on_focus_lost(); return 0;
    case WM_CAPTURECHANGED: af_vw_win_input_on_capture_changed(hWnd); return 0;
    case WM_IME_SETCONTEXT:
    case WM_IME_NOTIFY:
    case WM_INPUTLANGCHANGE:
      af_vw_win_input_refresh_ime(hWnd);
      return DefWindowProcW(hWnd, uMsg, wParam, lParam);
    case WM_IME_STARTCOMPOSITION:
      af_vw_win_input_on_ime_start();
      return DefWindowProcW(hWnd, uMsg, wParam, lParam);
    case WM_IME_ENDCOMPOSITION:
      af_vw_win_input_on_ime_end(hWnd);
      return DefWindowProcW(hWnd, uMsg, wParam, lParam);
    case WM_IME_COMPOSITION:
      if (0 != (lParam & (LPARAM)AF_VW_GCS_RESULTSTR)) {
        af_vw_win_input_on_ime_result(hWnd);
        lParam &= ~(LPARAM)AF_VW_GCS_RESULTSTR;
        if (0 == lParam) { return 0; }
      }
      return DefWindowProcW(hWnd, uMsg, wParam, lParam);
    case WM_CHAR: af_vw_win_input_on_char(wParam); return 0;
    case WM_CLOSE: {
      uint64 u64Gen = pstG->u64UiGen;
      af_vw_win_gfx_close_on_ui(u64Gen);
      af_client_on_stream_win_closed(u64Gen);
      return 0;
    }
    default: return DefWindowProcW(hWnd, uMsg, wParam, lParam);
  }
}
