/**
 ******************************************************************************
 * @file    af_plat_inject_kbd.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   macOS 键盘 HID 映射、8 键修饰键追踪、双侧清零释放与 Unicode 注入。
 ******************************************************************************
 */

#include <dm.h>
#include "af_direct_proto.h"
#include "plat/af_plat.h"
#include "plat/mac/af_plat_inject_int.h"
#include "plat/af_objc_undef.h"

#import <Carbon/Carbon.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <IOKit/hidsystem/IOHIDLib.h>
#import <IOKit/hidsystem/IOHIDParameter.h>
#import <IOKit/hidsystem/IOLLEvent.h>

#include <pthread.h>
#include <string.h>

/* ============================ USB HID Page 0x07 -> macOS kVK_* ============================ */
/* 存储 (kVK_* + 1)，未定义槽位自动零初始化为 0（映射返回 -1），零 GCC 扩展与覆盖警告 */

#define AF_VK(k) ((int16_t)((k) + 1))

static const int16_t g_ai16HidToVkPlus1[256] = {
    /* A - Z (0x04..0x1D) */
    [0x04] = AF_VK(kVK_ANSI_A), [0x05] = AF_VK(kVK_ANSI_B), [0x06] = AF_VK(kVK_ANSI_C),
    [0x07] = AF_VK(kVK_ANSI_D), [0x08] = AF_VK(kVK_ANSI_E), [0x09] = AF_VK(kVK_ANSI_F),
    [0x0A] = AF_VK(kVK_ANSI_G), [0x0B] = AF_VK(kVK_ANSI_H), [0x0C] = AF_VK(kVK_ANSI_I),
    [0x0D] = AF_VK(kVK_ANSI_J), [0x0E] = AF_VK(kVK_ANSI_K), [0x0F] = AF_VK(kVK_ANSI_L),
    [0x10] = AF_VK(kVK_ANSI_M), [0x11] = AF_VK(kVK_ANSI_N), [0x12] = AF_VK(kVK_ANSI_O),
    [0x13] = AF_VK(kVK_ANSI_P), [0x14] = AF_VK(kVK_ANSI_Q), [0x15] = AF_VK(kVK_ANSI_R),
    [0x16] = AF_VK(kVK_ANSI_S), [0x17] = AF_VK(kVK_ANSI_T), [0x18] = AF_VK(kVK_ANSI_U),
    [0x19] = AF_VK(kVK_ANSI_V), [0x1A] = AF_VK(kVK_ANSI_W), [0x1B] = AF_VK(kVK_ANSI_X),
    [0x1C] = AF_VK(kVK_ANSI_Y), [0x1D] = AF_VK(kVK_ANSI_Z),
    /* 1 - 9, 0 (0x1E..0x27) */
    [0x1E] = AF_VK(kVK_ANSI_1), [0x1F] = AF_VK(kVK_ANSI_2), [0x20] = AF_VK(kVK_ANSI_3),
    [0x21] = AF_VK(kVK_ANSI_4), [0x22] = AF_VK(kVK_ANSI_5), [0x23] = AF_VK(kVK_ANSI_6),
    [0x24] = AF_VK(kVK_ANSI_7), [0x25] = AF_VK(kVK_ANSI_8), [0x26] = AF_VK(kVK_ANSI_9),
    [0x27] = AF_VK(kVK_ANSI_0),
    /* 控制与符号键 (0x28..0x39) */
    [0x28] = AF_VK(kVK_Return), [0x29] = AF_VK(kVK_Escape), [0x2A] = AF_VK(kVK_Delete),
    [0x2B] = AF_VK(kVK_Tab), [0x2C] = AF_VK(kVK_Space), [0x2D] = AF_VK(kVK_ANSI_Minus),
    [0x2E] = AF_VK(kVK_ANSI_Equal), [0x2F] = AF_VK(kVK_ANSI_LeftBracket),
    [0x30] = AF_VK(kVK_ANSI_RightBracket), [0x31] = AF_VK(kVK_ANSI_Backslash),
    [0x32] = AF_VK(kVK_ANSI_Backslash), [0x33] = AF_VK(kVK_ANSI_Semicolon),
    [0x34] = AF_VK(kVK_ANSI_Quote), [0x35] = AF_VK(kVK_ANSI_Grave),
    [0x36] = AF_VK(kVK_ANSI_Comma), [0x37] = AF_VK(kVK_ANSI_Period),
    [0x38] = AF_VK(kVK_ANSI_Slash), [0x39] = AF_VK(kVK_CapsLock),
    /* F1 - F12 (0x3A..0x45) */
    [0x3A] = AF_VK(kVK_F1), [0x3B] = AF_VK(kVK_F2), [0x3C] = AF_VK(kVK_F3),
    [0x3D] = AF_VK(kVK_F4), [0x3E] = AF_VK(kVK_F5), [0x3F] = AF_VK(kVK_F6),
    [0x40] = AF_VK(kVK_F7), [0x41] = AF_VK(kVK_F8), [0x42] = AF_VK(kVK_F9),
    [0x43] = AF_VK(kVK_F10), [0x44] = AF_VK(kVK_F11), [0x45] = AF_VK(kVK_F12),
    /* 导航与编辑键 (0x46..0x52) */
    [0x46] = AF_VK(kVK_F13), [0x47] = AF_VK(kVK_F14), [0x48] = AF_VK(kVK_F15),
    [0x49] = AF_VK(kVK_Help), [0x4A] = AF_VK(kVK_Home), [0x4B] = AF_VK(kVK_PageUp),
    [0x4C] = AF_VK(kVK_ForwardDelete), [0x4D] = AF_VK(kVK_End), [0x4E] = AF_VK(kVK_PageDown),
    [0x4F] = AF_VK(kVK_RightArrow), [0x50] = AF_VK(kVK_LeftArrow),
    [0x51] = AF_VK(kVK_DownArrow), [0x52] = AF_VK(kVK_UpArrow),
    /* 小键盘 (0x53..0x67) */
    [0x53] = AF_VK(kVK_ANSI_KeypadClear), [0x54] = AF_VK(kVK_ANSI_KeypadDivide),
    [0x55] = AF_VK(kVK_ANSI_KeypadMultiply), [0x56] = AF_VK(kVK_ANSI_KeypadMinus),
    [0x57] = AF_VK(kVK_ANSI_KeypadPlus), [0x58] = AF_VK(kVK_ANSI_KeypadEnter),
    [0x59] = AF_VK(kVK_ANSI_Keypad1), [0x5A] = AF_VK(kVK_ANSI_Keypad2),
    [0x5B] = AF_VK(kVK_ANSI_Keypad3), [0x5C] = AF_VK(kVK_ANSI_Keypad4),
    [0x5D] = AF_VK(kVK_ANSI_Keypad5), [0x5E] = AF_VK(kVK_ANSI_Keypad6),
    [0x5F] = AF_VK(kVK_ANSI_Keypad7), [0x60] = AF_VK(kVK_ANSI_Keypad8),
    [0x61] = AF_VK(kVK_ANSI_Keypad9), [0x62] = AF_VK(kVK_ANSI_Keypad0),
    [0x63] = AF_VK(kVK_ANSI_KeypadDecimal), [0x64] = AF_VK(kVK_ISO_Section),
    [0x67] = AF_VK(kVK_ANSI_KeypadEquals),
    /* F13 - F20 (0x68..0x6F) */
    [0x68] = AF_VK(kVK_F13), [0x69] = AF_VK(kVK_F14), [0x6A] = AF_VK(kVK_F15),
    [0x6B] = AF_VK(kVK_F16), [0x6C] = AF_VK(kVK_F17), [0x6D] = AF_VK(kVK_F18),
    [0x6E] = AF_VK(kVK_F19), [0x6F] = AF_VK(kVK_F20),
    /* 左右修饰键 (0xE0..0xE7) */
    [0xE0] = AF_VK(kVK_Control), [0xE1] = AF_VK(kVK_Shift), [0xE2] = AF_VK(kVK_Option),
    [0xE3] = AF_VK(kVK_Command), [0xE4] = AF_VK(kVK_RightControl),
    [0xE5] = AF_VK(kVK_RightShift), [0xE6] = AF_VK(kVK_RightOption),
    [0xE7] = AF_VK(kVK_RightCommand),
};

#undef AF_VK

int af_plat_hid_to_vk(dm_in uint16 u16HidUsage)
{
  int16_t i16Val = 0;

  if (u16HidUsage >= 256u) { return -1; }
  i16Val = g_ai16HidToVkPlus1[u16HidUsage];
  return (i16Val > 0) ? (int)(i16Val - 1) : -1;
}

/* ============================ 8 键修饰键状态与测试观测钩子 ============================ */

typedef void (*af_mac_key_ev_hook_fn)(dm_in uint16 u16Vk, dm_in bool_t bDown, dm_in uint64 u64Flags,
                                      dm_in bool_t bFlagsChanged);

#define AF_MAC_PHYS_MOD_LCTRL    0x01u
#define AF_MAC_PHYS_MOD_LSHIFT   0x02u
#define AF_MAC_PHYS_MOD_LOPT     0x04u
#define AF_MAC_PHYS_MOD_LCMD     0x08u
#define AF_MAC_PHYS_MOD_RCTRL    0x10u
#define AF_MAC_PHYS_MOD_RSHIFT   0x20u
#define AF_MAC_PHYS_MOD_ROPT     0x40u
#define AF_MAC_PHYS_MOD_RCMD     0x80u
#define AF_MAC_PHYS_MOD_CMD_PAIR (AF_MAC_PHYS_MOD_LCMD | AF_MAC_PHYS_MOD_RCMD)

static pthread_mutex_t g_stAfMacModMtx = PTHREAD_MUTEX_INITIALIZER;
static uint8 g_u8MacHeldModMask = 0u;
static af_mac_key_ev_hook_fn g_pfMacKeyHook = NULL;
static af_mac_synth_ev_hook_fn g_pfMacSynthHook = NULL;
static bool_t g_bMacPhysModOverride = DM_FALSE;
static uint8 g_u8MacPhysModOverride = 0u;

void af_mac_inject_set_key_hook(dm_in af_mac_key_ev_hook_fn pfHook)
{
  pthread_mutex_lock(&g_stAfMacModMtx);
  g_pfMacKeyHook = pfHook;
  pthread_mutex_unlock(&g_stAfMacModMtx);
}

void af_mac_inject_set_synth_hook(dm_in af_mac_synth_ev_hook_fn pfHook)
{
  pthread_mutex_lock(&g_stAfMacModMtx);
  g_pfMacSynthHook = pfHook;
  pthread_mutex_unlock(&g_stAfMacModMtx);
}

void af_mac_inject_set_phys_mod_override(dm_in bool_t bEnable, dm_in uint8 u8Mask)
{
  pthread_mutex_lock(&g_stAfMacModMtx);
  g_bMacPhysModOverride = bEnable;
  g_u8MacPhysModOverride = u8Mask;
  pthread_mutex_unlock(&g_stAfMacModMtx);
}

void af_mac_inject_reset_mod_state(void)
{
  pthread_mutex_lock(&g_stAfMacModMtx);
  g_u8MacHeldModMask = 0u;
  pthread_mutex_unlock(&g_stAfMacModMtx);
}

uint8 af_mac_inject_held_mod_mask(void)
{
  uint8 u8Mask = 0u;

  pthread_mutex_lock(&g_stAfMacModMtx);
  u8Mask = g_u8MacHeldModMask;
  pthread_mutex_unlock(&g_stAfMacModMtx);
  return u8Mask;
}

static bool_t af__has_key_hook(void)
{
  bool_t bHas = DM_FALSE;

  pthread_mutex_lock(&g_stAfMacModMtx);
  bHas = (NULL != g_pfMacKeyHook) ? DM_TRUE : DM_FALSE;
  pthread_mutex_unlock(&g_stAfMacModMtx);
  return bHas;
}

uint64 af_mac_hid_extra_key_flags(dm_in uint16 u16Hid)
{
  if ((u16Hid >= AF_HID_KEY_RIGHT) && (u16Hid <= AF_HID_KEY_UP))
  { return (uint64)(kCGEventFlagMaskNumericPad | kCGEventFlagMaskSecondaryFn); }
  if (((u16Hid >= 0x3Au) && (u16Hid <= 0x45u)) || ((u16Hid >= 0x49u) && (u16Hid <= 0x4Eu)) ||
      ((u16Hid >= 0x68u) && (u16Hid <= 0x6Fu)))
  { return (uint64)kCGEventFlagMaskSecondaryFn; }
  if (((u16Hid >= 0x53u) && (u16Hid <= 0x63u)) || (0x67u == u16Hid))
  { return (uint64)kCGEventFlagMaskNumericPad; }
  return 0u;
}

static uint64 af__mod_group_flag(dm_in uint8 u8Grp)
{
  static const uint64 au64GrpFlags[4] = {
      (uint64)kCGEventFlagMaskControl, (uint64)kCGEventFlagMaskShift,
      (uint64)kCGEventFlagMaskAlternate, (uint64)kCGEventFlagMaskCommand};
  return au64GrpFlags[u8Grp & 3u];
}

static uint64 af__mac_mask_to_flags(dm_in uint8 u8Mask)
{
  uint64 u64Flags = 0u;

  if (0u != (u8Mask & 0x11u)) { u64Flags |= (uint64)kCGEventFlagMaskControl; }
  if (0u != (u8Mask & 0x22u)) { u64Flags |= (uint64)kCGEventFlagMaskShift; }
  if (0u != (u8Mask & 0x44u)) { u64Flags |= (uint64)kCGEventFlagMaskAlternate; }
  if (0u != (u8Mask & 0x88u)) { u64Flags |= (uint64)kCGEventFlagMaskCommand; }
  return u64Flags;
}

static bool_t af__toggle_capslock_hid(void)
{
  io_service_t uSvc = IOServiceGetMatchingService(kIOMainPortDefault,
                                                  IOServiceMatching(kIOHIDSystemClass));
  io_connect_t uConn = 0;
  bool bHidCur = false;
  bool bCgCur = (0 != (CGEventSourceFlagsState(kCGEventSourceStateHIDSystemState) &
                       kCGEventFlagMaskAlphaShift));
  bool bCur = bCgCur;
  bool bNext = !bCur;

  if (MACH_PORT_NULL != uSvc)
  {
    if (KERN_SUCCESS == IOServiceOpen(uSvc, mach_task_self(), kIOHIDParamConnectType, &uConn))
    {
      if (KERN_SUCCESS == IOHIDGetModifierLockState(uConn, kIOHIDCapsLockState, &bHidCur))
      {
        bCur = bHidCur || bCgCur;
        bNext = !bCur;
      }
      (void)IOHIDSetModifierLockState(uConn, kIOHIDCapsLockState, bNext);
      IOServiceClose(uConn);
    }
    IOObjectRelease(uSvc);
  }
  return bNext ? DM_TRUE : DM_FALSE;
}

static void af__post_key_ev(dm_in CGKeyCode u16Vk, dm_in bool_t bDown, dm_in uint64 u64Flags,
                            dm_in bool_t bFlagsChanged)
{
  af_mac_key_ev_hook_fn pfHook = NULL;
  CGEventSourceRef pSrc = NULL;
  CGEventRef pEv = NULL;

  pthread_mutex_lock(&g_stAfMacModMtx);
  pfHook = g_pfMacKeyHook;
  pthread_mutex_unlock(&g_stAfMacModMtx);
  if (NULL != pfHook)
  {
    pfHook((uint16)u16Vk, bDown, u64Flags, bFlagsChanged);
    return;
  }
  pSrc = (CGEventSourceRef)af_mac_hid_event_source();
  if (NULL == pSrc)
  {
    af_mac_inj_note_fail("key_src");
    return;
  }
  pEv = CGEventCreateKeyboardEvent(pSrc, u16Vk, bDown ? true : false);
  if (NULL == pEv)
  {
    af_mac_inj_note_fail("key");
    return;
  }
  if (bFlagsChanged) { CGEventSetType(pEv, kCGEventFlagsChanged); }
  CGEventSetFlags(pEv, (CGEventFlags)u64Flags);
  CGEventPost(kCGHIDEventTap, pEv);
  CFRelease(pEv);
}

static void af__post_mod_up(dm_in CGKeyCode u16Vk, dm_in uint64 u64Flags)
{
  af__post_key_ev(u16Vk, DM_FALSE, u64Flags, DM_FALSE);
  af__post_key_ev(u16Vk, DM_FALSE, u64Flags, DM_TRUE);
}

static void af__inject_mod_key(dm_in uint16 u16HidUsage, dm_in int iVk, dm_in bool_t bDown,
                               dm_io uint64 *pu64Flags)
{
  uint8 u8Idx = (uint8)(u16HidUsage - AF_HID_KEY_LCTRL);
  uint8 u8Grp = (uint8)(u8Idx & 3u);
  uint64 u64Flag = af__mod_group_flag(u8Grp);
  uint64 u64Cur = (NULL != pu64Flags) ? *pu64Flags : 0u;
  CGKeyCode au16Rel[2] = {0u, 0u};
  uint32 u32RelCnt = 0u;
  uint32 i = 0u;

  if (bDown)
  {
    pthread_mutex_lock(&g_stAfMacModMtx);
    g_u8MacHeldModMask = (uint8)(g_u8MacHeldModMask | (uint8)(1u << u8Idx));
    pthread_mutex_unlock(&g_stAfMacModMtx);
    u64Cur |= u64Flag;
    if (NULL != pu64Flags) { *pu64Flags = u64Cur; }
    af__post_key_ev((CGKeyCode)iVk, DM_TRUE, u64Cur, DM_TRUE);
    return;
  }
  pthread_mutex_lock(&g_stAfMacModMtx);
  for (i = 0u; i < 2u; i++)
  {
    uint8 u8Side = (uint8)(u8Grp + (i * 4u));
    uint8 u8Bit = (uint8)(1u << u8Side);
    if (0u != (g_u8MacHeldModMask & u8Bit))
    {
      int iSideVk = af_plat_hid_to_vk((uint16)(AF_HID_KEY_LCTRL + u8Side));
      g_u8MacHeldModMask = (uint8)(g_u8MacHeldModMask & (uint8)(~u8Bit));
      if (iSideVk >= 0) { au16Rel[u32RelCnt++] = (CGKeyCode)iSideVk; }
    }
  }
  pthread_mutex_unlock(&g_stAfMacModMtx);
  if (0u == u32RelCnt) { au16Rel[u32RelCnt++] = (CGKeyCode)iVk; }
  u64Cur &= (~u64Flag);
  if (NULL != pu64Flags) { *pu64Flags = u64Cur; }
  for (i = 0u; i < u32RelCnt; i++)
  {
    af__post_mod_up(au16Rel[i], u64Cur);
  }
}

void af_plat_inject_key(dm_in uint16 u16HidUsage, dm_in bool_t bDown, dm_io uint64 *pu64Flags)
{
  int iVk = af_plat_hid_to_vk(u16HidUsage);
  uint64 u64Cur = (NULL != pu64Flags) ? *pu64Flags : 0u;
  bool_t bHasHook = DM_FALSE;

  if (iVk < 0) { return; }
  bHasHook = af__has_key_hook();
  af_mac_inj_inc_key();
  if (bDown && (!bHasHook)) { af_mac_inj_check_ax(); }
  if (0x39u == u16HidUsage)
  {
    bool_t bNextCaps = DM_FALSE;
    if (!bDown) { return; }
    bNextCaps = af__toggle_capslock_hid();
    u64Cur = bNextCaps ? (u64Cur | (uint64)kCGEventFlagMaskAlphaShift)
                       : (u64Cur & (~((uint64)kCGEventFlagMaskAlphaShift)));
    if (NULL != pu64Flags) { *pu64Flags = u64Cur; }
    af__post_key_ev((CGKeyCode)kVK_CapsLock, bNextCaps, u64Cur, DM_TRUE);
    return;
  }
  if ((u16HidUsage >= AF_HID_KEY_LCTRL) && (u16HidUsage <= AF_HID_KEY_RGUI))
  {
    af__inject_mod_key(u16HidUsage, iVk, bDown, pu64Flags);
    return;
  }
  if ((!bHasHook) && (0 != (CGEventSourceFlagsState(kCGEventSourceStateHIDSystemState) &
                            kCGEventFlagMaskAlphaShift)))
  {
    u64Cur |= (uint64)kCGEventFlagMaskAlphaShift;
  }
  af__post_key_ev((CGKeyCode)iVk, bDown, u64Cur | af_mac_hid_extra_key_flags(u16HidUsage),
                  DM_FALSE);
}

void af_plat_inject_flags(dm_in uint64 u64Flags)
{
  CGKeyCode au16Rel[8];
  uint64 au64RelFlags[8];
  uint32 u32RelCnt = 0u;
  uint8 u8Idx = 0u;
  uint32 i = 0u;

  pthread_mutex_lock(&g_stAfMacModMtx);
  for (u8Idx = 0u; u8Idx < 8u; u8Idx++)
  {
    uint8 u8Bit = (uint8)(1u << u8Idx);
    uint64 u64GrpFlag = af__mod_group_flag((uint8)(u8Idx & 3u));
    if ((0u != (g_u8MacHeldModMask & u8Bit)) && (0u == (u64Flags & u64GrpFlag)))
    {
      int iVk = af_plat_hid_to_vk((uint16)(AF_HID_KEY_LCTRL + u8Idx));
      g_u8MacHeldModMask = (uint8)(g_u8MacHeldModMask & (uint8)(~u8Bit));
      if (iVk >= 0)
      {
        au16Rel[u32RelCnt] = (CGKeyCode)iVk;
        au64RelFlags[u32RelCnt] = u64Flags | af__mac_mask_to_flags(g_u8MacHeldModMask);
        u32RelCnt++;
      }
    }
  }
  pthread_mutex_unlock(&g_stAfMacModMtx);
  for (i = 0u; i < u32RelCnt; i++)
  {
    af__post_mod_up(au16Rel[i], au64RelFlags[i]);
  }
}

/* ============================ Unicode 注入 ============================ */

static void af__post_vk_tap(dm_in CGKeyCode u16Vk)
{
  af__post_key_ev(u16Vk, DM_TRUE, 0u, DM_FALSE);
  af__post_key_ev(u16Vk, DM_FALSE, 0u, DM_FALSE);
}

static void af__post_uni_unit(dm_in CGEventSourceRef pSrc, dm_in const uint16 *pu16Unit,
                              dm_in size_t uLen)
{
  int i = 0;

  for (i = 0; i < 2; i++)
  {
    CGEventRef pEv = CGEventCreateKeyboardEvent(pSrc, (CGKeyCode)0, (0 == i) ? true : false);
    if (NULL == pEv)
    {
      af_mac_inj_note_fail("unicode");
      continue;
    }
    CGEventSetFlags(pEv, (CGEventFlags)0);
    CGEventKeyboardSetUnicodeString(pEv, (UniCharCount)uLen, (const UniChar *)pu16Unit);
    CGEventPost(kCGHIDEventTap, pEv);
    CFRelease(pEv);
  }
}

void af_plat_inject_unicode(dm_in const uint16 *pu16Units, dm_in size_t uCount)
{
  CGEventSourceRef pSrc = NULL;
  size_t i = 0u;

  if ((NULL == pu16Units) || (0u == uCount) || (uCount > 20u)) { return; }
  pSrc = (CGEventSourceRef)af_mac_hid_event_source();
  if (NULL == pSrc)
  {
    af_mac_inj_note_fail("unicode_src");
    return;
  }
  af_mac_inj_inc_key();
  while (i < uCount)
  {
    uint16 u16Ch = pu16Units[i];
    if (0x000Du == u16Ch)
    {
      af__post_vk_tap((CGKeyCode)kVK_Return);
      i += (((i + 1u) < uCount) && (0x000Au == pu16Units[i + 1u])) ? 2u : 1u;
    }
    else if (0x000Au == u16Ch)
    {
      af__post_vk_tap((CGKeyCode)kVK_Return);
      i++;
    }
    else if (0x0009u == u16Ch)
    {
      af__post_vk_tap((CGKeyCode)kVK_Tab);
      i++;
    }
    else
    {
      size_t uStep = 1u;
      if ((u16Ch >= 0xD800u) && (u16Ch <= 0xDBFFu) && ((i + 1u) < uCount) &&
          (pu16Units[i + 1u] >= 0xDC00u) && (pu16Units[i + 1u] <= 0xDFFFu))
      {
        uStep = 2u;
      }
      af__post_uni_unit(pSrc, &pu16Units[i], uStep);
      i += uStep;
    }
  }
}

/* ============================ 私有源成对修饰快捷键合成（AF-100） ============================ */

static uint8 af__read_hid_phys_mod_mask(void)
{
  static const struct
  {
    uint16 u16Vk;
    uint8 u8Bit;
  } kKeys[8] = {
      {kVK_Control, AF_MAC_PHYS_MOD_LCTRL},      {kVK_Shift, AF_MAC_PHYS_MOD_LSHIFT},
      {kVK_Option, AF_MAC_PHYS_MOD_LOPT},        {kVK_Command, AF_MAC_PHYS_MOD_LCMD},
      {kVK_RightControl, AF_MAC_PHYS_MOD_RCTRL}, {kVK_RightShift, AF_MAC_PHYS_MOD_RSHIFT},
      {kVK_RightOption, AF_MAC_PHYS_MOD_ROPT},   {kVK_RightCommand, AF_MAC_PHYS_MOD_RCMD},
  };
  bool_t bOv = DM_FALSE;
  uint8 u8Mask = 0u;
  size_t i = 0u;

  pthread_mutex_lock(&g_stAfMacModMtx);
  bOv = g_bMacPhysModOverride;
  u8Mask = g_u8MacPhysModOverride;
  pthread_mutex_unlock(&g_stAfMacModMtx);
  if (bOv) { return u8Mask; }
  u8Mask = 0u;
  for (i = 0u; i < 8u; i++)
  {
    if (CGEventSourceKeyState(kCGEventSourceStateHIDSystemState, (CGKeyCode)kKeys[i].u16Vk))
    {
      u8Mask = (uint8)(u8Mask | kKeys[i].u8Bit);
    }
  }
  return u8Mask;
}

static uint64 af__cg_flags_from_phys_mask(dm_in uint8 u8Mask)
{
  uint64 u64Flags = 0u;

  if (0u != (u8Mask & AF_MAC_PHYS_MOD_LCTRL))
  { u64Flags |= ((uint64)kCGEventFlagMaskControl | (uint64)NX_DEVICELCTLKEYMASK); }
  if (0u != (u8Mask & AF_MAC_PHYS_MOD_RCTRL))
  { u64Flags |= ((uint64)kCGEventFlagMaskControl | (uint64)NX_DEVICERCTLKEYMASK); }
  if (0u != (u8Mask & AF_MAC_PHYS_MOD_LSHIFT))
  { u64Flags |= ((uint64)kCGEventFlagMaskShift | (uint64)NX_DEVICELSHIFTKEYMASK); }
  if (0u != (u8Mask & AF_MAC_PHYS_MOD_RSHIFT))
  { u64Flags |= ((uint64)kCGEventFlagMaskShift | (uint64)NX_DEVICERSHIFTKEYMASK); }
  if (0u != (u8Mask & AF_MAC_PHYS_MOD_LOPT))
  { u64Flags |= ((uint64)kCGEventFlagMaskAlternate | (uint64)NX_DEVICELALTKEYMASK); }
  if (0u != (u8Mask & AF_MAC_PHYS_MOD_ROPT))
  { u64Flags |= ((uint64)kCGEventFlagMaskAlternate | (uint64)NX_DEVICERALTKEYMASK); }
  if (0u != (u8Mask & AF_MAC_PHYS_MOD_LCMD))
  { u64Flags |= ((uint64)kCGEventFlagMaskCommand | (uint64)NX_DEVICELCMDKEYMASK); }
  if (0u != (u8Mask & AF_MAC_PHYS_MOD_RCMD))
  { u64Flags |= ((uint64)kCGEventFlagMaskCommand | (uint64)NX_DEVICERCMDKEYMASK); }
  return u64Flags;
}

static void af__post_synth_key_ev(dm_in CGEventSourceRef pSrc, dm_in CGKeyCode u16Vk,
                                  dm_in bool_t bDown, dm_in uint64 u64Flags,
                                  dm_in bool_t bFlagsChanged)
{
  af_mac_synth_ev_hook_fn pfHook = NULL;
  CGEventRef pEv = NULL;

  pthread_mutex_lock(&g_stAfMacModMtx);
  pfHook = g_pfMacSynthHook;
  pthread_mutex_unlock(&g_stAfMacModMtx);
  if (NULL != pfHook)
  {
    af_mac_synth_ev_info_st stInfo;
    CGEventSourceStateID eSid = (NULL != pSrc) ? CGEventSourceGetSourceStateID(pSrc)
                                               : kCGEventSourceStateCombinedSessionState;
    memset(&stInfo, 0, sizeof(stInfo));
    stInfo.u16Vk = (uint16)u16Vk;
    stInfo.bDown = bDown;
    stInfo.bFlagsChanged = bFlagsChanged;
    stInfo.bPrivateSrc = ((NULL != pSrc) &&
                          (kCGEventSourceStateHIDSystemState != eSid) &&
                          (kCGEventSourceStateCombinedSessionState != eSid))
                             ? DM_TRUE
                             : DM_FALSE;
    stInfo.u32Tap = (uint32)kCGSessionEventTap;
    stInfo.u64Flags = u64Flags;
    pfHook(&stInfo);
    return;
  }
  pEv = CGEventCreateKeyboardEvent(pSrc, u16Vk, bDown ? true : false);
  if (NULL == pEv)
  {
    af_mac_inj_note_fail("zoom_key");
    return;
  }
  if (bFlagsChanged) { CGEventSetType(pEv, kCGEventFlagsChanged); }
  CGEventSetFlags(pEv, (CGEventFlags)u64Flags);
  CGEventPost(kCGSessionEventTap, pEv);
  CFRelease(pEv);
}

void af_mac_post_cmd_key_repeat(dm_in uint16 u16Vk, dm_in int32 i32Cnt)
{
  bool_t bHasHook = DM_FALSE;
  CGEventSourceRef pSrc = NULL;
  uint8 u8PhysBefore = 0u, u8AddedCmd = 0u, u8KeyCmdMask = 0u;
  bool_t bHadPhysCmd = DM_FALSE;
  uint64 u64KeyFlags = 0u;
  int32 i = 0;

  if (i32Cnt <= 0) { return; }
  if (i32Cnt > 4) { i32Cnt = 4; }
  pthread_mutex_lock(&g_stAfMacModMtx);
  bHasHook = (NULL != g_pfMacSynthHook) ? DM_TRUE : DM_FALSE;
  pthread_mutex_unlock(&g_stAfMacModMtx);
  af_mac_inj_inc_key();
  if (!bHasHook) { af_mac_inj_check_ax(); }

  pSrc = CGEventSourceCreate(kCGEventSourceStatePrivate);
  u8PhysBefore = af__read_hid_phys_mod_mask();
  bHadPhysCmd = (0u != (u8PhysBefore & AF_MAC_PHYS_MOD_CMD_PAIR)) ? DM_TRUE : DM_FALSE;
  u8AddedCmd = bHadPhysCmd ? 0u : AF_MAC_PHYS_MOD_LCMD;
  u8KeyCmdMask = bHadPhysCmd ? (uint8)(u8PhysBefore & AF_MAC_PHYS_MOD_CMD_PAIR)
                             : AF_MAC_PHYS_MOD_LCMD;
  u64KeyFlags = af__cg_flags_from_phys_mask(u8KeyCmdMask);

  if (0u != u8AddedCmd)
  {
    uint64 u64DownFlags = af__cg_flags_from_phys_mask((uint8)(u8PhysBefore | AF_MAC_PHYS_MOD_LCMD));
    af__post_synth_key_ev(pSrc, (CGKeyCode)kVK_Command, DM_TRUE, u64DownFlags, DM_TRUE);
  }
  for (i = 0; i < i32Cnt; i++)
  {
    af__post_synth_key_ev(pSrc, (CGKeyCode)u16Vk, DM_TRUE, u64KeyFlags, DM_FALSE);
    af__post_synth_key_ev(pSrc, (CGKeyCode)u16Vk, DM_FALSE, u64KeyFlags, DM_FALSE);
  }
  /* 有意偏离 Yiwei 的 u8PhysAfter 跳过逻辑：Yiwei 面向 holdMs 级按键窗口，而此处为 0us 连发
   * 微秒窗（小 3~4 个数量级）；实证重读 HIDSystemState 会被在途状态误导而漏发配对 Up 致真卡键。
   * 私有源在 SessionTap 补发伪 Up 不会污染 HIDSystemState，用户若真的按着实体键，下一次真实
   * 键盘事件自带真 flags 自动自愈，故末尾无条件按 u8PhysBefore 成对抬起。 */
  if (0u != u8AddedCmd)
  {
    uint64 u64UpFlags = af__cg_flags_from_phys_mask(u8PhysBefore);
    af__post_synth_key_ev(pSrc, (CGKeyCode)kVK_Command, DM_FALSE, u64UpFlags, DM_TRUE);
  }
  if (NULL != pSrc) { CFRelease(pSrc); }
}

static void af__post_synth_move_ev(dm_in CGEventSourceRef pSrc, dm_in double dX, dm_in double dY)
{
  af_mac_synth_ev_hook_fn pfHook = NULL;
  CGEventRef pEv = NULL;

  pthread_mutex_lock(&g_stAfMacModMtx);
  pfHook = g_pfMacSynthHook;
  pthread_mutex_unlock(&g_stAfMacModMtx);
  if (NULL != pfHook)
  {
    af_mac_synth_ev_info_st stInfo;
    CGEventSourceStateID eSid = (NULL != pSrc) ? CGEventSourceGetSourceStateID(pSrc)
                                               : kCGEventSourceStateCombinedSessionState;
    memset(&stInfo, 0, sizeof(stInfo));
    stInfo.bMouseMove = DM_TRUE;
    stInfo.bPrivateSrc = ((NULL != pSrc) &&
                          (kCGEventSourceStateHIDSystemState != eSid) &&
                          (kCGEventSourceStateCombinedSessionState != eSid))
                             ? DM_TRUE
                             : DM_FALSE;
    stInfo.u32Tap = (uint32)kCGSessionEventTap;
    stInfo.u64Flags = 0u;
    stInfo.dX = dX;
    stInfo.dY = dY;
    pfHook(&stInfo);
    return;
  }
  pEv = CGEventCreateMouseEvent(pSrc, kCGEventMouseMoved, CGPointMake(dX, dY), kCGMouseButtonLeft);
  if (NULL == pEv)
  {
    af_mac_inj_note_fail("zoom_move");
    return;
  }
  CGEventSetFlags(pEv, (CGEventFlags)0);
  CGEventPost(kCGSessionEventTap, pEv);
  CFRelease(pEv);
}

void af_mac_post_zoom(dm_in double dX, dm_in double dY, dm_in int32 i32Steps)
{
  CGEventSourceRef pSrc = NULL;

  if (0 == i32Steps) { return; }
  pSrc = CGEventSourceCreate(kCGEventSourceStatePrivate);
  af__post_synth_move_ev(pSrc, dX, dY);
  if (NULL != pSrc) { CFRelease(pSrc); }
  af_mac_post_cmd_key_repeat((i32Steps > 0) ? (uint16)kVK_ANSI_Equal : (uint16)kVK_ANSI_Minus,
                             (i32Steps > 0) ? i32Steps : -i32Steps);
}
