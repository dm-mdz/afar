/**
 ******************************************************************************
 * @file    af_ipad_touch.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 触屏手势纯 C 核心算法（滚动速度采样、指数衰减惯性、双指滚动/捏合锁定状态机）。
 *          零 UIKit/libdm 依赖，iPadOS 与 macOS 宿主单测双端共用。
 ******************************************************************************
 */

#ifndef AF_IPAD_TOUCH_H
#define AF_IPAD_TOUCH_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define AF_TOUCH_SCROLL_SCALE          1.5f
#define AF_TOUCH_SCROLL_SLOP_PT        10.0f
#define AF_TOUCH_TWO_FINGER_SLOP_PT    8.0f
#define AF_TOUCH_PINCH_MIN_DELTA_PT    12.0f
#define AF_TOUCH_PINCH_LOCK_IN         1.15f
#define AF_TOUCH_PINCH_LOCK_OUT        0.87f
#define AF_TOUCH_PINCH_STEP_IN         1.18f
#define AF_TOUCH_PINCH_STEP_OUT        0.85f
#define AF_TOUCH_VEL_CAP               32u
#define AF_TOUCH_VEL_WINDOW_MS         80.0
#define AF_TOUCH_VEL_PAUSE_MS          60.0
#define AF_TOUCH_INERTIA_DECEL_PER_MS  0.998
#define AF_TOUCH_INERTIA_START_SPEED   0.18f
#define AF_TOUCH_INERTIA_BRAKE_SPEED   0.12f
#define AF_TOUCH_INERTIA_STOP_SPEED    0.025f
#define AF_TOUCH_INERTIA_MAX_SPEED     4.5f
#define AF_TOUCH_INERTIA_MAX_DT_MS     50.0

typedef struct af_touch_vel_sample
{
  float fDx;
  float fDy;
  double dTsMs;
} af_touch_vel_sample_t;

typedef struct af_touch_vel
{
  af_touch_vel_sample_t astRing[AF_TOUCH_VEL_CAP];
  uint32_t u32Head;
  uint32_t u32Count;
} af_touch_vel_t;

typedef struct af_touch_inertia
{
  bool bActive;
  float fVx;
  float fVy;
  double dLastTsMs;
} af_touch_inertia_t;

typedef enum af_two_finger_mode
{
  AF_TF_UNDECIDED = 0,
  AF_TF_SCROLL = 1,
  AF_TF_PINCH = 2
} af_two_finger_mode_t;

typedef struct af_two_finger_state
{
  af_two_finger_mode_t eMode;
  float fStartCx;
  float fStartCy;
  float fLastCx;
  float fLastCy;
  float fStartDist;
  float fPinchAnchorDist;
  bool bInertiaTriggered;
  double dLastMoveMs;
} af_two_finger_state_t;

typedef struct af_two_finger_step
{
  af_two_finger_mode_t eMode;
  bool bNewlyLocked;
  float fScrollDx;
  float fScrollDy;
  float fFrameDx;
  float fFrameDy;
  int32_t i32PinchSteps;
} af_two_finger_step_t;

int32_t af_touch_scroll_extract(float *pfAccum, float fDelta);
int32_t af_touch_pinch_eval_steps(float *pfAnchor, float fValue);

void af_touch_vel_reset(af_touch_vel_t *pstVel);
void af_touch_vel_push(af_touch_vel_t *pstVel, float fDx, float fDy, double dTsMs);
bool af_touch_vel_compute(const af_touch_vel_t *pstVel, double dNowMs, float *pfVx, float *pfVy);

void af_touch_inertia_stop(af_touch_inertia_t *pstIn);
bool af_touch_inertia_start(af_touch_inertia_t *pstIn, float fVx, float fVy, double dNowMs);
bool af_touch_inertia_step(af_touch_inertia_t *pstIn, double dNowMs, float *pfDx, float *pfDy);

void af_two_finger_begin(af_two_finger_state_t *pstTf, float fCx, float fCy, float fDist);
void af_two_finger_reanchor(af_two_finger_state_t *pstTf, float fCx, float fCy, float fDist);
void af_two_finger_update(af_two_finger_state_t *pstTf, float fCx, float fCy, float fDist,
                          af_two_finger_step_t *pstOut);

#ifdef __cplusplus
}
#endif

#endif /* AF_IPAD_TOUCH_H */
