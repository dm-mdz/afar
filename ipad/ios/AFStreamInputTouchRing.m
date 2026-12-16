/**
 ******************************************************************************
 * @file    AFStreamInputTouchRing.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Mac 宿主机触控 0.30s..0.90s 液态蓄力细环与松手轻浮 [ 复制 | 右键 ] 胶囊实现。
 ******************************************************************************
 */

#import "AFStreamInputInternal.h"

#if TARGET_OS_IPHONE

#include <math.h>

static const CGFloat kAFRingRadiusPt = 26.0;
static const CGFloat kAFRingLineWidthPt = 2.5;
static const NSTimeInterval kAFCapsuleAutoDismissSec = 2.5;

static UIColor *AFRingYellow(CGFloat a) {
  return [UIColor colorWithRed:1.0 green:228.0 / 255.0 blue:92.0 / 255.0 alpha:a];
}

static void AFRingHapticLight(void) {
  if ([NSThread isMainThread]) {
    UIImpactFeedbackGenerator *g = [[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleLight];
    [g impactOccurred];
  }
}

static UIBezierPath *AFMakeRingPath(CGFloat radius) {
  return [UIBezierPath bezierPathWithArcCenter:CGPointZero
                                        radius:radius
                                    startAngle:(CGFloat)(-M_PI_2)
                                      endAngle:(CGFloat)(1.5 * M_PI)
                                     clockwise:YES];
}

@implementation AFStreamInput (TouchRing)

#pragma mark - 0.30s..0.90s Liquid Charge Ring

- (void)scheduleHoldRingAtPoint:(CGPoint)pt {
  (void)pt;
  [self clearHoldRing];
  if (!self.started || self.nativeTouchEnabled || self.suspendedForOverlay) { return; }
  __weak __typeof__(self) weakSelf = self;
  self.holdRingDelayTimer = [NSTimer scheduledTimerWithTimeInterval:kAFFingerHoldRingDelaySec
                                                            repeats:NO
                                                              block:^(NSTimer *timer) {
                                                                (void)timer;
                                                                __strong __typeof__(weakSelf) s = weakSelf;
                                                                if (s == nil || !s.started || s.suspendedForOverlay ||
                                                                    s.nativeTouchEnabled ||
                                                                    s.fingerFSM.state != AFFingerPending) {
                                                                  return;
                                                                }
                                                                s.holdRingDelayTimer = nil;
                                                                [s showHoldRingChargingAtPoint:s.singleFingerLastPt];
                                                              }];
}

- (void)ensureRingLayersAtPoint:(CGPoint)pt {
  UIView *host = self.hostView;
  if (host == nil) { return; }
  UIBezierPath *circle = AFMakeRingPath(kAFRingRadiusPt);
  if (self.holdRingTrackLayer == nil) {
    CAShapeLayer *track = [CAShapeLayer layer];
    track.path = circle.CGPath;
    track.fillColor = [UIColor clearColor].CGColor;
    track.strokeColor = [UIColor colorWithWhite:1.0 alpha:0.24].CGColor;
    track.lineWidth = kAFRingLineWidthPt;
    track.shadowColor = [UIColor blackColor].CGColor;
    track.shadowOpacity = 0.35f;
    track.shadowRadius = 4.0;
    track.shadowOffset = CGSizeZero;
    [host.layer addSublayer:track];
    self.holdRingTrackLayer = track;
  }
  if (self.holdRingFillLayer == nil) {
    CAShapeLayer *fill = [CAShapeLayer layer];
    fill.path = circle.CGPath;
    fill.fillColor = [UIColor clearColor].CGColor;
    fill.strokeColor = [UIColor colorWithWhite:1.0 alpha:0.94].CGColor;
    fill.lineWidth = kAFRingLineWidthPt;
    fill.lineCap = kCALineCapRound;
    fill.strokeStart = 0.0;
    fill.strokeEnd = 0.0;
    [host.layer addSublayer:fill];
    self.holdRingFillLayer = fill;
  }
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  self.holdRingTrackLayer.position = pt;
  self.holdRingFillLayer.position = pt;
  [CATransaction commit];
}

- (void)showHoldRingChargingAtPoint:(CGPoint)pt {
  [self ensureRingLayersAtPoint:pt];
  CAShapeLayer *fill = self.holdRingFillLayer;
  if (fill == nil) { return; }
  NSTimeInterval dur = MAX(0.10, kAFFingerLongPressSec - kAFFingerHoldRingDelaySec);
  [fill removeAnimationForKey:@"afHoldCharge"];
  fill.strokeColor = [UIColor colorWithWhite:1.0 alpha:0.94].CGColor;
  fill.strokeEnd = 1.0;
  CABasicAnimation *anim = [CABasicAnimation animationWithKeyPath:@"strokeEnd"];
  anim.fromValue = @(0.0);
  anim.toValue = @(1.0);
  anim.duration = dur;
  anim.timingFunction = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseInEaseOut];
  [fill addAnimation:anim forKey:@"afHoldCharge"];
}

- (void)completeHoldRingAtPoint:(CGPoint)pt {
  [self.holdRingDelayTimer invalidate];
  self.holdRingDelayTimer = nil;
  [self ensureRingLayersAtPoint:pt];
  CAShapeLayer *fill = self.holdRingFillLayer;
  if (fill == nil) { return; }
  [fill removeAnimationForKey:@"afHoldCharge"];
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  fill.strokeEnd = 1.0;
  fill.strokeColor = AFRingYellow(1.0).CGColor;
  [CATransaction commit];

  CAKeyframeAnimation *pulse = [CAKeyframeAnimation animationWithKeyPath:@"transform.scale"];
  pulse.values = @[ @(1.0), @(1.14), @(1.0) ];
  pulse.keyTimes = @[ @(0.0), @(0.45), @(1.0) ];
  pulse.duration = 0.18;
  [fill addAnimation:pulse forKey:@"afHoldPulse"];
  [self.holdRingTrackLayer addAnimation:pulse forKey:@"afHoldPulse"];
}

- (void)clearHoldRing {
  [self.holdRingDelayTimer invalidate];
  self.holdRingDelayTimer = nil;
  [self.holdRingTrackLayer removeAllAnimations];
  [self.holdRingTrackLayer removeFromSuperlayer];
  self.holdRingTrackLayer = nil;
  [self.holdRingFillLayer removeAllAnimations];
  [self.holdRingFillLayer removeFromSuperlayer];
  self.holdRingFillLayer = nil;
}

#pragma mark - Floating Quick Action Capsule ([ 复制 | 右键 ])

- (UIButton *)makeCapsuleButtonWithTitle:(NSString *)title
                                  symbol:(NSString *)sym
                                   accId:(NSString *)accId
                                  action:(SEL)action {
  UIButtonConfiguration *cfg = [UIButtonConfiguration plainButtonConfiguration];
  cfg.baseForegroundColor = [UIColor colorWithWhite:1.0 alpha:0.95];
  cfg.imagePadding = 5.0;
  cfg.contentInsets = NSDirectionalEdgeInsetsMake(0.0, 12.0, 0.0, 12.0);
  cfg.image = [UIImage systemImageNamed:sym
                      withConfiguration:[UIImageSymbolConfiguration configurationWithPointSize:12.0
                                                                                        weight:UIImageSymbolWeightMedium]];
  cfg.attributedTitle = [[NSAttributedString alloc]
      initWithString:title
          attributes:@{ NSFontAttributeName : [UIFont systemFontOfSize:12.5 weight:UIFontWeightMedium],
                        NSForegroundColorAttributeName : [UIColor colorWithWhite:1.0 alpha:0.95] }];
  UIButton *btn = [UIButton buttonWithConfiguration:cfg primaryAction:nil];
  btn.translatesAutoresizingMaskIntoConstraints = NO;
  btn.accessibilityIdentifier = accId;
  btn.pointerInteractionEnabled = YES;
  if (@available(iOS 15.0, *)) { btn.focusEffect = nil; }
  [btn.heightAnchor constraintEqualToConstant:34.0].active = YES;
  [btn addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
  return btn;
}

- (UIView *)buildSelectionCapsuleView {
  BOOL zh = self.useChineseUI;
  UIView *capsule = [[UIView alloc] init];
  capsule.translatesAutoresizingMaskIntoConstraints = YES;
  capsule.accessibilityIdentifier = @"afar_selection_capsule";
  capsule.backgroundColor = [UIColor clearColor];
  capsule.alpha = 0.0;
  capsule.layer.shadowColor = [UIColor blackColor].CGColor;
  capsule.layer.shadowOpacity = 0.30f;
  capsule.layer.shadowRadius = 14.0;
  capsule.layer.shadowOffset = CGSizeMake(0.0, 4.0);

  UIVisualEffectView *blur =
      [[UIVisualEffectView alloc] initWithEffect:[UIBlurEffect effectWithStyle:UIBlurEffectStyleSystemThinMaterialDark]];
  blur.translatesAutoresizingMaskIntoConstraints = NO;
  blur.userInteractionEnabled = NO;
  blur.layer.cornerRadius = 17.0;
  blur.layer.masksToBounds = YES;
  blur.layer.borderWidth = 1.0;
  blur.layer.borderColor = [UIColor colorWithWhite:1.0 alpha:0.20].CGColor;
  blur.contentView.backgroundColor = [UIColor colorWithRed:16.0 / 255.0 green:18.0 / 255.0 blue:24.0 / 255.0 alpha:0.38];
  [capsule addSubview:blur];

  UIButton *copyBtn = [self makeCapsuleButtonWithTitle:(zh ? @"复制" : @"Copy") symbol:@"doc.on.doc"
                                                 accId:@"afar_selection_copy" action:@selector(handleSelectionCopyTapped)];
  UIView *sep = [[UIView alloc] init];
  sep.translatesAutoresizingMaskIntoConstraints = NO;
  sep.backgroundColor = [UIColor colorWithWhite:1.0 alpha:0.18];
  [sep.widthAnchor constraintEqualToConstant:1.0].active = YES;
  [sep.heightAnchor constraintEqualToConstant:16.0].active = YES;
  UIButton *rcBtn = [self makeCapsuleButtonWithTitle:(zh ? @"右键" : @"Right-Click") symbol:@"cursorarrow.click.2"
                                               accId:@"afar_selection_right_click" action:@selector(handleSelectionRightClickTapped)];

  UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:@[ copyBtn, sep, rcBtn ]];
  stack.translatesAutoresizingMaskIntoConstraints = NO;
  stack.axis = UILayoutConstraintAxisHorizontal;
  stack.alignment = UIStackViewAlignmentCenter;
  [capsule addSubview:stack];
  [NSLayoutConstraint activateConstraints:@[
    [blur.topAnchor constraintEqualToAnchor:capsule.topAnchor],
    [blur.bottomAnchor constraintEqualToAnchor:capsule.bottomAnchor],
    [blur.leadingAnchor constraintEqualToAnchor:capsule.leadingAnchor],
    [blur.trailingAnchor constraintEqualToAnchor:capsule.trailingAnchor],
    [stack.topAnchor constraintEqualToAnchor:capsule.topAnchor],
    [stack.bottomAnchor constraintEqualToAnchor:capsule.bottomAnchor],
    [stack.leadingAnchor constraintEqualToAnchor:capsule.leadingAnchor constant:2.0],
    [stack.trailingAnchor constraintEqualToAnchor:capsule.trailingAnchor constant:-2.0],
  ]];
  return capsule;
}

- (void)showSelectionCapsuleAtViewPoint:(CGPoint)pt normPoint:(CGPoint)norm {
  [self dismissSelectionCapsuleAnimated:NO];
  UIView *host = self.hostView;
  if (host == nil || !self.started || self.suspendedForOverlay || self.nativeTouchEnabled) { return; }

  self.selectionCapsuleNorm = norm;
  UIView *capsule = [self buildSelectionCapsuleView];
  CGSize fit = [capsule systemLayoutSizeFittingSize:UILayoutFittingCompressedSize];
  CGFloat w = MAX(fit.width, 136.0);
  CGFloat h = MAX(fit.height, 34.0);
  CGRect b = host.bounds;
  UIEdgeInsets ins = host.safeAreaInsets;
  CGFloat x = MIN(MAX(pt.x - w * 0.5, ins.left + 12.0), MAX(ins.left + 12.0, b.size.width - ins.right - 12.0 - w));
  CGFloat yAbove = pt.y - h - 28.0;
  CGFloat y = (yAbove >= ins.top + 12.0) ? yAbove : MIN(b.size.height - ins.bottom - 12.0 - h, pt.y + 24.0);
  capsule.frame = CGRectMake(x, y, w, h);
  [host addSubview:capsule];
  self.selectionCapsuleView = capsule;

  [UIView animateWithDuration:0.14 animations:^{ capsule.alpha = 1.0; }];
  __weak __typeof__(self) weakSelf = self;
  self.selectionCapsuleTimer = [NSTimer scheduledTimerWithTimeInterval:kAFCapsuleAutoDismissSec
                                                               repeats:NO
                                                                 block:^(NSTimer *timer) {
                                                                   (void)timer;
                                                                   [weakSelf dismissSelectionCapsuleAnimated:YES];
                                                                 }];
}

- (void)handleSelectionCopyTapped {
  [self dismissSelectionCapsuleAnimated:NO];
  if (!self.started || self.suspendedForOverlay) { return; }
  [self.sink sendCopyChord];
  AFRingHapticLight();
}

- (void)handleSelectionRightClickTapped {
  CGPoint norm = self.selectionCapsuleNorm;
  [self dismissSelectionCapsuleAnimated:NO];
  if (!self.started || self.suspendedForOverlay) { return; }
  [self.sink sendMouseButton:1u down:YES hasAbs:YES nx:(float)norm.x ny:(float)norm.y];
  [self.sink sendMouseButton:1u down:NO hasAbs:YES nx:(float)norm.x ny:(float)norm.y];
  AFRingHapticLight();
}

- (void)dismissSelectionCapsuleAnimated:(BOOL)animated {
  [self.selectionCapsuleTimer invalidate];
  self.selectionCapsuleTimer = nil;
  UIView *cap = self.selectionCapsuleView;
  self.selectionCapsuleView = nil;
  if (cap == nil) { return; }
  if (animated) {
    cap.userInteractionEnabled = NO;
    [UIView animateWithDuration:0.16 animations:^{ cap.alpha = 0.0; }
                     completion:^(BOOL fin) { (void)fin; [cap removeFromSuperview]; }];
  } else {
    [cap removeFromSuperview];
  }
}

@end

#endif /* TARGET_OS_IPHONE */
