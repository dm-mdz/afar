/**
 * @file    af_vw_win_input.c
 * @brief   Windows 控端 WH_KEYBOARD_LL 106 键映射、G1 焦点恢复、G2 本地 IME 透传、G3-G6 键鼠与剪贴板。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "vw_win_in"

#include "af_vw_win_internal.h"

#include <objidl.h>
#include <string.h>

#define AF_VW_MOD_LCTRL        0x01u
#define AF_VW_MOD_LSHIFT       0x02u
#define AF_VW_MOD_LALT         0x04u
#define AF_VW_MOD_LGUI         0x08u
#define AF_VW_MOD_RCTRL        0x10u
#define AF_VW_MOD_RSHIFT       0x20u
#define AF_VW_MOD_RALT         0x40u
#define AF_VW_MOD_RGUI         0x80u
#define AF_VW_MOD_SYS_MASK     (AF_VW_MOD_LCTRL | AF_VW_MOD_RCTRL | AF_VW_MOD_LALT | AF_VW_MOD_RALT | AF_VW_MOD_LGUI | AF_VW_MOD_RGUI)
#define AF_VW_HID_F            0x09u
#define AF_VW_HID_Q            0x14u
#define AF_VW_CLIP_PNG_SZ      (10u * 1024u * 1024u)
#define AF_VW_GCS_RESULTSTR    0x0800u
#define AF_VW_IME_NATIVE_MASK  (0x0001u | 0x0008u)

typedef HANDLE af_himc_t;
typedef af_himc_t(WINAPI *af_imm_get_ctx_fn)(HWND hWnd);
typedef BOOL(WINAPI *af_imm_get_open_fn)(af_himc_t hImc);
typedef BOOL(WINAPI *af_imm_get_conv_fn)(af_himc_t hImc, LPDWORD pdwConv, LPDWORD pdwSent);
typedef LONG(WINAPI *af_imm_get_comp_w_fn)(af_himc_t hImc, DWORD dwIdx, LPVOID pvBuf, DWORD dwLen);
typedef BOOL(WINAPI *af_imm_rel_ctx_fn)(HWND hWnd, af_himc_t hImc);

typedef struct af__gdip_start_in { UINT32 u32Ver; void *pvDbgCb; BOOL bNoBgThread; BOOL bNoExtCodecs; } af__gdip_start_in_st;
typedef int(__stdcall *af_gdip_start_fn)(ULONG_PTR *puTok, const af__gdip_start_in_st *pstIn, void *pvOut);
typedef void(__stdcall *af_gdip_shut_fn)(ULONG_PTR uTok);
typedef int(__stdcall *af_gdip_from_dib_fn)(const BITMAPINFO *pstBmi, VOID *pvBits, void **ppBmp);
typedef int(__stdcall *af_gdip_from_hbm_fn)(HBITMAP hBm, HPALETTE hPal, void **ppBmp);
typedef int(__stdcall *af_gdip_save_stm_fn)(void *pImg, IStream *pStm, const CLSID *pClsid, const void *pParams);
typedef int(__stdcall *af_gdip_dispose_fn)(void *pImg);
typedef HRESULT(__stdcall *af_ole_mk_stm_fn)(HGLOBAL hMem, BOOL bDelOnRel, IStream **ppStm);
typedef HRESULT(__stdcall *af_ole_get_hg_fn)(IStream *pStm, HGLOBAL *phMem);

static const CLSID kAfClsidPngEnc = {
    0x557cf406u, 0x1a04u, 0x11d3u, {0x9au, 0x73u, 0x00u, 0x00u, 0xf8u, 0x1eu, 0xf3u, 0x2eu}};

typedef struct af__win_hid_entry { uint8 u8Hid, u8Vk, u8Ext; } af__win_hid_entry_st;

/* 完整 117 键 Windows (VK, Ext) -> USB HID Page 0x07 查表（严格对齐 LLD-03 §5.1） */
static const af__win_hid_entry_st k_astWinHid[] = {
    {0x04u, 0x41u, 0u}, {0x05u, 0x42u, 0u}, {0x06u, 0x43u, 0u}, {0x07u, 0x44u, 0u}, {0x08u, 0x45u, 0u}, {0x09u, 0x46u, 0u},
    {0x0Au, 0x47u, 0u}, {0x0Bu, 0x48u, 0u}, {0x0Cu, 0x49u, 0u}, {0x0Du, 0x4Au, 0u}, {0x0Eu, 0x4Bu, 0u}, {0x0Fu, 0x4Cu, 0u},
    {0x10u, 0x4Du, 0u}, {0x11u, 0x4Eu, 0u}, {0x12u, 0x4Fu, 0u}, {0x13u, 0x50u, 0u}, {0x14u, 0x51u, 0u}, {0x15u, 0x52u, 0u},
    {0x16u, 0x53u, 0u}, {0x17u, 0x54u, 0u}, {0x18u, 0x55u, 0u}, {0x19u, 0x56u, 0u}, {0x1Au, 0x57u, 0u}, {0x1Bu, 0x58u, 0u},
    {0x1Cu, 0x59u, 0u}, {0x1Du, 0x5Au, 0u}, {0x1Eu, 0x31u, 0u}, {0x1Fu, 0x32u, 0u}, {0x20u, 0x33u, 0u}, {0x21u, 0x34u, 0u},
    {0x22u, 0x35u, 0u}, {0x23u, 0x36u, 0u}, {0x24u, 0x37u, 0u}, {0x25u, 0x38u, 0u}, {0x26u, 0x39u, 0u}, {0x27u, 0x30u, 0u},
    {0x28u, 0x0Du, 0u}, {0x29u, 0x1Bu, 0u}, {0x2Au, 0x08u, 0u}, {0x2Bu, 0x09u, 0u}, {0x2Cu, 0x20u, 0u}, {0x2Du, 0xBDu, 0u},
    {0x2Eu, 0xBBu, 0u}, {0x2Fu, 0xDBu, 0u}, {0x30u, 0xDDu, 0u}, {0x31u, 0xDCu, 0u}, {0x33u, 0xBAu, 0u}, {0x34u, 0xDEu, 0u},
    {0x35u, 0xC0u, 0u}, {0x36u, 0xBCu, 0u}, {0x37u, 0xBEu, 0u}, {0x38u, 0xBFu, 0u}, {0x39u, 0x14u, 0u}, {0x3Au, 0x70u, 0u},
    {0x3Bu, 0x71u, 0u}, {0x3Cu, 0x72u, 0u}, {0x3Du, 0x73u, 0u}, {0x3Eu, 0x74u, 0u}, {0x3Fu, 0x75u, 0u}, {0x40u, 0x76u, 0u},
    {0x41u, 0x77u, 0u}, {0x42u, 0x78u, 0u}, {0x43u, 0x79u, 0u}, {0x44u, 0x7Au, 0u}, {0x45u, 0x7Bu, 0u}, {0x46u, 0x2Cu, 0u},
    {0x47u, 0x91u, 0u}, {0x48u, 0x13u, 0u}, {0x49u, 0x2Du, 1u}, {0x4Au, 0x24u, 1u}, {0x4Bu, 0x21u, 1u}, {0x4Cu, 0x2Eu, 1u},
    {0x4Du, 0x23u, 1u}, {0x4Eu, 0x22u, 1u}, {0x4Fu, 0x27u, 1u}, {0x50u, 0x25u, 1u}, {0x51u, 0x28u, 1u}, {0x52u, 0x26u, 1u},
    {0x53u, 0x90u, 0u}, {0x54u, 0x6Fu, 1u}, {0x55u, 0x6Au, 0u}, {0x56u, 0x6Du, 0u}, {0x57u, 0x6Bu, 0u}, {0x58u, 0x0Du, 1u},
    {0x59u, 0x61u, 0u}, {0x5Au, 0x62u, 0u}, {0x5Bu, 0x63u, 0u}, {0x5Cu, 0x64u, 0u}, {0x5Du, 0x65u, 0u}, {0x5Eu, 0x66u, 0u},
    {0x5Fu, 0x67u, 0u}, {0x60u, 0x68u, 0u}, {0x61u, 0x69u, 0u}, {0x62u, 0x60u, 0u}, {0x63u, 0x6Eu, 0u}, {0x64u, 0xE2u, 0u},
    {0x65u, 0x5Du, 1u}, {0x68u, 0x7Cu, 0u}, {0x69u, 0x7Du, 0u}, {0x6Au, 0x7Eu, 0u}, {0x6Bu, 0x7Fu, 0u}, {0x6Cu, 0x80u, 0u},
    {0x6Du, 0x81u, 0u}, {0x6Eu, 0x82u, 0u}, {0x6Fu, 0x83u, 0u}, {0x70u, 0x84u, 0u}, {0x71u, 0x85u, 0u}, {0x72u, 0x86u, 0u},
    {0x73u, 0x87u, 0u}, {0xE0u, 0xA2u, 0u}, {0xE1u, 0xA0u, 0u}, {0xE2u, 0xA4u, 0u}, {0xE3u, 0x5Bu, 1u}, {0xE4u, 0xA3u, 1u},
    {0xE5u, 0xA1u, 0u}, {0xE6u, 0xA5u, 1u}, {0xE7u, 0x5Cu, 1u},
};

typedef struct af__win_in_ctx {
  HWND hMsgWnd, hStreamWnd;
  HHOOK hKbdHook;
  bool_t bClipListening, bClientInhibitWanted, bFocusActive;
  bool_t bImeActive, bImeComposing, bLastPassedCharEligible;
  bool_t bEscapeQConsumed, bFsFConsumed, bGdipReady;
  wchar_t wcHighSurrogate;
  uint8 u8ModMask, u8HeldBtnMask;
  uint8 au8ImePassed[256];
  int32 i32WheelRemX, i32WheelRemY;
  ULONGLONG u64LastFsToggleMs;
  DWORD dwLastClipSeq;
  UINT uPngFmt;
  HMODULE hImmMod, hGdipMod, hOleMod;
  ULONG_PTR uGdipTok;
  af_imm_get_ctx_fn pfImmGetCtx;
  af_imm_get_open_fn pfImmGetOpen;
  af_imm_get_conv_fn pfImmGetConv;
  af_imm_get_comp_w_fn pfImmGetCompW;
  af_imm_rel_ctx_fn pfImmRelCtx;
  af_gdip_shut_fn pfGdipShut;
  af_gdip_from_dib_fn pfGdipFromDib;
  af_gdip_from_hbm_fn pfGdipFromHbm;
  af_gdip_save_stm_fn pfGdipSaveStm;
  af_gdip_dispose_fn pfGdipDispose;
  af_ole_mk_stm_fn pfCreateStm;
  af_ole_get_hg_fn pfGetHgFromStm;
} af__win_in_ctx_st;

static af__win_in_ctx_st g_stIn;

/* ---- 1. 106+ 键查表与 Ctrl+Alt+Shift+Q / Ctrl+Alt+F 热键状态机 ---- */

uint16 af_vw_win_vk_to_hid(dm_in uint16 u16Vk, dm_in bool_t bExt) {
  uint8 u8Ext = bExt ? 1u : 0u;
  size_t i = 0u, uN = sizeof(k_astWinHid) / sizeof(k_astWinHid[0]);
  if ((0u == u16Vk) || (u16Vk > 0xFFu)) { return 0u; }
  for (i = 0u; i < uN; i++) {
    if ((k_astWinHid[i].u8Vk == (uint8)u16Vk) && (k_astWinHid[i].u8Ext == u8Ext)) {
      return k_astWinHid[i].u8Hid;
    }
  }
  if (VK_RETURN != u16Vk) {
    for (i = 0u; i < uN; i++) {
      if (k_astWinHid[i].u8Vk == (uint8)u16Vk) { return k_astWinHid[i].u8Hid; }
    }
  }
  return 0u;
}

static uint8 af__hid_mod_bit(dm_in uint16 u16Hid) {
  switch (u16Hid) {
    case 0xE0u: return AF_VW_MOD_LCTRL;
    case 0xE1u: return AF_VW_MOD_LSHIFT;
    case 0xE2u: return AF_VW_MOD_LALT;
    case 0xE3u: return AF_VW_MOD_LGUI;
    case 0xE4u: return AF_VW_MOD_RCTRL;
    case 0xE5u: return AF_VW_MOD_RSHIFT;
    case 0xE6u: return AF_VW_MOD_RALT;
    case 0xE7u: return AF_VW_MOD_RGUI;
    default: return 0u;
  }
}

void af_vw_win_reset_key_state(void) {
  g_stIn.u8ModMask = 0u;
  g_stIn.bEscapeQConsumed = DM_FALSE;
  g_stIn.bFsFConsumed = DM_FALSE;
  g_stIn.u64LastFsToggleMs = 0ULL;
  g_stIn.bImeComposing = DM_FALSE;
  g_stIn.bLastPassedCharEligible = DM_FALSE;
  g_stIn.wcHighSurrogate = 0;
  g_stIn.i32WheelRemX = 0;
  g_stIn.i32WheelRemY = 0;
  memset(g_stIn.au8ImePassed, 0, sizeof(g_stIn.au8ImePassed));
}

static bool_t af__is_stream_foreground(void) {
  HWND hFg = GetForegroundWindow();
  HWND hRoot = (NULL != hFg) ? GetAncestor(hFg, GA_ROOT) : NULL;
  if ((NULL == g_stIn.hStreamWnd) || (NULL == hFg)) { return DM_FALSE; }
  return ((hFg == g_stIn.hStreamWnd) || (hRoot == g_stIn.hStreamWnd) ||
          IsChild(g_stIn.hStreamWnd, hFg))
             ? DM_TRUE
             : DM_FALSE;
}

static uint8 af__live_mod_mask(void) {
  uint8 u8AsyncMask = 0u;
  if (0 != (GetAsyncKeyState(VK_CONTROL) & 0x8000)) { u8AsyncMask |= AF_VW_MOD_LCTRL; }
  if (0 != (GetAsyncKeyState(VK_MENU) & 0x8000)) { u8AsyncMask |= AF_VW_MOD_LALT; }
  if (0 != (GetAsyncKeyState(VK_SHIFT) & 0x8000)) { u8AsyncMask |= AF_VW_MOD_LSHIFT; }
  return (uint8)(u8AsyncMask | g_stIn.u8ModMask);
}

void af_vw_win_input_on_fs_changed(void) {
  if (0 == (GetAsyncKeyState('F') & 0x8000)) {
    g_stIn.bFsFConsumed = DM_FALSE;
  }
}

bool_t af_vw_win_try_fs_hotkey(dm_in uint16 u16Vk, dm_in bool_t bDown, dm_in uint8 u8LiveMods,
                               dm_in uint64 u64NowMs, dm_out bool_t *pbFire) {
  bool_t bCtrl = DM_FALSE, bAlt = DM_FALSE, bShift = DM_FALSE;
  if (NULL != pbFire) { *pbFire = DM_FALSE; }
  if ('F' != u16Vk) { return DM_FALSE; }
  if (!bDown) {
    bool_t bWas = g_stIn.bFsFConsumed;
    g_stIn.bFsFConsumed = DM_FALSE;
    return bWas;
  }
  bCtrl = (0u != (u8LiveMods & (AF_VW_MOD_LCTRL | AF_VW_MOD_RCTRL))) ? DM_TRUE : DM_FALSE;
  bAlt = (0u != (u8LiveMods & (AF_VW_MOD_LALT | AF_VW_MOD_RALT))) ? DM_TRUE : DM_FALSE;
  bShift = (0u != (u8LiveMods & (AF_VW_MOD_LSHIFT | AF_VW_MOD_RSHIFT))) ? DM_TRUE : DM_FALSE;
  if (bCtrl && bAlt && (!bShift)) {
    bool_t bDebounceOk =
        ((0ULL == g_stIn.u64LastFsToggleMs) ||
         ((u64NowMs >= g_stIn.u64LastFsToggleMs) &&
          ((u64NowMs - g_stIn.u64LastFsToggleMs) >= 200ULL)))
            ? DM_TRUE
            : DM_FALSE;
    if ((!g_stIn.bFsFConsumed) && bDebounceOk) {
      g_stIn.u64LastFsToggleMs = u64NowMs;
      if (NULL != pbFire) { *pbFire = DM_TRUE; }
    }
    g_stIn.bFsFConsumed = DM_TRUE;
    return DM_TRUE;
  }
  if (g_stIn.bFsFConsumed) { return DM_TRUE; }
  return DM_FALSE;
}

bool_t af_vw_win_process_key_event(dm_in uint16 u16Vk, dm_in bool_t bExt, dm_in bool_t bDown,
                                   dm_out bool_t *pbEscape, dm_out bool_t *pbToggleFs) {
  uint16 u16Hid = af_vw_win_vk_to_hid(u16Vk, bExt);
  uint8 u8Bit = af__hid_mod_bit(u16Hid);
  bool_t bCtrl = DM_FALSE, bAlt = DM_FALSE, bShift = DM_FALSE;
  if (NULL != pbEscape) { *pbEscape = DM_FALSE; }
  if (NULL != pbToggleFs) { *pbToggleFs = DM_FALSE; }
  if (0u != u8Bit) {
    if (bDown) { g_stIn.u8ModMask |= u8Bit; }
    else { g_stIn.u8ModMask &= (uint8)(~u8Bit); }
  }
  bCtrl = (0u != (g_stIn.u8ModMask & (AF_VW_MOD_LCTRL | AF_VW_MOD_RCTRL))) ? DM_TRUE : DM_FALSE;
  bAlt = (0u != (g_stIn.u8ModMask & (AF_VW_MOD_LALT | AF_VW_MOD_RALT))) ? DM_TRUE : DM_FALSE;
  bShift = (0u != (g_stIn.u8ModMask & (AF_VW_MOD_LSHIFT | AF_VW_MOD_RSHIFT))) ? DM_TRUE : DM_FALSE;
  if (AF_VW_HID_Q == u16Hid) {
    if (bDown && bCtrl && bAlt && bShift) {
      g_stIn.bEscapeQConsumed = DM_TRUE;
      if (NULL != pbEscape) { *pbEscape = DM_TRUE; }
      return DM_TRUE;
    }
    if ((!bDown) && g_stIn.bEscapeQConsumed) { g_stIn.bEscapeQConsumed = DM_FALSE; return DM_TRUE; }
  }
  if (AF_VW_HID_F == u16Hid) {
    if (bDown && bCtrl && bAlt && (!bShift)) {
      if (!g_stIn.bFsFConsumed) {
        g_stIn.bFsFConsumed = DM_TRUE;
        if (NULL != pbToggleFs) { *pbToggleFs = DM_TRUE; }
      }
      return DM_TRUE;
    }
    if ((!bDown) && g_stIn.bFsFConsumed) { g_stIn.bFsFConsumed = DM_FALSE; return DM_TRUE; }
  }
  return DM_FALSE;
}

bool_t af_vw_win_input_on_wnd_key(dm_in UINT uMsg, dm_in WPARAM wParam, dm_in LPARAM lParam) {
  bool_t bDown = ((WM_KEYDOWN == uMsg) || (WM_SYSKEYDOWN == uMsg)) ? DM_TRUE : DM_FALSE;
  bool_t bRepeat = (0 != (lParam & (1L << 30))) ? DM_TRUE : DM_FALSE;
  bool_t bFire = DM_FALSE;
  if (NULL != g_stIn.hKbdHook) { return DM_FALSE; }
  if ((!bDown) && ('F' == wParam)) {
    return af_vw_win_try_fs_hotkey('F', DM_FALSE, 0u, 0ULL, &bFire);
  }
  if (bDown && ('F' == wParam) && (!bRepeat) &&
      af_vw_win_try_fs_hotkey('F', DM_TRUE, af__live_mod_mask(), (uint64)GetTickCount64(), &bFire)) {
    if (bFire) {
      DM_LOG_INFO("[vw_win_in] hotkey Ctrl+Alt+F triggered (fg=1 inhibit=%d full=%d)",
                  g_stIn.bClientInhibitWanted ? 1 : 0, af_vw_win_gfx_is_fullscreen() ? 1 : 0);
      af_vw_win_request_toggle_fullscreen();
    }
    return DM_TRUE;
  }
  return DM_FALSE;
}

/* ---- 2. 动态 imm32.dll、G2 三态 IME 路由与 G1 焦点恢复 WH_KEYBOARD_LL ---- */

static bool_t af__ensure_imm32(void) {
  if (NULL != g_stIn.hImmMod) { return (NULL != g_stIn.pfImmGetCtx) ? DM_TRUE : DM_FALSE; }
  g_stIn.hImmMod = LoadLibraryW(L"imm32.dll");
  if (NULL == g_stIn.hImmMod) { return DM_FALSE; }
  g_stIn.pfImmGetCtx = (af_imm_get_ctx_fn)(void *)GetProcAddress(g_stIn.hImmMod, "ImmGetContext");
  g_stIn.pfImmGetOpen = (af_imm_get_open_fn)(void *)GetProcAddress(g_stIn.hImmMod, "ImmGetOpenStatus");
  g_stIn.pfImmGetConv = (af_imm_get_conv_fn)(void *)GetProcAddress(g_stIn.hImmMod, "ImmGetConversionStatus");
  g_stIn.pfImmGetCompW = (af_imm_get_comp_w_fn)(void *)GetProcAddress(g_stIn.hImmMod, "ImmGetCompositionStringW");
  g_stIn.pfImmRelCtx = (af_imm_rel_ctx_fn)(void *)GetProcAddress(g_stIn.hImmMod, "ImmReleaseContext");
  if ((NULL == g_stIn.pfImmGetCtx) || (NULL == g_stIn.pfImmGetOpen) ||
      (NULL == g_stIn.pfImmGetConv) || (NULL == g_stIn.pfImmGetCompW) || (NULL == g_stIn.pfImmRelCtx)) {
    g_stIn.pfImmGetCtx = NULL;
    return DM_FALSE;
  }
  return DM_TRUE;
}

void af_vw_win_input_refresh_ime(dm_in HWND hWnd) {
  af_himc_t hImc = NULL;
  DWORD dwConv = 0u, dwSent = 0u;
  bool_t bActive = DM_FALSE;
  if ((NULL == hWnd) || (!af__ensure_imm32())) { g_stIn.bImeActive = DM_FALSE; return; }
  hImc = g_stIn.pfImmGetCtx(hWnd);
  if (NULL != hImc) {
    if (g_stIn.pfImmGetOpen(hImc) && g_stIn.pfImmGetConv(hImc, &dwConv, &dwSent) &&
        (0u != (dwConv & AF_VW_IME_NATIVE_MASK))) {
      bActive = DM_TRUE;
    }
    (void)g_stIn.pfImmRelCtx(hWnd, hImc);
  }
  g_stIn.bImeActive = bActive;
}

void af_vw_win_input_on_ime_start(void) { g_stIn.bImeComposing = DM_TRUE; }

void af_vw_win_input_on_ime_end(dm_in HWND hWnd) {
  g_stIn.bImeComposing = DM_FALSE;
  g_stIn.bLastPassedCharEligible = DM_FALSE;
  af_vw_win_input_refresh_ime(hWnd);
}

void af_vw_win_input_on_ime_result(dm_in HWND hWnd) {
  af_himc_t hImc = NULL;
  LONG lBytes = 0;
  wchar_t *pwcBuf = NULL;
  char *pcU8 = NULL;
  int iNeed = 0;
  if ((NULL == hWnd) || (!af__ensure_imm32())) { return; }
  hImc = g_stIn.pfImmGetCtx(hWnd);
  if (NULL == hImc) { return; }
  lBytes = g_stIn.pfImmGetCompW(hImc, AF_VW_GCS_RESULTSTR, NULL, 0u);
  if ((lBytes > 0) && (lBytes <= 16384)) {
    size_t uAlloc = (size_t)lBytes + sizeof(wchar_t);
    pwcBuf = (wchar_t *)dm_calloc_tag(1u, uAlloc, AF_TAG_VIEWER_IN);
    if ((NULL != pwcBuf) && (g_stIn.pfImmGetCompW(hImc, AF_VW_GCS_RESULTSTR, pwcBuf, (DWORD)lBytes) > 0)) {
      iNeed = WideCharToMultiByte(CP_UTF8, 0u, pwcBuf, -1, NULL, 0, NULL, NULL);
      if ((iNeed > 1) && (NULL != (pcU8 = (char *)dm_malloc_tag((size_t)iNeed, AF_TAG_VIEWER_IN)))) {
        if (WideCharToMultiByte(CP_UTF8, 0u, pwcBuf, -1, pcU8, iNeed, NULL, NULL) > 1) {
          af_client_push_text_commit(pcU8);
        }
        dm_mem_zeroize(pcU8, (size_t)iNeed); dm_free_tag(pcU8);
      }
    }
    if (NULL != pwcBuf) { dm_mem_zeroize(pwcBuf, uAlloc); dm_free_tag(pwcBuf); }
  }
  (void)g_stIn.pfImmRelCtx(hWnd, hImc);
}

static bool_t af__is_shift_vk(dm_in uint16 u16Vk) {
  return ((VK_LSHIFT == u16Vk) || (VK_RSHIFT == u16Vk) || (VK_SHIFT == u16Vk)) ? DM_TRUE : DM_FALSE;
}

static bool_t af__is_ime_start_vk(dm_in uint16 u16Vk) {
  if (((u16Vk >= 'A') && (u16Vk <= 'Z')) || ((u16Vk >= '0') && (u16Vk <= '9'))) { return DM_TRUE; }
  if (((u16Vk >= VK_OEM_1) && (u16Vk <= VK_OEM_3)) ||
      ((u16Vk >= VK_OEM_4) && (u16Vk <= VK_OEM_8)) || (VK_OEM_102 == u16Vk)) { return DM_TRUE; }
  return DM_FALSE;
}

static bool_t af__kbd_should_pass_ime(dm_in uint16 u16Vk, dm_in bool_t bDown) {
  uint8 u8SysMod = (uint8)(g_stIn.u8ModMask & AF_VW_MOD_SYS_MASK);
  if (!bDown) {
    if ((u16Vk < 256u) && (0u != g_stIn.au8ImePassed[u16Vk])) {
      g_stIn.au8ImePassed[u16Vk] = 0u;
      return DM_TRUE;
    }
    return DM_FALSE;
  }
  if (0u != u8SysMod) { g_stIn.bLastPassedCharEligible = DM_FALSE; return DM_FALSE; }
  if ((g_stIn.bImeActive || g_stIn.bImeComposing) && af__is_shift_vk(u16Vk)) {
    if (u16Vk < 256u) { g_stIn.au8ImePassed[u16Vk] = 1u; }
    return DM_TRUE;
  }
  if (g_stIn.bImeComposing || (g_stIn.bImeActive && af__is_ime_start_vk(u16Vk))) {
    if (u16Vk < 256u) { g_stIn.au8ImePassed[u16Vk] = 1u; }
    g_stIn.bLastPassedCharEligible = DM_TRUE;
    return DM_TRUE;
  }
  g_stIn.bLastPassedCharEligible = DM_FALSE;
  return DM_FALSE;
}

static void af__unhook_kbd(void) {
  if (NULL != g_stIn.hKbdHook) { (void)UnhookWindowsHookEx(g_stIn.hKbdHook); g_stIn.hKbdHook = NULL; }
}

static void af__fire_fs_hotkey(void) {
  af_cli_in_ev_st stRel;
  memset(&stRel, 0, sizeof(stRel));
  stRel.u8Flags = AF_IN_FLAG_RELEASE_ALL;
  (void)af_client_push_input(&stRel);
  DM_LOG_INFO("[vw_win_in] hotkey Ctrl+Alt+F triggered (fg=1 inhibit=%d full=%d)",
              g_stIn.bClientInhibitWanted ? 1 : 0, af_vw_win_gfx_is_fullscreen() ? 1 : 0);
  af_vw_win_request_toggle_fullscreen();
}

static LRESULT CALLBACK af__kbd_ll_proc(int iCode, WPARAM wParam, LPARAM lParam) {
  const KBDLLHOOKSTRUCT *pstKb = (const KBDLLHOOKSTRUCT *)lParam;
  bool_t bDown = DM_FALSE, bExt = DM_FALSE, bStreamFg = DM_FALSE;
  bool_t bEscape = DM_FALSE, bToggleFs = DM_FALSE, bFireFs = DM_FALSE;
  uint16 u16Vk = 0u, u16Hid = 0u;
  uint8 u8ModBit = 0u;
  if ((HC_ACTION != iCode) || (NULL == pstKb)) {
    return CallNextHookEx(g_stIn.hKbdHook, iCode, wParam, lParam);
  }
  u16Vk = (uint16)pstKb->vkCode;
  bDown = ((WM_KEYDOWN == wParam) || (WM_SYSKEYDOWN == wParam)) ? DM_TRUE : DM_FALSE;
  bExt = (0u != (pstKb->flags & LLKHF_EXTENDED)) ? DM_TRUE : DM_FALSE;
  bStreamFg = af__is_stream_foreground();
  u8ModBit = af__hid_mod_bit(af_vw_win_vk_to_hid(u16Vk, bExt));
  if (!bDown) {
    if (0u != u8ModBit) { g_stIn.u8ModMask &= (uint8)(~u8ModBit); }
    if ('F' == u16Vk) {
      bool_t bWasFs = af_vw_win_try_fs_hotkey(u16Vk, DM_FALSE, 0u, 0ULL, &bFireFs);
      if (bWasFs && bStreamFg) { return 1; }
    }
    if (('Q' == u16Vk) && g_stIn.bEscapeQConsumed) {
      g_stIn.bEscapeQConsumed = DM_FALSE;
      if (bStreamFg) { return 1; }
    }
  }
  if (!bStreamFg) { return CallNextHookEx(g_stIn.hKbdHook, iCode, wParam, lParam); }
  if (bDown && (0u != u8ModBit)) { g_stIn.u8ModMask |= u8ModBit; }
  if (bDown && ('F' == u16Vk) &&
      af_vw_win_try_fs_hotkey(u16Vk, DM_TRUE, af__live_mod_mask(), (uint64)GetTickCount64(), &bFireFs)) {
    if (bFireFs) { af__fire_fs_hotkey(); }
    return 1;
  }
  if ((!g_stIn.bClientInhibitWanted) || (!g_stIn.bFocusActive)) {
    return CallNextHookEx(g_stIn.hKbdHook, iCode, wParam, lParam);
  }
  if (af_vw_win_process_key_event(u16Vk, bExt, bDown, &bEscape, &bToggleFs)) {
    if (bEscape) {
      af_vw_win_input_set_inhibit(DM_FALSE);
      af_vw_win_reset_key_state();
      af_client_on_escape_hotkey();
    } else if (bToggleFs) {
      af__fire_fs_hotkey();
    }
    return 1;
  }
  if (af__kbd_should_pass_ime(u16Vk, bDown)) { return CallNextHookEx(g_stIn.hKbdHook, iCode, wParam, lParam); }
  u16Hid = af_vw_win_vk_to_hid(u16Vk, bExt);
  if (0u != u16Hid) {
    af_cli_in_ev_st stEv;
    memset(&stEv, 0, sizeof(stEv));
    stEv.u8Kind = AF_EV_KEY; stEv.u16HidUsage = u16Hid; stEv.bDown = bDown;
    (void)af_client_push_input(&stEv);
    return 1;
  }
  return CallNextHookEx(g_stIn.hKbdHook, iCode, wParam, lParam);
}

static void af__sync_kbd_hook(void) {
  if (NULL == g_stIn.hStreamWnd) {
    af__unhook_kbd();
    af_vw_win_reset_key_state();
    return;
  }
  if (NULL == g_stIn.hKbdHook) {
    af_vw_win_reset_key_state();
    g_stIn.hKbdHook = SetWindowsHookExW(WH_KEYBOARD_LL, af__kbd_ll_proc, GetModuleHandleW(NULL), 0u);
    if (NULL == g_stIn.hKbdHook) {
      DM_LOG_WARN("WH_KEYBOARD_LL install failed gle=%lu", (unsigned long)GetLastError());
    }
  }
}

void af_vw_win_input_set_inhibit(dm_in bool_t bEnable) {
  g_stIn.bClientInhibitWanted = bEnable;
  if (!bEnable) {
    af_vw_win_reset_key_state();
  } else if (af__is_stream_foreground()) {
    g_stIn.bFocusActive = DM_TRUE;
  }
  af__sync_kbd_hook();
}

void af_vw_win_input_on_focus_gain(dm_in HWND hWnd) {
  if ((NULL == g_stIn.hStreamWnd) || (hWnd != g_stIn.hStreamWnd)) { return; }
  g_stIn.bFocusActive = DM_TRUE;
  af_vw_win_input_refresh_ime(hWnd);
  af__sync_kbd_hook();
}

void af_vw_win_input_on_focus_lost(void) {
  af_cli_in_ev_st stRel;
  g_stIn.bFocusActive = DM_FALSE;
  if ((0u != g_stIn.u8HeldBtnMask) && (NULL != g_stIn.hStreamWnd) && (GetCapture() == g_stIn.hStreamWnd)) {
    (void)ReleaseCapture();
  }
  g_stIn.u8HeldBtnMask = 0u;
  af_vw_win_reset_key_state();
  memset(&stRel, 0, sizeof(stRel));
  stRel.u8Flags = AF_IN_FLAG_RELEASE_ALL;
  (void)af_client_push_input(&stRel);
}

/* ---- 3. 鼠标单轨绝对坐标 / 捕获与侧键 / 3x3 滚轮归一化 / WM_CHAR ---- */

static float af__clamp01(dm_in float fVal) {
  return (fVal < 0.0f) ? 0.0f : ((fVal > 1.0f) ? 1.0f : fVal);
}

static bool_t af__norm_client_pt(dm_in HWND hWnd, dm_in int32 i32X, dm_in int32 i32Y,
                                 dm_out float *pfNx, dm_out float *pfNy) {
  af_cli_hit_rect_st stC;
  (void)hWnd;
  if (!af_vw_win_gfx_content_rect(&stC) || (stC.i32W <= 0) || (stC.i32H <= 0)) { return DM_FALSE; }
  *pfNx = af__clamp01((float)(i32X - stC.i32X) / (float)stC.i32W);
  *pfNy = af__clamp01((float)(i32Y - stC.i32Y) / (float)stC.i32H);
  return DM_TRUE;
}

void af_vw_win_input_set_stream_hwnd(dm_in HWND hStreamWnd) {
  g_stIn.hStreamWnd = hStreamWnd;
  g_stIn.dwLastClipSeq = GetClipboardSequenceNumber();
  if (NULL != hStreamWnd) {
    g_stIn.bFocusActive = af__is_stream_foreground();
    af_vw_win_input_refresh_ime(hStreamWnd);
    af__sync_kbd_hook();
  } else {
    g_stIn.bFocusActive = DM_FALSE;
    g_stIn.bClientInhibitWanted = DM_FALSE;
    g_stIn.bImeActive = DM_FALSE;
    g_stIn.u8HeldBtnMask = 0u;
    af__unhook_kbd();
    af_vw_win_reset_key_state();
  }
}

void af_vw_win_input_on_raw(dm_in HWND hWnd, dm_in LPARAM lParam) { (void)hWnd; (void)lParam; }

void af_vw_win_input_on_mouse_move(dm_in HWND hWnd, dm_in int32 i32X, dm_in int32 i32Y) {
  af_cli_in_ev_st stEv;
  memset(&stEv, 0, sizeof(stEv));
  if (!af__norm_client_pt(hWnd, i32X, i32Y, &stEv.fNx, &stEv.fNy)) { return; }
  stEv.u8Kind = AF_EV_MOUSE_ABS;
  (void)af_client_push_input(&stEv);
}

bool_t af_vw_win_input_has_btn_held(void) { return (0u != g_stIn.u8HeldBtnMask) ? DM_TRUE : DM_FALSE; }

void af_vw_win_input_on_mouse_btn(dm_in HWND hWnd, dm_in uint8 u8Btn, dm_in bool_t bDown,
                                  dm_in int32 i32X, dm_in int32 i32Y) {
  af_cli_in_ev_st stEv;
  if (u8Btn >= 5u) { return; }
  if (bDown) {
    if (0u == g_stIn.u8HeldBtnMask) { (void)SetCapture(hWnd); }
    g_stIn.u8HeldBtnMask |= (uint8)(1u << u8Btn);
  } else {
    g_stIn.u8HeldBtnMask &= (uint8)(~(1u << u8Btn));
    if ((0u == g_stIn.u8HeldBtnMask) && (GetCapture() == hWnd)) { (void)ReleaseCapture(); }
  }
  memset(&stEv, 0, sizeof(stEv));
  stEv.u8Kind = AF_EV_MOUSE_BTN; stEv.u8Btn = u8Btn; stEv.bDown = bDown;
  if (af__norm_client_pt(hWnd, i32X, i32Y, &stEv.fNx, &stEv.fNy)) { stEv.u8Flags = AF_IN_FLAG_HAS_ABS; }
  (void)af_client_push_input(&stEv);
}

void af_vw_win_input_on_capture_changed(dm_in HWND hWnd) {
  uint8 u8Mask = g_stIn.u8HeldBtnMask, u8Btn = 0u;
  (void)hWnd;
  if (0u == u8Mask) { return; }
  g_stIn.u8HeldBtnMask = 0u;
  for (u8Btn = 0u; u8Btn < 5u; u8Btn++) {
    if (0u != (u8Mask & (uint8)(1u << u8Btn))) {
      af_cli_in_ev_st stEv;
      memset(&stEv, 0, sizeof(stEv));
      stEv.u8Kind = AF_EV_MOUSE_BTN; stEv.u8Btn = u8Btn; stEv.bDown = DM_FALSE;
      (void)af_client_push_input(&stEv);
    }
  }
}

static int32 af__scale_wheel(dm_in int32 i32Raw, dm_io int32 *pi32Rem) {
  int64 i64Num = 0;
  int32 i32Emit = 0;
  if (((i32Raw > 0) && (*pi32Rem < 0)) || ((i32Raw < 0) && (*pi32Rem > 0))) { *pi32Rem = 0; }
  i64Num = (int64)(*pi32Rem) + ((int64)i32Raw * 2LL);
  i32Emit = (int32)(i64Num / 5LL);
  *pi32Rem = (int32)(i64Num % 5LL);
  return i32Emit;
}

void af_vw_win_input_on_wheel(dm_in bool_t bHoriz, dm_in int32 i32Delta) {
  af_cli_in_ev_st stEv;
  int32 i32Scaled = 0;
  if (0 == i32Delta) { return; }
  memset(&stEv, 0, sizeof(stEv));
  if (bHoriz) {
    i32Scaled = af__scale_wheel(-i32Delta, &g_stIn.i32WheelRemX);
    if (0 == i32Scaled) { return; }
    stEv.i32WheelX = i32Scaled;
  } else {
    i32Scaled = af__scale_wheel(i32Delta, &g_stIn.i32WheelRemY);
    if (0 == i32Scaled) { return; }
    stEv.i32WheelY = i32Scaled;
  }
  (void)af_client_push_input(&stEv);
}

void af_vw_win_input_on_char(dm_in WPARAM wParam) {
  wchar_t awcCh[3] = {0, 0, 0};
  char acU8[16];
  if ((wParam >= 0xD800u) && (wParam <= 0xDBFFu)) { g_stIn.wcHighSurrogate = (wchar_t)wParam; return; }
  if ((wParam >= 0xDC00u) && (wParam <= 0xDFFFu)) {
    if (0 == g_stIn.wcHighSurrogate) { return; }
    awcCh[0] = g_stIn.wcHighSurrogate; awcCh[1] = (wchar_t)wParam; g_stIn.wcHighSurrogate = 0;
  } else {
    g_stIn.wcHighSurrogate = 0;
    if ((wParam < 0x20u) || (0x7Fu == wParam)) { return; }
    if ((wParam < 0x80u) && (g_stIn.bImeComposing || (!g_stIn.bLastPassedCharEligible))) { return; }
    if (wParam < 0x80u) { g_stIn.bLastPassedCharEligible = DM_FALSE; }
    awcCh[0] = (wchar_t)wParam;
  }
  if ((DM_SUCCESS == af_vw_win_w_to_u8(awcCh, acU8, sizeof(acU8))) && ('\0' != acU8[0])) {
    af_client_push_text_commit(acU8);
  }
}

/* ---- 4. 剪贴板安全同步（仅图片）与显式 Paste Local（PNG / DIB / BITMAP / 文本） ---- */

static bool_t af__ensure_gdip(void) {
  af_gdip_start_fn pfStart = NULL;
  af__gdip_start_in_st stIn;
  if (g_stIn.bGdipReady) { return DM_TRUE; }
  if (NULL == g_stIn.hGdipMod) { g_stIn.hGdipMod = LoadLibraryW(L"gdiplus.dll"); }
  if (NULL == g_stIn.hOleMod) { g_stIn.hOleMod = LoadLibraryW(L"ole32.dll"); }
  if ((NULL == g_stIn.hGdipMod) || (NULL == g_stIn.hOleMod)) { return DM_FALSE; }
  pfStart = (af_gdip_start_fn)(void *)GetProcAddress(g_stIn.hGdipMod, "GdiplusStartup");
  g_stIn.pfGdipShut = (af_gdip_shut_fn)(void *)GetProcAddress(g_stIn.hGdipMod, "GdiplusShutdown");
  g_stIn.pfGdipFromDib = (af_gdip_from_dib_fn)(void *)GetProcAddress(g_stIn.hGdipMod, "GdipCreateBitmapFromGdiDib");
  g_stIn.pfGdipFromHbm = (af_gdip_from_hbm_fn)(void *)GetProcAddress(g_stIn.hGdipMod, "GdipCreateBitmapFromHBITMAP");
  g_stIn.pfGdipSaveStm = (af_gdip_save_stm_fn)(void *)GetProcAddress(g_stIn.hGdipMod, "GdipSaveImageToStream");
  g_stIn.pfGdipDispose = (af_gdip_dispose_fn)(void *)GetProcAddress(g_stIn.hGdipMod, "GdipDisposeImage");
  g_stIn.pfCreateStm = (af_ole_mk_stm_fn)(void *)GetProcAddress(g_stIn.hOleMod, "CreateStreamOnHGlobal");
  g_stIn.pfGetHgFromStm = (af_ole_get_hg_fn)(void *)GetProcAddress(g_stIn.hOleMod, "GetHGlobalFromStream");
  if ((NULL == pfStart) || (NULL == g_stIn.pfGdipShut) || (NULL == g_stIn.pfGdipFromDib) ||
      (NULL == g_stIn.pfGdipFromHbm) || (NULL == g_stIn.pfGdipSaveStm) ||
      (NULL == g_stIn.pfGdipDispose) || (NULL == g_stIn.pfCreateStm) || (NULL == g_stIn.pfGetHgFromStm)) {
    return DM_FALSE;
  }
  memset(&stIn, 0, sizeof(stIn));
  stIn.u32Ver = 1u;
  if (0 == pfStart(&g_stIn.uGdipTok, &stIn, NULL)) { g_stIn.bGdipReady = DM_TRUE; }
  return g_stIn.bGdipReady;
}

static bool_t af__gdip_bmp_push_png(dm_io void *pBmp) {
  IStream *pStm = NULL;
  HGLOBAL hMem = NULL;
  STATSTG stStat;
  bool_t bOk = DM_FALSE;
  if ((NULL == pBmp) || FAILED(g_stIn.pfCreateStm(NULL, TRUE, &pStm)) || (NULL == pStm)) { return DM_FALSE; }
  memset(&stStat, 0, sizeof(stStat));
  if ((0 == g_stIn.pfGdipSaveStm(pBmp, pStm, &kAfClsidPngEnc, NULL)) &&
      SUCCEEDED(IStream_Stat(pStm, &stStat, STATFLAG_NONAME)) &&
      SUCCEEDED(g_stIn.pfGetHgFromStm(pStm, &hMem)) && (NULL != hMem)) {
    uint64 u64Len = (uint64)stStat.cbSize.QuadPart;
    const uint8 *pu8Png = (const uint8 *)GlobalLock(hMem);
    if (NULL != pu8Png) {
      if ((u64Len >= 8u) && (u64Len <= AF_VW_CLIP_PNG_SZ)) {
        (void)af_client_push_clip_png(pu8Png, (uint32)u64Len);
        bOk = DM_TRUE;
      }
      (void)GlobalUnlock(hMem);
    }
  }
  (void)IStream_Release(pStm);
  return bOk;
}

static bool_t af__try_push_clip_dib_fmt(dm_in UINT uFmt) {
  HANDLE hData = NULL;
  SIZE_T uSz = 0u, uOff = 0u;
  const uint8 *pu8Base = NULL;
  const BITMAPINFOHEADER *pstHdr = NULL;
  DWORD dwClr = 0u;
  void *pBmp = NULL;
  bool_t bOk = DM_FALSE;
  if (!IsClipboardFormatAvailable(uFmt)) { return DM_FALSE; }
  hData = GetClipboardData(uFmt);
  if (NULL == hData) { return DM_FALSE; }
  uSz = GlobalSize(hData);
  pu8Base = (const uint8 *)GlobalLock(hData);
  if ((NULL != pu8Base) && (uSz >= sizeof(BITMAPINFOHEADER))) {
    pstHdr = (const BITMAPINFOHEADER *)(const void *)pu8Base;
    if ((pstHdr->biSize >= sizeof(BITMAPINFOHEADER)) && (pstHdr->biSize <= uSz)) {
      if (pstHdr->biBitCount <= 8u) { dwClr = (0u != pstHdr->biClrUsed) ? pstHdr->biClrUsed : (1u << pstHdr->biBitCount); }
      else if (pstHdr->biClrUsed > 0u) { dwClr = pstHdr->biClrUsed; }
      uOff = (SIZE_T)pstHdr->biSize + ((SIZE_T)dwClr * sizeof(RGBQUAD));
      if ((BI_BITFIELDS == pstHdr->biCompression) && (sizeof(BITMAPINFOHEADER) == pstHdr->biSize)) { uOff += 12u; }
      if ((uOff < uSz) && (0 == g_stIn.pfGdipFromDib((const BITMAPINFO *)(const void *)pu8Base,
                                                     (VOID *)(uintptr_t)(pu8Base + uOff), &pBmp)) &&
          (NULL != pBmp)) {
        bOk = af__gdip_bmp_push_png(pBmp);
        (void)g_stIn.pfGdipDispose(pBmp);
      }
    }
  }
  if (NULL != pu8Base) { (void)GlobalUnlock(hData); }
  return bOk;
}

static bool_t af__try_push_clip_png(void) {
  static const uint8 kPngSig[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
  HANDLE hData = NULL;
  SIZE_T uSz = 0u;
  const uint8 *pu8Src = NULL;
  if ((0u == g_stIn.uPngFmt) || (!IsClipboardFormatAvailable(g_stIn.uPngFmt))) { return DM_FALSE; }
  hData = GetClipboardData(g_stIn.uPngFmt);
  if (NULL == hData) { return DM_FALSE; }
  uSz = GlobalSize(hData);
  pu8Src = (const uint8 *)GlobalLock(hData);
  if (NULL != pu8Src) {
    if ((uSz > AF_VW_CLIP_PNG_SZ) || ((uSz >= 8u) && (0 == memcmp(pu8Src, kPngSig, 8u)))) {
      (void)af_client_push_clip_png(pu8Src, (uint32)((uSz > 0xFFFFFFFFu) ? (AF_VW_CLIP_PNG_SZ + 1u) : uSz));
    }
    (void)GlobalUnlock(hData);
    return DM_TRUE;
  }
  return DM_FALSE;
}

static bool_t af__try_push_clip_image(void) {
  void *pBmp = NULL;
  HBITMAP hBm = NULL;
  bool_t bOk = DM_FALSE;
  if (af__try_push_clip_png()) { return DM_TRUE; }
  if (!af__ensure_gdip()) { return DM_FALSE; }
  if (af__try_push_clip_dib_fmt(CF_DIBV5) || af__try_push_clip_dib_fmt(CF_DIB)) { return DM_TRUE; }
  if (IsClipboardFormatAvailable(CF_BITMAP)) {
    hBm = (HBITMAP)GetClipboardData(CF_BITMAP);
    if ((NULL != hBm) && (0 == g_stIn.pfGdipFromHbm(hBm, NULL, &pBmp)) && (NULL != pBmp)) {
      bOk = af__gdip_bmp_push_png(pBmp);
      (void)g_stIn.pfGdipDispose(pBmp);
    }
  }
  return bOk;
}

static void af__try_push_clip_text(void) {
  HANDLE hData = NULL;
  const wchar_t *pwcTxt = NULL;
  int iNeed = 0;
  char *pcU8 = NULL;
  if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) { return; }
  hData = GetClipboardData(CF_UNICODETEXT);
  if (NULL == hData) { return; }
  pwcTxt = (const wchar_t *)GlobalLock(hData);
  if (NULL != pwcTxt) {
    iNeed = WideCharToMultiByte(CP_UTF8, 0u, pwcTxt, -1, NULL, 0, NULL, NULL);
    if ((iNeed > 1) && (NULL != (pcU8 = (char *)dm_malloc_tag((size_t)iNeed, AF_TAG_VIEWER_IN)))) {
      if (WideCharToMultiByte(CP_UTF8, 0u, pwcTxt, -1, pcU8, iNeed, NULL, NULL) > 1) {
        (void)af_client_push_clip_text(pcU8, (uint32)(iNeed - 1));
      }
      dm_mem_zeroize(pcU8, (size_t)iNeed); dm_free_tag(pcU8);
    }
    (void)GlobalUnlock(hData);
  }
}

void af_vw_win_input_on_clipboard(dm_in HWND hWnd) {
  DWORD dwSeq = GetClipboardSequenceNumber();
  if ((NULL == g_stIn.hStreamWnd) || (dwSeq == g_stIn.dwLastClipSeq)) { return; }
  g_stIn.dwLastClipSeq = dwSeq;
  if (!OpenClipboard(hWnd)) { return; }
  /* G3: only non-destructive post-start image sync; NEVER auto-push clipboard text! */
  (void)af__try_push_clip_image();
  (void)CloseClipboard();
}

void af_vw_win_input_paste_local(dm_in HWND hWnd) {
  if (!OpenClipboard(hWnd)) { return; }
  if (!af__try_push_clip_image()) { af__try_push_clip_text(); }
  (void)CloseClipboard();
}

void af_vw_win_input_init(dm_in HWND hMsgWnd) {
  memset(&g_stIn, 0, sizeof(g_stIn));
  g_stIn.hMsgWnd = hMsgWnd;
  g_stIn.uPngFmt = RegisterClipboardFormatW(L"PNG");
  g_stIn.dwLastClipSeq = GetClipboardSequenceNumber();
  if (NULL != hMsgWnd) {
    g_stIn.bClipListening = AddClipboardFormatListener(hMsgWnd) ? DM_TRUE : DM_FALSE;
  }
}

void af_vw_win_input_fini(void) {
  af__unhook_kbd();
  af_vw_win_input_set_stream_hwnd(NULL);
  if (g_stIn.bClipListening && (NULL != g_stIn.hMsgWnd)) {
    (void)RemoveClipboardFormatListener(g_stIn.hMsgWnd);
    g_stIn.bClipListening = DM_FALSE;
  }
  if (g_stIn.bGdipReady && (NULL != g_stIn.pfGdipShut)) {
    g_stIn.pfGdipShut(g_stIn.uGdipTok);
    g_stIn.bGdipReady = DM_FALSE;
  }
  if (NULL != g_stIn.hGdipMod) { (void)FreeLibrary(g_stIn.hGdipMod); g_stIn.hGdipMod = NULL; }
  if (NULL != g_stIn.hOleMod) { (void)FreeLibrary(g_stIn.hOleMod); g_stIn.hOleMod = NULL; }
  if (NULL != g_stIn.hImmMod) { (void)FreeLibrary(g_stIn.hImmMod); g_stIn.hImmMod = NULL; }
  g_stIn.hMsgWnd = NULL;
  af_vw_win_reset_key_state();
}
