/**
 ******************************************************************************
 * @file    af_plat_inject.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   macOS 极薄键鼠/Pencil/Unicode 注入与辅助功能/安全输入平台适配（DD v2.1 §6.2）。
 ******************************************************************************
 */

#define DM_LOG_MOD "mac_inject"

#include <dm.h>
#include <dm/log.h>
#include "af_direct_proto.h"
#include "base/af_diag.h"
#include "plat/af_plat.h"
#include "plat/af_objc_undef.h"

#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <IOKit/hidsystem/IOHIDLib.h>
#import <IOKit/hidsystem/IOHIDParameter.h>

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

/* ============================ 权限、显示器边界与安全输入 ============================ */

bool_t af_plat_perm_accessibility(void)
{
  return AXIsProcessTrusted() ? DM_TRUE : DM_FALSE;
}

void af_plat_request_screen_capture(void)
{
  (void)CGRequestScreenCaptureAccess();
}

void af_plat_request_accessibility(void)
{
  const void *apKeys[1] = {kAXTrustedCheckOptionPrompt};
  const void *apVals[1] = {kCFBooleanTrue};
  CFDictionaryRef pOpts = CFDictionaryCreate(kCFAllocatorDefault, apKeys, apVals, 1,
                                             &kCFTypeDictionaryKeyCallBacks,
                                             &kCFTypeDictionaryValueCallBacks);
  if (NULL != pOpts)
  {
    (void)AXIsProcessTrustedWithOptions(pOpts);
    CFRelease(pOpts);
  }
}

bool_t af_plat_disp_bounds(dm_in uint32 u32DispId, dm_out af_rect_f_st *pstOut)
{
  CGRect stRect;

  if ((0u == u32DispId) || (NULL == pstOut)) { return DM_FALSE; }
  stRect = CGDisplayBounds((CGDirectDisplayID)u32DispId);
  if (CGRectIsEmpty(stRect)) { return DM_FALSE; }
  *pstOut = (af_rect_f_st){(double)stRect.origin.x, (double)stRect.origin.y,
                           (double)stRect.size.width, (double)stRect.size.height};
  return DM_TRUE;
}

bool_t af_plat_cursor_pos(dm_out double *pdX, dm_out double *pdY)
{
  CGEventRef pEv = NULL;
  CGPoint stPt;

  if ((NULL == pdX) || (NULL == pdY)) { return DM_FALSE; }
  pEv = CGEventCreate(NULL);
  if (NULL == pEv) { return DM_FALSE; }
  stPt = CGEventGetLocation(pEv);
  CFRelease(pEv);
  *pdX = (double)stPt.x;
  *pdY = (double)stPt.y;
  return DM_TRUE;
}

bool_t af_plat_is_secure_input(void)
{
  return IsSecureEventInputEnabled() ? DM_TRUE : DM_FALSE;
}

int af_plat_hid_to_vk(dm_in uint16 u16HidUsage)
{
  int16_t i16Val = 0;

  if (u16HidUsage >= 256u) { return -1; }
  i16Val = g_ai16HidToVkPlus1[u16HidUsage];
  return (i16Val > 0) ? (int)(i16Val - 1) : -1;
}

/* ============================ 鼠标与滚轮注入 ============================ */

#define AF_MAC_CLICK_WINDOW_MS 500ULL
#define AF_MAC_CLICK_RADIUS_PT 6.0
#define AF_MAC_SCROLL_IDLE_MS  160ULL
#define AF_MAC_ALIGN_DIST2_PT  4.0

typedef struct af__mac_inj_diag
{
  _Atomic uint64 u64MouseEv;
  _Atomic uint64 u64DragEv;
  _Atomic uint64 u64ScrollEv;
  _Atomic uint64 u64KeyEv;
  _Atomic uint64 u64InjectFail;
  _Atomic uint64 u64WarnNs;
  _Atomic uint64 u64AxChkNs;
} af__mac_inj_diag_st;

typedef struct af__mac_click_state
{
  bool_t bHasLast;
  uint8 u8LastBtn;
  double dLastX;
  double dLastY;
  uint64 u64LastDownMs;
  int64 i64Count;
  int64 i64DragClick;
  int64 i64EventNum;
  bool_t bHasLastPos;
  double dPosX;
  double dPosY;
} af__mac_click_state_st;

typedef struct af__mac_scroll_state
{
  bool_t bActive;
  uint64 u64LastMs;
  uint64 u64Gen;
  uint64 u64LastFlags;
} af__mac_scroll_state_st;

static af__mac_inj_diag_st g_stAfMacInjDiag;
static af__mac_click_state_st g_stAfMacClick;
static pthread_mutex_t g_stAfMacScrollMtx = PTHREAD_MUTEX_INITIALIZER;
static af__mac_scroll_state_st g_stAfMacScroll;
static dispatch_queue_t g_oScrollQ = nil;
static dispatch_source_t g_oScrollTimer = nil;
static uint64 g_u64ScrollTimerGen = 0u;

static void af__mac_inj_note_fail(dm_in const char *pcOp)
{
  af_diag_inc(&g_stAfMacInjDiag.u64InjectFail);
  if (af_diag_warn_allow(&g_stAfMacInjDiag.u64WarnNs, AF_DIAG_WARN_WIN_NS))
  {
    DM_LOG_WARN("mac_inject %s failed (ax=%d)", pcOp, AXIsProcessTrusted() ? 1 : 0);
  }
}

static void af__mac_inj_check_ax(void)
{
  if ((!af_diag_warn_allow(&g_stAfMacInjDiag.u64AxChkNs, AF_DIAG_WARN_WIN_NS)) ||
      AXIsProcessTrusted())
  { return; }
  af_diag_inc(&g_stAfMacInjDiag.u64InjectFail);
  DM_LOG_WARN("mac_inject accessibility permission denied");
}

void af_plat_inject_diag_read(dm_out af_plat_input_diag_st *pstOut)
{
  if (NULL == pstOut) { return; }
  pstOut->u64MouseEv = af_diag_load(&g_stAfMacInjDiag.u64MouseEv);
  pstOut->u64DragEv = af_diag_load(&g_stAfMacInjDiag.u64DragEv);
  pstOut->u64ScrollEv = af_diag_load(&g_stAfMacInjDiag.u64ScrollEv);
  pstOut->u64KeyEv = af_diag_load(&g_stAfMacInjDiag.u64KeyEv);
  pstOut->u64InjectFail = af_diag_load(&g_stAfMacInjDiag.u64InjectFail);
}

void af_mac_click_state_reset(void)
{
  DM_LOG_INFO("mac_inject reset: mouse=%llu drag=%llu scroll=%llu kbd=%llu fail=%llu",
              (unsigned long long)af_diag_load(&g_stAfMacInjDiag.u64MouseEv),
              (unsigned long long)af_diag_load(&g_stAfMacInjDiag.u64DragEv),
              (unsigned long long)af_diag_load(&g_stAfMacInjDiag.u64ScrollEv),
              (unsigned long long)af_diag_load(&g_stAfMacInjDiag.u64KeyEv),
              (unsigned long long)af_diag_load(&g_stAfMacInjDiag.u64InjectFail));
  memset(&g_stAfMacClick, 0, sizeof(g_stAfMacClick));
  pthread_mutex_lock(&g_stAfMacScrollMtx);
  g_stAfMacScroll.bActive = DM_FALSE;
  g_stAfMacScroll.u64LastMs = 0u;
  g_stAfMacScroll.u64LastFlags = 0u;
  g_stAfMacScroll.u64Gen++;
  pthread_mutex_unlock(&g_stAfMacScrollMtx);
}

int64 af_mac_click_state_next(dm_in uint8 u8Kind, dm_in uint8 u8Btn, dm_in double dX,
                              dm_in double dY, dm_in uint64 u64NowMs)
{
  double dDx = dX - g_stAfMacClick.dLastX;
  double dDy = dY - g_stAfMacClick.dLastY;
  double dDist2 = (dDx * dDx) + (dDy * dDy);
  double dMax2 = AF_MAC_CLICK_RADIUS_PT * AF_MAC_CLICK_RADIUS_PT;

  if (1u == u8Kind)
  {
    bool_t bSameBtn = g_stAfMacClick.bHasLast && (g_stAfMacClick.u8LastBtn == u8Btn);
    bool_t bInTime = (u64NowMs >= g_stAfMacClick.u64LastDownMs) &&
                     ((u64NowMs - g_stAfMacClick.u64LastDownMs) <= AF_MAC_CLICK_WINDOW_MS);
    if (bSameBtn && bInTime && (dDist2 <= dMax2))
    {
      g_stAfMacClick.i64Count = (g_stAfMacClick.i64Count < 3) ? (g_stAfMacClick.i64Count + 1) : 1;
    }
    else
    {
      g_stAfMacClick.i64Count = 1;
    }
    g_stAfMacClick.bHasLast = DM_TRUE;
    g_stAfMacClick.u8LastBtn = u8Btn;
    g_stAfMacClick.dLastX = dX;
    g_stAfMacClick.dLastY = dY;
    g_stAfMacClick.u64LastDownMs = u64NowMs;
    return g_stAfMacClick.i64Count;
  }
  if (2u == u8Kind)
  {
    if (g_stAfMacClick.bHasLast && (g_stAfMacClick.u8LastBtn == u8Btn) &&
        (g_stAfMacClick.i64Count > 0))
    {
      return g_stAfMacClick.i64Count;
    }
    return 1;
  }
  if ((3u == u8Kind) && g_stAfMacClick.bHasLast && (dDist2 > dMax2))
  {
    g_stAfMacClick.bHasLast = DM_FALSE;
  }
  return 0;
}

static CGEventType af__mouse_event_type(dm_in uint8 u8Kind, dm_in uint8 u8Btn,
                                        dm_out CGMouseButton *peBtn)
{
  static const CGEventType kMap[4][3] = {
      {kCGEventMouseMoved, kCGEventMouseMoved, kCGEventMouseMoved},
      {kCGEventLeftMouseDown, kCGEventRightMouseDown, kCGEventOtherMouseDown},
      {kCGEventLeftMouseUp, kCGEventRightMouseUp, kCGEventOtherMouseUp},
      {kCGEventLeftMouseDragged, kCGEventRightMouseDragged, kCGEventOtherMouseDragged}};
  uint8 u8Col = (1u == u8Btn) ? 1u : ((2u == u8Btn) ? 2u : 0u);

  *peBtn = (1u == u8Btn) ? kCGMouseButtonRight
                         : ((2u == u8Btn) ? kCGMouseButtonCenter : kCGMouseButtonLeft);
  return (u8Kind <= 3u) ? kMap[u8Kind][u8Col] : kCGEventMouseMoved;
}

static void af__mac_mouse_align_move(dm_in const af_inject_mouse_st *pstEv)
{
  double dDx = pstEv->dX - g_stAfMacClick.dPosX;
  double dDy = pstEv->dY - g_stAfMacClick.dPosY;
  CGEventRef pMove = NULL;

  if ((!g_stAfMacClick.bHasLastPos) || (((dDx * dDx) + (dDy * dDy)) < AF_MAC_ALIGN_DIST2_PT))
  { return; }
  pMove = CGEventCreateMouseEvent(NULL, kCGEventMouseMoved, CGPointMake(pstEv->dX, pstEv->dY),
                                  kCGMouseButtonLeft);
  if (NULL != pMove)
  {
    CGEventSetFlags(pMove, (CGEventFlags)pstEv->u64Flags);
    CGEventPost(kCGHIDEventTap, pMove);
    CFRelease(pMove);
  }
}

static int64 af__mac_mouse_update_click(dm_in const af_inject_mouse_st *pstEv)
{
  uint64 u64NowMs = dm_hrtime() / 1000000ULL;
  int64 i64Click = af_mac_click_state_next(pstEv->u8Kind, pstEv->u8Btn, pstEv->dX, pstEv->dY,
                                           u64NowMs);

  if (1u == pstEv->u8Kind)
  {
    g_stAfMacClick.i64EventNum++;
    g_stAfMacClick.i64DragClick = i64Click;
    return i64Click;
  }
  if (3u == pstEv->u8Kind)
  {
    af_diag_inc(&g_stAfMacInjDiag.u64DragEv);
    return (g_stAfMacClick.i64DragClick > 0) ? g_stAfMacClick.i64DragClick : 1;
  }
  if (g_stAfMacClick.bHasLast)
  {
    double dDx = pstEv->dX - g_stAfMacClick.dLastX;
    double dDy = pstEv->dY - g_stAfMacClick.dLastY;
    if (((dDx * dDx) + (dDy * dDy)) > (AF_MAC_CLICK_RADIUS_PT * AF_MAC_CLICK_RADIUS_PT))
    { g_stAfMacClick.bHasLast = DM_FALSE; }
  }
  g_stAfMacClick.i64DragClick = 0;
  return (i64Click > 0) ? i64Click : 1;
}

void af_plat_inject_mouse(dm_in const af_inject_mouse_st *pstEv)
{
  CGMouseButton eBtn = kCGMouseButtonLeft;
  CGEventType eType = kCGEventMouseMoved;
  CGEventRef pEv = NULL;

  if (NULL == pstEv) { return; }
  af_diag_inc(&g_stAfMacInjDiag.u64MouseEv);
  if (1u == pstEv->u8Kind)
  {
    af__mac_inj_check_ax();
    af__mac_mouse_align_move(pstEv);
  }
  eType = af__mouse_event_type(pstEv->u8Kind, pstEv->u8Btn, &eBtn);
  pEv = CGEventCreateMouseEvent(NULL, eType, CGPointMake(pstEv->dX, pstEv->dY), eBtn);
  if (NULL == pEv)
  {
    af__mac_inj_note_fail("mouse");
    return;
  }
  if ((pstEv->u8Kind >= 1u) && (pstEv->u8Kind <= 3u))
  {
    int64 i64Click = af__mac_mouse_update_click(pstEv);
    CGEventSetIntegerValueField(pEv, kCGMouseEventClickState, (int64_t)i64Click);
    CGEventSetIntegerValueField(pEv, kCGMouseEventNumber, (int64_t)g_stAfMacClick.i64EventNum);
  }
  if ((0 != pstEv->i32DeltaX) || (0 != pstEv->i32DeltaY))
  {
    CGEventSetIntegerValueField(pEv, kCGMouseEventDeltaX, (int64_t)pstEv->i32DeltaX);
    CGEventSetIntegerValueField(pEv, kCGMouseEventDeltaY, (int64_t)pstEv->i32DeltaY);
  }
  CGEventSetFlags(pEv, (CGEventFlags)pstEv->u64Flags);
  CGEventPost(kCGHIDEventTap, pEv);
  CFRelease(pEv);
  g_stAfMacClick.bHasLastPos = DM_TRUE;
  g_stAfMacClick.dPosX = pstEv->dX;
  g_stAfMacClick.dPosY = pstEv->dY;
}

static int64 af__mac_scroll_step(dm_in uint64 u64NowMs, dm_in uint64 u64Flags,
                                 dm_out uint64 *pu64Gen)
{
  int64 i64Phase = (int64)kCGScrollPhaseBegan;

  pthread_mutex_lock(&g_stAfMacScrollMtx);
  if (g_stAfMacScroll.bActive && (u64NowMs >= g_stAfMacScroll.u64LastMs) &&
      ((u64NowMs - g_stAfMacScroll.u64LastMs) <= AF_MAC_SCROLL_IDLE_MS))
  {
    i64Phase = (int64)kCGScrollPhaseChanged;
  }
  g_stAfMacScroll.bActive = DM_TRUE;
  g_stAfMacScroll.u64LastMs = u64NowMs;
  g_stAfMacScroll.u64LastFlags = u64Flags;
  g_stAfMacScroll.u64Gen++;
  if (NULL != pu64Gen)
  {
    *pu64Gen = g_stAfMacScroll.u64Gen;
  }
  pthread_mutex_unlock(&g_stAfMacScrollMtx);
  return i64Phase;
}

int64 af_mac_scroll_phase_next(dm_in uint64 u64NowMs)
{
  return af__mac_scroll_step(u64NowMs, 0u, NULL);
}

static void af__post_scroll_event(dm_in int32 i32Dx, dm_in int32 i32Dy, dm_in uint64 u64Flags,
                                  dm_in int64 i64Phase)
{
  CGEventRef pEv = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitPixel, 2u, i32Dy, i32Dx);

  if (NULL == pEv)
  {
    af__mac_inj_note_fail("scroll");
    return;
  }
  CGEventSetIntegerValueField(pEv, kCGScrollWheelEventIsContinuous, 1);
  CGEventSetIntegerValueField(pEv, kCGScrollWheelEventScrollPhase, (int64_t)i64Phase);
  CGEventSetFlags(pEv, (CGEventFlags)u64Flags);
  CGEventPost(kCGHIDEventTap, pEv);
  CFRelease(pEv);
}

static void af__scroll_on_idle_timer(void)
{
  uint64 u64ExpectGen = g_u64ScrollTimerGen;
  uint64 u64Flags = 0u;
  bool_t bEmitEnd = DM_FALSE;

  if (nil != g_oScrollTimer)
  {
    dispatch_source_set_timer(g_oScrollTimer, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0u);
  }
  pthread_mutex_lock(&g_stAfMacScrollMtx);
  if (g_stAfMacScroll.bActive && (g_stAfMacScroll.u64Gen == u64ExpectGen))
  {
    g_stAfMacScroll.bActive = DM_FALSE;
    g_stAfMacScroll.u64Gen++;
    u64Flags = g_stAfMacScroll.u64LastFlags;
    bEmitEnd = DM_TRUE;
  }
  pthread_mutex_unlock(&g_stAfMacScrollMtx);
  if (bEmitEnd)
  {
    af__post_scroll_event(0, 0, u64Flags, (int64)kCGScrollPhaseEnded);
  }
}

static void af__scroll_init_timer(void)
{
  static dispatch_once_t tOnce;

  dispatch_once(&tOnce, ^{
    dispatch_queue_attr_t oAttr = dispatch_queue_attr_make_with_qos_class(
        DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
    g_oScrollQ = dispatch_queue_create("com.afar.inject.scroll", oAttr);
    g_oScrollTimer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0u, 0u, g_oScrollQ);
    dispatch_source_set_event_handler(g_oScrollTimer, ^{
      af__scroll_on_idle_timer();
    });
    dispatch_source_set_timer(g_oScrollTimer, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0u);
    dispatch_resume(g_oScrollTimer);
  });
}

static void af__scroll_arm_end_timer(dm_in uint64 u64Gen)
{
  af__scroll_init_timer();
  dispatch_async(g_oScrollQ, ^{
    if (u64Gen > g_u64ScrollTimerGen)
    {
      g_u64ScrollTimerGen = u64Gen;
      dispatch_source_set_timer(g_oScrollTimer,
                                dispatch_time(DISPATCH_TIME_NOW,
                                              (int64_t)(AF_MAC_SCROLL_IDLE_MS * NSEC_PER_MSEC)),
                                DISPATCH_TIME_FOREVER, 10ULL * NSEC_PER_MSEC);
    }
  });
}

void af_plat_inject_scroll(dm_in int32 i32Dx, dm_in int32 i32Dy, dm_in uint64 u64Flags)
{
  uint64 u64Gen = 0u;
  int64 i64Phase = af__mac_scroll_step(dm_hrtime() / 1000000ULL, u64Flags, &u64Gen);

  af_diag_inc(&g_stAfMacInjDiag.u64ScrollEv);
  af__post_scroll_event(i32Dx, i32Dy, u64Flags, i64Phase);
  af__scroll_arm_end_timer(u64Gen);
}

/* ============================ 键盘、修饰键与 Unicode 注入 ============================ */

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

static uint64 af__hid_mod_mask(dm_in uint16 u16Hid)
{
  if ((AF_HID_KEY_LCTRL == u16Hid) || (AF_HID_KEY_RCTRL == u16Hid)) { return (uint64)kCGEventFlagMaskControl; }
  if ((AF_HID_KEY_LSHIFT == u16Hid) || (AF_HID_KEY_RSHIFT == u16Hid)) { return (uint64)kCGEventFlagMaskShift; }
  if ((AF_HID_KEY_LALT == u16Hid) || (AF_HID_KEY_RALT == u16Hid)) { return (uint64)kCGEventFlagMaskAlternate; }
  if ((AF_HID_KEY_LGUI == u16Hid) || (AF_HID_KEY_RGUI == u16Hid)) { return (uint64)kCGEventFlagMaskCommand; }
  return 0u;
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

static void af__post_key_ev(dm_in CGEventSourceRef pSrc, dm_in CGKeyCode u16Vk,
                            dm_in bool_t bDown, dm_in uint64 u64Flags, dm_in bool_t bFlagsChanged)
{
  CGEventRef pEv = CGEventCreateKeyboardEvent(pSrc, u16Vk, bDown ? true : false);

  if (NULL == pEv)
  {
    af__mac_inj_note_fail("key");
    return;
  }
  if (bFlagsChanged)
  {
    CGEventSetType(pEv, kCGEventFlagsChanged);
  }
  CGEventSetFlags(pEv, (CGEventFlags)u64Flags);
  CGEventPost(kCGHIDEventTap, pEv);
  CFRelease(pEv);
}

void af_plat_inject_key(dm_in uint16 u16HidUsage, dm_in bool_t bDown, dm_io uint64 *pu64Flags)
{
  int iVk = af_plat_hid_to_vk(u16HidUsage);
  uint64 u64Mask = af__hid_mod_mask(u16HidUsage);
  uint64 u64Cur = (NULL != pu64Flags) ? *pu64Flags : 0u;
  CGEventSourceRef pSrc = af__kbd_event_source();

  if (iVk < 0)
  {
    return;
  }
  af_diag_inc(&g_stAfMacInjDiag.u64KeyEv);
  if (bDown)
  {
    af__mac_inj_check_ax();
  }
  if (0x39u == u16HidUsage)
  {
    bool_t bNextCaps = DM_FALSE;
    if (!bDown)
    {
      return;
    }
    bNextCaps = af__toggle_capslock_hid();
    u64Cur = bNextCaps ? (u64Cur | (uint64)kCGEventFlagMaskAlphaShift)
                       : (u64Cur & (~((uint64)kCGEventFlagMaskAlphaShift)));
    if (NULL != pu64Flags)
    {
      *pu64Flags = u64Cur;
    }
    af__post_key_ev(pSrc, (CGKeyCode)kVK_CapsLock, bNextCaps, u64Cur, DM_TRUE);
    return;
  }
  if (0u != u64Mask)
  {
    u64Cur = bDown ? (u64Cur | u64Mask) : (u64Cur & (~u64Mask));
    if (NULL != pu64Flags)
    {
      *pu64Flags = u64Cur;
    }
    af__post_key_ev(pSrc, (CGKeyCode)iVk, bDown, u64Cur, DM_TRUE);
    return;
  }
  if (0 != (CGEventSourceFlagsState(kCGEventSourceStateHIDSystemState) &
            kCGEventFlagMaskAlphaShift))
  {
    u64Cur |= (uint64)kCGEventFlagMaskAlphaShift;
  }
  af__post_key_ev(pSrc, (CGKeyCode)iVk, bDown, u64Cur | af_mac_hid_extra_key_flags(u16HidUsage),
                  DM_FALSE);
}

void af_plat_inject_flags(dm_in uint64 u64Flags)
{
  af__post_key_ev(af__kbd_event_source(), (CGKeyCode)kVK_Command, DM_FALSE, u64Flags, DM_TRUE);
}

static void af__post_vk_tap(dm_in CGEventSourceRef pSrc, dm_in CGKeyCode u16Vk)
{
  af__post_key_ev(pSrc, u16Vk, DM_TRUE, 0u, DM_FALSE);
  af__post_key_ev(pSrc, u16Vk, DM_FALSE, 0u, DM_FALSE);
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
      af__mac_inj_note_fail("unicode");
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

  if ((NULL == pu16Units) || (0u == uCount) || (uCount > 20u))
  {
    return;
  }
  af_diag_inc(&g_stAfMacInjDiag.u64KeyEv);
  while (i < uCount)
  {
    uint16 u16Ch = pu16Units[i];
    if (0x000Du == u16Ch)
    {
      af__post_vk_tap(pSrc, (CGKeyCode)kVK_Return);
      i += (((i + 1u) < uCount) && (0x000Au == pu16Units[i + 1u])) ? 2u : 1u;
    }
    else if (0x000Au == u16Ch)
    {
      af__post_vk_tap(pSrc, (CGKeyCode)kVK_Return);
      i++;
    }
    else if (0x0009u == u16Ch)
    {
      af__post_vk_tap(pSrc, (CGKeyCode)kVK_Tab);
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

/* ============================ Apple Pencil TabletPoint 注入 ============================ */

static void af__post_tablet_prox(dm_in bool_t bEnter, dm_in uint64 u64Flags)
{
  CGEventRef pProx = CGEventCreate(NULL);

  if (NULL == pProx)
  {
    return;
  }
  CGEventSetType(pProx, kCGEventTabletProximity);
  CGEventSetIntegerValueField(pProx, kCGTabletProximityEventEnterProximity, bEnter ? 1 : 0);
  CGEventSetIntegerValueField(pProx, kCGTabletProximityEventPointerType, 1);
  CGEventSetFlags(pProx, (CGEventFlags)u64Flags);
  CGEventPost(kCGHIDEventTap, pProx);
  CFRelease(pProx);
}

void af_plat_inject_pencil(dm_in const af_inject_pencil_st *pstEv)
{
  CGEventType eType = kCGEventMouseMoved;
  CGEventRef pEv = NULL;

  if (NULL == pstEv) { return; }
  if ((AF_PENCIL_HOVER == pstEv->u8Phase) && pstEv->bExitProx)
  {
    af__post_tablet_prox(DM_FALSE, pstEv->u64Flags);
    return;
  }
  if (pstEv->bEnterProx) { af__post_tablet_prox(DM_TRUE, pstEv->u64Flags); }
  if (AF_PENCIL_DOWN == pstEv->u8Phase) { eType = kCGEventLeftMouseDown; }
  else if (AF_PENCIL_MOVE == pstEv->u8Phase) { eType = kCGEventLeftMouseDragged; }
  else if ((AF_PENCIL_UP == pstEv->u8Phase) || (AF_PENCIL_CANCEL == pstEv->u8Phase))
  { eType = kCGEventLeftMouseUp; }

  pEv = CGEventCreateMouseEvent(NULL, eType, CGPointMake(pstEv->dX, pstEv->dY), kCGMouseButtonLeft);
  if (NULL != pEv)
  {
    CGEventSetIntegerValueField(pEv, kCGMouseEventSubtype, kCGEventMouseSubtypeTabletPoint);
    CGEventSetDoubleValueField(pEv, kCGTabletEventPointPressure, (double)pstEv->fPressure);
    CGEventSetDoubleValueField(pEv, kCGTabletEventTiltX, (double)pstEv->fTiltX);
    CGEventSetDoubleValueField(pEv, kCGTabletEventTiltY, (double)pstEv->fTiltY);
    CGEventSetFlags(pEv, (CGEventFlags)pstEv->u64Flags);
    CGEventPost(kCGHIDEventTap, pEv);
    CFRelease(pEv);
  }
  if (pstEv->bExitProx)
  {
    af__post_tablet_prox(DM_FALSE, pstEv->u64Flags);
  }
}
