/**
 ******************************************************************************
 * @file    af_input_inject.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   T_inject 注入线程、1024 槽无锁 SPSC 环、保序合并屏障、坐标映射、修饰键与中文分片。
 ******************************************************************************
 */

#ifdef __cplusplus
extern "C"
{
#endif

#include "input/af_input_int.h"
#include <dm/diag.h>
#include <limits.h>
#include <math.h>
#include <string.h>

/* ============================ 坐标与边界辅助 ============================ */
static double af__clamp_d(dm_in double dVal, dm_in double dLo, dm_in double dHi)
{
  if (dVal < dLo) { return dLo; }
  if (dVal > dHi) { return dHi; }
  return dVal;
}

static void af__bounds_max(dm_in const af_rect_f_st *pstB, dm_out double *pdMaxX,
                           dm_out double *pdMaxY)
{
  double dSpanX = (pstB->dW > 1.0) ? (pstB->dW - 1.0) : 0.0;
  double dSpanY = (pstB->dH > 1.0) ? (pstB->dH - 1.0) : 0.0;

  *pdMaxX = pstB->dX + dSpanX;
  *pdMaxY = pstB->dY + dSpanY;
}

static void af__inj_use_bounds(af_inj_ctx_st *pstInj, af_rect_f_st stNew, bool_t bCenter)
{
  double dMaxX = 0.0;
  double dMaxY = 0.0;

  if ((!isfinite(stNew.dX)) || (!isfinite(stNew.dY)) || (!isfinite(stNew.dW)) ||
      (!isfinite(stNew.dH)) || (stNew.dW <= 0.0) || (stNew.dH <= 0.0))
  {
    return;
  }
  pstInj->stVdBounds = stNew;
  af__bounds_max(&pstInj->stVdBounds, &dMaxX, &dMaxY);
  if (bCenter || (pstInj->dCurX < pstInj->stVdBounds.dX) || (pstInj->dCurX > dMaxX) ||
      (pstInj->dCurY < pstInj->stVdBounds.dY) || (pstInj->dCurY > dMaxY))
  {
    pstInj->dCurX = af__clamp_d(pstInj->stVdBounds.dX + (pstInj->stVdBounds.dW * 0.5),
                                pstInj->stVdBounds.dX, dMaxX);
    pstInj->dCurY = af__clamp_d(pstInj->stVdBounds.dY + (pstInj->stVdBounds.dH * 0.5),
                                pstInj->stVdBounds.dY, dMaxY);
  }
}

static void af__inj_apply_bounds(af_inj_ctx_st *inj, uint32 display, bool_t center)
{
  af_rect_f_st bounds;
  if (display && inj->stOps.pfGetBounds(display, &bounds))
  { af__inj_use_bounds(inj, bounds, center); }
}

static bool_t af__inj_map_point(dm_in const af_inj_ctx_st *pstInj, dm_in float fNx,
                                dm_in float fNy, dm_out double *pdX, dm_out double *pdY)
{
  double dNx = isfinite(fNx) ? af__clamp_d((double)fNx, 0.0, 1.0) : 0.0;
  double dNy = isfinite(fNy) ? af__clamp_d((double)fNy, 0.0, 1.0) : 0.0;
  double dMaxX = 0.0, dMaxY = 0.0;

  if (pstInj->bFollowStream)
  {
    const af_rect_f_st *r = &pstInj->stContent;
    if (!isfinite(fNx) || !isfinite(fNy) || fNx < (float)r->dX || fNy < (float)r->dY ||
        fNx > (float)(r->dX + r->dW) || fNy > (float)(r->dY + r->dH))
    { return DM_FALSE; }
    dNx = (fNx - r->dX) / r->dW;
    dNy = (fNy - r->dY) / r->dH;
  }
  af__bounds_max(&pstInj->stVdBounds, &dMaxX, &dMaxY);
  *pdX = af__clamp_d(pstInj->stVdBounds.dX + (dNx * (dMaxX - pstInj->stVdBounds.dX)),
                     pstInj->stVdBounds.dX, dMaxX);
  *pdY = af__clamp_d(pstInj->stVdBounds.dY + (dNy * (dMaxY - pstInj->stVdBounds.dY)),
                     pstInj->stVdBounds.dY, dMaxY);
  return DM_TRUE;
}

static bool_t af__inj_map_abs(dm_io af_inj_ctx_st *pstInj, dm_in float fNx, dm_in float fNy)
{
  return af__inj_map_point(pstInj, fNx, fNy, &pstInj->dCurX, &pstInj->dCurY);
}

static uint8 af__inj_active_drag_btn(dm_in uint8 u8Mask, dm_out uint8 *pu8Kind)
{
  if (0u != (u8Mask & 0x01u)) { *pu8Kind = 3u; return 0u; }
  if (0u != (u8Mask & 0x02u)) { *pu8Kind = 3u; return 1u; }
  if (0u != (u8Mask & 0x04u)) { *pu8Kind = 3u; return 2u; }
  if (0u != (u8Mask & 0x08u)) { *pu8Kind = 3u; return 3u; }
  if (0u != (u8Mask & 0x10u)) { *pu8Kind = 3u; return 4u; }
  *pu8Kind = 0u;
  return 0u;
}

static int32 af__clamp_i32(dm_in int64 i64Val)
{
  if (i64Val > (int64)INT32_MAX) { return INT32_MAX; }
  if (i64Val < (int64)INT32_MIN) { return INT32_MIN; }
  return (int32)i64Val;
}

/* ============================ 修饰键与键盘状态机 ============================ */

static bool_t af__is_mod_hid(dm_in uint16 u16Hid)
{
  return ((u16Hid >= AF_HID_KEY_LCTRL) && (u16Hid <= AF_HID_KEY_RGUI)) ? DM_TRUE : DM_FALSE;
}

static uint64 af__compute_mod_flags(dm_in const af_inj_ctx_st *pstInj)
{
  uint64 u64F = pstInj->u64ModFlags & AF_MOD_FLAG_ALPHA_SHIFT;

  if ((0u != pstInj->au8HeldKeys[AF_HID_KEY_LCTRL]) ||
      (0u != pstInj->au8HeldKeys[AF_HID_KEY_RCTRL]))
  {
    u64F |= AF_MOD_FLAG_CONTROL;
  }
  if ((0u != pstInj->au8HeldKeys[AF_HID_KEY_LSHIFT]) ||
      (0u != pstInj->au8HeldKeys[AF_HID_KEY_RSHIFT]))
  {
    u64F |= AF_MOD_FLAG_SHIFT;
  }
  if ((0u != pstInj->au8HeldKeys[AF_HID_KEY_LALT]) || (0u != pstInj->au8HeldKeys[AF_HID_KEY_RALT]))
  {
    u64F |= AF_MOD_FLAG_ALTERNATE;
  }
  if ((0u != pstInj->au8HeldKeys[AF_HID_KEY_LGUI]) || (0u != pstInj->au8HeldKeys[AF_HID_KEY_RGUI]))
  {
    u64F |= AF_MOD_FLAG_COMMAND;
  }
  return u64F;
}

static void af__inj_handle_key(dm_io af_inj_ctx_st *pstInj, dm_in uint16 u16Hid, dm_in bool_t bDown)
{
  if ((u16Hid >= 256u) || (af_plat_hid_to_vk(u16Hid) < 0))
  {
    return;
  }
  if (af__is_mod_hid(u16Hid))
  {
    uint64 u64New = 0u;
    pstInj->au8HeldKeys[u16Hid] = bDown ? 1u : 0u;
    u64New = af__compute_mod_flags(pstInj);
    if (u64New != pstInj->u64ModFlags)
    {
      pstInj->stOps.pfInjectKey(u16Hid, bDown, &pstInj->u64ModFlags);
      pstInj->u64ModFlags = u64New;
    }
    return;
  }
  pstInj->au8HeldKeys[u16Hid] = bDown ? 1u : 0u;
  pstInj->stOps.pfInjectKey(u16Hid, bDown, &pstInj->u64ModFlags);
}

/* ============================ 事件分发与安全分片 ============================ */

static void af__inj_flush_rel(dm_io af_inj_ctx_st *pstInj, dm_io bool_t *pbHasMove,
                              dm_io int64 *pi64Dx, dm_io int64 *pi64Dy)
{
  af_inject_mouse_st stEv;
  double dMaxX = 0.0;
  double dMaxY = 0.0;

  if (!(*pbHasMove))
  {
    return;
  }
  af__bounds_max(&pstInj->stVdBounds, &dMaxX, &dMaxY);
  pstInj->dCurX = af__clamp_d(pstInj->dCurX + (double)(*pi64Dx), pstInj->stVdBounds.dX, dMaxX);
  pstInj->dCurY = af__clamp_d(pstInj->dCurY + (double)(*pi64Dy), pstInj->stVdBounds.dY, dMaxY);

  memset(&stEv, 0, sizeof(stEv));
  stEv.dX = pstInj->dCurX;
  stEv.dY = pstInj->dCurY;
  stEv.i32DeltaX = af__clamp_i32(*pi64Dx);
  stEv.i32DeltaY = af__clamp_i32(*pi64Dy);
  stEv.u8Btn = af__inj_active_drag_btn(pstInj->u8BtnMask, &stEv.u8Kind);
  stEv.u64Flags = pstInj->u64ModFlags;
  af_plat_stream_note_remote_input();
  pstInj->stOps.pfInjectMouse(&stEv);

  *pbHasMove = DM_FALSE;
  *pi64Dx = 0;
  *pi64Dy = 0;
}

static void af__inj_handle_mouse_btn(dm_io af_inj_ctx_st *pstInj, dm_in const af_inj_item_st *pstIt)
{
  af_inject_mouse_st stEv;
  uint8 u8Btn = pstIt->u.stBtn.u8Btn;

  if (u8Btn >= 5u)
  {
    return;
  }
  if (pstInj->bFollowStream && !pstIt->u.stBtn.bDown && !(pstInj->u8BtnMask & (1u << u8Btn)))
  { return; }
  if (pstIt->u.stBtn.bHasAbs &&
      !af__inj_map_abs(pstInj, pstIt->u.stBtn.fNx, pstIt->u.stBtn.fNy) && pstIt->u.stBtn.bDown)
  {
    return;
  }
  if (pstIt->u.stBtn.bDown)
  {
    pstInj->u8BtnMask = (uint8)(pstInj->u8BtnMask | (uint8)(1u << u8Btn));
  }
  else
  {
    pstInj->u8BtnMask = (uint8)(pstInj->u8BtnMask & (uint8)(~(1u << u8Btn)));
  }

  memset(&stEv, 0, sizeof(stEv));
  stEv.dX = pstInj->dCurX;
  stEv.dY = pstInj->dCurY;
  stEv.u8Kind = pstIt->u.stBtn.bDown ? 1u : 2u;
  stEv.u8Btn = u8Btn;
  stEv.u64Flags = pstInj->u64ModFlags;
  af_plat_stream_note_remote_input();
  pstInj->stOps.pfInjectMouse(&stEv);
}

static void af__inj_handle_pencil(dm_io af_inj_ctx_st *pstInj, dm_in const af_inj_item_st *pstIt)
{
  af_inject_pencil_st stEv;
  uint8 u8Ph = pstIt->u.stPencil.u8Phase;

  if (u8Ph > AF_PENCIL_CANCEL)
  {
    return;
  }
  if (pstInj->bFollowStream && AF_PENCIL_MOVE == u8Ph && !pstInj->bPencilDown) { return; }
  if (!af__inj_map_abs(pstInj, pstIt->u.stPencil.fNx, pstIt->u.stPencil.fNy) &&
      AF_PENCIL_UP != u8Ph && AF_PENCIL_CANCEL != u8Ph) { return; }
  memset(&stEv, 0, sizeof(stEv));
  stEv.dX = pstInj->dCurX;
  stEv.dY = pstInj->dCurY;
  stEv.fPressure = isfinite(pstIt->u.stPencil.fPressure)
                       ? (float)af__clamp_d((double)pstIt->u.stPencil.fPressure, 0.0, 1.0)
                       : 0.0f;
  stEv.fTiltX = isfinite(pstIt->u.stPencil.fTiltX)
                    ? (float)af__clamp_d((double)pstIt->u.stPencil.fTiltX, -1.0, 1.0)
                    : 0.0f;
  stEv.fTiltY = isfinite(pstIt->u.stPencil.fTiltY)
                    ? (float)af__clamp_d((double)pstIt->u.stPencil.fTiltY, -1.0, 1.0)
                    : 0.0f;
  stEv.u8Phase = u8Ph;
  stEv.u64Flags = pstInj->u64ModFlags;

  if ((AF_PENCIL_UP == u8Ph) || (AF_PENCIL_CANCEL == u8Ph))
  {
    if ((!pstInj->bPencilDown) && (!pstInj->bPencilProx))
    {
      return;
    }
    stEv.u8Phase = pstInj->bPencilDown ? u8Ph : AF_PENCIL_HOVER;
    stEv.bExitProx = pstInj->bPencilProx;
    pstInj->bPencilDown = DM_FALSE;
    pstInj->bPencilProx = DM_FALSE;
  }
  else
  {
    if (!pstInj->bPencilProx)
    {
      stEv.bEnterProx = DM_TRUE;
      pstInj->bPencilProx = DM_TRUE;
    }
    if (AF_PENCIL_DOWN == u8Ph)
    {
      pstInj->bPencilDown = DM_TRUE;
    }
  }
  af_plat_stream_note_remote_input();
  pstInj->stOps.pfInjectPencil(&stEv);
}

static void af__inj_handle_touch(dm_io af_inj_ctx_st *pstInj, dm_in const af_inj_item_st *pstIt)
{
  af_inject_touch_st stEv;
  uint8 u8Id = pstIt->u.stTouch.u8ContactId;
  uint8 u8Ph = pstIt->u.stTouch.u8Phase;

  if ((NULL == pstInj->stOps.pfInjectTouch) || (u8Id >= AF_DP_TOUCH_MAX_CONTACTS) ||
      (u8Ph > AF_TOUCH_CANCEL))
  { return; }
  memset(&stEv, 0, sizeof(stEv));
  if (!af__inj_map_point(pstInj, pstIt->u.stTouch.fNx, pstIt->u.stTouch.fNy, &stEv.dX, &stEv.dY))
  {
    if ((AF_TOUCH_UP != u8Ph) && (AF_TOUCH_CANCEL != u8Ph)) { return; }
    stEv.dX = pstInj->stVdBounds.dX;
    stEv.dY = pstInj->stVdBounds.dY;
  }
  stEv.u8ContactId = u8Id;
  stEv.u8Phase = u8Ph;
  af_plat_stream_note_remote_input();
  pstInj->stOps.pfInjectTouch(&stEv);
}

static void af__inj_handle_text(dm_io af_inj_ctx_st *pstInj, dm_in const uint8 *pu8Utf8,
                                dm_in uint16 u16Len)
{
  char acUtf8[AF_DP_TEXT_MAX_BYTES + 1u];
  uint16 au16Buf[AF_DP_TEXT_MAX_BYTES + 2u];
  ssize_t iWLen = 0;
  size_t uUnits = 0u;
  size_t uOff = 0u;
  uint16 i = 0u;

  if ((NULL == pu8Utf8) || (0u == u16Len) || (u16Len > AF_DP_TEXT_MAX_BYTES)) { return; }
  for (i = 0u; i < u16Len; i++)
  {
    if (0u == pu8Utf8[i]) { return; }
  }
  memcpy(acUtf8, pu8Utf8, u16Len);
  acUtf8[u16Len] = '\0';

  iWLen = dm_wtf8_length_as_utf16(acUtf8);
  if ((iWLen <= 1) || ((size_t)iWLen > (AF_DP_TEXT_MAX_BYTES + 2u)))
  {
    dm_mem_zeroize(acUtf8, sizeof(acUtf8));
    return;
  }
  dm_wtf8_to_utf16(acUtf8, au16Buf, (size_t)iWLen);
  uUnits = (size_t)iWLen - 1u;

  while (uOff < uUnits)
  {
    size_t uChunk = uUnits - uOff;
    if (uChunk > AF_INPUT_UTF16_CHUNK_MAX)
    {
      uint16 u16Last = 0u;
      uChunk = AF_INPUT_UTF16_CHUNK_MAX;
      u16Last = au16Buf[uOff + uChunk - 1u];
      if ((u16Last >= 0xD800u) && (u16Last <= 0xDBFFu)) { uChunk--; }
    }
    pstInj->stOps.pfInjectUnicode(&au16Buf[uOff], uChunk);
    uOff += uChunk;
  }
  dm_mem_zeroize(acUtf8, sizeof(acUtf8));
  dm_mem_zeroize(au16Buf, sizeof(au16Buf));
}

static void af__inj_release_all(dm_io af_inj_ctx_st *pstInj)
{
  uint32 i = 0u;
  uint8 u8Btn = 0u;
  bool_t bHadMod = (0u != pstInj->u64ModFlags) ? DM_TRUE : DM_FALSE;

  for (i = 0u; i < 256u; i++)
  {
    if ((0u != pstInj->au8HeldKeys[i]) && (!af__is_mod_hid((uint16)i)))
    {
      pstInj->au8HeldKeys[i] = 0u;
      pstInj->stOps.pfInjectKey((uint16)i, DM_FALSE, &pstInj->u64ModFlags);
    }
  }
  for (u8Btn = 0u; u8Btn < 5u; u8Btn++)
  {
    if (0u != (pstInj->u8BtnMask & (1u << u8Btn)))
    {
      af_inject_mouse_st stEv;
      pstInj->u8BtnMask = (uint8)(pstInj->u8BtnMask & (uint8)(~(1u << u8Btn)));
      memset(&stEv, 0, sizeof(stEv));
      stEv.dX = pstInj->dCurX;
      stEv.dY = pstInj->dCurY;
      stEv.u8Kind = 2u;
      stEv.u8Btn = u8Btn;
      stEv.u64Flags = pstInj->u64ModFlags;
      pstInj->stOps.pfInjectMouse(&stEv);
    }
  }
  if (pstInj->bPencilDown || pstInj->bPencilProx)
  {
    af_inject_pencil_st stP;
    memset(&stP, 0, sizeof(stP));
    stP.dX = pstInj->dCurX;
    stP.dY = pstInj->dCurY;
    stP.u8Phase = pstInj->bPencilDown ? AF_PENCIL_CANCEL : AF_PENCIL_HOVER;
    stP.bExitProx = DM_TRUE;
    stP.u64Flags = pstInj->u64ModFlags;
    pstInj->bPencilDown = DM_FALSE;
    pstInj->bPencilProx = DM_FALSE;
    pstInj->stOps.pfInjectPencil(&stP);
  }
  if (NULL != pstInj->stOps.pfInjectTouch)
  {
    af_inject_touch_st stT = {0.0, 0.0, 0xFFu, AF_TOUCH_CANCEL};
    pstInj->stOps.pfInjectTouch(&stT);
  }
  for (i = AF_HID_KEY_LCTRL; i <= AF_HID_KEY_RGUI; i++)
  {
    if (0u != pstInj->au8HeldKeys[i])
    {
      pstInj->au8HeldKeys[i] = 0u;
      bHadMod = DM_TRUE;
    }
  }
  if (bHadMod)
  {
    pstInj->u64ModFlags = 0u;
    pstInj->stOps.pfInjectFlags(0u);
  }
}

static void af__inj_handle_scroll(dm_io af_inj_ctx_st *pstInj, dm_in int32 i32Wx, dm_in int32 i32Wy)
{
  af_plat_stream_note_remote_input();
  if (NULL != pstInj->stOps.pfGetCursorPos)
  {
    uint64 u64Now = dm_hrtime();
    bool_t bNeedCheck =
        ((0u == pstInj->u64LastScrollCheckNs) ||
         ((u64Now >= pstInj->u64LastScrollCheckNs) &&
          ((u64Now - pstInj->u64LastScrollCheckNs) >= AF_INPUT_SCROLL_CHECK_NS)))
            ? DM_TRUE
            : DM_FALSE;
    pstInj->u64LastScrollCheckNs = u64Now;
    if (bNeedCheck)
    {
      double dCx = 0.0;
      double dCy = 0.0;
      double dMaxX = 0.0;
      double dMaxY = 0.0;
      af__bounds_max(&pstInj->stVdBounds, &dMaxX, &dMaxY);
      if (pstInj->stOps.pfGetCursorPos(&dCx, &dCy) &&
          ((dCx < pstInj->stVdBounds.dX) || (dCx > dMaxX) || (dCy < pstInj->stVdBounds.dY) ||
           (dCy > dMaxY)))
      {
        af_inject_mouse_st stM;
        memset(&stM, 0, sizeof(stM));
        stM.dX = pstInj->dCurX;
        stM.dY = pstInj->dCurY;
        stM.u8Kind = 0u;
        stM.u64Flags = pstInj->u64ModFlags;
        pstInj->stOps.pfInjectMouse(&stM);
      }
    }
  }
  pstInj->stOps.pfInjectScroll(i32Wx, i32Wy, pstInj->u64ModFlags);
}

static void af__inj_dispatch_item(dm_io af_inj_ctx_st *pstInj, dm_in const af_inj_item_st *pstIt)
{
  af_inject_mouse_st stM;
  double dPrevX = pstInj->dCurX;
  double dPrevY = pstInj->dCurY;
  dm_diag_inc(&pstInj->u64DispatchEv);

  switch (pstIt->eKind)
  {
  case AF_INJ_SCROLL:
    af__inj_handle_scroll(pstInj, pstIt->u.stScroll.i32Wx, pstIt->u.stScroll.i32Wy);
    break;
  case AF_INJ_MOUSE_ABS:
    if (!af__inj_map_abs(pstInj, pstIt->u.stAbs.fNx, pstIt->u.stAbs.fNy)) { break; }
    memset(&stM, 0, sizeof(stM));
    stM.dX = pstInj->dCurX;
    stM.dY = pstInj->dCurY;
    stM.i32DeltaX = af__clamp_i32((int64)llround(pstInj->dCurX - dPrevX));
    stM.i32DeltaY = af__clamp_i32((int64)llround(pstInj->dCurY - dPrevY));
    stM.u8Btn = af__inj_active_drag_btn(pstInj->u8BtnMask, &stM.u8Kind);
    stM.u64Flags = pstInj->u64ModFlags;
    af_plat_stream_note_remote_input();
    pstInj->stOps.pfInjectMouse(&stM);
    break;
  case AF_INJ_MOUSE_BTN:
    af__inj_handle_mouse_btn(pstInj, pstIt);
    break;
  case AF_INJ_KEY:
    af__inj_handle_key(pstInj, pstIt->u.stKey.u16HidUsage, pstIt->u.stKey.bDown);
    break;
  case AF_INJ_PENCIL:
    af__inj_handle_pencil(pstInj, pstIt);
    break;
  case AF_INJ_TOUCH:
    af__inj_handle_touch(pstInj, pstIt);
    break;
  case AF_INJ_TEXT:
    af__inj_handle_text(pstInj, pstIt->u.stText.au8Utf8, pstIt->u.stText.u16Len);
    break;
  case AF_INJ_RELEASE_ALL:
    af__inj_release_all(pstInj);
    break;
  case AF_INJ_BOUNDS_UPD:
    af__inj_apply_bounds(pstInj, pstIt->u.u32DispId, DM_FALSE);
    break;
  default:
    break;
  }
}

/* ============================ SPSC 环与消费者线程 ============================ */

static bool_t af__inj_pop(dm_io af_inj_ctx_st *pstInj, dm_out af_inj_item_st *pstOut)
{
  uint32 u32Head = atomic_load_explicit(&pstInj->u32Head, memory_order_relaxed);
  uint32 u32Tail = atomic_load_explicit(&pstInj->u32Tail, memory_order_acquire);

  if (u32Head == u32Tail)
  {
    return DM_FALSE;
  }
  *pstOut = pstInj->pastSlots[u32Head & AF_INPUT_SPSC_MASK];
  atomic_store_explicit(&pstInj->u32Head, u32Head + 1u, memory_order_release);
  return DM_TRUE;
}

static bool_t af__inj_is_empty(dm_in const af_inj_ctx_st *pstInj)
{
  uint32 u32Head = atomic_load_explicit(&pstInj->u32Head, memory_order_relaxed);
  uint32 u32Tail = atomic_load_explicit(&pstInj->u32Tail, memory_order_acquire);

  if (u32Head != u32Tail)
  {
    return DM_FALSE;
  }
  return atomic_load_explicit(&pstInj->bPendingReleaseAll, memory_order_acquire) ? DM_FALSE
                                                                                 : DM_TRUE;
}

void af__inj_drain_batch(dm_io af_inj_ctx_st *pstInj)
{
  af_inj_item_st stIt;
  bool_t bHasMove = DM_FALSE;
  int64 i64Dx = 0;
  int64 i64Dy = 0;

  while (af__inj_pop(pstInj, &stIt))
  {
    if (AF_INJ_RELEASE_ALL != stIt.eKind && stIt.u64ViewEpoch != atomic_load(&pstInj->u64AcceptEpoch))
    {
      dm_diag_inc(&pstInj->u64EpochDrop);
      continue;
    }
    if (AF_INJ_REL_MOVE == stIt.eKind)
    {
      i64Dx += (int64)stIt.u.stRel.i32Dx;
      i64Dy += (int64)stIt.u.stRel.i32Dy;
      bHasMove = DM_TRUE;
      continue;
    }
    af__inj_flush_rel(pstInj, &bHasMove, &i64Dx, &i64Dy);
    af__inj_dispatch_item(pstInj, &stIt);
  }
  af__inj_flush_rel(pstInj, &bHasMove, &i64Dx, &i64Dy);
  if (atomic_exchange_explicit(&pstInj->bPendingReleaseAll, DM_FALSE, memory_order_acq_rel))
  {
    af__inj_release_all(pstInj);
  }
}

void af__inj_set_view(af_inj_ctx_st *inj, const af_video_view_st *view)
{
  dm_mutex_lock(&inj->stWakeMtx);
  atomic_store(&inj->u64AcceptEpoch, 0);
  inj->stPendingView = view ? *view : (af_video_view_st){0};
  inj->bViewPending = DM_TRUE;
  dm_cond_signal(&inj->stWakeCond);
  while (inj->bViewPending) { dm_cond_wait(&inj->stWakeCond, &inj->stWakeMtx); }
  dm_mutex_unlock(&inj->stWakeMtx);
}

static void af__inj_thread_entry(dm_io void *pvArg)
{
  af_inj_ctx_st *pstInj = (af_inj_ctx_st *)pvArg;

  (void)dm_thread_setname("af_inject");
  for (;;)
  {
    af__inj_drain_batch(pstInj);
    dm_mutex_lock(&pstInj->stWakeMtx);
    while (af__inj_is_empty(pstInj) && !pstInj->bViewPending && (!pstInj->bStop))
    {
      dm_cond_wait(&pstInj->stWakeCond, &pstInj->stWakeMtx);
    }
    if (pstInj->bViewPending)
    {
      af__inj_release_all(pstInj);
      pstInj->stContent = pstInj->stPendingView.stContent;
      if (pstInj->stContent.dW > 0 && pstInj->stContent.dH > 0)
      {
        af__inj_use_bounds(pstInj, pstInj->stPendingView.stBounds, DM_FALSE);
        atomic_store(&pstInj->u64AcceptEpoch, ++pstInj->u64NextEpoch);
      }
      pstInj->bViewPending = DM_FALSE;
      dm_cond_broadcast(&pstInj->stWakeCond);
    }
    if (pstInj->bStop && af__inj_is_empty(pstInj))
    {
      dm_mutex_unlock(&pstInj->stWakeMtx);
      break;
    }
    dm_mutex_unlock(&pstInj->stWakeMtx);
  }
}

bool_t af__inj_push_epoch(af_inj_ctx_st *pstInj, const af_inj_item_st *pstItem, uint64 epoch)
{
  uint32 u32Tail = 0u;
  uint32 u32Head = 0u;

  if ((NULL == pstInj) || (NULL == pstItem) || (NULL == pstInj->pastSlots))
  {
    return DM_FALSE;
  }
  if (!epoch && AF_INJ_RELEASE_ALL != pstItem->eKind) { return DM_FALSE; }
  u32Tail = atomic_load_explicit(&pstInj->u32Tail, memory_order_relaxed);
  u32Head = atomic_load_explicit(&pstInj->u32Head, memory_order_acquire);
  if ((u32Tail - u32Head) >= AF_INPUT_SPSC_CAP)
  {
    if (AF_INJ_RELEASE_ALL == pstItem->eKind)
    {
      atomic_store_explicit(&pstInj->bPendingReleaseAll, DM_TRUE, memory_order_release);
      return DM_TRUE;
    }
    dm_diag_inc(&pstInj->u64SpscFull);
    return DM_FALSE;
  }
  pstInj->pastSlots[u32Tail & AF_INPUT_SPSC_MASK] = *pstItem;
  pstInj->pastSlots[u32Tail & AF_INPUT_SPSC_MASK].u64ViewEpoch = epoch;
  atomic_store_explicit(&pstInj->u32Tail, u32Tail + 1u, memory_order_release);
  return DM_TRUE;
}

bool_t af__inj_push(af_inj_ctx_st *inj, const af_inj_item_st *item)
{
  return inj && af__inj_push_epoch(inj, item, atomic_load(&inj->u64AcceptEpoch));
}

void af__inj_wake(dm_io af_inj_ctx_st *pstInj)
{
  if ((NULL == pstInj) || (!pstInj->bWakeMtxInited) || (!pstInj->bWakeCondInited)) { return; }
  dm_mutex_lock(&pstInj->stWakeMtx);
  dm_cond_signal(&pstInj->stWakeCond);
  dm_mutex_unlock(&pstInj->stWakeMtx);
}

int af__inj_init(dm_out af_inj_ctx_st *pstInj, dm_in const af_input_ops_st *pstOps,
                 dm_in uint32 u32DispId)
{
  if ((NULL == pstInj) || (NULL == pstOps)) { return DM_INVALID; }
  memset(pstInj, 0, sizeof(*pstInj));
  pstInj->stOps = *pstOps;
  pstInj->pastSlots =
      (af_inj_item_st *)dm_calloc_tag(AF_INPUT_SPSC_CAP, sizeof(af_inj_item_st), AF_TAG_INPUT);
  if (NULL == pstInj->pastSlots) { return DM_ALLOC; }
  if (DM_SUCCESS != dm_mutex_init(&pstInj->stWakeMtx))
  {
    dm_free_tag(pstInj->pastSlots);
    pstInj->pastSlots = NULL;
    return DM_ALLOC;
  }
  pstInj->bWakeMtxInited = DM_TRUE;
  if (DM_SUCCESS != dm_cond_init(&pstInj->stWakeCond))
  {
    dm_mutex_destroy(&pstInj->stWakeMtx);
    pstInj->bWakeMtxInited = DM_FALSE;
    dm_free_tag(pstInj->pastSlots);
    pstInj->pastSlots = NULL;
    return DM_ALLOC;
  }
  pstInj->bWakeCondInited = DM_TRUE;
  atomic_init(&pstInj->u32Head, 0u);
  atomic_init(&pstInj->u32Tail, 0u);
  atomic_init(&pstInj->bPendingReleaseAll, DM_FALSE);
  pstInj->u64NextEpoch = 1;
  atomic_init(&pstInj->u64AcceptEpoch, 1);
  af__inj_apply_bounds(pstInj, u32DispId, DM_TRUE);
  return DM_SUCCESS;
}

int af__inj_start_thread(dm_io af_inj_ctx_st *pstInj)
{
  int iErr = DM_INVALID;

  if (NULL == pstInj) { return DM_INVALID; }
  iErr = dm_thread_create(&pstInj->stThread, af__inj_thread_entry, pstInj);
  if (DM_SUCCESS == iErr) { pstInj->bThreadStarted = DM_TRUE; }
  return iErr;
}

void af__inj_stop_and_fini(dm_io af_inj_ctx_st *pstInj)
{
  af_inj_item_st stRel;

  if (NULL == pstInj) { return; }
  if (pstInj->bThreadStarted)
  {
    memset(&stRel, 0, sizeof(stRel));
    stRel.eKind = AF_INJ_RELEASE_ALL;
    (void)af__inj_push(pstInj, &stRel);
    dm_mutex_lock(&pstInj->stWakeMtx);
    pstInj->bStop = DM_TRUE;
    dm_cond_broadcast(&pstInj->stWakeCond);
    dm_mutex_unlock(&pstInj->stWakeMtx);
    (void)dm_thread_join(&pstInj->stThread);
    pstInj->bThreadStarted = DM_FALSE;
  }
  if (pstInj->bWakeCondInited) { dm_cond_destroy(&pstInj->stWakeCond); pstInj->bWakeCondInited = DM_FALSE; }
  if (pstInj->bWakeMtxInited) { dm_mutex_destroy(&pstInj->stWakeMtx); pstInj->bWakeMtxInited = DM_FALSE; }
  if (NULL != pstInj->pastSlots)
  {
    dm_mem_zeroize(pstInj->pastSlots, AF_INPUT_SPSC_CAP * sizeof(af_inj_item_st));
    dm_free_tag(pstInj->pastSlots);
    pstInj->pastSlots = NULL;
  }
}

bool_t af__inj_ev_to_item(dm_in const af_dp_ev_t *pstEv, dm_out af_inj_item_st *pstOut)
{
  memset(pstOut, 0, sizeof(*pstOut));
  switch (pstEv->kind)
  {
  case AF_EV_MOUSE_ABS:
    pstOut->eKind = AF_INJ_MOUSE_ABS;
    pstOut->u.stAbs.fNx = pstEv->u.abs.nx;
    pstOut->u.stAbs.fNy = pstEv->u.abs.ny;
    return DM_TRUE;
  case AF_EV_MOUSE_BTN:
    pstOut->eKind = AF_INJ_MOUSE_BTN;
    pstOut->u.stBtn.u8Btn = pstEv->u.btn.btn;
    pstOut->u.stBtn.bDown = (0u != pstEv->u.btn.down) ? DM_TRUE : DM_FALSE;
    pstOut->u.stBtn.bHasAbs = (0u != pstEv->u.btn.has_abs) ? DM_TRUE : DM_FALSE;
    pstOut->u.stBtn.fNx = pstEv->u.btn.nx;
    pstOut->u.stBtn.fNy = pstEv->u.btn.ny;
    return DM_TRUE;
  case AF_EV_KEY:
    pstOut->eKind = AF_INJ_KEY;
    pstOut->u.stKey.u16HidUsage = pstEv->u.key.hid_usage;
    pstOut->u.stKey.bDown = (0u != pstEv->u.key.down) ? DM_TRUE : DM_FALSE;
    return DM_TRUE;
  case AF_EV_PENCIL:
    pstOut->eKind = AF_INJ_PENCIL;
    pstOut->u.stPencil.u8Phase = pstEv->u.pencil.phase;
    pstOut->u.stPencil.fNx = pstEv->u.pencil.nx;
    pstOut->u.stPencil.fNy = pstEv->u.pencil.ny;
    pstOut->u.stPencil.fPressure = pstEv->u.pencil.pressure;
    pstOut->u.stPencil.fTiltX = pstEv->u.pencil.tilt_x;
    pstOut->u.stPencil.fTiltY = pstEv->u.pencil.tilt_y;
    return DM_TRUE;
  case AF_EV_TEXT_COMMIT:
    pstOut->eKind = AF_INJ_TEXT;
    pstOut->u.stText.u16Len = pstEv->u.text.utf8_len;
    if (pstEv->u.text.utf8_len > 0u)
    {
      memcpy(pstOut->u.stText.au8Utf8, pstEv->u.text.utf8, pstEv->u.text.utf8_len);
    }
    return DM_TRUE;
  case AF_EV_TOUCH:
    pstOut->eKind = AF_INJ_TOUCH;
    pstOut->u.stTouch.u8ContactId = pstEv->u.touch.contact_id;
    pstOut->u.stTouch.u8Phase = pstEv->u.touch.phase;
    pstOut->u.stTouch.fNx = pstEv->u.touch.nx;
    pstOut->u.stTouch.fNy = pstEv->u.touch.ny;
    return DM_TRUE;
  default:
    return DM_FALSE;
  }
}

#ifdef __cplusplus
}
#endif
