/**
 ******************************************************************************
 * @file    af_lin_inject.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux libei 1.5.0 键鼠/滚轮/Unicode/Pencil 注入、全量 HID->evdev 映射与防卡键清理。
 ******************************************************************************
 */

#define DM_LOG_MOD "lin_inject"

#include "af_lin_int.h"
#include "af_direct_proto.h"

#include <libei.h>
#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define AF_LIN_MOD_SHIFT     0x00020000ULL
#define AF_LIN_MOD_CONTROL   0x00040000ULL
#define AF_LIN_MOD_ALTERNATE 0x00080000ULL
#define AF_LIN_MOD_COMMAND   0x00100000ULL
#define AF_LIN_EI_WAIT_MS    300u

static const int16 g_ai16HidToEvdev[256] = {
    [0x04] = KEY_A, [0x05] = KEY_B, [0x06] = KEY_C, [0x07] = KEY_D, [0x08] = KEY_E, [0x09] = KEY_F,
    [0x0A] = KEY_G, [0x0B] = KEY_H, [0x0C] = KEY_I, [0x0D] = KEY_J, [0x0E] = KEY_K, [0x0F] = KEY_L,
    [0x10] = KEY_M, [0x11] = KEY_N, [0x12] = KEY_O, [0x13] = KEY_P, [0x14] = KEY_Q, [0x15] = KEY_R,
    [0x16] = KEY_S, [0x17] = KEY_T, [0x18] = KEY_U, [0x19] = KEY_V, [0x1A] = KEY_W, [0x1B] = KEY_X,
    [0x1C] = KEY_Y, [0x1D] = KEY_Z, [0x1E] = KEY_1, [0x1F] = KEY_2, [0x20] = KEY_3, [0x21] = KEY_4,
    [0x22] = KEY_5, [0x23] = KEY_6, [0x24] = KEY_7, [0x25] = KEY_8, [0x26] = KEY_9, [0x27] = KEY_0,
    [0x28] = KEY_ENTER, [0x29] = KEY_ESC, [0x2A] = KEY_BACKSPACE, [0x2B] = KEY_TAB, [0x2C] = KEY_SPACE,
    [0x2D] = KEY_MINUS, [0x2E] = KEY_EQUAL, [0x2F] = KEY_LEFTBRACE, [0x30] = KEY_RIGHTBRACE,
    [0x31] = KEY_BACKSLASH, [0x32] = KEY_BACKSLASH, [0x33] = KEY_SEMICOLON, [0x34] = KEY_APOSTROPHE,
    [0x35] = KEY_GRAVE, [0x36] = KEY_COMMA, [0x37] = KEY_DOT, [0x38] = KEY_SLASH, [0x39] = KEY_CAPSLOCK,
    [0x3A] = KEY_F1, [0x3B] = KEY_F2, [0x3C] = KEY_F3, [0x3D] = KEY_F4, [0x3E] = KEY_F5, [0x3F] = KEY_F6,
    [0x40] = KEY_F7, [0x41] = KEY_F8, [0x42] = KEY_F9, [0x43] = KEY_F10, [0x44] = KEY_F11, [0x45] = KEY_F12,
    [0x46] = KEY_SYSRQ, [0x47] = KEY_SCROLLLOCK, [0x48] = KEY_PAUSE, [0x49] = KEY_INSERT, [0x4A] = KEY_HOME,
    [0x4B] = KEY_PAGEUP, [0x4C] = KEY_DELETE, [0x4D] = KEY_END, [0x4E] = KEY_PAGEDOWN, [0x4F] = KEY_RIGHT,
    [0x50] = KEY_LEFT, [0x51] = KEY_DOWN, [0x52] = KEY_UP, [0x53] = KEY_NUMLOCK, [0x54] = KEY_KPSLASH,
    [0x55] = KEY_KPASTERISK, [0x56] = KEY_KPMINUS, [0x57] = KEY_KPPLUS, [0x58] = KEY_KPENTER,
    [0x59] = KEY_KP1, [0x5A] = KEY_KP2, [0x5B] = KEY_KP3, [0x5C] = KEY_KP4, [0x5D] = KEY_KP5,
    [0x5E] = KEY_KP6, [0x5F] = KEY_KP7, [0x60] = KEY_KP8, [0x61] = KEY_KP9, [0x62] = KEY_KP0,
    [0x63] = KEY_KPDOT, [0x64] = KEY_102ND, [0x65] = KEY_COMPOSE, [0x66] = KEY_POWER, [0x67] = KEY_KPEQUAL,
    [0x68] = KEY_F13, [0x69] = KEY_F14, [0x6A] = KEY_F15, [0x6B] = KEY_F16, [0x6C] = KEY_F17, [0x6D] = KEY_F18,
    [0x6E] = KEY_F19, [0x6F] = KEY_F20, [0x70] = KEY_F21, [0x71] = KEY_F22, [0x72] = KEY_F23, [0x73] = KEY_F24,
    [0xE0] = KEY_LEFTCTRL, [0xE1] = KEY_LEFTSHIFT, [0xE2] = KEY_LEFTALT, [0xE3] = KEY_LEFTMETA,
    [0xE4] = KEY_RIGHTCTRL, [0xE5] = KEY_RIGHTSHIFT, [0xE6] = KEY_RIGHTALT, [0xE7] = KEY_RIGHTMETA,
};

typedef struct af__lin_inj_state
{
  pthread_mutex_t stEiLock;
  pthread_cond_t stReadyCond;
  struct ei *pstEi;
  struct ei_seat *pstSeat;
  struct ei_device *pstPtrAbs;
  struct ei_device *pstPtrRel;
  struct ei_device *pstBtn;
  struct ei_device *pstScroll;
  struct ei_device *pstKbd;
  struct ei_device *pstTouch;
  bool_t bPtrAbsResumed;
  bool_t bPtrRelResumed;
  bool_t bBtnResumed;
  bool_t bScrollResumed;
  bool_t bKbdResumed;
  bool_t bTouchResumed;
  uint32 u32EmulSeq;
  bool_t bPumpRunning;
  bool_t bPumpStop;
  pthread_t stPumpThread;
  int aiWakePipe[2];
  uint32 u32PwNodeId;
  bool_t bFallbackDbus;
  af_rect_f_st stBounds;
  bool_t bHasCursor;
  double dCursorX;
  double dCursorY;
  uint8 au8HeldKeys[256];
  uint8 u8HeldModMask;
  uint8 u8HeldBtnMask;
  bool_t bSessionActive;
} af__lin_inj_state_st;

typedef struct af__lin_inj_diag
{
  _Atomic uint64 u64MouseEv;
  _Atomic uint64 u64DragEv;
  _Atomic uint64 u64ScrollEv;
  _Atomic uint64 u64KeyEv;
  _Atomic uint64 u64InjectFail;
  _Atomic uint64 u64WarnNs;
  _Atomic uint64 u64L3UntilNs;
} af__lin_inj_diag_st;

static af__lin_inj_state_st g_stInj = {
    .stEiLock = PTHREAD_MUTEX_INITIALIZER,
    .stReadyCond = PTHREAD_COND_INITIALIZER,
    .aiWakePipe = {-1, -1},
};
static af__lin_inj_diag_st g_stInjDiag;

static void af__lin_inj_note_fail(dm_in const char *pcOp, dm_in bool_t bSessionActive)
{
  af_diag_inc(&g_stInjDiag.u64InjectFail);
  if (bSessionActive && af_diag_warn_allow(&g_stInjDiag.u64WarnNs, AF_DIAG_SLOW_WARN_WIN_NS))
  {
    DM_LOG_WARN("lin_inject %s dropped (no active backend, fail=%llu)", pcOp,
                (unsigned long long)af_diag_load(&g_stInjDiag.u64InjectFail));
  }
}

/* ============================ libei 设备管理与事件泵线程 ============================ */

static void af__lin_ei_clear_dev(dm_io struct ei_device **ppDev, dm_io bool_t *pbResumed,
                                 dm_in struct ei_device *pstTarget)
{
  if ((NULL != *ppDev) && ((NULL == pstTarget) || (*ppDev == pstTarget)))
  {
    ei_device_unref(*ppDev);
    *ppDev = NULL;
    *pbResumed = DM_FALSE;
  }
}

static void af__lin_ei_clear_all_devs(dm_in struct ei_device *pstTarget)
{
  af__lin_ei_clear_dev(&g_stInj.pstPtrAbs, &g_stInj.bPtrAbsResumed, pstTarget);
  af__lin_ei_clear_dev(&g_stInj.pstPtrRel, &g_stInj.bPtrRelResumed, pstTarget);
  af__lin_ei_clear_dev(&g_stInj.pstBtn, &g_stInj.bBtnResumed, pstTarget);
  af__lin_ei_clear_dev(&g_stInj.pstScroll, &g_stInj.bScrollResumed, pstTarget);
  af__lin_ei_clear_dev(&g_stInj.pstKbd, &g_stInj.bKbdResumed, pstTarget);
  af__lin_ei_clear_dev(&g_stInj.pstTouch, &g_stInj.bTouchResumed, pstTarget);
}

static void af__lin_ei_attach_dev(dm_in struct ei_device *pstDev)
{
  if (ei_device_has_capability(pstDev, EI_DEVICE_CAP_POINTER_ABSOLUTE) && (NULL == g_stInj.pstPtrAbs)) { g_stInj.pstPtrAbs = ei_device_ref(pstDev); }
  if (ei_device_has_capability(pstDev, EI_DEVICE_CAP_POINTER) && (NULL == g_stInj.pstPtrRel)) { g_stInj.pstPtrRel = ei_device_ref(pstDev); }
  if (ei_device_has_capability(pstDev, EI_DEVICE_CAP_BUTTON) && (NULL == g_stInj.pstBtn)) { g_stInj.pstBtn = ei_device_ref(pstDev); }
  if (ei_device_has_capability(pstDev, EI_DEVICE_CAP_SCROLL) && (NULL == g_stInj.pstScroll)) { g_stInj.pstScroll = ei_device_ref(pstDev); }
  if (ei_device_has_capability(pstDev, EI_DEVICE_CAP_KEYBOARD) && (NULL == g_stInj.pstKbd)) { g_stInj.pstKbd = ei_device_ref(pstDev); }
  if (ei_device_has_capability(pstDev, EI_DEVICE_CAP_TOUCH) && (NULL == g_stInj.pstTouch))
  {
    g_stInj.pstTouch = ei_device_ref(pstDev);
    ei_device_set_user_data(pstDev, &g_stInj.stEiLock);
  }
}

static void af__lin_ei_set_resumed(dm_in struct ei_device *pstDev, dm_in bool_t bResumed,
                                   dm_out struct ei_device **ppTouchBind,
                                   dm_out bool_t *pbTouchUnbind)
{
  if (bResumed) { ei_device_start_emulating(pstDev, ++g_stInj.u32EmulSeq); }
  if (pstDev == g_stInj.pstPtrAbs) { g_stInj.bPtrAbsResumed = bResumed; }
  if (pstDev == g_stInj.pstPtrRel) { g_stInj.bPtrRelResumed = bResumed; }
  if (pstDev == g_stInj.pstBtn) { g_stInj.bBtnResumed = bResumed; }
  if (pstDev == g_stInj.pstScroll) { g_stInj.bScrollResumed = bResumed; }
  if (pstDev == g_stInj.pstKbd) { g_stInj.bKbdResumed = bResumed; }
  if (pstDev == g_stInj.pstTouch)
  {
    g_stInj.bTouchResumed = bResumed;
    if (bResumed) { *ppTouchBind = ei_device_ref(pstDev); }
    else { *pbTouchUnbind = DM_TRUE; }
  }
  if (bResumed) { (void)pthread_cond_broadcast(&g_stInj.stReadyCond); }
}

static bool_t af__lin_ei_handle_ev(dm_in struct ei_event *pstEv,
                                   dm_out struct ei_device **ppTouchBind,
                                   dm_out bool_t *pbTouchUnbind)
{
  enum ei_event_type eType = ei_event_get_type(pstEv);

  if (EI_EVENT_SEAT_ADDED == eType)
  {
    struct ei_seat *pstSeat = ei_event_get_seat(pstEv);
    if (NULL == g_stInj.pstSeat) { g_stInj.pstSeat = ei_seat_ref(pstSeat); }
    ei_seat_bind_capabilities(pstSeat, EI_DEVICE_CAP_POINTER, EI_DEVICE_CAP_POINTER_ABSOLUTE,
                              EI_DEVICE_CAP_KEYBOARD, EI_DEVICE_CAP_TOUCH, EI_DEVICE_CAP_SCROLL,
                              EI_DEVICE_CAP_BUTTON, NULL);
    return DM_TRUE;
  }
  if (EI_EVENT_DEVICE_ADDED == eType) { af__lin_ei_attach_dev(ei_event_get_device(pstEv)); return DM_TRUE; }
  if ((EI_EVENT_DEVICE_RESUMED == eType) || (EI_EVENT_DEVICE_PAUSED == eType))
  {
    bool_t bRes = (EI_EVENT_DEVICE_RESUMED == eType) ? DM_TRUE : DM_FALSE;
    af__lin_ei_set_resumed(ei_event_get_device(pstEv), bRes, ppTouchBind, pbTouchUnbind);
    if (bRes)
    {
      DM_LOG_INFO("lin_inject libei resumed abs=%d rel=%d btn=%d scr=%d kbd=%d touch=%d",
                  (int)g_stInj.bPtrAbsResumed, (int)g_stInj.bPtrRelResumed,
                  (int)g_stInj.bBtnResumed, (int)g_stInj.bScrollResumed, (int)g_stInj.bKbdResumed,
                  (int)g_stInj.bTouchResumed);
    }
    else
    {
      DM_LOG_WARN("lin_inject libei paused abs=%d kbd=%d touch=%d", (int)g_stInj.bPtrAbsResumed,
                  (int)g_stInj.bKbdResumed, (int)g_stInj.bTouchResumed);
    }
    return DM_TRUE;
  }
  if (EI_EVENT_DEVICE_REMOVED == eType)
  {
    struct ei_device *pstDev = ei_event_get_device(pstEv);
    if (pstDev == g_stInj.pstTouch) { *pbTouchUnbind = DM_TRUE; }
    af__lin_ei_clear_all_devs(pstDev);
    DM_LOG_INFO("lin_inject libei device removed");
    return DM_TRUE;
  }
  if (EI_EVENT_DISCONNECT == eType)
  {
    DM_LOG_WARN("lin_inject libei disconnected");
    *pbTouchUnbind = DM_TRUE;
    return DM_FALSE;
  }
  return DM_TRUE;
}

static void *af__lin_ei_pump_thread(dm_io void *pvArg)
{
  (void)pvArg;
  for (;;)
  {
    struct pollfd astFds[2];
    int iEiFd = -1;
    int iWakeFd = -1;
    bool_t bStop = DM_FALSE;
    struct ei_device *pstTouchBind = NULL;
    bool_t bTouchUnbind = DM_FALSE;
    bool_t bAlive = DM_TRUE;
    af_rect_f_st stReg;

    (void)pthread_mutex_lock(&g_stInj.stEiLock);
    bStop = g_stInj.bPumpStop;
    iEiFd = (NULL != g_stInj.pstEi) ? ei_get_fd(g_stInj.pstEi) : -1;
    iWakeFd = g_stInj.aiWakePipe[0];
    (void)pthread_mutex_unlock(&g_stInj.stEiLock);
    if (bStop || (iEiFd < 0)) { break; }

    astFds[0] = (struct pollfd){iEiFd, POLLIN, 0};
    astFds[1] = (struct pollfd){iWakeFd, POLLIN, 0};
    if ((poll(astFds, (iWakeFd >= 0) ? 2u : 1u, 250) < 0) && (EINTR != errno)) { break; }
    if ((iWakeFd >= 0) && (0 != (astFds[1].revents & POLLIN))) { break; }
    if (0 == (astFds[0].revents & (POLLIN | POLLHUP | POLLERR))) { continue; }

    (void)pthread_mutex_lock(&g_stInj.stEiLock);
    if (NULL != g_stInj.pstEi)
    {
      struct ei_event *pstEv = NULL;
      ei_dispatch(g_stInj.pstEi);
      while (NULL != (pstEv = ei_get_event(g_stInj.pstEi)))
      {
        if (!af__lin_ei_handle_ev(pstEv, &pstTouchBind, &bTouchUnbind)) { bAlive = DM_FALSE; }
        ei_event_unref(pstEv);
      }
    }
    stReg = g_stInj.stBounds;
    (void)pthread_mutex_unlock(&g_stInj.stEiLock);

    if (bTouchUnbind) { af_lin_touch_unbind_device(); }
    if (NULL != pstTouchBind) { (void)af_lin_touch_bind_device(pstTouchBind, &stReg); ei_device_unref(pstTouchBind); }
    if (!bAlive) { break; }
  }
  return NULL;
}

int af_lin_inject_bind_eis(dm_in int iEisFd, dm_in uint32 u32PwNodeId, dm_in bool_t bFallbackDbus)
{
  int iDupFd = -1;
  struct ei *pstEi = NULL;
  struct timespec stTs;
  bool_t bAbsReady = DM_FALSE;
  bool_t bKbdReady = DM_FALSE;

  af_lin_inject_unbind_eis();
  (void)pthread_mutex_lock(&g_stInj.stEiLock);
  g_stInj.u32PwNodeId = u32PwNodeId;
  g_stInj.bFallbackDbus = bFallbackDbus;
  g_stInj.bSessionActive = ((iEisFd >= 0) || bFallbackDbus) ? DM_TRUE : DM_FALSE;
  (void)pthread_mutex_unlock(&g_stInj.stEiLock);
  if (iEisFd < 0)
  {
    if (bFallbackDbus) { DM_LOG_INFO("lin_inject bind dbus-fallback node=%u", (unsigned)u32PwNodeId); }
    return DM_SUCCESS;
  }

  iDupFd = fcntl(iEisFd, F_DUPFD_CLOEXEC, 0);
  if (iDupFd >= 0) { pstEi = ei_new_sender(NULL); }
  if (NULL != pstEi) { ei_configure_name(pstEi, "Afar Remote Input"); }
  if ((iDupFd < 0) || (NULL == pstEi) || (0 != ei_setup_backend_fd(pstEi, iDupFd)))
  {
    if (NULL != pstEi) { ei_unref(pstEi); }
    if (iDupFd >= 0) { (void)close(iDupFd); }
    af_diag_inc(&g_stInjDiag.u64InjectFail);
    DM_LOG_WARN("lin_inject ei sender setup failed dup=%d", iDupFd);
    return (iDupFd < 0) ? DM_IO : ((NULL == pstEi) ? DM_ALLOC : DM_FAILD);
  }

  (void)pthread_mutex_lock(&g_stInj.stEiLock);
  if (0 != pipe2(g_stInj.aiWakePipe, O_CLOEXEC)) { g_stInj.aiWakePipe[0] = -1; g_stInj.aiWakePipe[1] = -1; }
  g_stInj.pstEi = pstEi;
  g_stInj.bPumpStop = DM_FALSE;
  if (0 == pthread_create(&g_stInj.stPumpThread, NULL, af__lin_ei_pump_thread, NULL))
  {
    g_stInj.bPumpRunning = DM_TRUE;
    clock_gettime(CLOCK_REALTIME, &stTs);
    stTs.tv_nsec += (long)(AF_LIN_EI_WAIT_MS * 1000000L);
    stTs.tv_sec += stTs.tv_nsec / 1000000000L;
    stTs.tv_nsec %= 1000000000L;
    if ((!g_stInj.bPtrAbsResumed) && (!g_stInj.bKbdResumed))
    {
      (void)pthread_cond_timedwait(&g_stInj.stReadyCond, &g_stInj.stEiLock, &stTs);
    }
  }
  else
  {
    af_diag_inc(&g_stInjDiag.u64InjectFail);
    DM_LOG_WARN("lin_inject pump thread create failed");
  }
  bAbsReady = g_stInj.bPtrAbsResumed;
  bKbdReady = g_stInj.bKbdResumed;
  (void)pthread_mutex_unlock(&g_stInj.stEiLock);
  DM_LOG_INFO("lin_inject bind libei node=%u dbus_fb=%d abs=%d kbd=%d", (unsigned)u32PwNodeId,
              (int)bFallbackDbus, (int)bAbsReady, (int)bKbdReady);
  return DM_SUCCESS;
}

void af_lin_inject_unbind_eis(void)
{
  bool_t bJoin = DM_FALSE;
  bool_t bLogSummary = DM_FALSE;
  pthread_t stTh;
  int iWakeWr = -1;

  af_lin_inject_release_all();
  af_lin_touch_unbind_device();

  (void)pthread_mutex_lock(&g_stInj.stEiLock);
  g_stInj.bPumpStop = DM_TRUE;
  bJoin = g_stInj.bPumpRunning;
  stTh = g_stInj.stPumpThread;
  g_stInj.bPumpRunning = DM_FALSE;
  iWakeWr = g_stInj.aiWakePipe[1];
  bLogSummary = (g_stInj.bSessionActive || (NULL != g_stInj.pstEi) || g_stInj.bFallbackDbus)
                    ? DM_TRUE
                    : DM_FALSE;
  g_stInj.bSessionActive = DM_FALSE;
  (void)pthread_mutex_unlock(&g_stInj.stEiLock);

  if (iWakeWr >= 0) { char cB = 'q'; ssize_t sWr = write(iWakeWr, &cB, 1u); (void)sWr; }
  if (bJoin) { (void)pthread_join(stTh, NULL); }

  /* 泵线程完全退出后再清一次触控设备绑定，杜绝退出瞬间将即将销毁的 ei_device 绑回触控模块 */
  af_lin_touch_unbind_device();

  (void)pthread_mutex_lock(&g_stInj.stEiLock);
  af__lin_ei_clear_all_devs(NULL);
  if (NULL != g_stInj.pstSeat) { ei_seat_unref(g_stInj.pstSeat); g_stInj.pstSeat = NULL; }
  if (NULL != g_stInj.pstEi) { ei_disconnect(g_stInj.pstEi); ei_unref(g_stInj.pstEi); g_stInj.pstEi = NULL; }
  if (g_stInj.aiWakePipe[0] >= 0) { (void)close(g_stInj.aiWakePipe[0]); g_stInj.aiWakePipe[0] = -1; }
  if (g_stInj.aiWakePipe[1] >= 0) { (void)close(g_stInj.aiWakePipe[1]); g_stInj.aiWakePipe[1] = -1; }
  g_stInj.bFallbackDbus = DM_FALSE;
  g_stInj.u32PwNodeId = 0u;
  (void)pthread_mutex_unlock(&g_stInj.stEiLock);
  if (bLogSummary)
  {
    af_plat_input_diag_st stD;
    af_plat_input_diag_get(&stD);
    DM_LOG_INFO("lin_inject unbind summary: mouse=%llu drag=%llu scroll=%llu kbd=%llu touch=%llu "
                "fail=%llu",
                (unsigned long long)stD.u64MouseEv, (unsigned long long)stD.u64DragEv,
                (unsigned long long)stD.u64ScrollEv, (unsigned long long)stD.u64KeyEv,
                (unsigned long long)stD.u64TouchEv, (unsigned long long)stD.u64InjectFail);
  }
}

void af_lin_inject_set_region(dm_in const af_rect_f_st *pstBounds)
{
  struct ei_device *pstTouch = NULL;

  if (NULL == pstBounds) { return; }
  (void)pthread_mutex_lock(&g_stInj.stEiLock);
  g_stInj.stBounds = *pstBounds;
  if ((!g_stInj.bPumpStop) && g_stInj.bTouchResumed && (NULL != g_stInj.pstTouch))
  {
    pstTouch = ei_device_ref(g_stInj.pstTouch);
  }
  (void)pthread_mutex_unlock(&g_stInj.stEiLock);
  if (NULL != pstTouch) { (void)af_lin_touch_bind_device(pstTouch, pstBounds); ei_device_unref(pstTouch); }
}

/* ============================ 鼠标、滚轮、光标追踪与键盘注入 ============================ */

static void af__lin_map_to_ei(dm_in struct ei_device *pstDev, dm_in double dX, dm_in double dY,
                              dm_out double *pdOutX, dm_out double *pdOutY)
{
  struct ei_region *pstReg = NULL;

  *pdOutX = dX;
  *pdOutY = dY;
  if ((NULL == pstDev) || (NULL != ei_device_get_region_at(pstDev, dX, dY))) { return; }
  pstReg = ei_device_get_region(pstDev, 0u);
  if ((NULL != pstReg) && (g_stInj.stBounds.dW > 0.0) && (g_stInj.stBounds.dH > 0.0))
  {
    double dNx = (dX - g_stInj.stBounds.dX) / g_stInj.stBounds.dW;
    double dNy = (dY - g_stInj.stBounds.dY) / g_stInj.stBounds.dH;
    double dRw = (double)ei_region_get_width(pstReg);
    double dRh = (double)ei_region_get_height(pstReg);
    if (dNx < 0.0) { dNx = 0.0; }
    if (dNx > 1.0) { dNx = 1.0; }
    if (dNy < 0.0) { dNy = 0.0; }
    if (dNy > 1.0) { dNy = 1.0; }
    *pdOutX = (double)ei_region_get_x(pstReg) + (dNx * ((dRw > 1.0) ? (dRw - 1.0) : 0.0));
    *pdOutY = (double)ei_region_get_y(pstReg) + (dNy * ((dRh > 1.0) ? (dRh - 1.0) : 0.0));
  }
}

void af_plat_inject_mouse(dm_in const af_inject_mouse_st *pstEv)
{
  bool_t bUseDbus = DM_FALSE;
  bool_t bSent = DM_FALSE;
  bool_t bActive = DM_FALSE;
  uint32 u32NodeId = 0u;
  uint32 u32Btn = BTN_LEFT;
  double dEiX = 0.0;
  double dEiY = 0.0;

  if ((NULL == pstEv) || (pstEv->u8Kind > 3u)) { return; }
  af_diag_inc(&g_stInjDiag.u64MouseEv);
  if (3u == pstEv->u8Kind) { af_diag_inc(&g_stInjDiag.u64DragEv); }
  u32Btn = (1u == pstEv->u8Btn) ? BTN_RIGHT : ((2u == pstEv->u8Btn) ? BTN_MIDDLE : BTN_LEFT);
  (void)pthread_mutex_lock(&g_stInj.stEiLock);
  bActive = g_stInj.bSessionActive;
  if (isfinite(pstEv->dX) && isfinite(pstEv->dY))
  {
    g_stInj.bHasCursor = DM_TRUE;
    g_stInj.dCursorX = pstEv->dX;
    g_stInj.dCursorY = pstEv->dY;
  }
  if ((1u == pstEv->u8Kind) && (pstEv->u8Btn < 3u)) { g_stInj.u8HeldBtnMask |= (uint8)(1u << pstEv->u8Btn); }
  else if ((2u == pstEv->u8Kind) && (pstEv->u8Btn < 3u)) { g_stInj.u8HeldBtnMask &= (uint8)(~(1u << pstEv->u8Btn)); }

  if ((NULL != g_stInj.pstEi) && (g_stInj.bPtrAbsResumed || g_stInj.bPtrRelResumed))
  {
    uint64_t u64Now = ei_now(g_stInj.pstEi);
    if (g_stInj.bPtrAbsResumed && (NULL != g_stInj.pstPtrAbs))
    {
      af__lin_map_to_ei(g_stInj.pstPtrAbs, pstEv->dX, pstEv->dY, &dEiX, &dEiY);
      ei_device_pointer_motion_absolute(g_stInj.pstPtrAbs, dEiX, dEiY);
      ei_device_frame(g_stInj.pstPtrAbs, u64Now);
      bSent = DM_TRUE;
    }
    else if (g_stInj.bPtrRelResumed && (NULL != g_stInj.pstPtrRel) &&
             ((0 != pstEv->i32DeltaX) || (0 != pstEv->i32DeltaY)))
    {
      ei_device_pointer_motion(g_stInj.pstPtrRel, (double)pstEv->i32DeltaX, (double)pstEv->i32DeltaY);
      ei_device_frame(g_stInj.pstPtrRel, u64Now);
      bSent = DM_TRUE;
    }
    if (((1u == pstEv->u8Kind) || (2u == pstEv->u8Kind)) && g_stInj.bBtnResumed && (NULL != g_stInj.pstBtn))
    {
      ei_device_button_button(g_stInj.pstBtn, u32Btn, (1u == pstEv->u8Kind));
      ei_device_frame(g_stInj.pstBtn, u64Now);
      bSent = DM_TRUE;
    }
  }
  else if (g_stInj.bFallbackDbus) { bUseDbus = DM_TRUE; u32NodeId = g_stInj.u32PwNodeId; }
  (void)pthread_mutex_unlock(&g_stInj.stEiLock);

  if (bUseDbus)
  {
    int iRc = af_lin_portal_notify_pointer_abs(u32NodeId, pstEv->dX, pstEv->dY);
    if ((DM_SUCCESS == iRc) && ((1u == pstEv->u8Kind) || (2u == pstEv->u8Kind)))
    {
      iRc = af_lin_portal_notify_pointer_btn((int32)u32Btn, (1u == pstEv->u8Kind) ? 1u : 0u);
    }
    bSent = (DM_SUCCESS == iRc) ? DM_TRUE : DM_FALSE;
  }
  if (!bSent) { af__lin_inj_note_fail("mouse", bActive); }
  if (af_diag_l3_enabled(&g_stInjDiag.u64L3UntilNs) &&
      ((1u == pstEv->u8Kind) || (2u == pstEv->u8Kind)))
  {
    DM_LOG_INFO("lin_inject L3 mouse kind=%u btn=%u pt=(%.1f,%.1f) sent=%d", (unsigned)pstEv->u8Kind,
                (unsigned)pstEv->u8Btn, pstEv->dX, pstEv->dY, (int)bSent);
  }
}

void af_plat_inject_scroll(dm_in int32 i32Dx, dm_in int32 i32Dy, dm_in uint64 u64Flags)
{
  bool_t bUseDbus = DM_FALSE;
  bool_t bSent = DM_FALSE;
  bool_t bActive = DM_FALSE;

  (void)u64Flags;
  if ((0 == i32Dx) && (0 == i32Dy)) { return; }
  af_diag_inc(&g_stInjDiag.u64ScrollEv);
  (void)pthread_mutex_lock(&g_stInj.stEiLock);
  bActive = g_stInj.bSessionActive;
  if ((NULL != g_stInj.pstEi) && g_stInj.bScrollResumed && (NULL != g_stInj.pstScroll))
  {
    ei_device_scroll_delta(g_stInj.pstScroll, -(double)i32Dx, -(double)i32Dy);
    ei_device_frame(g_stInj.pstScroll, ei_now(g_stInj.pstEi));
    bSent = DM_TRUE;
  }
  else if (g_stInj.bFallbackDbus) { bUseDbus = DM_TRUE; }
  (void)pthread_mutex_unlock(&g_stInj.stEiLock);
  if (bUseDbus)
  {
    bSent = (DM_SUCCESS == af_lin_portal_notify_pointer_axis(-(double)i32Dx, -(double)i32Dy))
                ? DM_TRUE
                : DM_FALSE;
  }
  if (!bSent) { af__lin_inj_note_fail("scroll", bActive); }
}

bool_t af_plat_cursor_pos(dm_out double *pdX, dm_out double *pdY)
{
  bool_t bOk = DM_FALSE;

  if ((NULL == pdX) || (NULL == pdY)) { return DM_FALSE; }
  (void)pthread_mutex_lock(&g_stInj.stEiLock);
  bOk = g_stInj.bHasCursor;
  *pdX = g_stInj.dCursorX;
  *pdY = g_stInj.dCursorY;
  (void)pthread_mutex_unlock(&g_stInj.stEiLock);
  return bOk;
}

int af_plat_hid_to_vk(dm_in uint16 u16HidUsage)
{
  return ((u16HidUsage < 256u) && (g_ai16HidToEvdev[u16HidUsage] > 0)) ? (int)g_ai16HidToEvdev[u16HidUsage] : -1;
}

static uint64 af__lin_mod_flag(dm_in uint8 u8Grp)
{
  static const uint64 k_au64Flags[4] = {AF_LIN_MOD_CONTROL, AF_LIN_MOD_SHIFT, AF_LIN_MOD_ALTERNATE,
                                        AF_LIN_MOD_COMMAND};
  return k_au64Flags[u8Grp & 3u];
}

static void af__lin_send_key(dm_in int iEvKey, dm_in bool_t bDown)
{
  bool_t bUseDbus = DM_FALSE;
  bool_t bSent = DM_FALSE;
  bool_t bActive = DM_FALSE;

  if (iEvKey <= 0) { return; }
  af_diag_inc(&g_stInjDiag.u64KeyEv);
  (void)pthread_mutex_lock(&g_stInj.stEiLock);
  bActive = g_stInj.bSessionActive;
  if ((NULL != g_stInj.pstEi) && g_stInj.bKbdResumed && (NULL != g_stInj.pstKbd))
  {
    ei_device_keyboard_key(g_stInj.pstKbd, (uint32_t)iEvKey, bDown ? true : false);
    ei_device_frame(g_stInj.pstKbd, ei_now(g_stInj.pstEi));
    bSent = DM_TRUE;
  }
  else if (g_stInj.bFallbackDbus) { bUseDbus = DM_TRUE; }
  (void)pthread_mutex_unlock(&g_stInj.stEiLock);
  if (bUseDbus)
  {
    bSent = (DM_SUCCESS == af_lin_portal_notify_keycode((int32)iEvKey, bDown ? 1u : 0u)) ? DM_TRUE
                                                                                          : DM_FALSE;
  }
  if (!bSent) { af__lin_inj_note_fail("key", bActive); }
}

void af_plat_inject_key(dm_in uint16 u16HidUsage, dm_in bool_t bDown, dm_io uint64 *pu64Flags)
{
  int iEvKey = af_plat_hid_to_vk(u16HidUsage);

  if (iEvKey < 0) { return; }
  if ((u16HidUsage >= AF_HID_KEY_LCTRL) && (u16HidUsage <= AF_HID_KEY_RGUI))
  {
    uint8 u8Idx = (uint8)(u16HidUsage - AF_HID_KEY_LCTRL);
    uint8 u8Grp = (uint8)(u8Idx & 3u);
    uint64 u64Flag = af__lin_mod_flag(u8Grp);
    int aiRel[2] = {0, 0};
    uint32 u32Cnt = 0u;
    uint32 i = 0u;

    (void)pthread_mutex_lock(&g_stInj.stEiLock);
    if (bDown)
    {
      g_stInj.u8HeldModMask |= (uint8)(1u << u8Idx);
      g_stInj.au8HeldKeys[u16HidUsage] = 1u;
      (void)pthread_mutex_unlock(&g_stInj.stEiLock);
      if (NULL != pu64Flags) { *pu64Flags |= u64Flag; }
      af__lin_send_key(iEvKey, DM_TRUE);
      return;
    }
    for (i = 0u; i < 2u; i++)
    {
      uint8 u8Bit = (uint8)(1u << (u8Grp + (i * 4u)));
      uint16 u16Code = (uint16)((0u == i ? AF_HID_KEY_LCTRL : AF_HID_KEY_RCTRL) + u8Grp);
      if (0u != (g_stInj.u8HeldModMask & u8Bit))
      {
        g_stInj.u8HeldModMask &= (uint8)(~u8Bit);
        g_stInj.au8HeldKeys[u16Code] = 0u;
        aiRel[u32Cnt++] = af_plat_hid_to_vk(u16Code);
      }
    }
    if (0u == u32Cnt) { aiRel[u32Cnt++] = iEvKey; }
    (void)pthread_mutex_unlock(&g_stInj.stEiLock);
    if (NULL != pu64Flags) { *pu64Flags &= (~u64Flag); }
    for (i = 0u; i < u32Cnt; i++) { af__lin_send_key(aiRel[i], DM_FALSE); }
    return;
  }
  (void)pthread_mutex_lock(&g_stInj.stEiLock);
  g_stInj.au8HeldKeys[u16HidUsage] = bDown ? 1u : 0u;
  (void)pthread_mutex_unlock(&g_stInj.stEiLock);
  af__lin_send_key(iEvKey, bDown);
}

void af_plat_inject_flags(dm_in uint64 u64Flags)
{
  int aiRel[8];
  uint32 u32Cnt = 0u;
  uint8 u8Idx = 0u;
  uint32 i = 0u;

  (void)pthread_mutex_lock(&g_stInj.stEiLock);
  for (u8Idx = 0u; u8Idx < 8u; u8Idx++)
  {
    uint8 u8Bit = (uint8)(1u << u8Idx);
    if ((0u != (g_stInj.u8HeldModMask & u8Bit)) && (0u == (u64Flags & af__lin_mod_flag((uint8)(u8Idx & 3u)))))
    {
      g_stInj.u8HeldModMask &= (uint8)(~u8Bit);
      g_stInj.au8HeldKeys[AF_HID_KEY_LCTRL + u8Idx] = 0u;
      aiRel[u32Cnt++] = af_plat_hid_to_vk((uint16)(AF_HID_KEY_LCTRL + u8Idx));
    }
  }
  (void)pthread_mutex_unlock(&g_stInj.stEiLock);
  for (i = 0u; i < u32Cnt; i++) { af__lin_send_key(aiRel[i], DM_FALSE); }
}

void af_lin_inject_release_all(void)
{
  int aiKeys[256];
  uint32 u32KeyCnt = 0u;
  uint8 u8Btns = 0u;
  uint32 i = 0u;

  (void)pthread_mutex_lock(&g_stInj.stEiLock);
  for (i = 0u; i < 256u; i++)
  {
    if (0u != g_stInj.au8HeldKeys[i])
    {
      g_stInj.au8HeldKeys[i] = 0u;
      if (g_ai16HidToEvdev[i] > 0) { aiKeys[u32KeyCnt++] = (int)g_ai16HidToEvdev[i]; }
    }
  }
  g_stInj.u8HeldModMask = 0u;
  u8Btns = g_stInj.u8HeldBtnMask;
  g_stInj.u8HeldBtnMask = 0u;
  (void)pthread_mutex_unlock(&g_stInj.stEiLock);

  for (i = 0u; i < u32KeyCnt; i++) { af__lin_send_key(aiKeys[i], DM_FALSE); }
  for (i = 0u; i < 3u; i++)
  {
    if (0u != (u8Btns & (uint8)(1u << i)))
    {
      af_inject_mouse_st stUp = {0.0, 0.0, 0, 0, 2u, (uint8)i, 0u};
      af_plat_inject_mouse(&stUp);
    }
  }
  af_lin_touch_release_all();
}

/* ============================ Unicode 与 Apple Pencil 映射 ============================ */

static void af__lin_tap_key(dm_in int iEvKey, dm_in bool_t bShift)
{
  if (bShift) { af__lin_send_key(KEY_LEFTSHIFT, DM_TRUE); }
  af__lin_send_key(iEvKey, DM_TRUE);
  af__lin_send_key(iEvKey, DM_FALSE);
  if (bShift) { af__lin_send_key(KEY_LEFTSHIFT, DM_FALSE); }
}

static bool_t af__lin_ascii_to_evdev(dm_in uint32 u32Cp, dm_out int *piKey, dm_out bool_t *pbShift)
{
  static const char k_acUn[] = "1234567890-=[]\\;',./`";
  static const char k_acSh[] = "!@#$%^&*()_+{}|:\"<>?~";
  static const int k_aiSym[] = {KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9,
                                KEY_0, KEY_MINUS, KEY_EQUAL, KEY_LEFTBRACE, KEY_RIGHTBRACE,
                                KEY_BACKSLASH, KEY_SEMICOLON, KEY_APOSTROPHE, KEY_COMMA, KEY_DOT,
                                KEY_SLASH, KEY_GRAVE};
  const char *pcP = NULL;

  *pbShift = DM_FALSE;
  if ((u32Cp >= 'a') && (u32Cp <= 'z')) { *piKey = af_plat_hid_to_vk((uint16)(0x04u + (u32Cp - 'a'))); return DM_TRUE; }
  if ((u32Cp >= 'A') && (u32Cp <= 'Z')) { *piKey = af_plat_hid_to_vk((uint16)(0x04u + (u32Cp - 'A'))); *pbShift = DM_TRUE; return DM_TRUE; }
  if (' ' == u32Cp) { *piKey = KEY_SPACE; return DM_TRUE; }
  if ('\n' == u32Cp) { *piKey = KEY_ENTER; return DM_TRUE; }
  if ('\t' == u32Cp) { *piKey = KEY_TAB; return DM_TRUE; }
  pcP = strchr(k_acUn, (int)u32Cp);
  if (NULL != pcP) { *piKey = k_aiSym[pcP - k_acUn]; return DM_TRUE; }
  pcP = strchr(k_acSh, (int)u32Cp);
  if (NULL != pcP) { *piKey = k_aiSym[pcP - k_acSh]; *pbShift = DM_TRUE; return DM_TRUE; }
  return DM_FALSE;
}

static void af__lin_inject_cp_u(dm_in uint32 u32Cp)
{
  char acHex[16];
  size_t i = 0u;

  snprintf(acHex, sizeof(acHex), "%x", (unsigned)u32Cp);
  af__lin_send_key(KEY_LEFTCTRL, DM_TRUE);
  af__lin_send_key(KEY_LEFTSHIFT, DM_TRUE);
  af__lin_tap_key(KEY_U, DM_FALSE);
  af__lin_send_key(KEY_LEFTSHIFT, DM_FALSE);
  af__lin_send_key(KEY_LEFTCTRL, DM_FALSE);
  for (i = 0u; '\0' != acHex[i]; i++)
  {
    int iK = 0;
    bool_t bS = DM_FALSE;
    if (af__lin_ascii_to_evdev((uint32)(uint8)acHex[i], &iK, &bS)) { af__lin_tap_key(iK, DM_FALSE); }
  }
  af__lin_tap_key(KEY_ENTER, DM_FALSE);
}

void af_plat_inject_unicode(dm_in const uint16 *pu16Units, dm_in size_t uCount)
{
  size_t i = 0u;

  if ((NULL == pu16Units) || (0u == uCount)) { return; }
  while (i < uCount)
  {
    uint32 u32Cp = pu16Units[i++];
    int iKey = 0;
    bool_t bShift = DM_FALSE;

    if ((u32Cp >= 0xD800u) && (u32Cp <= 0xDBFFu) && (i < uCount) &&
        (pu16Units[i] >= 0xDC00u) && (pu16Units[i] <= 0xDFFFu))
    {
      u32Cp = 0x10000u + (((u32Cp - 0xD800u) << 10) | ((uint32)pu16Units[i++] - 0xDC00u));
    }
    if ((u32Cp < 128u) && af__lin_ascii_to_evdev(u32Cp, &iKey, &bShift))
    {
      af__lin_tap_key(iKey, bShift);
      continue;
    }
    {
      xkb_keysym_t uSym = xkb_utf32_to_keysym(u32Cp);
      if ((XKB_KEY_NoSymbol != uSym) && (DM_SUCCESS == af_lin_portal_notify_keysym((int32)uSym, 1u)))
      {
        af_diag_inc(&g_stInjDiag.u64KeyEv);
        (void)af_lin_portal_notify_keysym((int32)uSym, 0u);
        continue;
      }
    }
    af__lin_inject_cp_u(u32Cp);
  }
}

void af_plat_input_diag_get(dm_out af_plat_input_diag_st *pstOut)
{
  uint64 u64TouchEv = 0ULL;
  uint64 u64TouchFail = 0ULL;

  if (NULL == pstOut) { return; }
  memset(pstOut, 0, sizeof(*pstOut));
  af_lin_touch_diag_get(&u64TouchEv, &u64TouchFail);
  pstOut->u64MouseEv = af_diag_load(&g_stInjDiag.u64MouseEv);
  pstOut->u64DragEv = af_diag_load(&g_stInjDiag.u64DragEv);
  pstOut->u64ScrollEv = af_diag_load(&g_stInjDiag.u64ScrollEv);
  pstOut->u64KeyEv = af_diag_load(&g_stInjDiag.u64KeyEv);
  pstOut->u64TouchEv = u64TouchEv;
  pstOut->u64InjectFail = af_diag_load(&g_stInjDiag.u64InjectFail) + u64TouchFail;
  pstOut->bTraceActive = af_diag_l3_enabled(&g_stInjDiag.u64L3UntilNs);
}

int af_plat_trace_set(dm_in const char *pcTarget, dm_in uint32 u32Sec)
{
  uint32 u32Eff = (u32Sec > AF_DIAG_L3_MAX_SEC) ? AF_DIAG_L3_MAX_SEC : u32Sec;

  if ((NULL == pcTarget) || (0 == strcmp(pcTarget, "off")))
  {
    u32Eff = 0u;
  }
  else if ((0 != strcmp(pcTarget, "all")) && (0 != strcmp(pcTarget, "input")) &&
           (0 != strcmp(pcTarget, "lin_inject")))
  {
    return DM_INVALID;
  }
  af_diag_l3_arm(&g_stInjDiag.u64L3UntilNs, u32Eff);
  DM_LOG_INFO("lin_inject trace %s (%us)", (0u == u32Eff) ? "disabled" : "armed", (unsigned)u32Eff);
  return DM_SUCCESS;
}
