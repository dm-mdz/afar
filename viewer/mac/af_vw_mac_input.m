/**
 * @file    af_vw_mac_input.m
 * @brief   macOS CGEventTap 快捷键抑制、106 键符号查表、逃生热键截获与 NSPasteboard 剪贴板同步。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "vw_mac_in"

#include "af_vw_mac_internal.h"
#include <dm/log.h>
#include "plat/af_objc_undef.h"

#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>
#import <IOKit/hidsystem/IOLLEvent.h>

#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>

#define AF_MAC_MOD_LCTRL  0x01u
#define AF_MAC_MOD_LSHIFT 0x02u
#define AF_MAC_MOD_LALT   0x04u
#define AF_MAC_MOD_LGUI   0x08u
#define AF_MAC_MOD_RCTRL  0x10u
#define AF_MAC_MOD_RSHIFT 0x20u
#define AF_MAC_MOD_RALT   0x40u
#define AF_MAC_MOD_RGUI   0x80u

/* ---- LLD-03 §5.1 符号查表：macOS CGKeyCode (kVK_*) -> USB HID Page 0x07 ----
 * 显式按符号逐项声明，绝不连续数值循环小键盘（0x5A 为 kVK_F20 -> 0x6F，0x5B 为 Keypad8 -> 0x60） */
static const uint16 k_au16MacVkToHid[128] = {
    /* A - Z (0x04..0x1D) */
    [kVK_ANSI_A] = 0x04u, [kVK_ANSI_B] = 0x05u, [kVK_ANSI_C] = 0x06u, [kVK_ANSI_D] = 0x07u,
    [kVK_ANSI_E] = 0x08u, [kVK_ANSI_F] = 0x09u, [kVK_ANSI_G] = 0x0Au, [kVK_ANSI_H] = 0x0Bu,
    [kVK_ANSI_I] = 0x0Cu, [kVK_ANSI_J] = 0x0Du, [kVK_ANSI_K] = 0x0Eu, [kVK_ANSI_L] = 0x0Fu,
    [kVK_ANSI_M] = 0x10u, [kVK_ANSI_N] = 0x11u, [kVK_ANSI_O] = 0x12u, [kVK_ANSI_P] = 0x13u,
    [kVK_ANSI_Q] = 0x14u, [kVK_ANSI_R] = 0x15u, [kVK_ANSI_S] = 0x16u, [kVK_ANSI_T] = 0x17u,
    [kVK_ANSI_U] = 0x18u, [kVK_ANSI_V] = 0x19u, [kVK_ANSI_W] = 0x1Au, [kVK_ANSI_X] = 0x1Bu,
    [kVK_ANSI_Y] = 0x1Cu, [kVK_ANSI_Z] = 0x1Du,
    /* 1 - 9, 0 (0x1E..0x27) */
    [kVK_ANSI_1] = 0x1Eu, [kVK_ANSI_2] = 0x1Fu, [kVK_ANSI_3] = 0x20u, [kVK_ANSI_4] = 0x21u,
    [kVK_ANSI_5] = 0x22u, [kVK_ANSI_6] = 0x23u, [kVK_ANSI_7] = 0x24u, [kVK_ANSI_8] = 0x25u,
    [kVK_ANSI_9] = 0x26u, [kVK_ANSI_0] = 0x27u,
    /* 控制与标点 (0x28..0x39) */
    [kVK_Return] = 0x28u, [kVK_Escape] = 0x29u, [kVK_Delete] = 0x2Au, [kVK_Tab] = 0x2Bu,
    [kVK_Space] = 0x2Cu, [kVK_ANSI_Minus] = 0x2Du, [kVK_ANSI_Equal] = 0x2Eu,
    [kVK_ANSI_LeftBracket] = 0x2Fu, [kVK_ANSI_RightBracket] = 0x30u,
    [kVK_ANSI_Backslash] = 0x31u, [kVK_ANSI_Semicolon] = 0x33u, [kVK_ANSI_Quote] = 0x34u,
    [kVK_ANSI_Grave] = 0x35u, [kVK_ANSI_Comma] = 0x36u, [kVK_ANSI_Period] = 0x37u,
    [kVK_ANSI_Slash] = 0x38u, [kVK_CapsLock] = 0x39u,
    /* F1 - F12 (0x3A..0x45) */
    [kVK_F1] = 0x3Au, [kVK_F2] = 0x3Bu, [kVK_F3] = 0x3Cu, [kVK_F4] = 0x3Du, [kVK_F5] = 0x3Eu,
    [kVK_F6] = 0x3Fu, [kVK_F7] = 0x40u, [kVK_F8] = 0x41u, [kVK_F9] = 0x42u, [kVK_F10] = 0x43u,
    [kVK_F11] = 0x44u, [kVK_F12] = 0x45u,
    /* 导航与编辑 (0x49..0x52) */
    [kVK_Help] = 0x49u, [kVK_Home] = 0x4Au, [kVK_PageUp] = 0x4Bu, [kVK_ForwardDelete] = 0x4Cu,
    [kVK_End] = 0x4Du, [kVK_PageDown] = 0x4Eu, [kVK_RightArrow] = 0x4Fu, [kVK_LeftArrow] = 0x50u,
    [kVK_DownArrow] = 0x51u, [kVK_UpArrow] = 0x52u,
    /* 小键盘 (0x53..0x67，按符号独立声明防 0x5A/kVK_F20 错位) */
    [kVK_ANSI_KeypadClear] = 0x53u, [kVK_ANSI_KeypadDivide] = 0x54u,
    [kVK_ANSI_KeypadMultiply] = 0x55u, [kVK_ANSI_KeypadMinus] = 0x56u,
    [kVK_ANSI_KeypadPlus] = 0x57u, [kVK_ANSI_KeypadEnter] = 0x58u, [kVK_ANSI_Keypad1] = 0x59u,
    [kVK_ANSI_Keypad2] = 0x5Au, [kVK_ANSI_Keypad3] = 0x5Bu, [kVK_ANSI_Keypad4] = 0x5Cu,
    [kVK_ANSI_Keypad5] = 0x5Du, [kVK_ANSI_Keypad6] = 0x5Eu, [kVK_ANSI_Keypad7] = 0x5Fu,
    [kVK_ANSI_Keypad8] = 0x60u, [kVK_ANSI_Keypad9] = 0x61u, [kVK_ANSI_Keypad0] = 0x62u,
    [kVK_ANSI_KeypadDecimal] = 0x63u, [kVK_ISO_Section] = 0x64u, [kVK_ANSI_KeypadEquals] = 0x67u,
    /* F13 - F20 (0x68..0x6F，其中 kVK_F20 == 0x5A -> 0x6F) */
    [kVK_F13] = 0x68u, [kVK_F14] = 0x69u, [kVK_F15] = 0x6Au, [kVK_F16] = 0x6Bu,
    [kVK_F17] = 0x6Cu, [kVK_F18] = 0x6Du, [kVK_F19] = 0x6Eu, [kVK_F20] = 0x6Fu,
    /* 左右修饰键 (0xE0..0xE7) */
    [kVK_Control] = 0xE0u, [kVK_Shift] = 0xE1u, [kVK_Option] = 0xE2u, [kVK_Command] = 0xE3u,
    [kVK_RightControl] = 0xE4u, [kVK_RightShift] = 0xE5u, [kVK_RightOption] = 0xE6u,
    [kVK_RightCommand] = 0xE7u,
};

static pthread_mutex_t g_stInMtx = PTHREAD_MUTEX_INITIALIZER;
static uint8 g_u8ModMask = 0u;
static bool_t g_bSwallowEscQUp = DM_FALSE;
static bool_t g_bSwallowFsFUp = DM_FALSE;
static uint64 g_u64LastFsNs = 0ULL;
static bool_t g_bClientInhibitWanted = DM_FALSE;
static _Atomic bool_t g_bTapActive = DM_FALSE;
static bool_t g_bImeActive = DM_FALSE;
static bool_t g_bImeComposing = DM_FALSE;
static uint8 g_au8ImePassed[128];
static bool_t g_abShiftMirrored[2];
static double g_dScrollRemX = 0.0;
static double g_dScrollRemY = 0.0;
static bool_t g_bDeniedBannerShown = DM_FALSE;
static CFMachPortRef g_pEventTap = NULL;
static CFRunLoopSourceRef g_pTapSource = NULL;
static NSTimer *g_oClipTimer = nil;
static NSInteger g_iLastClipChange = -1;
static id g_oImeObs = nil;

/* ---- 纯按键映射与逃生热键判定 ---- */

uint16 af_vw_mac_cgkey_to_hid(dm_in uint16 u16CgKey)
{
  if (u16CgKey >= 128u) { return 0u; }
  return k_au16MacVkToHid[u16CgKey];
}

bool_t af_vw_mac_input_check_escape_mask(dm_in uint8 u8ModMask, dm_in uint16 u16Hid,
                                         dm_in bool_t bDown)
{
  bool_t bCtrl = (0u != (u8ModMask & (AF_MAC_MOD_LCTRL | AF_MAC_MOD_RCTRL))) ? DM_TRUE : DM_FALSE;
  bool_t bAlt = (0u != (u8ModMask & (AF_MAC_MOD_LALT | AF_MAC_MOD_RALT))) ? DM_TRUE : DM_FALSE;
  bool_t bShift =
      (0u != (u8ModMask & (AF_MAC_MOD_LSHIFT | AF_MAC_MOD_RSHIFT))) ? DM_TRUE : DM_FALSE;
  return (bDown && (0x14u == u16Hid) && bCtrl && bAlt && bShift) ? DM_TRUE : DM_FALSE;
}

bool_t af_vw_mac_input_check_fullscreen_mask(dm_in uint8 u8ModMask, dm_in uint16 u16Hid,
                                             dm_in bool_t bDown)
{
  bool_t bCtrl = (0u != (u8ModMask & (AF_MAC_MOD_LCTRL | AF_MAC_MOD_RCTRL))) ? DM_TRUE : DM_FALSE;
  bool_t bAlt = (0u != (u8ModMask & (AF_MAC_MOD_LALT | AF_MAC_MOD_RALT))) ? DM_TRUE : DM_FALSE;
  bool_t bShift =
      (0u != (u8ModMask & (AF_MAC_MOD_LSHIFT | AF_MAC_MOD_RSHIFT))) ? DM_TRUE : DM_FALSE;
  return (bDown && (0x09u == u16Hid) && bCtrl && bAlt && (!bShift)) ? DM_TRUE : DM_FALSE;
}

static uint8 af__hid_to_mod_bit(dm_in uint16 u16Hid)
{
  if ((u16Hid < AF_HID_KEY_LCTRL) || (u16Hid > AF_HID_KEY_RGUI)) { return 0u; }
  return (uint8)(1u << (u16Hid - AF_HID_KEY_LCTRL));
}

static bool_t af__mod_down_from_flags(dm_in uint16 u16Hid, dm_in uint64 u64Flags)
{
  switch (u16Hid)
  {
    case AF_HID_KEY_LCTRL:
      return ((0u != (u64Flags & (uint64)NX_DEVICELCTLKEYMASK)) ||
              ((0u != (u64Flags & (uint64)kCGEventFlagMaskControl)) &&
               (0u == (u64Flags & (uint64)NX_DEVICERCTLKEYMASK))))
                 ? DM_TRUE
                 : DM_FALSE;
    case AF_HID_KEY_RCTRL:
      return (0u != (u64Flags & (uint64)NX_DEVICERCTLKEYMASK)) ? DM_TRUE : DM_FALSE;
    case AF_HID_KEY_LSHIFT:
      return ((0u != (u64Flags & (uint64)NX_DEVICELSHIFTKEYMASK)) ||
              ((0u != (u64Flags & (uint64)kCGEventFlagMaskShift)) &&
               (0u == (u64Flags & (uint64)NX_DEVICERSHIFTKEYMASK))))
                 ? DM_TRUE
                 : DM_FALSE;
    case AF_HID_KEY_RSHIFT:
      return (0u != (u64Flags & (uint64)NX_DEVICERSHIFTKEYMASK)) ? DM_TRUE : DM_FALSE;
    case AF_HID_KEY_LALT:
      return ((0u != (u64Flags & (uint64)NX_DEVICELALTKEYMASK)) ||
              ((0u != (u64Flags & (uint64)kCGEventFlagMaskAlternate)) &&
               (0u == (u64Flags & (uint64)NX_DEVICERALTKEYMASK))))
                 ? DM_TRUE
                 : DM_FALSE;
    case AF_HID_KEY_RALT:
      return (0u != (u64Flags & (uint64)NX_DEVICERALTKEYMASK)) ? DM_TRUE : DM_FALSE;
    case AF_HID_KEY_LGUI:
      return ((0u != (u64Flags & (uint64)NX_DEVICELCMDKEYMASK)) ||
              ((0u != (u64Flags & (uint64)kCGEventFlagMaskCommand)) &&
               (0u == (u64Flags & (uint64)NX_DEVICERCMDKEYMASK))))
                 ? DM_TRUE
                 : DM_FALSE;
    case AF_HID_KEY_RGUI:
      return (0u != (u64Flags & (uint64)NX_DEVICERCMDKEYMASK)) ? DM_TRUE : DM_FALSE;
    default:
      return DM_FALSE;
  }
}

static uint8 af__mod_mask_from_cg_flags(dm_in uint64 u64Flags)
{
  uint8 u8Mask = 0u;
  if (af__mod_down_from_flags(AF_HID_KEY_LCTRL, u64Flags)) { u8Mask |= AF_MAC_MOD_LCTRL; }
  if (af__mod_down_from_flags(AF_HID_KEY_RCTRL, u64Flags)) { u8Mask |= AF_MAC_MOD_RCTRL; }
  if (af__mod_down_from_flags(AF_HID_KEY_LSHIFT, u64Flags)) { u8Mask |= AF_MAC_MOD_LSHIFT; }
  if (af__mod_down_from_flags(AF_HID_KEY_RSHIFT, u64Flags)) { u8Mask |= AF_MAC_MOD_RSHIFT; }
  if (af__mod_down_from_flags(AF_HID_KEY_LALT, u64Flags)) { u8Mask |= AF_MAC_MOD_LALT; }
  if (af__mod_down_from_flags(AF_HID_KEY_RALT, u64Flags)) { u8Mask |= AF_MAC_MOD_RALT; }
  if (af__mod_down_from_flags(AF_HID_KEY_LGUI, u64Flags)) { u8Mask |= AF_MAC_MOD_LGUI; }
  if (af__mod_down_from_flags(AF_HID_KEY_RGUI, u64Flags)) { u8Mask |= AF_MAC_MOD_RGUI; }
  return u8Mask;
}

static void af__clear_mod_mask(void)
{
  pthread_mutex_lock(&g_stInMtx);
  g_u8ModMask = 0u;
  pthread_mutex_unlock(&g_stInMtx);
}

static bool_t af__hid_is_ime_start_key(dm_in uint16 u16Hid)
{
  if ((u16Hid >= AF_HID_KEY_A) && (u16Hid <= AF_HID_KEY_Z)) { return DM_TRUE; }
  if ((u16Hid >= AF_HID_KEY_1) && (u16Hid <= AF_HID_KEY_0)) { return DM_TRUE; }
  if ((u16Hid >= 0x2Du) && (u16Hid <= 0x38u)) { return DM_TRUE; }
  return (0x64u == u16Hid) ? DM_TRUE : DM_FALSE;
}

static bool_t af__ime_route_key_locked(dm_in uint16 u16CgKey, dm_in uint16 u16Hid,
                                       dm_in bool_t bEffDown, dm_out bool_t *pbMirrorShift)
{
  bool_t bIsShift = ((AF_HID_KEY_LSHIFT == u16Hid) || (AF_HID_KEY_RSHIFT == u16Hid))
                        ? DM_TRUE
                        : DM_FALSE;
  uint8 u8ShiftIdx = (AF_HID_KEY_RSHIFT == u16Hid) ? 1u : 0u;
  uint8 u8SysMask = AF_MAC_MOD_LCTRL | AF_MAC_MOD_RCTRL | AF_MAC_MOD_LALT | AF_MAC_MOD_RALT |
                    AF_MAC_MOD_LGUI | AF_MAC_MOD_RGUI;

  *pbMirrorShift = DM_FALSE;
  if (!bEffDown)
  {
    if ((u16CgKey < 128u) && (0u != g_au8ImePassed[u16CgKey]))
    {
      g_au8ImePassed[u16CgKey] = 0u;
      if (bIsShift && g_abShiftMirrored[u8ShiftIdx])
      {
        g_abShiftMirrored[u8ShiftIdx] = DM_FALSE;
        *pbMirrorShift = DM_TRUE;
      }
      return DM_TRUE;
    }
    return DM_FALSE;
  }
  if (0u != (g_u8ModMask & u8SysMask)) { return DM_FALSE; }
  if ((g_bImeActive || g_bImeComposing) && bIsShift)
  {
    if (u16CgKey < 128u) { g_au8ImePassed[u16CgKey] = 1u; }
    if (!g_bImeComposing)
    {
      g_abShiftMirrored[u8ShiftIdx] = DM_TRUE;
      *pbMirrorShift = DM_TRUE;
    }
    return DM_TRUE;
  }
  if (g_bImeComposing || (g_bImeActive && af__hid_is_ime_start_key(u16Hid)))
  {
    if (u16CgKey < 128u) { g_au8ImePassed[u16CgKey] = 1u; }
    return DM_TRUE;
  }
  return DM_FALSE;
}

void af_vw_mac_input_reset_state(void)
{
  pthread_mutex_lock(&g_stInMtx);
  g_u8ModMask = 0u;
  g_bSwallowEscQUp = DM_FALSE;
  g_bSwallowFsFUp = DM_FALSE;
  g_u64LastFsNs = 0ULL;
  g_bImeComposing = DM_FALSE;
  memset(g_au8ImePassed, 0, sizeof(g_au8ImePassed));
  memset(g_abShiftMirrored, 0, sizeof(g_abShiftMirrored));
  g_dScrollRemX = 0.0;
  g_dScrollRemY = 0.0;
  pthread_mutex_unlock(&g_stInMtx);
}

bool_t af_vw_mac_input_has_active_tap(void)
{
  return atomic_load(&g_bTapActive) ? DM_TRUE : DM_FALSE;
}

void af_vw_mac_input_set_ime_composing(dm_in bool_t bComposing)
{
  pthread_mutex_lock(&g_stInMtx);
  g_bImeComposing = bComposing ? DM_TRUE : DM_FALSE;
  pthread_mutex_unlock(&g_stInMtx);
}

void af_vw_mac_input_on_ime_commit(dm_in const char *pcUtf8)
{
  if ((NULL != pcUtf8) && ('\0' != pcUtf8[0])) { af_client_push_text_commit(pcUtf8); }
}

void af_vw_mac_input_refresh_ime_source(void)
{
  @autoreleasepool
  {
    NSTextInputContext *oCtx = [NSTextInputContext currentInputContext];
    NSString *oSrc = (nil != oCtx) ? oCtx.selectedKeyboardInputSource : nil;
    bool_t bNonAscii = DM_FALSE;
    if ((nil != oSrc) && (oSrc.length > 0u) && (![oSrc hasPrefix:@"com.apple.keylayout."]))
    {
      bNonAscii = DM_TRUE;
    }
    pthread_mutex_lock(&g_stInMtx);
    g_bImeActive = bNonAscii;
    pthread_mutex_unlock(&g_stInMtx);
  }
}

static uint64 af__now_ns(void)
{
  struct timespec stTs;
  memset(&stTs, 0, sizeof(stTs));
  (void)clock_gettime(CLOCK_UPTIME_RAW, &stTs);
  return ((uint64)stTs.tv_sec * 1000000000ULL) + (uint64)stTs.tv_nsec;
}

static bool_t af__eval_hotkeys_locked(dm_in uint16 u16Hid, dm_in bool_t bEffDown,
                                      dm_out bool_t *pbEsc, dm_out bool_t *pbFs)
{
  *pbEsc = DM_FALSE;
  *pbFs = DM_FALSE;
  if ((!bEffDown) && (0x14u == u16Hid))
  {
    bool_t bWasQ = g_bSwallowEscQUp;
    g_bSwallowEscQUp = DM_FALSE;
    return bWasQ;
  }
  if ((!bEffDown) && (0x09u == u16Hid))
  {
    bool_t bWasF = g_bSwallowFsFUp;
    g_bSwallowFsFUp = DM_FALSE;
    return bWasF;
  }
  if (af_vw_mac_input_check_escape_mask(g_u8ModMask, u16Hid, bEffDown))
  {
    g_u8ModMask = 0u;
    g_bSwallowEscQUp = DM_TRUE;
    *pbEsc = DM_TRUE;
    return DM_TRUE;
  }
  if (af_vw_mac_input_check_fullscreen_mask(g_u8ModMask, u16Hid, bEffDown))
  {
    uint64 u64Now = af__now_ns();
    bool_t bDebounceOk =
        ((0ULL == g_u64LastFsNs) ||
         ((u64Now >= g_u64LastFsNs) && ((u64Now - g_u64LastFsNs) >= 200000000ULL)))
            ? DM_TRUE
            : DM_FALSE;
    g_u8ModMask = 0u;
    if ((!g_bSwallowFsFUp) && bDebounceOk) { g_u64LastFsNs = u64Now; *pbFs = DM_TRUE; }
    g_bSwallowFsFUp = DM_TRUE;
    return DM_TRUE;
  }
  if ((0x09u == u16Hid) && g_bSwallowFsFUp) { return DM_TRUE; }
  return DM_FALSE;
}

bool_t af_vw_mac_input_process_key(dm_in uint16 u16CgKey, dm_in bool_t bDown,
                                   dm_in bool_t bFlagsChanged, dm_in uint64 u64CgFlags,
                                   dm_out bool_t *pbEscTriggered)
{
  uint16 u16Hid = af_vw_mac_cgkey_to_hid(u16CgKey);
  uint8 u8ModBit = af__hid_to_mod_bit(u16Hid);
  bool_t bEffDown = bDown, bEsc = DM_FALSE, bFs = DM_FALSE, bSwallow = DM_FALSE;
  bool_t bPassIme = DM_FALSE, bMirrorShift = DM_FALSE;
  uint8 u8LiveMask = af__mod_mask_from_cg_flags(u64CgFlags);
  af_cli_in_ev_st stEv;

  if (NULL != pbEscTriggered) { *pbEscTriggered = DM_FALSE; }
  if (0u == u16Hid) { return DM_FALSE; }
  if (bFlagsChanged)
  {
    if (0u != u8ModBit) { bEffDown = af__mod_down_from_flags(u16Hid, u64CgFlags); }
    else if (AF_HID_KEY_CAPS_LOCK == u16Hid)
    {
      bEffDown = (0u != (u64CgFlags & (uint64)kCGEventFlagMaskAlphaShift)) ? DM_TRUE : DM_FALSE;
    }
  }
  pthread_mutex_lock(&g_stInMtx);
  if (bFlagsChanged || (0u == u8ModBit)) { g_u8ModMask = u8LiveMask; }
  else if (bEffDown) { g_u8ModMask = (uint8)(g_u8ModMask | u8ModBit); }
  else { g_u8ModMask = (uint8)(g_u8ModMask & (uint8)(~u8ModBit)); }
  bSwallow = af__eval_hotkeys_locked(u16Hid, bEffDown, &bEsc, &bFs);
  if (!bSwallow) { bPassIme = af__ime_route_key_locked(u16CgKey, u16Hid, bEffDown, &bMirrorShift); }
  pthread_mutex_unlock(&g_stInMtx);

  if (bEsc)
  {
    if (NULL != pbEscTriggered) { *pbEscTriggered = DM_TRUE; }
    af_vw_plat_set_hotkey_inhibit(DM_FALSE);
    af_client_on_escape_hotkey();
    return DM_TRUE;
  }
  if (bFs)
  {
    memset(&stEv, 0, sizeof(stEv));
    stEv.u8Flags = AF_IN_FLAG_RELEASE_ALL;
    (void)af_client_push_input(&stEv);
    DM_LOG_INFO("[vw_mac_in] hotkey Ctrl+Option+F triggered (inhibit=%d full=%d)",
                g_bClientInhibitWanted ? 1 : 0, af_vw_mac_gfx_is_fullscreen() ? 1 : 0);
    af_vw_mac_gfx_toggle_fullscreen();
    return DM_TRUE;
  }
  if (bSwallow) { return DM_TRUE; }
  if (bPassIme && (!bMirrorShift)) { return DM_FALSE; }
  memset(&stEv, 0, sizeof(stEv));
  stEv.u8Kind = AF_EV_KEY;
  stEv.u16HidUsage = u16Hid;
  stEv.bDown = bEffDown;
  (void)af_client_push_input(&stEv);
  return bPassIme ? DM_FALSE : DM_TRUE;
}

/* ---- 鼠标与滚轮转发 ---- */

void af_vw_mac_input_handle_mouse_move(dm_in float fNx, dm_in float fNy, dm_in int32 i32Dx,
                                       dm_in int32 i32Dy)
{
  af_cli_in_ev_st stEv;
  (void)i32Dx;
  (void)i32Dy;
  memset(&stEv, 0, sizeof(stEv));
  stEv.u8Kind = AF_EV_MOUSE_ABS;
  stEv.fNx = fNx;
  stEv.fNy = fNy;
  (void)af_client_push_input(&stEv);
}

void af_vw_mac_input_handle_mouse_btn(dm_in uint8 u8Btn, dm_in bool_t bDown, dm_in float fNx,
                                      dm_in float fNy)
{
  af_cli_in_ev_st stEv;
  memset(&stEv, 0, sizeof(stEv));
  stEv.u8Kind = AF_EV_MOUSE_BTN;
  stEv.u8Flags = AF_IN_FLAG_HAS_ABS;
  stEv.u8Btn = u8Btn;
  stEv.bDown = bDown;
  stEv.fNx = fNx;
  stEv.fNy = fNy;
  (void)af_client_push_input(&stEv);
}

void af_vw_mac_input_handle_scroll(dm_in int32 i32Wx, dm_in int32 i32Wy)
{
  af_cli_in_ev_st stEv;
  memset(&stEv, 0, sizeof(stEv));
  stEv.i32WheelX = i32Wx;
  stEv.i32WheelY = i32Wy;
  (void)af_client_push_input(&stEv);
}

void af_vw_mac_input_handle_scroll_raw(dm_in double dDx, dm_in double dDy, dm_in bool_t bPrecise)
{
  double dScale = bPrecise ? 1.0 : 48.0;
  int32 i32Wx = 0;
  int32 i32Wy = 0;

  pthread_mutex_lock(&g_stInMtx);
  g_dScrollRemX += (dDx * dScale);
  g_dScrollRemY += (dDy * dScale);
  i32Wx = (int32)g_dScrollRemX;
  i32Wy = (int32)g_dScrollRemY;
  g_dScrollRemX -= (double)i32Wx;
  g_dScrollRemY -= (double)i32Wy;
  pthread_mutex_unlock(&g_stInMtx);
  if ((0 != i32Wx) || (0 != i32Wy)) { af_vw_mac_input_handle_scroll(i32Wx, i32Wy); }
}

/* ---- CGEventTap 快捷键抑制与无权限优雅降级 ---- */

static CGEventRef af__event_tap_cb(CGEventTapProxy pProxy, CGEventType eType, CGEventRef pEvent,
                                   void *pvUser)
{
  (void)pProxy;
  (void)pvUser;
  if ((kCGEventTapDisabledByTimeout == eType) || (kCGEventTapDisabledByUserInput == eType))
  {
    if ((NULL != g_pEventTap) && g_bClientInhibitWanted && af_vw_mac_gfx_is_stream_key_window())
    {
      CGEventTapEnable(g_pEventTap, true);
      atomic_store(&g_bTapActive, DM_TRUE);
    }
    return pEvent;
  }
  if (!af_vw_mac_gfx_is_stream_key_window())
  {
    if ((kCGEventKeyUp == eType) &&
        ((uint16)kVK_ANSI_F == (uint16)CGEventGetIntegerValueField(pEvent, kCGKeyboardEventKeycode)))
    {
      pthread_mutex_lock(&g_stInMtx);
      g_bSwallowFsFUp = DM_FALSE;
      pthread_mutex_unlock(&g_stInMtx);
    }
    return pEvent;
  }
  uint16 u16Key = (uint16)CGEventGetIntegerValueField(pEvent, kCGKeyboardEventKeycode);
  uint64 u64Flags = (uint64)CGEventGetFlags(pEvent);
  bool_t bFlagsChg = (kCGEventFlagsChanged == eType) ? DM_TRUE : DM_FALSE;
  bool_t bDown = (kCGEventKeyDown == eType) ? DM_TRUE : DM_FALSE;
  bool_t bEsc = DM_FALSE;
  if (af_vw_mac_input_process_key(u16Key, bDown, bFlagsChg, u64Flags, &bEsc))
  {
    return NULL;
  }
  return pEvent;
}

static void af__destroy_event_tap_main(void)
{
  atomic_store(&g_bTapActive, DM_FALSE);
  if (NULL != g_pEventTap) { CGEventTapEnable(g_pEventTap, false); }
  if (NULL != g_pTapSource)
  {
    CFRunLoopRemoveSource(CFRunLoopGetMain(), g_pTapSource, kCFRunLoopCommonModes);
    CFRelease(g_pTapSource);
    g_pTapSource = NULL;
  }
  if (NULL != g_pEventTap)
  {
    CFMachPortInvalidate(g_pEventTap);
    CFRelease(g_pEventTap);
    g_pEventTap = NULL;
  }
}

static void af__sync_event_tap_main(void)
{
  af__clear_mod_mask();
  if (!g_bClientInhibitWanted)
  {
    af__destroy_event_tap_main();
    return;
  }
  if (!af_vw_mac_gfx_is_stream_key_window())
  {
    atomic_store(&g_bTapActive, DM_FALSE);
    if (NULL != g_pEventTap) { CGEventTapEnable(g_pEventTap, false); }
    return;
  }
  if (NULL != g_pEventTap)
  {
    CGEventTapEnable(g_pEventTap, true);
    atomic_store(&g_bTapActive, DM_TRUE);
    return;
  }
  CGEventMask uMask = CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp) |
                      CGEventMaskBit(kCGEventFlagsChanged);
  g_pEventTap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap,
                                 kCGEventTapOptionDefault, uMask, af__event_tap_cb, NULL);
  if (NULL == g_pEventTap)
  {
    DM_LOG_WARN("CGEventTapCreate denied (hotkey_inhibit_denied); degrading to NSView input");
    if (!g_bDeniedBannerShown)
    {
      g_bDeniedBannerShown = DM_TRUE;
      af_vw_mac_ui_eval_js(
          "hud",
          af_client_is_use_zh()
              ? "window.__afarHudBanner&&window.__afarHudBanner("
                "'系统未授快捷键捕获权限，组合键将由本机处理 (hotkey_inhibit_denied)',3000);"
              : "window.__afarHudBanner&&window.__afarHudBanner("
                "'Accessibility permission not granted; shortcuts stay local "
                "(hotkey_inhibit_denied)',3000);");
    }
    return;
  }
  g_pTapSource = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, g_pEventTap, 0);
  if (NULL == g_pTapSource)
  {
    af__destroy_event_tap_main();
    return;
  }
  CFRunLoopAddSource(CFRunLoopGetMain(), g_pTapSource, kCFRunLoopCommonModes);
  CGEventTapEnable(g_pEventTap, true);
  atomic_store(&g_bTapActive, DM_TRUE);
}

static void af__apply_hotkey_inhibit_main(dm_in bool_t bEnable)
{
  g_bClientInhibitWanted = bEnable ? DM_TRUE : DM_FALSE;
  af__sync_event_tap_main();
}

/* ---- NSPasteboard PNG 自动同步（禁自动推送文本）与显式 Paste Local ---- */

static NSData *af__pasteboard_png_data(dm_in NSPasteboard *oPb)
{
  NSData *oPng = [oPb dataForType:NSPasteboardTypePNG];
  if ((nil != oPng) && (oPng.length > 0u)) { return oPng; }
  NSData *oTiff = [oPb dataForType:NSPasteboardTypeTIFF];
  if ((nil != oTiff) && (oTiff.length > 0u))
  {
    NSBitmapImageRep *oRep = [NSBitmapImageRep imageRepWithData:oTiff];
    if (nil != oRep)
    {
      return [oRep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
    }
  }
  return nil;
}

static void af__poll_clipboard_main(void)
{
  NSPasteboard *oPb = [NSPasteboard generalPasteboard];
  NSInteger iCnt = oPb.changeCount;
  if (iCnt == g_iLastClipChange) { return; }
  g_iLastClipChange = iCnt;
  if (!af_vw_mac_gfx_is_stream_key_window()) { return; }
  NSData *oPng = af__pasteboard_png_data(oPb);
  if ((nil != oPng) && (oPng.length > 0u))
  {
    (void)af_client_push_clip_png((const uint8 *)oPng.bytes, (uint32)oPng.length);
  }
}

static void af__paste_local_main(void)
{
  NSPasteboard *oPb = [NSPasteboard generalPasteboard];
  NSData *oPng = af__pasteboard_png_data(oPb);
  if ((nil != oPng) && (oPng.length > 0u))
  {
    (void)af_client_push_clip_png((const uint8 *)oPng.bytes, (uint32)oPng.length);
    return;
  }
  NSString *oStr = [oPb stringForType:NSPasteboardTypeString];
  if ((nil != oStr) && (oStr.length > 0u))
  {
    NSData *oUtf8 = [oStr dataUsingEncoding:NSUTF8StringEncoding];
    if ((nil != oUtf8) && (oUtf8.length > 0u))
    {
      (void)af_client_push_clip_text((const char *)oUtf8.bytes, (uint32)oUtf8.length);
    }
  }
}

void af_vw_mac_input_request_paste_local(void)
{
  @autoreleasepool
  {
    dispatch_async(dispatch_get_main_queue(), ^{
      af__paste_local_main();
    });
  }
}

static void af__stop_clip_timer_main(void)
{
  if (nil != g_oClipTimer)
  {
    [g_oClipTimer invalidate];
    g_oClipTimer = nil;
  }
}

static void af__start_clip_timer_main(void)
{
  g_iLastClipChange = [NSPasteboard generalPasteboard].changeCount;
  if (nil != g_oClipTimer) { return; }
  g_oClipTimer = [NSTimer scheduledTimerWithTimeInterval:0.5
                                                 repeats:YES
                                                   block:^(NSTimer *oT) {
                                                     (void)oT;
                                                     af__poll_clipboard_main();
                                                   }];
}

/* ---- 公共与跨模块入口 ---- */

void af_vw_plat_set_hotkey_inhibit(dm_in bool_t bEnable)
{
  @autoreleasepool
  {
    if ([NSThread isMainThread])
    {
      af__apply_hotkey_inhibit_main(bEnable);
    }
    else
    {
      dispatch_async(dispatch_get_main_queue(), ^{
        af__apply_hotkey_inhibit_main(bEnable);
      });
    }
  }
}

void af_vw_mac_input_on_stream_active(dm_in bool_t bActive)
{
  @autoreleasepool
  {
    void (^oBlk)(void) = ^{
      if (bActive)
      {
        g_bDeniedBannerShown = DM_FALSE;
        af_vw_mac_input_refresh_ime_source();
        af__start_clip_timer_main();
        af__sync_event_tap_main();
      }
      else
      {
        af__stop_clip_timer_main();
        af__apply_hotkey_inhibit_main(DM_FALSE);
        af_vw_mac_input_reset_state();
      }
    };
    if ([NSThread isMainThread]) { oBlk(); }
    else { dispatch_async(dispatch_get_main_queue(), oBlk); }
  }
}

void af_vw_mac_input_on_become_key(void)
{
  @autoreleasepool
  {
    void (^oBlk)(void) = ^{
      if (!CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState, (CGKeyCode)kVK_ANSI_F))
      {
        pthread_mutex_lock(&g_stInMtx);
        g_bSwallowFsFUp = DM_FALSE;
        pthread_mutex_unlock(&g_stInMtx);
      }
      af_vw_mac_input_refresh_ime_source();
      af__start_clip_timer_main();
      af__sync_event_tap_main();
    };
    if ([NSThread isMainThread]) { oBlk(); }
    else { dispatch_async(dispatch_get_main_queue(), oBlk); }
  }
}

void af_vw_mac_input_on_resign_key(void)
{
  af_cli_in_ev_st stRel;
  af_vw_mac_input_reset_state();
  @autoreleasepool
  {
    void (^oBlk)(void) = ^{
      atomic_store(&g_bTapActive, DM_FALSE);
      if (NULL != g_pEventTap) { CGEventTapEnable(g_pEventTap, false); }
    };
    if ([NSThread isMainThread]) { oBlk(); }
    else { dispatch_async(dispatch_get_main_queue(), oBlk); }
  }
  memset(&stRel, 0, sizeof(stRel));
  stRel.u8Flags = AF_IN_FLAG_RELEASE_ALL;
  (void)af_client_push_input(&stRel);
}

void af_vw_mac_input_init(void)
{
  af_vw_mac_input_reset_state();
  @autoreleasepool
  {
    if (nil == g_oImeObs)
    {
      g_oImeObs = [[NSNotificationCenter defaultCenter]
          addObserverForName:NSTextInputContextKeyboardSelectionDidChangeNotification
                      object:nil
                       queue:[NSOperationQueue mainQueue]
                  usingBlock:^(NSNotification *oN) {
                    (void)oN;
                    af_vw_mac_input_refresh_ime_source();
                  }];
    }
  }
}

void af_vw_mac_input_fini(void)
{
  @autoreleasepool
  {
    if (nil != g_oImeObs)
    {
      [[NSNotificationCenter defaultCenter] removeObserver:g_oImeObs];
      g_oImeObs = nil;
    }
  }
  af_vw_mac_input_on_stream_active(DM_FALSE);
}
