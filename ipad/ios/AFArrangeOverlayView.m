/**
 ******************************************************************************
 * @file    AFArrangeOverlayView.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 直连全屏 HUD 深色液态毛玻璃屏幕排列浮层容器实现（iOS 专用）。
 ******************************************************************************
 */

#import "AFArrangeOverlayView.h"

#if TARGET_OS_IPHONE

#include "af_ipad_layout.h"
#import "AFArrangeCanvasView.h"
#import "AFStreamGlassUI.h"
#import "AFStreamTypes.h"
#include <string.h>

@interface AFArrangeOverlayView () <AFArrangeCanvasViewDelegate> {
  af_ipad_layout_item_t _origItems[AF_IPAD_LAYOUT_MAX];
  uint32_t _origCount;
}
@property (nonatomic, assign) BOOL useChineseUI, mirrored, dirty, applying, hasLoadedSnapshot;
@property (nonatomic, strong) UIView *cardView, *modeBar, *mirrorBanner, *controlBar, *emptyStateView;
@property (nonatomic, strong) UILabel *dirtyBadge, *singleMirrorHintLabel, *selNameLabel, *selRoleBadge, *statusLabel;
@property (nonatomic, strong) UIButton *extendModeBtn, *mirrorModeBtn, *unmirrorBtn, *setMainBtn, *retryBtn, *resetBtn, *applyBtn;
@property (nonatomic, strong) AFArrangeCanvasView *canvasView;
@property (nonatomic, strong) NSArray<UIButton *> *dirButtons;
@end

@implementation AFArrangeOverlayView

- (UIButton *)makeBtn:(NSString *)title bg:(UIColor *)bg fg:(UIColor *)fg
               border:(UIColor *)bd bold:(BOOL)bold act:(SEL)act {
  UIButtonConfiguration *cfg = [UIButtonConfiguration filledButtonConfiguration];
  cfg.baseBackgroundColor = bg;
  cfg.baseForegroundColor = fg;
  cfg.cornerStyle = UIButtonConfigurationCornerStyleFixed;
  cfg.background.cornerRadius = 9.0;
  cfg.background.strokeColor = bd;
  cfg.background.strokeWidth = 1.0;
  cfg.contentInsets = NSDirectionalEdgeInsetsMake(6.0, 11.0, 6.0, 11.0);
  cfg.attributedTitle = [[NSAttributedString alloc] initWithString:title attributes:@{
    NSFontAttributeName : [UIFont systemFontOfSize:12.0 weight:(bold ? UIFontWeightSemibold : UIFontWeightMedium)],
    NSForegroundColorAttributeName : fg,
  }];
  UIButton *b = [UIButton buttonWithConfiguration:cfg primaryAction:nil];
  b.translatesAutoresizingMaskIntoConstraints = NO;
  b.pointerInteractionEnabled = YES;
  if (@available(iOS 15.0, *)) { b.focusEffect = nil; }
  [b addTarget:self action:act forControlEvents:UIControlEventTouchUpInside];
  return b;
}

- (instancetype)initWithChineseUI:(BOOL)useChineseUI {
  self = [super initWithFrame:CGRectZero];
  if (self != nil) {
    _useChineseUI = useChineseUI;
    self.accessibilityIdentifier = @"afar_arrange_overlay";
    self.backgroundColor = AFGlassBackdropColor();
    UITapGestureRecognizer *bgTap = [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(handleBgTap:)];
    bgTap.cancelsTouchesInView = NO;
    [self addGestureRecognizer:bgTap];
    [self buildCardHierarchy];
  }
  return self;
}

- (UIView *)buildHeaderRow {
  BOOL zh = self.useChineseUI;
  UILabel *title = [[UILabel alloc] init];
  title.text = zh ? @"屏幕排列" : @"Display Arrangement";
  title.font = [UIFont systemFontOfSize:15.5 weight:UIFontWeightSemibold];
  title.textColor = [UIColor whiteColor];
  [title setContentHuggingPriority:UILayoutPriorityDefaultLow forAxis:UILayoutConstraintAxisHorizontal];

  UILabel *dirty = [[UILabel alloc] init];
  dirty.text = zh ? @" 预览未应用 " : @" Preview ";
  dirty.font = [UIFont systemFontOfSize:10.5 weight:UIFontWeightSemibold];
  dirty.textColor = AFGlassYellow(1.0);
  dirty.backgroundColor = AFGlassYellow(0.16);
  dirty.layer.cornerRadius = 7.0;
  dirty.layer.borderWidth = 0.85;
  dirty.layer.borderColor = AFGlassYellow(0.40).CGColor;
  dirty.clipsToBounds = YES;
  dirty.hidden = YES;
  self.dirtyBadge = dirty;

  UIButton *closeB = AFGlassMakeCloseButton(zh, self, @selector(handleCloseTap));
  closeB.accessibilityIdentifier = @"afar_arrange_close";
  return AFGlassMakeStack(@[ title, dirty, closeB ], UILayoutConstraintAxisHorizontal, 8.0);
}

- (void)styleModeButton:(UIButton *)btn title:(NSString *)title active:(BOOL)active {
  UIButtonConfiguration *cfg = [UIButtonConfiguration filledButtonConfiguration];
  UIColor *fg = active ? AFGlassInk() : AFGlassWhite(0.78);
  cfg.baseBackgroundColor = active ? AFGlassYellow(1.0) : [UIColor clearColor];
  cfg.baseForegroundColor = fg;
  cfg.cornerStyle = UIButtonConfigurationCornerStyleFixed;
  cfg.background.cornerRadius = 8.0;
  cfg.contentInsets = NSDirectionalEdgeInsetsMake(6.0, 10.0, 6.0, 10.0);
  cfg.attributedTitle = [[NSAttributedString alloc] initWithString:title attributes:@{
    NSFontAttributeName : [UIFont systemFontOfSize:12.5 weight:(active ? UIFontWeightSemibold : UIFontWeightMedium)],
    NSForegroundColorAttributeName : fg,
  }];
  btn.configuration = cfg;
  btn.selected = active;
}

- (UIView *)buildModeSegmentRow {
  BOOL zh = self.useChineseUI;
  UIView *segBox = [[UIView alloc] init];
  segBox.translatesAutoresizingMaskIntoConstraints = NO;
  segBox.backgroundColor = AFGlassWhite(0.06);
  segBox.layer.cornerRadius = 11.0;
  segBox.layer.borderWidth = 1.0;
  segBox.layer.borderColor = AFGlassWhite(0.14).CGColor;

  UIButton *extB = [UIButton buttonWithType:UIButtonTypeSystem];
  extB.translatesAutoresizingMaskIntoConstraints = NO;
  extB.pointerInteractionEnabled = YES;
  extB.accessibilityIdentifier = @"afar_arrange_mode_extend";
  if (@available(iOS 15.0, *)) { extB.focusEffect = nil; }
  [extB addTarget:self action:@selector(handleExtendModeTap) forControlEvents:UIControlEventTouchUpInside];
  [self styleModeButton:extB title:(zh ? @"扩展屏" : @"Extend") active:YES];

  UIButton *mirB = [UIButton buttonWithType:UIButtonTypeSystem];
  mirB.translatesAutoresizingMaskIntoConstraints = NO;
  mirB.pointerInteractionEnabled = YES;
  mirB.accessibilityIdentifier = @"afar_arrange_mode_mirror";
  if (@available(iOS 15.0, *)) { mirB.focusEffect = nil; }
  [mirB addTarget:self action:@selector(handleMirrorModeTap) forControlEvents:UIControlEventTouchUpInside];
  [self styleModeButton:mirB title:(zh ? @"复制主屏" : @"Mirror Main") active:NO];

  self.extendModeBtn = extB;
  self.mirrorModeBtn = mirB;
  UIStackView *segStack = AFGlassMakeStack(@[ extB, mirB ], UILayoutConstraintAxisHorizontal, 4.0);
  segStack.distribution = UIStackViewDistributionFillEqually;
  [segBox addSubview:segStack];
  AFGlassPinEdges(segStack, segBox, 3.0, 3.0);

  UILabel *hint = [[UILabel alloc] init];
  hint.font = [UIFont systemFontOfSize:11.0 weight:UIFontWeightMedium];
  hint.textColor = AFGlassWhite(0.54);
  hint.text = zh ? @"仅 1 块显示器在线，不可切换复制主屏" : @"Only 1 display online — Mirror unavailable";
  hint.hidden = YES;
  self.singleMirrorHintLabel = hint;

  UIStackView *wrap = [[UIStackView alloc] initWithArrangedSubviews:@[ segBox, hint ]];
  wrap.axis = UILayoutConstraintAxisVertical;
  wrap.spacing = 4.0;
  self.modeBar = wrap;
  return wrap;
}

- (UIView *)buildMirrorBanner {
  BOOL zh = self.useChineseUI;
  UIView *ban = [[UIView alloc] init];
  ban.backgroundColor = AFGlassYellow(0.14);
  ban.layer.cornerRadius = 12.0;
  ban.layer.borderWidth = 1.0;
  ban.layer.borderColor = AFGlassYellow(0.36).CGColor;
  ban.hidden = YES;
  UILabel *lbl = [[UILabel alloc] init];
  lbl.numberOfLines = 2;
  lbl.font = [UIFont systemFontOfSize:12.0 weight:UIFontWeightMedium];
  lbl.textColor = AFGlassWhite(0.92);
  lbl.text = zh ? @"检测到外部系统已将屏幕设为镜像，无法独立排布位置。"
                : @"Displays are mirrored externally. Restore extended mode to arrange.";
  self.unmirrorBtn = [self makeBtn:(zh ? @"恢复双屏扩展" : @"Restore Extended") bg:AFGlassYellow(1.0) fg:AFGlassInk()
                            border:AFGlassYellow(1.0) bold:YES act:@selector(handleUnmirrorTap)];
  self.unmirrorBtn.accessibilityIdentifier = @"afar_arrange_unmirror";
  UIStackView *hs = AFGlassMakeStack(@[ lbl, self.unmirrorBtn ], UILayoutConstraintAxisHorizontal, 10.0);
  [ban addSubview:hs];
  AFGlassPinEdges(hs, ban, 8.0, 12.0);
  self.mirrorBanner = ban;
  return ban;
}

- (UIView *)buildEmptyStateView {
  BOOL zh = self.useChineseUI;
  UIView *box = [[UIView alloc] init];
  box.translatesAutoresizingMaskIntoConstraints = NO;
  box.backgroundColor = AFGlassWhite(0.06);
  box.layer.cornerRadius = 14.0;
  box.layer.borderWidth = 1.0;
  box.layer.borderColor = AFGlassWhite(0.12).CGColor;
  box.hidden = YES;

  UIImageView *ico = [[UIImageView alloc]
      initWithImage:AFGlassSymbolImage(@"display", 28.0, UIImageSymbolWeightRegular)];
  ico.translatesAutoresizingMaskIntoConstraints = NO;
  ico.tintColor = AFGlassWhite(0.55);

  UILabel *title = [[UILabel alloc] init];
  title.translatesAutoresizingMaskIntoConstraints = NO;
  title.font = [UIFont systemFontOfSize:14.0 weight:UIFontWeightSemibold];
  title.textColor = AFGlassWhite(0.92);
  title.textAlignment = NSTextAlignmentCenter;
  title.text = zh ? @"当前仅 1 块显示器在线" : @"Only 1 Display Online";

  UILabel *desc = [[UILabel alloc] init];
  desc.translatesAutoresizingMaskIntoConstraints = NO;
  desc.font = [UIFont systemFontOfSize:12.5 weight:UIFontWeightRegular];
  desc.textColor = AFGlassWhite(0.64);
  desc.textAlignment = NSTextAlignmentCenter;
  desc.numberOfLines = 3;
  desc.text = zh ? @"当前仅 1 块显示器在线，切回扩展模式或接入其他显示器后可调整位置"
                 : @"Only 1 display is currently online. Switch back to Extend mode or connect another display to arrange.";

  UIStackView *vs = [[UIStackView alloc] initWithArrangedSubviews:@[ ico, title, desc ]];
  vs.translatesAutoresizingMaskIntoConstraints = NO;
  vs.axis = UILayoutConstraintAxisVertical;
  vs.alignment = UIStackViewAlignmentCenter;
  vs.spacing = 8.0;
  [box addSubview:vs];
  [NSLayoutConstraint activateConstraints:@[
    [box.heightAnchor constraintEqualToConstant:236.0],
    [vs.centerXAnchor constraintEqualToAnchor:box.centerXAnchor],
    [vs.centerYAnchor constraintEqualToAnchor:box.centerYAnchor],
    [vs.leadingAnchor constraintGreaterThanOrEqualToAnchor:box.leadingAnchor constant:28.0],
    [vs.trailingAnchor constraintLessThanOrEqualToAnchor:box.trailingAnchor constant:-28.0],
  ]];
  self.emptyStateView = box;
  return box;
}

- (UIView *)buildControlBar {
  BOOL zh = self.useChineseUI;
  UIView *bar = [[UIView alloc] init];
  bar.backgroundColor = AFGlassWhite(0.07);
  bar.layer.cornerRadius = 12.0;
  bar.layer.borderWidth = 1.0;
  bar.layer.borderColor = AFGlassWhite(0.14).CGColor;
  bar.hidden = YES;

  self.selNameLabel = [[UILabel alloc] init];
  self.selNameLabel.font = [UIFont systemFontOfSize:13.0 weight:UIFontWeightSemibold];
  self.selNameLabel.textColor = [UIColor whiteColor];
  self.selNameLabel.lineBreakMode = NSLineBreakByTruncatingTail;
  [self.selNameLabel setContentCompressionResistancePriority:UILayoutPriorityDefaultHigh
                                                     forAxis:UILayoutConstraintAxisVertical];

  self.selRoleBadge = [[UILabel alloc] init];
  self.selRoleBadge.font = [UIFont systemFontOfSize:10.5 weight:UIFontWeightSemibold];
  self.selRoleBadge.layer.cornerRadius = 6.0;
  self.selRoleBadge.layer.borderWidth = 0.85;
  self.selRoleBadge.clipsToBounds = YES;

  self.setMainBtn = [self makeBtn:(zh ? @"设为主显示器" : @"Set as Main") bg:AFGlassYellow(1.0) fg:AFGlassInk()
                           border:AFGlassYellow(1.0) bold:YES act:@selector(handleSetMainTap)];
  self.setMainBtn.accessibilityIdentifier = @"afar_arrange_set_main";

  NSArray<NSString *> *titles = zh ? @[ @"← 左", @"右 →", @"↑ 上", @"↓ 下" ] : @[ @"← L", @"R →", @"↑ T", @"↓ B" ];
  NSMutableArray<UIButton *> *dirs = [NSMutableArray arrayWithCapacity:4];
  for (NSUInteger i = 0; i < 4; i++) {
    UIButton *db = [self makeBtn:titles[i] bg:AFGlassWhite(0.09) fg:AFGlassWhite(0.92)
                          border:AFGlassWhite(0.16) bold:YES act:@selector(handleDirTap:)];
    db.tag = (NSInteger)i;
    [dirs addObject:db];
  }
  self.dirButtons = dirs;
  UIStackView *left = AFGlassMakeStack(@[ self.selNameLabel, self.selRoleBadge ], UILayoutConstraintAxisHorizontal, 6.0);
  [left setContentHuggingPriority:UILayoutPriorityDefaultLow forAxis:UILayoutConstraintAxisHorizontal];
  UIStackView *row = AFGlassMakeStack(@[ left, self.setMainBtn,
                                         AFGlassMakeStack(dirs, UILayoutConstraintAxisHorizontal, 4.0) ],
                                      UILayoutConstraintAxisHorizontal, 8.0);
  [bar addSubview:row];
  AFGlassPinEdges(row, bar, 7.0, 10.0);
  self.controlBar = bar;
  return bar;
}

- (UIView *)buildFooterRow {
  BOOL zh = self.useChineseUI;
  UILabel *note = [[UILabel alloc] init];
  note.font = [UIFont systemFontOfSize:11.5];
  note.textColor = AFGlassWhite(0.58);
  note.text = zh ? @"● 已自动记住组合布局 · 确认后生效" : @"● Auto-saved per display combo";
  [note setContentHuggingPriority:UILayoutPriorityDefaultLow forAxis:UILayoutConstraintAxisHorizontal];

  UIButton *cancelB = [self makeBtn:(zh ? @"取消" : @"Cancel") bg:AFGlassWhite(0.08) fg:AFGlassWhite(0.88)
                             border:AFGlassWhite(0.16) bold:NO act:@selector(handleCloseTap)];
  self.resetBtn = [self makeBtn:(zh ? @"还原" : @"Reset") bg:AFGlassWhite(0.06) fg:AFGlassWhite(0.76)
                         border:AFGlassWhite(0.14) bold:NO act:@selector(handleResetTap)];
  self.applyBtn = [self makeBtn:(zh ? @"应用布局" : @"Apply Layout") bg:AFGlassYellow(1.0) fg:AFGlassInk()
                         border:AFGlassYellow(1.0) bold:YES act:@selector(handleApplyTap)];
  self.applyBtn.accessibilityIdentifier = @"afar_arrange_apply";
  return AFGlassMakeStack(@[ note, cancelB, self.resetBtn, self.applyBtn ], UILayoutConstraintAxisHorizontal, 8.0);
}

- (void)buildCardHierarchy {
  UIView *card = AFGlassMakeModalCard(18.0, 0.18, 0.26, 4.0);
  [self addSubview:card];
  self.cardView = card;

  self.canvasView = [[AFArrangeCanvasView alloc] initWithFrame:CGRectZero];
  self.canvasView.translatesAutoresizingMaskIntoConstraints = NO;
  self.canvasView.useChineseUI = self.useChineseUI;
  self.canvasView.delegate = self;
  self.canvasView.layer.borderWidth = 1.0;
  self.canvasView.layer.borderColor = AFGlassWhite(0.18).CGColor;

  self.statusLabel = [[UILabel alloc] init];
  self.statusLabel.font = [UIFont systemFontOfSize:12.0 weight:UIFontWeightMedium];
  self.statusLabel.numberOfLines = 2;
  self.statusLabel.hidden = YES;
  self.retryBtn = [self makeBtn:(self.useChineseUI ? @"重试" : @"Retry") bg:AFGlassWhite(0.10) fg:AFGlassWhite(0.94)
                         border:AFGlassWhite(0.20) bold:YES act:@selector(handleRetryTap)];
  self.retryBtn.hidden = YES;

  UIStackView *vbox = AFGlassMakeStack(@[
    [self buildHeaderRow], [self buildModeSegmentRow], [self buildMirrorBanner], self.canvasView, [self buildEmptyStateView],
    [self buildControlBar], AFGlassMakeStack(@[ self.statusLabel, self.retryBtn ], UILayoutConstraintAxisHorizontal, 8.0), [self buildFooterRow]
  ], UILayoutConstraintAxisVertical, 10.0);
  [card addSubview:vbox];

  NSLayoutConstraint *prefW = [card.widthAnchor constraintEqualToConstant:540.0];
  prefW.priority = UILayoutPriorityDefaultHigh;
  [NSLayoutConstraint activateConstraints:@[
    [card.centerXAnchor constraintEqualToAnchor:self.centerXAnchor],
    [card.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
    prefW, [card.widthAnchor constraintLessThanOrEqualToAnchor:self.safeAreaLayoutGuide.widthAnchor constant:-28.0],
    [self.canvasView.heightAnchor constraintEqualToConstant:236.0],
    [vbox.topAnchor constraintEqualToAnchor:card.topAnchor constant:14.0],
    [vbox.bottomAnchor constraintEqualToAnchor:card.bottomAnchor constant:-14.0],
    [vbox.leadingAnchor constraintEqualToAnchor:card.leadingAnchor constant:16.0],
    [vbox.trailingAnchor constraintEqualToAnchor:card.trailingAnchor constant:-16.0],
  ]];
  [self syncControlsState];
}

#pragma mark - State Updates

- (void)setLoading:(BOOL)loading {
  self.statusLabel.textColor = AFGlassWhite(0.68);
  self.statusLabel.text = loading ? (self.useChineseUI ? @"正在获取显示器信息…" : @"Loading displays…") : @"";
  self.statusLabel.hidden = !loading;
  self.retryBtn.hidden = YES;
  _applying = loading;
  [self syncControlsState];
}

- (void)setApplying:(BOOL)applying {
  _applying = applying;
  if (applying) {
    self.statusLabel.textColor = AFGlassWhite(0.68);
    self.statusLabel.text = self.useChineseUI ? @"正在应用布局…" : @"Applying layout…";
    self.statusLabel.hidden = NO;
    self.retryBtn.hidden = YES;
  }
  [self syncControlsState];
}

- (void)showErrorMessage:(NSString *)message showRetry:(BOOL)showRetry {
  _applying = NO;
  self.statusLabel.textColor = AFGlassRed(1.0);
  self.statusLabel.text = message.length > 0 ? message : (self.useChineseUI ? @"请求失败" : @"Request failed");
  self.statusLabel.hidden = NO;
  self.retryBtn.hidden = !showRetry;
  [self syncControlsState];
}

- (void)applySnapshotDictionary:(NSDictionary<NSString *, id> *)snapshot {
  _applying = NO;
  self.hasLoadedSnapshot = YES;
  self.statusLabel.hidden = YES;
  self.retryBtn.hidden = YES;
  self.mirrored = [snapshot[@"mirrored"] isKindOfClass:[NSNumber class]] && [snapshot[@"mirrored"] boolValue];
  NSArray *arr = [snapshot[@"displays"] isKindOfClass:[NSArray class]] ? snapshot[@"displays"] : @[];
  uint32_t cnt = 0u;
  for (id obj in arr) {
    if (cnt >= AF_IPAD_LAYOUT_MAX || ![obj isKindOfClass:[NSDictionary class]]) { continue; }
    NSDictionary *d = (NSDictionary *)obj;
    af_ipad_layout_item_t it;
    memset(&it, 0, sizeof(it));
    NSString *key = [d[@"key"] isKindOfClass:[NSString class]] ? d[@"key"] : @"";
    NSString *name = [d[@"name"] isKindOfClass:[NSString class]] ? d[@"name"] : key;
    NSString *role = [d[@"role"] isKindOfClass:[NSString class]] ? d[@"role"] : @"physical";
    (void)snprintf(it.acKey, sizeof(it.acKey), "%s", key.UTF8String);
    (void)snprintf(it.acName, sizeof(it.acName), "%s", name.UTF8String);
    it.eRole = [role isEqualToString:@"ipad"] ? AF_IPAD_LROLE_IPAD
               : ([role isEqualToString:@"builtin"] ? AF_IPAD_LROLE_BUILTIN : AF_IPAD_LROLE_PHYSICAL);
    it.i32X = [d[@"x"] isKindOfClass:[NSNumber class]] ? [d[@"x"] intValue] : 0;
    it.i32Y = [d[@"y"] isKindOfClass:[NSNumber class]] ? [d[@"y"] intValue] : 0;
    it.u32W = [d[@"w"] isKindOfClass:[NSNumber class]] ? [d[@"w"] unsignedIntValue] : 0u;
    it.u32H = [d[@"h"] isKindOfClass:[NSNumber class]] ? [d[@"h"] unsignedIntValue] : 0u;
    it.bMain = [d[@"main"] isKindOfClass:[NSNumber class]] && [d[@"main"] boolValue];
    if (it.u32W > 0u && it.u32H > 0u) { _origItems[cnt++] = it; }
  }
  _origCount = cnt;
  self.dirty = NO;
  [self.canvasView setItems:_origItems count:_origCount mirrored:self.mirrored];
  [self syncControlsState];
}

- (void)syncControlsState {
  BOOL zh = self.useChineseUI;
  AFArrangeModeSpec mSpec = AFComputeArrangeModeSpec(self.hasLoadedSnapshot,
                                                     (NSUInteger)self.canvasView.itemCount,
                                                     self.mirrored, self.applying);
  BOOL isSingleEmpty = (self.hasLoadedSnapshot && self.canvasView.itemCount < 2u && !self.mirrored);
  BOOL canEdit = mSpec.canvasVisible;
  [self styleModeButton:self.extendModeBtn title:(zh ? @"扩展屏" : @"Extend") active:mSpec.extendHighlighted];
  [self styleModeButton:self.mirrorModeBtn title:(zh ? @"复制主屏" : @"Mirror Main") active:mSpec.mirrorHighlighted];
  self.extendModeBtn.enabled = mSpec.extendEnabled;
  self.mirrorModeBtn.enabled = mSpec.mirrorEnabled;
  self.singleMirrorHintLabel.hidden = !mSpec.showSingleDisplayMirrorHint;
  self.canvasView.hidden = !mSpec.canvasVisible;
  self.emptyStateView.hidden = !isSingleEmpty;
  self.mirrorBanner.hidden = !self.mirrored;
  self.unmirrorBtn.enabled = !self.applying;
  self.dirtyBadge.hidden = !self.dirty;
  self.controlBar.hidden = !canEdit;
  self.resetBtn.hidden = !canEdit;
  self.applyBtn.hidden = !canEdit;
  self.resetBtn.enabled = (canEdit && self.dirty && !self.applying);
  self.applyBtn.enabled = (canEdit && self.dirty && !self.applying);
  af_ipad_layout_item_t sel;
  if (canEdit && [self.canvasView itemAtIndex:self.canvasView.selectedIndex outItem:&sel]) {
    self.selNameLabel.text = [NSString stringWithUTF8String:sel.acName];
    self.selRoleBadge.text = sel.bMain ? (zh ? @" 主屏 " : @" Main ") : (zh ? @" 副屏 " : @" Sub ");
    self.selRoleBadge.backgroundColor = sel.bMain ? AFGlassYellow(0.20) : AFGlassWhite(0.10);
    self.selRoleBadge.textColor = sel.bMain ? AFGlassYellow(1.0) : AFGlassWhite(0.70);
    self.selRoleBadge.layer.borderColor = (sel.bMain ? AFGlassYellow(0.45) : AFGlassWhite(0.20)).CGColor;
    self.setMainBtn.enabled = (!sel.bMain && !self.applying);
  }
  for (UIButton *db in self.dirButtons) { db.enabled = (canEdit && !self.applying); }
}

#pragma mark - Actions & Delegate

- (void)arrangeCanvasView:(AFArrangeCanvasView *)canvas didSelectIndex:(NSInteger)index {
  (void)canvas; (void)index; [self syncControlsState];
}
- (void)arrangeCanvasViewDidModifyDraft:(AFArrangeCanvasView *)canvas {
  (void)canvas; self.dirty = YES; self.statusLabel.hidden = YES; [self syncControlsState];
}
- (void)handleBgTap:(UITapGestureRecognizer *)tap {
  if (!CGRectContainsPoint(self.cardView.frame, [tap locationInView:self]) && !self.applying) { [self handleCloseTap]; }
}
- (void)handleCloseTap { if (self.onRequestClose) { self.onRequestClose(); } }
- (void)handleRetryTap { if (self.onRequestRetry) { self.onRequestRetry(); } }
- (void)handleExtendModeTap {
  if (!self.applying && self.mirrored && self.onRequestUnmirror) { self.onRequestUnmirror(); }
}
- (void)handleMirrorModeTap {
  if (!self.applying && !self.mirrored && self.canvasView.itemCount >= 2u && self.onRequestMirror) {
    self.onRequestMirror();
  }
}
- (void)handleUnmirrorTap { if (!self.applying && self.onRequestUnmirror) { self.onRequestUnmirror(); } }
- (void)handleSetMainTap { if (!self.applying) { [self.canvasView setSelectedAsMain]; } }
- (void)handleDirTap:(UIButton *)sender {
  static const char *const kSides[4] = {"left", "right", "top", "bottom"};
  if (!self.applying && sender.tag >= 0 && sender.tag < 4) { [self.canvasView applyQuickSide:kSides[sender.tag]]; }
}
- (void)handleResetTap {
  if (self.applying) { return; }
  self.dirty = NO;
  [self.canvasView setItems:_origItems count:_origCount mirrored:self.mirrored];
  [self syncControlsState];
}
- (void)handleApplyTap {
  if (self.applying || !self.onRequestApply) { return; }
  af_ipad_layout_item_t items[AF_IPAD_LAYOUT_MAX];
  uint32_t cnt = [self.canvasView copyItemsOut:items maxCount:AF_IPAD_LAYOUT_MAX];
  if (cnt < 2u || 0 != af_ipad_layout_normalize(items, cnt, NULL)) { return; }
  NSString *mainKey = @"";
  NSMutableArray<NSDictionary<NSString *, id> *> *arr = [NSMutableArray arrayWithCapacity:cnt];
  for (uint32_t i = 0u; i < cnt; i++) {
    NSString *k = [NSString stringWithUTF8String:items[i].acKey];
    if (items[i].bMain) { mainKey = k; }
    [arr addObject:@{ @"key": k, @"x": @(items[i].i32X), @"y": @(items[i].i32Y), @"main": @(items[i].bMain) }];
  }
  self.onRequestApply(@{ @"unmirror": @NO, @"main_key": mainKey, @"items": arr });
}

@end

#endif /* TARGET_OS_IPHONE */
