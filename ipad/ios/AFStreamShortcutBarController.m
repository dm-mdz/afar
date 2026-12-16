/**
 ******************************************************************************
 * @file    AFStreamShortcutBarController.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 直连悬浮快捷胶囊与平板截图粘贴控制器实现。
 ******************************************************************************
 */

#import "AFStreamShortcutBarController.h"

#if TARGET_OS_IPHONE

#import "AFStreamGlassUI.h"
#import "AFStreamTypes.h"
#import <QuartzCore/QuartzCore.h>
#include <math.h>

static const UIViewAnimationOptions kAFScAnimOpts =
    UIViewAnimationOptionBeginFromCurrentState | UIViewAnimationOptionAllowUserInteraction;

static NSData * _Nullable AFScEncodeClipboardPng(UIImage *image) {
  if (image == nil) { return nil; }
  @autoreleasepool {
    NSData *png = UIImagePNGRepresentation(image);
    if (AFStreamValidateClipboardPngData(png)) { return png; }
    png = nil;
  }
  CGSize sz = image.size;
  CGFloat scale = (image.scale > 0.0) ? image.scale : 1.0;
  CGFloat pxW = sz.width * scale;
  CGFloat pxH = sz.height * scale;
  CGFloat maxSide = MAX(pxW, pxH);
  if (maxSide <= 0.0) { return nil; }
  UIGraphicsImageRendererFormat *fmt = [UIGraphicsImageRendererFormat defaultFormat];
  fmt.scale = 1.0;
  fmt.opaque = NO;
  fmt.preferredRange = UIGraphicsImageRendererFormatRangeStandard;
  CGFloat curRatio = MIN(2560.0 / maxSide, 0.75);
  for (int pass = 0; pass < 2; pass++) {
    @autoreleasepool {
      CGSize outSz = CGSizeMake(MAX(1.0, floor(pxW * curRatio)), MAX(1.0, floor(pxH * curRatio)));
      UIGraphicsImageRenderer *renderer = [[UIGraphicsImageRenderer alloc] initWithSize:outSz format:fmt];
      UIImage *scaled = [renderer imageWithActions:^(UIGraphicsImageRendererContext *ctx) {
        (void)ctx;
        [image drawInRect:CGRectMake(0.0, 0.0, outSz.width, outSz.height)];
      }];
      NSData *resizedPng = UIImagePNGRepresentation(scaled);
      if (AFStreamValidateClipboardPngData(resizedPng)) { return resizedPng; }
    }
    curRatio *= 0.75;
  }
  return nil;
}

@interface AFStreamShortcutBarController ()
@property (nonatomic, weak) UIView *hostView;
@property (nonatomic, weak) UIView *videoHostView;
@property (nonatomic, strong, nullable) UIView *barView;
@property (nonatomic, strong, nullable) UIStackView *barStack;
@property (nonatomic, strong, nullable) UIVisualEffectView *barBlurView;
@property (nonatomic, strong, nullable) NSLayoutConstraint *barCenterX;
@property (nonatomic, strong, nullable) NSLayoutConstraint *barCenterY;
@property (nonatomic, assign, readwrite) BOOL userVisible;
@property (nonatomic, assign) BOOL posInited;
@property (nonatomic, assign) CGFloat normX;
@property (nonatomic, assign) CGFloat normY;
@property (nonatomic, assign) CGPoint dragStart;
@property (nonatomic, assign) BOOL dragging;
@property (nonatomic, assign) NSUInteger animGen;
@property (nonatomic, assign) BOOL clipboardSyncInFlight;
@property (nonatomic, assign) NSUInteger clipboardSyncGen;
@end

@implementation AFStreamShortcutBarController

- (instancetype)initWithHostView:(UIView *)hostView videoHostView:(UIView *)videoHostView {
  self = [super init];
  if (self != nil) {
    _hostView = hostView;
    _videoHostView = videoHostView;
  }
  return self;
}

- (UIButton *)makeCapsuleButtonWithTitle:(NSString *)title
                                   accId:(NSString *)accId
                                  action:(AFStreamShortcutAction)act {
  UIButtonConfiguration *cfg = [UIButtonConfiguration filledButtonConfiguration];
  UIColor *fg = AFGlassWhite(0.95);
  cfg.baseBackgroundColor = AFGlassWhite(0.09);
  cfg.baseForegroundColor = fg;
  cfg.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
  cfg.background.strokeWidth = 0.0;
  cfg.titleLineBreakMode = NSLineBreakByClipping;
  cfg.contentInsets = NSDirectionalEdgeInsetsMake(0.0, 9.5, 0.0, 9.5);
  cfg.attributedTitle = [[NSAttributedString alloc]
      initWithString:title
          attributes:@{ NSFontAttributeName : [UIFont systemFontOfSize:12.0 weight:UIFontWeightMedium],
                        NSForegroundColorAttributeName : fg }];
  UIButton *btn = [UIButton buttonWithConfiguration:cfg primaryAction:nil];
  btn.translatesAutoresizingMaskIntoConstraints = NO;
  btn.accessibilityIdentifier = accId;
  btn.tag = (NSInteger)act;
  btn.pointerInteractionEnabled = YES;
  if (@available(iOS 15.0, *)) { btn.focusEffect = nil; }
  [btn.heightAnchor constraintEqualToConstant:28.0].active = YES;
  [btn addTarget:self action:@selector(handleActionTapped:) forControlEvents:UIControlEventTouchUpInside];
  return btn;
}

- (NSArray<UIView *> *)buildCapsuleItems {
  BOOL zh = [self.delegate shortcutBarUseChineseUI:self];
  UIView *grip = [[UIView alloc] init];
  grip.translatesAutoresizingMaskIntoConstraints = NO;
  grip.userInteractionEnabled = NO;
  grip.backgroundColor = AFGlassWhite(0.24);
  grip.layer.cornerRadius = 1.5;
  AFGlassPinSize(grip, 3.0, 14.0);

  UIView *sep = [[UIView alloc] init];
  sep.translatesAutoresizingMaskIntoConstraints = NO;
  sep.userInteractionEnabled = NO;
  sep.backgroundColor = AFGlassWhite(0.16);
  AFGlassPinSize(sep, 1.0, 16.0);

  UIButton *closeBtn = AFGlassMakeCircleIconButton(@"xmark", 11.5, UIImageSymbolWeightSemibold,
                                                   AFGlassWhite(0.68), AFGlassWhite(0.06));
  closeBtn.accessibilityIdentifier = @"afar_shortcut_close";
  closeBtn.accessibilityLabel = zh ? @"关闭快捷栏" : @"Close shortcuts";
  [closeBtn addTarget:self action:@selector(handleCloseTapped) forControlEvents:UIControlEventTouchUpInside];

  UIButton *bkspBtn = [self makeCapsuleButtonWithTitle:(zh ? @"退格" : @"Bksp")
                                                 accId:@"afar_shortcut_backspace"
                                                action:AFStreamShortcutBackspace];
  bkspBtn.accessibilityLabel = zh ? @"退格" : @"Backspace";

  return @[
    grip,
    [self makeCapsuleButtonWithTitle:(zh ? @"复制" : @"Copy") accId:@"afar_shortcut_copy"
                              action:AFStreamShortcutCopy],
    [self makeCapsuleButtonWithTitle:(zh ? @"粘贴" : @"Paste") accId:@"afar_shortcut_paste"
                              action:AFStreamShortcutPasteHost],
    [self makeCapsuleButtonWithTitle:(zh ? @"贴平板" : @"iPad Paste") accId:@"afar_shortcut_paste_ipad"
                              action:AFStreamShortcutPasteIpad],
    [self makeCapsuleButtonWithTitle:(zh ? @"全选" : @"All") accId:@"afar_shortcut_select_all"
                              action:AFStreamShortcutSelectAll],
    [self makeCapsuleButtonWithTitle:@"Tab" accId:@"afar_shortcut_tab" action:AFStreamShortcutTab],
    [self makeCapsuleButtonWithTitle:@"Esc" accId:@"afar_shortcut_esc" action:AFStreamShortcutEsc],
    bkspBtn,
    [self makeCapsuleButtonWithTitle:(zh ? @"回车" : @"Return") accId:@"afar_shortcut_return"
                              action:AFStreamShortcutReturn],
    sep,
    closeBtn,
  ];
}

- (void)setupInHostView {
  UIView *host = self.hostView;
  if (host == nil) { return; }
  AFGlassSpec scSpec = { UIBlurEffectStyleSystemThinMaterialDark, 16.0, 0.20, 0.28f, 14.0, 3.0 };
  UIVisualEffectView *blur = nil;
  UIView *bar = AFGlassMakeView(scSpec, AFGlassDarkTint(0.36), nil, &blur);
  bar.accessibilityIdentifier = @"afar_stream_shortcut_bar";
  bar.hidden = YES;
  bar.alpha = 0.0;
  bar.userInteractionEnabled = NO;
  self.barBlurView = blur;

  UIStackView *stack = AFGlassMakeStack([self buildCapsuleItems], UILayoutConstraintAxisHorizontal, 4.0);
  [bar addSubview:stack];
  self.barStack = stack;
  AFGlassPinEdges(stack, bar, 4.0, 7.0);

  UIPanGestureRecognizer *drag = [[UIPanGestureRecognizer alloc] initWithTarget:self action:@selector(handlePan:)];
  drag.allowedTouchTypes = @[ @(UITouchTypeDirect), @(UITouchTypeIndirectPointer), @(UITouchTypePencil) ];
  [bar addGestureRecognizer:drag];

  [host addSubview:bar];
  self.barView = bar;
  self.barCenterX = [bar.centerXAnchor constraintEqualToAnchor:host.leadingAnchor constant:240.0];
  self.barCenterY = [bar.centerYAnchor constraintEqualToAnchor:host.topAnchor constant:240.0];
  [NSLayoutConstraint activateConstraints:@[ self.barCenterX, self.barCenterY ]];
}

- (BOOL)computeSafeRangeMinX:(CGFloat *)minX maxX:(CGFloat *)maxX minY:(CGFloat *)minY maxY:(CGFloat *)maxY {
  UIView *host = self.hostView;
  UIView *bar = self.barView;
  if (host == nil || bar == nil) { return NO; }
  CGRect b = host.bounds;
  if (b.size.width <= 0.0 || b.size.height <= 0.0) { return NO; }
  UIEdgeInsets ins = host.safeAreaInsets;
  CGSize sz = bar.bounds.size;
  if (sz.width <= 1.0 || sz.height <= 1.0) {
    sz = [bar systemLayoutSizeFittingSize:UILayoutFittingCompressedSize];
  }
  CGFloat halfW = MAX(sz.width * 0.5, 160.0);
  CGFloat halfH = MAX(sz.height * 0.5, 18.0);
  CGFloat loX = ins.left + 14.0 + halfW;
  CGFloat hiX = b.size.width - ins.right - 14.0 - halfW;
  if (hiX < loX) { loX = b.size.width * 0.5; hiX = loX; }
  CGFloat loY = ins.top + 14.0 + halfH;
  CGFloat hiY = b.size.height - ins.bottom - 18.0 - halfH;
  if (hiY < loY) { hiY = loY; }
  *minX = loX; *maxX = hiX; *minY = loY; *maxY = hiY;
  return YES;
}

- (void)clampPositionIfNeeded {
  UIView *host = self.hostView;
  if (host == nil || self.barView == nil) { return; }
  CGFloat minX = 0.0, maxX = 0.0, minY = 0.0, maxY = 0.0;
  if (![self computeSafeRangeMinX:&minX maxX:&maxX minY:&minY maxY:&maxY]) { return; }
  CGRect b = host.bounds;
  if (!self.posInited) {
    self.posInited = YES;
    CGFloat defX = MIN(MAX(b.size.width * 0.62, minX), maxX);
    self.normX = defX / b.size.width;
    self.normY = maxY / b.size.height;
  }
  if (self.dragging) {
    self.barCenterX.constant = MIN(MAX(self.barCenterX.constant, minX), maxX);
    self.barCenterY.constant = MIN(MAX(self.barCenterY.constant, minY), maxY);
  } else {
    self.barCenterX.constant = MIN(MAX(self.normX * b.size.width, minX), maxX);
    self.barCenterY.constant = MIN(MAX(self.normY * b.size.height, minY), maxY);
  }
}

- (void)handlePan:(UIPanGestureRecognizer *)pan {
  UIView *host = self.hostView;
  CGFloat minX = 0.0, maxX = 0.0, minY = 0.0, maxY = 0.0;
  if (host == nil || ![self computeSafeRangeMinX:&minX maxX:&maxX minY:&minY maxY:&maxY]) { return; }
  CGRect b = host.bounds;
  if (pan.state == UIGestureRecognizerStateBegan) {
    self.dragStart = CGPointMake(self.barCenterX.constant, self.barCenterY.constant);
    self.dragging = YES;
    return;
  }
  if (pan.state == UIGestureRecognizerStateChanged) {
    CGPoint tr = [pan translationInView:host];
    self.barCenterX.constant = MIN(MAX(self.dragStart.x + tr.x, minX), maxX);
    self.barCenterY.constant = MIN(MAX(self.dragStart.y + tr.y, minY), maxY);
    return;
  }
  if (pan.state == UIGestureRecognizerStateEnded || pan.state == UIGestureRecognizerStateCancelled) {
    self.dragging = NO;
    CGFloat cx = MIN(MAX(self.barCenterX.constant, minX), maxX);
    CGFloat cy = MIN(MAX(self.barCenterY.constant, minY), maxY);
    self.barCenterX.constant = cx;
    self.barCenterY.constant = cy;
    self.normX = cx / b.size.width;
    self.normY = cy / b.size.height;
  }
}

- (void)handleActionTapped:(UIButton *)sender {
  id<AFStreamShortcutBarDelegate> del = self.delegate;
  if (del == nil || [del shortcutBarIsHostInactive:self] || [del shortcutBarIsAnyOverlayVisible:self]) { return; }
  [del shortcutBar:self didTriggerAction:(AFStreamShortcutAction)sender.tag];
}

- (void)handleCloseTapped {
  self.userVisible = NO;
  [self updateVisibilityAnimated:YES];
}

- (void)toggleUserVisible {
  self.userVisible = !self.userVisible;
  [self.delegate shortcutBarDidChangeUserVisible:self];
}

- (void)updateVisibilityAnimated:(BOOL)animated {
  UIView *bar = self.barView;
  UIView *host = self.hostView;
  id<AFStreamShortcutBarDelegate> del = self.delegate;
  if (bar == nil || host == nil || del == nil) { return; }
  [del shortcutBarDidChangeUserVisible:self];
  BOOL show = AFShouldShowFloatingShortcutBar(self.userVisible,
                                              self.softKeyboardVisible,
                                              [del shortcutBarIsAnyOverlayVisible:self],
                                              [del shortcutBarIsHudHidden:self],
                                              [del shortcutBarIsHostInactive:self]);
  NSUInteger gen = ++self.animGen;
  [bar.layer removeAllAnimations];
  bar.userInteractionEnabled = show;
  if (show) {
    bar.hidden = NO;
    [host layoutIfNeeded];
    [self clampPositionIfNeeded];
    [host layoutIfNeeded];
    UIView *video = self.videoHostView;
    if (video != nil) { [host insertSubview:bar aboveSubview:video]; }
  }
  void (^changes)(void) = ^{ bar.alpha = show ? 1.0 : 0.0; };
  void (^done)(BOOL) = ^(BOOL finished) {
    (void)finished;
    if (self.animGen != gen) { return; }
    if (!show) { bar.hidden = YES; }
  };
  if (animated) {
    [UIView animateWithDuration:0.18 delay:0.0 options:kAFScAnimOpts animations:changes completion:done];
  } else {
    changes(); done(YES);
  }
}

- (void)hideForLifecycle {
  self.userVisible = NO;
  self.softKeyboardVisible = NO;
  self.dragging = NO;
  self.clipboardSyncInFlight = NO;
  self.clipboardSyncGen++;
  [self updateVisibilityAnimated:NO];
}

- (void)refreshLocalizedUI {
  UIStackView *stack = self.barStack;
  if (stack == nil) { return; }
  for (UIView *sub in [stack.arrangedSubviews copy]) {
    [stack removeArrangedSubview:sub];
    [sub removeFromSuperview];
  }
  for (UIView *item in [self buildCapsuleItems]) {
    [stack addArrangedSubview:item];
  }
  [self.barView layoutIfNeeded];
  [self clampPositionIfNeeded];
}

- (void)finishClipboardSyncOk:(BOOL)ok
                       errMsg:(nullable NSString *)errMsg
                           zh:(BOOL)zh
                          gen:(NSUInteger)gen {
  if (self.clipboardSyncGen != gen) { return; }
  self.clipboardSyncInFlight = NO;
  NSString *errSummary = @"none";
  if (!ok && errMsg.length > 0u) {
    NSString *clipped = (errMsg.length > 80u) ? [errMsg substringToIndex:80u] : errMsg;
    errSummary = [clipped stringByReplacingOccurrencesOfString:@"\n" withString:@" "];
  }
  NSLog(@"[AFShortcutBar] clip_img sync_done gen=%lu ok=%d err=%@",
        (unsigned long)gen, ok ? 1 : 0, errSummary);
  id<AFStreamShortcutBarDelegate> d = self.delegate;
  if (d == nil || [d shortcutBarIsHostInactive:self] || [d shortcutBarIsAnyOverlayVisible:self]) { return; }
  if (!ok) {
    if (![d shortcutBarIsSecureInputActive:self]) {
      NSString *msg = (errMsg.length > 0u) ? errMsg
          : (zh ? @"同步截图到电脑失败" : @"Failed to send image to computer");
      [d shortcutBar:self showBanner:msg autoHideSec:2.6];
    }
    return;
  }
  __weak __typeof__(self) weakSelf = self;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(60 * NSEC_PER_MSEC)),
                 dispatch_get_main_queue(), ^{
    __strong __typeof__(weakSelf) s = weakSelf;
    if (s == nil || s.clipboardSyncGen != gen) { return; }
    id<AFStreamShortcutBarDelegate> d2 = s.delegate;
    if (d2 == nil || [d2 shortcutBarIsHostInactive:s] || [d2 shortcutBarIsAnyOverlayVisible:s]) { return; }
    [d2 shortcutBar:s didTriggerAction:AFStreamShortcutPasteHost];
    if (![d2 shortcutBarIsSecureInputActive:s]) {
      [d2 shortcutBar:s showBanner:(zh ? @"已粘贴平板截图" : @"Pasted iPad image") autoHideSec:1.8];
    }
  });
}

- (void)handlePasteIpadImage:(UIImage *)image {
  id<AFStreamShortcutBarDelegate> del = self.delegate;
  if (del == nil || [del shortcutBarIsHostInactive:self] || [del shortcutBarIsAnyOverlayVisible:self] ||
      image == nil) {
    return;
  }
  BOOL zh = [del shortcutBarUseChineseUI:self];
  if (self.clipboardSyncInFlight) {
    if (![del shortcutBarIsSecureInputActive:self]) {
      [del shortcutBar:self showBanner:(zh ? @"正在粘贴截图…" : @"Pasting image…") autoHideSec:2.0];
    }
    return;
  }
  void (^syncCb)(NSData *, AFStreamSwitchResultBlock) = [del shortcutBarClipboardPngSyncHandler:self];
  if (syncCb == nil) {
    if (![del shortcutBarIsSecureInputActive:self]) {
      [del shortcutBar:self
            showBanner:(zh ? @"当前会话不支持粘贴截图" : @"Image paste unavailable in this session")
           autoHideSec:2.2];
    }
    return;
  }
  self.clipboardSyncInFlight = YES;
  NSUInteger gen = ++self.clipboardSyncGen;
  if (![del shortcutBarIsSecureInputActive:self]) {
    [del shortcutBar:self showBanner:(zh ? @"正在粘贴截图…" : @"Pasting image…") autoHideSec:10.0];
  }
  __weak __typeof__(self) weakSelf = self;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    NSData *pngData = AFScEncodeClipboardPng(image);
    if (pngData == nil) {
      NSLog(@"[AFShortcutBar] clip_img encode_fail gen=%lu size=%.0fx%.0f scale=%.1f",
            (unsigned long)gen, image.size.width, image.size.height, image.scale);
      dispatch_async(dispatch_get_main_queue(), ^{
        __strong __typeof__(weakSelf) s = weakSelf;
        if (s == nil || s.clipboardSyncGen != gen) { return; }
        s.clipboardSyncInFlight = NO;
        id<AFStreamShortcutBarDelegate> d = s.delegate;
        if (d == nil || [d shortcutBarIsHostInactive:s] ||
            [d shortcutBarIsAnyOverlayVisible:s] || [d shortcutBarIsSecureInputActive:s]) { return; }
        [d shortcutBar:s
            showBanner:(zh ? @"截图过大或格式不支持（上限 10MB）" : @"Image too large or unsupported (max 10MB)")
           autoHideSec:2.5];
      });
      return;
    }
    NSLog(@"[AFShortcutBar] clip_img sync_start gen=%lu bytes=%lu",
          (unsigned long)gen, (unsigned long)pngData.length);
    syncCb(pngData, ^(BOOL ok, NSString * _Nullable errMsg) {
      dispatch_async(dispatch_get_main_queue(), ^{
        [weakSelf finishClipboardSyncOk:ok errMsg:errMsg zh:zh gen:gen];
      });
    });
  });
}

- (BOOL)isBarVisible {
  UIView *bar = self.barView;
  return (bar != nil && !bar.hidden && bar.alpha > 0.01);
}

- (CGRect)barFrame {
  return self.barView ? self.barView.frame : CGRectZero;
}

- (BOOL)ownsTouchView:(UIView *)view {
  UIView *bar = self.barView;
  return (bar != nil && !bar.hidden && [view isDescendantOfView:bar]);
}

@end

#endif /* TARGET_OS_IPHONE */
