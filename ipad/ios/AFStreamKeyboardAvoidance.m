/**
 ******************************************************************************
 * @file    AFStreamKeyboardAvoidance.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 直连全屏软键盘通知监听与上中下分区平移避让引擎实现。
 ******************************************************************************
 */

#import "AFStreamKeyboardAvoidance.h"

#if TARGET_OS_IPHONE

#import "AFStreamTypes.h"
#include <math.h>

static const UIViewAnimationOptions kAFKbAnimOpts =
    UIViewAnimationOptionBeginFromCurrentState | UIViewAnimationOptionAllowUserInteraction;
static const NSTimeInterval kAFKbAnchorMaxAgeSec = 60.0;

@interface AFStreamKeyboardAvoidance ()
@property (nonatomic, weak) UIView *hostView;
@property (nonatomic, weak) UIView *videoHostView;
@property (nonatomic, weak) AFStreamInput *input;
@property (nonatomic, assign, readwrite) CGFloat currentShiftY;
@property (nonatomic, assign, readwrite) BOOL keyboardVisible;
@property (nonatomic, assign) CGFloat keyboardTopY;
@property (nonatomic, assign) AFKeyboardPanMode panMode;
@property (nonatomic, assign) BOOL observing;
@end

@implementation AFStreamKeyboardAvoidance

- (instancetype)initWithHostView:(UIView *)hostView
                   videoHostView:(UIView *)videoHostView
                           input:(AFStreamInput *)input {
  self = [super init];
  if (self != nil) {
    _hostView = hostView;
    _videoHostView = videoHostView;
    _input = input;
    _panMode = AFKeyboardPanAuto;
  }
  return self;
}

- (void)dealloc {
  [self stopObserving];
}

- (BOOL)isAvoidanceAllowed {
  BOOL (^pred)(void) = self.canAvoidPredicate;
  return (pred != nil) ? pred() : YES;
}

- (void)startObserving {
  if (self.observing) { return; }
  self.observing = YES;
  NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
  [nc addObserver:self selector:@selector(handleKeyboardWillChangeFrame:)
             name:UIKeyboardWillChangeFrameNotification object:nil];
  [nc addObserver:self selector:@selector(handleKeyboardDidChangeFrame:)
             name:UIKeyboardDidChangeFrameNotification object:nil];
  [nc addObserver:self selector:@selector(handleKeyboardWillHide:)
             name:UIKeyboardWillHideNotification object:nil];
}

- (void)stopObserving {
  if (!self.observing) { return; }
  self.observing = NO;
  NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
  [nc removeObserver:self name:UIKeyboardWillChangeFrameNotification object:nil];
  [nc removeObserver:self name:UIKeyboardDidChangeFrameNotification object:nil];
  [nc removeObserver:self name:UIKeyboardWillHideNotification object:nil];
}

- (void)syncVideoHostFrame {
  UIView *host = self.hostView;
  UIView *video = self.videoHostView;
  if (host == nil || video == nil) { return; }
  CGRect b = host.bounds;
  video.frame = CGRectMake(0.0, -self.currentShiftY, b.size.width, b.size.height);
}

- (void)handleKeyboardWillChangeFrame:(NSNotification *)note {
  [self updateKeyboardFromNotification:note defaultDuration:0.25];
}

- (void)handleKeyboardDidChangeFrame:(NSNotification *)note {
  [self updateKeyboardFromNotification:note defaultDuration:0.18];
}

- (void)updateKeyboardFromNotification:(NSNotification *)note defaultDuration:(NSTimeInterval)defaultDur {
  UIView *host = self.hostView;
  if (host == nil || host.window == nil || ![self isAvoidanceAllowed]) { return; }
  NSDictionary *info = note.userInfo;
  NSValue *frameVal = info[UIKeyboardFrameEndUserInfoKey];
  if (frameVal == nil) { return; }
  CGRect endScreen = [frameVal CGRectValue];
  UIScreen *scr = host.window.windowScene.screen;
  CGRect local = (scr != nil)
      ? [scr.coordinateSpace convertRect:endScreen toCoordinateSpace:host]
      : [host convertRect:endScreen fromView:nil];
  CGRect b = host.bounds;
  CGRect inter = CGRectIntersection(b, local);
  BOOL hasInter = (!CGRectIsNull(inter) && !CGRectIsEmpty(inter));
  /* Avoid docked full-width/split/IME keyboards; ignore compact floating or mid-screen undocked keyboards. */
  BOOL docked = hasInter && AFIsDockedKeyboardFrame((double)b.size.width,
                                                    (double)b.size.height,
                                                    (double)inter.size.width,
                                                    (double)inter.size.height,
                                                    (double)CGRectGetMaxY(inter));
  BOOL wasVisible = self.keyboardVisible;
  self.keyboardVisible = docked;
  self.keyboardTopY = docked ? CGRectGetMinY(inter) : b.size.height;
  if (!docked || !wasVisible) {
    self.panMode = AFKeyboardPanAuto;
  }
  NSTimeInterval dur = [info[UIKeyboardAnimationDurationUserInfoKey] doubleValue];
  if (dur <= 0.0 || !isfinite(dur)) { dur = defaultDur; }
  UIViewAnimationCurve curve = (UIViewAnimationCurve)[info[UIKeyboardAnimationCurveUserInfoKey] integerValue];
  [self applyAnimated:YES duration:dur curve:curve];
}

- (void)handleKeyboardWillHide:(NSNotification *)note {
  UIView *host = self.hostView;
  if (host == nil) { return; }
  NSDictionary *info = note.userInfo;
  NSTimeInterval dur = [info[UIKeyboardAnimationDurationUserInfoKey] doubleValue];
  if (dur <= 0.0 || !isfinite(dur)) { dur = 0.22; }
  UIViewAnimationCurve curve = (UIViewAnimationCurve)[info[UIKeyboardAnimationCurveUserInfoKey] integerValue];
  self.keyboardVisible = NO;
  self.keyboardTopY = host.bounds.size.height;
  self.panMode = AFKeyboardPanAuto;
  [self applyAnimated:[self isAvoidanceAllowed] duration:dur curve:curve];
}

- (void)applyAnimated:(BOOL)animated duration:(NSTimeInterval)duration curve:(UIViewAnimationCurve)curve {
  UIView *host = self.hostView;
  UIView *video = self.videoHostView;
  AFStreamInput *inp = self.input;
  if (host == nil || video == nil) { return; }
  CGRect b = host.bounds;
  double viewH = (double)b.size.height;
  double shift = 0.0;
  if (self.keyboardVisible && [self isAvoidanceAllowed] && inp != nil) {
    CGRect vr = inp.videoRenderRect;
    double anchorY = (!CGRectIsEmpty(vr) && vr.size.height > 0.0)
        ? ((double)vr.origin.y + (double)inp.lastInteractionNormY * (double)vr.size.height)
        : ((double)inp.lastInteractionNormY * viewH);
    BOOL hasAnchor = [inp hasRecentInteractionWithin:kAFKbAnchorMaxAgeSec] ||
                     (self.currentShiftY > 1.0 && inp.hasInteractionAnchor);
    shift = AFComputeKeyboardAvoidanceShiftY(viewH,
                                             (double)self.keyboardTopY,
                                             anchorY,
                                             hasAnchor,
                                             kAFKeyboardAvoidanceDefaultMarginPt,
                                             self.panMode);
  }
  if (fabs(shift - (double)self.currentShiftY) < 0.5 &&
      fabs((double)video.frame.origin.y + (double)self.currentShiftY) < 0.5 &&
      fabs((double)(video.frame.size.width - b.size.width)) < 0.5 &&
      fabs((double)(video.frame.size.height - b.size.height)) < 0.5) {
    [inp updateImePanButtonShifted:(self.currentShiftY > 1.0)];
    return;
  }
  self.currentShiftY = (CGFloat)shift;
  [inp updateImePanButtonShifted:(shift > 1.0)];
  CGRect targetFrame = CGRectMake(0.0, -self.currentShiftY, b.size.width, b.size.height);
  if (CGRectEqualToRect(video.frame, targetFrame)) { return; }
  if (animated && duration > 0.0) {
    NSUInteger rawCurve = (NSUInteger)((curve >= 0) ? curve : 0);
    UIViewAnimationOptions opts = (UIViewAnimationOptions)((rawCurve & 0x7u) << 16) | kAFKbAnimOpts;
    [UIView animateWithDuration:duration delay:0.0 options:opts
                     animations:^{ video.frame = targetFrame; }
                     completion:nil];
  } else {
    video.frame = targetFrame;
  }
}

- (void)handleInteractionAnchorUpdated {
  if (!self.keyboardVisible || self.panMode != AFKeyboardPanAuto || ![self isAvoidanceAllowed]) {
    return;
  }
  [self applyAnimated:YES duration:0.18 curve:UIViewAnimationCurveEaseOut];
}

- (void)resetAnimated:(BOOL)animated {
  UIView *host = self.hostView;
  self.keyboardVisible = NO;
  self.keyboardTopY = (host != nil) ? host.bounds.size.height : 0.0;
  self.panMode = AFKeyboardPanAuto;
  [self applyAnimated:animated duration:0.22 curve:UIViewAnimationCurveEaseInOut];
}

- (void)toggleManualPan {
  if (![self isAvoidanceAllowed] || !self.keyboardVisible) { return; }
  self.panMode = (self.currentShiftY > 1.0) ? AFKeyboardPanForceReset : AFKeyboardPanForceUp;
  [self applyAnimated:YES duration:0.22 curve:UIViewAnimationCurveEaseInOut];
}

@end

#endif /* TARGET_OS_IPHONE */
