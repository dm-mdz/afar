/**
 * @file    af_vw_lin_input.c
 * @brief   Linux 串流输入采集：106 键 evdev/XKB->HID 映射、Wayland 快捷键抑制、逃生热键与剪贴板同步。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "vw_lin_in"

#include "af_vw_lin_internal.h"

#include <gdk/wayland/gdkwayland.h>
#include <linux/input-event-codes.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AF_VW_MOD_LCTRL  (1u << 0)
#define AF_VW_MOD_LSHIFT (1u << 1)
#define AF_VW_MOD_LALT   (1u << 2)
#define AF_VW_MOD_LGUI   (1u << 3)
#define AF_VW_MOD_RCTRL  (1u << 4)
#define AF_VW_MOD_RSHIFT (1u << 5)
#define AF_VW_MOD_RALT   (1u << 6)
#define AF_VW_MOD_RGUI   (1u << 7)
#define AF_VW_HID_Q      0x14u
#define AF_VW_HID_F      0x09u

/* ---- Wayland 协议描述符（零外部生成头依赖） ---- */

static const struct wl_interface af_zwp_inhibitor_iface;
static const struct wl_interface af_zwp_locked_ptr_iface;

static const struct wl_interface *g_apstInhibitTypes[] = {
    &af_zwp_inhibitor_iface, &wl_surface_interface, &wl_seat_interface};
static const struct wl_message g_astInhibitMgrReqs[] = {
    {"destroy", "", g_apstInhibitTypes}, {"inhibit_shortcuts", "noo", g_apstInhibitTypes}};
static const struct wl_interface af_zwp_inhibit_mgr_iface = {
    "zwp_keyboard_shortcuts_inhibit_manager_v1", 1, 2, g_astInhibitMgrReqs, 0, NULL};
static const struct wl_message g_astInhibitorReqs[] = {{"destroy", "", NULL}};
static const struct wl_message g_astInhibitorEvs[] = {{"active", "", NULL}, {"inactive", "", NULL}};
static const struct wl_interface af_zwp_inhibitor_iface = {
    "zwp_keyboard_shortcuts_inhibitor_v1", 1, 1, g_astInhibitorReqs, 2, g_astInhibitorEvs};

static const struct wl_interface *g_apstPtrLockTypes[] = {
    &af_zwp_locked_ptr_iface, &wl_surface_interface, &wl_pointer_interface, &wl_region_interface, NULL};
static const struct wl_message g_astPtrConstraintsReqs[] = {
    {"destroy", "", NULL}, {"lock_pointer", "noo?ou", g_apstPtrLockTypes},
    {"confine_pointer", "noo?ou", g_apstPtrLockTypes}};
static const struct wl_interface af_zwp_ptr_constraints_iface = {
    "zwp_pointer_constraints_v1", 1, 3, g_astPtrConstraintsReqs, 0, NULL};
static const struct wl_message g_astLockedPtrReqs[] = {
    {"destroy", "", NULL}, {"set_cursor_position_hint", "ff", NULL}, {"set_region", "?o", g_apstPtrLockTypes + 3}};
static const struct wl_message g_astLockedPtrEvs[] = {{"locked", "", NULL}, {"unlocked", "", NULL}};
static const struct wl_interface af_zwp_locked_ptr_iface = {
    "zwp_locked_pointer_v1", 1, 3, g_astLockedPtrReqs, 2, g_astLockedPtrEvs};

typedef struct af__wl_inhibitor_listener {
  void (*active)(void *pvData, struct wl_proxy *pObj);
  void (*inactive)(void *pvData, struct wl_proxy *pObj);
} af__wl_inhibitor_listener_st;

typedef struct af__lin_input_state {
  GtkWindow *pWin; GtkWidget *pVideo; gulong uActiveSig; gulong uClipSig; GdkClipboard *pClip;
  GtkIMContext *pImCtx;
  struct wl_registry *pWlReg; struct wl_proxy *pInhibitMgr; struct wl_proxy *pInhibitor;
  struct wl_proxy *pPtrConstraints; struct wl_proxy *pLockedPtr;
  bool_t bClientInhibitWanted; bool_t bFocusLost; bool_t bDeniedNotified;
  bool_t bImeComposing; uint8 abImSwallowed[512]; bool_t abShiftMirrored[2];
  uint8 u8ModMask; uint8 u8HeldBtnMask; bool_t bSwallowQUp; bool_t bSwallowFUp;
  uint64 u64LastFsUs;
  double dScrollRemX; double dScrollRemY;
} af__lin_input_state_st;

static af__lin_input_state_st g_stIn;

/* ---- 106 键 evdev / XKB -> USB HID 0x07 ---- */

static const uint16 g_au16EvdevToHid[256] = {
    [KEY_A] = 0x04u, [KEY_B] = 0x05u, [KEY_C] = 0x06u, [KEY_D] = 0x07u, [KEY_E] = 0x08u,
    [KEY_F] = 0x09u, [KEY_G] = 0x0Au, [KEY_H] = 0x0Bu, [KEY_I] = 0x0Cu, [KEY_J] = 0x0Du,
    [KEY_K] = 0x0Eu, [KEY_L] = 0x0Fu, [KEY_M] = 0x10u, [KEY_N] = 0x11u, [KEY_O] = 0x12u,
    [KEY_P] = 0x13u, [KEY_Q] = 0x14u, [KEY_R] = 0x15u, [KEY_S] = 0x16u, [KEY_T] = 0x17u,
    [KEY_U] = 0x18u, [KEY_V] = 0x19u, [KEY_W] = 0x1Au, [KEY_X] = 0x1Bu, [KEY_Y] = 0x1Cu,
    [KEY_Z] = 0x1Du, [KEY_1] = 0x1Eu, [KEY_2] = 0x1Fu, [KEY_3] = 0x20u, [KEY_4] = 0x21u,
    [KEY_5] = 0x22u, [KEY_6] = 0x23u, [KEY_7] = 0x24u, [KEY_8] = 0x25u, [KEY_9] = 0x26u,
    [KEY_0] = 0x27u, [KEY_ENTER] = 0x28u, [KEY_ESC] = 0x29u, [KEY_BACKSPACE] = 0x2Au,
    [KEY_TAB] = 0x2Bu, [KEY_SPACE] = 0x2Cu, [KEY_MINUS] = 0x2Du, [KEY_EQUAL] = 0x2Eu,
    [KEY_LEFTBRACE] = 0x2Fu, [KEY_RIGHTBRACE] = 0x30u, [KEY_BACKSLASH] = 0x31u,
    [KEY_SEMICOLON] = 0x33u, [KEY_APOSTROPHE] = 0x34u, [KEY_GRAVE] = 0x35u, [KEY_COMMA] = 0x36u,
    [KEY_DOT] = 0x37u, [KEY_SLASH] = 0x38u, [KEY_CAPSLOCK] = 0x39u, [KEY_F1] = 0x3Au,
    [KEY_F2] = 0x3Bu, [KEY_F3] = 0x3Cu, [KEY_F4] = 0x3Du, [KEY_F5] = 0x3Eu, [KEY_F6] = 0x3Fu,
    [KEY_F7] = 0x40u, [KEY_F8] = 0x41u, [KEY_F9] = 0x42u, [KEY_F10] = 0x43u, [KEY_F11] = 0x44u,
    [KEY_F12] = 0x45u, [KEY_SYSRQ] = 0x46u, [KEY_SCROLLLOCK] = 0x47u, [KEY_PAUSE] = 0x48u,
    [KEY_INSERT] = 0x49u, [KEY_HOME] = 0x4Au, [KEY_PAGEUP] = 0x4Bu, [KEY_DELETE] = 0x4Cu,
    [KEY_END] = 0x4Du, [KEY_PAGEDOWN] = 0x4Eu, [KEY_RIGHT] = 0x4Fu, [KEY_LEFT] = 0x50u,
    [KEY_DOWN] = 0x51u, [KEY_UP] = 0x52u, [KEY_NUMLOCK] = 0x53u, [KEY_KPSLASH] = 0x54u,
    [KEY_KPASTERISK] = 0x55u, [KEY_KPMINUS] = 0x56u, [KEY_KPPLUS] = 0x57u, [KEY_KPENTER] = 0x58u,
    [KEY_KP1] = 0x59u, [KEY_KP2] = 0x5Au, [KEY_KP3] = 0x5Bu, [KEY_KP4] = 0x5Cu, [KEY_KP5] = 0x5Du,
    [KEY_KP6] = 0x5Eu, [KEY_KP7] = 0x5Fu, [KEY_KP8] = 0x60u, [KEY_KP9] = 0x61u, [KEY_KP0] = 0x62u,
    [KEY_KPDOT] = 0x63u, [KEY_102ND] = 0x64u, [KEY_COMPOSE] = 0x65u, [KEY_KPEQUAL] = 0x67u,
    [KEY_F13] = 0x68u, [KEY_F14] = 0x69u, [KEY_F15] = 0x6Au, [KEY_F16] = 0x6Bu, [KEY_F17] = 0x6Cu,
    [KEY_F18] = 0x6Du, [KEY_F19] = 0x6Eu, [KEY_F20] = 0x6Fu, [KEY_F21] = 0x70u, [KEY_F22] = 0x71u,
    [KEY_F23] = 0x72u, [KEY_F24] = 0x73u, [KEY_LEFTCTRL] = 0xE0u, [KEY_LEFTSHIFT] = 0xE1u,
    [KEY_LEFTALT] = 0xE2u, [KEY_LEFTMETA] = 0xE3u, [KEY_RIGHTCTRL] = 0xE4u, [KEY_RIGHTSHIFT] = 0xE5u,
    [KEY_RIGHTALT] = 0xE6u, [KEY_RIGHTMETA] = 0xE7u,
};

typedef struct af__keysym_hid { uint32 u32Sym; uint16 u16Hid; } af__keysym_hid_st;

static const af__keysym_hid_st g_astSymToHid[] = {
    {XKB_KEY_Return, 0x28u}, {XKB_KEY_Escape, 0x29u}, {XKB_KEY_BackSpace, 0x2Au},
    {XKB_KEY_Tab, 0x2Bu}, {XKB_KEY_space, 0x2Cu}, {XKB_KEY_minus, 0x2Du},
    {XKB_KEY_equal, 0x2Eu}, {XKB_KEY_bracketleft, 0x2Fu}, {XKB_KEY_bracketright, 0x30u},
    {XKB_KEY_backslash, 0x31u}, {XKB_KEY_semicolon, 0x33u}, {XKB_KEY_apostrophe, 0x34u},
    {XKB_KEY_grave, 0x35u}, {XKB_KEY_comma, 0x36u}, {XKB_KEY_period, 0x37u},
    {XKB_KEY_slash, 0x38u}, {XKB_KEY_Caps_Lock, 0x39u}, {XKB_KEY_Print, 0x46u},
    {XKB_KEY_Scroll_Lock, 0x47u}, {XKB_KEY_Pause, 0x48u}, {XKB_KEY_Insert, 0x49u},
    {XKB_KEY_Home, 0x4Au}, {XKB_KEY_Prior, 0x4Bu}, {XKB_KEY_Delete, 0x4Cu},
    {XKB_KEY_End, 0x4Du}, {XKB_KEY_Next, 0x4Eu}, {XKB_KEY_Right, 0x4Fu},
    {XKB_KEY_Left, 0x50u}, {XKB_KEY_Down, 0x51u}, {XKB_KEY_Up, 0x52u},
    {XKB_KEY_Num_Lock, 0x53u}, {XKB_KEY_KP_Divide, 0x54u}, {XKB_KEY_KP_Multiply, 0x55u},
    {XKB_KEY_KP_Subtract, 0x56u}, {XKB_KEY_KP_Add, 0x57u}, {XKB_KEY_KP_Enter, 0x58u},
    {XKB_KEY_KP_1, 0x59u}, {XKB_KEY_KP_2, 0x5Au}, {XKB_KEY_KP_3, 0x5Bu},
    {XKB_KEY_KP_4, 0x5Cu}, {XKB_KEY_KP_5, 0x5Du}, {XKB_KEY_KP_6, 0x5Eu},
    {XKB_KEY_KP_7, 0x5Fu}, {XKB_KEY_KP_8, 0x60u}, {XKB_KEY_KP_9, 0x61u},
    {XKB_KEY_KP_0, 0x62u}, {XKB_KEY_KP_Decimal, 0x63u}, {XKB_KEY_less, 0x64u},
    {XKB_KEY_Menu, 0x65u}, {XKB_KEY_KP_Equal, 0x67u}, {XKB_KEY_Control_L, 0xE0u},
    {XKB_KEY_Shift_L, 0xE1u}, {XKB_KEY_Alt_L, 0xE2u}, {XKB_KEY_Super_L, 0xE3u},
    {XKB_KEY_Control_R, 0xE4u}, {XKB_KEY_Shift_R, 0xE5u}, {XKB_KEY_Alt_R, 0xE6u},
    {XKB_KEY_ISO_Level3_Shift, 0xE6u}, {XKB_KEY_Super_R, 0xE7u},
};

uint16 af_vw_lin_evdev_to_hid(dm_in uint32 u32Evdev) {
  return (u32Evdev < 256u) ? g_au16EvdevToHid[u32Evdev] : 0u;
}

uint16 af_vw_lin_keysym_to_hid(dm_in uint32 u32Keysym) {
  size_t i = 0u;
  if ((u32Keysym >= XKB_KEY_a) && (u32Keysym <= XKB_KEY_z)) { return (uint16)(0x04u + (u32Keysym - XKB_KEY_a)); }
  if ((u32Keysym >= XKB_KEY_A) && (u32Keysym <= XKB_KEY_Z)) { return (uint16)(0x04u + (u32Keysym - XKB_KEY_A)); }
  if ((u32Keysym >= XKB_KEY_1) && (u32Keysym <= XKB_KEY_9)) { return (uint16)(0x1Eu + (u32Keysym - XKB_KEY_1)); }
  if (XKB_KEY_0 == u32Keysym) { return 0x27u; }
  if ((u32Keysym >= XKB_KEY_F1) && (u32Keysym <= XKB_KEY_F12)) { return (uint16)(0x3Au + (u32Keysym - XKB_KEY_F1)); }
  if ((u32Keysym >= XKB_KEY_F13) && (u32Keysym <= XKB_KEY_F24)) { return (uint16)(0x68u + (u32Keysym - XKB_KEY_F13)); }
  for (i = 0u; i < (sizeof(g_astSymToHid) / sizeof(g_astSymToHid[0])); i++) {
    if (g_astSymToHid[i].u32Sym == u32Keysym) { return g_astSymToHid[i].u16Hid; }
  }
  return 0u;
}

uint16 af_vw_lin_key_to_hid(dm_in uint32 u32XkbKeycode, dm_in uint32 u32Keysym) {
  if (u32XkbKeycode >= 8u) {
    uint16 u16Hid = af_vw_lin_evdev_to_hid(u32XkbKeycode - 8u);
    if (0u != u16Hid) { return u16Hid; }
  }
  return af_vw_lin_keysym_to_hid(u32Keysym);
}

bool_t af_vw_lin_is_escape_combo(dm_in uint8 u8ModMask, dm_in uint16 u16Hid, dm_in bool_t bDown) {
  bool_t bCtrl = (0u != (u8ModMask & (AF_VW_MOD_LCTRL | AF_VW_MOD_RCTRL))) ? DM_TRUE : DM_FALSE;
  bool_t bAlt = (0u != (u8ModMask & (AF_VW_MOD_LALT | AF_VW_MOD_RALT))) ? DM_TRUE : DM_FALSE;
  bool_t bShift = (0u != (u8ModMask & (AF_VW_MOD_LSHIFT | AF_VW_MOD_RSHIFT))) ? DM_TRUE : DM_FALSE;
  return (bDown && bCtrl && bAlt && bShift && (AF_VW_HID_Q == u16Hid)) ? DM_TRUE : DM_FALSE;
}

bool_t af_vw_lin_is_fullscreen_combo(dm_in uint8 u8ModMask, dm_in uint16 u16Hid, dm_in bool_t bDown) {
  bool_t bCtrl = (0u != (u8ModMask & (AF_VW_MOD_LCTRL | AF_VW_MOD_RCTRL))) ? DM_TRUE : DM_FALSE;
  bool_t bAlt = (0u != (u8ModMask & (AF_VW_MOD_LALT | AF_VW_MOD_RALT))) ? DM_TRUE : DM_FALSE;
  bool_t bShift = (0u != (u8ModMask & (AF_VW_MOD_LSHIFT | AF_VW_MOD_RSHIFT))) ? DM_TRUE : DM_FALSE;
  return (bDown && bCtrl && bAlt && (!bShift) && (AF_VW_HID_F == u16Hid)) ? DM_TRUE : DM_FALSE;
}

void af_vw_lin_norm_content_pt(dm_in double dX, dm_in double dY,
                               dm_in const af_vw_lin_rect_f_st *pstRect, dm_out float *pfNx,
                               dm_out float *pfNy) {
  float fX = 0.0f, fY = 0.0f;
  if ((NULL == pfNx) || (NULL == pfNy)) { return; }
  if ((NULL != pstRect) && (pstRect->fW > 0.0f) && (pstRect->fH > 0.0f)) {
    fX = (float)((dX - (double)pstRect->fX) / (double)pstRect->fW);
    fY = (float)((dY - (double)pstRect->fY) / (double)pstRect->fH);
  }
  *pfNx = (fX < 0.0f) ? 0.0f : ((fX > 1.0f) ? 1.0f : fX);
  *pfNy = (fY < 0.0f) ? 0.0f : ((fY > 1.0f) ? 1.0f : fY);
}

/* ---- Wayland 快捷键抑制与降级 ---- */

static void af__notify_inhibit_denied(void) {
  if (g_stIn.bDeniedNotified) { return; }
  g_stIn.bDeniedNotified = DM_TRUE;
  af_vw_lin_push_hud_banner(
      af_client_is_use_zh()
          ? "系统未授快捷键抑制权限，组合键将由本机处理 (hotkey_inhibit_denied)"
          : "Shortcut inhibition unavailable; system shortcuts stay local (hotkey_inhibit_denied)",
      3000u);
}

static void af__wl_inhibitor_active(void *pvData, struct wl_proxy *pObj) { (void)pvData; (void)pObj; }
static void af__wl_inhibitor_inactive(void *pvData, struct wl_proxy *pObj) {
  (void)pvData; (void)pObj;
  if (g_stIn.bClientInhibitWanted && (!g_stIn.bFocusLost)) { af__notify_inhibit_denied(); }
}

static const af__wl_inhibitor_listener_st g_stWlInhibitorListener = {
    af__wl_inhibitor_active, af__wl_inhibitor_inactive};

static void af__wl_reg_global(void *pvData, struct wl_registry *pReg, uint32_t u32Name,
                              const char *pcIface, uint32_t u32Ver) {
  (void)pvData; (void)u32Ver;
  if ((0 == strcmp(pcIface, af_zwp_inhibit_mgr_iface.name)) && (NULL == g_stIn.pInhibitMgr)) {
    g_stIn.pInhibitMgr = (struct wl_proxy *)wl_registry_bind(pReg, u32Name, &af_zwp_inhibit_mgr_iface, 1u);
  } else if ((0 == strcmp(pcIface, af_zwp_ptr_constraints_iface.name)) && (NULL == g_stIn.pPtrConstraints)) {
    g_stIn.pPtrConstraints = (struct wl_proxy *)wl_registry_bind(pReg, u32Name, &af_zwp_ptr_constraints_iface, 1u);
  }
}

static void af__wl_reg_remove(void *pvData, struct wl_registry *pReg, uint32_t u32Name) {
  (void)pvData; (void)pReg; (void)u32Name;
}

static const struct wl_registry_listener g_stWlRegListener = {af__wl_reg_global, af__wl_reg_remove};

static void af__wl_bind_globals_once(void) {
  GdkDisplay *pDisp = gdk_display_get_default();
  struct wl_display *pWlDpy = NULL;
  if ((NULL != g_stIn.pWlReg) || (NULL == pDisp) || (!GDK_IS_WAYLAND_DISPLAY(pDisp))) { return; }
  pWlDpy = gdk_wayland_display_get_wl_display(pDisp);
  if (NULL == pWlDpy) { return; }
  g_stIn.pWlReg = wl_display_get_registry(pWlDpy);
  if (NULL != g_stIn.pWlReg) {
    (void)wl_registry_add_listener(g_stIn.pWlReg, &g_stWlRegListener, NULL);
    (void)wl_display_roundtrip(pWlDpy);
  }
}

static void af__wl_destroy_proxy(dm_io struct wl_proxy **ppProxy) {
  if ((NULL != ppProxy) && (NULL != *ppProxy)) {
    (void)wl_proxy_marshal_flags(*ppProxy, 0u, NULL, wl_proxy_get_version(*ppProxy), WL_MARSHAL_FLAG_DESTROY);
    *ppProxy = NULL;
  }
}

static void af__sync_inhibit_on_main(void) {
  GdkDisplay *pDisp = gdk_display_get_default();
  GdkSurface *pSurf = (NULL != g_stIn.pWin) ? gtk_native_get_surface(GTK_NATIVE(g_stIn.pWin)) : NULL;
  bool_t bWantLive = (g_stIn.bClientInhibitWanted && (!g_stIn.bFocusLost)) ? DM_TRUE : DM_FALSE;
  g_stIn.u8ModMask = 0u;
  g_stIn.bSwallowQUp = DM_FALSE;
  g_stIn.bSwallowFUp = DM_FALSE;
  if (!bWantLive) {
    af__wl_destroy_proxy(&g_stIn.pInhibitor);
    af__wl_destroy_proxy(&g_stIn.pLockedPtr);
    if ((NULL != pSurf) && GDK_IS_TOPLEVEL(pSurf)) { gdk_toplevel_restore_system_shortcuts(GDK_TOPLEVEL(pSurf)); }
    return;
  }
  if ((NULL == pDisp) || (NULL == pSurf)) { return; }
  if (GDK_IS_WAYLAND_DISPLAY(pDisp)) {
    struct wl_surface *pWlSurf = gdk_wayland_surface_get_wl_surface(pSurf);
    GdkSeat *pSeat = gdk_display_get_default_seat(pDisp);
    struct wl_seat *pWlSeat = (NULL != pSeat) ? gdk_wayland_seat_get_wl_seat(pSeat) : NULL;
    af__wl_bind_globals_once();
    af__wl_destroy_proxy(&g_stIn.pInhibitor);
    if ((NULL != g_stIn.pInhibitMgr) && (NULL != pWlSurf) && (NULL != pWlSeat)) {
      g_stIn.pInhibitor = wl_proxy_marshal_flags(
          g_stIn.pInhibitMgr, 1u, &af_zwp_inhibitor_iface,
          wl_proxy_get_version(g_stIn.pInhibitMgr), 0u, NULL, pWlSurf, pWlSeat);
      if (NULL != g_stIn.pInhibitor) {
        (void)wl_proxy_add_listener(g_stIn.pInhibitor, (void (**)(void))(void *)&g_stWlInhibitorListener, NULL);
        return;
      }
    }
    af__notify_inhibit_denied();
    return;
  }
  if (GDK_IS_TOPLEVEL(pSurf)) { gdk_toplevel_inhibit_system_shortcuts(GDK_TOPLEVEL(pSurf), NULL); }
  else { af__notify_inhibit_denied(); }
}

static void af__apply_inhibit_on_main(dm_in bool_t bEnable) {
  g_stIn.bClientInhibitWanted = bEnable ? DM_TRUE : DM_FALSE;
  af__sync_inhibit_on_main();
}

static gboolean af__inhibit_idle(gpointer pvData) {
  af__apply_inhibit_on_main((0u != (uintptr_t)pvData) ? DM_TRUE : DM_FALSE);
  return G_SOURCE_REMOVE;
}

/* ---- GtkIMMulticontext 与 3 态 IME 路由 ---- */

static void af__on_im_preedit_start(GtkIMContext *pCtx, gpointer pvU) {
  (void)pCtx; (void)pvU; g_stIn.bImeComposing = DM_TRUE;
}
static void af__on_im_preedit_end(GtkIMContext *pCtx, gpointer pvU) {
  (void)pCtx; (void)pvU; g_stIn.bImeComposing = DM_FALSE;
}
static void af__on_im_commit(GtkIMContext *pCtx, const gchar *pcStr, gpointer pvU) {
  (void)pCtx; (void)pvU;
  if ((NULL != pcStr) && ('\0' != pcStr[0])) { af_client_push_text_commit(pcStr); }
}

static bool_t af__lin_hid_is_ime_start(dm_in uint16 u16Hid) {
  if ((u16Hid >= AF_HID_KEY_A) && (u16Hid <= AF_HID_KEY_Z)) { return DM_TRUE; }
  if ((u16Hid >= AF_HID_KEY_1) && (u16Hid <= AF_HID_KEY_0)) { return DM_TRUE; }
  if ((u16Hid >= 0x2Du) && (u16Hid <= 0x38u)) { return DM_TRUE; }
  return (0x64u == u16Hid) ? DM_TRUE : DM_FALSE;
}

static void af__send_raw_key(dm_in uint16 u16Hid, dm_in bool_t bDown) {
  af_cli_in_ev_st stEv;
  memset(&stEv, 0, sizeof(stEv));
  stEv.u8Kind = AF_EV_KEY; stEv.u16HidUsage = u16Hid; stEv.bDown = bDown;
  (void)af_client_push_input(&stEv);
}

static bool_t af__im_try_filter_down(dm_in GtkEventControllerKey *pCtrl, dm_in guint uKeycode,
                                     dm_in uint16 u16Hid, dm_in GdkModifierType uState) {
  uint8 u8SysMod = AF_VW_MOD_LCTRL | AF_VW_MOD_RCTRL | AF_VW_MOD_LALT | AF_VW_MOD_RALT |
                   AF_VW_MOD_LGUI | AF_VW_MOD_RGUI;
  GdkModifierType uGdkSys = GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK | GDK_META_MASK;
  bool_t bIsShift = ((AF_HID_KEY_LSHIFT == u16Hid) || (AF_HID_KEY_RSHIFT == u16Hid)) ? DM_TRUE : DM_FALSE;
  GdkEvent *pEv = (NULL != g_stIn.pImCtx) ? gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(pCtrl)) : NULL;
  if ((NULL == pEv) || (0u != (g_stIn.u8ModMask & u8SysMod)) || (0u != (uState & uGdkSys))) { return DM_FALSE; }
  if (bIsShift) {
    uint8 u8Idx = (AF_HID_KEY_RSHIFT == u16Hid) ? 1u : 0u;
    gboolean bConsumed = gtk_im_context_filter_keypress(g_stIn.pImCtx, pEv);
    if (bConsumed || g_stIn.bImeComposing) {
      if (uKeycode < 512u) { g_stIn.abImSwallowed[uKeycode] = 1u; }
      if (!g_stIn.bImeComposing) { g_stIn.abShiftMirrored[u8Idx] = DM_TRUE; af__send_raw_key(u16Hid, DM_TRUE); }
      return DM_TRUE;
    }
    return DM_FALSE;
  }
  if ((!g_stIn.bImeComposing) && (!af__lin_hid_is_ime_start(u16Hid))) { return DM_FALSE; }
  if (gtk_im_context_filter_keypress(g_stIn.pImCtx, pEv) || g_stIn.bImeComposing) {
    if (uKeycode < 512u) { g_stIn.abImSwallowed[uKeycode] = 1u; }
    return DM_TRUE;
  }
  return DM_FALSE;
}

/* ---- 键鼠、失焦与剪贴板事件回调 ---- */

static void af__update_mod_mask(dm_in uint16 u16Hid, dm_in bool_t bDown) {
  if ((u16Hid >= AF_HID_KEY_LCTRL) && (u16Hid <= AF_HID_KEY_RGUI)) {
    uint8 u8Bit = (uint8)(1u << (u16Hid - AF_HID_KEY_LCTRL));
    if (bDown) { g_stIn.u8ModMask |= u8Bit; } else { g_stIn.u8ModMask &= (uint8)(~u8Bit); }
  }
}

static uint8 af__merge_gdk_mods(dm_in uint8 u8Tracked, dm_in GdkModifierType uState) {
  uint8 u8M = u8Tracked;
  if (0u != (uState & GDK_CONTROL_MASK)) { u8M |= AF_VW_MOD_LCTRL; }
  if (0u != (uState & GDK_ALT_MASK)) { u8M |= AF_VW_MOD_LALT; }
  if (0u != (uState & GDK_SHIFT_MASK)) { u8M |= AF_VW_MOD_LSHIFT; }
  return u8M;
}

static gboolean af__on_key_pressed(GtkEventControllerKey *pCtrl, guint uKeyval, guint uKeycode,
                                   GdkModifierType uState, gpointer pvUser) {
  uint16 u16Hid = af_vw_lin_key_to_hid((uint32)uKeycode, (uint32)uKeyval);
  uint8 u8LiveMods = 0u;
  af_cli_in_ev_st stEv;
  (void)pvUser;
  if (0u == u16Hid) { return FALSE; }
  af__update_mod_mask(u16Hid, DM_TRUE);
  u8LiveMods = af__merge_gdk_mods(g_stIn.u8ModMask, uState);
  if (af_vw_lin_is_escape_combo(g_stIn.u8ModMask, u16Hid, DM_TRUE)) {
    g_stIn.bSwallowQUp = DM_TRUE;
    af_vw_plat_set_hotkey_inhibit(DM_FALSE);
    af_client_on_escape_hotkey();
    return TRUE;
  }
  if (af_vw_lin_is_fullscreen_combo(u8LiveMods, u16Hid, DM_TRUE)) {
    uint64 u64NowUs = (uint64)g_get_monotonic_time();
    bool_t bDebounceOk =
        ((0ULL == g_stIn.u64LastFsUs) ||
         ((u64NowUs >= g_stIn.u64LastFsUs) && ((u64NowUs - g_stIn.u64LastFsUs) >= 200000ULL)))
            ? DM_TRUE
            : DM_FALSE;
    if ((!g_stIn.bSwallowFUp) && bDebounceOk) {
      g_stIn.u64LastFsUs = u64NowUs;
      memset(&stEv, 0, sizeof(stEv));
      stEv.u8Flags = AF_IN_FLAG_RELEASE_ALL;
      (void)af_client_push_input(&stEv);
      DM_LOG_INFO("[vw_lin_in] hotkey Ctrl+Alt+F triggered (inhibit=%d full=%d)",
                  g_stIn.bClientInhibitWanted ? 1 : 0, af_vw_lin_gfx_is_fullscreen() ? 1 : 0);
      af_vw_lin_gfx_toggle_fullscreen();
    }
    g_stIn.bSwallowFUp = DM_TRUE;
    return TRUE;
  }
  if ((AF_VW_HID_F == u16Hid) && g_stIn.bSwallowFUp) { return TRUE; }
  if ((!g_stIn.bClientInhibitWanted) || g_stIn.bFocusLost) { return FALSE; }
  if (af__im_try_filter_down(pCtrl, uKeycode, u16Hid, uState)) { return TRUE; }
  af__send_raw_key(u16Hid, DM_TRUE);
  return TRUE;
}

static void af__on_key_released(GtkEventControllerKey *pCtrl, guint uKeyval, guint uKeycode,
                                GdkModifierType uState, gpointer pvUser) {
  uint16 u16Hid = af_vw_lin_key_to_hid((uint32)uKeycode, (uint32)uKeyval);
  (void)uState; (void)pvUser;
  if (0u == u16Hid) { return; }
  af__update_mod_mask(u16Hid, DM_FALSE);
  if (AF_VW_HID_Q == u16Hid) {
    bool_t bWasQ = g_stIn.bSwallowQUp;
    g_stIn.bSwallowQUp = DM_FALSE;
    if (bWasQ) { return; }
  }
  if (AF_VW_HID_F == u16Hid) {
    bool_t bWasF = g_stIn.bSwallowFUp;
    g_stIn.bSwallowFUp = DM_FALSE;
    if (bWasF) { return; }
  }
  if ((uKeycode < 512u) && (0u != g_stIn.abImSwallowed[uKeycode])) {
    GdkEvent *pEv = (NULL != g_stIn.pImCtx) ? gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(pCtrl)) : NULL;
    g_stIn.abImSwallowed[uKeycode] = 0u;
    if (NULL != pEv) { (void)gtk_im_context_filter_keypress(g_stIn.pImCtx, pEv); }
    if ((AF_HID_KEY_LSHIFT == u16Hid) || (AF_HID_KEY_RSHIFT == u16Hid)) {
      uint8 u8Idx = (AF_HID_KEY_RSHIFT == u16Hid) ? 1u : 0u;
      if (g_stIn.abShiftMirrored[u8Idx]) { g_stIn.abShiftMirrored[u8Idx] = DM_FALSE; af__send_raw_key(u16Hid, DM_FALSE); }
    }
    return;
  }
  if ((!g_stIn.bClientInhibitWanted) || g_stIn.bFocusLost) { return; }
  af__send_raw_key(u16Hid, DM_FALSE);
}

static void af__norm_pt(dm_in double dX, dm_in double dY, dm_out float *pfNx, dm_out float *pfNy) {
  af_vw_lin_rect_f_st stRect;
  if (!af_vw_lin_gfx_get_content_rect(&stRect)) {
    stRect.fX = 0.0f; stRect.fY = 0.0f;
    stRect.fW = (NULL != g_stIn.pVideo) ? (float)gtk_widget_get_width(g_stIn.pVideo) : 0.0f;
    stRect.fH = (NULL != g_stIn.pVideo) ? (float)gtk_widget_get_height(g_stIn.pVideo) : 0.0f;
  }
  af_vw_lin_norm_content_pt(dX, dY, &stRect, pfNx, pfNy);
}

static void af__on_motion(GtkEventControllerMotion *pCtrl, double dX, double dY, gpointer pvUser) {
  af_cli_in_ev_st stEv;
  (void)pCtrl; (void)pvUser;
  memset(&stEv, 0, sizeof(stEv));
  stEv.u8Kind = AF_EV_MOUSE_ABS; stEv.u8Flags = AF_IN_FLAG_HAS_ABS;
  af__norm_pt(dX, dY, &stEv.fNx, &stEv.fNy);
  (void)af_client_push_input(&stEv);
}

static bool_t af__map_gdk_btn(dm_in guint uBtn, dm_out uint8 *pu8Out) {
  if (1u == uBtn) { *pu8Out = 0u; return DM_TRUE; }
  if (3u == uBtn) { *pu8Out = 1u; return DM_TRUE; }
  if (2u == uBtn) { *pu8Out = 2u; return DM_TRUE; }
  if (8u == uBtn) { *pu8Out = 3u; return DM_TRUE; }
  if (9u == uBtn) { *pu8Out = 4u; return DM_TRUE; }
  return DM_FALSE;
}

static void af__push_mouse_btn(dm_in guint uBtn, dm_in double dX, dm_in double dY, dm_in bool_t bDown) {
  af_cli_in_ev_st stEv;
  uint8 u8WireBtn = 0u;
  if (!af__map_gdk_btn(uBtn, &u8WireBtn)) { return; }
  if (bDown) { g_stIn.u8HeldBtnMask |= (uint8)(1u << u8WireBtn); }
  else { g_stIn.u8HeldBtnMask &= (uint8)(~(1u << u8WireBtn)); }
  memset(&stEv, 0, sizeof(stEv));
  stEv.u8Kind = AF_EV_MOUSE_BTN; stEv.u8Flags = AF_IN_FLAG_HAS_ABS;
  stEv.u8Btn = u8WireBtn; stEv.bDown = bDown;
  af__norm_pt(dX, dY, &stEv.fNx, &stEv.fNy);
  (void)af_client_push_input(&stEv);
}

static void af__release_held_btns(void) {
  uint8 u8Mask = g_stIn.u8HeldBtnMask;
  g_stIn.u8HeldBtnMask = 0u;
  for (uint8 u8B = 0u; u8B < 5u; u8B++) {
    if (0u != (u8Mask & (uint8)(1u << u8B))) {
      af_cli_in_ev_st stEv;
      memset(&stEv, 0, sizeof(stEv));
      stEv.u8Kind = AF_EV_MOUSE_BTN; stEv.u8Btn = u8B; stEv.bDown = DM_FALSE;
      (void)af_client_push_input(&stEv);
    }
  }
}

static void af__on_click_pressed(GtkGestureClick *pG, int iN, double dX, double dY, gpointer pvU) {
  (void)iN; (void)pvU;
  af__push_mouse_btn(gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(pG)), dX, dY, DM_TRUE);
}

static void af__on_click_released(GtkGestureClick *pG, int iN, double dX, double dY, gpointer pvU) {
  (void)iN; (void)pvU;
  af__push_mouse_btn(gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(pG)), dX, dY, DM_FALSE);
}

static void af__on_click_cancel(GtkGesture *pG, GdkEventSequence *pSeq, gpointer pvU) {
  (void)pG; (void)pSeq; (void)pvU;
  af__release_held_btns();
}

static void af__on_click_unpaired(GtkGestureClick *pG, double dX, double dY, guint uBtn,
                                  GdkEventSequence *pSeq, gpointer pvU) {
  (void)pG; (void)pSeq; (void)pvU;
  af__push_mouse_btn(uBtn, dX, dY, DM_FALSE);
}

static gboolean af__on_scroll(GtkEventControllerScroll *pCtrl, double dDx, double dDy, gpointer pvUser) {
  double dScale = 48.0;
  int32 i32Wx = 0, i32Wy = 0;
  (void)pvUser;
#if GTK_CHECK_VERSION(4, 8, 0)
  if (GDK_SCROLL_UNIT_SURFACE == gtk_event_controller_scroll_get_unit(pCtrl)) { dScale = 1.0; }
#else
  (void)pCtrl;
#endif
  g_stIn.dScrollRemX += -(dDx * dScale);
  g_stIn.dScrollRemY += -(dDy * dScale);
  i32Wx = (int32)g_stIn.dScrollRemX;
  i32Wy = (int32)g_stIn.dScrollRemY;
  g_stIn.dScrollRemX -= (double)i32Wx;
  g_stIn.dScrollRemY -= (double)i32Wy;
  if ((0 != i32Wx) || (0 != i32Wy)) {
    af_cli_in_ev_st stEv;
    memset(&stEv, 0, sizeof(stEv));
    stEv.i32WheelX = i32Wx; stEv.i32WheelY = i32Wy;
    (void)af_client_push_input(&stEv);
  }
  return TRUE;
}

static void af__on_active_notify(GObject *pObj, GParamSpec *pSpec, gpointer pvUser) {
  (void)pSpec; (void)pvUser;
  if (!gtk_window_is_active(GTK_WINDOW(pObj))) {
    af_cli_in_ev_st stEv;
    g_stIn.bFocusLost = DM_TRUE;
    af__sync_inhibit_on_main();
    if (NULL != g_stIn.pImCtx) { gtk_im_context_focus_out(g_stIn.pImCtx); gtk_im_context_reset(g_stIn.pImCtx); }
    g_stIn.bImeComposing = DM_FALSE;
    memset(g_stIn.abImSwallowed, 0, sizeof(g_stIn.abImSwallowed));
    memset(g_stIn.abShiftMirrored, 0, sizeof(g_stIn.abShiftMirrored));
    g_stIn.dScrollRemX = 0.0; g_stIn.dScrollRemY = 0.0;
    af__release_held_btns();
    memset(&stEv, 0, sizeof(stEv));
    stEv.u8Flags = AF_IN_FLAG_RELEASE_ALL;
    (void)af_client_push_input(&stEv);
    return;
  }
  g_stIn.bFocusLost = DM_FALSE;
  if (NULL != g_stIn.pImCtx) { gtk_im_context_focus_in(g_stIn.pImCtx); }
  af__sync_inhibit_on_main();
}

static void af__on_clip_png_done(GObject *pSrc, GAsyncResult *pRes, gpointer pvUser) {
  const char *pcMime = NULL;
  GInputStream *pSt = gdk_clipboard_read_finish(GDK_CLIPBOARD(pSrc), pRes, &pcMime, NULL);
  uint8 *pu8Buf = NULL;
  size_t uOff = 0u;
  (void)pvUser; (void)pcMime;
  if (NULL == pSt) { return; }
  pu8Buf = (uint8 *)dm_malloc_tag(AF_CLI_CLIP_PNG_MAX + 1u, AF_TAG_VIEWER_IN);
  if (NULL != pu8Buf) {
    while (uOff <= AF_CLI_CLIP_PNG_MAX) {
      gssize sN = g_input_stream_read(pSt, pu8Buf + uOff, (AF_CLI_CLIP_PNG_MAX + 1u) - uOff, NULL, NULL);
      if (sN <= 0) { break; }
      uOff += (size_t)sN;
    }
    if (uOff > 0u) { (void)af_client_push_clip_png(pu8Buf, (uint32)uOff); }
    dm_free_tag(pu8Buf);
  }
  (void)g_input_stream_close(pSt, NULL, NULL);
  g_object_unref(pSt);
}

static void af__on_clip_text_done(GObject *pSrc, GAsyncResult *pRes, gpointer pvUser) {
  gchar *pcText = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(pSrc), pRes, NULL);
  (void)pvUser;
  if (NULL == pcText) { return; }
  if ('\0' != pcText[0]) { (void)af_client_push_clip_text(pcText, (uint32)strlen(pcText)); }
  g_free(pcText);
}

#if GTK_CHECK_VERSION(4, 6, 0)
static void af__on_paste_tex_done(GObject *pSrc, GAsyncResult *pRes, gpointer pvUser) {
  GdkTexture *pTex = gdk_clipboard_read_texture_finish(GDK_CLIPBOARD(pSrc), pRes, NULL);
  GBytes *pPng = NULL;
  (void)pvUser;
  if (NULL == pTex) { return; }
  pPng = gdk_texture_save_to_png_bytes(pTex);
  g_object_unref(pTex);
  if (NULL != pPng) {
    gsize uLen = 0u;
    const void *pvData = g_bytes_get_data(pPng, &uLen);
    if ((NULL != pvData) && (uLen > 0u)) { (void)af_client_push_clip_png((const uint8 *)pvData, (uint32)uLen); }
    g_bytes_unref(pPng);
  }
}
#endif

static void af__on_clip_changed(GdkClipboard *pClip, gpointer pvUser) {
  const char *apcPng[2] = {"image/png", NULL};
  GdkContentFormats *pFmt = ((NULL != g_stIn.pWin) && (NULL != pClip)) ? gdk_clipboard_get_formats(pClip) : NULL;
  (void)pvUser;
  if (NULL == pFmt) { return; }
  if (gdk_content_formats_contain_mime_type(pFmt, "image/png")) {
    gdk_clipboard_read_async(pClip, apcPng, G_PRIORITY_DEFAULT, NULL, af__on_clip_png_done, NULL);
  }
}

static gboolean af__paste_local_idle(gpointer pvData) {
  const char *apcPng[2] = {"image/png", NULL};
  GdkDisplay *pDpy = gdk_display_get_default();
  GdkClipboard *pClip = (NULL != pDpy) ? gdk_display_get_clipboard(pDpy) : NULL;
  GdkContentFormats *pFmt = (NULL != pClip) ? gdk_clipboard_get_formats(pClip) : NULL;
  (void)pvData;
  if (NULL == pFmt) { return G_SOURCE_REMOVE; }
  if (gdk_content_formats_contain_mime_type(pFmt, "image/png")) {
    gdk_clipboard_read_async(pClip, apcPng, G_PRIORITY_DEFAULT, NULL, af__on_clip_png_done, NULL);
    return G_SOURCE_REMOVE;
  }
#if GTK_CHECK_VERSION(4, 6, 0)
  if (gdk_content_formats_contain_gtype(pFmt, GDK_TYPE_TEXTURE)) {
    gdk_clipboard_read_texture_async(pClip, NULL, af__on_paste_tex_done, NULL);
    return G_SOURCE_REMOVE;
  }
#endif
  if (gdk_content_formats_contain_mime_type(pFmt, "text/plain;charset=utf-8") ||
      gdk_content_formats_contain_mime_type(pFmt, "text/plain")) {
    gdk_clipboard_read_text_async(pClip, NULL, af__on_clip_text_done, NULL);
  }
  return G_SOURCE_REMOVE;
}

void af_vw_lin_input_request_paste_local(void) {
  if (af_vw_lin_ctx()->bGtkReady) { (void)g_idle_add(af__paste_local_idle, NULL); }
}

/* ---- 对外输入模块生命周期 ---- */

int af_vw_lin_input_init(void) { memset(&g_stIn, 0, sizeof(g_stIn)); return DM_SUCCESS; }

void af_vw_lin_input_fini(void) {
  af_vw_lin_input_detach_stream();
  af__wl_destroy_proxy(&g_stIn.pInhibitMgr);
  af__wl_destroy_proxy(&g_stIn.pPtrConstraints);
  if (NULL != g_stIn.pWlReg) { wl_registry_destroy(g_stIn.pWlReg); g_stIn.pWlReg = NULL; }
}

void af_vw_lin_input_attach_stream(dm_io GtkWindow *pWin, dm_io GtkWidget *pVideoWidget) {
  GtkEventController *pKey = NULL, *pMot = NULL, *pScr = NULL;
  GtkGesture *pClk = NULL;
  GdkDisplay *pDisp = NULL;
  af_vw_lin_input_detach_stream();
  g_stIn.pWin = pWin; g_stIn.pVideo = pVideoWidget; g_stIn.bDeniedNotified = DM_FALSE; g_stIn.bFocusLost = DM_FALSE;
  if ((NULL == pWin) || (NULL == pVideoWidget)) { return; }
  g_stIn.pImCtx = gtk_im_multicontext_new();
  if (NULL != g_stIn.pImCtx) {
    gtk_im_context_set_client_widget(g_stIn.pImCtx, pVideoWidget);
    gtk_im_context_set_use_preedit(g_stIn.pImCtx, TRUE);
    (void)g_signal_connect(g_stIn.pImCtx, "preedit-start", G_CALLBACK(af__on_im_preedit_start), NULL);
    (void)g_signal_connect(g_stIn.pImCtx, "preedit-end", G_CALLBACK(af__on_im_preedit_end), NULL);
    (void)g_signal_connect(g_stIn.pImCtx, "commit", G_CALLBACK(af__on_im_commit), NULL);
    gtk_im_context_focus_in(g_stIn.pImCtx);
  }
  pKey = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(pKey, GTK_PHASE_CAPTURE);
  (void)g_signal_connect(pKey, "key-pressed", G_CALLBACK(af__on_key_pressed), NULL);
  (void)g_signal_connect(pKey, "key-released", G_CALLBACK(af__on_key_released), NULL);
  gtk_widget_add_controller(GTK_WIDGET(pWin), pKey);
  pMot = gtk_event_controller_motion_new();
  (void)g_signal_connect(pMot, "motion", G_CALLBACK(af__on_motion), NULL);
  gtk_widget_add_controller(pVideoWidget, pMot);
  pClk = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(pClk), 0u);
  (void)g_signal_connect(pClk, "pressed", G_CALLBACK(af__on_click_pressed), NULL);
  (void)g_signal_connect(pClk, "released", G_CALLBACK(af__on_click_released), NULL);
  (void)g_signal_connect(pClk, "cancel", G_CALLBACK(af__on_click_cancel), NULL);
  (void)g_signal_connect(pClk, "unpaired-release", G_CALLBACK(af__on_click_unpaired), NULL);
  gtk_widget_add_controller(pVideoWidget, GTK_EVENT_CONTROLLER(pClk));
  pScr = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES);
  (void)g_signal_connect(pScr, "scroll", G_CALLBACK(af__on_scroll), NULL);
  gtk_widget_add_controller(pVideoWidget, pScr);
  g_stIn.uActiveSig = g_signal_connect(pWin, "notify::is-active", G_CALLBACK(af__on_active_notify), NULL);
  pDisp = gdk_display_get_default();
  if ((NULL != pDisp) && (NULL != (g_stIn.pClip = gdk_display_get_clipboard(pDisp)))) {
    g_stIn.uClipSig = g_signal_connect(g_stIn.pClip, "changed", G_CALLBACK(af__on_clip_changed), NULL);
  }
}

void af_vw_lin_input_detach_stream(void) {
  af__apply_inhibit_on_main(DM_FALSE);
  if (NULL != g_stIn.pImCtx) {
    gtk_im_context_focus_out(g_stIn.pImCtx);
    gtk_im_context_reset(g_stIn.pImCtx);
    gtk_im_context_set_client_widget(g_stIn.pImCtx, NULL);
    g_object_unref(g_stIn.pImCtx);
    g_stIn.pImCtx = NULL;
  }
  if ((NULL != g_stIn.pClip) && (0u != g_stIn.uClipSig)) {
    g_signal_handler_disconnect(g_stIn.pClip, g_stIn.uClipSig);
    g_stIn.uClipSig = 0u; g_stIn.pClip = NULL;
  }
  if ((NULL != g_stIn.pWin) && (0u != g_stIn.uActiveSig)) {
    g_signal_handler_disconnect(g_stIn.pWin, g_stIn.uActiveSig);
    g_stIn.uActiveSig = 0u;
  }
  g_stIn.pWin = NULL; g_stIn.pVideo = NULL; g_stIn.bFocusLost = DM_FALSE;
  g_stIn.bImeComposing = DM_FALSE; g_stIn.u8ModMask = 0u; g_stIn.u8HeldBtnMask = 0u;
  g_stIn.bSwallowQUp = DM_FALSE; g_stIn.bSwallowFUp = DM_FALSE; g_stIn.u64LastFsUs = 0ULL;
  g_stIn.dScrollRemX = 0.0; g_stIn.dScrollRemY = 0.0;
  memset(g_stIn.abImSwallowed, 0, sizeof(g_stIn.abImSwallowed));
  memset(g_stIn.abShiftMirrored, 0, sizeof(g_stIn.abShiftMirrored));
}

void af_vw_lin_input_set_inhibit(dm_in bool_t bEnable) {
  if (af_vw_lin_ctx()->bGtkReady) { (void)g_idle_add(af__inhibit_idle, (gpointer)(uintptr_t)(bEnable ? 1u : 0u)); }
}

void af_vw_plat_set_hotkey_inhibit(dm_in bool_t bEnable) { af_vw_lin_input_set_inhibit(bEnable); }
