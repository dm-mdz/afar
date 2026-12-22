/**
 ******************************************************************************
 * @file    AFStreamHudController.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 直连液态毛玻璃胶囊 HUD、展开栏、电量、声音/麦弹层与提示横幅实现。
 ******************************************************************************
 */

#import "AFStreamHudController.h"

#if TARGET_OS_IPHONE

#import "AFStreamAudioOverlayView.h"
#import "AFStreamGlassUI.h"
#import <QuartzCore/QuartzCore.h>
#include <math.h>

static const NSTimeInterval kAFHudAutoCollapseSec = 8.0;
static const NSTimeInterval kAFPillIdleDimSec = 2.5;
static const CGFloat kAFPillDimAlpha = 0.62;
static const NSTimeInterval kAFHudShortcutDedupSec = 0.15;
static const CGFloat kAFPillDragThresholdPt = 10.0;
static const UIViewAnimationOptions kAFHudAnimOpts =
    UIViewAnimationOptionBeginFromCurrentState | UIViewAnimationOptionAllowUserInteraction;
static NSString *const kAFPillPosXKey = @"AFStreamPillNormX";
static NSString *const kAFPillPosYKey = @"AFStreamPillNormY";
static NSString *const kAFPillDockEdgeKey = @"AFStreamPillDockEdge";

static void AFConfigureHudCapsuleBtn(UIButton * _Nullable btn, NSString *title, UIImage * _Nullable img,
                                     UIColor *fg, UIColor * _Nullable bg) {
  if (btn == nil) { return; }
  UIButtonConfiguration *cfg = [btn.configuration copy] ?: [UIButtonConfiguration filledButtonConfiguration];
  if (bg != nil) { cfg.baseBackgroundColor = bg; }
  cfg.baseForegroundColor = fg;
  cfg.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
  cfg.background.strokeWidth = 0.0;
  cfg.imagePadding = 4.5;
  cfg.titleLineBreakMode = NSLineBreakByClipping;
  cfg.contentInsets = NSDirectionalEdgeInsetsMake(0.0, 9.0, 0.0, 9.0);
  if (img != nil) { cfg.image = img; }
  cfg.attributedTitle = [[NSAttributedString alloc]
      initWithString:title
          attributes:@{ NSFontAttributeName : [UIFont systemFontOfSize:12.0 weight:UIFontWeightMedium],
                        NSForegroundColorAttributeName : fg }];
  btn.configuration = cfg;
}

@interface AFStreamHudController ()
@property (nonatomic, weak) UIView *hostView;
@property (nonatomic, strong) UIButton *pillButton, *switchDeviceButton, *kbButton, *shortcutButton;
@property (nonatomic, strong) UIButton *audioButton, *proDrawButton, *exitButton;
@property (nonatomic, strong, nullable) UIButton *collapseButton;
@property (nonatomic, strong, nullable) UIVisualEffectView *pillBlurView, *hudBlurView;
@property (nonatomic, strong) NSLayoutConstraint *pillCenterX, *pillCenterY;
@property (nonatomic, strong) NSLayoutConstraint *hudCenterY, *hudAnchorTop, *hudAnchorLeft, *hudAnchorRight, *hudAnchorCenterX;
@property (nonatomic, strong) UIView *hudContainer, *secureBanner;
@property (nonatomic, strong, nullable) UIView *exitSeparator, *pillBatteryWrap;
@property (nonatomic, strong, nullable) UIButton *hudBatteryButton;
@property (nonatomic, strong) UIStackView *hudStack;
@property (nonatomic, strong) UILabel *secureLabel;
@property (nonatomic, strong, nullable) UIImageView *hudBatteryIcon, *pillBatteryIcon;
@property (nonatomic, strong, nullable) UILabel *hudBatteryLabel, *pillBatteryLabel;
@property (nonatomic, strong, nullable) AFStreamAudioOverlayView *audioOverlay;
@property (nonatomic, strong, nullable) NSTimer *pillDimTimer, *hintHideTimer, *hudCollapseTimer;
@property (nonatomic, assign) BOOL pillPosInited, pillDragMoved, pillDragging, pillHovered;
@property (nonatomic, assign) BOOL batteryMonitoringStarted, batteryMonitoringPrevEnabled, batteryPinned;
@property (nonatomic, assign, readwrite) BOOL audioOverlayVisible, secureInputActive;
@property (nonatomic, assign) AFHudDockEdge pillDockEdge;
@property (nonatomic, assign) CGFloat pillNormX, pillNormY, pillEstimatedMinWidth;
@property (nonatomic, assign) CGPoint pillDragStart;
@property (nonatomic, assign, readwrite) AFHudVisualState hudState;
@property (nonatomic, assign) NSUInteger hudAnimGen;
@property (nonatomic, assign) CFTimeInterval lastHudShortcutTime;
#ifdef DEBUG
@property (nonatomic, assign) BOOL testForceHwKeyboard;
#endif
@end

@implementation AFStreamHudController

- (instancetype)initWithHostView:(UIView *)hostView {
  self = [super init];
  if (self != nil) {
    _hostView = hostView;
    _pillDockEdge = AFHudDockRight;
    _pillEstimatedMinWidth = 60.0;
    _batteryPinned = [[NSUserDefaults standardUserDefaults] boolForKey:kAFHudBatteryPinnedDefaultsKey];
  }
  return self;
}

- (void)dealloc { [self stopBatteryMonitoring]; [self invalidateTimers]; }
- (AFStreamSessionConfig *)config { return [self.delegate hudControllerConfig:self]; }
- (BOOL)hostClosed { id<AFStreamHudControllerDelegate> d = self.delegate; return (d == nil || [d hudControllerIsHostClosed:self]); }

- (void)invalidateTimers {
  [self.hudCollapseTimer invalidate]; self.hudCollapseTimer = nil;
  [self.pillDimTimer invalidate]; self.pillDimTimer = nil;
  [self.hintHideTimer invalidate]; self.hintHideTimer = nil;
}

- (void)cancelAutoCollapseTimer { [self.hudCollapseTimer invalidate]; self.hudCollapseTimer = nil; }
- (void)setProDrawButtonEnabled:(BOOL)enabled { self.proDrawButton.enabled = enabled; }

#pragma mark - Setup

- (UIButton *)makeHudButtonWithTitle:(NSString *)title symbol:(NSString *)sym accId:(NSString *)accId
                             fgColor:(UIColor *)fg bgColor:(UIColor *)bg action:(SEL)action {
  UIButton *btn = [UIButton buttonWithConfiguration:[UIButtonConfiguration filledButtonConfiguration] primaryAction:nil];
  UIImage *img = (sym.length > 0u) ? AFGlassSymbolImage(sym, 13.0, UIImageSymbolWeightMedium) : nil;
  AFConfigureHudCapsuleBtn(btn, title, img, fg, bg);
  btn.translatesAutoresizingMaskIntoConstraints = NO;
  btn.accessibilityIdentifier = accId; btn.accessibilityLabel = title; btn.pointerInteractionEnabled = YES;
  if (@available(iOS 15.0, *)) { btn.focusEffect = nil; }
  [btn.heightAnchor constraintEqualToConstant:30.0].active = YES;
  [btn setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
  [btn addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
  return btn;
}

- (void)setupInHostView {
  [self setupPillButton]; [self setupExpandedHud]; [self setupSecureBanner];
#ifdef DEBUG
  [self setupDebugTestHooksIfRequested];
#endif
}

- (void)setupPillButton {
  UIView *host = self.hostView;
  if (host == nil) { return; }
  UIButton *pill = [UIButton buttonWithType:UIButtonTypeCustom];
  pill.translatesAutoresizingMaskIntoConstraints = NO;
  pill.accessibilityIdentifier = @"afar_stream_pill"; pill.accessibilityLabel = @"Afar";
  pill.isAccessibilityElement = YES; pill.pointerInteractionEnabled = YES;
  if (@available(iOS 15.0, *)) { pill.focusEffect = nil; }
  AFGlassSpec pillSpec = { UIBlurEffectStyleSystemUltraThinMaterialDark, 14.0, 0.22, 0.22f, 8.0, 3.0 };
  UIColor *pillTint = [UIColor colorWithRed:18.0 / 255.0 green:18.0 / 255.0 blue:22.0 / 255.0 alpha:0.28];
  self.pillBlurView = AFGlassAttachBacking(pill, pillSpec, pillTint, nil);

  __weak __typeof__(self) weakSelf = self;
  pill.pointerStyleProvider = ^UIPointerStyle *(UIButton *btn, UIPointerEffect *effect, UIPointerShape *shape) {
    (void)shape; [weakSelf wakePillAnimated:YES reschedule:NO];
    return [UIPointerStyle styleWithEffect:effect shape:[UIPointerShape shapeWithRoundedRect:btn.frame cornerRadius:14.0]];
  };
  [pill addTarget:self action:@selector(handlePillTouchDown) forControlEvents:UIControlEventTouchDown];
  [pill addTarget:self action:@selector(handlePillTouchCancel) forControlEvents:UIControlEventTouchCancel | UIControlEventTouchUpOutside];
  [pill addTarget:self action:@selector(handlePillTapped) forControlEvents:UIControlEventTouchUpInside];

  UIPanGestureRecognizer *drag = [[UIPanGestureRecognizer alloc] initWithTarget:self action:@selector(handlePillPan:)];
  drag.allowedTouchTypes = @[ @(UITouchTypeDirect), @(UITouchTypeIndirectPointer), @(UITouchTypePencil) ];
  [pill addGestureRecognizer:drag];
  UIHoverGestureRecognizer *hover = [[UIHoverGestureRecognizer alloc] initWithTarget:self action:@selector(handlePillHover:)];
  hover.allowedTouchTypes = @[ @(UITouchTypeIndirectPointer), @(UITouchTypePencil) ];
  [pill addGestureRecognizer:hover];

  UIView *dot = AFGlassMakeDot(6.0, AFGlassYellow(1.0));
  UILabel *lbl = AFGlassMakeLabel(@"Afar", 11.5, UIFontWeightSemibold, AFGlassWhite(0.95));
  UIView *pSep = [[UIView alloc] init];
  pSep.translatesAutoresizingMaskIntoConstraints = NO; pSep.userInteractionEnabled = NO;
  pSep.backgroundColor = AFGlassWhite(0.22); AFGlassPinSize(pSep, 1.0, 11.0);
  UIImageView *pBatIco = [[UIImageView alloc] initWithImage:AFGlassSymbolImage(@"battery.100", 12.5, UIImageSymbolWeightMedium)];
  pBatIco.translatesAutoresizingMaskIntoConstraints = NO; pBatIco.userInteractionEnabled = NO;
  pBatIco.contentMode = UIViewContentModeScaleAspectFit; pBatIco.tintColor = AFGlassWhite(0.88);
  UILabel *pBatLbl = [[UILabel alloc] init];
  pBatLbl.translatesAutoresizingMaskIntoConstraints = NO; pBatLbl.userInteractionEnabled = NO;
  pBatLbl.font = [UIFont monospacedDigitSystemFontOfSize:11.0 weight:UIFontWeightMedium];
  pBatLbl.textColor = AFGlassWhite(0.88); pBatLbl.text = @"--%";
  UIStackView *pBatWrap = AFGlassMakeStack(@[ pSep, pBatIco, pBatLbl ], UILayoutConstraintAxisHorizontal, 3.5);
  pBatWrap.userInteractionEnabled = NO; pBatWrap.hidden = YES;
  [pBatWrap setCustomSpacing:5.0 afterView:pSep];
  self.pillBatteryWrap = pBatWrap; self.pillBatteryIcon = pBatIco; self.pillBatteryLabel = pBatLbl;

  UIStackView *pillStack = AFGlassMakeStack(@[ dot, lbl, pBatWrap ], UILayoutConstraintAxisHorizontal, 6.0);
  pillStack.userInteractionEnabled = NO;
  [pill addSubview:pillStack]; [host addSubview:pill];
  self.pillButton = pill; self.pillDockEdge = AFHudDockRight;
  self.pillCenterX = [pill.centerXAnchor constraintEqualToAnchor:host.leadingAnchor constant:120.0];
  self.pillCenterY = [pill.centerYAnchor constraintEqualToAnchor:host.topAnchor constant:28.0];
  AFGlassPinEdges(pillStack, pill, 0.0, 10.0);
  [NSLayoutConstraint activateConstraints:@[
    [pill.heightAnchor constraintEqualToConstant:28.0], self.pillCenterX, self.pillCenterY,
  ]];
  [self schedulePillDimTimer];
}

- (void)setupExpandedHud {
  UIView *host = self.hostView;
  if (host == nil) { return; }
  BOOL zh = self.config.useChineseUI;
  AFGlassSpec hudSpec = { UIBlurEffectStyleSystemThinMaterialDark, 19.0, 0.20, 0.28f, 14.0, 3.0 };
  UIVisualEffectView *blur = nil;
  UIView *box = AFGlassMakeView(hudSpec, AFGlassDarkTint(0.34), nil, &blur);
  box.accessibilityIdentifier = @"afar_stream_hud";
  box.hidden = YES; box.alpha = 0.0; box.userInteractionEnabled = NO; self.hudBlurView = blur;

  UIColor *nBg = AFGlassWhite(0.06), *nFg = AFGlassWhite(0.94);
  self.switchDeviceButton = [self makeHudButtonWithTitle:(zh ? @"切设备" : @"Switch") symbol:@"rectangle.2.swap"
                                                   accId:@"afar_stream_switch_device" fgColor:nFg bgColor:nBg action:@selector(handleSwitchDeviceTapped)];
  self.kbButton = [self makeHudButtonWithTitle:(zh ? @"软键盘" : @"Keyboard") symbol:@"keyboard"
                                         accId:@"afar_stream_kb" fgColor:nFg bgColor:nBg action:@selector(handleKeyboardTapped)];
  self.shortcutButton = [self makeHudButtonWithTitle:(zh ? @"快捷" : @"Keys") symbol:@"command"
                                               accId:@"afar_stream_shortcuts" fgColor:nFg bgColor:nBg action:@selector(handleShortcutTapped)];
  self.audioButton = [self makeHudButtonWithTitle:(zh ? @"声音" : @"Audio") symbol:@"speaker.wave.2.fill"
                                            accId:@"afar_stream_audio" fgColor:nFg bgColor:nBg action:@selector(handleAudioTapped)];
  [self updateAudioButtonAppearance];
  self.proDrawButton = [self makeHudButtonWithTitle:(zh ? @"切画板" : @"Pro Draw") symbol:@"paintbrush.pointed"
                                              accId:@"afar_stream_prodraw" fgColor:nFg bgColor:nBg action:@selector(handleProDrawTapped)];
  UIView *sep = [[UIView alloc] init];
  sep.translatesAutoresizingMaskIntoConstraints = NO; sep.backgroundColor = AFGlassWhite(0.16);
  AFGlassPinSize(sep, 1.0, 16.0); self.exitSeparator = sep;
  self.exitButton = [self makeHudButtonWithTitle:(zh ? @"回主页" : @"Home") symbol:@"house"
                                           accId:@"afar_stream_exit" fgColor:nFg bgColor:nBg action:@selector(handleExitTapped)];
  UIView *batView = [self buildHudBatteryView];
  UIButton *colBtn = AFGlassMakeCircleIconButton(@"minus", 12.0, UIImageSymbolWeightSemibold, AFGlassWhite(0.62), AFGlassWhite(0.05));
  colBtn.accessibilityIdentifier = @"afar_stream_collapse"; colBtn.accessibilityLabel = zh ? @"收起" : @"Collapse";
  [colBtn addTarget:self action:@selector(handleCollapseTapped) forControlEvents:UIControlEventTouchUpInside];
  self.collapseButton = colBtn;
  [self updateButtonVisibility];

  UIStackView *stack = AFGlassMakeStack(@[ self.switchDeviceButton, self.kbButton, self.shortcutButton,
                                           self.audioButton, self.proDrawButton, sep, self.exitButton, batView, colBtn ],
                                        UILayoutConstraintAxisHorizontal, 4.0);
  [box addSubview:stack]; self.hudStack = stack;
  [host addSubview:box]; self.hudContainer = box;
  [self configureHudContainerConstraints];
}

- (void)configureHudContainerConstraints {
  UIView *host = self.hostView, *box = self.hudContainer;
  if (host == nil || box == nil) { return; }
  UILayoutGuide *safe = host.safeAreaLayoutGuide;
  self.hudCenterY = [box.centerYAnchor constraintEqualToAnchor:self.pillButton.centerYAnchor];
  self.hudCenterY.priority = UILayoutPriorityDefaultHigh;
  self.hudAnchorTop = [box.topAnchor constraintEqualToAnchor:safe.topAnchor constant:8.0];
  self.hudAnchorLeft = [box.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:14.0];
  self.hudAnchorLeft.priority = UILayoutPriorityDefaultHigh;
  self.hudAnchorRight = [box.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-14.0];
  self.hudAnchorRight.priority = UILayoutPriorityDefaultHigh;
  self.hudAnchorCenterX = [box.centerXAnchor constraintEqualToAnchor:self.pillButton.centerXAnchor];
  self.hudAnchorCenterX.priority = UILayoutPriorityDefaultHigh;
  self.hudAnchorRight.active = YES;
  [NSLayoutConstraint activateConstraints:@[
    self.hudCenterY, [box.topAnchor constraintGreaterThanOrEqualToAnchor:safe.topAnchor constant:8.0],
    [box.bottomAnchor constraintLessThanOrEqualToAnchor:safe.bottomAnchor constant:-8.0],
    [box.leadingAnchor constraintGreaterThanOrEqualToAnchor:safe.leadingAnchor constant:14.0],
    [box.trailingAnchor constraintLessThanOrEqualToAnchor:safe.trailingAnchor constant:-14.0],
  ]];
  AFGlassPinEdges(self.hudStack, box, 4.0, 6.0);
}

- (void)setupSecureBanner {
  UIView *host = self.hostView;
  if (host == nil) { return; }
  AFGlassSpec banSpec = { UIBlurEffectStyleSystemThinMaterialDark, 14.0, 0.20, 0.24f, 10.0, 3.0 };
  UIView *banner = AFGlassMakeView(banSpec, AFGlassDarkTint(0.40), AFGlassYellow(0.45), NULL);
  banner.userInteractionEnabled = NO; banner.hidden = YES; banner.alpha = 0.0;
  banner.accessibilityIdentifier = @"afar_stream_banner";
  UILabel *lbl = AFGlassMakeLabel(@"", 12.5, UIFontWeightMedium, [UIColor whiteColor]);
  lbl.textAlignment = NSTextAlignmentCenter; lbl.numberOfLines = 1;
  [banner addSubview:lbl]; [host addSubview:banner];
  self.secureBanner = banner; self.secureLabel = lbl;
  UILayoutGuide *safe = host.safeAreaLayoutGuide;
  [NSLayoutConstraint activateConstraints:@[
    [banner.topAnchor constraintEqualToAnchor:safe.topAnchor constant:12.0],
    [banner.centerXAnchor constraintEqualToAnchor:host.centerXAnchor],
    [banner.leadingAnchor constraintGreaterThanOrEqualToAnchor:safe.leadingAnchor constant:16.0],
    [banner.trailingAnchor constraintLessThanOrEqualToAnchor:safe.trailingAnchor constant:-16.0],
  ]];
  AFGlassPinEdges(lbl, banner, 6.0, 14.0);
}

#ifdef DEBUG
- (UIButton *)makeDebugTriggerButtonWithId:(NSString *)accId action:(SEL)action {
  UIButton *btn = [UIButton buttonWithType:UIButtonTypeCustom];
  btn.translatesAutoresizingMaskIntoConstraints = NO; btn.backgroundColor = AFGlassWhite(0.05);
  btn.accessibilityIdentifier = accId; btn.accessibilityLabel = accId; btn.isAccessibilityElement = YES;
  [btn addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
  return btn;
}

- (void)setupDebugTestHooksIfRequested {
  UIView *host = self.hostView;
  if (host == nil || ![[[NSProcessInfo processInfo] arguments] containsObject:@"-AFUITestHooks"]) { return; }
  UIButton *tHud = [self makeDebugTriggerButtonWithId:@"afar_test_toggle_hud" action:@selector(handleLocalHudShortcutToggle)];
  UIButton *tKb = [self makeDebugTriggerButtonWithId:@"afar_test_toggle_hwkb" action:@selector(handleDebugToggleHwKeyboard)];
  [host addSubview:tHud]; [host addSubview:tKb]; AFGlassPinSize(tHud, 16.0, 16.0); AFGlassPinSize(tKb, 16.0, 16.0);
  [NSLayoutConstraint activateConstraints:@[
    [tHud.centerXAnchor constraintEqualToAnchor:host.centerXAnchor constant:-24.0],
    [tHud.bottomAnchor constraintEqualToAnchor:host.bottomAnchor constant:-2.0],
    [tKb.centerXAnchor constraintEqualToAnchor:host.centerXAnchor constant:24.0],
    [tKb.bottomAnchor constraintEqualToAnchor:host.bottomAnchor constant:-2.0],
  ]];
}

- (void)handleDebugToggleHwKeyboard {
  self.testForceHwKeyboard = !self.testForceHwKeyboard;
  [self updateButtonVisibility];
  if (self.hudState == AFHudStateExpanded) { [self.hudContainer layoutIfNeeded]; }
}
#endif

#pragma mark - Pill Docking & State Machine

- (void)syncHudSideToPill {
  BOOL isTop = (self.pillDockEdge == AFHudDockTop), isLeft = (self.pillDockEdge == AFHudDockLeft);
  self.hudAnchorLeft.active = isLeft; self.hudAnchorRight.active = (!isTop && !isLeft);
  self.hudAnchorCenterX.active = isTop; self.hudAnchorTop.active = isTop; self.hudCenterY.active = !isTop;
}

- (BOOL)computePillSafeRangeMinX:(CGFloat *)minX maxX:(CGFloat *)maxX minY:(CGFloat *)minY maxY:(CGFloat *)maxY {
  UIView *host = self.hostView;
  if (host == nil || host.bounds.size.width <= 0.0 || host.bounds.size.height <= 0.0) { return NO; }
  UIEdgeInsets ins = host.safeAreaInsets;
  CGFloat measuredW = self.pillButton.bounds.size.width;
  if (measuredW <= 1.0) {
    measuredW = [self.pillButton systemLayoutSizeFittingSize:UILayoutFittingCompressedSize].width;
  }
  CGFloat halfW = MAX(measuredW * 0.5, self.pillEstimatedMinWidth * 0.5);
  *minX = ins.left + 14.0 + halfW; *maxX = MAX(*minX, host.bounds.size.width - ins.right - 14.0 - halfW);
  *minY = ins.top + 28.0; *maxY = MAX(*minY, host.bounds.size.height - ins.bottom - 28.0);
  return YES;
}

- (void)loadSavedPillPositionForBounds:(CGRect)b maxX:(CGFloat)maxX minY:(CGFloat)minY {
  NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
  id edgeObj = [ud objectForKey:kAFPillDockEdgeKey], nxObj = [ud objectForKey:kAFPillPosXKey], nyObj = [ud objectForKey:kAFPillPosYKey];
  CGFloat x = (nxObj != nil) ? ((CGFloat)[nxObj doubleValue] * b.size.width) : maxX;
  AFHudDockEdge edge = AFHudDockRight;
  if (edgeObj != nil) {
    NSInteger raw = [edgeObj integerValue];
    if (raw == AFHudDockLeft || raw == AFHudDockRight || raw == AFHudDockTop) { edge = (AFHudDockEdge)raw; }
  } else if (nxObj != nil) { edge = (x < b.size.width * 0.5) ? AFHudDockLeft : AFHudDockRight; }
  self.pillDockEdge = edge;
  self.pillNormX = (nxObj != nil) ? (CGFloat)[nxObj doubleValue] : (maxX / b.size.width);
  self.pillNormY = (nyObj != nil) ? (CGFloat)[nyObj doubleValue] : (minY / b.size.height);
}

- (void)clampPillPositionIfNeeded {
  UIView *host = self.hostView;
  CGFloat minX = 0.0, maxX = 0.0, minY = 0.0, maxY = 0.0;
  if (host == nil || ![self computePillSafeRangeMinX:&minX maxX:&maxX minY:&minY maxY:&maxY]) { return; }
  CGRect b = host.bounds;
  if (!self.pillPosInited) { self.pillPosInited = YES; [self loadSavedPillPositionForBounds:b maxX:maxX minY:minY]; }
  if (self.pillDragging) {
    self.pillCenterX.constant = MIN(MAX(self.pillCenterX.constant, minX), maxX);
    self.pillCenterY.constant = MIN(MAX(self.pillCenterY.constant, minY), maxY);
  } else {
    AFHudDockResult c = AFClampHudDockedPosition(self.pillDockEdge, (double)(self.pillNormX * b.size.width),
                                                 (double)(self.pillNormY * b.size.height),
                                                 (double)minX, (double)maxX, (double)minY, (double)maxY);
    self.pillCenterX.constant = (CGFloat)c.targetX; self.pillCenterY.constant = (CGFloat)c.targetY;
  }
  [self syncHudSideToPill];
}

- (void)handlePillPan:(UIPanGestureRecognizer *)pan {
  UIView *host = self.hostView;
  CGFloat minX = 0.0, maxX = 0.0, minY = 0.0, maxY = 0.0;
  if (host == nil || ![self computePillSafeRangeMinX:&minX maxX:&maxX minY:&minY maxY:&maxY]) { return; }
  CGRect b = host.bounds;
  if (pan.state == UIGestureRecognizerStateBegan) {
    self.pillDragStart = CGPointMake(self.pillCenterX.constant, self.pillCenterY.constant);
    self.pillDragMoved = NO; self.pillDragging = YES; [self wakePillAnimated:YES reschedule:NO]; return;
  }
  if (pan.state == UIGestureRecognizerStateChanged) {
    CGPoint tr = [pan translationInView:host];
    if (!self.pillDragMoved && hypot(tr.x, tr.y) < kAFPillDragThresholdPt) { return; }
    self.pillDragMoved = YES;
    self.pillCenterX.constant = MIN(MAX(self.pillDragStart.x + tr.x, minX), maxX);
    self.pillCenterY.constant = MIN(MAX(self.pillDragStart.y + tr.y, minY), maxY);
    return;
  }
  if (pan.state == UIGestureRecognizerStateEnded || pan.state == UIGestureRecognizerStateCancelled) {
    self.pillDragging = NO;
    if (!self.pillDragMoved) {
      if (pan.state == UIGestureRecognizerStateEnded && self.hudState == AFHudStateCollapsed) { [self handlePillTapped]; }
      else { [self schedulePillDimTimer]; }
      return;
    }
    AFHudDockResult dock = AFComputeHudDockPosition((double)self.pillCenterX.constant, (double)self.pillCenterY.constant,
                                                    (double)minX, (double)maxX, (double)minY, (double)maxY);
    self.pillDockEdge = dock.edge; self.pillCenterX.constant = (CGFloat)dock.targetX; self.pillCenterY.constant = (CGFloat)dock.targetY;
    self.pillNormX = (CGFloat)(dock.targetX / (double)b.size.width); self.pillNormY = (CGFloat)(dock.targetY / (double)b.size.height);
    [self syncHudSideToPill];
    NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
    [ud setInteger:(NSInteger)dock.edge forKey:kAFPillDockEdgeKey];
    [ud setDouble:(double)self.pillNormX forKey:kAFPillPosXKey];
    [ud setDouble:(double)self.pillNormY forKey:kAFPillPosYKey];
    [UIView animateWithDuration:0.22 animations:^{ [host layoutIfNeeded]; }];
    [self schedulePillDimTimer];
  }
}

- (void)scheduleHudAutoCollapse {
  [self cancelAutoCollapseTimer];
  if ([self.delegate hudControllerIsAnyOverlayVisible:self]) { return; }
  __weak __typeof__(self) weakSelf = self;
  self.hudCollapseTimer = [NSTimer scheduledTimerWithTimeInterval:kAFHudAutoCollapseSec repeats:NO block:^(NSTimer *t) {
    (void)t; __strong __typeof__(weakSelf) s = weakSelf;
    if (s != nil && s.hudState == AFHudStateExpanded && ![s.delegate hudControllerIsAnyOverlayVisible:s]) {
      [s applyHudState:AFHudStateCollapsed animated:YES];
    }
  }];
}

- (void)cancelPillDimTimer { [self.pillDimTimer invalidate]; self.pillDimTimer = nil; }

- (void)schedulePillDimTimer {
  [self cancelPillDimTimer];
  if (self.hostClosed || self.hudState != AFHudStateCollapsed || self.pillDragging || self.pillHovered) { return; }
  __weak __typeof__(self) weakSelf = self;
  self.pillDimTimer = [NSTimer scheduledTimerWithTimeInterval:kAFPillIdleDimSec repeats:NO block:^(NSTimer *t) {
    (void)t; __strong __typeof__(weakSelf) s = weakSelf;
    if (s == nil || s.hostClosed || s.hudState != AFHudStateCollapsed || s.pillDragging || s.pillHovered) { return; }
    [UIView animateWithDuration:0.35 delay:0.0 options:kAFHudAnimOpts
                     animations:^{ s.pillButton.alpha = kAFPillDimAlpha; } completion:nil];
  }];
}

- (void)wakePillAnimated:(BOOL)animated reschedule:(BOOL)reschedule {
  [self cancelPillDimTimer];
  if (self.hudState == AFHudStateCollapsed && !self.pillButton.hidden) {
    if (animated) { [UIView animateWithDuration:0.16 delay:0.0 options:kAFHudAnimOpts animations:^{ self.pillButton.alpha = 1.0; } completion:nil]; }
    else { self.pillButton.alpha = 1.0; }
  }
  if (reschedule) { [self schedulePillDimTimer]; }
}

- (void)handlePillTouchDown { [self wakePillAnimated:YES reschedule:NO]; }
- (void)handlePillTouchCancel { [self schedulePillDimTimer]; }
- (void)handlePillTapped { if (self.hudState == AFHudStateCollapsed) { [self applyHudState:AFHudStateExpanded animated:YES]; } }
- (void)handleCollapseTapped { if (self.hudState == AFHudStateExpanded) { [self applyHudState:AFHudStateCollapsed animated:YES]; } }
- (void)handleSwitchDeviceTapped { [self.delegate hudControllerDidTapSwitchDevice:self]; }
- (void)handleKeyboardTapped { [self.delegate hudControllerDidTapSoftKeyboard:self]; [self applyHudState:AFHudStateCollapsed animated:YES]; }
- (void)handleShortcutTapped { [self.delegate hudControllerDidTapShortcuts:self]; [self applyHudState:AFHudStateCollapsed animated:YES]; }
- (void)handleProDrawTapped { [self.delegate hudControllerDidTapProDraw:self]; }
- (void)handleExitTapped { [self.delegate hudControllerDidTapExit:self]; }

- (void)handlePillHover:(UIHoverGestureRecognizer *)hover {
  UIGestureRecognizerState st = hover.state;
  if (st == UIGestureRecognizerStateBegan || st == UIGestureRecognizerStateChanged) {
    if (!self.pillHovered) { self.pillHovered = YES; [self wakePillAnimated:YES reschedule:NO]; }
  } else if (st == UIGestureRecognizerStateEnded || st == UIGestureRecognizerStateCancelled) {
    self.pillHovered = NO; [self schedulePillDimTimer];
  }
}

- (void)applyHudState:(AFHudVisualState)newState animated:(BOOL)animated {
  UIView *host = self.hostView;
  if (host == nil) { return; }
  NSUInteger gen = ++self.hudAnimGen; self.hudState = newState;
  [self cancelAutoCollapseTimer]; [self cancelPillDimTimer]; self.pillHovered = NO;
  [self.pillButton.layer removeAllAnimations]; [self.hudContainer.layer removeAllAnimations];
  BOOL showPill = (newState == AFHudStateCollapsed), showBox = (newState == AFHudStateExpanded);
  self.pillButton.userInteractionEnabled = showPill; self.hudContainer.userInteractionEnabled = showBox;
  if (showBox) {
    [self updateButtonVisibility]; [self updateBatteryIndicator]; [self syncHudSideToPill];
    self.hudContainer.hidden = NO; [host layoutIfNeeded];
    [host bringSubviewToFront:self.hudContainer]; [self scheduleHudAutoCollapse];
  } else if (showPill) {
    [self updateBatteryIndicator]; self.pillButton.hidden = NO; self.pillButton.enabled = YES;
    [host layoutIfNeeded]; [self clampPillPositionIfNeeded]; [host layoutIfNeeded];
    [host bringSubviewToFront:self.pillButton]; [self schedulePillDimTimer];
  }
  [self bringBannerToFront];
  [self.delegate hudController:self didChangeHudState:newState animated:animated];
  void (^changes)(void) = ^{ self.pillButton.alpha = showPill ? 1.0 : 0.0; self.hudContainer.alpha = showBox ? 1.0 : 0.0; };
  void (^done)(BOOL) = ^(BOOL finished) {
    (void)finished;
    if (self.hudAnimGen != gen) { return; }
    self.pillButton.hidden = (self.hudState != AFHudStateCollapsed);
    self.hudContainer.hidden = (self.hudState != AFHudStateExpanded);
  };
  if (animated) { [UIView animateWithDuration:0.18 delay:0.0 options:kAFHudAnimOpts animations:changes completion:done]; }
  else { changes(); done(YES); }
}

- (void)handleLocalHudShortcutToggle {
  if (self.hostClosed || [self.delegate hudControllerIsSwitchingDevice:self]) { return; }
  CFTimeInterval now = CACurrentMediaTime();
  if ((now - self.lastHudShortcutTime) < kAFHudShortcutDedupSec) { return; }
  self.lastHudShortcutTime = now;
  if (self.hudState != AFHudStateHidden) {
    [self applyHudState:AFHudStateHidden animated:NO];
    BOOL zh = self.config.useChineseUI;
    [self showBannerText:(zh ? @"已隐藏悬浮栏 · 按 ⌘⇧H 或三指双击恢复"
                             : @"HUD hidden · Press ⌘⇧H or 3-finger double-tap to show") autoHideSec:2.4];
  } else { [self applyHudState:AFHudStateCollapsed animated:YES]; }
}

#pragma mark - Button Visibility & Appearance

- (void)updateButtonVisibility {
  AFStreamSessionConfig *cfg = self.config;
  BOOL hwKb = [self.delegate hudControllerIsHardwareKeyboardAttached:self];
#ifdef DEBUG
  if (self.testForceHwKeyboard) { hwKb = YES; }
#endif
  AFHudLayoutSpec spec = AFComputeHudLayoutSpec(cfg.supportsSidecar, cfg.pairedDeviceCount,
                                                cfg.audioPort != 0u, hwKb, cfg.supportsVirtualDisplay);
  BOOL showFirst = spec.showSwitchDevice || spec.showArrangeDirect;
  self.switchDeviceButton.hidden = !showFirst;
  if (showFirst) {
    BOOL zh = cfg.useChineseUI, arr = spec.showArrangeDirect;
    NSString *title = arr ? (zh ? @"排列" : @"Arrange") : (zh ? @"切设备" : @"Switch");
    UIImage *img = AFGlassSymbolImage(arr ? @"rectangle.3.group" : @"rectangle.2.swap", 13.0, UIImageSymbolWeightMedium);
    self.switchDeviceButton.accessibilityIdentifier = arr ? @"afar_stream_arrange" : @"afar_stream_switch_device";
    self.switchDeviceButton.accessibilityLabel = title;
    AFConfigureHudCapsuleBtn(self.switchDeviceButton, title, img, AFGlassWhite(0.94), nil);
  }
  self.kbButton.hidden = !spec.showKeyboard;
  self.shortcutButton.hidden = NO; [self updateShortcutButtonAppearance];
  self.audioButton.hidden = !spec.showAudio; self.proDrawButton.hidden = !spec.showProDraw;
  self.exitButton.hidden = !spec.showExit; self.exitSeparator.hidden = NO;
}

- (void)updateShortcutButtonAppearance {
  UIButton *btn = self.shortcutButton;
  if (btn == nil) { return; }
  BOOL on = [self.delegate hudControllerIsShortcutBarUserVisible:self], zh = self.config.useChineseUI;
  UIImage *img = AFGlassSymbolImage(@"command", 13.0, UIImageSymbolWeightMedium);
  if (on && img != nil) { img = [img imageWithTintColor:AFGlassYellow(1.0) renderingMode:UIImageRenderingModeAlwaysOriginal]; }
  AFConfigureHudCapsuleBtn(btn, zh ? @"快捷" : @"Keys", img,
                           on ? AFGlassWhite(0.98) : AFGlassWhite(0.94),
                           on ? AFGlassWhite(0.16) : AFGlassWhite(0.06));
  btn.selected = on; btn.accessibilityLabel = zh ? @"快捷" : @"Shortcuts";
}

- (void)updateAudioButtonAppearance {
  UIButton *btn = self.audioButton;
  AFStreamSessionConfig *sCfg = self.config;
  if (btn == nil) { return; }
  btn.hidden = (sCfg.audioPort == 0u);
  if (btn.hidden) { return; }
  BOOL downOn = [self.delegate hudControllerUserWantsAudioDown:self];
  BOOL micOn = (sCfg.audioUpAvailable && [self.delegate hudControllerUserWantsAudioUp:self]);
  BOOL on = downOn || micOn, zh = sCfg.useChineseUI;
  NSString *sym = downOn ? @"speaker.wave.2.fill" : (micOn ? @"mic.fill" : @"speaker.slash.fill");
  UIImage *img = AFGlassSymbolImage(sym, 13.0, UIImageSymbolWeightMedium);
  if (on && img != nil) { img = [img imageWithTintColor:AFGlassGreen(1.0) renderingMode:UIImageRenderingModeAlwaysOriginal]; }
  AFConfigureHudCapsuleBtn(btn, zh ? @"声音" : @"Audio", img,
                           on ? AFGlassWhite(0.95) : AFGlassWhite(0.56),
                           on ? AFGlassWhite(0.14) : AFGlassWhite(0.05));
  btn.selected = on; btn.accessibilityLabel = zh ? @"声音与麦克风" : @"Audio & Microphone";
}

#pragma mark - Banner & Audio Overlay

- (void)bringBannerToFront {
  if (self.hostView != nil && self.secureBanner != nil) { [self.hostView bringSubviewToFront:self.secureBanner]; }
}

- (void)showBannerText:(NSString *)text autoHideSec:(NSTimeInterval)sec {
  [self.hintHideTimer invalidate]; self.hintHideTimer = nil;
  self.secureLabel.text = text; self.secureBanner.hidden = NO;
  [self bringBannerToFront];
  [UIView animateWithDuration:0.18 delay:0.0 options:kAFHudAnimOpts animations:^{ self.secureBanner.alpha = 1.0; } completion:nil];
  if (sec > 0.0) {
    __weak __typeof__(self) weakSelf = self;
    self.hintHideTimer = [NSTimer scheduledTimerWithTimeInterval:sec repeats:NO block:^(NSTimer *t) {
      (void)t; __strong __typeof__(weakSelf) s = weakSelf;
      if (s == nil || s.hostClosed || s.secureInputActive) { return; }
      [UIView animateWithDuration:0.22 animations:^{ s.secureBanner.alpha = 0.0; }
                       completion:^(BOOL fin) { (void)fin; if (!s.secureInputActive) { s.secureBanner.hidden = YES; } }];
    }];
  }
}

- (void)updateSecureInputBannerActive:(BOOL)active isMacHost:(BOOL)isMacHost {
  self.secureInputActive = active;
  if (active) {
    BOOL zh = self.config.useChineseUI;
    [self showBannerText:(zh ? (isMacHost ? @"Mac 处于安全输入状态（本地输入零记录）" : @"电脑处于安全输入状态（本地输入零记录）")
                             : (isMacHost ? @"Mac Secure Input active (zero keystroke logging)" : @"Host Secure Input active (zero keystroke logging)"))
             autoHideSec:0.0];
  } else {
    [UIView animateWithDuration:0.22 animations:^{ self.secureBanner.alpha = 0.0; }
                     completion:^(BOOL fin) { (void)fin; if (!self.secureInputActive) { self.secureBanner.hidden = YES; } }];
  }
}

- (void)handleAudioTapped {
  if (self.hostClosed) { return; }
  AFStreamSessionConfig *cfg = self.config;
  AFHudAudioTapAction act = AFComputeHudAudioTapBehavior(cfg.audioPort != 0u, self.audioOverlayVisible);
  if (act == AFHudAudioTapOpenOverlay) { [self presentAudioOverlay]; }
  else if (act == AFHudAudioTapDismissOverlay) { [self dismissAudioOverlayAnimated:YES]; }
}

- (void)syncAudioOverlaySwitches {
  id<AFStreamHudControllerDelegate> d = self.delegate;
  [self.audioOverlay syncAudioDown:[d hudControllerUserWantsAudioDown:self]
                             micOn:[d hudControllerUserWantsAudioUp:self]
                       micUserMode:[d hudControllerMicUserMode:self]
                  effectiveMicMode:[d hudControllerEffectiveMicCaptureMode:self]
              builtInAcousticRoute:[d hudControllerEffectiveRouteIsBuiltInAcoustic:self]];
}

- (void)presentAudioOverlay {
  UIView *host = self.hostView; AFStreamSessionConfig *cfg = self.config;
  if (host == nil || self.hostClosed || cfg.audioPort == 0u) { return; }
  if (self.audioOverlayVisible) { [self dismissAudioOverlayAnimated:YES]; return; }
  [self cancelAutoCollapseTimer]; self.audioOverlayVisible = YES;
  id<AFStreamHudControllerDelegate> d = self.delegate;
  [d hudControllerWillPresentAudioOverlay:self];

  AFStreamAudioOverlayView *ov =
      [[AFStreamAudioOverlayView alloc] initWithChineseUI:cfg.useChineseUI
                                              audioDownOn:[d hudControllerUserWantsAudioDown:self]
                                             micAvailable:cfg.audioUpAvailable
                                                    micOn:[d hudControllerUserWantsAudioUp:self]
                                              micUserMode:[d hudControllerMicUserMode:self]
                                         effectiveMicMode:[d hudControllerEffectiveMicCaptureMode:self]
                                     builtInAcousticRoute:[d hudControllerEffectiveRouteIsBuiltInAcoustic:self]];
  __weak __typeof__(self) weakSelf = self;
  ov.onRequestClose = ^{ [weakSelf dismissAudioOverlayAnimated:YES]; };
  ov.onToggleAudioDown = ^(BOOL en) { __strong __typeof__(weakSelf) s = weakSelf; if (s != nil) { [s.delegate hudController:s setAudioDownEnabled:en]; } };
  ov.onToggleMicUp = ^(BOOL en) { __strong __typeof__(weakSelf) s = weakSelf; if (s != nil) { [s.delegate hudController:s setMicUplinkEnabled:en]; } };
  ov.onSelectMicUserMode = ^(AFStreamMicUserMode mode) { __strong __typeof__(weakSelf) s = weakSelf; if (s != nil) { [s.delegate hudController:s setMicUserMode:mode]; } };
  [host addSubview:ov]; AFGlassPinEdges(ov, host, 0.0, 0.0);
  [host bringSubviewToFront:ov]; [self bringBannerToFront];
  self.audioOverlay = ov;
  [UIView animateWithDuration:0.15 animations:^{ ov.alpha = 1.0; }];
}

- (void)dismissAudioOverlayAnimated:(BOOL)animated {
  UIView *ov = self.audioOverlay;
  BOOL wasVisible = self.audioOverlayVisible || (ov != nil);
  self.audioOverlay = nil; self.audioOverlayVisible = NO;
  if (!wasVisible) { return; }
  if (ov != nil) {
    if (animated && !self.hostClosed) {
      [UIView animateWithDuration:0.14 animations:^{ ov.alpha = 0.0; }
                       completion:^(BOOL fin) { (void)fin; [ov removeFromSuperview]; }];
    } else { [ov removeFromSuperview]; }
  }
  [self.delegate hudControllerDidDismissAudioOverlay:self animated:animated];
}

#pragma mark - Live iPad Battery Indicator

- (UIView *)buildHudBatteryView {
  UIButton *btn = [UIButton buttonWithType:UIButtonTypeCustom];
  btn.translatesAutoresizingMaskIntoConstraints = NO; btn.pointerInteractionEnabled = YES;
  btn.isAccessibilityElement = YES; btn.accessibilityIdentifier = @"afar_stream_battery";
  btn.layer.cornerRadius = 15.0; btn.layer.borderWidth = 1.0; btn.hidden = YES;
  if (@available(iOS 15.0, *)) { btn.focusEffect = nil; }
  [btn.heightAnchor constraintEqualToConstant:30.0].active = YES;
  [btn addTarget:self action:@selector(handleBatteryButtonTapped) forControlEvents:UIControlEventTouchUpInside];

  UIImageView *icon = [[UIImageView alloc] initWithImage:AFGlassSymbolImage(@"battery.100", 14.0, UIImageSymbolWeightMedium)];
  icon.translatesAutoresizingMaskIntoConstraints = NO; icon.userInteractionEnabled = NO;
  icon.contentMode = UIViewContentModeScaleAspectFit; icon.tintColor = AFGlassWhite(0.88);
  UILabel *lbl = [[UILabel alloc] init];
  lbl.translatesAutoresizingMaskIntoConstraints = NO; lbl.userInteractionEnabled = NO;
  lbl.font = [UIFont monospacedDigitSystemFontOfSize:11.5 weight:UIFontWeightMedium];
  lbl.textColor = AFGlassWhite(0.88); lbl.text = @"--%";
  UIStackView *row = AFGlassMakeStack(@[ icon, lbl ], UILayoutConstraintAxisHorizontal, 3.0);
  row.userInteractionEnabled = NO;
  [btn addSubview:row]; AFGlassPinEdges(row, btn, 0.0, 8.0);
  self.hudBatteryButton = btn; self.hudBatteryIcon = icon; self.hudBatteryLabel = lbl;
  return btn;
}

- (void)handleBatteryButtonTapped {
  if (self.hostClosed) { return; }
  self.batteryPinned = !self.batteryPinned;
  [[NSUserDefaults standardUserDefaults] setBool:self.batteryPinned forKey:kAFHudBatteryPinnedDefaultsKey];
  [self updateBatteryIndicator];
  [self scheduleHudAutoCollapse];
}

- (void)startBatteryMonitoring {
  if (self.batteryMonitoringStarted) { [self updateBatteryIndicator]; return; }
  UIDevice *dev = [UIDevice currentDevice];
  self.batteryMonitoringPrevEnabled = dev.batteryMonitoringEnabled;
  self.batteryMonitoringStarted = YES; dev.batteryMonitoringEnabled = YES;
  NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
  [nc addObserver:self selector:@selector(handleBatteryDidChange:) name:UIDeviceBatteryLevelDidChangeNotification object:nil];
  [nc addObserver:self selector:@selector(handleBatteryDidChange:) name:UIDeviceBatteryStateDidChangeNotification object:nil];
  [self updateBatteryIndicator];
}

- (void)stopBatteryMonitoring {
  NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
  [nc removeObserver:self name:UIDeviceBatteryLevelDidChangeNotification object:nil];
  [nc removeObserver:self name:UIDeviceBatteryStateDidChangeNotification object:nil];
  if (!self.batteryMonitoringStarted) { return; }
  self.batteryMonitoringStarted = NO;
  if (!self.batteryMonitoringPrevEnabled) {
    if ([NSThread isMainThread]) { [UIDevice currentDevice].batteryMonitoringEnabled = NO; }
    else { dispatch_async(dispatch_get_main_queue(), ^{ [UIDevice currentDevice].batteryMonitoringEnabled = NO; }); }
  }
}

- (void)handleBatteryDidChange:(NSNotification *)note {
  (void)note;
  if (self.hostClosed) { return; }
  if ([NSThread isMainThread]) { [self updateBatteryIndicator]; }
  else { __weak __typeof__(self) w = self; dispatch_async(dispatch_get_main_queue(), ^{ [w updateBatteryIndicator]; }); }
}

- (void)updateBatteryIndicator {
  UIButton *btn = self.hudBatteryButton;
  if (btn == nil) { return; }
  UIDevice *dev = [UIDevice currentDevice];
  BOOL charging = (dev.batteryState == UIDeviceBatteryStateCharging || dev.batteryState == UIDeviceBatteryStateFull);
  AFBatteryDisplayInfo info = AFMakeBatteryDisplayInfo(dev.batteryLevel, charging);
  AFPillBatterySpec pillSpec = AFComputePillBatterySpec(self.batteryPinned, info);
  self.pillEstimatedMinWidth = (CGFloat)pillSpec.estimatedMinWidthPt;
  BOOL wasPillBatHidden = self.pillBatteryWrap.hidden;
  self.pillBatteryWrap.hidden = !pillSpec.showBattery;
  if (!info.valid) {
    btn.hidden = YES; self.pillButton.accessibilityLabel = @"Afar";
    if (!wasPillBatHidden && self.hudState == AFHudStateCollapsed) { [self.hostView layoutIfNeeded]; [self clampPillPositionIfNeeded]; }
    return;
  }
  btn.hidden = NO; btn.selected = self.batteryPinned;
  btn.backgroundColor = self.batteryPinned ? AFGlassWhite(0.15) : AFGlassWhite(0.05);
  btn.layer.borderColor = (self.batteryPinned ? AFGlassYellow(0.45) : [UIColor clearColor]).CGColor;
  UIColor *tint = info.charging ? AFGlassGreen(1.0) : (info.lowBattery ? AFGlassRed(1.0) : AFGlassWhite(0.88));
  NSString *sym = AFBatterySymbolName(info);
  NSString *pctText = [NSString stringWithFormat:@"%d%%", (int)info.percent];
  self.hudBatteryIcon.image = AFGlassSymbolImage(sym, 14.0, UIImageSymbolWeightMedium);
  self.hudBatteryIcon.tintColor = tint;
  self.hudBatteryLabel.text = pctText; self.hudBatteryLabel.textColor = tint;
  self.pillBatteryIcon.image = AFGlassSymbolImage(sym, 12.5, UIImageSymbolWeightMedium);
  self.pillBatteryIcon.tintColor = tint;
  self.pillBatteryLabel.text = pctText; self.pillBatteryLabel.textColor = tint;
  BOOL zh = self.config.useChineseUI;
  NSString *pinHint = self.batteryPinned
      ? (zh ? @"已固定到收起胶囊，轻点取消固定" : @"pinned to collapsed pill, tap to unpin")
      : (zh ? @"未固定，轻点固定到收起胶囊" : @"not pinned, tap to pin to collapsed pill");
  btn.accessibilityLabel = zh
      ? [NSString stringWithFormat:@"iPad 电量 %d%%%@，%@", (int)info.percent, info.charging ? @" 充电中" : @"", pinHint]
      : [NSString stringWithFormat:@"iPad Battery %d%%%@, %@", (int)info.percent, info.charging ? @" charging" : @"", pinHint];
  self.pillButton.accessibilityLabel = pillSpec.showBattery
      ? (zh ? [NSString stringWithFormat:@"Afar，iPad 电量 %d%%%@", (int)info.percent, info.charging ? @" 充电中" : @""]
            : [NSString stringWithFormat:@"Afar, iPad Battery %d%%%@", (int)info.percent, info.charging ? @" charging" : @""])
      : @"Afar";
  if (self.hudState == AFHudStateCollapsed &&
      (wasPillBatHidden != self.pillBatteryWrap.hidden || pillSpec.showBattery)) {
    [self.hostView layoutIfNeeded]; [self clampPillPositionIfNeeded];
  }
}

- (void)refreshLocalizedUI {
  BOOL zh = self.config.useChineseUI;
  UIColor *fg = AFGlassWhite(0.94);
  AFConfigureHudCapsuleBtn(self.kbButton, zh ? @"软键盘" : @"Keyboard", nil, fg, nil);
  self.kbButton.accessibilityLabel = zh ? @"软键盘" : @"Keyboard";
  AFConfigureHudCapsuleBtn(self.proDrawButton, zh ? @"切画板" : @"Pro Draw", nil, fg, nil);
  self.proDrawButton.accessibilityLabel = zh ? @"切画板" : @"Pro Draw";
  AFConfigureHudCapsuleBtn(self.exitButton, zh ? @"回主页" : @"Home", nil, fg, nil);
  self.exitButton.accessibilityLabel = zh ? @"回主页" : @"Home";
  self.collapseButton.accessibilityLabel = zh ? @"收起" : @"Collapse";
  [self updateButtonVisibility]; [self updateAudioButtonAppearance]; [self updateBatteryIndicator];
}

#pragma mark - Hit-Testing Queries

- (BOOL)isPillVisible { return (self.pillButton != nil && !self.pillButton.hidden); }
- (CGRect)pillFrame { return self.pillButton ? self.pillButton.frame : CGRectZero; }
- (BOOL)isHudContainerVisible { return (self.hudContainer != nil && !self.hudContainer.hidden); }
- (CGRect)hudContainerFrame { return self.hudContainer ? self.hudContainer.frame : CGRectZero; }

- (BOOL)ownsTouchView:(UIView *)view {
  return ((self.pillButton != nil && [view isDescendantOfView:self.pillButton]) ||
          (self.hudContainer != nil && [view isDescendantOfView:self.hudContainer]) ||
          (self.audioOverlay != nil && [view isDescendantOfView:self.audioOverlay]));
}

@end

#endif /* TARGET_OS_IPHONE */
