/**
 ******************************************************************************
 * @file    AFStreamAudioOverlayView.m
 * @author  Afar_C
 * @version 2.0.0
 * @brief   iPad 直连全屏深色液态毛玻璃声音与麦克风模式弹层视图实现（V2）。
 ******************************************************************************
 */

#import "AFStreamAudioOverlayView.h"

#if TARGET_OS_IPHONE

#import "AFStreamGlassUI.h"

static UIColor *AFOverlaySkyBlue(CGFloat alpha) {
  return [UIColor colorWithRed:56.0 / 255.0 green:189.0 / 255.0 blue:248.0 / 255.0 alpha:alpha];
}

static UIColor *AFOverlaySkyBlueText(void) {
  return [UIColor colorWithRed:125.0 / 255.0 green:211.0 / 255.0 blue:252.0 / 255.0 alpha:0.96];
}

@interface AFStreamAudioOverlayView ()
@property (nonatomic, strong) UIView *cardView;
@property (nonatomic, strong) UISwitch *downSwitch;
@property (nonatomic, strong) UISwitch *micSwitch;
@property (nonatomic, strong, nullable) UISegmentedControl *micModeSeg;
@property (nonatomic, strong, nullable) UIView *micHintBox;
@property (nonatomic, strong, nullable) UILabel *micHintLabel;
@property (nonatomic, assign) BOOL useChineseUI;
@property (nonatomic, assign) BOOL micAvailable;
@property (nonatomic, assign) BOOL audioDownOn;
@property (nonatomic, assign) BOOL micOn;
@property (nonatomic, assign) AFStreamMicUserMode micUserMode;
@property (nonatomic, assign) AFStreamMicCaptureMode effectiveMicMode;
@property (nonatomic, assign) BOOL builtInAcousticRoute;
@end

@implementation AFStreamAudioOverlayView

- (instancetype)initWithChineseUI:(BOOL)useChineseUI
                      audioDownOn:(BOOL)audioDownOn
                     micAvailable:(BOOL)micAvailable
                            micOn:(BOOL)micOn
                      micUserMode:(AFStreamMicUserMode)micUserMode
                 effectiveMicMode:(AFStreamMicCaptureMode)effectiveMicMode
             builtInAcousticRoute:(BOOL)builtInAcousticRoute {
  self = [super initWithFrame:CGRectZero];
  if (self != nil) {
    _useChineseUI = useChineseUI;
    _micAvailable = micAvailable;
    _audioDownOn = audioDownOn;
    _micOn = micAvailable && micOn;
    _micUserMode = AFSanitizeMicUserMode((NSInteger)micUserMode);
    _effectiveMicMode = effectiveMicMode;
    _builtInAcousticRoute = builtInAcousticRoute;
    self.translatesAutoresizingMaskIntoConstraints = NO;
    self.accessibilityIdentifier = @"afar_stream_audio_overlay";
    self.backgroundColor = AFGlassBackdropColor();
    self.alpha = 0.0;
    UITapGestureRecognizer *tap =
        [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(handleBackdropTapped:)];
    tap.cancelsTouchesInView = NO;
    [self addGestureRecognizer:tap];
    [self buildCardWithChineseUI:useChineseUI audioDownOn:audioDownOn micOn:_micOn];
  }
  return self;
}

- (UIView *)makeToggleHeaderWithSymbol:(NSString *)sym title:(NSString *)title sub:(NSString *)sub
                                  isOn:(BOOL)isOn swAccId:(NSString *)swId
                                action:(SEL)action outSwitch:(UISwitch * __strong *)outSw {
  UIView *hdr = [[UIView alloc] init];
  hdr.translatesAutoresizingMaskIntoConstraints = NO;

  UIImageView *ico = [[UIImageView alloc]
      initWithImage:AFGlassSymbolImage(sym, 15.0, UIImageSymbolWeightMedium)];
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
  if (outSw != NULL) {
    *outSw = sw;
  }

  [hdr addSubview:ico];
  [hdr addSubview:txtStack];
  [hdr addSubview:sw];
  [NSLayoutConstraint activateConstraints:@[
    [hdr.heightAnchor constraintGreaterThanOrEqualToConstant:40.0],
    [ico.leadingAnchor constraintEqualToAnchor:hdr.leadingAnchor],
    [ico.centerYAnchor constraintEqualToAnchor:hdr.centerYAnchor],
    [ico.widthAnchor constraintEqualToConstant:22.0],
    [txtStack.leadingAnchor constraintEqualToAnchor:ico.trailingAnchor constant:10.0],
    [txtStack.topAnchor constraintGreaterThanOrEqualToAnchor:hdr.topAnchor],
    [txtStack.bottomAnchor constraintLessThanOrEqualToAnchor:hdr.bottomAnchor],
    [txtStack.centerYAnchor constraintEqualToAnchor:hdr.centerYAnchor],
    [txtStack.trailingAnchor constraintLessThanOrEqualToAnchor:sw.leadingAnchor constant:-10.0],
    [sw.trailingAnchor constraintEqualToAnchor:hdr.trailingAnchor],
    [sw.centerYAnchor constraintEqualToAnchor:hdr.centerYAnchor],
  ]];
  return hdr;
}

- (UIView *)makeRowContainerWithAccId:(NSString *)rowId {
  UIView *row = [[UIView alloc] init];
  row.translatesAutoresizingMaskIntoConstraints = NO;
  row.accessibilityIdentifier = rowId;
  row.backgroundColor = AFGlassWhite(0.07);
  row.layer.cornerRadius = 12.0;
  row.layer.borderWidth = 1.0;
  row.layer.borderColor = AFGlassWhite(0.12).CGColor;
  return row;
}

- (UIView *)makeDownRowWithChineseUI:(BOOL)zh audioDownOn:(BOOL)audioDownOn {
  UIView *row = [self makeRowContainerWithAccId:@"afar_stream_audio_down_row"];
  UISwitch *downSw = nil;
  UIView *hdr = [self makeToggleHeaderWithSymbol:@"speaker.wave.2.fill"
                                           title:(zh ? @"电脑声音" : @"Computer Audio")
                                             sub:(zh ? @"将电脑音频传到 iPad 播放" : @"Play host audio on iPad")
                                            isOn:audioDownOn
                                         swAccId:@"afar_stream_audio_down_switch"
                                          action:@selector(handleDownSwitchChanged:)
                                       outSwitch:&downSw];
  [row addSubview:hdr];
  [NSLayoutConstraint activateConstraints:@[
    [row.heightAnchor constraintGreaterThanOrEqualToConstant:56.0],
    [hdr.topAnchor constraintEqualToAnchor:row.topAnchor constant:8.0],
    [hdr.bottomAnchor constraintEqualToAnchor:row.bottomAnchor constant:-8.0],
    [hdr.leadingAnchor constraintEqualToAnchor:row.leadingAnchor constant:12.0],
    [hdr.trailingAnchor constraintEqualToAnchor:row.trailingAnchor constant:-12.0],
  ]];
  self.downSwitch = downSw;
  return row;
}

- (UIView *)buildMicModeSectionWithChineseUI:(BOOL)zh {
  UIView *div = [[UIView alloc] init];
  div.translatesAutoresizingMaskIntoConstraints = NO;
  div.backgroundColor = AFGlassWhite(0.10);
  [div.heightAnchor constraintEqualToConstant:1.0].active = YES;

  NSArray<NSString *> *items = @[
    zh ? @"原声透传" : @"Raw",
    zh ? @"语音降噪" : @"Voice Denoise",
  ];
  UISegmentedControl *seg = [[UISegmentedControl alloc] initWithItems:items];
  seg.translatesAutoresizingMaskIntoConstraints = NO;
  seg.accessibilityIdentifier = @"afar_stream_audio_mic_mode_seg";
  seg.backgroundColor = AFGlassWhite(0.08);
  NSDictionary *normalAttrs = @{
    NSFontAttributeName : [UIFont systemFontOfSize:12.0 weight:UIFontWeightMedium],
    NSForegroundColorAttributeName : AFGlassWhite(0.84),
  };
  NSDictionary *selectedAttrs = @{
    NSFontAttributeName : [UIFont systemFontOfSize:12.0 weight:UIFontWeightSemibold],
    NSForegroundColorAttributeName : AFGlassInk(),
  };
  [seg setTitleTextAttributes:normalAttrs forState:UIControlStateNormal];
  [seg setTitleTextAttributes:selectedAttrs forState:UIControlStateSelected];
  [seg addTarget:self action:@selector(handleMicModeChanged:) forControlEvents:UIControlEventValueChanged];
  [seg.heightAnchor constraintEqualToConstant:30.0].active = YES;

  UIView *hintBox = [[UIView alloc] init];
  hintBox.translatesAutoresizingMaskIntoConstraints = NO;
  hintBox.layer.cornerRadius = 8.0;
  hintBox.layer.borderWidth = 1.0;

  UILabel *hintLbl = AFGlassMakeLabel(@"", 11.5, UIFontWeightRegular, AFGlassWhite(0.62));
  hintLbl.accessibilityIdentifier = @"afar_stream_audio_mic_hint_label";
  hintLbl.numberOfLines = 0;
  hintLbl.lineBreakMode = NSLineBreakByWordWrapping;
  [hintBox addSubview:hintLbl];
  AFGlassPinEdges(hintLbl, hintBox, 6.0, 9.0);

  self.micModeSeg = seg;
  self.micHintBox = hintBox;
  self.micHintLabel = hintLbl;

  UIStackView *sec = AFGlassMakeStack(@[ div, seg, hintBox ], UILayoutConstraintAxisVertical, 8.0);
  sec.alignment = UIStackViewAlignmentFill;
  return sec;
}

- (UIView *)makeMicRowWithChineseUI:(BOOL)zh micOn:(BOOL)micOn {
  UIView *row = [self makeRowContainerWithAccId:@"afar_stream_audio_mic_row"];
  NSString *micSub = self.micAvailable
      ? (zh ? @"将 iPad 麦克风传给电脑" : @"Send iPad mic to host")
      : (zh ? @"未检测到虚拟声卡（建议安装免费 VB-CABLE）"
            : @"No virtual audio cable (install free VB-CABLE)");
  UISwitch *micSw = nil;
  UIView *hdr = [self makeToggleHeaderWithSymbol:@"mic.fill"
                                           title:(zh ? @"iPad 麦克风" : @"iPad Microphone")
                                             sub:micSub
                                            isOn:(self.micAvailable && micOn)
                                         swAccId:@"afar_stream_audio_mic_switch"
                                          action:@selector(handleMicSwitchChanged:)
                                       outSwitch:&micSw];
  self.micSwitch = micSw;

  NSMutableArray<UIView *> *parts = [NSMutableArray arrayWithObject:hdr];
  if (self.micAvailable) {
    [parts addObject:[self buildMicModeSectionWithChineseUI:zh]];
  } else {
    micSw.enabled = NO;
    micSw.on = NO;
    row.alpha = 0.52;
  }
  UIStackView *vstack = AFGlassMakeStack(parts, UILayoutConstraintAxisVertical, 8.0);
  vstack.alignment = UIStackViewAlignmentFill;
  [row addSubview:vstack];
  [NSLayoutConstraint activateConstraints:@[
    [row.heightAnchor constraintGreaterThanOrEqualToConstant:56.0],
    [vstack.topAnchor constraintEqualToAnchor:row.topAnchor constant:8.0],
    [vstack.bottomAnchor constraintEqualToAnchor:row.bottomAnchor constant:-10.0],
    [vstack.leadingAnchor constraintEqualToAnchor:row.leadingAnchor constant:12.0],
    [vstack.trailingAnchor constraintEqualToAnchor:row.trailingAnchor constant:-12.0],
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

  UIView *downRow = [self makeDownRowWithChineseUI:zh audioDownOn:audioDownOn];
  UIView *micRow = [self makeMicRowWithChineseUI:zh micOn:micOn];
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
  [self refreshMicModeUI];
}

- (NSString *)hintTextForKind:(AFStreamMicHintKind)kind {
  BOOL zh = self.useChineseUI;
  BOOL isDenoise = (self.micUserMode == AFStreamMicUserModeVoiceDenoise);
  switch (kind) {
    case AFStreamMicHintMicOff:
      if (isDenoise) {
        return zh ? @"打开「iPad 麦克风」后可切换模式（当前记忆：语音降噪）"
                  : @"Turn on iPad Microphone to switch modes (saved: Voice Denoise)";
      }
      return zh ? @"打开「iPad 麦克风」后可切换模式（当前记忆：原声透传）"
                : @"Turn on iPad Microphone to switch modes (saved: Raw)";
    case AFStreamMicHintRawActive:
      return zh ? @"原声直通，无降噪与自动增益，适合语音输入与外接耳机"
                : @"Raw passthrough without NS/AGC — best for voice input & headsets";
    case AFStreamMicHintRawHeadsetDuplex:
      return zh ? @"原声直通，同时保持 48kHz 耳机立体声播放"
                : @"Raw passthrough with full 48kHz stereo headset playback";
    case AFStreamMicHintSpeakerAecGuard:
      return zh ? @"已自动开启外放防啸叫保护（插上耳机或关闭电脑声音自动恢复纯原声）"
                : @"Speaker anti-howling AEC active (use headphones or mute host audio for pure raw)";
    case AFStreamMicHintDenoiseActive:
      return zh ? @"已开启系统语音降噪（已禁自动增益防底噪抽吸），适合嘈杂环境"
                : @"System voice noise suppression on (AGC off to prevent pumping) — for noisy rooms";
    case AFStreamMicHintDenoiseHeadsetCaveat:
      return zh ? @"已开启系统语音降噪（无自动增益抽吸）；耳机播放可能略微变轻或转为单声道"
                : @"Voice noise suppression on (AGC off); headset audio may soften or drop to mono";
    case AFStreamMicHintDenoiseSpeakerAec:
      return zh ? @"已开启系统语音降噪与外放防啸叫保护（已禁自动增益防底噪抽吸）"
                : @"Voice noise suppression and speaker AEC active (AGC off to prevent pumping)";
    case AFStreamMicHintNone:
    default:
      return @"";
  }
}

- (void)applyHintStyleForKind:(AFStreamMicHintKind)kind {
  UIView *box = self.micHintBox;
  UILabel *lbl = self.micHintLabel;
  if (box == nil || lbl == nil) {
    return;
  }
  switch (kind) {
    case AFStreamMicHintRawActive:
    case AFStreamMicHintRawHeadsetDuplex:
      lbl.textColor = AFGlassGreen(0.95);
      box.backgroundColor = AFGlassGreen(0.12);
      box.layer.borderColor = AFGlassGreen(0.32).CGColor;
      break;
    case AFStreamMicHintSpeakerAecGuard:
      lbl.textColor = AFGlassYellow(0.98);
      box.backgroundColor = AFGlassYellow(0.13);
      box.layer.borderColor = AFGlassYellow(0.38).CGColor;
      break;
    case AFStreamMicHintDenoiseActive:
    case AFStreamMicHintDenoiseHeadsetCaveat:
    case AFStreamMicHintDenoiseSpeakerAec:
      lbl.textColor = AFOverlaySkyBlueText();
      box.backgroundColor = AFOverlaySkyBlue(0.13);
      box.layer.borderColor = AFOverlaySkyBlue(0.36).CGColor;
      break;
    case AFStreamMicHintMicOff:
    case AFStreamMicHintNone:
    default:
      lbl.textColor = AFGlassWhite(0.62);
      box.backgroundColor = AFGlassWhite(0.05);
      box.layer.borderColor = AFGlassWhite(0.12).CGColor;
      break;
  }
}

- (void)refreshMicModeUI {
  if (!self.micAvailable || self.micModeSeg == nil) {
    return;
  }
  NSInteger segIdx = (self.micUserMode == AFStreamMicUserModeVoiceDenoise) ? 1 : 0;
  if (self.micModeSeg.selectedSegmentIndex != segIdx) {
    self.micModeSeg.selectedSegmentIndex = segIdx;
  }
  self.micModeSeg.selectedSegmentTintColor =
      (segIdx == 1) ? AFOverlaySkyBlue(1.0) : [UIColor whiteColor];
  self.micModeSeg.enabled = self.micOn;
  self.micModeSeg.alpha = self.micOn ? 1.0 : 0.45;

  AFStreamMicHintKind kind = AFResolveMicOverlayHintKind(self.micOn,
                                                         self.audioDownOn,
                                                         self.micUserMode,
                                                         self.effectiveMicMode,
                                                         self.builtInAcousticRoute);
  self.micHintLabel.text = [self hintTextForKind:kind];
  [self applyHintStyleForKind:kind];
}

- (void)syncAudioDown:(BOOL)audioDownOn
                micOn:(BOOL)micOn
          micUserMode:(AFStreamMicUserMode)micUserMode
     effectiveMicMode:(AFStreamMicCaptureMode)effectiveMicMode
 builtInAcousticRoute:(BOOL)builtInAcousticRoute {
  self.audioDownOn = audioDownOn;
  BOOL effMic = self.micAvailable && micOn;
  self.micOn = effMic;
  self.micUserMode = AFSanitizeMicUserMode((NSInteger)micUserMode);
  self.effectiveMicMode = effectiveMicMode;
  self.builtInAcousticRoute = builtInAcousticRoute;
  if (self.downSwitch.isOn != audioDownOn) {
    [self.downSwitch setOn:audioDownOn animated:YES];
  }
  if (self.micSwitch.isOn != effMic) {
    [self.micSwitch setOn:effMic animated:YES];
  }
  [self refreshMicModeUI];
}

- (void)handleBackdropTapped:(UITapGestureRecognizer *)tap {
  if (!CGRectContainsPoint(self.cardView.frame, [tap locationInView:self]) &&
      self.onRequestClose != nil) {
    self.onRequestClose();
  }
}

- (void)handleCloseTapped {
  if (self.onRequestClose != nil) {
    self.onRequestClose();
  }
}

- (void)handleDownSwitchChanged:(UISwitch *)sender {
  self.audioDownOn = sender.isOn;
  [self refreshMicModeUI];
  if (self.onToggleAudioDown != nil) {
    self.onToggleAudioDown(sender.isOn);
  }
}

- (void)handleMicSwitchChanged:(UISwitch *)sender {
  self.micOn = self.micAvailable && sender.isOn;
  [self refreshMicModeUI];
  if (self.onToggleMicUp != nil) {
    self.onToggleMicUp(sender.isOn);
  }
}

- (void)handleMicModeChanged:(UISegmentedControl *)sender {
  AFStreamMicUserMode mode = (sender.selectedSegmentIndex == 1)
      ? AFStreamMicUserModeVoiceDenoise
      : AFStreamMicUserModeRaw;
  self.micUserMode = mode;
  [self refreshMicModeUI];
  if (self.onSelectMicUserMode != nil) {
    self.onSelectMicUserMode(mode);
  }
}

@end

#endif /* TARGET_OS_IPHONE */
