/**
 ******************************************************************************
 * @file    af_lin_touch.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux libei 原生 10 指多点触控与无触控设备时的 af_mac_touch_fsm 无缝降级实现。
 ******************************************************************************
 */

#define DM_LOG_MOD "lin_touch"

#include "af_lin_int.h"
#include "af_direct_proto.h"
#include <dm/diag.h>
#include "plat/af_mac_touch_fsm.h"

#include <libei.h>

#include <math.h>
#include <string.h>

#define AF_LIN_TOUCH_RELEASE_ALL_ID 0xFFu

typedef struct af__lin_touch_slot
{
  bool_t bActive;
  struct ei_touch *pstTouch;
  double dX;
  double dY;
} af__lin_touch_slot_st;

typedef struct af__lin_touch_ctx
{
  pthread_mutex_t stLock;
  struct ei_device *pstDev;
  af_rect_f_st stRegion;
  af__lin_touch_slot_st astSlots[AF_DP_TOUCH_MAX_CONTACTS];
  af_mac_touch_fsm_st stFsm;
  bool_t bFsmReady;
  bool_t bSessionUsed;
} af__lin_touch_ctx_st;

typedef struct af__lin_touch_diag
{
  dm_diag_u64_st u64TouchEv;
  dm_diag_u64_st u64NativeEv;
  dm_diag_u64_st u64FsmEv;
  dm_diag_u64_st u64TouchFail;
  dm_diag_u64_st u64WarnNs;
} af__lin_touch_diag_st;

static af__lin_touch_ctx_st g_stTouch = {
    .stLock = PTHREAD_MUTEX_INITIALIZER,
};
static af__lin_touch_diag_st g_stTouchDiag;

/* ============================ 无触控能力时 af_mac_touch_fsm 降级回调 ============================ */

static void af__lin_fsm_left_click(dm_in double dX, dm_in double dY, dm_in int32 i32Clicks,
                                   dm_io void *pvUser)
{
  int32 i = 0;

  (void)pvUser;
  if (i32Clicks < 1) { i32Clicks = 1; }
  for (i = 0; i < i32Clicks; i++)
  {
    af_inject_mouse_st stM = {dX, dY, 0, 0, 1u, 0u, 0u};
    af_plat_inject_mouse(&stM);
    stM.u8Kind = 2u;
    af_plat_inject_mouse(&stM);
  }
}

static void af__lin_fsm_left_down(dm_in double dX, dm_in double dY, dm_in bool_t bResizeEdge,
                                  dm_in int32 i32ClickState, dm_io void *pvUser)
{
  af_inject_mouse_st stM = {dX, dY, 0, 0, 1u, 0u, 0u};

  (void)bResizeEdge;
  (void)i32ClickState;
  (void)pvUser;
  af_plat_inject_mouse(&stM);
}

static void af__lin_fsm_left_drag(dm_in double dX, dm_in double dY, dm_io void *pvUser)
{
  af_inject_mouse_st stM = {dX, dY, 0, 0, 3u, 0u, 0u};

  (void)pvUser;
  af_plat_inject_mouse(&stM);
}

static void af__lin_fsm_left_up(dm_in double dX, dm_in double dY, dm_io void *pvUser)
{
  af_inject_mouse_st stM = {dX, dY, 0, 0, 2u, 0u, 0u};

  (void)pvUser;
  af_plat_inject_mouse(&stM);
}

static void af__lin_fsm_right_click(dm_in double dX, dm_in double dY, dm_io void *pvUser)
{
  af_inject_mouse_st stM = {dX, dY, 0, 0, 1u, 1u, 0u};

  (void)pvUser;
  af_plat_inject_mouse(&stM);
  stM.u8Kind = 2u;
  af_plat_inject_mouse(&stM);
}

static void af__lin_fsm_scroll(dm_in const af_mac_touch_scroll_st *pstScroll, dm_io void *pvUser)
{
  (void)pvUser;
  if (NULL == pstScroll) { return; }
  if (AF_MAC_SCROLL_CHANGED == pstScroll->ePhase)
  {
    af_plat_inject_scroll((int32)llround(pstScroll->dDx), (int32)llround(pstScroll->dDy), 0u);
  }
}

static void af__lin_fsm_zoom(dm_in double dX, dm_in double dY, dm_in int32 i32Steps,
                             dm_io void *pvUser)
{
  uint64 u64Flags = 0u;
  af_inject_mouse_st stMv = {dX, dY, 0, 0, 0u, 0u, 0u};

  (void)pvUser;
  if (0 == i32Steps) { return; }
  af_plat_inject_mouse(&stMv);
  af_plat_inject_key(AF_HID_KEY_LCTRL, DM_TRUE, &u64Flags);
  af_plat_inject_scroll(0, i32Steps * 24, u64Flags);
  af_plat_inject_key(AF_HID_KEY_LCTRL, DM_FALSE, &u64Flags);
}

static void af__lin_fsm_ensure_locked(void)
{
  af_mac_touch_emit_st stEmit;

  if (g_stTouch.bFsmReady) { return; }
  memset(&stEmit, 0, sizeof(stEmit));
  stEmit.pfLeftClick = af__lin_fsm_left_click;
  stEmit.pfLeftDown = af__lin_fsm_left_down;
  stEmit.pfLeftDrag = af__lin_fsm_left_drag;
  stEmit.pfLeftUp = af__lin_fsm_left_up;
  stEmit.pfRightClick = af__lin_fsm_right_click;
  stEmit.pfScroll = af__lin_fsm_scroll;
  stEmit.pfZoom = af__lin_fsm_zoom;
  af_mac_touch_fsm_init(&g_stTouch.stFsm, &stEmit);
  g_stTouch.bFsmReady = DM_TRUE;
}

/* ============================ libei 原生触控坐标映射与锁保护 ============================ */

static void af__lin_touch_map_coord_locked(dm_in double dX, dm_in double dY, dm_out double *pdOutX,
                                           dm_out double *pdOutY)
{
  struct ei_region *pstReg = NULL;

  *pdOutX = dX;
  *pdOutY = dY;
  if (NULL == g_stTouch.pstDev) { return; }
  if (NULL != ei_device_get_region_at(g_stTouch.pstDev, dX, dY)) { return; }
  pstReg = ei_device_get_region(g_stTouch.pstDev, 0u);
  if ((NULL != pstReg) && (g_stTouch.stRegion.dW > 0.0) && (g_stTouch.stRegion.dH > 0.0))
  {
    double dRx = (double)ei_region_get_x(pstReg);
    double dRy = (double)ei_region_get_y(pstReg);
    double dRw = (double)ei_region_get_width(pstReg);
    double dRh = (double)ei_region_get_height(pstReg);
    double dNx = (dX - g_stTouch.stRegion.dX) / g_stTouch.stRegion.dW;
    double dNy = (dY - g_stTouch.stRegion.dY) / g_stTouch.stRegion.dH;
    if (dNx < 0.0) { dNx = 0.0; }
    if (dNx > 1.0) { dNx = 1.0; }
    if (dNy < 0.0) { dNy = 0.0; }
    if (dNy > 1.0) { dNy = 1.0; }
    *pdOutX = dRx + (dNx * ((dRw > 1.0) ? (dRw - 1.0) : 0.0));
    *pdOutY = dRy + (dNy * ((dRh > 1.0) ? (dRh - 1.0) : 0.0));
  }
}

static void af__lin_touch_release_native_locked(dm_in bool_t bCancel)
{
  pthread_mutex_t *pstEiMtx = NULL;
  bool_t bSent = DM_FALSE;
  uint32 i = 0u;

  if (NULL != g_stTouch.pstDev)
  {
    pstEiMtx = (pthread_mutex_t *)ei_device_get_user_data(g_stTouch.pstDev);
    if (NULL != pstEiMtx) { (void)pthread_mutex_lock(pstEiMtx); }
  }
  for (i = 0u; i < AF_DP_TOUCH_MAX_CONTACTS; i++)
  {
    if (NULL != g_stTouch.astSlots[i].pstTouch)
    {
      if (bCancel) { ei_touch_cancel(g_stTouch.astSlots[i].pstTouch); }
      else { ei_touch_up(g_stTouch.astSlots[i].pstTouch); }
      ei_touch_unref(g_stTouch.astSlots[i].pstTouch);
      g_stTouch.astSlots[i].pstTouch = NULL;
      bSent = DM_TRUE;
    }
    g_stTouch.astSlots[i].bActive = DM_FALSE;
  }
  if (bSent && (NULL != g_stTouch.pstDev))
  {
    struct ei *pstEi = ei_device_get_context(g_stTouch.pstDev);
    ei_device_frame(g_stTouch.pstDev, (NULL != pstEi) ? ei_now(pstEi) : (dm_hrtime() / 1000ULL));
  }
  if (NULL != pstEiMtx) { (void)pthread_mutex_unlock(pstEiMtx); }
}

static void af__lin_touch_step_native_locked(dm_in const af_inject_touch_st *pstEv)
{
  af__lin_touch_slot_st *pstSlot = &g_stTouch.astSlots[pstEv->u8ContactId];
  pthread_mutex_t *pstEiMtx = (pthread_mutex_t *)ei_device_get_user_data(g_stTouch.pstDev);
  struct ei *pstEi = NULL;
  double dEiX = 0.0;
  double dEiY = 0.0;
  bool_t bEmit = DM_FALSE;

  if (NULL != pstEiMtx) { (void)pthread_mutex_lock(pstEiMtx); }
  pstEi = ei_device_get_context(g_stTouch.pstDev);
  af__lin_touch_map_coord_locked(pstEv->dX, pstEv->dY, &dEiX, &dEiY);

  if (AF_TOUCH_DOWN == pstEv->u8Phase)
  {
    if (!pstSlot->bActive)
    {
      pstSlot->pstTouch = ei_device_touch_new(g_stTouch.pstDev);
      if (NULL != pstSlot->pstTouch)
      {
        ei_touch_down(pstSlot->pstTouch, dEiX, dEiY);
        pstSlot->bActive = DM_TRUE;
        bEmit = DM_TRUE;
      }
      else
      {
        dm_diag_inc(&g_stTouchDiag.u64TouchFail);
        if (dm_diag_warn_allow(&g_stTouchDiag.u64WarnNs, DM_DIAG_WARN_WIN_NS))
        {
          DM_LOG_WARN("lin_touch ei_device_touch_new failed id=%u (fail=%llu)",
                      (unsigned)pstEv->u8ContactId,
                      (unsigned long long)dm_diag_load(&g_stTouchDiag.u64TouchFail));
        }
      }
    }
    else if (NULL != pstSlot->pstTouch)
    {
      ei_touch_motion(pstSlot->pstTouch, dEiX, dEiY);
      bEmit = DM_TRUE;
    }
  }
  else if ((AF_TOUCH_MOVE == pstEv->u8Phase) && pstSlot->bActive && (NULL != pstSlot->pstTouch))
  {
    ei_touch_motion(pstSlot->pstTouch, dEiX, dEiY);
    bEmit = DM_TRUE;
  }
  else if (((AF_TOUCH_UP == pstEv->u8Phase) || (AF_TOUCH_CANCEL == pstEv->u8Phase)) &&
           pstSlot->bActive)
  {
    if (NULL != pstSlot->pstTouch)
    {
      if (AF_TOUCH_CANCEL == pstEv->u8Phase) { ei_touch_cancel(pstSlot->pstTouch); }
      else { ei_touch_up(pstSlot->pstTouch); }
      ei_touch_unref(pstSlot->pstTouch);
      pstSlot->pstTouch = NULL;
      bEmit = DM_TRUE;
    }
    pstSlot->bActive = DM_FALSE;
  }
  pstSlot->dX = dEiX;
  pstSlot->dY = dEiY;
  if (bEmit)
  {
    ei_device_frame(g_stTouch.pstDev, (NULL != pstEi) ? ei_now(pstEi) : (dm_hrtime() / 1000ULL));
  }
  if (NULL != pstEiMtx) { (void)pthread_mutex_unlock(pstEiMtx); }
}

/* ============================ 公开与内部协作触控契约 ============================ */

bool_t af_plat_has_native_touch(void)
{
  return DM_TRUE;
}

void af_plat_inject_touch(dm_in const af_inject_touch_st *pstEv)
{
  if (NULL == pstEv) { return; }
  (void)pthread_mutex_lock(&g_stTouch.stLock);
  if ((AF_LIN_TOUCH_RELEASE_ALL_ID == pstEv->u8ContactId) && (AF_TOUCH_CANCEL == pstEv->u8Phase))
  {
    af__lin_touch_release_native_locked(DM_TRUE);
    if (g_stTouch.bFsmReady)
    {
      af_mac_touch_ev_st stAll = {0};
      stAll.u8ContactId = AF_LIN_TOUCH_RELEASE_ALL_ID;
      stAll.u8Phase = AF_TOUCH_CANCEL;
      stAll.u64NowMs = dm_hrtime() / 1000000ULL;
      af_mac_touch_fsm_feed(&g_stTouch.stFsm, &stAll);
    }
    (void)pthread_mutex_unlock(&g_stTouch.stLock);
    return;
  }
  if ((pstEv->u8ContactId >= AF_DP_TOUCH_MAX_CONTACTS) || (pstEv->u8Phase > AF_TOUCH_CANCEL) ||
      (!isfinite(pstEv->dX)) || (!isfinite(pstEv->dY)))
  {
    dm_diag_inc(&g_stTouchDiag.u64TouchFail);
    (void)pthread_mutex_unlock(&g_stTouch.stLock);
    return;
  }
  g_stTouch.bSessionUsed = DM_TRUE;
  dm_diag_inc(&g_stTouchDiag.u64TouchEv);
  if (NULL != g_stTouch.pstDev)
  {
    dm_diag_inc(&g_stTouchDiag.u64NativeEv);
    af__lin_touch_step_native_locked(pstEv);
    (void)pthread_mutex_unlock(&g_stTouch.stLock);
    return;
  }

  dm_diag_inc(&g_stTouchDiag.u64FsmEv);
  af__lin_fsm_ensure_locked();
  {
    af_mac_touch_ev_st stFsmEv;
    memset(&stFsmEv, 0, sizeof(stFsmEv));
    stFsmEv.u8ContactId = pstEv->u8ContactId;
    stFsmEv.u8Phase = pstEv->u8Phase;
    stFsmEv.dX = pstEv->dX;
    stFsmEv.dY = pstEv->dY;
    stFsmEv.u64NowMs = dm_hrtime() / 1000000ULL;
    af_mac_touch_fsm_feed(&g_stTouch.stFsm, &stFsmEv);
  }
  (void)pthread_mutex_unlock(&g_stTouch.stLock);
}

int af_lin_touch_bind_device(dm_io void *pvEiTouchDev, dm_in const af_rect_f_st *pstRegion)
{
  double dW = 0.0;
  double dH = 0.0;

  (void)pthread_mutex_lock(&g_stTouch.stLock);
  af__lin_touch_release_native_locked(DM_TRUE);
  if (NULL != g_stTouch.pstDev)
  {
    ei_device_unref(g_stTouch.pstDev);
    g_stTouch.pstDev = NULL;
  }
  if (NULL != pvEiTouchDev)
  {
    g_stTouch.pstDev = ei_device_ref((struct ei_device *)pvEiTouchDev);
    g_stTouch.bSessionUsed = DM_TRUE;
  }
  if (NULL != pstRegion)
  {
    g_stTouch.stRegion = *pstRegion;
    dW = pstRegion->dW;
    dH = pstRegion->dH;
  }
  g_stTouch.bFsmReady = DM_FALSE;
  (void)pthread_mutex_unlock(&g_stTouch.stLock);
  DM_LOG_INFO("lin_touch bind native=%d region=%.0fx%.0f", (NULL != pvEiTouchDev) ? 1 : 0, dW, dH);
  return DM_SUCCESS;
}

void af_lin_touch_unbind_device(void)
{
  bool_t bHadDev = DM_FALSE;
  bool_t bLogSummary = DM_FALSE;

  (void)pthread_mutex_lock(&g_stTouch.stLock);
  af__lin_touch_release_native_locked(DM_TRUE);
  if (NULL != g_stTouch.pstDev)
  {
    ei_device_unref(g_stTouch.pstDev);
    g_stTouch.pstDev = NULL;
    bHadDev = DM_TRUE;
  }
  if (g_stTouch.bFsmReady)
  {
    af_mac_touch_ev_st stAll = {0};
    stAll.u8ContactId = AF_LIN_TOUCH_RELEASE_ALL_ID;
    stAll.u8Phase = AF_TOUCH_CANCEL;
    stAll.u64NowMs = dm_hrtime() / 1000000ULL;
    af_mac_touch_fsm_feed(&g_stTouch.stFsm, &stAll);
  }
  bLogSummary = (bHadDev || g_stTouch.bSessionUsed) ? DM_TRUE : DM_FALSE;
  g_stTouch.bSessionUsed = DM_FALSE;
  (void)pthread_mutex_unlock(&g_stTouch.stLock);
  if (bLogSummary)
  {
    DM_LOG_INFO("lin_touch unbind summary: native_dev=%d ev=%llu native=%llu fsm=%llu fail=%llu",
                (int)bHadDev, (unsigned long long)dm_diag_load(&g_stTouchDiag.u64TouchEv),
                (unsigned long long)dm_diag_load(&g_stTouchDiag.u64NativeEv),
                (unsigned long long)dm_diag_load(&g_stTouchDiag.u64FsmEv),
                (unsigned long long)dm_diag_load(&g_stTouchDiag.u64TouchFail));
  }
}

void af_lin_touch_diag_get(dm_out uint64 *pu64Ev, dm_out uint64 *pu64Fail)
{
  if (NULL != pu64Ev) { *pu64Ev = dm_diag_load(&g_stTouchDiag.u64TouchEv); }
  if (NULL != pu64Fail) { *pu64Fail = dm_diag_load(&g_stTouchDiag.u64TouchFail); }
}

void af_lin_touch_release_all(void)
{
  af_inject_touch_st stAll = {0.0, 0.0, AF_LIN_TOUCH_RELEASE_ALL_ID, AF_TOUCH_CANCEL};
  af_plat_inject_touch(&stAll);
}

uint32 af_lin_touch_active_count(void)
{
  uint32 u32Cnt = 0u;
  uint32 i = 0u;

  (void)pthread_mutex_lock(&g_stTouch.stLock);
  if (NULL != g_stTouch.pstDev)
  {
    for (i = 0u; i < AF_DP_TOUCH_MAX_CONTACTS; i++)
    {
      if (g_stTouch.astSlots[i].bActive) { u32Cnt++; }
    }
  }
  else if (g_stTouch.bFsmReady)
  {
    u32Cnt = (uint32)af_mac_touch_fsm_active_count(&g_stTouch.stFsm);
  }
  (void)pthread_mutex_unlock(&g_stTouch.stLock);
  return u32Cnt;
}

void af_plat_inject_pencil(dm_in const af_inject_pencil_st *pstEv)
{
  af_inject_mouse_st stM = {0};

  if ((NULL == pstEv) || ((AF_PENCIL_HOVER == pstEv->u8Phase) && pstEv->bExitProx)) { return; }
  stM.dX = pstEv->dX;
  stM.dY = pstEv->dY;
  stM.u64Flags = pstEv->u64Flags;
  if (AF_PENCIL_DOWN == pstEv->u8Phase) { stM.u8Kind = 1u; }
  else if (AF_PENCIL_MOVE == pstEv->u8Phase) { stM.u8Kind = 3u; }
  else if ((AF_PENCIL_UP == pstEv->u8Phase) || (AF_PENCIL_CANCEL == pstEv->u8Phase))
  {
    stM.u8Kind = 2u;
  }
  af_plat_inject_mouse(&stM);
}
