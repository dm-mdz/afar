/**
 ******************************************************************************
 * @file    AFStreamAudioOverlayView.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 直连全屏深色液态毛玻璃声音与麦克风开关弹层视图实现。
 ******************************************************************************
 */

#import "AFStreamAudioOverlayView.h"

#if TARGET_OS_IPHONE

#import "AFStreamGlassUI.h"

@interface AFStreamAudioOverlayView ()
@property (nonatomic, strong) UIView *cardView;
@property (nonatomic, strong) UISwitch *downSwitch;
@property (nonatomic, strong) UISwitch *micSwitch;
@property (nonatomic, assign) BOOL micAvailable;
@end

@implementation AFStreamAudioOverlayView

- (instancetype)initWithChineseUI:(BOOL)useChineseUI
                      audioDownOn:(BOOL)audioDownOn
                     micAvailable:(BOOL)micAvailable
                            micOn:(BOOL)micOn {
  self = [super initWithFrame:CGRectZero];
  if (self != nil) {
    _micAvailable = micAvailable;
    self.translatesAutoresizingMaskIntoConstraints = NO;
    self.accessibilityIdentifier = @"afar_stream_audio_overlay";
    self.backgroundColor = AFGlassBackdropColor();
    self.alpha = 0.0;
    UITapGestureRecognizer *tap =
        [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(handleBackdropTapped:)];
    tap.cancelsTouchesInView = NO;
    [self addGestureRecognizer:tap];
    [self buildCardWithChineseUI:useChineseUI audioDownOn:audioDownOn micOn:micOn];
  }
  return self;
}

- (UIView *)makeToggleRowWithSymbol:(NSString *)sym title:(NSString *)title sub:(NSString *)sub
                               isOn:(BOOL)isOn rowAccId:(NSString *)rowId swAccId:(NSString *)swId
                             action:(SEL)action outSwitch:(UISwitch * __strong *)outSw {
  UIView *row = [[UIView alloc] init];
  row.translatesAutoresizingMaskIntoConstraints = NO;
  row.accessibilityIdentifier = rowId;
  row.backgroundColor = AFGlassWhite(0.07);
  row.layer.cornerRadius = 12.0;
  row.layer.borderWidth = 1.0;
  row.layer.borderColor = AFGlassWhite(0.12).CGColor;

  UIImageView *ico = [[UIImageView alloc] initWithImage:AFGlassSymbolImage(sym, 15.0, UIImageSymbolWeightMedium)];
  ico.translatesAutoresizingMaskIntoConstraints = NO;
  ico.tintColor = AFGlassWhite(0.92);
  UILabel *tLbl = AFGlassMakeLabel(title, 13.5, UIFontWeightSemibold, [UIColor whiteColor]);
  UILabel *sLbl = AFGlassMakeLabel(sub, 11.5, UIFontWeightRegular, AFGlassWhite(0.62));
  sLbl.numberOfLines = 2;
  UIStackView *txtStack = AFGlassMakeStack(@[ tLbl, sLbl ], UILayoutConstraintAxisVertical, 2.0);
  [txtStack setContentCompressionResistancePriority:UILayoutPriorityDefaultLow
                                            forAxis:UILayoutConstraintAxisHorizontal];

  UISwitch *sw = [[UISwitch alloc] init];
  sw.translatesAutoresizingMaskIntoConstraints = NO;
  sw.accessibilityIdentifier = swId;
  sw.onTintColor = AFGlassGreen(1.0);
  sw.on = isOn;
  [sw addTarget:self action:action forControlEvents:UIControlEventValueChanged];
  if (outSw != NULL) { *outSw = sw; }

  [row addSubview:ico]; [row addSubview:txtStack]; [row addSubview:sw];
  [NSLayoutConstraint activateConstraints:@[
    [row.heightAnchor constraintGreaterThanOrEqualToConstant:56.0],
    [ico.leadingAnchor constraintEqualToAnchor:row.leadingAnchor constant:12.0],
    [ico.centerYAnchor constraintEqualToAnchor:row.centerYAnchor],
    [ico.widthAnchor constraintEqualToConstant:22.0],
    [txtStack.leadingAnchor constraintEqualToAnchor:ico.trailingAnchor constant:10.0],
    [txtStack.topAnchor constraintGreaterThanOrEqualToAnchor:row.topAnchor constant:8.0],
    [txtStack.bottomAnchor constraintLessThanOrEqualToAnchor:row.bottomAnchor constant:-8.0],
    [txtStack.centerYAnchor constraintEqualToAnchor:row.centerYAnchor],
    [txtStack.trailingAnchor constraintLessThanOrEqualToAnchor:sw.leadingAnchor constant:-10.0],
    [sw.trailingAnchor constraintEqualToAnchor:row.trailingAnchor constant:-12.0],
    [sw.centerYAnchor constraintEqualToAnchor:row.centerYAnchor],
  ]];
  return row;
}

- (void)buildCardWithChineseUI:(BOOL)zh audioDownOn:(BOOL)audioDownOn micOn:(BOOL)micOn {
  UIView *card = AFGlassMakeModalCard(18.0, 0.18, 0.22, 3.0);
  [self addSubview:card];
  UILabel *title = AFGlassMakeLabel(zh ? @"声音与麦克风" : @"Audio & Microphone",
                                    15.0, UIFontWeightSemibold, [UIColor whiteColor]);
  UIButton *closeBtn = AFGlassMakeCloseButton(zh, self, @selector(handleCloseTapped));
  UIStackView *hdr = AFGlassMakeStack(@[ title, closeBtn ], UILayoutConstraintAxisHorizontal, 8.0);
  hdr.distribution = UIStackViewDistributionEqualSpacing;

  UISwitch *downSw = nil;
  UIView *downRow = [self makeToggleRowWithSymbol:@"speaker.wave.2.fill"
                                            title:(zh ? @"电脑声音" : @"Computer Audio")
                                              sub:(zh ? @"将电脑音频传到 iPad 播放" : @"Play host audio on iPad")
                                             isOn:audioDownOn
                                         rowAccId:@"afar_stream_audio_down_row"
                                          swAccId:@"afar_stream_audio_down_switch"
                                           action:@selector(handleDownSwitchChanged:)
                                        outSwitch:&downSw];
  NSString *micSub = self.micAvailable
      ? (zh ? @"将 iPad 麦克风传给电脑" : @"Send iPad mic to host")
      : (zh ? @"未检测到虚拟声卡（建议安装免费 VB-CABLE）"
            : @"No virtual audio cable (install free VB-CABLE)");
  UISwitch *micSw = nil;
  UIView *micRow = [self makeToggleRowWithSymbol:@"mic.fill"
                                           title:(zh ? @"iPad 麦克风" : @"iPad Microphone")
                                             sub:micSub
                                            isOn:(self.micAvailable && micOn)
                                        rowAccId:@"afar_stream_audio_mic_row"
                                         swAccId:@"afar_stream_audio_mic_switch"
                                          action:@selector(handleMicSwitchChanged:)
                                       outSwitch:&micSw];
  if (!self.micAvailable) {
    micSw.enabled = NO;
    micSw.on = NO;
    micRow.alpha = 0.52;
  }
  UIStackView *vbox = AFGlassMakeStack(@[ hdr, downRow, micRow ], UILayoutConstraintAxisVertical, 10.0);
  [card addSubview:vbox];
  NSLayoutConstraint *prefW = [card.widthAnchor constraintEqualToConstant:320.0];
  prefW.priority = UILayoutPriorityDefaultHigh;
  [NSLayoutConstraint activateConstraints:@[
    [card.centerXAnchor constraintEqualToAnchor:self.centerXAnchor],
    [card.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
    prefW,
    [card.widthAnchor constraintLessThanOrEqualToAnchor:self.safeAreaLayoutGuide.widthAnchor constant:-28.0],
    [vbox.topAnchor constraintEqualToAnchor:card.topAnchor constant:14.0],
    [vbox.bottomAnchor constraintEqualToAnchor:card.bottomAnchor constant:-14.0],
    [vbox.leadingAnchor constraintEqualToAnchor:card.leadingAnchor constant:14.0],
    [vbox.trailingAnchor constraintEqualToAnchor:card.trailingAnchor constant:-14.0],
  ]];
  self.cardView = card;
  self.downSwitch = downSw;
  self.micSwitch = micSw;
}

- (void)syncAudioDown:(BOOL)audioDownOn micOn:(BOOL)micOn {
  if (self.downSwitch.isOn != audioDownOn) { [self.downSwitch setOn:audioDownOn animated:YES]; }
  BOOL effMic = self.micAvailable && micOn;
  if (self.micSwitch.isOn != effMic) { [self.micSwitch setOn:effMic animated:YES]; }
}

- (void)handleBackdropTapped:(UITapGestureRecognizer *)tap {
  if (!CGRectContainsPoint(self.cardView.frame, [tap locationInView:self]) && self.onRequestClose != nil) {
    self.onRequestClose();
  }
}

- (void)handleCloseTapped {
  if (self.onRequestClose != nil) { self.onRequestClose(); }
}

- (void)handleDownSwitchChanged:(UISwitch *)sender {
  if (self.onToggleAudioDown != nil) { self.onToggleAudioDown(sender.isOn); }
}

- (void)handleMicSwitchChanged:(UISwitch *)sender {
  if (self.onToggleMicUp != nil) { self.onToggleMicUp(sender.isOn); }
}

@end

#endif /* TARGET_OS_IPHONE */
