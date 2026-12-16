/**
 ******************************************************************************
 * @file    AFStreamGlassUI.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 直连 HUD 与弹层共享液态毛玻璃容器、色彩与布局工具实现。
 ******************************************************************************
 */

#import "AFStreamGlassUI.h"

#if TARGET_OS_IPHONE

UIColor *AFGlassWhite(CGFloat alpha) { return [UIColor colorWithWhite:1.0 alpha:alpha]; }

UIColor *AFGlassDarkTint(CGFloat alpha) {
  return [UIColor colorWithRed:16.0 / 255.0 green:18.0 / 255.0 blue:24.0 / 255.0 alpha:alpha];
}

UIColor *AFGlassYellow(CGFloat alpha) {
  return [UIColor colorWithRed:1.0 green:228.0 / 255.0 blue:92.0 / 255.0 alpha:alpha];
}

UIColor *AFGlassGreen(CGFloat alpha) {
  return [UIColor colorWithRed:52.0 / 255.0 green:199.0 / 255.0 blue:89.0 / 255.0 alpha:alpha];
}

UIColor *AFGlassRed(CGFloat alpha) {
  return [UIColor colorWithRed:1.0 green:105.0 / 255.0 blue:97.0 / 255.0 alpha:alpha];
}

UIColor *AFGlassInk(void) { return [UIColor colorWithWhite:17.0 / 255.0 alpha:1.0]; }

UIColor *AFGlassBackdropColor(void) {
  return [UIColor colorWithRed:8.0 / 255.0 green:12.0 / 255.0 blue:20.0 / 255.0 alpha:0.28];
}

UIImage * _Nullable AFGlassSymbolImage(NSString *name, CGFloat pt, UIImageSymbolWeight weight) {
  UIImageSymbolConfiguration *cfg = [UIImageSymbolConfiguration configurationWithPointSize:pt weight:weight];
  return [UIImage systemImageNamed:name withConfiguration:cfg];
}

void AFGlassPinSize(UIView *view, CGFloat width, CGFloat height) {
  [NSLayoutConstraint activateConstraints:@[
    [view.widthAnchor constraintEqualToConstant:width],
    [view.heightAnchor constraintEqualToConstant:height],
  ]];
}

void AFGlassPinEdges(UIView *view, UIView *host, CGFloat vPad, CGFloat hPad) {
  [NSLayoutConstraint activateConstraints:@[
    [view.topAnchor constraintEqualToAnchor:host.topAnchor constant:vPad],
    [view.bottomAnchor constraintEqualToAnchor:host.bottomAnchor constant:-vPad],
    [view.leadingAnchor constraintEqualToAnchor:host.leadingAnchor constant:hPad],
    [view.trailingAnchor constraintEqualToAnchor:host.trailingAnchor constant:-hPad],
  ]];
}

UIStackView *AFGlassMakeStack(NSArray<UIView *> *views, UILayoutConstraintAxis axis, CGFloat spacing) {
  UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:views];
  stack.translatesAutoresizingMaskIntoConstraints = NO;
  stack.axis = axis;
  stack.spacing = spacing;
  stack.alignment = (axis == UILayoutConstraintAxisHorizontal)
      ? UIStackViewAlignmentCenter : UIStackViewAlignmentFill;
  return stack;
}

UILabel *AFGlassMakeLabel(NSString *text, CGFloat size, UIFontWeight weight, UIColor *color) {
  UILabel *lbl = [[UILabel alloc] init];
  lbl.translatesAutoresizingMaskIntoConstraints = NO;
  lbl.userInteractionEnabled = NO;
  lbl.text = text;
  lbl.font = [UIFont systemFontOfSize:size weight:weight];
  lbl.textColor = color;
  lbl.lineBreakMode = NSLineBreakByTruncatingTail;
  return lbl;
}

UIView *AFGlassMakeDot(CGFloat size, UIColor *color) {
  UIView *dot = [[UIView alloc] init];
  dot.translatesAutoresizingMaskIntoConstraints = NO;
  dot.userInteractionEnabled = NO;
  dot.backgroundColor = color;
  dot.layer.cornerRadius = size * 0.5;
  AFGlassPinSize(dot, size, size);
  return dot;
}

UIButton *AFGlassMakeCircleIconButton(NSString *sym, CGFloat pt, UIImageSymbolWeight weight,
                                      UIColor *fg, UIColor * _Nullable bg) {
  UIButtonConfiguration *cfg = (bg != nil) ? [UIButtonConfiguration filledButtonConfiguration]
                                           : [UIButtonConfiguration plainButtonConfiguration];
  if (bg != nil) {
    cfg.baseBackgroundColor = bg;
    cfg.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
  }
  cfg.baseForegroundColor = fg;
  cfg.contentInsets = NSDirectionalEdgeInsetsZero;
  cfg.image = AFGlassSymbolImage(sym, pt, weight);
  UIButton *btn = [UIButton buttonWithConfiguration:cfg primaryAction:nil];
  btn.translatesAutoresizingMaskIntoConstraints = NO;
  btn.pointerInteractionEnabled = YES;
  if (@available(iOS 15.0, *)) { btn.focusEffect = nil; }
  AFGlassPinSize(btn, 28.0, 28.0);
  return btn;
}

UIButton *AFGlassMakeCloseButton(BOOL zh, id target, SEL action) {
  UIButton *btn = AFGlassMakeCircleIconButton(@"xmark.circle.fill", 20.0, UIImageSymbolWeightRegular,
                                              AFGlassWhite(0.65), nil);
  btn.accessibilityLabel = zh ? @"关闭" : @"Close";
  [btn addTarget:target action:action forControlEvents:UIControlEventTouchUpInside];
  return btn;
}

UIVisualEffectView *AFGlassAttachBacking(UIView *host, AFGlassSpec spec, UIColor *tint,
                                         UIColor * _Nullable borderColor) {
  host.backgroundColor = [UIColor clearColor];
  host.clipsToBounds = NO;
  host.layer.shadowColor = [UIColor blackColor].CGColor;
  host.layer.shadowOffset = CGSizeMake(0.0, spec.shadowOffsetY);
  host.layer.shadowOpacity = spec.shadowOpacity;
  host.layer.shadowRadius = spec.shadowRadius;
  UIVisualEffectView *blur =
      [[UIVisualEffectView alloc] initWithEffect:[UIBlurEffect effectWithStyle:spec.style]];
  blur.translatesAutoresizingMaskIntoConstraints = NO;
  blur.userInteractionEnabled = NO;
  blur.layer.cornerRadius = spec.radius;
  blur.layer.masksToBounds = YES;
  blur.layer.borderWidth = 1.0;
  blur.layer.borderColor = (borderColor ?: AFGlassWhite(spec.borderAlpha)).CGColor;
  blur.contentView.backgroundColor = tint;
  [host insertSubview:blur atIndex:0];
  AFGlassPinEdges(blur, host, 0.0, 0.0);
  return blur;
}

UIView *AFGlassMakeView(AFGlassSpec spec, UIColor *tint, UIColor * _Nullable borderColor,
                        UIVisualEffectView * _Nullable __strong * _Nullable outBlur) {
  UIView *view = [[UIView alloc] init];
  view.translatesAutoresizingMaskIntoConstraints = NO;
  UIVisualEffectView *blur = AFGlassAttachBacking(view, spec, tint, borderColor);
  if (outBlur != NULL) { *outBlur = blur; }
  return view;
}

UIView *AFGlassMakeModalCard(CGFloat radius, CGFloat borderAlpha, CGFloat tintAlpha,
                             CGFloat shadowOffsetY) {
  AFGlassSpec spec = { UIBlurEffectStyleSystemThickMaterialDark, radius, borderAlpha, 0.34f, 22.0, shadowOffsetY };
  return AFGlassMakeView(spec, AFGlassDarkTint(tintAlpha), nil, NULL);
}

#endif /* TARGET_OS_IPHONE */
