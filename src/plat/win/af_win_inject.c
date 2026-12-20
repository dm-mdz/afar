/**
 ******************************************************************************
 * @file    af_win_inject.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows SendInput 实时键鼠/滚轮/Unicode/Pencil 注入、修饰键防卡死与 UIPI/安全桌面检测。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_inject"

#include "af_win_int.h"
#include "af_direct_proto.h"
#include <dm/diag.h>

#include <math.h>
#include <string.h>

#define AF_WIN_HID_EXT_BIT    0x0100u
#define AF_WIN_HID_VK_MASK    0x00FFu
#define AF_H(vk)              ((uint16)(vk))
#define AF_HE(vk)             ((uint16)((vk) | AF_WIN_HID_EXT_BIT))

#define AF_WIN_MOD_SHIFT      0x00020000ULL
#define AF_WIN_MOD_CONTROL    0x00040000ULL
#define AF_WIN_MOD_ALTERNATE  0x00080000ULL
#define AF_WIN_MOD_COMMAND    0x00100000ULL

#define AF_WIN_WHEEL_NUM      5LL
#define AF_WIN_WHEEL_DEN      2LL
#define AF_WIN_WHEEL_DETENT   120LL
#define AF_WIN_WHEEL_STEP_NUM (AF_WIN_WHEEL_DETENT * AF_WIN_WHEEL_DEN)
#define AF_WIN_WHEEL_CLAMP    32760LL
#define AF_WIN_UNI_CHUNK_MAX  20u

typedef UINT (*af_win_send_input_fn)(dm_in UINT uCount, dm_in const INPUT *pstInputs,
                                     dm_in int iCbSize);
typedef bool_t (*af_win_detent_probe_fn)(void);
typedef bool_t (*af_win_attach_desk_fn)(dm_out bool_t *pbIsDefaultOut);
typedef bool_t (*af_win_is_sys_fn)(void);
typedef void (*af_win_send_sas_fn)(void);
typedef uint64 (*af_win_now_ms_fn)(void);
typedef VOID (WINAPI *af_win_sas_api_fn)(BOOL bAsUser);

/* ============================ USB HID Page 0x07 -> Win32 VK + EXT ============================ */

static const uint16 g_au16WinHidMap[256] = {
    /* A - Z (0x04..0x1D) */
    [0x04] = AF_H('A'), [0x05] = AF_H('B'), [0x06] = AF_H('C'), [0x07] = AF_H('D'),
    [0x08] = AF_H('E'), [0x09] = AF_H('F'), [0x0A] = AF_H('G'), [0x0B] = AF_H('H'),
    [0x0C] = AF_H('I'), [0x0D] = AF_H('J'), [0x0E] = AF_H('K'), [0x0F] = AF_H('L'),
    [0x10] = AF_H('M'), [0x11] = AF_H('N'), [0x12] = AF_H('O'), [0x13] = AF_H('P'),
    [0x14] = AF_H('Q'), [0x15] = AF_H('R'), [0x16] = AF_H('S'), [0x17] = AF_H('T'),
    [0x18] = AF_H('U'), [0x19] = AF_H('V'), [0x1A] = AF_H('W'), [0x1B] = AF_H('X'),
    [0x1C] = AF_H('Y'), [0x1D] = AF_H('Z'),
    /* 1 - 9, 0 (0x1E..0x27) */
    [0x1E] = AF_H('1'), [0x1F] = AF_H('2'), [0x20] = AF_H('3'), [0x21] = AF_H('4'),
    [0x22] = AF_H('5'), [0x23] = AF_H('6'), [0x24] = AF_H('7'), [0x25] = AF_H('8'),
    [0x26] = AF_H('9'), [0x27] = AF_H('0'),
    /* 控制与 OEM 符号键 (0x28..0x39) */
    [0x28] = AF_H(VK_RETURN), [0x29] = AF_H(VK_ESCAPE), [0x2A] = AF_H(VK_BACK),
    [0x2B] = AF_H(VK_TAB), [0x2C] = AF_H(VK_SPACE), [0x2D] = AF_H(VK_OEM_MINUS),
    [0x2E] = AF_H(VK_OEM_PLUS), [0x2F] = AF_H(VK_OEM_4), [0x30] = AF_H(VK_OEM_6),
    [0x31] = AF_H(VK_OEM_5), [0x32] = AF_H(VK_OEM_5), [0x33] = AF_H(VK_OEM_1),
    [0x34] = AF_H(VK_OEM_7), [0x35] = AF_H(VK_OEM_3), [0x36] = AF_H(VK_OEM_COMMA),
    [0x37] = AF_H(VK_OEM_PERIOD), [0x38] = AF_H(VK_OEM_2), [0x39] = AF_H(VK_CAPITAL),
    /* F1 - F12 (0x3A..0x45) */
    [0x3A] = AF_H(VK_F1), [0x3B] = AF_H(VK_F2), [0x3C] = AF_H(VK_F3), [0x3D] = AF_H(VK_F4),
    [0x3E] = AF_H(VK_F5), [0x3F] = AF_H(VK_F6), [0x40] = AF_H(VK_F7), [0x41] = AF_H(VK_F8),
    [0x42] = AF_H(VK_F9), [0x43] = AF_H(VK_F10), [0x44] = AF_H(VK_F11), [0x45] = AF_H(VK_F12),
    /* 编辑与扩展导航键 (0x46..0x52) */
    [0x46] = AF_H(VK_SNAPSHOT), [0x47] = AF_H(VK_SCROLL), [0x48] = AF_H(VK_PAUSE),
    [0x49] = AF_HE(VK_INSERT), [0x4A] = AF_HE(VK_HOME), [0x4B] = AF_HE(VK_PRIOR),
    [0x4C] = AF_HE(VK_DELETE), [0x4D] = AF_HE(VK_END), [0x4E] = AF_HE(VK_NEXT),
    [0x4F] = AF_HE(VK_RIGHT), [0x50] = AF_HE(VK_LEFT), [0x51] = AF_HE(VK_DOWN),
    [0x52] = AF_HE(VK_UP),
    /* 小键盘与菜单键 (0x53..0x67) */
    [0x53] = AF_H(VK_NUMLOCK), [0x54] = AF_HE(VK_DIVIDE), [0x55] = AF_H(VK_MULTIPLY),
    [0x56] = AF_H(VK_SUBTRACT), [0x57] = AF_H(VK_ADD), [0x58] = AF_HE(VK_RETURN),
    [0x59] = AF_H(VK_NUMPAD1), [0x5A] = AF_H(VK_NUMPAD2), [0x5B] = AF_H(VK_NUMPAD3),
    [0x5C] = AF_H(VK_NUMPAD4), [0x5D] = AF_H(VK_NUMPAD5), [0x5E] = AF_H(VK_NUMPAD6),
    [0x5F] = AF_H(VK_NUMPAD7), [0x60] = AF_H(VK_NUMPAD8), [0x61] = AF_H(VK_NUMPAD9),
    [0x62] = AF_H(VK_NUMPAD0), [0x63] = AF_H(VK_DECIMAL), [0x64] = AF_H(VK_OEM_102),
    [0x65] = AF_HE(VK_APPS), [0x67] = AF_H(VK_OEM_PLUS),
    /* F13 - F24 (0x68..0x73) */
    [0x68] = AF_H(VK_F13), [0x69] = AF_H(VK_F14), [0x6A] = AF_H(VK_F15), [0x6B] = AF_H(VK_F16),
    [0x6C] = AF_H(VK_F17), [0x6D] = AF_H(VK_F18), [0x6E] = AF_H(VK_F19), [0x6F] = AF_H(VK_F20),
    [0x70] = AF_H(VK_F21), [0x71] = AF_H(VK_F22), [0x72] = AF_H(VK_F23), [0x73] = AF_H(VK_F24),
    /* 8 个左右修饰键 (0xE0..0xE7) */
    [0xE0] = AF_H(VK_LCONTROL), [0xE1] = AF_H(VK_LSHIFT), [0xE2] = AF_H(VK_LMENU),
    [0xE3] = AF_HE(VK_LWIN), [0xE4] = AF_HE(VK_RCONTROL), [0xE5] = AF_H(VK_RSHIFT),
    [0xE6] = AF_HE(VK_RMENU), [0xE7] = AF_HE(VK_RWIN),
};

#undef AF_H
#undef AF_HE

/* ============================ 运行态与测试注入钩子 ============================ */

typedef struct af__win_inj_diag
{
  dm_diag_u64_st u64MouseEv;
  dm_diag_u64_st u64DragEv;
  dm_diag_u64_st u64ScrollEv;
  dm_diag_u64_st u64KeyEv;
  dm_diag_u64_st u64InjectFail;
  dm_diag_u64_st u64FailWarnNs;
  dm_diag_u64_st u64L3UntilNs;
} af__win_inj_diag_st;

static af__win_inj_diag_st g_stWinInjDiag;
static uint8 g_u8WinHeldModMask = 0u;
static int64 g_i64WheelAccX = 0;
static int64 g_i64WheelAccY = 0;
static bool_t g_bWheelLastDetent = DM_FALSE;
static af_win_send_input_fn g_pfWinSendInput = NULL;
static af_win_detent_probe_fn g_pfWinDetentProbe = NULL;
static af_win_attach_desk_fn g_pfWinAttachDesk = NULL;
static af_win_is_sys_fn g_pfWinIsSys = NULL;
static af_win_send_sas_fn g_pfWinSendSas = NULL;
static af_win_now_ms_fn g_pfWinNowMs = NULL;
static uint64 g_u64LastDeskAttachMs = 0u;
static bool_t g_bWinVDeskOverride = DM_FALSE;
static int32 g_ai32WinVDesk[4] = {0, 0, 0, 0};

void af_win_inject_set_send_hook(dm_in af_win_send_input_fn pfHook) { g_pfWinSendInput = pfHook; }
void af_win_inject_set_detent_hook(dm_in af_win_detent_probe_fn pfHook) { g_pfWinDetentProbe = pfHook; }
void af_win_inject_set_desk_hook(dm_in af_win_attach_desk_fn pfHook) { g_pfWinAttachDesk = pfHook; }
void af_win_inject_set_sys_hook(dm_in af_win_is_sys_fn pfHook) { g_pfWinIsSys = pfHook; }
void af_win_inject_set_sas_hook(dm_in af_win_send_sas_fn pfHook) { g_pfWinSendSas = pfHook; }
void af_win_inject_set_now_hook(dm_in af_win_now_ms_fn pfHook) { g_pfWinNowMs = pfHook; }

void af_win_inject_set_vdesk_override(dm_in bool_t bEnable, dm_in const int32 ai32VDesk[4])
{
  g_bWinVDeskOverride = bEnable;
  if (bEnable && (NULL != ai32VDesk))
  {
    memcpy(g_ai32WinVDesk, ai32VDesk, sizeof(g_ai32WinVDesk));
  }
  else
  {
    memset(g_ai32WinVDesk, 0, sizeof(g_ai32WinVDesk));
  }
}

static void af__win_inj_log_summary(dm_in const char *pcTag)
{
  uint64 u64Mouse = dm_diag_load(&g_stWinInjDiag.u64MouseEv);
  uint64 u64Drag = dm_diag_load(&g_stWinInjDiag.u64DragEv);
  uint64 u64Scroll = dm_diag_load(&g_stWinInjDiag.u64ScrollEv);
  uint64 u64Kbd = dm_diag_load(&g_stWinInjDiag.u64KeyEv);
  uint64 u64Fail = dm_diag_load(&g_stWinInjDiag.u64InjectFail);

  if ((u64Mouse > 0ULL) || (u64Drag > 0ULL) || (u64Scroll > 0ULL) || (u64Kbd > 0ULL) ||
      (u64Fail > 0ULL))
  {
    DM_LOG_INFO("win_inject %s: mouse=%llu drag=%llu scroll=%llu kbd=%llu fail=%llu", pcTag,
                (unsigned long long)u64Mouse, (unsigned long long)u64Drag,
                (unsigned long long)u64Scroll, (unsigned long long)u64Kbd,
                (unsigned long long)u64Fail);
  }
}

static void af__win_inj_diag_clear(void)
{
  dm_diag_store(&g_stWinInjDiag.u64MouseEv, 0ULL);
  dm_diag_store(&g_stWinInjDiag.u64DragEv, 0ULL);
  dm_diag_store(&g_stWinInjDiag.u64ScrollEv, 0ULL);
  dm_diag_store(&g_stWinInjDiag.u64KeyEv, 0ULL);
  dm_diag_store(&g_stWinInjDiag.u64InjectFail, 0ULL);
  dm_diag_store(&g_stWinInjDiag.u64FailWarnNs, 0ULL);
  dm_diag_store(&g_stWinInjDiag.u64L3UntilNs, 0ULL);
}

void af_win_inject_reset_state(void)
{
  af__win_inj_log_summary("reset");
  af__win_inj_diag_clear();
  g_u8WinHeldModMask = 0u;
  g_i64WheelAccX = 0;
  g_i64WheelAccY = 0;
  g_bWheelLastDetent = DM_FALSE;
  g_pfWinSendInput = NULL;
  g_pfWinDetentProbe = NULL;
  g_pfWinAttachDesk = NULL;
  g_pfWinIsSys = NULL;
  g_pfWinSendSas = NULL;
  g_pfWinNowMs = NULL;
  g_u64LastDeskAttachMs = 0u;
  g_bWinVDeskOverride = DM_FALSE;
  memset(g_ai32WinVDesk, 0, sizeof(g_ai32WinVDesk));
  af_win_sec_inject_set_hooks(NULL, NULL);
}

uint8 af_win_inject_held_mod_mask(void) { return g_u8WinHeldModMask; }

static bool_t af__win_is_local_system(void)
{
  if (NULL != g_pfWinIsSys) { return g_pfWinIsSys(); }
  return af_win_is_local_system();
}

static bool_t af__win_ensure_input_desktop(dm_in bool_t bForce)
{
  uint64 u64Now = (NULL != g_pfWinNowMs) ? g_pfWinNowMs() : GetTickCount64();

  if ((!bForce) && (0u != g_u64LastDeskAttachMs) && ((u64Now - g_u64LastDeskAttachMs) < 100u))
  {
    return DM_TRUE;
  }
  g_u64LastDeskAttachMs = u64Now;
  if (NULL != g_pfWinAttachDesk) { return g_pfWinAttachDesk(NULL); }
  if (NULL != g_pfWinSendInput) { return DM_TRUE; }
  return af_win_input_desktop_is_default();
}

static void af__win_trigger_sas(void)
{
  HMODULE hSas = NULL;

  if (NULL != g_pfWinSendSas) { g_pfWinSendSas(); return; }
  hSas = LoadLibraryExW(L"sas.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (NULL == hSas) { return; }
  {
    af_win_sas_api_fn pfSas = (af_win_sas_api_fn)GetProcAddress(hSas, "SendSAS");
    if (NULL != pfSas) { pfSas(FALSE); }
  }
  (void)FreeLibrary(hSas);
}

static UINT af__win_send_input(dm_in UINT uCount, dm_io INPUT *pstInputs)
{
  UINT uSent = 0u;

  if ((0u == uCount) || (NULL == pstInputs)) { return 0u; }
  if (NULL == g_pfWinSendInput)
  {
    if (!af_win_input_desktop_is_default())
    {
      uSent = af_win_send_input_clean_thread(uCount, pstInputs);
    }
    else
    {
      uSent = SendInput(uCount, pstInputs, (int)sizeof(INPUT));
      if (0u == uSent) { uSent = af_win_send_input_clean_thread(uCount, pstInputs); }
    }
  }
  else
  {
    (void)af__win_ensure_input_desktop(DM_FALSE);
    uSent = g_pfWinSendInput(uCount, pstInputs, (int)sizeof(INPUT));
    if ((0u == uSent) && (NULL != g_pfWinAttachDesk) && af__win_ensure_input_desktop(DM_TRUE))
    {
      uSent = g_pfWinSendInput(uCount, pstInputs, (int)sizeof(INPUT));
    }
  }
  if (uSent < uCount)
  {
    dm_diag_inc(&g_stWinInjDiag.u64InjectFail);
    if (dm_diag_warn_allow(&g_stWinInjDiag.u64FailWarnNs, DM_DIAG_WARN_WIN_NS))
    {
      DM_LOG_WARN("SendInput failed sent=%u/%u err=%lu", (unsigned)uSent, (unsigned)uCount,
                  (unsigned long)GetLastError());
    }
  }
  return uSent;
}

static void af__win_get_vdesk(dm_out int32 ai32VDesk[4])
{
  if (g_bWinVDeskOverride)
  {
    memcpy(ai32VDesk, g_ai32WinVDesk, sizeof(g_ai32WinVDesk));
    return;
  }
  ai32VDesk[0] = (int32)GetSystemMetrics(SM_XVIRTUALSCREEN);
  ai32VDesk[1] = (int32)GetSystemMetrics(SM_YVIRTUALSCREEN);
  ai32VDesk[2] = (int32)GetSystemMetrics(SM_CXVIRTUALSCREEN);
  ai32VDesk[3] = (int32)GetSystemMetrics(SM_CYVIRTUALSCREEN);
}

/* ============================ 虚拟桌面坐标归一化与鼠标拆包（GV-1） ============================ */

static LONG af__norm_axis(dm_in double dVal, dm_in int32 i32Origin, dm_in int32 i32Span)
{
  double dDen = (i32Span > 1) ? (double)i32Span : 1.0;
  double dFloor = 0.0;

  if (!isfinite(dVal)) { return 0L; }
  dFloor = floor((((dVal - (double)i32Origin) + 0.5) * 65536.0) / dDen);
  if (dFloor < 0.0) { return 0L; }
  if (dFloor > 65535.0) { return 65535L; }
  return (LONG)dFloor;
}

void af_win_inject_norm_coord(dm_in double dX, dm_in double dY, dm_in const int32 ai32VDesk[4],
                              dm_out LONG *plAbsX, dm_out LONG *plAbsY)
{
  int32 i32Vx = (NULL != ai32VDesk) ? ai32VDesk[0] : 0;
  int32 i32Vy = (NULL != ai32VDesk) ? ai32VDesk[1] : 0;
  int32 i32Vw = (NULL != ai32VDesk) ? ai32VDesk[2] : 0;
  int32 i32Vh = (NULL != ai32VDesk) ? ai32VDesk[3] : 0;

  if (NULL != plAbsX) { *plAbsX = af__norm_axis(dX, i32Vx, i32Vw); }
  if (NULL != plAbsY) { *plAbsY = af__norm_axis(dY, i32Vy, i32Vh); }
}

static DWORD af__mouse_btn_flag(dm_in uint8 u8Btn, dm_in bool_t bDown)
{
  if (1u == u8Btn) { return bDown ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP; }
  if (2u == u8Btn) { return bDown ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP; }
  if ((3u == u8Btn) || (4u == u8Btn)) { return bDown ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP; }
  return bDown ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
}

UINT af_win_inject_build_mouse(dm_in const af_inject_mouse_st *pstEv,
                               dm_in const int32 ai32VDesk[4], dm_out INPUT astOut[2])
{
  LONG lAbsX = 0L;
  LONG lAbsY = 0L;

  if ((NULL == pstEv) || (NULL == astOut) || (pstEv->u8Kind > 3u)) { return 0u; }
  memset(astOut, 0, sizeof(INPUT) * 2u);
  af_win_inject_norm_coord(pstEv->dX, pstEv->dY, ai32VDesk, &lAbsX, &lAbsY);
  astOut[0].type = INPUT_MOUSE;
  astOut[0].mi.dx = lAbsX;
  astOut[0].mi.dy = lAbsY;
  astOut[0].mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;

  if ((1u == pstEv->u8Kind) || (2u == pstEv->u8Kind))
  {
    if (pstEv->u8Btn >= 5u) { return 1u; }
    astOut[1].type = INPUT_MOUSE;
    astOut[1].mi.dwFlags =
        af__mouse_btn_flag(pstEv->u8Btn, (1u == pstEv->u8Kind) ? DM_TRUE : DM_FALSE);
    if (3u == pstEv->u8Btn) { astOut[1].mi.mouseData = XBUTTON1; }
    else if (4u == pstEv->u8Btn) { astOut[1].mi.mouseData = XBUTTON2; }
    return 2u;
  }
  return 1u;
}

void af_plat_inject_mouse(dm_in const af_inject_mouse_st *pstEv)
{
  int32 ai32VDesk[4];
  INPUT astIn[2];
  UINT uCnt = 0u;

  if (NULL == pstEv) { return; }
  dm_diag_inc(&g_stWinInjDiag.u64MouseEv);
  if (3u == pstEv->u8Kind) { dm_diag_inc(&g_stWinInjDiag.u64DragEv); }
  if (dm_diag_l3_enabled(&g_stWinInjDiag.u64L3UntilNs) &&
      ((1u == pstEv->u8Kind) || (2u == pstEv->u8Kind)))
  {
    DM_LOG_INFO("win_inject trace mouse kind=%u btn=%u pos=(%.1f,%.1f)", (unsigned)pstEv->u8Kind,
                (unsigned)pstEv->u8Btn, pstEv->dX, pstEv->dY);
  }
  af__win_get_vdesk(ai32VDesk);
  uCnt = af_win_inject_build_mouse(pstEv, ai32VDesk, astIn);
  if (uCnt > 0u) { (void)af__win_send_input(uCnt, astIn); }
}

/* ============== 滚轮自适应路由：UWP/WinUI 整格 120 与 Win32 丝滑细粒度（AF-024） ============== */

static bool_t af__win_hwnd_is_uwp_xaml(dm_in HWND hWnd)
{
  WCHAR awcCls[64];

  if ((NULL == hWnd) || (0 == GetClassNameW(hWnd, awcCls, (int)(sizeof(awcCls) / sizeof(awcCls[0])))))
  {
    return DM_FALSE;
  }
  if ((0 == _wcsicmp(awcCls, L"ApplicationFrameWindow")) ||
      (0 == _wcsicmp(awcCls, L"Windows.UI.Core.CoreWindow")) ||
      (0 == _wcsicmp(awcCls, L"Xaml_WindowedPopupClass")) ||
      (0 == _wcsicmp(awcCls, L"Windows.UI.Input.InputSite.WindowClass")))
  {
    return DM_TRUE;
  }
  return DM_FALSE;
}

static bool_t af__win_scroll_needs_detent(void)
{
  POINT stPt;
  HWND hWnd = NULL;
  HWND hRoot = NULL;

  if (NULL != g_pfWinDetentProbe)
  {
    return g_pfWinDetentProbe();
  }
  if (!GetCursorPos(&stPt))
  {
    return DM_FALSE;
  }
  hWnd = WindowFromPoint(stPt);
  if (NULL == hWnd)
  {
    return DM_FALSE;
  }
  if (af__win_hwnd_is_uwp_xaml(hWnd))
  {
    return DM_TRUE;
  }
  hRoot = GetAncestor(hWnd, GA_ROOT);
  return ((NULL != hRoot) && (hRoot != hWnd) && af__win_hwnd_is_uwp_xaml(hRoot)) ? DM_TRUE : DM_FALSE;
}

/* UWP/WinUI XAML ScrollViewer 需 120 整格；Win32 支持 5/2 细粒度平滑，反向即清余数消死区。 */
static int32 af__wheel_step(dm_in int32 i32Delta, dm_io int64 *pi64Acc, dm_in bool_t bDetent)
{
  int64 i64Den = bDetent ? AF_WIN_WHEEL_STEP_NUM : AF_WIN_WHEEL_DEN;
  int64 i64Unit = bDetent ? AF_WIN_WHEEL_DETENT : 1LL;
  int64 i64Emit = 0;

  if (0 == i32Delta) { return 0; }
  if (((i32Delta > 0) && (*pi64Acc < 0)) || ((i32Delta < 0) && (*pi64Acc > 0))) { *pi64Acc = 0; }
  *pi64Acc += ((int64)i32Delta * AF_WIN_WHEEL_NUM);
  i64Emit = ((*pi64Acc) / i64Den) * i64Unit;
  *pi64Acc = (*pi64Acc) % i64Den;
  if (i64Emit > AF_WIN_WHEEL_CLAMP) { i64Emit = AF_WIN_WHEEL_CLAMP; }
  if (i64Emit < (-AF_WIN_WHEEL_CLAMP)) { i64Emit = -AF_WIN_WHEEL_CLAMP; }
  return (int32)i64Emit;
}

void af_plat_inject_scroll(dm_in int32 i32Dx, dm_in int32 i32Dy, dm_in uint64 u64Flags)
{
  INPUT astIn[2];
  UINT uCnt = 0u;
  bool_t bDetent = af__win_scroll_needs_detent();
  int32 i32EmitY = 0;
  int32 i32EmitX = 0;

  (void)u64Flags;
  if (bDetent != g_bWheelLastDetent)
  {
    g_i64WheelAccX = 0;
    g_i64WheelAccY = 0;
    g_bWheelLastDetent = bDetent;
  }
  /* Windows MOUSEEVENTF_HWHEEL 正值向右，与 macOS/iPad 水平增量方向相反，平台层统一取反 */
  i32EmitY = af__wheel_step(i32Dy, &g_i64WheelAccY, bDetent);
  i32EmitX = af__wheel_step(-i32Dx, &g_i64WheelAccX, bDetent);
  memset(astIn, 0, sizeof(astIn));
  if (0 != i32EmitY)
  {
    astIn[uCnt].type = INPUT_MOUSE;
    astIn[uCnt].mi.dwFlags = MOUSEEVENTF_WHEEL;
    astIn[uCnt].mi.mouseData = (DWORD)i32EmitY;
    uCnt++;
  }
  if (0 != i32EmitX)
  {
    astIn[uCnt].type = INPUT_MOUSE;
    astIn[uCnt].mi.dwFlags = MOUSEEVENTF_HWHEEL;
    astIn[uCnt].mi.mouseData = (DWORD)i32EmitX;
    uCnt++;
  }
  if (uCnt > 0u)
  {
    dm_diag_inc(&g_stWinInjDiag.u64ScrollEv);
    (void)af__win_send_input(uCnt, astIn);
  }
}

/* ============================ HID 键位、同组修饰键防卡死与 Watchdog（GV-2） ============================ */

int af_plat_hid_to_vk(dm_in uint16 u16HidUsage)
{
  uint16 u16Entry = 0u;

  if (u16HidUsage >= 256u) { return -1; }
  u16Entry = g_au16WinHidMap[u16HidUsage];
  return (0u != u16Entry) ? (int)(u16Entry & AF_WIN_HID_VK_MASK) : -1;
}

bool_t af_win_hid_is_extended(dm_in uint16 u16HidUsage)
{
  if (u16HidUsage >= 256u) { return DM_FALSE; }
  return (0u != (g_au16WinHidMap[u16HidUsage] & AF_WIN_HID_EXT_BIT)) ? DM_TRUE : DM_FALSE;
}

static bool_t af__build_key_input(dm_in uint16 u16HidUsage, dm_in bool_t bDown, dm_out INPUT *pstIn)
{
  int iVk = af_plat_hid_to_vk(u16HidUsage);
  DWORD dwFlags = 0u;

  if ((iVk < 0) || (NULL == pstIn)) { return DM_FALSE; }
  memset(pstIn, 0, sizeof(*pstIn));
  if (af_win_hid_is_extended(u16HidUsage)) { dwFlags |= KEYEVENTF_EXTENDEDKEY; }
  if (!bDown) { dwFlags |= KEYEVENTF_KEYUP; }
  pstIn->type = INPUT_KEYBOARD;
  pstIn->ki.wVk = (WORD)iVk;
  pstIn->ki.wScan = (WORD)MapVirtualKeyW((UINT)iVk, MAPVK_VK_TO_VSC);
  pstIn->ki.dwFlags = dwFlags;
  return DM_TRUE;
}

static uint64 af__mod_group_flag(dm_in uint8 u8Grp)
{
  static const uint64 au64GrpFlags[4] = {AF_WIN_MOD_CONTROL, AF_WIN_MOD_SHIFT,
                                         AF_WIN_MOD_ALTERNATE, AF_WIN_MOD_COMMAND};
  return au64GrpFlags[u8Grp & 3u];
}

void af_plat_inject_key(dm_in uint16 u16HidUsage, dm_in bool_t bDown, dm_io uint64 *pu64Flags)
{
  INPUT astIn[2];
  UINT uCnt = 0u;

  if (af_plat_hid_to_vk(u16HidUsage) < 0) { return; }
  dm_diag_inc(&g_stWinInjDiag.u64KeyEv);
  if ((u16HidUsage >= AF_HID_KEY_LCTRL) && (u16HidUsage <= AF_HID_KEY_RGUI))
  {
    uint8 u8Idx = (uint8)(u16HidUsage - AF_HID_KEY_LCTRL);
    uint8 u8Grp = (uint8)(u8Idx & 3u);
    uint64 u64Flag = af__mod_group_flag(u8Grp);

    if (bDown)
    {
      g_u8WinHeldModMask = (uint8)(g_u8WinHeldModMask | (uint8)(1u << u8Idx));
      if (NULL != pu64Flags) { *pu64Flags = (*pu64Flags) | u64Flag; }
      if (af__build_key_input(u16HidUsage, DM_TRUE, &astIn[0])) { (void)af__win_send_input(1u, astIn); }
      return;
    }
    /* 同组左右修饰键双侧清零（NB2 闭环）：避免 af_input_inject 跳过首侧抬起时遗留卡键 */
    if (0u != (g_u8WinHeldModMask & (uint8)(1u << u8Grp)))
    {
      g_u8WinHeldModMask = (uint8)(g_u8WinHeldModMask & (uint8)(~(1u << u8Grp)));
      (void)af__build_key_input((uint16)(AF_HID_KEY_LCTRL + u8Grp), DM_FALSE, &astIn[uCnt++]);
    }
    if (0u != (g_u8WinHeldModMask & (uint8)(1u << (u8Grp + 4u))))
    {
      g_u8WinHeldModMask = (uint8)(g_u8WinHeldModMask & (uint8)(~(1u << (u8Grp + 4u))));
      (void)af__build_key_input((uint16)(AF_HID_KEY_RCTRL + u8Grp), DM_FALSE, &astIn[uCnt++]);
    }
    if (0u == uCnt) { (void)af__build_key_input(u16HidUsage, DM_FALSE, &astIn[uCnt++]); }
    if (NULL != pu64Flags) { *pu64Flags = (*pu64Flags) & (~u64Flag); }
    (void)af__win_send_input(uCnt, astIn);
    return;
  }
  if ((0x4Cu == u16HidUsage) && bDown && af__win_is_local_system())
  {
    bool_t bCtrl = (0u != (g_u8WinHeldModMask & 0x11u)) ||
                   ((NULL != pu64Flags) && (0u != ((*pu64Flags) & AF_WIN_MOD_CONTROL)));
    bool_t bAlt = (0u != (g_u8WinHeldModMask & 0x44u)) ||
                  ((NULL != pu64Flags) && (0u != ((*pu64Flags) & AF_WIN_MOD_ALTERNATE)));
    if (bCtrl && bAlt)
    {
      af__win_trigger_sas();
      return;
    }
  }
  if (af__build_key_input(u16HidUsage, bDown, &astIn[0])) { (void)af__win_send_input(1u, astIn); }
}

void af_plat_inject_flags(dm_in uint64 u64Flags)
{
  INPUT astIn[8];
  UINT uCnt = 0u;
  uint8 u8Idx = 0u;

  for (u8Idx = 0u; u8Idx < 8u; u8Idx++)
  {
    uint8 u8Bit = (uint8)(1u << u8Idx);
    uint64 u64Flag = af__mod_group_flag((uint8)(u8Idx & 3u));
    if ((0u != (g_u8WinHeldModMask & u8Bit)) && (0u == (u64Flags & u64Flag)))
    {
      g_u8WinHeldModMask = (uint8)(g_u8WinHeldModMask & (uint8)(~u8Bit));
      (void)af__build_key_input((uint16)(AF_HID_KEY_LCTRL + u8Idx), DM_FALSE, &astIn[uCnt++]);
    }
  }
  if (uCnt > 0u) { (void)af__win_send_input(uCnt, astIn); }
  if (0u == u64Flags) { af__win_inj_log_summary("release"); }
}

/* ============================ Unicode 与 Apple Pencil V1 映射 ============================ */

void af_plat_inject_unicode(dm_in const uint16 *pu16Units, dm_in size_t uCount)
{
  size_t uOff = 0u;

  if ((NULL == pu16Units) || (0u == uCount)) { return; }
  dm_diag_inc(&g_stWinInjDiag.u64KeyEv);
  while (uOff < uCount)
  {
    INPUT astIn[AF_WIN_UNI_CHUNK_MAX * 2u];
    size_t uChunk = uCount - uOff;
    size_t i = 0u;

    if (uChunk > AF_WIN_UNI_CHUNK_MAX)
    {
      uint16 u16Last = 0u;
      uChunk = AF_WIN_UNI_CHUNK_MAX;
      u16Last = pu16Units[uOff + uChunk - 1u];
      if ((u16Last >= 0xD800u) && (u16Last <= 0xDBFFu)) { uChunk--; }
    }
    memset(astIn, 0, sizeof(INPUT) * uChunk * 2u);
    for (i = 0u; i < uChunk; i++)
    {
      uint16 u16Ch = pu16Units[uOff + i];
      astIn[i * 2u].type = INPUT_KEYBOARD;
      astIn[i * 2u].ki.wScan = u16Ch;
      astIn[i * 2u].ki.dwFlags = KEYEVENTF_UNICODE;
      astIn[(i * 2u) + 1u].type = INPUT_KEYBOARD;
      astIn[(i * 2u) + 1u].ki.wScan = u16Ch;
      astIn[(i * 2u) + 1u].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
    }
    (void)af__win_send_input((UINT)(uChunk * 2u), astIn);
    uOff += uChunk;
  }
}

void af_plat_inject_pencil(dm_in const af_inject_pencil_st *pstEv)
{
  af_inject_mouse_st stM;

  if ((NULL == pstEv) || ((AF_PENCIL_HOVER == pstEv->u8Phase) && pstEv->bExitProx)) { return; }
  memset(&stM, 0, sizeof(stM));
  stM.dX = pstEv->dX;
  stM.dY = pstEv->dY;
  stM.u8Btn = 0u;
  stM.u64Flags = pstEv->u64Flags;
  if (AF_PENCIL_DOWN == pstEv->u8Phase) { stM.u8Kind = 1u; }
  else if (AF_PENCIL_MOVE == pstEv->u8Phase) { stM.u8Kind = 3u; }
  else if ((AF_PENCIL_UP == pstEv->u8Phase) || (AF_PENCIL_CANCEL == pstEv->u8Phase))
  {
    stM.u8Kind = 2u;
  }
  else { stM.u8Kind = 0u; }
  af_plat_inject_mouse(&stM);
}

/* ============================ 权限、安全桌面与 UIPI 检测 ============================ */

bool_t af_plat_perm_accessibility(void) { return DM_TRUE; }

static bool_t af__win_is_default_desktop(void)
{
  HDESK hDesk = NULL;
  wchar_t awcName[64];
  DWORD dwNeed = 0u;
  BOOL bOk = FALSE;

  if (NULL != g_pfWinAttachDesk)
  {
    bool_t bDef = DM_FALSE;
    (void)g_pfWinAttachDesk(&bDef);
    return bDef;
  }
  hDesk = OpenInputDesktop(0u, FALSE, DESKTOP_READOBJECTS);
  if (NULL == hDesk) { return DM_FALSE; }
  memset(awcName, 0, sizeof(awcName));
  bOk = GetUserObjectInformationW(hDesk, UOI_NAME, awcName, (DWORD)sizeof(awcName), &dwNeed);
  (void)CloseDesktop(hDesk);
  if (!bOk) { return DM_FALSE; }
  return (0 == _wcsicmp(awcName, L"Default")) ? DM_TRUE : DM_FALSE;
}

static bool_t af__win_token_is_high_or_elevated(dm_in HANDLE hTok)
{
  TOKEN_ELEVATION stEl;
  DWORD dwSz = 0u;
  _Alignas(8) uint8 au8Buf[128];

  memset(&stEl, 0, sizeof(stEl));
  if (GetTokenInformation(hTok, TokenElevation, &stEl, (DWORD)sizeof(stEl), &dwSz) &&
      (0u != stEl.TokenIsElevated))
  {
    return DM_TRUE;
  }
  dwSz = 0u;
  if (GetTokenInformation(hTok, TokenIntegrityLevel, au8Buf, (DWORD)sizeof(au8Buf), &dwSz))
  {
    const TOKEN_MANDATORY_LABEL *pstLbl = (const TOKEN_MANDATORY_LABEL *)(const void *)au8Buf;
    if ((NULL != pstLbl->Label.Sid) && IsValidSid(pstLbl->Label.Sid))
    {
      PUCHAR puCnt = GetSidSubAuthorityCount(pstLbl->Label.Sid);
      if ((NULL != puCnt) && (*puCnt > 0u) &&
          (*GetSidSubAuthority(pstLbl->Label.Sid, (DWORD)(*puCnt - 1u)) >=
           SECURITY_MANDATORY_HIGH_RID))
      {
        return DM_TRUE;
      }
    }
  }
  return DM_FALSE;
}

bool_t af_plat_is_secure_input(void)
{
  HWND hFg = NULL;
  DWORD dwPid = 0u;
  HANDLE hProc = NULL;
  HANDLE hTok = NULL;
  bool_t bBlocked = DM_FALSE;

  if (af__win_is_local_system()) { return DM_FALSE; }
  if (!af__win_is_default_desktop()) { return DM_TRUE; }
  if (af_plat_is_elevated()) { return DM_FALSE; }
  hFg = GetForegroundWindow();
  if (NULL == hFg) { return DM_FALSE; }
  (void)GetWindowThreadProcessId(hFg, &dwPid);
  if ((0u == dwPid) || (dwPid == GetCurrentProcessId())) { return DM_FALSE; }
  hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, dwPid);
  if (NULL == hProc) { return (ERROR_ACCESS_DENIED == GetLastError()) ? DM_TRUE : DM_FALSE; }
  if (!OpenProcessToken(hProc, TOKEN_QUERY, &hTok))
  {
    bBlocked = (ERROR_ACCESS_DENIED == GetLastError()) ? DM_TRUE : DM_FALSE;
    (void)CloseHandle(hProc);
    return bBlocked;
  }
  bBlocked = af__win_token_is_high_or_elevated(hTok);
  (void)CloseHandle(hTok);
  (void)CloseHandle(hProc);
  return bBlocked;
}

bool_t af_plat_cursor_pos(dm_out double *pdX, dm_out double *pdY)
{
  POINT stPt;

  if ((NULL == pdX) || (NULL == pdY)) { return DM_FALSE; }
  if ((!af_win_input_desktop_is_default()) || (!GetCursorPos(&stPt))) { return DM_FALSE; }
  *pdX = (double)stPt.x;
  *pdY = (double)stPt.y;
  return DM_TRUE;
}

void af_plat_input_diag_get(dm_out af_plat_input_diag_st *pstOut)
{
  af_plat_input_diag_st stTouch;

  if (NULL == pstOut)
  {
    return;
  }
  memset(pstOut, 0, sizeof(*pstOut));
  pstOut->u64MouseEv = dm_diag_load(&g_stWinInjDiag.u64MouseEv);
  pstOut->u64DragEv = dm_diag_load(&g_stWinInjDiag.u64DragEv);
  pstOut->u64ScrollEv = dm_diag_load(&g_stWinInjDiag.u64ScrollEv);
  pstOut->u64KeyEv = dm_diag_load(&g_stWinInjDiag.u64KeyEv);
  pstOut->u64InjectFail = dm_diag_load(&g_stWinInjDiag.u64InjectFail);
  pstOut->bTraceActive = dm_diag_l3_enabled(&g_stWinInjDiag.u64L3UntilNs);
  af_win_touch_diag_get(&stTouch);
  pstOut->u64TouchEv += stTouch.u64TouchEv;
  pstOut->u64InjectFail += stTouch.u64InjectFail;
}

int af_plat_trace_set(dm_in const char *pcTarget, dm_in uint32 u32Sec)
{
  if ((NULL == pcTarget) || (0 == strcmp(pcTarget, "off")))
  {
    dm_diag_l3_arm(&g_stWinInjDiag.u64L3UntilNs, 0u);
    DM_LOG_INFO("win_inject trace disabled");
    return DM_SUCCESS;
  }
  if ((0 == strcmp(pcTarget, "win_inject")) || (0 == strcmp(pcTarget, "all")))
  {
    uint32 u32Eff = (u32Sec > DM_DIAG_L3_MAX_SEC) ? DM_DIAG_L3_MAX_SEC : u32Sec;
    dm_diag_l3_arm(&g_stWinInjDiag.u64L3UntilNs, u32Eff);
    DM_LOG_INFO("win_inject trace %s (%us)", (0u == u32Eff) ? "disabled" : "armed",
                (unsigned)u32Eff);
    return DM_SUCCESS;
  }
  return DM_INVALID;
}
