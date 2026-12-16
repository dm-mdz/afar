/**
 ******************************************************************************
 * @file    AFStreamInputInternal.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AFStreamInput 内部状态扩展与软键盘/IME/触控分类声明（iOS 专用）。
 ******************************************************************************
 */

#ifndef AF_STREAM_INPUT_INTERNAL_H
#define AF_STREAM_INPUT_INTERNAL_H

#import "AFStreamInput.h"

#if TARGET_OS_IPHONE

#import <GameController/GameController.h>
#import <QuartzCore/QuartzCore.h>
#import "../core/af_ipad_touch.h"

NS_ASSUME_NONNULL_BEGIN

@interface AFStreamInput () <UITextFieldDelegate> {
@package
  af_touch_vel_t _touchVel;
  af_touch_inertia_t _touchInertia;
  af_two_finger_state_t _twoFinger;
  UITouch *_nativeTouchSlots[AF_DP_TOUCH_MAX_CONTACTS];
  CGPoint _nativeTouchLastNorm[AF_DP_TOUCH_MAX_CONTACTS];
}

@property (nonatomic, strong) id<AFStreamInputSink> sink;
@property (nonatomic, weak, nullable) UIView *hostView;
@property (nonatomic, assign, readwrite) BOOL hardwareKeyboardAttached;
@property (nonatomic, assign, readwrite) BOOL hardwareMouseAttached;
@property (nonatomic, assign) BOOL started;

/* Hardware keyboard & native iPadOS trackpad/pointer state */
@property (nonatomic, strong, nullable) GCKeyboard *boundKeyboard;
@property (nonatomic, assign) BOOL hudShortcutSwallowed;
@property (nonatomic, strong, nullable) UITouch *indirectTouch;
@property (nonatomic, assign) uint8_t indirectBtn;
@property (nonatomic, assign) CGPoint indirectLastNorm;
@property (nonatomic, assign) CGPoint trackpadLastScroll;
@property (nonatomic, assign) NSUInteger trackpadScrollSamples;
@property (nonatomic, assign) double trackpadLastScrollTsMs;
@property (nonatomic, strong, nullable) NSTimer *trackpadCoastTimer;
@property (nonatomic, assign) CGPoint lastPointerHoverPt;
@property (nonatomic, assign) BOOL hasLastPointerHoverPt;
@property (nonatomic, assign) float pinchAnchorScale;

/* Shared scroll fractional accumulator + inertia (direct touch & trackpad) */
@property (nonatomic, assign) float scrollRemX;
@property (nonatomic, assign) float scrollRemY;
@property (nonatomic, strong, nullable) CADisplayLink *inertiaDisplayLink;

/* Direct finger touch state (tap / scroll + inertia / long-press right-click / tap-and-drag / 2-finger) */
@property (nonatomic, strong) NSMutableSet<UITouch *> *directTouches;
@property (nonatomic, strong) AFDirectFingerStateMachine *fingerFSM;
@property (nonatomic, assign) CGPoint singleFingerStartPt;
@property (nonatomic, assign) CGPoint singleFingerLastPt;
@property (nonatomic, assign) CGPoint singleFingerLastNorm;
@property (nonatomic, strong, nullable) NSTimer *fingerLongPressTimer;
@property (nonatomic, assign) BOOL twoFingerActive;
@property (nonatomic, assign) NSTimeInterval twoFingerStartTime;

/* Mac-host hold charge ring (0.30s..0.90s) & floating post-selection capsule */
@property (nonatomic, strong, nullable) NSTimer *holdRingDelayTimer;
@property (nonatomic, strong, nullable) CAShapeLayer *holdRingTrackLayer;
@property (nonatomic, strong, nullable) CAShapeLayer *holdRingFillLayer;
@property (nonatomic, strong, nullable) UIView *selectionCapsuleView;
@property (nonatomic, strong, nullable) NSTimer *selectionCapsuleTimer;
@property (nonatomic, assign) CGPoint selectionCapsuleNorm;

/* Apple Pencil & 120ms local predicted ink overlay */
@property (nonatomic, assign) BOOL pencilActive;
@property (nonatomic, assign) CGPoint lastPencilViewPoint;
@property (nonatomic, strong, nullable) CAShapeLayer *predictLayer;
@property (nonatomic, strong, nullable) NSTimer *predictClearTimer;

/* Hidden native UITextField for Chinese IME / soft keyboard */
@property (nonatomic, strong, nullable) UITextField *imeField;
@property (nonatomic, strong, nullable) UIButton *imePanButton;
@property (nonatomic, assign) BOOL imeResetting;

/* Recent remote-desktop interaction focus anchor */
@property (nonatomic, assign, readwrite) CGFloat lastInteractionNormY;
@property (nonatomic, assign, readwrite) NSTimeInterval lastInteractionTimestamp;
@property (nonatomic, assign) BOOL hasInteractionAnchor;

- (CGPoint)normalizedPointForViewPoint:(CGPoint)pt;
- (void)recordInteractionAnchorAtNormPoint:(CGPoint)norm;
- (void)cancelFingerLongPressTimer;
- (void)releaseFingerGestureAndClearTapHistory;
- (void)cancelTrackpadCoastTimer;
- (void)sendZoomKeySteps:(int32_t)steps;

@end

@interface AFStreamInput (Touch)
- (void)resetScrollAccumulator;
- (void)emitScrollDeltaX:(CGFloat)dx deltaY:(CGFloat)dy;
- (void)pushScrollVelocityDeltaX:(CGFloat)dx deltaY:(CGFloat)dy timestampMs:(double)tsMs;
- (void)maybeStartScrollInertia;
- (void)maybeStartScrollInertiaAtMs:(double)evalMs;
- (void)stopScrollInertia;
- (void)handleScrollInertiaTick:(CADisplayLink *)link;
- (void)handleDirectTouchesBegan:(NSSet<UITouch *> *)touches brakedInertia:(BOOL)brakedInertia;
- (void)handleDirectTouchesMoved:(NSSet<UITouch *> *)touches withEvent:(nullable UIEvent *)event;
- (void)handleDirectTouchesEnded:(NSSet<UITouch *> *)touches cancelled:(BOOL)cancelled;
- (void)cancelAllNativeTouches;
@end

@interface AFStreamInput (TouchRing)
- (void)scheduleHoldRingAtPoint:(CGPoint)pt;
- (void)completeHoldRingAtPoint:(CGPoint)pt;
- (void)clearHoldRing;
- (void)showSelectionCapsuleAtViewPoint:(CGPoint)pt normPoint:(CGPoint)norm;
- (void)dismissSelectionCapsuleAnimated:(BOOL)animated;
@end

@interface AFStreamInput (Ime)
- (void)ensureImeField;
- (void)resetImeSentinel;
- (void)imeToggleSoftKeyboard;
- (void)imeDismissSoftKeyboard;
- (void)imeUpdatePanButtonShifted:(BOOL)shifted;
- (void)imeRefreshLocalizedUI;
- (void)sendUtf8TextChunked:(NSString *)text;
- (nullable UIImage *)extractIpadPasteboardImage:(UIPasteboard *)pb;
@end

NS_ASSUME_NONNULL_END

#endif /* TARGET_OS_IPHONE */

#endif /* AF_STREAM_INPUT_INTERNAL_H */
