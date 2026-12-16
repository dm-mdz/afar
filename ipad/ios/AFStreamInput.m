/**
 ******************************************************************************
 * @file    AFStreamInput.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端四路零切换并发输入采集（GCMouse + GCKeyboard + Touch + 240Hz Pencil/预测笔迹 + 中文 IME）。
 ******************************************************************************
 */

#import "AFStreamInputInternal.h"

#if TARGET_OS_IPHONE

#include <math.h>

static const NSTimeInterval kAFPredictDecaySec = 0.12;
static const double kAFHoverInertiaBrakePt = 4.0;
static const NSTimeInterval kAFDiscreteCoastDelaySec = 0.045;
static const double kAFTrackpadContPauseMaxMs = 120.0;
static const double kAFTrackpadDiscPauseMaxMs = 240.0;

static float af_clamp01(float v) {
  if (!isfinite(v) || v < 0.0f) return 0.0f;
  return (v > 1.0f) ? 1.0f : v;
}

static float af_clamp_sym1(float v) {
  if (!isfinite(v)) return 0.0f;
  if (v < -1.0f) return -1.0f;
  return (v > 1.0f) ? 1.0f : v;
}

static void af_compute_tilt(CGFloat altitude, CGVector azimuth, float *tiltXOut, float *tiltYOut) {
  if (!isfinite(altitude) || !isfinite(azimuth.dx) || !isfinite(azimuth.dy)) {
    *tiltXOut = 0.0f;
    *tiltYOut = 0.0f;
    return;
  }
  double mag = cos((double)altitude);
  if (!isfinite(mag) || mag < 0.0) mag = 0.0;
  *tiltXOut = af_clamp_sym1((float)(mag * (double)azimuth.dx));
  *tiltYOut = af_clamp_sym1((float)(mag * (double)azimuth.dy));
}

static void af_shortcut_haptic_light(void) {
  if ([NSThread isMainThread]) {
    UIImpactFeedbackGenerator *g = [[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleLight];
    [g impactOccurred];
  }
}

@implementation AFStreamInput {
  NSUInteger _anchorSeq;
}

- (instancetype)initWithSink:(id<AFStreamInputSink>)sink hostView:(UIView *)hostView {
  self = [super init];
  if (self != nil) {
    _sink = sink;
    _hostView = hostView;
    _videoRenderRect = hostView.bounds;
    _directTouches = [NSMutableSet set];
    _fingerFSM = [[AFDirectFingerStateMachine alloc] init];
    _pinchAnchorScale = 1.0f;
    _useChineseUI = YES;
    _isMacHost = YES;
  }
  return self;
}

- (void)dealloc {
  [[NSNotificationCenter defaultCenter] removeObserver:self];
  [_inertiaDisplayLink invalidate];
  _inertiaDisplayLink = nil;
  [_fingerLongPressTimer invalidate];
  _fingerLongPressTimer = nil;
  [_holdRingDelayTimer invalidate];
  _holdRingDelayTimer = nil;
  [_selectionCapsuleTimer invalidate];
  _selectionCapsuleTimer = nil;
  [_trackpadCoastTimer invalidate];
  _trackpadCoastTimer = nil;
  [_predictClearTimer invalidate];
  _predictClearTimer = nil;
  [self unbindKeyboard];
  [_holdRingTrackLayer removeFromSuperlayer];
  [_holdRingFillLayer removeFromSuperlayer];
  [_selectionCapsuleView removeFromSuperview];
  [_predictLayer removeFromSuperlayer];
  _imeField.inputAccessoryView = nil;
  _imePanButton = nil;
  [_imeField removeFromSuperview];
}

#pragma mark - Lifecycle

- (void)dispatchOnMain:(dispatch_block_t)block {
  if ([NSThread isMainThread]) {
    block();
  } else {
    dispatch_async(dispatch_get_main_queue(), block);
  }
}

- (void)start {
  if (self.started) return;
  self.started = YES;
  [self ensurePredictLayer];
  [self ensureImeField];

  NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
  [nc addObserver:self selector:@selector(handleKeyboardDidConnect:)
             name:GCKeyboardDidConnectNotification object:nil];
  [nc addObserver:self selector:@selector(handleKeyboardDidDisconnect:)
             name:GCKeyboardDidDisconnectNotification object:nil];

  GCKeyboard *kb = [GCKeyboard coalescedKeyboard];
  if (kb != nil) [self bindKeyboard:kb];
  [self refreshHardwareKeyboardStateAndNotify:YES];
}

- (void)cancelFingerLongPressTimer {
  [self.fingerLongPressTimer invalidate];
  self.fingerLongPressTimer = nil;
}

- (void)releaseFingerGestureAndClearTapHistory {
  [self cancelFingerLongPressTimer];
  [self clearHoldRing];
  if ([self.fingerFSM interruptAndClearTapHistory] == AFFingerActionEndLeftDrag) {
    [self.sink sendMouseButton:0u down:NO hasAbs:YES
                            nx:(float)self.singleFingerLastNorm.x
                            ny:(float)self.singleFingerLastNorm.y];
  }
}

- (void)cancelTrackpadCoastTimer {
  [self.trackpadCoastTimer invalidate];
  self.trackpadCoastTimer = nil;
}

- (void)setNativeTouchEnabled:(BOOL)nativeTouchEnabled {
  if (_nativeTouchEnabled == nativeTouchEnabled) { return; }
  if (_nativeTouchEnabled && !nativeTouchEnabled) {
    [self cancelAllNativeTouches];
  }
  _nativeTouchEnabled = nativeTouchEnabled;
}

- (BOOL)isSelectionCapsuleView:(nullable UIView *)view {
  return (view != nil && self.selectionCapsuleView != nil &&
          [view isDescendantOfView:self.selectionCapsuleView]);
}

- (void)resetTransientState {
  [self stopScrollInertia];
  [self releaseFingerGestureAndClearTapHistory];
  [self cancelAllNativeTouches];
  [self dismissSelectionCapsuleAnimated:NO];
  [self cancelTrackpadCoastTimer];
  [self.directTouches removeAllObjects];
  if (self.indirectTouch != nil) {
    CGPoint prev = self.indirectLastNorm;
    [self.sink sendMouseButton:self.indirectBtn down:NO hasAbs:YES nx:(float)prev.x ny:(float)prev.y];
    self.indirectTouch = nil;
  }
  self.twoFingerActive = NO;
  memset(&self->_twoFinger, 0, sizeof(self->_twoFinger));
  self.pencilActive = NO;
  self.hudShortcutSwallowed = NO;
  self.trackpadScrollSamples = 0u;
  self.trackpadLastScrollTsMs = 0.0;
  self.hasLastPointerHoverPt = NO;
  [self resetScrollAccumulator];
  self.pinchAnchorScale = 1.0f;
}

- (void)refreshAfterBecomeActive {
  if (!self.started) { return; }
  self.hudShortcutSwallowed = NO;
  GCKeyboard *kb = [GCKeyboard coalescedKeyboard];
  if (kb != nil) { [self bindKeyboard:kb]; }
  [self refreshHardwareKeyboardStateAndNotify:YES];
}

- (BOOL)softKeyboardActive {
  return (self.imeField != nil && [self.imeField isFirstResponder]);
}

- (void)toggleSoftKeyboard {
  [self imeToggleSoftKeyboard];
}

- (void)dismissSoftKeyboard {
  [self imeDismissSoftKeyboard];
}

- (void)performShortcutAction:(AFStreamShortcutAction)action {
  if (!self.started || self.suspendedForOverlay) { return; }
  AFStreamShortcutChord chord = AFStreamShortcutChordForAction(action, self.isMacHost);
  if (chord.isPasteIpad) {
    UIPasteboard *pb = [UIPasteboard generalPasteboard];
    if ([self.delegate respondsToSelector:@selector(streamInput:didRequestPasteIpadImage:)]) {
      UIImage *img = [self extractIpadPasteboardImage:pb];
      if (img != nil) {
        [self.delegate streamInput:self didRequestPasteIpadImage:img];
        return;
      }
    }
    NSString *clip = pb.hasStrings ? pb.string : nil;
    AFStreamIpadPasteCheckResult check = AFStreamCheckIpadPasteText(clip);
    if (check == AFStreamIpadPasteValid && clip != nil) {
      [self sendUtf8TextChunked:clip];
      af_shortcut_haptic_light();
    } else {
      NSString *msg = (check == AFStreamIpadPasteTooLong)
          ? (self.useChineseUI ? @"剪贴板内容超过 8KB，请改用主机粘贴或分段复制"
                               : @"Clipboard exceeds 8KB; paste on host or in chunks")
          : (self.useChineseUI ? @"平板剪贴板为空" : @"iPad clipboard is empty");
      if ([self.delegate respondsToSelector:@selector(streamInput:didEmitBannerHint:)]) {
        [self.delegate streamInput:self didEmitBannerHint:msg];
      }
    }
    return;
  }
  if (chord.keyUsage == 0u) { return; }
  [self.sink sendKeyChordWithModifier:chord.modifierUsage key:chord.keyUsage];
  af_shortcut_haptic_light();
}

- (void)updateImePanButtonShifted:(BOOL)shifted {
  [self imeUpdatePanButtonShifted:shifted];
}

- (void)refreshLocalizedUI {
  [self imeRefreshLocalizedUI];
}

- (void)recordInteractionAnchorAtNormPoint:(CGPoint)norm {
  if (self.suspendedForOverlay || !isfinite((double)norm.y)) { return; }
  CGFloat ny = (norm.y < 0.0) ? 0.0 : ((norm.y > 1.0) ? 1.0 : norm.y);
  self.lastInteractionNormY = ny;
  self.lastInteractionTimestamp = CACurrentMediaTime();
  self.hasInteractionAnchor = YES;
  _anchorSeq++;
}

- (BOOL)hasRecentInteractionWithin:(NSTimeInterval)maxAgeSec {
  if (!self.hasInteractionAnchor || maxAgeSec <= 0.0) { return NO; }
  NSTimeInterval elapsed = CACurrentMediaTime() - self.lastInteractionTimestamp;
  return (elapsed >= 0.0 && elapsed <= maxAgeSec);
}

- (void)setSuspendedForOverlay:(BOOL)suspended {
  if (_suspendedForOverlay == suspended) { return; }
  _suspendedForOverlay = suspended;
  if (suspended) {
    [self resetTransientState];
    [self.sink sendReleaseAll];
  } else {
    self.hudShortcutSwallowed = NO;
  }
}

- (void)stopAndReleaseAll {
  [[NSNotificationCenter defaultCenter] removeObserver:self];
  [self unbindKeyboard];
  [self clearPredictedInk];
  [self.predictLayer removeFromSuperlayer];
  self.predictLayer = nil;
  [self dismissSoftKeyboard];
  self.imeField.inputAccessoryView = nil;
  self.imePanButton = nil;
  [self.imeField removeFromSuperview];
  self.imeField = nil;
  self.hasInteractionAnchor = NO;
  self.lastInteractionNormY = 0.0;
  self.lastInteractionTimestamp = 0.0;
  [self resetTransientState];
  BOOL wasStarted = self.started;
  self.started = NO;
  [self refreshHardwareKeyboardStateAndNotify:wasStarted];
  [self.sink sendReleaseAll];
}

#pragma mark - Coordinate Normalization

- (CGPoint)normalizedPointForViewPoint:(CGPoint)pt {
  CGRect rect = self.videoRenderRect;
  if (CGRectIsEmpty(rect) || rect.size.width <= 0.0 || rect.size.height <= 0.0) {
    UIView *host = self.hostView;
    rect = (host != nil) ? host.bounds : CGRectZero;
  }
  if (CGRectIsEmpty(rect) || rect.size.width <= 0.0 || rect.size.height <= 0.0) {
    return CGPointZero;
  }
  float nx = af_clamp01((float)((pt.x - rect.origin.x) / rect.size.width));
  float ny = af_clamp01((float)((pt.y - rect.origin.y) / rect.size.height));
  return CGPointMake((CGFloat)nx, (CGFloat)ny);
}

#pragma mark - 1. Native iPadOS Trackpad & Mouse (1:1 Aligned Cursor + Continuous Scroll)

- (void)handlePointerHoverRecognizer:(UIHoverGestureRecognizer *)recognizer {
  UIView *host = self.hostView;
  if (!self.started || self.suspendedForOverlay || host == nil || self.pencilActive) return;
  UIGestureRecognizerState st = recognizer.state;
  if (st == UIGestureRecognizerStateBegan || st == UIGestureRecognizerStateChanged) {
    CGPoint pt = [recognizer locationInView:host];
    if (self->_touchInertia.bActive) {
      if (!self.hasLastPointerHoverPt) {
        self.lastPointerHoverPt = pt;
        self.hasLastPointerHoverPt = YES;
      } else if (hypot((double)(pt.x - self.lastPointerHoverPt.x),
                       (double)(pt.y - self.lastPointerHoverPt.y)) >= kAFHoverInertiaBrakePt) {
        [self stopScrollInertia];
        self.lastPointerHoverPt = pt;
      }
    } else {
      self.lastPointerHoverPt = pt;
      self.hasLastPointerHoverPt = YES;
    }
    CGPoint norm = [self normalizedPointForViewPoint:pt];
    [self.sink sendAbsoluteX:(float)norm.x y:(float)norm.y];
  }
}

- (void)scheduleDiscreteTrackpadCoast {
  [self cancelTrackpadCoastTimer];
  __weak __typeof__(self) weakSelf = self;
  self.trackpadCoastTimer = [NSTimer scheduledTimerWithTimeInterval:kAFDiscreteCoastDelaySec
                                                            repeats:NO
                                                              block:^(NSTimer *timer) {
                                                                (void)timer;
                                                                __strong __typeof__(weakSelf) s = weakSelf;
                                                                if (s == nil) return;
                                                                s.trackpadCoastTimer = nil;
                                                                if (!s.started || s.trackpadScrollSamples < 2u ||
                                                                    s->_touchInertia.bActive) {
                                                                  return;
                                                                }
                                                                [s maybeStartScrollInertiaAtMs:s.trackpadLastScrollTsMs];
                                                                s.trackpadScrollSamples = 0u;
                                                                if (!s->_touchInertia.bActive) {
                                                                  [s resetScrollAccumulator];
                                                                }
                                                              }];
}

- (void)handleTrackpadScrollRecognizer:(UIPanGestureRecognizer *)recognizer {
  UIView *host = self.hostView;
  if (!self.started || self.suspendedForOverlay || host == nil) return;
  BOOL isDiscrete = (recognizer.allowedScrollTypesMask == UIScrollTypeMaskDiscrete);
  double nowMs = CACurrentMediaTime() * 1000.0;
  UIGestureRecognizerState st = recognizer.state;
  if (st == UIGestureRecognizerStateBegan) {
    [self dismissSelectionCapsuleAnimated:YES];
    [self stopScrollInertia];
    [self resetScrollAccumulator];
    self.trackpadScrollSamples = 0u;
    self.trackpadLastScrollTsMs = nowMs;
    CGPoint loc = [recognizer locationInView:host];
    self.lastPointerHoverPt = loc;
    self.hasLastPointerHoverPt = YES;
    CGPoint norm = [self normalizedPointForViewPoint:loc];
    [self.sink sendAbsoluteX:(float)norm.x y:(float)norm.y];
    CGPoint tr = [recognizer translationInView:host];
    self.trackpadLastScroll = tr;
    if (tr.x != 0.0 || tr.y != 0.0) {
      self.trackpadScrollSamples = 1u;
      [self pushScrollVelocityDeltaX:tr.x deltaY:tr.y timestampMs:nowMs];
      [self emitScrollDeltaX:tr.x deltaY:tr.y];
    }
    return;
  }
  if (st == UIGestureRecognizerStateChanged) {
    CGPoint tr = [recognizer translationInView:host];
    CGFloat dx = tr.x - self.trackpadLastScroll.x;
    CGFloat dy = tr.y - self.trackpadLastScroll.y;
    self.trackpadLastScroll = tr;
    if (dx != 0.0 || dy != 0.0) {
      if (self->_touchInertia.bActive) {
        [self stopScrollInertia];
      }
      self.trackpadScrollSamples++;
      self.trackpadLastScrollTsMs = nowMs;
      [self pushScrollVelocityDeltaX:dx deltaY:dy timestampMs:nowMs];
      [self emitScrollDeltaX:dx deltaY:dy];
      if (isDiscrete && self.trackpadScrollSamples >= 2u) {
        [self scheduleDiscreteTrackpadCoast];
      }
    }
    return;
  }
  if (st == UIGestureRecognizerStateEnded) {
    [self cancelTrackpadCoastTimer];
    self.lastPointerHoverPt = [recognizer locationInView:host];
    self.hasLastPointerHoverPt = YES;
    if (!self->_touchInertia.bActive && self.trackpadScrollSamples >= 2u) {
      double pauseMax = isDiscrete ? kAFTrackpadDiscPauseMaxMs : kAFTrackpadContPauseMaxMs;
      if ((nowMs - self.trackpadLastScrollTsMs) <= pauseMax) {
        [self maybeStartScrollInertiaAtMs:self.trackpadLastScrollTsMs];
      } else {
        [self stopScrollInertia];
      }
    }
    self.trackpadScrollSamples = 0u;
    if (!self->_touchInertia.bActive) {
      [self resetScrollAccumulator];
    }
    return;
  }
  [self cancelTrackpadCoastTimer];
  if (!isDiscrete || !self->_touchInertia.bActive) {
    [self stopScrollInertia];
    [self resetScrollAccumulator];
  }
  self.trackpadScrollSamples = 0u;
}

- (void)sendZoomKeySteps:(int32_t)steps {
  if (steps == 0) { return; }
  [self.sink sendZoomSteps:steps];
}

- (void)handleTrackpadPinchRecognizer:(UIPinchGestureRecognizer *)recognizer {
  if (!self.started || self.suspendedForOverlay || self.twoFingerActive || self.pencilActive) return;
  [self stopScrollInertia];
  if (recognizer.state == UIGestureRecognizerStateBegan) {
    self.pinchAnchorScale = 1.0f;
    return;
  }
  if (recognizer.state != UIGestureRecognizerStateChanged) {
    self.pinchAnchorScale = 1.0f;
    return;
  }
  float anchor = self.pinchAnchorScale;
  int32_t steps = af_touch_pinch_eval_steps(&anchor, (float)recognizer.scale);
  self.pinchAnchorScale = anchor;
  if (steps != 0) {
    [self sendZoomKeySteps:steps];
  }
}

- (void)handleIndirectBegan:(UITouch *)touch event:(nullable UIEvent *)event {
  UIView *host = self.hostView;
  if (host == nil) return;
  if (self.indirectTouch != nil && self.indirectTouch != touch) {
    CGPoint prev = self.indirectLastNorm;
    [self.sink sendMouseButton:self.indirectBtn down:NO hasAbs:YES nx:(float)prev.x ny:(float)prev.y];
  }
  CGPoint norm = [self normalizedPointForViewPoint:[touch locationInView:host]];
  uint8_t btn = 0u;
  if (event != nil && ((event.buttonMask & UIEventButtonMaskSecondary) != 0)) {
    btn = 1u;
  }
  self.indirectTouch = touch;
  self.indirectBtn = btn;
  self.indirectLastNorm = norm;
  [self recordInteractionAnchorAtNormPoint:norm];
  [self.sink sendMouseButton:btn down:YES hasAbs:YES nx:(float)norm.x ny:(float)norm.y];
}

- (void)handleIndirectMoved:(UITouch *)touch {
  UIView *host = self.hostView;
  if (host == nil || self.indirectTouch != touch) return;
  CGPoint norm = [self normalizedPointForViewPoint:[touch locationInView:host]];
  self.indirectLastNorm = norm;
  [self.sink sendAbsoluteX:(float)norm.x y:(float)norm.y];
}

- (void)handleIndirectEnded:(UITouch *)touch {
  UIView *host = self.hostView;
  if (self.indirectTouch != touch) return;
  CGPoint norm = (host != nil) ? [self normalizedPointForViewPoint:[touch locationInView:host]]
                               : self.indirectLastNorm;
  [self recordInteractionAnchorAtNormPoint:norm];
  [self.sink sendMouseButton:self.indirectBtn down:NO hasAbs:YES nx:(float)norm.x ny:(float)norm.y];
  self.indirectTouch = nil;
}

#pragma mark - 2. Hardware Keyboard (GCKeyboard)

- (void)handleKeyboardDidConnect:(NSNotification *)note {
  GCKeyboard *kb = [note.object isKindOfClass:[GCKeyboard class]]
                       ? (GCKeyboard *)note.object
                       : [GCKeyboard coalescedKeyboard];
  if (kb != nil) [self bindKeyboard:kb];
  [self refreshHardwareKeyboardStateAndNotify:YES];
}

- (void)handleKeyboardDidDisconnect:(NSNotification *)note {
  if (note.object == self.boundKeyboard || [GCKeyboard coalescedKeyboard] == nil) {
    [self unbindKeyboard];
  }
  [self refreshHardwareKeyboardStateAndNotify:YES];
}

- (void)bindKeyboard:(GCKeyboard *)keyboard {
  if (keyboard == nil) return;
  if (self.boundKeyboard == keyboard && keyboard.keyboardInput.keyChangedHandler != nil) return;
  [self unbindKeyboard];
  GCKeyboardInput *ki = keyboard.keyboardInput;
  if (ki == nil) return;

  __weak __typeof__(self) weakSelf = self;
  self.hudShortcutSwallowed = NO;
  ki.keyChangedHandler =
      ^(GCKeyboardInput *kbInput, GCDeviceButtonInput *key, GCKeyCode keyCode, BOOL pressed) {
        (void)key;
        __strong __typeof__(weakSelf) s = weakSelf;
        if (s == nil || !s.started) return;
        if (keyCode <= 0 || keyCode > (GCKeyCode)UINT16_MAX) return;
        uint16_t hid = (uint16_t)keyCode;
        /* Local shortcut: Cmd+Shift+H (primary) or Ctrl+Cmd+G / Ctrl+Alt+G toggles HUD visibility */
        if (hid == 0x0Bu || hid == 0x0Au) {
          BOOL ctrl = [kbInput buttonForKeyCode:GCKeyCodeLeftControl].pressed ||
                      [kbInput buttonForKeyCode:GCKeyCodeRightControl].pressed;
          BOOL shift = [kbInput buttonForKeyCode:GCKeyCodeLeftShift].pressed ||
                       [kbInput buttonForKeyCode:GCKeyCodeRightShift].pressed;
          BOOL alt = [kbInput buttonForKeyCode:GCKeyCodeLeftAlt].pressed ||
                     [kbInput buttonForKeyCode:GCKeyCodeRightAlt].pressed;
          BOOL cmd = [kbInput buttonForKeyCode:GCKeyCodeLeftGUI].pressed ||
                     [kbInput buttonForKeyCode:GCKeyCodeRightGUI].pressed;
          if (pressed && AFIsHudToggleShortcut(hid, ctrl, shift, alt, cmd)) {
            s.hudShortcutSwallowed = YES;
            [s.sink sendReleaseAll];
            [s dispatchOnMain:^{
              if ([s.delegate respondsToSelector:@selector(streamInputDidRequestToggleHud:)]) {
                [s.delegate streamInputDidRequestToggleHud:s];
              }
            }];
            return;
          }
          if (!pressed && s.hudShortcutSwallowed) {
            s.hudShortcutSwallowed = NO;
            return;
          }
        }
        if (s.suspendedForOverlay) {
          if (pressed && hid == 0x29u) {
            [s dispatchOnMain:^{
              if ([s.delegate respondsToSelector:@selector(streamInputDidRequestCloseOverlay:)]) {
                [s.delegate streamInputDidRequestCloseOverlay:s];
              }
            }];
          }
          return;
        }
        [s.sink sendKeyHidUsage:hid down:pressed];
      };
  self.boundKeyboard = keyboard;
}

- (void)unbindKeyboard {
  if (self.boundKeyboard != nil) {
    self.boundKeyboard.keyboardInput.keyChangedHandler = nil;
    self.boundKeyboard = nil;
  }
}

- (void)refreshHardwareKeyboardStateAndNotify:(BOOL)notify {
  BOOL attached = self.started && (self.boundKeyboard != nil);
  if (self.hardwareKeyboardAttached == attached) return;
  self.hardwareKeyboardAttached = attached;
  if (!attached && !notify) return;
  __weak __typeof__(self) weakSelf = self;
  [self dispatchOnMain:^{
    __strong __typeof__(weakSelf) s = weakSelf;
    if (s == nil) return;
    if (attached) [s dismissSoftKeyboard];
    if (notify) [s.delegate streamInput:s hardwareKeyboardChanged:attached];
  }];
}

#pragma mark - 3. Direct Touch & 4. Apple Pencil Dispatch

- (void)handleTouchesBegan:(NSSet<UITouch *> *)touches withEvent:(nullable UIEvent *)event {
  if (!self.started || self.suspendedForOverlay) return;
  [self dismissSelectionCapsuleAnimated:YES];
  double inertiaSpeed = self->_touchInertia.bActive
                            ? hypot((double)self->_touchInertia.fVx, (double)self->_touchInertia.fVy)
                            : 0.0;
  BOOL brakedInertia = (inertiaSpeed >= (double)AF_TOUCH_INERTIA_BRAKE_SPEED) ? YES : NO;
  [self stopScrollInertia];
  NSMutableSet<UITouch *> *directSet = [NSMutableSet set];
  for (UITouch *touch in touches) {
    if (touch.type == UITouchTypePencil) {
      [self handlePencilBegan:touch event:event];
    } else if (touch.type == UITouchTypeIndirectPointer) {
      [self handleIndirectBegan:touch event:event];
    } else if (touch.type == UITouchTypeDirect) {
      [directSet addObject:touch];
    }
  }
  if (directSet.count > 0u) [self handleDirectTouchesBegan:directSet brakedInertia:brakedInertia];
}

- (void)handleTouchesMoved:(NSSet<UITouch *> *)touches withEvent:(nullable UIEvent *)event {
  if (!self.started || self.suspendedForOverlay) return;
  NSMutableSet<UITouch *> *directSet = [NSMutableSet set];
  for (UITouch *touch in touches) {
    if (touch.type == UITouchTypePencil) {
      [self handlePencilMoved:touch event:event];
    } else if (touch.type == UITouchTypeIndirectPointer) {
      [self handleIndirectMoved:touch];
    } else if (touch.type == UITouchTypeDirect) {
      [directSet addObject:touch];
    }
  }
  if (directSet.count > 0u) [self handleDirectTouchesMoved:directSet withEvent:event];
}

- (void)handleTouchesFinished:(NSSet<UITouch *> *)touches
                        event:(nullable UIEvent *)event
                    cancelled:(BOOL)cancelled {
  if (!self.started || self.suspendedForOverlay) return;
  NSUInteger prevAnchorSeq = _anchorSeq;
  NSMutableSet<UITouch *> *directSet = [NSMutableSet set];
  for (UITouch *touch in touches) {
    if (touch.type == UITouchTypePencil) {
      [self handlePencilEnded:touch event:event cancelled:cancelled];
    } else if (touch.type == UITouchTypeIndirectPointer) {
      [self handleIndirectEnded:touch];
    } else if (touch.type == UITouchTypeDirect) {
      [directSet addObject:touch];
    }
  }
  if (directSet.count > 0u) [self handleDirectTouchesEnded:directSet cancelled:cancelled];
  if (!cancelled && _anchorSeq != prevAnchorSeq &&
      [self.delegate respondsToSelector:@selector(streamInputDidUpdateInteractionAnchor:)]) {
    [self.delegate streamInputDidUpdateInteractionAnchor:self];
  }
}

- (void)handleTouchesEnded:(NSSet<UITouch *> *)touches withEvent:(nullable UIEvent *)event {
  [self handleTouchesFinished:touches event:event cancelled:NO];
}

- (void)handleTouchesCancelled:(NSSet<UITouch *> *)touches withEvent:(nullable UIEvent *)event {
  [self handleTouchesFinished:touches event:event cancelled:YES];
}

#pragma mark - 4. Apple Pencil (240Hz Coalesced + Hover + 120ms Predicted Ink)

- (void)sendPencilSample:(UITouch *)touch phase:(uint8_t)phase {
  UIView *host = self.hostView;
  if (host == nil) { return; }
  CGPoint pt = [touch locationInView:host];
  self.lastPencilViewPoint = pt;
  CGPoint norm = [self normalizedPointForViewPoint:pt];
  if (phase == (uint8_t)AF_PENCIL_DOWN || phase == (uint8_t)AF_PENCIL_UP) {
    [self recordInteractionAnchorAtNormPoint:norm];
  }
  float pressure = (touch.maximumPossibleForce > 0.0)
                       ? af_clamp01((float)(touch.force / touch.maximumPossibleForce))
                       : 0.5f;
  float tiltX = 0.0f;
  float tiltY = 0.0f;
  af_compute_tilt(touch.altitudeAngle, [touch azimuthUnitVectorInView:host], &tiltX, &tiltY);
  [self.sink sendPencilPhase:phase nx:(float)norm.x ny:(float)norm.y
                    pressure:pressure tiltX:tiltX tiltY:tiltY];
}

- (void)handlePencilBegan:(UITouch *)touch event:(nullable UIEvent *)event {
  [self stopScrollInertia];
  [self releaseFingerGestureAndClearTapHistory];
  [self cancelAllNativeTouches];
  [self dismissSelectionCapsuleAnimated:YES];
  self.twoFingerActive = NO;
  memset(&self->_twoFinger, 0, sizeof(self->_twoFinger));
  [self resetScrollAccumulator];
  self.pencilActive = YES;
  [self clearPredictedInk];
  NSArray<UITouch *> *coalesced = (event != nil) ? [event coalescedTouchesForTouch:touch] : nil;
  if (coalesced.count == 0u) {
    [self sendPencilSample:touch phase:(uint8_t)AF_PENCIL_DOWN];
    return;
  }
  for (NSUInteger i = 0u; i < coalesced.count; i++) {
    uint8_t phase = (i == 0u) ? (uint8_t)AF_PENCIL_DOWN : (uint8_t)AF_PENCIL_MOVE;
    [self sendPencilSample:coalesced[i] phase:phase];
  }
}

- (void)handlePencilMoved:(UITouch *)touch event:(nullable UIEvent *)event {
  [self clearPredictedInk];
  NSArray<UITouch *> *coalesced = (event != nil) ? [event coalescedTouchesForTouch:touch] : nil;
  if (coalesced.count == 0u) {
    [self sendPencilSample:touch phase:(uint8_t)AF_PENCIL_MOVE];
  } else {
    for (UITouch *sample in coalesced) {
      [self sendPencilSample:sample phase:(uint8_t)AF_PENCIL_MOVE];
    }
  }
  NSArray<UITouch *> *predicted = (event != nil) ? [event predictedTouchesForTouch:touch] : nil;
  if (predicted.count > 0u) [self renderPredictedTouches:predicted];
}

- (void)handlePencilEnded:(UITouch *)touch
                    event:(nullable UIEvent *)event
                cancelled:(BOOL)cancelled {
  [self clearPredictedInk];
  if (!self.pencilActive) return;
  if (cancelled) {
    [self sendPencilSample:touch phase:(uint8_t)AF_PENCIL_CANCEL];
    self.pencilActive = NO;
    return;
  }
  NSArray<UITouch *> *coalesced = (event != nil) ? [event coalescedTouchesForTouch:touch] : nil;
  if (coalesced.count <= 1u) {
    [self sendPencilSample:touch phase:(uint8_t)AF_PENCIL_UP];
  } else {
    NSUInteger lastIdx = coalesced.count - 1u;
    for (NSUInteger i = 0u; i <= lastIdx; i++) {
      uint8_t phase = (i == lastIdx) ? (uint8_t)AF_PENCIL_UP : (uint8_t)AF_PENCIL_MOVE;
      [self sendPencilSample:coalesced[i] phase:phase];
    }
  }
  self.pencilActive = NO;
}

- (void)handleHoverRecognizer:(UIHoverGestureRecognizer *)recognizer {
  UIView *host = self.hostView;
  if (!self.started || self.suspendedForOverlay || host == nil || self.pencilActive) return;
  UIGestureRecognizerState st = recognizer.state;
  CGPoint norm = [self normalizedPointForViewPoint:[recognizer locationInView:host]];
  float tiltX = 0.0f;
  float tiltY = 0.0f;
  af_compute_tilt(recognizer.altitudeAngle, [recognizer azimuthUnitVectorInView:host], &tiltX, &tiltY);

  if (st == UIGestureRecognizerStateBegan || st == UIGestureRecognizerStateChanged) {
    [self stopScrollInertia];
    [self.sink sendPencilPhase:(uint8_t)AF_PENCIL_HOVER nx:(float)norm.x ny:(float)norm.y
                      pressure:0.0f tiltX:tiltX tiltY:tiltY];
  } else if (st == UIGestureRecognizerStateEnded || st == UIGestureRecognizerStateCancelled) {
    [self.sink sendPencilPhase:(uint8_t)AF_PENCIL_CANCEL nx:(float)norm.x ny:(float)norm.y
                      pressure:0.0f tiltX:tiltX tiltY:tiltY];
  }
}

- (void)ensurePredictLayer {
  UIView *host = self.hostView;
  if (host == nil || self.predictLayer != nil) return;
  CAShapeLayer *layer = [CAShapeLayer layer];
  layer.frame = host.bounds;
  layer.fillColor = [UIColor clearColor].CGColor;
  layer.strokeColor = [UIColor colorWithRed:0.20 green:0.56 blue:1.0 alpha:0.42].CGColor;
  layer.lineWidth = 2.0;
  layer.lineCap = kCALineCapRound;
  layer.lineJoin = kCALineJoinRound;
  layer.actions = @{
    @"path" : [NSNull null],
    @"opacity" : [NSNull null],
    @"bounds" : [NSNull null],
    @"position" : [NSNull null],
    @"frame" : [NSNull null],
  };
  [host.layer addSublayer:layer];
  self.predictLayer = layer;
}

- (void)renderPredictedTouches:(NSArray<UITouch *> *)predicted {
  UIView *host = self.hostView;
  if (host == nil || predicted.count == 0u) return;
  [self ensurePredictLayer];
  self.predictLayer.frame = host.bounds;

  CGMutablePathRef path = CGPathCreateMutable();
  if (path == NULL) return;
  CGPathMoveToPoint(path, NULL, self.lastPencilViewPoint.x, self.lastPencilViewPoint.y);
  for (UITouch *ptTouch in predicted) {
    CGPoint p = [ptTouch locationInView:host];
    CGPathAddLineToPoint(path, NULL, p.x, p.y);
  }
  self.predictLayer.path = path;
  CGPathRelease(path);

  [self.predictClearTimer invalidate];
  __weak __typeof__(self) weakSelf = self;
  self.predictClearTimer = [NSTimer scheduledTimerWithTimeInterval:kAFPredictDecaySec
                                                           repeats:NO
                                                             block:^(NSTimer *timer) {
                                                               (void)timer;
                                                               [weakSelf clearPredictedInk];
                                                             }];
}

- (void)clearPredictedInk {
  [self.predictClearTimer invalidate];
  self.predictClearTimer = nil;
  if (self.predictLayer != nil) self.predictLayer.path = NULL;
}

@end

#endif /* TARGET_OS_IPHONE */
