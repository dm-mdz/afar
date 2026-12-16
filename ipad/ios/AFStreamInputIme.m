/**
 ******************************************************************************
 * @file    AFStreamInputIme.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端隐藏原生 UITextField 软键盘与中文 IME 上屏分类实现。
 ******************************************************************************
 */

#import "AFStreamInputInternal.h"

#if TARGET_OS_IPHONE

static NSString *const kAFImeSentinel = @"\u200B";
static const CGFloat kAFImeAccessoryHeightPt = 44.0;

@implementation AFStreamInput (Ime)

- (UIButton *)makeImeBarButtonWithTitle:(NSString *)title
                                 symbol:(NSString *)sym
                                  accId:(NSString *)accId
                                    tag:(NSInteger)tag
                               minWidth:(CGFloat)minWidth
                              isDismiss:(BOOL)isDismiss
                                 action:(SEL)action {
  UIButtonConfiguration *cfg = [UIButtonConfiguration filledButtonConfiguration];
  UIColor *fg = [UIColor colorWithWhite:1.0 alpha:(isDismiss ? 0.80 : 0.95)];
  cfg.baseBackgroundColor = [UIColor colorWithWhite:1.0 alpha:(isDismiss ? 0.08 : 0.13)];
  cfg.baseForegroundColor = fg;
  cfg.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
  cfg.background.strokeWidth = 0.0;
  cfg.titleLineBreakMode = NSLineBreakByClipping;
  cfg.contentInsets = NSDirectionalEdgeInsetsMake(0.0, 10.0, 0.0, 10.0);
  if (sym.length > 0u) {
    UIImageSymbolConfiguration *sc = [UIImageSymbolConfiguration configurationWithPointSize:12.0
                                                                                     weight:UIImageSymbolWeightMedium];
    cfg.image = [UIImage systemImageNamed:sym withConfiguration:sc];
    cfg.imagePadding = 4.0;
  }
  cfg.attributedTitle = [[NSAttributedString alloc]
      initWithString:title
          attributes:@{ NSFontAttributeName : [UIFont systemFontOfSize:12.5 weight:UIFontWeightMedium],
                        NSForegroundColorAttributeName : fg }];
  UIButton *btn = [UIButton buttonWithConfiguration:cfg primaryAction:nil];
  btn.translatesAutoresizingMaskIntoConstraints = NO;
  btn.accessibilityIdentifier = accId;
  btn.tag = tag;
  btn.pointerInteractionEnabled = YES;
  if (@available(iOS 15.0, *)) { btn.focusEffect = nil; }
  [NSLayoutConstraint activateConstraints:@[
    [btn.heightAnchor constraintEqualToConstant:30.0],
    [btn.widthAnchor constraintGreaterThanOrEqualToConstant:minWidth],
  ]];
  [btn addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
  return btn;
}

- (NSArray<UIView *> *)buildImeAccessoryButtons {
  BOOL zh = self.useChineseUI;
  SEL act = @selector(imeShortcutButtonTapped:);
  UIButton *panBtn = [self makeImeBarButtonWithTitle:(zh ? @"上移" : @"Pan Up")
                                              symbol:@"arrow.up.to.line"
                                               accId:@"afar_ime_pan_toggle"
                                                 tag:-2
                                            minWidth:54.0
                                           isDismiss:NO
                                              action:@selector(imePanToggleButtonTapped)];
  self.imePanButton = panBtn;
  return @[
    [self makeImeBarButtonWithTitle:(zh ? @"粘贴" : @"Paste") symbol:nil accId:@"afar_kb_bar_paste"
                                tag:(NSInteger)AFStreamShortcutPasteHost minWidth:44.0 isDismiss:NO action:act],
    [self makeImeBarButtonWithTitle:(zh ? @"贴平板" : @"iPad Paste") symbol:nil accId:@"afar_kb_bar_paste_ipad"
                                tag:(NSInteger)AFStreamShortcutPasteIpad minWidth:54.0 isDismiss:NO action:act],
    [self makeImeBarButtonWithTitle:(zh ? @"复制" : @"Copy") symbol:nil accId:@"afar_kb_bar_copy"
                                tag:(NSInteger)AFStreamShortcutCopy minWidth:44.0 isDismiss:NO action:act],
    [self makeImeBarButtonWithTitle:(zh ? @"全选" : @"All") symbol:nil accId:@"afar_kb_bar_select_all"
                                tag:(NSInteger)AFStreamShortcutSelectAll minWidth:40.0 isDismiss:NO action:act],
    [self makeImeBarButtonWithTitle:@"Tab" symbol:nil accId:@"afar_kb_bar_tab"
                                tag:(NSInteger)AFStreamShortcutTab minWidth:42.0 isDismiss:NO action:act],
    [self makeImeBarButtonWithTitle:@"Esc" symbol:nil accId:@"afar_kb_bar_esc"
                                tag:(NSInteger)AFStreamShortcutEsc minWidth:42.0 isDismiss:NO action:act],
    [self makeImeBarButtonWithTitle:@"Ctrl+C" symbol:nil accId:@"afar_kb_bar_ctrl_c"
                                tag:(NSInteger)AFStreamShortcutCtrlC minWidth:54.0 isDismiss:NO action:act],
    [self makeImeBarButtonWithTitle:@"←" symbol:nil accId:@"afar_kb_bar_left"
                                tag:(NSInteger)AFStreamShortcutArrowLeft minWidth:34.0 isDismiss:NO action:act],
    [self makeImeBarButtonWithTitle:@"↑" symbol:nil accId:@"afar_kb_bar_up"
                                tag:(NSInteger)AFStreamShortcutArrowUp minWidth:34.0 isDismiss:NO action:act],
    [self makeImeBarButtonWithTitle:@"↓" symbol:nil accId:@"afar_kb_bar_down"
                                tag:(NSInteger)AFStreamShortcutArrowDown minWidth:34.0 isDismiss:NO action:act],
    [self makeImeBarButtonWithTitle:@"→" symbol:nil accId:@"afar_kb_bar_right"
                                tag:(NSInteger)AFStreamShortcutArrowRight minWidth:34.0 isDismiss:NO action:act],
    panBtn,
    [self makeImeBarButtonWithTitle:(zh ? @"收起" : @"Hide") symbol:@"keyboard.chevron.compact.down"
                              accId:@"afar_kb_bar_dismiss" tag:-1 minWidth:54.0 isDismiss:YES
                             action:@selector(imeDismissButtonTapped)],
  ];
}

- (UIView *)buildImeAccessoryView {
  UIView *bar = [[UIView alloc] initWithFrame:CGRectMake(0.0, 0.0, 320.0, kAFImeAccessoryHeightPt)];
  bar.autoresizingMask = UIViewAutoresizingFlexibleWidth;
  bar.backgroundColor = [UIColor clearColor];
  bar.accessibilityIdentifier = @"afar_kb_accessory_bar";

  UIVisualEffectView *blur =
      [[UIVisualEffectView alloc] initWithEffect:[UIBlurEffect effectWithStyle:UIBlurEffectStyleSystemThinMaterialDark]];
  blur.translatesAutoresizingMaskIntoConstraints = NO;
  blur.userInteractionEnabled = NO;
  blur.contentView.backgroundColor =
      [UIColor colorWithRed:16.0 / 255.0 green:18.0 / 255.0 blue:24.0 / 255.0 alpha:0.42];
  [bar addSubview:blur];

  UIView *topLine = [[UIView alloc] init];
  topLine.translatesAutoresizingMaskIntoConstraints = NO;
  topLine.userInteractionEnabled = NO;
  topLine.backgroundColor = [UIColor colorWithWhite:1.0 alpha:0.18];
  [bar addSubview:topLine];

  UIScrollView *scroll = [[UIScrollView alloc] init];
  scroll.translatesAutoresizingMaskIntoConstraints = NO;
  scroll.showsHorizontalScrollIndicator = NO;
  scroll.showsVerticalScrollIndicator = NO;
  scroll.alwaysBounceHorizontal = YES;
  scroll.delaysContentTouches = NO;
  scroll.contentInset = UIEdgeInsetsMake(0.0, 10.0, 0.0, 10.0);
  [bar addSubview:scroll];

  UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:[self buildImeAccessoryButtons]];
  stack.translatesAutoresizingMaskIntoConstraints = NO;
  stack.axis = UILayoutConstraintAxisHorizontal;
  stack.alignment = UIStackViewAlignmentCenter;
  stack.spacing = 6.0;
  [scroll addSubview:stack];

  UILayoutGuide *safe = bar.safeAreaLayoutGuide;
  [NSLayoutConstraint activateConstraints:@[
    [blur.topAnchor constraintEqualToAnchor:bar.topAnchor],
    [blur.bottomAnchor constraintEqualToAnchor:bar.bottomAnchor],
    [blur.leadingAnchor constraintEqualToAnchor:bar.leadingAnchor],
    [blur.trailingAnchor constraintEqualToAnchor:bar.trailingAnchor],
    [topLine.topAnchor constraintEqualToAnchor:bar.topAnchor],
    [topLine.leadingAnchor constraintEqualToAnchor:bar.leadingAnchor],
    [topLine.trailingAnchor constraintEqualToAnchor:bar.trailingAnchor],
    [topLine.heightAnchor constraintEqualToConstant:0.5],
    [scroll.topAnchor constraintEqualToAnchor:bar.topAnchor],
    [scroll.bottomAnchor constraintEqualToAnchor:bar.bottomAnchor],
    [scroll.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],
    [scroll.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],
    [stack.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor],
    [stack.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor],
    [stack.leadingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.leadingAnchor],
    [stack.trailingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.trailingAnchor],
    [stack.heightAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.heightAnchor],
  ]];
  return bar;
}

- (void)imeShortcutButtonTapped:(UIButton *)sender {
  [self performShortcutAction:(AFStreamShortcutAction)sender.tag];
}

- (void)imePanToggleButtonTapped {
  if (!self.started || self.suspendedForOverlay) { return; }
  if ([self.delegate respondsToSelector:@selector(streamInputDidToggleKeyboardPan:)]) {
    [self.delegate streamInputDidToggleKeyboardPan:self];
  }
}

- (void)imeUpdatePanButtonShifted:(BOOL)shifted {
  UIButton *btn = self.imePanButton;
  if (btn == nil) { return; }
  BOOL zh = self.useChineseUI;
  UIColor *yellow = [UIColor colorWithRed:1.0 green:228.0 / 255.0 blue:92.0 / 255.0 alpha:1.0];
  UIColor *fg = shifted ? yellow : [UIColor colorWithWhite:1.0 alpha:0.95];
  UIButtonConfiguration *cfg = [btn.configuration copy] ?: [UIButtonConfiguration filledButtonConfiguration];
  cfg.baseBackgroundColor = shifted
      ? [UIColor colorWithRed:1.0 green:228.0 / 255.0 blue:92.0 / 255.0 alpha:0.20]
      : [UIColor colorWithWhite:1.0 alpha:0.13];
  cfg.baseForegroundColor = fg;
  cfg.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
  cfg.background.strokeWidth = shifted ? 0.75 : 0.0;
  cfg.background.strokeColor = shifted
      ? [UIColor colorWithRed:1.0 green:228.0 / 255.0 blue:92.0 / 255.0 alpha:0.42]
      : [UIColor clearColor];
  UIImageSymbolConfiguration *sc = [UIImageSymbolConfiguration configurationWithPointSize:12.0
                                                                                   weight:UIImageSymbolWeightMedium];
  UIImage *img = [UIImage systemImageNamed:(shifted ? @"arrow.down.to.line" : @"arrow.up.to.line")
                         withConfiguration:sc];
  if (shifted && img != nil) {
    img = [img imageWithTintColor:yellow renderingMode:UIImageRenderingModeAlwaysOriginal];
  }
  cfg.image = img;
  cfg.imagePadding = 4.0;
  NSString *title = shifted ? (zh ? @"复位" : @"Reset") : (zh ? @"上移" : @"Pan Up");
  cfg.attributedTitle = [[NSAttributedString alloc]
      initWithString:title
          attributes:@{ NSFontAttributeName : [UIFont systemFontOfSize:12.5 weight:UIFontWeightMedium],
                        NSForegroundColorAttributeName : fg }];
  btn.configuration = cfg;
  btn.selected = shifted;
}

- (void)imeDismissButtonTapped {
  [self imeDismissSoftKeyboard];
}

- (void)imeRefreshLocalizedUI {
  UITextField *tf = self.imeField;
  if (tf == nil) { return; }
  BOOL wasShifted = (self.imePanButton != nil && self.imePanButton.selected);
  tf.inputAccessoryView = [self buildImeAccessoryView];
  [self imeUpdatePanButtonShifted:wasShifted];
  if ([tf isFirstResponder]) {
    [tf reloadInputViews];
  }
}

- (void)ensureImeField {
  UIView *host = self.hostView;
  if (host == nil || self.imeField != nil) { return; }
  UITextField *tf = [[UITextField alloc] initWithFrame:CGRectMake(-100.0, -100.0, 1.0, 1.0)];
  tf.alpha = 0.02;
  tf.userInteractionEnabled = YES;
  tf.autocorrectionType = UITextAutocorrectionTypeNo;
  tf.autocapitalizationType = UITextAutocapitalizationTypeNone;
  tf.spellCheckingType = UITextSpellCheckingTypeNo;
  tf.smartQuotesType = UITextSmartQuotesTypeNo;
  tf.smartDashesType = UITextSmartDashesTypeNo;
  tf.smartInsertDeleteType = UITextSmartInsertDeleteTypeNo;
  tf.returnKeyType = UIReturnKeyDefault;
  tf.inputAccessoryView = [self buildImeAccessoryView];
  tf.delegate = self;
  tf.text = kAFImeSentinel;
  [tf addTarget:self action:@selector(imeEditingChanged:)
      forControlEvents:UIControlEventEditingChanged];
  [host addSubview:tf];
  self.imeField = tf;
}

- (void)resetImeSentinel {
  UITextField *tf = self.imeField;
  if (tf == nil) { return; }
  self.imeResetting = YES;
  tf.text = kAFImeSentinel;
  UITextPosition *end = tf.endOfDocument;
  if (end != nil) {
    tf.selectedTextRange = [tf textRangeFromPosition:end toPosition:end];
  }
  self.imeResetting = NO;
}

- (void)imeToggleSoftKeyboard {
  [self ensureImeField];
  UITextField *tf = self.imeField;
  if (tf == nil) { return; }
  if ([tf isFirstResponder]) {
    [tf resignFirstResponder];
  } else {
    [self resetImeSentinel];
    [tf becomeFirstResponder];
  }
}

- (void)imeDismissSoftKeyboard {
  if (self.imeField != nil && [self.imeField isFirstResponder]) {
    [self.imeField resignFirstResponder];
  }
}

- (void)sendUtf8TextChunked:(NSString *)text {
  NSUInteger totalLen = text.length;
  NSUInteger pos = 0u;
  while (pos < totalLen) {
    NSUInteger end = pos;
    NSUInteger utf8Bytes = 0u;
    while (end < totalLen) {
      NSRange seq = [text rangeOfComposedCharacterSequenceAtIndex:end];
      NSString *piece = [text substringWithRange:seq];
      NSUInteger pieceBytes = [piece lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
      if (utf8Bytes > 0u && (utf8Bytes + pieceBytes) > (NSUInteger)AF_DP_TEXT_MAX_BYTES) { break; }
      utf8Bytes += pieceBytes;
      end = NSMaxRange(seq);
      if (utf8Bytes >= (NSUInteger)AF_DP_TEXT_MAX_BYTES) { break; }
    }
    if (end <= pos) { break; }
    [self.sink sendTextCommit:[text substringWithRange:NSMakeRange(pos, end - pos)]];
    pos = end;
  }
}

- (nullable UIImage *)extractIpadPasteboardImage:(UIPasteboard *)pb {
  if (pb == nil) { return nil; }
  if (pb.hasImages) {
    UIImage *img = pb.image;
    if (img != nil) { return img; }
  }
  static NSArray<NSString *> *s_imgUtis = nil;
  static dispatch_once_t onceToken;
  dispatch_once(&onceToken, ^{
    s_imgUtis = @[ @"public.png", @"public.jpeg", @"public.heic", @"public.tiff", @"public.image" ];
  });
  for (NSString *uti in s_imgUtis) {
    if (![pb containsPasteboardTypes:@[ uti ]]) { continue; }
    NSData *data = [pb dataForPasteboardType:uti];
    if (data.length == 0u) { continue; }
    UIImage *img = [UIImage imageWithData:data];
    if (img != nil) { return img; }
  }
  return nil;
}

- (void)imeEditingChanged:(UITextField *)textField {
  if (self.imeResetting || !self.started) { return; }
  /* 中文拼音/手写/五笔组词中绝对静默，避免误发未上屏拼音。 */
  if (textField.markedTextRange != nil) { return; }
  NSString *raw = textField.text ?: @"";
  if (raw.length == 0u) {
    [self resetImeSentinel];
    [self.sink sendKeyHidUsage:(uint16_t)AF_HID_KEY_BACKSPACE down:YES];
    [self.sink sendKeyHidUsage:(uint16_t)AF_HID_KEY_BACKSPACE down:NO];
    return;
  }
  NSString *committed = [raw stringByReplacingOccurrencesOfString:kAFImeSentinel withString:@""];
  if (committed.length > 0u) { [self sendUtf8TextChunked:committed]; }
  [self resetImeSentinel];
}

- (void)textFieldDidBeginEditing:(UITextField *)textField {
  (void)textField;
  [self resetImeSentinel];
  if ([self.delegate respondsToSelector:@selector(streamInput:softKeyboardVisibilityChanged:)]) {
    [self.delegate streamInput:self softKeyboardVisibilityChanged:YES];
  }
}

- (void)textFieldDidEndEditing:(UITextField *)textField {
  (void)textField;
  if ([self.delegate respondsToSelector:@selector(streamInput:softKeyboardVisibilityChanged:)]) {
    [self.delegate streamInput:self softKeyboardVisibilityChanged:NO];
  }
}

- (BOOL)textFieldShouldReturn:(UITextField *)textField {
  if (!self.started) { return NO; }
  if (textField.markedTextRange != nil) { return YES; }
  [self.sink sendKeyHidUsage:(uint16_t)AF_HID_KEY_RETURN down:YES];
  [self.sink sendKeyHidUsage:(uint16_t)AF_HID_KEY_RETURN down:NO];
  return NO;
}

@end

#endif /* TARGET_OS_IPHONE */
