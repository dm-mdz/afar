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

#include <pthread.h>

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

static pthread_mutex_t g_stAfMacModMtx = PTHREAD_MUTEX_INITIALIZER;
static uint8 g_u8MacHeldModMask = 0u;
static af_mac_key_ev_hook_fn g_pfMacKeyHook = NULL;

void af_mac_inject_set_key_hook(dm_in af_mac_key_ev_hook_fn pfHook)
{
  pthread_mutex_lock(&g_stAfMacModMtx);
  g_pfMacKeyHook = pfHook;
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

static CGEventSourceRef af__kbd_event_source(void)
{
  static dispatch_once_t tOnce;
  static CGEventSourceRef pSrc = NULL;

  dispatch_once(&tOnce, ^{
    pSrc = CGEventSourceCreate(kCGEventSourceStateHIDSystemState);
  });
  return pSrc;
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
  CGEventRef pEv = NULL;

  pthread_mutex_lock(&g_stAfMacModMtx);
  pfHook = g_pfMacKeyHook;
  pthread_mutex_unlock(&g_stAfMacModMtx);
  if (NULL != pfHook)
  {
    pfHook((uint16)u16Vk, bDown, u64Flags, bFlagsChanged);
    return;
  }
  pEv = CGEventCreateKeyboardEvent(af__kbd_event_source(), u16Vk, bDown ? true : false);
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
  CGEventSourceRef pSrc = af__kbd_event_source();
  size_t i = 0u;

  if ((NULL == pu16Units) || (0u == uCount) || (uCount > 20u)) { return; }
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
