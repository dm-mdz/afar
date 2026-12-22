/**
 ******************************************************************************
 * @file    AFStreamViewController.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端独立全屏横屏串流容器、输入协调与生命周期安全边界。
 ******************************************************************************
 */

#import "AFStreamInternal.h"

#if TARGET_OS_IPHONE

#import <AVFoundation/AVFoundation.h>
#import <QuartzCore/QuartzCore.h>

static uintptr_t s_idleTimerOwner = 0u;

static const char *af_exit_reason_name(AFStreamExitReason reason) {
  switch (reason) {
    case AFStreamExitUser: return "user";
    case AFStreamExitSwitchProDraw: return "switch_prodraw";
    case AFStreamExitFallback420: return "fallback_420";
    case AFStreamExitDisconnected: return "disconnected";
    case AFStreamExitAuthFailed: return "auth_failed";
    case AFStreamExitError: return "error";
    case AFStreamExitSwitchDevice: return "switch_device";
    default: return "unknown";
  }
}

static void af_set_idle_timer(uintptr_t ownerToken, BOOL claim) {
  void (^work)(void) = ^{
    if (claim) {
      s_idleTimerOwner = ownerToken;
      [UIApplication sharedApplication].idleTimerDisabled = YES;
    } else if (s_idleTimerOwner == ownerToken) {
      s_idleTimerOwner = 0u;
      [UIApplication sharedApplication].idleTimerDisabled = NO;
    }
  };
  if ([NSThread isMainThread]) { work(); } else { dispatch_async(dispatch_get_main_queue(), work); }
}

@implementation AFStreamViewController {
  BOOL _lastFrameNoCursorValid, _lastFrameNoCursor, _viewHasAppeared, _pendingDismiss;
  AFStreamExitReason _pendingReason;
  NSString *_pendingMessage;
  AFStreamDismissBlock _pendingDismissBlock;
  CGSize _currentVideoSize;
}

- (instancetype)initWithConfig:(AFStreamSessionConfig *)config {
  self = [super initWithNibName:nil bundle:nil];
  if (self != nil) {
    _config = [config copy];
    _pointerState = [[AFNativePointerState alloc] initWithNoCursor:_config.noCursor];
    _lastFrameNoCursorValid = YES;
    _lastFrameNoCursor = _config.noCursor;
    self.modalPresentationStyle = UIModalPresentationFullScreen;
    self.modalTransitionStyle = UIModalTransitionStyleCrossDissolve;
  }
  return self;
}

- (BOOL)isAnyOverlayVisible {
  return AFIsAnyHudOverlayVisible(self.switchPopoverController.switchOverlayVisible,
                                  self.switchPopoverController.arrangeOverlayVisible,
                                  self.hudController.audioOverlayVisible);
}

- (void)setStreamIdleTimerDisabled:(BOOL)disabled {
  if (disabled && self.closed) { return; }
  af_set_idle_timer((uintptr_t)self, disabled);
}

- (void)dealloc {
  uintptr_t ownerToken = (uintptr_t)self;
  [[NSNotificationCenter defaultCenter] removeObserver:self];
  [_keyboardAvoidance stopObserving];
  [_hudController stopBatteryMonitoring];
  [_hudController invalidateTimers];
  if (!self.closed) {
    self.closed = YES;
    _decoder.onVideoAnchor = nil;
    [_input stopAndReleaseAll];
    [_audioCoordinator stopAndReset];
    [_crypto stop]; [_decoder invalidate]; [_config clearSecrets];
  }
  af_set_idle_timer(ownerToken, NO);
}

#pragma mark - Fullscreen, Orientation & View Lifecycle

- (UIInterfaceOrientationMask)supportedInterfaceOrientations { return UIInterfaceOrientationMaskAll; }
- (BOOL)prefersStatusBarHidden { return YES; }
- (UIStatusBarStyle)preferredStatusBarStyle { return UIStatusBarStyleLightContent; }
- (BOOL)prefersHomeIndicatorAutoHidden { return YES; }
- (UIRectEdge)preferredScreenEdgesDeferringSystemGestures { return UIRectEdgeAll; }
- (BOOL)prefersPointerLocked { return NO; }
- (BOOL)canBecomeFirstResponder { return YES; }

- (void)viewDidLoad {
  [super viewDidLoad];
  self.view.backgroundColor = [UIColor blackColor];
  self.view.multipleTouchEnabled = YES;
  if (self.closed) { return; }
  [self setupVideoLayerAndPipelines];
  [self setupHudSubcontrollers];
  [self registerLifecycleObservers];
  [self.input start];
  [self.hudController updateButtonVisibility];
  [self updateVideoLayout];
  [self setNeedsUpdateOfPrefersPointerLocked];
  [self setStreamIdleTimerDisabled:YES];
  [self.crypto start];
  [self.audioCoordinator startIfAvailable];
  NSLog(@"[AFStreamVC] enter host=%s %ux%u@%ufps 444=%d aud=%u touch=%d",
        self.config.isMacHost ? "mac" : "win_lin",
        (unsigned)self.config.width, (unsigned)self.config.height,
        (unsigned)self.config.fps, self.config.chroma444 ? 1 : 0,
        (unsigned)self.config.audioPort, self.config.nativeTouch ? 1 : 0);
}

- (void)viewDidAppear:(BOOL)animated {
  [super viewDidAppear:animated];
  _viewHasAppeared = YES;
  if (_pendingDismiss) {
    if (self.isBeingPresented || self.transitionCoordinator != nil) {
      __weak __typeof__(self) weakSelf = self;
      dispatch_async(dispatch_get_main_queue(), ^{ [weakSelf flushPendingDismissAnimated:NO]; });
    } else { [self flushPendingDismissAnimated:NO]; }
    return;
  }
  if (self.closed) {
    if (self.presentingViewController != nil && !self.isBeingDismissed) { [self performDismissAnimated:NO]; }
    return;
  }
  [self setStreamIdleTimerDisabled:YES];
  [self setNeedsStatusBarAppearanceUpdate];
  [self setNeedsUpdateOfHomeIndicatorAutoHidden];
  [self setNeedsUpdateOfScreenEdgesDeferringSystemGestures];
  [self setNeedsUpdateOfPrefersPointerLocked];
  if (!self.input.softKeyboardActive) { [self becomeFirstResponder]; }
}

- (void)viewDidLayoutSubviews {
  [super viewDidLayoutSubviews];
  [self.keyboardAvoidance syncVideoHostFrame];
  [self updateVideoLayout];
  [self.hudController clampPillPositionIfNeeded];
  [self.shortcutBarController clampPositionIfNeeded];
}

#pragma mark - Setup

- (void)setupVideoLayerAndPipelines {
  UIView *host = [[UIView alloc] initWithFrame:self.view.bounds];
  host.backgroundColor = [UIColor blackColor];
  host.multipleTouchEnabled = YES;
  host.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  [self.view addSubview:host];
  self.videoHostView = host;
  UIPointerInteraction *ptrInter = [[UIPointerInteraction alloc] initWithDelegate:self];
  [host addInteraction:ptrInter]; self.videoPointerInteraction = ptrInter;

  AFStreamDecoder *dec = [[AFStreamDecoder alloc] initWithChroma444:self.config.chroma444];
  dec.delegate = self; dec.displayLayer.videoGravity = AVLayerVideoGravityResizeAspect;
  dec.displayLayer.backgroundColor = [UIColor blackColor].CGColor;
  [host.layer addSublayer:dec.displayLayer]; self.decoder = dec;
  [self setupAudioPipelineWithDecoder:dec];

  AFStreamCrypto *cry = [[AFStreamCrypto alloc] initWithConfig:self.config delegate:self];
  self.crypto = cry;
  AFStreamInput *inp = [[AFStreamInput alloc] initWithSink:cry hostView:host];
  inp.delegate = self; inp.nativeTouchEnabled = self.config.nativeTouch;
  inp.useChineseUI = self.config.useChineseUI; inp.isMacHost = self.config.isMacHost;
  self.input = inp;

  UIHoverGestureRecognizer *hover = [[UIHoverGestureRecognizer alloc] initWithTarget:self action:@selector(handleHover:)];
  hover.allowedTouchTypes = @[ @(UITouchTypePencil) ]; [host addGestureRecognizer:hover];
  UIHoverGestureRecognizer *ptrHover = [[UIHoverGestureRecognizer alloc] initWithTarget:self action:@selector(handlePointerHover:)];
  ptrHover.allowedTouchTypes = @[ @(UITouchTypeIndirectPointer) ]; [host addGestureRecognizer:ptrHover];
  UIPanGestureRecognizer *scrollPan = [[UIPanGestureRecognizer alloc] initWithTarget:self action:@selector(handleTrackpadScroll:)];
  scrollPan.allowedScrollTypesMask = UIScrollTypeMaskContinuous; scrollPan.allowedTouchTypes = @[]; [host addGestureRecognizer:scrollPan];
  UIPanGestureRecognizer *discPan = [[UIPanGestureRecognizer alloc] initWithTarget:self action:@selector(handleTrackpadScroll:)];
  discPan.allowedScrollTypesMask = UIScrollTypeMaskDiscrete; discPan.allowedTouchTypes = @[]; [host addGestureRecognizer:discPan];
  UIPinchGestureRecognizer *pinch = [[UIPinchGestureRecognizer alloc] initWithTarget:self action:@selector(handleTrackpadPinch:)];
  pinch.allowedTouchTypes = @[ @(UITouchTypeIndirectPointer), @(UITouchTypeIndirect) ]; [host addGestureRecognizer:pinch];

  UITapGestureRecognizer *restoreTap = [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(handleHudRestoreTap:)];
  restoreTap.numberOfTouchesRequired = 3; restoreTap.numberOfTapsRequired = 2;
  restoreTap.cancelsTouchesInView = NO; restoreTap.delaysTouchesBegan = NO; restoreTap.delaysTouchesEnded = NO;
  restoreTap.allowedTouchTypes = @[ @(UITouchTypeDirect) ]; restoreTap.enabled = NO;
  [host addGestureRecognizer:restoreTap]; self.hudRestoreTapRecognizer = restoreTap;
}

- (void)setupHudSubcontrollers {
  AFStreamHudController *hud = [[AFStreamHudController alloc] initWithHostView:self.view];
  hud.delegate = self; self.hudController = hud; [hud setupInHostView];
  AFStreamSwitchPopoverController *sw = [[AFStreamSwitchPopoverController alloc] initWithHostView:self.view];
  sw.delegate = self; self.switchPopoverController = sw;
  AFStreamShortcutBarController *sc =
      [[AFStreamShortcutBarController alloc] initWithHostView:self.view videoHostView:self.videoHostView];
  sc.delegate = self; self.shortcutBarController = sc; [sc setupInHostView];
  AFStreamKeyboardAvoidance *kb =
      [[AFStreamKeyboardAvoidance alloc] initWithHostView:self.view videoHostView:self.videoHostView input:self.input];
  __weak __typeof__(self) weakSelf = self;
  kb.canAvoidPredicate = ^BOOL {
    __strong __typeof__(weakSelf) s = weakSelf;
    return (s != nil && !s.closed && !s.minimizedToHome && !s.inBackground);
  };
  self.keyboardAvoidance = kb;
}

- (void)setupAudioPipelineWithDecoder:(AFStreamDecoder *)dec {
  AFStreamAudioCoordinator *ac = [[AFStreamAudioCoordinator alloc] initWithConfig:self.config decoder:dec];
  __weak __typeof__(self) weakSelf = self;
  ac.isHostClosedPredicate = ^BOOL { __strong __typeof__(weakSelf) s = weakSelf; return (s == nil || s.closed); };
  ac.canAudioBeActivePredicate = ^BOOL {
    __strong __typeof__(weakSelf) s = weakSelf;
    return (s != nil && AFShouldAllowStreamAudioActive(s.closed, s.inBackground, s.minimizedToHome));
  };
  ac.onAudioStateChanged = ^{
    __strong __typeof__(weakSelf) s = weakSelf;
    if (s != nil) { [s.hudController updateAudioButtonAppearance]; [s.hudController syncAudioOverlaySwitches]; }
  };
  ac.onShowBanner = ^(NSString *text, NSTimeInterval sec) { [weakSelf.hudController showBannerText:text autoHideSec:sec]; };
  ac.onSetMicEnabled = ^(BOOL enabled) { void (^cb)(BOOL) = weakSelf.onSetMicEnabled; if (cb != nil) { cb(enabled); } };
  self.audioCoordinator = ac;
}

- (void)registerLifecycleObservers {
  NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
  [nc addObserver:self selector:@selector(handleWillResignActive:) name:UIApplicationWillResignActiveNotification object:nil];
  [nc addObserver:self selector:@selector(handleWillResignActive:) name:UIApplicationDidEnterBackgroundNotification object:nil];
  [nc addObserver:self selector:@selector(handleDidBecomeActive:) name:UIApplicationDidBecomeActiveNotification object:nil];
  [nc addObserver:self selector:@selector(handleWillTerminate:) name:UIApplicationWillTerminateNotification object:nil];
  [self.keyboardAvoidance startObserving]; [self.hudController startBatteryMonitoring];
}

- (void)updateVideoLayout {
  CGRect bounds = self.videoHostView.bounds;
  AFStreamDecoder *dec = self.decoder;
  if (dec != nil) {
    [CATransaction begin]; [CATransaction setDisableActions:YES];
    dec.displayLayer.frame = bounds;
    [CATransaction commit];
  }
  CGSize videoSize = (_currentVideoSize.width > 0.0 && _currentVideoSize.height > 0.0)
      ? _currentVideoSize : CGSizeMake((CGFloat)self.config.width, (CGFloat)self.config.height);
  self.input.videoRenderRect = (videoSize.width > 0.0 && videoSize.height > 0.0 && !CGRectIsEmpty(bounds))
      ? AVMakeRectWithAspectRatioInsideRect(videoSize, bounds) : bounds;
}

#pragma mark - Unified HUD Hit-Testing & Input Forwarding

- (BOOL)isPointInVisibleHud:(CGPoint)pt {
  CGRect pf = [self.hudController pillFrame], hf = [self.hudController hudContainerFrame];
  CGRect sf = [self.shortcutBarController barFrame];
  AFHudHitRect r[3] = {
    { [self.hudController isPillVisible], (double)pf.origin.x, (double)pf.origin.y, (double)pf.size.width, (double)pf.size.height },
    { [self.hudController isHudContainerVisible], (double)hf.origin.x, (double)hf.origin.y, (double)hf.size.width, (double)hf.size.height },
    { [self.shortcutBarController isBarVisible], (double)sf.origin.x, (double)sf.origin.y, (double)sf.size.width, (double)sf.size.height },
  };
  return AFIsPointInVisibleHud(self.isAnyOverlayVisible, (double)pt.x, (double)pt.y, r, 3u);
}

- (NSSet<UITouch *> *)nonHudTouchesFrom:(NSSet<UITouch *> *)touches {
  if (self.isAnyOverlayVisible) { return [NSSet set]; }
  NSMutableSet<UITouch *> *out = [NSMutableSet setWithCapacity:touches.count];
  for (UITouch *t in touches) {
    UIView *v = t.view;
    if (v != nil && ([self.hudController ownsTouchView:v] || [self.shortcutBarController ownsTouchView:v] ||
                     [self.switchPopoverController ownsTouchView:v] || [self.input isSelectionCapsuleView:v])) { continue; }
#ifdef DEBUG
    if (v != nil && [v.accessibilityIdentifier hasPrefix:@"afar_test_"]) { continue; }
#endif
    [out addObject:t];
  }
  return out;
}

- (void)dismissAnyOverlayAnimated:(BOOL)animated {
  [self.switchPopoverController dismissAllAnimated:animated];
  if (self.hudController.audioOverlayVisible) { [self.hudController dismissAudioOverlayAnimated:animated]; }
}

- (BOOL)isLocalHudTogglePress:(UIPress *)press {
  UIKey *key = press.key;
  if (key == nil) { return NO; }
  UIKeyModifierFlags f = key.modifierFlags;
  return AFIsHudToggleShortcut((uint16_t)key.keyCode, (f & UIKeyModifierControl) != 0,
                               (f & UIKeyModifierShift) != 0, (f & UIKeyModifierAlternate) != 0,
                               (f & UIKeyModifierCommand) != 0);
}

- (void)pressesBegan:(NSSet<UIPress *> *)presses withEvent:(nullable UIPressesEvent *)event {
  if (self.isAnyOverlayVisible) {
    if (self.switchPopoverController.switchingDevice || self.switchPopoverController.arrangeInFlight) { return; }
    for (UIPress *p in presses) {
      if ([self isLocalHudTogglePress:p] || (p.key != nil && p.key.keyCode == UIKeyboardHIDUsageKeyboardEscape)) {
        [self.crypto sendReleaseAll]; [self dismissAnyOverlayAnimated:YES]; return;
      }
    }
    return;
  }
  if (self.input.softKeyboardActive) { [super pressesBegan:presses withEvent:event]; return; }
  for (UIPress *p in presses) {
    if ([self isLocalHudTogglePress:p]) {
      [self.crypto sendReleaseAll]; [self.hudController handleLocalHudShortcutToggle]; return;
    }
  }
}
- (void)pressesEnded:(NSSet<UIPress *> *)p withEvent:(nullable UIPressesEvent *)e { if (self.input.softKeyboardActive) { [super pressesEnded:p withEvent:e]; } }
- (void)pressesCancelled:(NSSet<UIPress *> *)p withEvent:(nullable UIPressesEvent *)e { if (self.input.softKeyboardActive) { [super pressesCancelled:p withEvent:e]; } }

- (void)updatePointerStateForTouchesBegan:(NSSet<UITouch *> *)touches {
  UITouch *indirect = nil; BOOL directOrPencil = NO;
  for (UITouch *t in touches) {
    if (t.type == UITouchTypeIndirectPointer) { indirect = t; }
    else if (t.type == UITouchTypeDirect || t.type == UITouchTypePencil) { directOrPencil = YES; }
  }
  if (indirect != nil) {
    CGPoint pt = [indirect locationInView:self.videoHostView];
    if ([self.pointerState handleIndirectPointerTouchBeganAtX:(double)pt.x y:(double)pt.y]) { [self.videoPointerInteraction invalidate]; }
  } else if (directOrPencil && [self.pointerState handleDirectOrPencilInteraction]) {
    [self.videoPointerInteraction invalidate];
  }
}

- (void)touchesBegan:(NSSet<UITouch *> *)touches withEvent:(nullable UIEvent *)event {
  NSSet<UITouch *> *f = [self nonHudTouchesFrom:touches];
  if (f.count == 0u) { return; }
  if (self.hudController.hudState == AFHudStateExpanded) { [self.hudController applyHudState:AFHudStateCollapsed animated:YES]; }
  [self updatePointerStateForTouchesBegan:f]; [self.input handleTouchesBegan:f withEvent:event];
}
- (void)touchesMoved:(NSSet<UITouch *> *)t withEvent:(nullable UIEvent *)e { NSSet<UITouch *> *f = [self nonHudTouchesFrom:t]; if (f.count > 0u) { [self.input handleTouchesMoved:f withEvent:e]; } }
- (void)touchesEnded:(NSSet<UITouch *> *)t withEvent:(nullable UIEvent *)e { if (t.count > 0u) { [self.input handleTouchesEnded:t withEvent:e]; } }
- (void)touchesCancelled:(NSSet<UITouch *> *)t withEvent:(nullable UIEvent *)e { if (t.count > 0u) { [self.input handleTouchesCancelled:t withEvent:e]; } }

- (void)handleHover:(UIHoverGestureRecognizer *)r {
  if (self.isAnyOverlayVisible || [self isPointInVisibleHud:[r locationInView:self.view]]) { return; }
  if ((r.state == UIGestureRecognizerStateBegan || r.state == UIGestureRecognizerStateChanged) &&
      [self.pointerState handleDirectOrPencilInteraction]) { [self.videoPointerInteraction invalidate]; }
  [self.input handleHoverRecognizer:r];
}

- (void)handlePointerHover:(UIHoverGestureRecognizer *)r {
  if (self.isAnyOverlayVisible || [self isPointInVisibleHud:[r locationInView:self.view]]) { return; }
  if (r.state == UIGestureRecognizerStateBegan || r.state == UIGestureRecognizerStateChanged) {
    CGPoint pt = [r locationInView:self.videoHostView];
    if ([self.pointerState handleIndirectPointerHoverAtX:(double)pt.x y:(double)pt.y]) { [self.videoPointerInteraction invalidate]; }
    if (self.config.noCursor && self.pointerState.pointerHiddenByTouch) { return; }
  }
  [self.input handlePointerHoverRecognizer:r];
}

- (void)handleTrackpadScroll:(UIPanGestureRecognizer *)r {
  if (self.isAnyOverlayVisible) { return; }
  if (r.state == UIGestureRecognizerStateBegan || r.state == UIGestureRecognizerStateChanged) {
    CGPoint pt = [r locationInView:self.videoHostView];
    if ([self.pointerState handleTrackpadScrollAtX:(double)pt.x y:(double)pt.y]) { [self.videoPointerInteraction invalidate]; }
  }
  [self.input handleTrackpadScrollRecognizer:r];
}

- (void)handleTrackpadPinch:(UIPinchGestureRecognizer *)r {
  if (self.isAnyOverlayVisible) { return; }
  if ((r.state == UIGestureRecognizerStateBegan || r.state == UIGestureRecognizerStateChanged) &&
      [self.pointerState handleTrackpadScrollOrPinch]) { [self.videoPointerInteraction invalidate]; }
  [self.input handleTrackpadPinchRecognizer:r];
}

- (void)handleHudRestoreTap:(UITapGestureRecognizer *)tap {
  if (tap.state == UIGestureRecognizerStateEnded && !self.closed &&
      !self.isAnyOverlayVisible && self.hudController.hudState == AFHudStateHidden) {
    [self.hudController handleLocalHudShortcutToggle];
  }
}

#pragma mark - Pointer & App Lifecycle

- (void)setPointerHiddenActive:(BOOL)active removeInteraction:(BOOL)remove {
  UIPointerInteraction *ptr = self.videoPointerInteraction;
  if (ptr == nil) { return; }
  ptr.enabled = active; [ptr invalidate];
  if (!active && remove) { [self.videoHostView removeInteraction:ptr]; self.videoPointerInteraction = nil; }
}

- (void)pausePipelinesForInactiveSuspendInput:(BOOL)suspendInput {
  [self setPointerHiddenActive:NO removeInteraction:NO]; [self setStreamIdleTimerDisabled:NO];
  [self.input dismissSoftKeyboard];
  if (suspendInput) { [self.input setSuspendedForOverlay:YES]; }
  [self.input resetTransientState]; [self.audioCoordinator pauseForInactive];
}

- (void)resumePipelinesForForeground {
  [self.pointerState resetForForegroundResume]; [self setPointerHiddenActive:YES removeInteraction:NO];
  [self setStreamIdleTimerDisabled:YES]; [self.input refreshAfterBecomeActive];
  [self.decoder flushAndReset]; [self.crypto requestIdr]; [self.audioCoordinator resumeForForeground];
  [self setNeedsUpdateOfPrefersPointerLocked];
  if (!self.input.softKeyboardActive) { [self becomeFirstResponder]; }
}

- (void)viewWillDisappear:(BOOL)animated {
  [super viewWillDisappear:animated];
  AFStreamDisappearPointerPolicy pol = AFComputeStreamDisappearPointerPolicy(self.closed, self.minimizedToHome);
  if (pol == AFStreamPointerDisableAndRemove) { [self setPointerHiddenActive:NO removeInteraction:YES]; }
  else if (pol == AFStreamPointerDisableOnly) {
    [self.shortcutBarController hideForLifecycle]; [self.keyboardAvoidance resetAnimated:NO];
    [self pausePipelinesForInactiveSuspendInput:YES];
  }
}

- (nullable UIPointerStyle *)pointerInteraction:(UIPointerInteraction *)i styleForRegion:(UIPointerRegion *)r {
  (void)r;
  if (i.view != self.videoHostView || self.closed || self.inBackground || self.isAnyOverlayVisible) { return nil; }
  return [self.pointerState shouldHidePointerClosed:self.closed inBackground:self.inBackground] ? [UIPointerStyle hiddenPointerStyle] : nil;
}

- (void)handleWillResignActive:(NSNotification *)note {
  (void)note;
  if (self.closed) { return; }
  BOOL wasBg = self.inBackground;
  self.inBackground = YES;
  if (!wasBg) {
    NSLog(@"[AFStreamVC] background minimized=%d", self.minimizedToHome ? 1 : 0);
  }
  if (self.switchPopoverController.switchingDevice && self.onCancelSwitchDevice != nil) { self.onCancelSwitchDevice(); }
  [self dismissAnyOverlayAnimated:NO];
  self.shortcutBarController.softKeyboardVisible = NO;
  [self.shortcutBarController updateVisibilityAnimated:NO]; [self.keyboardAvoidance resetAnimated:NO];
  [self pausePipelinesForInactiveSuspendInput:NO]; [self.crypto sendReleaseAll];
}

- (void)handleDidBecomeActive:(NSNotification *)note {
  (void)note;
  if (self.minimizedToHome || !AFShouldResumeStreamOnBecomeActive(self.closed, self.minimizedToHome, self.inBackground)) { return; }
  self.inBackground = NO;
  NSLog(@"[AFStreamVC] foreground");
  [self resumePipelinesForForeground];
  [self.hudController updateBatteryIndicator]; [self.hudController applyHudState:self.hudController.hudState animated:NO];
}

- (void)refreshLocalizedUI {
  BOOL zh = AFStreamUseChinese();
  self.config.useChineseUI = zh; self.input.useChineseUI = zh;
  [self.hudController refreshLocalizedUI]; [self.shortcutBarController refreshLocalizedUI]; [self.input refreshLocalizedUI];
}

#pragma mark - Subcontroller Delegates

- (void)handleOverlayDismissedAnimated:(BOOL)animated {
  if (!self.isAnyOverlayVisible) {
    [self.input setSuspendedForOverlay:NO]; [self.videoPointerInteraction invalidate];
    if (!self.closed && self.hudController.hudState == AFHudStateExpanded) {
      [self.hudController applyHudState:AFHudStateCollapsed animated:animated];
    } else if (!self.closed) { [self.shortcutBarController updateVisibilityAnimated:animated]; }
  }
}

- (AFStreamSessionConfig *)hudControllerConfig:(AFStreamHudController *)c { (void)c; return self.config; }
- (BOOL)hudControllerIsHostClosed:(AFStreamHudController *)c { (void)c; return self.closed; }
- (BOOL)hudControllerIsAnyOverlayVisible:(AFStreamHudController *)c { (void)c; return self.isAnyOverlayVisible; }
- (BOOL)hudControllerIsSwitchingDevice:(AFStreamHudController *)c { (void)c; return self.switchPopoverController.switchingDevice; }
- (BOOL)hudControllerIsHardwareKeyboardAttached:(AFStreamHudController *)c { (void)c; return self.input.hardwareKeyboardAttached; }
- (BOOL)hudControllerIsShortcutBarUserVisible:(AFStreamHudController *)c { (void)c; return self.shortcutBarController.userVisible; }
- (BOOL)hudControllerUserWantsAudioDown:(AFStreamHudController *)c { (void)c; return self.audioCoordinator.userWantsAudioDown; }
- (BOOL)hudControllerUserWantsAudioUp:(AFStreamHudController *)c { (void)c; return self.audioCoordinator.userWantsAudioUp; }
- (AFStreamMicUserMode)hudControllerMicUserMode:(AFStreamHudController *)c { (void)c; return self.audioCoordinator.micUserMode; }
- (AFStreamMicCaptureMode)hudControllerEffectiveMicCaptureMode:(AFStreamHudController *)c { (void)c; return self.audioCoordinator.effectiveMicCaptureMode; }
- (BOOL)hudControllerEffectiveRouteIsBuiltInAcoustic:(AFStreamHudController *)c { (void)c; return self.audioCoordinator.effectiveRouteIsBuiltInAcoustic; }
- (void)hudController:(AFStreamHudController *)c didChangeHudState:(AFHudVisualState)st animated:(BOOL)anim {
  (void)c; self.hudRestoreTapRecognizer.enabled = (st == AFHudStateHidden);
  [self.shortcutBarController updateVisibilityAnimated:anim];
}
- (void)hudControllerDidTapSwitchDevice:(AFStreamHudController *)c { (void)c; [self.switchPopoverController handleSwitchDeviceButtonTapped]; }
- (void)hudControllerDidTapSoftKeyboard:(AFStreamHudController *)c { (void)c; [self.input toggleSoftKeyboard]; }
- (void)hudControllerDidTapShortcuts:(AFStreamHudController *)c {
  (void)c; if (self.closed) { return; }
  [self.shortcutBarController toggleUserVisible];
  if (self.shortcutBarController.userVisible && self.shortcutBarController.softKeyboardVisible) { [self.input dismissSoftKeyboard]; }
}
- (void)hudControllerDidTapProDraw:(AFStreamHudController *)c {
  (void)c;
  if (self.closed || self.switchingToProDraw || !self.config.supportsSidecar) { return; }
  self.switchingToProDraw = YES; [self.hudController setProDrawButtonEnabled:NO];
  [self.shortcutBarController hideForLifecycle]; [self.keyboardAvoidance resetAnimated:NO];
  [self.hudController applyHudState:AFHudStateCollapsed animated:YES]; [self.input stopAndReleaseAll];
  void (^cb)(void) = self.onRequestSwitchProDraw; if (cb != nil) { cb(); }
  __weak __typeof__(self) weakSelf = self;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(450 * NSEC_PER_MSEC)), dispatch_get_main_queue(), ^{
    [weakSelf closeWithReason:AFStreamExitSwitchProDraw message:nil];
  });
}
- (void)hudControllerDidTapExit:(AFStreamHudController *)c {
  (void)c; if (self.closed) { return; }
  [self.shortcutBarController hideForLifecycle]; [self.keyboardAvoidance resetAnimated:NO];
  void (^minCb)(void) = self.onRequestMinimizeToHome;
  if (minCb != nil) { [self prepareForMinimizeToHome]; minCb(); return; }
  void (^cb)(void) = self.onRequestStopSession; if (cb != nil) { cb(); }
  [self closeWithReason:AFStreamExitUser message:nil];
}
- (void)hudController:(AFStreamHudController *)c setAudioDownEnabled:(BOOL)en { (void)c; [self.audioCoordinator applyComputerAudioDownEnabled:en]; }
- (void)hudController:(AFStreamHudController *)c setMicUplinkEnabled:(BOOL)en { (void)c; [self.audioCoordinator applyMicUplinkUserEnabled:en]; }
- (void)hudController:(AFStreamHudController *)c setMicUserMode:(AFStreamMicUserMode)m { (void)c; [self.audioCoordinator applyMicUserMode:m]; }
- (void)hudControllerWillPresentAudioOverlay:(AFStreamHudController *)c {
  (void)c; [self.switchPopoverController dismissAllAnimated:NO]; [self.input dismissSoftKeyboard];
  [self.shortcutBarController updateVisibilityAnimated:NO];
  [self.input setSuspendedForOverlay:YES]; [self.videoPointerInteraction invalidate];
}
- (void)hudControllerDidDismissAudioOverlay:(AFStreamHudController *)c animated:(BOOL)anim { (void)c; [self handleOverlayDismissedAnimated:anim]; }

- (AFStreamSessionConfig *)switchPopoverConfig:(AFStreamSwitchPopoverController *)c { (void)c; return self.config; }
- (BOOL)switchPopoverIsHostClosed:(AFStreamSwitchPopoverController *)c { (void)c; return self.closed; }
- (void)switchPopoverWillPresentOverlay:(AFStreamSwitchPopoverController *)c fromHandoff:(BOOL)fh {
  (void)c; [self.hudController cancelAutoCollapseTimer];
  if (self.hudController.audioOverlayVisible) { [self.hudController dismissAudioOverlayAnimated:NO]; }
  if (!fh) { [self.input dismissSoftKeyboard]; }
  [self.shortcutBarController updateVisibilityAnimated:NO];
  [self.input setSuspendedForOverlay:YES]; [self.videoPointerInteraction invalidate];
}
- (void)switchPopoverDidDismissOverlay:(AFStreamSwitchPopoverController *)c animated:(BOOL)anim { (void)c; [self handleOverlayDismissedAnimated:anim]; }
- (void)switchPopoverBringBannerToFront:(AFStreamSwitchPopoverController *)c { (void)c; [self.hudController bringBannerToFront]; }
- (void)switchPopover:(AFStreamSwitchPopoverController *)c showBanner:(NSString *)t autoHideSec:(NSTimeInterval)sec { (void)c; [self.hudController showBannerText:t autoHideSec:sec]; }
- (void)switchPopoverRequestDisconnectSession:(AFStreamSwitchPopoverController *)c {
  (void)c; void (^cb)(void) = self.onRequestStopSession; self.onRequestStopSession = nil;
  if (cb != nil) { cb(); } [self closeWithReason:AFStreamExitUser message:nil];
}
- (nullable void (^)(AFStreamSwitchListBlock))switchPopoverFetchDevicesHandler:(AFStreamSwitchPopoverController *)c { (void)c; return self.onFetchSwitchDevices; }
- (nullable void (^)(NSString *, AFStreamSwitchResultBlock))switchPopoverRequestSwitchHandler:(AFStreamSwitchPopoverController *)c { (void)c; return self.onRequestSwitchDevice; }
- (nullable void (^)(AFStreamDisplayResultBlock))switchPopoverFetchDisplaysHandler:(AFStreamSwitchPopoverController *)c { (void)c; return self.onFetchDisplays; }
- (nullable void (^)(NSDictionary<NSString *, id> *, AFStreamDisplayResultBlock))switchPopoverApplyLayoutHandler:(AFStreamSwitchPopoverController *)c { (void)c; return self.onApplyLayout; }

- (BOOL)shortcutBarUseChineseUI:(AFStreamShortcutBarController *)c { (void)c; return self.config.useChineseUI; }
- (BOOL)shortcutBarIsHostInactive:(AFStreamShortcutBarController *)c { (void)c; return (self.closed || self.minimizedToHome || self.inBackground); }
- (BOOL)shortcutBarIsAnyOverlayVisible:(AFStreamShortcutBarController *)c { (void)c; return self.isAnyOverlayVisible; }
- (BOOL)shortcutBarIsHudHidden:(AFStreamShortcutBarController *)c { (void)c; return (self.hudController.hudState == AFHudStateHidden); }
- (BOOL)shortcutBarIsSecureInputActive:(AFStreamShortcutBarController *)c { (void)c; return self.hudController.secureInputActive; }
- (void)shortcutBarDidChangeUserVisible:(AFStreamShortcutBarController *)c { (void)c; [self.hudController updateShortcutButtonAppearance]; }
- (void)shortcutBar:(AFStreamShortcutBarController *)c didTriggerAction:(AFStreamShortcutAction)act { (void)c; [self.input performShortcutAction:act]; }
- (void)shortcutBar:(AFStreamShortcutBarController *)c showBanner:(NSString *)t autoHideSec:(NSTimeInterval)sec { (void)c; [self.hudController showBannerText:t autoHideSec:sec]; }
- (nullable void (^)(NSData *, AFStreamSwitchResultBlock))shortcutBarClipboardPngSyncHandler:(AFStreamShortcutBarController *)c { (void)c; return self.onSyncClipboardPng; }

#pragma mark - Crypto, Decoder & Input Delegates

- (void)streamCryptoDidConnect {}
- (void)streamCryptoDidUpdateRttMs:(uint32_t)rttMs { (void)rttMs; }

- (void)syncFrameNoCursorFlags:(uint32_t)flags {
  if ((flags & AF_VFLAG_CURSOR_VALID) == 0u) { return; }
  BOOL frameNoCursor = ((flags & AF_VFLAG_NO_CURSOR) != 0u);
  if (_lastFrameNoCursorValid && _lastFrameNoCursor == frameNoCursor) { return; }
  _lastFrameNoCursorValid = YES; _lastFrameNoCursor = frameNoCursor;
  __weak __typeof__(self) weakSelf = self;
  dispatch_async(dispatch_get_main_queue(), ^{
    __strong __typeof__(weakSelf) s = weakSelf;
    if (s != nil && !s.closed && [s.pointerState updateNoCursorEnabled:frameNoCursor]) {
      s.config.noCursor = frameNoCursor; [s.videoPointerInteraction invalidate];
    }
  });
}

- (void)streamCryptoDidReceiveVideoFrame:(NSData *)payload flags:(uint32_t)flags frameSeq:(uint32_t)seq captureUs:(uint64_t)capUs {
  if (self.closed || self.minimizedToHome) { return; }
  [self syncFrameNoCursorFlags:flags];
  [self.decoder enqueueFrameData:payload flags:flags frameSeq:seq captureUs:capUs];
}

- (void)streamCryptoDidUpdateSecureInput:(BOOL)active {
  __weak __typeof__(self) weakSelf = self;
  dispatch_async(dispatch_get_main_queue(), ^{
    __strong __typeof__(weakSelf) s = weakSelf;
    if (s != nil && !s.closed) { [s.hudController updateSecureInputBannerActive:active isMacHost:s.config.isMacHost]; }
  });
}

- (void)streamCryptoDidDisconnectWithError:(nullable NSError *)error authFailed:(BOOL)authFailed {
  AFStreamExitReason reason = self.switchingToProDraw ? AFStreamExitSwitchProDraw
                                                      : (authFailed ? AFStreamExitAuthFailed : AFStreamExitDisconnected);
  NSString *msg = error.localizedDescription;
  __weak __typeof__(self) weakSelf = self;
  dispatch_async(dispatch_get_main_queue(), ^{ [weakSelf closeWithReason:reason message:msg]; });
}

- (void)streamDecoderNeedsIdr:(AFStreamDecoder *)d reason:(NSString *)r { (void)d; (void)r; if (!self.closed) { [self.crypto requestIdr]; } }
- (void)streamDecoder:(AFStreamDecoder *)d didUpdateVideoSize:(CGSize)sz {
  (void)d; __weak __typeof__(self) weakSelf = self;
  dispatch_async(dispatch_get_main_queue(), ^{
    __strong __typeof__(weakSelf) s = weakSelf;
    if (s != nil && !s.closed) { s->_currentVideoSize = sz; [s updateVideoLayout]; }
  });
}
- (void)streamDecoderNeedsFallback420:(AFStreamDecoder *)d {
  (void)d; __weak __typeof__(self) w = self;
  dispatch_async(dispatch_get_main_queue(), ^{ [w closeWithReason:AFStreamExitFallback420 message:nil]; });
}

- (void)streamInput:(AFStreamInput *)i hardwareKeyboardChanged:(BOOL)a { (void)i; (void)a; __weak __typeof__(self) w = self; dispatch_async(dispatch_get_main_queue(), ^{ [w.hudController updateButtonVisibility]; }); }
- (void)streamInput:(AFStreamInput *)i hardwareMouseChanged:(BOOL)a { (void)i; (void)a; __weak __typeof__(self) w = self; dispatch_async(dispatch_get_main_queue(), ^{ [w setNeedsUpdateOfPrefersPointerLocked]; }); }
- (void)streamInputDidRequestToggleHud:(AFStreamInput *)i {
  (void)i;
  if (self.switchPopoverController.switchingDevice || self.switchPopoverController.arrangeInFlight) { return; }
  if (self.isAnyOverlayVisible) { [self dismissAnyOverlayAnimated:YES]; return; }
  [self.hudController handleLocalHudShortcutToggle];
}
- (void)streamInputDidRequestCloseOverlay:(AFStreamInput *)i {
  (void)i;
  if (self.switchPopoverController.switchingDevice || self.switchPopoverController.arrangeInFlight) { return; }
  if (self.isAnyOverlayVisible) { [self dismissAnyOverlayAnimated:YES]; }
}
- (void)streamInputDidToggleKeyboardPan:(AFStreamInput *)i { (void)i; [self.keyboardAvoidance toggleManualPan]; }
- (void)streamInputDidUpdateInteractionAnchor:(AFStreamInput *)i {
  (void)i;
  [self.keyboardAvoidance handleInteractionAnchorUpdated];
}
- (void)streamInput:(AFStreamInput *)i didEmitBannerHint:(NSString *)msg {
  (void)i; if (self.closed || msg.length == 0u) { return; }
  __weak __typeof__(self) weakSelf = self;
  void (^show)(void) = ^{
    __strong __typeof__(weakSelf) s = weakSelf;
    if (s != nil && !s.closed && !s.hudController.secureInputActive) { [s.hudController showBannerText:msg autoHideSec:2.0]; }
  };
  if ([NSThread isMainThread]) { show(); } else { dispatch_async(dispatch_get_main_queue(), show); }
}
- (void)streamInput:(AFStreamInput *)i softKeyboardVisibilityChanged:(BOOL)visible {
  (void)i; if (self.closed) { return; }
  __weak __typeof__(self) weakSelf = self;
  void (^sync)(void) = ^{
    __strong __typeof__(weakSelf) s = weakSelf;
    if (s == nil || s.closed) { return; }
    s.shortcutBarController.softKeyboardVisible = visible;
    [s.shortcutBarController updateVisibilityAnimated:YES];
    if (!visible && (s.keyboardAvoidance.keyboardVisible || s.keyboardAvoidance.currentShiftY > 0.0)) { [s.keyboardAvoidance resetAnimated:YES]; }
    if (!visible && !s.inBackground && !s.minimizedToHome && !s.isAnyOverlayVisible) { [s becomeFirstResponder]; }
  };
  if ([NSThread isMainThread]) { sync(); } else { dispatch_async(dispatch_get_main_queue(), sync); }
}
- (void)streamInput:(AFStreamInput *)i didRequestPasteIpadImage:(UIImage *)image { (void)i; [self.shortcutBarController handlePasteIpadImage:image]; }

#pragma mark - Idempotent Close & Teardown

- (void)handleWillTerminate:(NSNotification *)note { (void)note; [self terminateActiveStreamForAppExit]; }

- (void)terminateActiveStreamForAppExit {
  if (self.closed) { return; }
  void (^stopCb)(void) = self.onRequestStopSession; self.onRequestStopSession = nil;
  if (stopCb != nil) { stopCb(); }
  [self closeWithReason:AFStreamExitDisconnected message:nil];
}

- (void)forceCloseWithReason:(AFStreamExitReason)reason message:(nullable NSString *)message {
  if ([NSThread isMainThread]) { [self closeWithReason:reason message:message]; }
  else { __weak __typeof__(self) w = self; dispatch_async(dispatch_get_main_queue(), ^{ [w closeWithReason:reason message:message]; }); }
}

- (void)teardownStreamResources {
  [self dismissAnyOverlayAnimated:NO];
  [self.shortcutBarController hideForLifecycle]; [self.keyboardAvoidance resetAnimated:NO];
  [self.keyboardAvoidance stopObserving]; [self.hudController stopBatteryMonitoring]; [self.hudController invalidateTimers];
  [self setPointerHiddenActive:NO removeInteraction:YES]; [self setStreamIdleTimerDisabled:NO];
  [[NSNotificationCenter defaultCenter] removeObserver:self];
  self.decoder.onVideoAnchor = nil; [self.input stopAndReleaseAll];
  [self.audioCoordinator stopAndReset]; [self.crypto stop]; [self.decoder invalidate]; [self.config clearSecrets];
  self.onRequestSwitchProDraw = nil; self.onRequestStopSession = nil;
  self.onRequestMinimizeToHome = nil; self.onSetMicEnabled = nil; self.onSyncClipboardPng = nil;
  self.onFetchDisplays = nil; self.onApplyLayout = nil;
  self.onFetchSwitchDevices = nil; self.onRequestSwitchDevice = nil; self.onCancelSwitchDevice = nil;
}

- (void)teardownForReplacementWithReason:(AFStreamExitReason)reason {
  if (self.closed) { return; }
  NSLog(@"[AFStreamVC] exit reason=%s(%ld) replace=1",
        af_exit_reason_name(reason), (long)reason);
  self.closed = YES; AFStreamDismissBlock dismissCb = self.onDismiss; self.onDismiss = nil;
  _pendingDismiss = NO; _pendingDismissBlock = nil;
  [self teardownStreamResources]; if (dismissCb != nil) { dismissCb(reason, nil); }
}

- (void)closeWithReason:(AFStreamExitReason)reason message:(nullable NSString *)message {
  if (self.closed) { return; }
  NSLog(@"[AFStreamVC] exit reason=%s(%ld) has_msg=%d",
        af_exit_reason_name(reason), (long)reason, (message.length > 0u) ? 1 : 0);
  self.closed = YES; _pendingReason = reason; _pendingMessage = [message copy];
  _pendingDismissBlock = self.onDismiss; self.onDismiss = nil;
  [self teardownStreamResources];
  if (self.transitionCoordinator != nil) {
    _pendingDismiss = YES; __weak __typeof__(self) weakSelf = self;
    [self.transitionCoordinator animateAlongsideTransition:nil completion:^(id<UIViewControllerTransitionCoordinatorContext> ctx) {
      (void)ctx; dispatch_async(dispatch_get_main_queue(), ^{ [weakSelf flushPendingDismissAnimated:NO]; });
    }];
    return;
  }
  if (self.isBeingPresented || (!_viewHasAppeared && self.presentingViewController != nil)) { _pendingDismiss = YES; return; }
  [self performDismissAnimated:(self.presentingViewController != nil)];
}

- (void)flushPendingDismissAnimated:(BOOL)animated {
  if (!_pendingDismiss || self.isBeingPresented || self.transitionCoordinator != nil) { return; }
  _pendingDismiss = NO; [self performDismissAnimated:animated];
}

- (void)performDismissAnimated:(BOOL)animated {
  AFStreamDismissBlock dismissCb = _pendingDismissBlock;
  AFStreamExitReason reason = _pendingReason; NSString *msg = _pendingMessage;
  _pendingDismissBlock = nil; _pendingMessage = nil;
  if (self.presentingViewController != nil && !self.isBeingDismissed) {
    [self dismissViewControllerAnimated:animated completion:^{ if (dismissCb != nil) { dismissCb(reason, msg); } }];
  } else if (dismissCb != nil) { dismissCb(reason, msg); }
}

@end

@implementation AFStreamViewController (MinimizeLifecycle)

- (void)prepareForMinimizeToHome {
  if (self.closed || self.minimizedToHome) { return; }
  self.minimizedToHome = YES;
  if (self.switchPopoverController.switchingDevice && self.onCancelSwitchDevice != nil) { self.onCancelSwitchDevice(); }
  [self dismissAnyOverlayAnimated:NO];
  [self.hudController applyHudState:AFHudStateCollapsed animated:NO];
  [self pausePipelinesForInactiveSuspendInput:YES];
  [self.crypto sendReleaseAll];
}

- (void)resumeFromHomePresentation {
  if (self.closed) { return; }
  self.minimizedToHome = NO; self.inBackground = NO;
  [self.input setSuspendedForOverlay:NO];
  [self resumePipelinesForForeground];
  [self refreshLocalizedUI];
  [self.hudController applyHudState:AFHudStateCollapsed animated:NO];
}

@end

#endif /* TARGET_OS_IPHONE */
