/**
 ******************************************************************************
 * @file    AFStreamSwitchPopoverController.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 直连 HUD 切设备弹层与屏幕排列浮层协同控制器实现。
 ******************************************************************************
 */

#import "AFStreamSwitchPopoverController.h"

#if TARGET_OS_IPHONE

#import "AFArrangeOverlayView.h"
#import "AFStreamGlassUI.h"

static UIView *AFMakeSwitchIconBox(BOOL isCurrent) {
  UIView *box = [[UIView alloc] init];
  box.translatesAutoresizingMaskIntoConstraints = NO;
  box.userInteractionEnabled = NO;
  box.backgroundColor = AFGlassWhite(isCurrent ? 0.14 : 0.09);
  box.layer.cornerRadius = 9.0;
  UIImageView *iv = [[UIImageView alloc]
      initWithImage:AFGlassSymbolImage(@"desktopcomputer", 14.0, UIImageSymbolWeightMedium)];
  iv.translatesAutoresizingMaskIntoConstraints = NO;
  iv.userInteractionEnabled = NO;
  iv.contentMode = UIViewContentModeCenter;
  iv.tintColor = isCurrent ? AFGlassYellow(1.0) : AFGlassWhite(0.90);
  [box addSubview:iv];
  AFGlassPinSize(box, 30.0, 30.0);
  [NSLayoutConstraint activateConstraints:@[
    [iv.centerXAnchor constraintEqualToAnchor:box.centerXAnchor],
    [iv.centerYAnchor constraintEqualToAnchor:box.centerYAnchor],
  ]];
  return box;
}

static UIView *AFMakeSwitchTailView(AFSwitchDeviceItem *item, BOOL zh) {
  UIView *tail = nil;
  if (item.isCurrent) {
    UIView *badge = [[UIView alloc] init];
    badge.translatesAutoresizingMaskIntoConstraints = NO;
    badge.userInteractionEnabled = NO;
    badge.backgroundColor = AFGlassYellow(0.18);
    badge.layer.cornerRadius = 9.5;
    badge.layer.borderWidth = 0.75;
    badge.layer.borderColor = AFGlassYellow(0.36).CGColor;
    UILabel *lbl = AFGlassMakeLabel(zh ? @"当前" : @"Active", 11.0, UIFontWeightSemibold, AFGlassYellow(1.0));
    [badge addSubview:lbl];
    AFGlassPinEdges(lbl, badge, 3.0, 8.0);
    tail = badge;
  } else if (item.canSwitch) {
    UIImageView *iv = [[UIImageView alloc]
        initWithImage:AFGlassSymbolImage(@"chevron.right", 12.0, UIImageSymbolWeightSemibold)];
    iv.translatesAutoresizingMaskIntoConstraints = NO;
    iv.userInteractionEnabled = NO;
    iv.tintColor = AFGlassWhite(0.52);
    tail = iv;
  } else if (item.probing) {
    tail = AFGlassMakeLabel(zh ? @"检测中" : @"Checking", 11.0, UIFontWeightMedium, AFGlassWhite(0.58));
  } else {
    tail = AFGlassMakeLabel(zh ? @"离线" : @"Offline", 11.0, UIFontWeightMedium, AFGlassWhite(0.45));
  }
  [tail setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
  [tail setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
  return tail;
}

@interface AFStreamSwitchPopoverController ()
@property (nonatomic, weak) UIView *hostView;
@property (nonatomic, strong, nullable) UIView *switchOverlay;
@property (nonatomic, strong, nullable) UIView *switchCard;
@property (nonatomic, strong, nullable) UIScrollView *switchScrollView;
@property (nonatomic, strong, nullable) UIStackView *switchListStack;
@property (nonatomic, strong, nullable) UIActivityIndicatorView *switchSpinner;
@property (nonatomic, strong, nullable) UILabel *switchStatusLabel;
@property (nonatomic, copy, nullable) NSArray<AFSwitchDeviceItem *> *switchItems;
@property (nonatomic, assign, readwrite) BOOL switchOverlayVisible;
@property (nonatomic, assign) NSUInteger switchReqGen;
@property (nonatomic, assign, readwrite) BOOL switchingDevice;
@property (nonatomic, strong, nullable) AFArrangeOverlayView *arrangeOverlay;
@property (nonatomic, assign, readwrite) BOOL arrangeOverlayVisible;
@property (nonatomic, assign) NSUInteger arrangeReqGen;
@property (nonatomic, assign, readwrite) BOOL arrangeInFlight;
@end

@implementation AFStreamSwitchPopoverController

- (instancetype)initWithHostView:(UIView *)hostView {
  self = [super init];
  if (self != nil) {
    _hostView = hostView;
  }
  return self;
}

- (AFStreamSessionConfig *)config {
  return [self.delegate switchPopoverConfig:self];
}

- (BOOL)hostClosed {
  id<AFStreamSwitchPopoverDelegate> del = self.delegate;
  return (del == nil || [del switchPopoverIsHostClosed:self]);
}

#pragma mark - Switch Device Overlay Builder

- (void)layoutSwitchCard:(UIView *)card inBg:(UIView *)bg hdr:(UIView *)hdr
              arrangeTop:(nullable UIView *)arrangeTop stRow:(UIView *)stRow
                  scroll:(UIScrollView *)scroll list:(UIView *)list
                  footer:(nullable UIView *)footer scrollMaxH:(CGFloat)scrollMaxH {
  UIView *aboveStatus = (arrangeTop != nil) ? arrangeTop : hdr;
  NSLayoutConstraint *prefW = [card.widthAnchor constraintEqualToConstant:340.0];
  prefW.priority = UILayoutPriorityDefaultHigh;
  NSMutableArray<NSLayoutConstraint *> *cs = [NSMutableArray arrayWithArray:@[
    [card.centerXAnchor constraintEqualToAnchor:bg.centerXAnchor],
    [card.centerYAnchor constraintEqualToAnchor:bg.centerYAnchor],
    prefW,
    [card.widthAnchor constraintLessThanOrEqualToAnchor:bg.safeAreaLayoutGuide.widthAnchor constant:-28.0],
    [card.heightAnchor constraintLessThanOrEqualToAnchor:bg.heightAnchor multiplier:0.78],
    [hdr.topAnchor constraintEqualToAnchor:card.topAnchor constant:14.0],
    [hdr.leadingAnchor constraintEqualToAnchor:card.leadingAnchor constant:16.0],
    [hdr.trailingAnchor constraintEqualToAnchor:card.trailingAnchor constant:-14.0],
    [stRow.topAnchor constraintEqualToAnchor:aboveStatus.bottomAnchor constant:10.0],
    [stRow.leadingAnchor constraintEqualToAnchor:card.leadingAnchor constant:16.0],
    [stRow.trailingAnchor constraintLessThanOrEqualToAnchor:card.trailingAnchor constant:-16.0],
    [scroll.topAnchor constraintEqualToAnchor:stRow.bottomAnchor constant:10.0],
    [scroll.leadingAnchor constraintEqualToAnchor:card.leadingAnchor constant:14.0],
    [scroll.trailingAnchor constraintEqualToAnchor:card.trailingAnchor constant:-14.0],
    [scroll.heightAnchor constraintLessThanOrEqualToConstant:scrollMaxH],
    [list.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor],
    [list.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor],
    [list.leadingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.leadingAnchor],
    [list.trailingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.trailingAnchor],
    [list.widthAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.widthAnchor],
  ]];
  if (arrangeTop != nil) {
    [cs addObjectsFromArray:@[
      [arrangeTop.topAnchor constraintEqualToAnchor:hdr.bottomAnchor constant:10.0],
      [arrangeTop.leadingAnchor constraintEqualToAnchor:card.leadingAnchor constant:14.0],
      [arrangeTop.trailingAnchor constraintEqualToAnchor:card.trailingAnchor constant:-14.0],
    ]];
  }
  if (footer != nil) {
    [cs addObjectsFromArray:@[
      [footer.topAnchor constraintEqualToAnchor:scroll.bottomAnchor constant:10.0],
      [footer.leadingAnchor constraintEqualToAnchor:card.leadingAnchor constant:14.0],
      [footer.trailingAnchor constraintEqualToAnchor:card.trailingAnchor constant:-14.0],
      [footer.bottomAnchor constraintEqualToAnchor:card.bottomAnchor constant:-12.0],
    ]];
  } else {
    [cs addObject:[scroll.bottomAnchor constraintEqualToAnchor:card.bottomAnchor constant:-14.0]];
  }
  [NSLayoutConstraint activateConstraints:cs];
  NSLayoutConstraint *fitH = [scroll.heightAnchor constraintEqualToAnchor:list.heightAnchor];
  fitH.priority = UILayoutPriorityDefaultHigh;
  fitH.active = YES;
}

- (UIView *)buildSwitchArrangeTopRow {
  BOOL zh = self.config.useChineseUI;
  UIView *wrap = [[UIView alloc] init];
  wrap.translatesAutoresizingMaskIntoConstraints = NO;

  UIButton *btn = [UIButton buttonWithType:UIButtonTypeCustom];
  btn.translatesAutoresizingMaskIntoConstraints = NO;
  btn.accessibilityIdentifier = @"afar_stream_switch_arrange";
  btn.pointerInteractionEnabled = YES;
  btn.backgroundColor = AFGlassWhite(0.08);
  btn.layer.cornerRadius = 11.0;
  btn.layer.borderWidth = 1.0;
  btn.layer.borderColor = AFGlassWhite(0.14).CGColor;
  [btn addTarget:self action:@selector(handleSwitchArrangeRowTapped) forControlEvents:UIControlEventTouchUpInside];

  UIImageView *ico = [[UIImageView alloc]
      initWithImage:AFGlassSymbolImage(@"rectangle.3.group", 14.0, UIImageSymbolWeightMedium)];
  ico.translatesAutoresizingMaskIntoConstraints = NO;
  ico.userInteractionEnabled = NO;
  ico.tintColor = AFGlassYellow(1.0);
  UILabel *lbl = AFGlassMakeLabel(zh ? @"屏幕排列" : @"Display Arrangement",
                                  13.0, UIFontWeightSemibold, AFGlassWhite(0.94));
  UIImageView *chev = [[UIImageView alloc]
      initWithImage:AFGlassSymbolImage(@"chevron.right", 12.0, UIImageSymbolWeightSemibold)];
  chev.translatesAutoresizingMaskIntoConstraints = NO;
  chev.userInteractionEnabled = NO;
  chev.tintColor = AFGlassWhite(0.54);

  UIView *line = [[UIView alloc] init];
  line.translatesAutoresizingMaskIntoConstraints = NO;
  line.backgroundColor = AFGlassWhite(0.12);

  [btn addSubview:ico]; [btn addSubview:lbl]; [btn addSubview:chev];
  [wrap addSubview:btn]; [wrap addSubview:line];
  [NSLayoutConstraint activateConstraints:@[
    [btn.topAnchor constraintEqualToAnchor:wrap.topAnchor],
    [btn.leadingAnchor constraintEqualToAnchor:wrap.leadingAnchor],
    [btn.trailingAnchor constraintEqualToAnchor:wrap.trailingAnchor],
    [btn.heightAnchor constraintEqualToConstant:40.0],
    [line.topAnchor constraintEqualToAnchor:btn.bottomAnchor constant:10.0],
    [line.leadingAnchor constraintEqualToAnchor:wrap.leadingAnchor constant:2.0],
    [line.trailingAnchor constraintEqualToAnchor:wrap.trailingAnchor constant:-2.0],
    [line.bottomAnchor constraintEqualToAnchor:wrap.bottomAnchor],
    [line.heightAnchor constraintEqualToConstant:0.75],
    [ico.leadingAnchor constraintEqualToAnchor:btn.leadingAnchor constant:12.0],
    [ico.centerYAnchor constraintEqualToAnchor:btn.centerYAnchor],
    [lbl.leadingAnchor constraintEqualToAnchor:ico.trailingAnchor constant:9.0],
    [lbl.centerYAnchor constraintEqualToAnchor:btn.centerYAnchor],
    [lbl.trailingAnchor constraintLessThanOrEqualToAnchor:chev.leadingAnchor constant:-8.0],
    [chev.trailingAnchor constraintEqualToAnchor:btn.trailingAnchor constant:-12.0],
    [chev.centerYAnchor constraintEqualToAnchor:btn.centerYAnchor],
  ]];
  return wrap;
}

- (UIView *)buildSwitchDisconnectFooterRow {
  BOOL zh = self.config.useChineseUI;
  UIView *wrap = [[UIView alloc] init];
  wrap.translatesAutoresizingMaskIntoConstraints = NO;

  UIView *line = [[UIView alloc] init];
  line.translatesAutoresizingMaskIntoConstraints = NO;
  line.backgroundColor = AFGlassWhite(0.12);
  [wrap addSubview:line];

  UIButton *btn = [UIButton buttonWithType:UIButtonTypeCustom];
  btn.translatesAutoresizingMaskIntoConstraints = NO;
  btn.accessibilityIdentifier = @"afar_stream_switch_disconnect";
  btn.pointerInteractionEnabled = YES;
  btn.backgroundColor = [UIColor colorWithRed:1.0 green:69.0 / 255.0 blue:58.0 / 255.0 alpha:0.14];
  btn.layer.cornerRadius = 11.0;
  btn.layer.borderWidth = 1.0;
  btn.layer.borderColor = [UIColor colorWithRed:1.0 green:69.0 / 255.0 blue:58.0 / 255.0 alpha:0.32].CGColor;
  [btn addTarget:self action:@selector(handleSwitchDisconnectTapped) forControlEvents:UIControlEventTouchUpInside];

  UIImageView *ico = [[UIImageView alloc]
      initWithImage:AFGlassSymbolImage(@"power", 13.5, UIImageSymbolWeightSemibold)];
  ico.translatesAutoresizingMaskIntoConstraints = NO;
  ico.userInteractionEnabled = NO;
  ico.tintColor = AFGlassRed(1.0);
  UILabel *lbl = AFGlassMakeLabel(zh ? @"断开当前连接" : @"Disconnect Current Session",
                                  13.0, UIFontWeightSemibold, AFGlassRed(1.0));
  UIStackView *inner = AFGlassMakeStack(@[ ico, lbl ], UILayoutConstraintAxisHorizontal, 7.0);
  inner.userInteractionEnabled = NO;
  [btn addSubview:inner];
  [wrap addSubview:btn];
  [NSLayoutConstraint activateConstraints:@[
    [line.topAnchor constraintEqualToAnchor:wrap.topAnchor],
    [line.leadingAnchor constraintEqualToAnchor:wrap.leadingAnchor constant:2.0],
    [line.trailingAnchor constraintEqualToAnchor:wrap.trailingAnchor constant:-2.0],
    [line.heightAnchor constraintEqualToConstant:0.75],
    [btn.topAnchor constraintEqualToAnchor:line.bottomAnchor constant:10.0],
    [btn.leadingAnchor constraintEqualToAnchor:wrap.leadingAnchor],
    [btn.trailingAnchor constraintEqualToAnchor:wrap.trailingAnchor],
    [btn.bottomAnchor constraintEqualToAnchor:wrap.bottomAnchor],
    [btn.heightAnchor constraintEqualToConstant:40.0],
    [inner.centerXAnchor constraintEqualToAnchor:btn.centerXAnchor],
    [inner.centerYAnchor constraintEqualToAnchor:btn.centerYAnchor],
  ]];
  return wrap;
}

- (UIView *)buildSwitchOverlayView {
  BOOL zh = self.config.useChineseUI;
  AFSwitchOverlayLayoutSpec spec = AFComputeSwitchOverlayLayoutSpec(self.config.supportsVirtualDisplay);
  UIView *bg = [[UIView alloc] init];
  bg.translatesAutoresizingMaskIntoConstraints = NO;
  bg.accessibilityIdentifier = @"afar_stream_switch_overlay";
  bg.backgroundColor = AFGlassBackdropColor();
  bg.alpha = 0.0;
  UITapGestureRecognizer *tap =
      [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(handleSwitchBackdropTapped:)];
  tap.cancelsTouchesInView = NO;
  [bg addGestureRecognizer:tap];

  UIView *card = AFGlassMakeModalCard(18.0, 0.18, 0.22, 3.0);
  [bg addSubview:card];
  UILabel *title = AFGlassMakeLabel(zh ? @"切换设备" : @"Switch Device",
                                    15.0, UIFontWeightSemibold, [UIColor whiteColor]);
  UIButton *closeBtn = AFGlassMakeCloseButton(zh, self, @selector(handleSwitchCloseTapped));
  UIStackView *hdr = AFGlassMakeStack(@[ title, closeBtn ], UILayoutConstraintAxisHorizontal, 8.0);
  hdr.distribution = UIStackViewDistributionEqualSpacing;
  [card addSubview:hdr];

  UIView *arrangeTop = spec.showArrangeTop ? [self buildSwitchArrangeTopRow] : nil;
  if (arrangeTop != nil) { [card addSubview:arrangeTop]; }

  UIActivityIndicatorView *sp =
      [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleMedium];
  sp.translatesAutoresizingMaskIntoConstraints = NO;
  sp.color = AFGlassYellow(1.0);
  sp.hidesWhenStopped = YES;
  [sp startAnimating];
  UILabel *stLbl = AFGlassMakeLabel(zh ? @"正在检查已配对设备…" : @"Checking paired devices…", 12.0,
                                    UIFontWeightMedium, AFGlassWhite(0.68));
  UIStackView *stRow = AFGlassMakeStack(@[ sp, stLbl ], UILayoutConstraintAxisHorizontal, 8.0);
  [card addSubview:stRow];

  UIScrollView *scroll = [[UIScrollView alloc] init];
  scroll.translatesAutoresizingMaskIntoConstraints = NO;
  scroll.showsVerticalScrollIndicator = spec.showsVerticalScrollIndicator;
  scroll.indicatorStyle = UIScrollViewIndicatorStyleWhite;
  [card addSubview:scroll];
  UIStackView *list = AFGlassMakeStack(@[], UILayoutConstraintAxisVertical, 8.0);
  [scroll addSubview:list];

  UIView *footer = spec.showDisconnectFooter ? [self buildSwitchDisconnectFooterRow] : nil;
  if (footer != nil) { [card addSubview:footer]; }
  [self layoutSwitchCard:card inBg:bg hdr:hdr arrangeTop:arrangeTop stRow:stRow
                  scroll:scroll list:list footer:footer scrollMaxH:(CGFloat)spec.scrollMaxHeightPt];
  self.switchCard = card;
  self.switchScrollView = scroll;
  self.switchSpinner = sp;
  self.switchStatusLabel = stLbl;
  self.switchListStack = list;
  return bg;
}

- (UIButton *)makeSwitchRowForItem:(AFSwitchDeviceItem *)item index:(NSUInteger)idx {
  BOOL zh = self.config.useChineseUI;
  UIButton *row = [UIButton buttonWithType:UIButtonTypeCustom];
  row.translatesAutoresizingMaskIntoConstraints = NO;
  row.tag = (NSInteger)idx;
  row.layer.cornerRadius = 12.0;
  row.layer.borderWidth = 1.0;
  row.enabled = item.canSwitch;
  row.pointerInteractionEnabled = item.canSwitch;
  if (item.isCurrent) {
    row.backgroundColor = AFGlassWhite(0.13);
    row.layer.borderColor = AFGlassWhite(0.26).CGColor;
  } else if (item.canSwitch) {
    row.backgroundColor = AFGlassWhite(0.07);
    row.layer.borderColor = AFGlassWhite(0.12).CGColor;
    [row addTarget:self action:@selector(handleSwitchRowTapped:) forControlEvents:UIControlEventTouchUpInside];
  } else {
    row.backgroundColor = AFGlassWhite(0.04);
    row.layer.borderColor = AFGlassWhite(0.08).CGColor;
    row.alpha = item.probing ? 0.72 : 0.52;
  }

  UIView *iconBox = AFMakeSwitchIconBox(item.isCurrent);
  UILabel *nameLbl = AFGlassMakeLabel(item.name, 13.5, UIFontWeightSemibold, [UIColor whiteColor]);
  [nameLbl setContentCompressionResistancePriority:UILayoutPriorityDefaultLow
                                           forAxis:UILayoutConstraintAxisHorizontal];
  UIView *dot = AFGlassMakeDot(6.0, (item.isCurrent || item.canSwitch)
                                        ? AFGlassGreen(1.0)
                                        : [UIColor colorWithWhite:0.58 alpha:1.0]);
  UIStackView *nameRow = AFGlassMakeStack(@[ nameLbl, dot ], UILayoutConstraintAxisHorizontal, 6.0);
  nameRow.userInteractionEnabled = NO;
  UILabel *subLbl = AFGlassMakeLabel(item.statusText, 11.5, UIFontWeightRegular, AFGlassWhite(0.65));
  UIView *tailView = AFMakeSwitchTailView(item, zh);
  [row addSubview:iconBox]; [row addSubview:nameRow]; [row addSubview:subLbl]; [row addSubview:tailView];
  [NSLayoutConstraint activateConstraints:@[
    [row.heightAnchor constraintEqualToConstant:54.0],
    [iconBox.leadingAnchor constraintEqualToAnchor:row.leadingAnchor constant:11.0],
    [iconBox.centerYAnchor constraintEqualToAnchor:row.centerYAnchor],
    [nameRow.topAnchor constraintEqualToAnchor:row.topAnchor constant:9.0],
    [nameRow.leadingAnchor constraintEqualToAnchor:iconBox.trailingAnchor constant:10.0],
    [nameRow.trailingAnchor constraintLessThanOrEqualToAnchor:tailView.leadingAnchor constant:-10.0],
    [subLbl.topAnchor constraintEqualToAnchor:nameRow.bottomAnchor constant:2.0],
    [subLbl.leadingAnchor constraintEqualToAnchor:nameRow.leadingAnchor],
    [subLbl.trailingAnchor constraintLessThanOrEqualToAnchor:tailView.leadingAnchor constant:-10.0],
    [tailView.trailingAnchor constraintEqualToAnchor:row.trailingAnchor constant:-12.0],
    [tailView.centerYAnchor constraintEqualToAnchor:row.centerYAnchor],
  ]];
  return row;
}

- (void)populateSwitchListWithItems:(NSArray<AFSwitchDeviceItem *> *)items isFinal:(BOOL)isFinal {
  UIStackView *list = self.switchListStack;
  if (list == nil) { return; }
  BOOL firstRender = (self.switchItems == nil);
  CGPoint savedOff = self.switchScrollView.contentOffset;
  for (UIView *sub in [list.arrangedSubviews copy]) {
    [list removeArrangedSubview:sub];
    [sub removeFromSuperview];
  }
  self.switchItems = items ?: @[];
  if (isFinal) { [self.switchSpinner stopAnimating]; } else { [self.switchSpinner startAnimating]; }
  BOOL zh = self.config.useChineseUI;
  BOOL hasSwitchable = NO;
  for (NSUInteger i = 0u; i < self.switchItems.count; i++) {
    AFSwitchDeviceItem *it = self.switchItems[i];
    if (it.canSwitch) { hasSwitchable = YES; }
    [list addArrangedSubview:[self makeSwitchRowForItem:it index:i]];
  }
  if (hasSwitchable) {
    self.switchStatusLabel.text = zh ? @"点击另一台在线设备立即切换" : @"Tap another online device to switch";
  } else if (!isFinal) {
    self.switchStatusLabel.text = zh ? @"正在检测设备在线状态…" : @"Checking device availability…";
  } else {
    self.switchStatusLabel.text = (self.switchItems.count > 1u)
        ? (zh ? @"其他已配对设备当前离线" : @"Other paired devices are offline")
        : (zh ? @"暂无其他已配对设备" : @"No other paired devices");
  }
  [self.switchScrollView layoutIfNeeded];
  if (firstRender) {
    [self.switchScrollView flashScrollIndicators];
  } else {
    CGFloat maxY = MAX(0.0, self.switchScrollView.contentSize.height - self.switchScrollView.bounds.size.height);
    self.switchScrollView.contentOffset = CGPointMake(savedOff.x, MIN(MAX(0.0, savedOff.y), maxY));
  }
}

#pragma mark - Switch Overlay Actions & Lifecycle

- (void)handleSwitchBackdropTapped:(UITapGestureRecognizer *)tap {
  if (self.switchingDevice || self.switchCard == nil) { return; }
  if (!CGRectContainsPoint(self.switchCard.frame, [tap locationInView:self.switchOverlay])) {
    [self dismissSwitchOverlayAnimated:YES];
  }
}

- (void)handleSwitchCloseTapped {
  if (!self.switchingDevice) { [self dismissSwitchOverlayAnimated:YES]; }
}

- (void)handleSwitchDisconnectTapped {
  if (self.hostClosed || self.switchingDevice) { return; }
  [self dismissSwitchOverlayAnimated:NO];
  [self.delegate switchPopoverRequestDisconnectSession:self];
}

- (void)handleSwitchRowTapped:(UIButton *)sender {
  if (self.hostClosed || self.switchingDevice || sender.tag < 0 ||
      (NSUInteger)sender.tag >= self.switchItems.count) {
    return;
  }
  AFSwitchDeviceItem *item = self.switchItems[(NSUInteger)sender.tag];
  void (^switchCb)(NSString *, AFStreamSwitchResultBlock) =
      [self.delegate switchPopoverRequestSwitchHandler:self];
  if (!item.canSwitch || item.isCurrent || switchCb == nil) { return; }
  BOOL zh = self.config.useChineseUI;
  self.switchingDevice = YES;
  self.switchListStack.userInteractionEnabled = NO;
  self.switchListStack.alpha = 0.55;
  [self.switchSpinner startAnimating];
  self.switchStatusLabel.text = zh ? [NSString stringWithFormat:@"正在切换至「%@」…", item.name]
                                   : [NSString stringWithFormat:@"Switching to \"%@\"…", item.name];
  NSUInteger reqGen = ++self.switchReqGen;
  __weak __typeof__(self) weakSelf = self;
  switchCb(item.macId, ^(BOOL ok, NSString * _Nullable errMsg) {
    dispatch_async(dispatch_get_main_queue(), ^{
      __strong __typeof__(weakSelf) s = weakSelf;
      if (s == nil || s.hostClosed || !s.switchOverlayVisible || s.switchReqGen != reqGen || ok) { return; }
      s.switchingDevice = NO;
      s.switchListStack.userInteractionEnabled = YES;
      s.switchListStack.alpha = 1.0;
      [s.switchSpinner stopAnimating];
      NSString *m = (errMsg.length > 0u) ? errMsg : (zh ? @"切换失败，请重试" : @"Switch failed — please retry");
      s.switchStatusLabel.text = m;
      [s.delegate switchPopover:s showBanner:m autoHideSec:3.0];
    });
  });
}

- (void)handleSwitchDeviceButtonTapped {
  UIView *host = self.hostView;
  if (host == nil || self.hostClosed || self.switchingDevice) { return; }
  AFStreamSessionConfig *cfg = self.config;
  if (cfg.pairedDeviceCount < 2u) {
    if (cfg.supportsVirtualDisplay) { [self presentArrangeOverlayFromSwitchHandoff:NO]; }
    return;
  }
  if (self.arrangeOverlayVisible) { [self dismissArrangeOverlayAnimated:YES]; return; }
  if (self.switchOverlayVisible) { [self dismissSwitchOverlayAnimated:YES]; return; }
  self.switchOverlayVisible = YES;
  [self.delegate switchPopoverWillPresentOverlay:self fromHandoff:NO];

  UIView *ov = [self buildSwitchOverlayView];
  [host addSubview:ov];
  AFGlassPinEdges(ov, host, 0.0, 0.0);
  [host bringSubviewToFront:ov];
  [self.delegate switchPopoverBringBannerToFront:self];
  self.switchOverlay = ov;
  [UIView animateWithDuration:0.15 animations:^{ ov.alpha = 1.0; }];

  NSUInteger reqGen = ++self.switchReqGen;
  void (^fetchCb)(AFStreamSwitchListBlock) = [self.delegate switchPopoverFetchDevicesHandler:self];
  if (fetchCb == nil) { [self populateSwitchListWithItems:@[] isFinal:YES]; return; }
  __weak __typeof__(self) weakSelf = self;
  fetchCb(^(NSArray<AFSwitchDeviceItem *> *items, BOOL isFinal) {
    dispatch_async(dispatch_get_main_queue(), ^{
      __strong __typeof__(weakSelf) s = weakSelf;
      if (s == nil || !AFShouldApplySwitchListUpdate(s.hostClosed, s.switchOverlayVisible,
                                                     s.switchingDevice, reqGen, s.switchReqGen)) { return; }
      [s populateSwitchListWithItems:items isFinal:isFinal];
    });
  });
}

- (void)removeSwitchOverlaySilentlyForHandoff {
  self.switchReqGen++;
  [self.switchOverlay removeFromSuperview];
  self.switchOverlay = nil; self.switchCard = nil; self.switchScrollView = nil; self.switchListStack = nil;
  self.switchSpinner = nil; self.switchStatusLabel = nil; self.switchItems = nil;
  self.switchOverlayVisible = NO; self.switchingDevice = NO;
}

- (void)dismissSwitchOverlayAnimated:(BOOL)animated {
  self.switchReqGen++;
  UIView *ov = self.switchOverlay;
  BOOL wasVisible = self.switchOverlayVisible || (ov != nil);
  self.switchOverlay = nil; self.switchCard = nil; self.switchScrollView = nil; self.switchListStack = nil;
  self.switchSpinner = nil; self.switchStatusLabel = nil; self.switchItems = nil;
  self.switchOverlayVisible = NO; self.switchingDevice = NO;
  if (!wasVisible) { return; }
  if (ov != nil) {
    if (animated && !self.hostClosed) {
      [UIView animateWithDuration:0.14 animations:^{ ov.alpha = 0.0; }
                       completion:^(BOOL fin) { (void)fin; [ov removeFromSuperview]; }];
    } else { [ov removeFromSuperview]; }
  }
  [self.delegate switchPopoverDidDismissOverlay:self animated:animated];
}

#pragma mark - Display Arrangement Overlay Lifecycle

- (void)handleSwitchArrangeRowTapped {
  if (self.hostClosed || self.switchingDevice || !self.config.supportsVirtualDisplay) { return; }
  [self presentArrangeOverlayFromSwitchHandoff:YES];
}

- (void)presentArrangeOverlayFromSwitchHandoff:(BOOL)fromSwitch {
  UIView *host = self.hostView;
  if (host == nil || self.hostClosed || self.switchingDevice || !self.config.supportsVirtualDisplay) { return; }
  if (self.arrangeOverlayVisible) { [self dismissArrangeOverlayAnimated:YES]; return; }
  /* Keep input suspended continuously with zero gap during switch -> arrange handoff. */
  if (fromSwitch) { [self removeSwitchOverlaySilentlyForHandoff]; }
  self.arrangeOverlayVisible = YES;
  [self.delegate switchPopoverWillPresentOverlay:self fromHandoff:fromSwitch];

  AFArrangeOverlayView *ov = [[AFArrangeOverlayView alloc] initWithChineseUI:self.config.useChineseUI];
  ov.translatesAutoresizingMaskIntoConstraints = NO;
  ov.alpha = 0.0;
  __weak __typeof__(self) weakSelf = self;
  ov.onRequestClose = ^{ [weakSelf dismissArrangeOverlayAnimated:YES]; };
  ov.onRequestRetry = ^{ [weakSelf fetchDisplaysForArrangeOverlay]; };
  ov.onRequestMirror = ^{ [weakSelf applyLayoutForArrangeOverlay:@{@"mirror": @YES} modeChange:1]; };
  ov.onRequestUnmirror = ^{ [weakSelf applyLayoutForArrangeOverlay:@{@"unmirror": @YES} modeChange:-1]; };
  ov.onRequestApply = ^(NSDictionary<NSString *, id> *payload) {
    [weakSelf applyLayoutForArrangeOverlay:payload modeChange:0];
  };

  [host addSubview:ov];
  AFGlassPinEdges(ov, host, 0.0, 0.0);
  [host bringSubviewToFront:ov];
  [self.delegate switchPopoverBringBannerToFront:self];
  self.arrangeOverlay = ov;
  [UIView animateWithDuration:0.15 animations:^{ ov.alpha = 1.0; }];
  [self fetchDisplaysForArrangeOverlay];
}

- (void)fetchDisplaysForArrangeOverlay {
  AFArrangeOverlayView *ov = self.arrangeOverlay;
  if (self.hostClosed || !self.arrangeOverlayVisible || ov == nil) { return; }
  BOOL zh = self.config.useChineseUI;
  void (^fetchCb)(AFStreamDisplayResultBlock) = [self.delegate switchPopoverFetchDisplaysHandler:self];
  if (fetchCb == nil) {
    [ov showErrorMessage:(zh ? @"当前会话不支持读取屏幕列表" : @"Display fetch unavailable") showRetry:NO];
    return;
  }
  NSUInteger reqGen = ++self.arrangeReqGen;
  self.arrangeInFlight = YES;
  [ov setLoading:YES];
  __weak __typeof__(self) weakSelf = self;
  fetchCb(^(NSDictionary<NSString *, id> * _Nullable data, NSString * _Nullable errCode, NSString * _Nullable errMsg) {
    (void)errCode;
    dispatch_async(dispatch_get_main_queue(), ^{
      __strong __typeof__(weakSelf) s = weakSelf;
      if (s == nil || s.hostClosed || !s.arrangeOverlayVisible || s.arrangeReqGen != reqGen) { return; }
      s.arrangeInFlight = NO;
      if (data != nil) {
        [s.arrangeOverlay applySnapshotDictionary:data];
      } else {
        NSString *m = (errMsg.length > 0u) ? errMsg : (zh ? @"获取显示器列表失败" : @"Failed to load displays");
        [s.arrangeOverlay showErrorMessage:m showRetry:YES];
      }
    });
  });
}

- (void)applyLayoutForArrangeOverlay:(NSDictionary<NSString *, id> *)payload modeChange:(NSInteger)modeChange {
  AFArrangeOverlayView *ov = self.arrangeOverlay;
  if (self.hostClosed || !self.arrangeOverlayVisible || ov == nil || self.arrangeInFlight) { return; }
  BOOL zh = self.config.useChineseUI;
  void (^applyCb)(NSDictionary<NSString *, id> *, AFStreamDisplayResultBlock) =
      [self.delegate switchPopoverApplyLayoutHandler:self];
  if (applyCb == nil) {
    [ov showErrorMessage:(zh ? @"当前会话不支持应用屏幕排列" : @"Display layout apply unavailable") showRetry:NO];
    return;
  }
  NSUInteger reqGen = ++self.arrangeReqGen;
  self.arrangeInFlight = YES;
  [ov setApplying:YES];
  __weak __typeof__(self) weakSelf = self;
  applyCb(payload, ^(NSDictionary<NSString *, id> * _Nullable data,
                     NSString * _Nullable errCode, NSString * _Nullable errMsg) {
    dispatch_async(dispatch_get_main_queue(), ^{
      __strong __typeof__(weakSelf) s = weakSelf;
      if (s == nil || s.hostClosed || !s.arrangeOverlayVisible || s.arrangeReqGen != reqGen) { return; }
      s.arrangeInFlight = NO;
      if (errCode.length > 0u || errMsg.length > 0u) {
        NSString *m = (errMsg.length > 0u) ? errMsg : (zh ? @"应用屏幕排列失败" : @"Failed to apply layout");
        [s.arrangeOverlay showErrorMessage:m showRetry:NO];
        if ([errCode isEqualToString:@"bad_request"]) { [s fetchDisplaysForArrangeOverlay]; }
        return;
      }
      if ([data[@"displays"] isKindOfClass:[NSArray class]]) {
        [s.arrangeOverlay applySnapshotDictionary:data];
      } else {
        [s fetchDisplaysForArrangeOverlay];
      }
      NSString *okMsg = (modeChange > 0) ? (zh ? @"已切换为复制主屏" : @"Switched to Mirror Main")
                        : (modeChange < 0) ? (zh ? @"已恢复双屏扩展" : @"Extended displays restored")
                                           : (zh ? @"布局已应用并自动记住" : @"Layout applied and saved");
      [s.delegate switchPopover:s showBanner:okMsg autoHideSec:2.2];
    });
  });
}

- (void)dismissArrangeOverlayAnimated:(BOOL)animated {
  self.arrangeReqGen++;
  AFArrangeOverlayView *ov = self.arrangeOverlay;
  BOOL wasVisible = self.arrangeOverlayVisible || (ov != nil);
  self.arrangeOverlay = nil;
  self.arrangeOverlayVisible = NO;
  self.arrangeInFlight = NO;
  if (!wasVisible) { return; }
  if (ov != nil) {
    if (animated && !self.hostClosed) {
      [UIView animateWithDuration:0.14 animations:^{ ov.alpha = 0.0; }
                       completion:^(BOOL fin) { (void)fin; [ov removeFromSuperview]; }];
    } else {
      [ov removeFromSuperview];
    }
  }
  [self.delegate switchPopoverDidDismissOverlay:self animated:animated];
}

- (void)dismissAllAnimated:(BOOL)animated {
  if (self.switchOverlayVisible) { [self dismissSwitchOverlayAnimated:animated]; }
  if (self.arrangeOverlayVisible) { [self dismissArrangeOverlayAnimated:animated]; }
}

- (BOOL)ownsTouchView:(UIView *)view {
  return ((self.switchOverlay != nil && [view isDescendantOfView:self.switchOverlay]) ||
          (self.arrangeOverlay != nil && [view isDescendantOfView:self.arrangeOverlay]));
}

@end

#endif /* TARGET_OS_IPHONE */
