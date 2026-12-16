/**
 ******************************************************************************
 * @file    AFStreamInputTouch.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端双端触控分发：Windows 原生多点触控直传（0..9 槽）+ Mac 单指直拖左键/0.55s长按右键/双指滚屏惯性。
 ******************************************************************************
 */

#import "AFStreamInputInternal.h"

#if TARGET_OS_IPHONE

#include <math.h>

static const NSTimeInterval kAFTwoFingerTapMaxSec = 0.35;

static double af_touch_time_ms(UITouch * _Nullable touch) {
  if (touch != nil && touch.timestamp > 0.0) {
    return touch.timestamp * 1000.0;
  }
  return CACurrentMediaTime() * 1000.0;
}

static void af_emit_haptic(UIImpactFeedbackStyle style) {
  if ([NSThread isMainThread]) {
    UIImpactFeedbackGenerator *haptic = [[UIImpactFeedbackGenerator alloc] initWithStyle:style];
    [haptic impactOccurred];
  }
}

/* Weak proxy avoids CADisplayLink -> AFStreamInput retain cycle during active inertia. */
@interface AFInertiaLinkProxy : NSObject
@property (nonatomic, weak) AFStreamInput *target;
@end

@implementation AFInertiaLinkProxy
- (void)onTick:(CADisplayLink *)link {
  AFStreamInput *t = self.target;
  if (t == nil) {
    [link invalidate];
    return;
  }
  [t handleScrollInertiaTick:link];
}
@end

@implementation AFStreamInput (Touch)

#pragma mark - Windows Native Multi-Touch Passthrough (Slots 0..9)

- (NSInteger)findNativeTouchSlot:(UITouch *)touch {
  for (NSInteger i = 0; i < (NSInteger)AF_DP_TOUCH_MAX_CONTACTS; i++) {
    if (self->_nativeTouchSlots[i] == touch) { return i; }
  }
  return -1;
}

- (NSInteger)allocNativeTouchSlot:(UITouch *)touch {
  NSInteger existing = [self findNativeTouchSlot:touch];
  if (existing >= 0) { return existing; }
  for (NSInteger i = 0; i < (NSInteger)AF_DP_TOUCH_MAX_CONTACTS; i++) {
    if (self->_nativeTouchSlots[i] == nil) {
      self->_nativeTouchSlots[i] = touch;
      return i;
    }
  }
  return -1;
}

- (void)cancelAllNativeTouches {
  for (NSInteger i = 0; i < (NSInteger)AF_DP_TOUCH_MAX_CONTACTS; i++) {
    if (self->_nativeTouchSlots[i] != nil) {
      CGPoint norm = self->_nativeTouchLastNorm[i];
      [self.sink sendTouchContact:(uint8_t)i phase:(uint8_t)AF_TOUCH_CANCEL
                               nx:(float)norm.x ny:(float)norm.y];
      self->_nativeTouchSlots[i] = nil;
      self->_nativeTouchLastNorm[i] = CGPointZero;
    }
  }
}

- (void)handleNativeTouchesBegan:(NSSet<UITouch *> *)touches inHost:(UIView *)host {
  if (self.pencilActive) { return; }
  for (UITouch *t in touches) {
    NSInteger slot = [self allocNativeTouchSlot:t];
    if (slot < 0) { continue; }
    CGPoint norm = [self normalizedPointForViewPoint:[t locationInView:host]];
    self->_nativeTouchLastNorm[slot] = norm;
    [self recordInteractionAnchorAtNormPoint:norm];
    [self.sink sendTouchContact:(uint8_t)slot phase:(uint8_t)AF_TOUCH_DOWN
                             nx:(float)norm.x ny:(float)norm.y];
  }
}

- (void)handleNativeTouchesMoved:(NSSet<UITouch *> *)touches inHost:(UIView *)host {
  if (self.pencilActive) { return; }
  for (UITouch *t in touches) {
    NSInteger slot = [self findNativeTouchSlot:t];
    if (slot < 0) { continue; }
    CGPoint norm = [self normalizedPointForViewPoint:[t locationInView:host]];
    self->_nativeTouchLastNorm[slot] = norm;
    [self.sink sendTouchContact:(uint8_t)slot phase:(uint8_t)AF_TOUCH_MOVE
                             nx:(float)norm.x ny:(float)norm.y];
  }
}

- (void)handleNativeTouchesEnded:(NSSet<UITouch *> *)touches
                          inHost:(nullable UIView *)host
                       cancelled:(BOOL)cancelled {
  uint8_t phase = cancelled ? (uint8_t)AF_TOUCH_CANCEL : (uint8_t)AF_TOUCH_UP;
  for (UITouch *t in touches) {
    NSInteger slot = [self findNativeTouchSlot:t];
    if (slot < 0) { continue; }
    CGPoint norm = (host != nil) ? [self normalizedPointForViewPoint:[t locationInView:host]]
                                 : self->_nativeTouchLastNorm[slot];
    if (!cancelled) { [self recordInteractionAnchorAtNormPoint:norm]; }
    [self.sink sendTouchContact:(uint8_t)slot phase:phase nx:(float)norm.x ny:(float)norm.y];
    self->_nativeTouchSlots[slot] = nil;
    self->_nativeTouchLastNorm[slot] = CGPointZero;
  }
}

#pragma mark - Shared Scroll & Inertia (Mac Touch & Trackpad)

- (BOOL)computeTwoFingerMetricsCenter:(CGPoint *)outCenter dist:(CGFloat *)outDist {
  UIView *host = self.hostView;
  if (host == nil || self.directTouches.count < 2u) { return NO; }
  CGPoint pts[2] = {CGPointZero, CGPointZero};
  NSUInteger idx = 0u;
  for (UITouch *t in self.directTouches) {
    pts[idx++] = [t locationInView:host];
    if (idx == 2u) { break; }
  }
  if (idx < 2u) { return NO; }
  if (outCenter != NULL) {
    *outCenter = CGPointMake((pts[0].x + pts[1].x) * 0.5, (pts[0].y + pts[1].y) * 0.5);
  }
  if (outDist != NULL) {
    *outDist = (CGFloat)hypot((double)(pts[1].x - pts[0].x), (double)(pts[1].y - pts[0].y));
  }
  return YES;
}

- (void)resetScrollAccumulator {
  self.scrollRemX = 0.0f;
  self.scrollRemY = 0.0f;
}

- (void)emitScrollDeltaX:(CGFloat)dx deltaY:(CGFloat)dy {
  float remX = self.scrollRemX;
  float remY = self.scrollRemY;
  int32_t wx = af_touch_scroll_extract(&remX, (float)dx * AF_TOUCH_SCROLL_SCALE);
  int32_t wy = af_touch_scroll_extract(&remY, (float)dy * AF_TOUCH_SCROLL_SCALE);
  self.scrollRemX = remX;
  self.scrollRemY = remY;
  if (wx != 0 || wy != 0) {
    [self.sink addScrollDeltaX:wx wy:wy];
  }
}

- (void)pushScrollVelocityDeltaX:(CGFloat)dx deltaY:(CGFloat)dy timestampMs:(double)tsMs {
  af_touch_vel_push(&self->_touchVel, (float)dx, (float)dy, tsMs);
}

- (void)stopScrollInertia {
  [self cancelTrackpadCoastTimer];
  if (self.inertiaDisplayLink != nil) {
    [self.inertiaDisplayLink invalidate];
    self.inertiaDisplayLink = nil;
  }
  af_touch_inertia_stop(&self->_touchInertia);
  af_touch_vel_reset(&self->_touchVel);
}

- (void)maybeStartScrollInertia {
  [self maybeStartScrollInertiaAtMs:CACurrentMediaTime() * 1000.0];
}

- (void)maybeStartScrollInertiaAtMs:(double)evalMs {
  float vx = 0.0f;
  float vy = 0.0f;
  double nowMs = CACurrentMediaTime() * 1000.0;
  if (!self.started || !af_touch_vel_compute(&self->_touchVel, evalMs, &vx, &vy)) {
    af_touch_vel_reset(&self->_touchVel);
    return;
  }
  af_touch_vel_reset(&self->_touchVel);
  if (!af_touch_inertia_start(&self->_touchInertia, vx, vy, nowMs)) {
    return;
  }
  if (self.inertiaDisplayLink != nil) {
    [self.inertiaDisplayLink invalidate];
    self.inertiaDisplayLink = nil;
  }
  AFInertiaLinkProxy *proxy = [[AFInertiaLinkProxy alloc] init];
  proxy.target = self;
  CADisplayLink *link = [CADisplayLink displayLinkWithTarget:proxy selector:@selector(onTick:)];
  [link addToRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];
  self.inertiaDisplayLink = link;
}

- (void)handleScrollInertiaTick:(CADisplayLink *)link {
  if (!self.started || !self->_touchInertia.bActive) {
    [self stopScrollInertia];
    return;
  }
  double nowMs = (link.timestamp > 0.0) ? (link.timestamp * 1000.0) : (CACurrentMediaTime() * 1000.0);
  float dx = 0.0f;
  float dy = 0.0f;
  bool stillActive = af_touch_inertia_step(&self->_touchInertia, nowMs, &dx, &dy);
  if (dx != 0.0f || dy != 0.0f) {
    /* Inertia emits scroll deltas ONLY, never mouse button events. */
    [self emitScrollDeltaX:(CGFloat)dx deltaY:(CGFloat)dy];
  }
  if (!stillActive) {
    [self stopScrollInertia];
  }
}

#pragma mark - Mac Direct Finger Gestures (Direct Left-Drag / 0.55s Hold Right-Click / 2-Finger Scroll)

- (void)handleFingerLongPressFired {
  self.fingerLongPressTimer = nil;
  if (!self.started || self.nativeTouchEnabled || self.pencilActive || self.twoFingerActive ||
      self.directTouches.count != 1u) {
    return;
  }
  AFFingerAction action = [self.fingerFSM handleHoldTimerFired];
  if (action == AFFingerActionHoldArmed) {
    /* Hold ring complete; stationary release emits right-click. */
    [self completeHoldRingAtPoint:self.singleFingerLastPt];
    af_emit_haptic(UIImpactFeedbackStyleLight);
  }
}

- (void)handleDirectTouchesBegan:(NSSet<UITouch *> *)touches brakedInertia:(BOOL)brakedInertia {
  UIView *host = self.hostView;
  if (host == nil) { return; }
  if (self.nativeTouchEnabled) {
    [self handleNativeTouchesBegan:touches inHost:host];
    return;
  }
  [self.directTouches unionSet:touches];
  if (self.pencilActive) { return; }

  if (self.directTouches.count == 1u && !self.twoFingerActive) {
    UITouch *t = [self.directTouches anyObject];
    CGPoint pt = [t locationInView:host];
    CGPoint norm = [self normalizedPointForViewPoint:pt];
    double tsMs = af_touch_time_ms(t);
    [self cancelFingerLongPressTimer];
    [self clearHoldRing];
    af_touch_vel_reset(&self->_touchVel);
    [self.fingerFSM beginAtX:(double)pt.x y:(double)pt.y timeMs:tsMs brakedInertia:brakedInertia];
    self.singleFingerStartPt = pt;
    self.singleFingerLastPt = pt;
    self.singleFingerLastNorm = norm;
    if (!brakedInertia) { [self recordInteractionAnchorAtNormPoint:norm]; }
    [self resetScrollAccumulator];
    NSTimeInterval holdSec = [self.fingerFSM activeHoldTimeoutSec];
    if (holdSec > 0.0) {
      [self scheduleHoldRingAtPoint:pt];
      __weak __typeof__(self) weakSelf = self;
      self.fingerLongPressTimer = [NSTimer scheduledTimerWithTimeInterval:holdSec
                                                                  repeats:NO
                                                                    block:^(NSTimer *timer) {
                                                                      (void)timer;
                                                                      [weakSelf handleFingerLongPressFired];
                                                                    }];
    }
    return;
  }
  if (self.directTouches.count >= 2u) {
    [self releaseFingerGestureAndClearTapHistory];
    CGPoint center = CGPointZero;
    CGFloat dist = 0.0;
    if (![self computeTwoFingerMetricsCenter:&center dist:&dist]) { return; }
    if (!self.twoFingerActive) {
      self.twoFingerActive = YES;
      self.twoFingerStartTime = CACurrentMediaTime();
      [self resetScrollAccumulator];
      af_touch_vel_reset(&self->_touchVel);
      af_two_finger_begin(&self->_twoFinger, (float)center.x, (float)center.y, (float)dist);
    } else {
      self->_twoFinger.bInertiaTriggered = false;
      af_two_finger_reanchor(&self->_twoFinger, (float)center.x, (float)center.y, (float)dist);
    }
  }
}

- (void)processSingleFingerSample:(UITouch *)sample inHost:(UIView *)host {
  CGPoint pt = [sample locationInView:host];
  CGPoint norm = [self normalizedPointForViewPoint:pt];
  AFFingerAction action = [self.fingerFSM moveToX:(double)pt.x y:(double)pt.y];
  if (action == AFFingerActionBeginLeftDrag) {
    [self cancelFingerLongPressTimer];
    [self clearHoldRing];
    CGPoint startNorm = [self normalizedPointForViewPoint:self.singleFingerStartPt];
    [self.sink sendMouseButton:0u down:YES hasAbs:YES
                            nx:(float)startNorm.x
                            ny:(float)startNorm.y];
    [self.sink sendAbsoluteX:(float)norm.x y:(float)norm.y];
  } else if (action == AFFingerActionMoveLeftDrag) {
    [self.sink sendAbsoluteX:(float)norm.x y:(float)norm.y];
  }
  self.singleFingerLastPt = pt;
  self.singleFingerLastNorm = norm;
}

- (void)handleDirectTouchesMoved:(NSSet<UITouch *> *)touches withEvent:(nullable UIEvent *)event {
  (void)event;
  UIView *host = self.hostView;
  if (host == nil || self.pencilActive) { return; }
  if (self.nativeTouchEnabled) {
    [self handleNativeTouchesMoved:touches inHost:host];
    return;
  }

  if (self.twoFingerActive && self.directTouches.count >= 2u) {
    CGPoint center = CGPointZero;
    CGFloat dist = 0.0;
    if (![self computeTwoFingerMetricsCenter:&center dist:&dist]) { return; }
    af_two_finger_step_t step;
    af_two_finger_update(&self->_twoFinger, (float)center.x, (float)center.y, (float)dist, &step);
    if (step.eMode == AF_TF_PINCH) {
      if (step.bNewlyLocked || step.i32PinchSteps != 0) {
        CGPoint norm = [self normalizedPointForViewPoint:center];
        [self.sink sendAbsoluteX:(float)norm.x y:(float)norm.y];
      }
      if (step.i32PinchSteps != 0) { [self sendZoomKeySteps:step.i32PinchSteps]; }
    } else if (step.eMode == AF_TF_SCROLL) {
      if (step.bNewlyLocked) {
        CGPoint norm = [self normalizedPointForViewPoint:center];
        [self.sink sendAbsoluteX:(float)norm.x y:(float)norm.y];
      }
      if (step.fFrameDx != 0.0f || step.fFrameDy != 0.0f) {
        double tsMs = af_touch_time_ms([touches anyObject]);
        self->_twoFinger.dLastMoveMs = tsMs;
        [self pushScrollVelocityDeltaX:(CGFloat)step.fFrameDx deltaY:(CGFloat)step.fFrameDy timestampMs:tsMs];
        [self emitScrollDeltaX:(CGFloat)step.fFrameDx deltaY:(CGFloat)step.fFrameDy];
      }
    }
    return;
  }

  if (self.fingerFSM.state != AFFingerIdle && self.directTouches.count == 1u) {
    /* Process only the latest frame sample (avoid coalesced UDP flood during Mac drag). */
    UITouch *t = [self.directTouches anyObject];
    if (t != nil) { [self processSingleFingerSample:t inHost:host]; }
  }
}

- (void)triggerTwoFingerInertiaIfNeeded:(nullable UITouch *)touch {
  if (self->_twoFinger.eMode != AF_TF_SCROLL || self->_twoFinger.bInertiaTriggered) {
    return;
  }
  self->_twoFinger.bInertiaTriggered = true;
  double evalMs = (self->_twoFinger.dLastMoveMs > 0.0)
                      ? self->_twoFinger.dLastMoveMs
                      : af_touch_time_ms(touch);
  [self maybeStartScrollInertiaAtMs:evalMs];
}

- (void)handleDirectTouchesEnded:(NSSet<UITouch *> *)touches cancelled:(BOOL)cancelled {
  UIView *host = self.hostView;
  if (self.nativeTouchEnabled) {
    [self handleNativeTouchesEnded:touches inHost:host cancelled:cancelled];
    return;
  }
  UITouch *anyEnded = [touches anyObject];
  [self.directTouches minusSet:touches];
  if (self.pencilActive) { return; }

  if (self.twoFingerActive) {
    if (self.directTouches.count == 0u) {
      NSTimeInterval elapsed = CACurrentMediaTime() - self.twoFingerStartTime;
      if (!cancelled && self->_twoFinger.eMode == AF_TF_UNDECIDED && elapsed <= kAFTwoFingerTapMaxSec) {
        CGPoint startPt = CGPointMake((CGFloat)self->_twoFinger.fStartCx, (CGFloat)self->_twoFinger.fStartCy);
        CGPoint norm = [self normalizedPointForViewPoint:startPt];
        [self.sink sendMouseButton:1u down:YES hasAbs:YES nx:(float)norm.x ny:(float)norm.y];
        [self.sink sendMouseButton:1u down:NO hasAbs:YES nx:(float)norm.x ny:(float)norm.y];
      } else if (!cancelled && self->_twoFinger.eMode == AF_TF_SCROLL) {
        [self triggerTwoFingerInertiaIfNeeded:anyEnded];
      } else if (cancelled) {
        af_touch_vel_reset(&self->_touchVel);
      }
      self.twoFingerActive = NO;
      memset(&self->_twoFinger, 0, sizeof(self->_twoFinger));
      if (!self->_touchInertia.bActive) { [self resetScrollAccumulator]; }
    } else if (self.directTouches.count == 1u) {
      if (!cancelled) {
        [self triggerTwoFingerInertiaIfNeeded:anyEnded];
      } else {
        af_touch_vel_reset(&self->_touchVel);
      }
    } else if (self.directTouches.count >= 2u) {
      CGPoint center = CGPointZero;
      CGFloat dist = 0.0;
      if ([self computeTwoFingerMetricsCenter:&center dist:&dist]) {
        af_two_finger_reanchor(&self->_twoFinger, (float)center.x, (float)center.y, (float)dist);
      }
    }
    return;
  }

  if (self.fingerFSM.state != AFFingerIdle && self.directTouches.count == 0u) {
    [self cancelFingerLongPressTimer];
    [self clearHoldRing];
    CGPoint endPt = self.singleFingerLastPt;
    CGPoint norm = self.singleFingerLastNorm;
    if (host != nil && anyEnded != nil) {
      endPt = [anyEnded locationInView:host];
      norm = [self normalizedPointForViewPoint:endPt];
    }
    double tsMs = af_touch_time_ms(anyEnded);
    AFFingerAction action = [self.fingerFSM endAtX:(double)endPt.x y:(double)endPt.y
                                            timeMs:tsMs cancelled:cancelled];
    if (action == AFFingerActionEmitLeftClick) {
      CGPoint clickNorm = [self normalizedPointForViewPoint:self.singleFingerStartPt];
      [self recordInteractionAnchorAtNormPoint:clickNorm];
      [self.sink sendMouseButton:0u down:YES hasAbs:YES nx:(float)clickNorm.x ny:(float)clickNorm.y];
      [self.sink sendMouseButton:0u down:NO hasAbs:YES nx:(float)clickNorm.x ny:(float)clickNorm.y];
    } else if (action == AFFingerActionEmitRightClick) {
      CGPoint rcNorm = [self normalizedPointForViewPoint:self.singleFingerStartPt];
      [self recordInteractionAnchorAtNormPoint:rcNorm];
      [self.sink sendMouseButton:1u down:YES hasAbs:YES nx:(float)rcNorm.x ny:(float)rcNorm.y];
      [self.sink sendMouseButton:1u down:NO hasAbs:YES nx:(float)rcNorm.x ny:(float)rcNorm.y];
      af_emit_haptic(UIImpactFeedbackStyleMedium);
    } else if (action == AFFingerActionEndLeftDrag) {
      [self.sink sendMouseButton:0u down:NO hasAbs:YES nx:(float)norm.x ny:(float)norm.y];
      if (!cancelled) { [self recordInteractionAnchorAtNormPoint:norm]; }
    } else if (cancelled) {
      af_touch_vel_reset(&self->_touchVel);
    }
    if (!self->_touchInertia.bActive) { [self resetScrollAccumulator]; }
  }
}

@end

#endif /* TARGET_OS_IPHONE */
