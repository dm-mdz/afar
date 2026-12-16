/**
 ******************************************************************************
 * @file    af_ipad_touch.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 触屏手势纯 C 核心算法实现（速度采样、指数衰减惯性、双指模式锁定）。
 ******************************************************************************
 */

#include "af_ipad_touch.h"

#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

int32_t af_touch_scroll_extract(float *pfAccum, float fDelta)
{
  float fWhole = 0.0f;

  if ((NULL == pfAccum) || (!isfinite(*pfAccum)) || (!isfinite(fDelta)))
  {
    return 0;
  }
  *pfAccum += fDelta;
  fWhole = truncf(*pfAccum);
  *pfAccum -= fWhole;
  if (fWhole > (float)INT32_MAX)
  {
    return INT32_MAX;
  }
  if (fWhole < (float)INT32_MIN)
  {
    return INT32_MIN;
  }
  return (int32_t)fWhole;
}

int32_t af_touch_pinch_eval_steps(float *pfAnchor, float fValue)
{
  int32_t i32Steps = 0;

  if ((NULL == pfAnchor) || (!isfinite(*pfAnchor)) || (!isfinite(fValue)) ||
      (fValue <= 0.01f) || (*pfAnchor <= 0.01f))
  {
    return 0;
  }
  while ((i32Steps < 4) && ((fValue / *pfAnchor) >= AF_TOUCH_PINCH_STEP_IN))
  {
    i32Steps++;
    *pfAnchor *= AF_TOUCH_PINCH_STEP_IN;
  }
  while ((i32Steps > -4) && ((fValue / *pfAnchor) <= AF_TOUCH_PINCH_STEP_OUT))
  {
    i32Steps--;
    *pfAnchor *= AF_TOUCH_PINCH_STEP_OUT;
  }
  return i32Steps;
}

static void af__clamp_speed(float *pfVx, float *pfVy)
{
  double dSpeed = hypot((double)(*pfVx), (double)(*pfVy));

  if ((!isfinite(dSpeed)) || (dSpeed <= (double)AF_TOUCH_INERTIA_MAX_SPEED))
  {
    return;
  }
  double dScale = (double)AF_TOUCH_INERTIA_MAX_SPEED / dSpeed;
  *pfVx = (float)((double)(*pfVx) * dScale);
  *pfVy = (float)((double)(*pfVy) * dScale);
}

void af_touch_vel_reset(af_touch_vel_t *pstVel)
{
  if (NULL == pstVel)
  {
    return;
  }
  memset(pstVel, 0, sizeof(*pstVel));
}

void af_touch_vel_push(af_touch_vel_t *pstVel, float fDx, float fDy, double dTsMs)
{
  uint32_t u32Idx = 0u;

  if ((NULL == pstVel) || (!isfinite(fDx)) || (!isfinite(fDy)) || (!isfinite(dTsMs)))
  {
    return;
  }
  u32Idx = pstVel->u32Head;
  pstVel->astRing[u32Idx].fDx = fDx;
  pstVel->astRing[u32Idx].fDy = fDy;
  pstVel->astRing[u32Idx].dTsMs = dTsMs;
  pstVel->u32Head = (u32Idx + 1u) % AF_TOUCH_VEL_CAP;
  if (pstVel->u32Count < AF_TOUCH_VEL_CAP)
  {
    pstVel->u32Count++;
  }
}

bool af_touch_vel_compute(const af_touch_vel_t *pstVel, double dNowMs, float *pfVx, float *pfVy)
{
  double dSumDx = 0.0;
  double dSumDy = 0.0;
  double dMinTs = dNowMs;
  double dMaxTs = -1.0;
  uint32_t u32Used = 0u;

  if ((NULL != pfVx) && (NULL != pfVy))
  {
    *pfVx = 0.0f;
    *pfVy = 0.0f;
  }
  if ((NULL == pstVel) || (NULL == pfVx) || (NULL == pfVy) || (0u == pstVel->u32Count) ||
      (!isfinite(dNowMs)))
  {
    return false;
  }
  for (uint32_t i = 0u; i < pstVel->u32Count; i++)
  {
    uint32_t u32Pos = (pstVel->u32Head + AF_TOUCH_VEL_CAP - 1u - i) % AF_TOUCH_VEL_CAP;
    const af_touch_vel_sample_t *pstS = &pstVel->astRing[u32Pos];
    double dAge = dNowMs - pstS->dTsMs;
    if ((dAge < -5.0) || (dAge > AF_TOUCH_VEL_WINDOW_MS))
    {
      continue;
    }
    dSumDx += (double)pstS->fDx;
    dSumDy += (double)pstS->fDy;
    if ((0u == u32Used) || (pstS->dTsMs < dMinTs))
    {
      dMinTs = pstS->dTsMs;
    }
    if ((0u == u32Used) || (pstS->dTsMs > dMaxTs))
    {
      dMaxTs = pstS->dTsMs;
    }
    u32Used++;
  }
  if ((0u == u32Used) || ((dNowMs - dMaxTs) > AF_TOUCH_VEL_PAUSE_MS))
  {
    return false;
  }
  double dSpanMs = dNowMs - dMinTs;
  if (dSpanMs < 8.0)
  {
    dSpanMs = 8.0;
  }
  float fVx = (float)(dSumDx / dSpanMs);
  float fVy = (float)(dSumDy / dSpanMs);
  if ((!isfinite(fVx)) || (!isfinite(fVy)))
  {
    return false;
  }
  af__clamp_speed(&fVx, &fVy);
  if (hypot((double)fVx, (double)fVy) < (double)AF_TOUCH_INERTIA_START_SPEED)
  {
    return false;
  }
  *pfVx = fVx;
  *pfVy = fVy;
  return true;
}

void af_touch_inertia_stop(af_touch_inertia_t *pstIn)
{
  if (NULL == pstIn)
  {
    return;
  }
  memset(pstIn, 0, sizeof(*pstIn));
}

bool af_touch_inertia_start(af_touch_inertia_t *pstIn, float fVx, float fVy, double dNowMs)
{
  if ((NULL == pstIn) || (!isfinite(fVx)) || (!isfinite(fVy)) || (!isfinite(dNowMs)))
  {
    return false;
  }
  af__clamp_speed(&fVx, &fVy);
  if (hypot((double)fVx, (double)fVy) < (double)AF_TOUCH_INERTIA_START_SPEED)
  {
    af_touch_inertia_stop(pstIn);
    return false;
  }
  pstIn->bActive = true;
  pstIn->fVx = fVx;
  pstIn->fVy = fVy;
  pstIn->dLastTsMs = dNowMs;
  return true;
}

bool af_touch_inertia_step(af_touch_inertia_t *pstIn, double dNowMs, float *pfDx, float *pfDy)
{
  double dDtMs = 0.0;
  double dDecay = 1.0;
  float fVxNext = 0.0f;
  float fVyNext = 0.0f;

  if (NULL != pfDx)
  {
    *pfDx = 0.0f;
  }
  if (NULL != pfDy)
  {
    *pfDy = 0.0f;
  }
  if ((NULL == pstIn) || (!pstIn->bActive) || (!isfinite(dNowMs)))
  {
    return false;
  }
  dDtMs = dNowMs - pstIn->dLastTsMs;
  if (dDtMs <= 0.0)
  {
    return true;
  }
  if (dDtMs > AF_TOUCH_INERTIA_MAX_DT_MS)
  {
    dDtMs = AF_TOUCH_INERTIA_MAX_DT_MS;
  }
  pstIn->dLastTsMs = dNowMs;
  dDecay = pow(AF_TOUCH_INERTIA_DECEL_PER_MS, dDtMs);
  fVxNext = (float)((double)pstIn->fVx * dDecay);
  fVyNext = (float)((double)pstIn->fVy * dDecay);
  if (NULL != pfDx)
  {
    *pfDx = (float)(((double)pstIn->fVx + (double)fVxNext) * 0.5 * dDtMs);
  }
  if (NULL != pfDy)
  {
    *pfDy = (float)(((double)pstIn->fVy + (double)fVyNext) * 0.5 * dDtMs);
  }
  pstIn->fVx = fVxNext;
  pstIn->fVy = fVyNext;
  if (hypot((double)fVxNext, (double)fVyNext) < (double)AF_TOUCH_INERTIA_STOP_SPEED)
  {
    pstIn->bActive = false;
    pstIn->fVx = 0.0f;
    pstIn->fVy = 0.0f;
  }
  return pstIn->bActive;
}

void af_two_finger_begin(af_two_finger_state_t *pstTf, float fCx, float fCy, float fDist)
{
  if (NULL == pstTf)
  {
    return;
  }
  memset(pstTf, 0, sizeof(*pstTf));
  pstTf->eMode = AF_TF_UNDECIDED;
  pstTf->fStartCx = fCx;
  pstTf->fStartCy = fCy;
  pstTf->fLastCx = fCx;
  pstTf->fLastCy = fCy;
  pstTf->fStartDist = fDist;
  pstTf->fPinchAnchorDist = fDist;
}

void af_two_finger_reanchor(af_two_finger_state_t *pstTf, float fCx, float fCy, float fDist)
{
  if (NULL == pstTf)
  {
    return;
  }
  pstTf->fLastCx = fCx;
  pstTf->fLastCy = fCy;
  if (AF_TF_UNDECIDED == pstTf->eMode)
  {
    pstTf->fStartCx = fCx;
    pstTf->fStartCy = fCy;
    pstTf->fStartDist = fDist;
    pstTf->fPinchAnchorDist = fDist;
  }
  else if ((AF_TF_PINCH == pstTf->eMode) && (fDist > 1.0f))
  {
    pstTf->fPinchAnchorDist = fDist;
  }
}

void af_two_finger_update(af_two_finger_state_t *pstTf, float fCx, float fCy, float fDist,
                          af_two_finger_step_t *pstOut)
{
  float fDx = 0.0f;
  float fDy = 0.0f;

  if (NULL != pstOut)
  {
    memset(pstOut, 0, sizeof(*pstOut));
  }
  if ((NULL == pstTf) || (NULL == pstOut))
  {
    return;
  }
  fDx = fCx - pstTf->fLastCx;
  fDy = fCy - pstTf->fLastCy;
  pstTf->fLastCx = fCx;
  pstTf->fLastCy = fCy;

  if (AF_TF_UNDECIDED == pstTf->eMode)
  {
    double dEffStart = (pstTf->fStartDist > 1.0f) ? (double)pstTf->fStartDist : 1.0;
    double dRatio = (double)fDist / dEffStart;
    double dMove = hypot((double)(fCx - pstTf->fStartCx), (double)(fCy - pstTf->fStartCy));
    double dDistAbs = fabs((double)(fDist - pstTf->fStartDist));
    bool bPinchOut = ((fDist - pstTf->fStartDist) >= AF_TOUCH_PINCH_MIN_DELTA_PT) &&
                     (dRatio >= (double)AF_TOUCH_PINCH_LOCK_IN);
    bool bPinchIn = (pstTf->fStartDist >= AF_TOUCH_PINCH_MIN_DELTA_PT) &&
                    ((pstTf->fStartDist - fDist) >= AF_TOUCH_PINCH_MIN_DELTA_PT) &&
                    (dRatio <= (double)AF_TOUCH_PINCH_LOCK_OUT);
    if (bPinchOut || bPinchIn)
    {
      pstTf->eMode = AF_TF_PINCH;
      pstOut->bNewlyLocked = true;
      if (pstTf->fStartDist < AF_TOUCH_PINCH_MIN_DELTA_PT)
      {
        pstTf->fPinchAnchorDist = fDist;
        pstOut->i32PinchSteps = bPinchOut ? 1 : -1;
      }
      else
      {
        pstTf->fPinchAnchorDist = pstTf->fStartDist;
      }
    }
    else if ((dMove >= (double)AF_TOUCH_TWO_FINGER_SLOP_PT) && (dDistAbs <= (dMove * 0.75)))
    {
      pstTf->eMode = AF_TF_SCROLL;
      pstOut->bNewlyLocked = true;
      pstOut->fScrollDx = fCx - pstTf->fStartCx;
      pstOut->fScrollDy = fCy - pstTf->fStartCy;
      pstOut->fFrameDx = fDx;
      pstOut->fFrameDy = fDy;
    }
  }
  pstOut->eMode = pstTf->eMode;
  if ((AF_TF_PINCH == pstTf->eMode) && (0 == pstOut->i32PinchSteps) &&
      (fDist > 1.0f) && (pstTf->fPinchAnchorDist > 1.0f))
  {
    pstOut->i32PinchSteps = af_touch_pinch_eval_steps(&pstTf->fPinchAnchorDist, fDist);
  }
  else if ((AF_TF_SCROLL == pstTf->eMode) && (!pstOut->bNewlyLocked))
  {
    pstOut->fScrollDx = fDx;
    pstOut->fScrollDy = fDy;
    pstOut->fFrameDx = fDx;
    pstOut->fFrameDy = fDy;
  }
}
