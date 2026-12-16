/**
 ******************************************************************************
 * @file    AFStreamGlassUI.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 直连 HUD 与弹层共享液态毛玻璃容器、色彩与布局工具接口。
 ******************************************************************************
 */

#ifndef AF_STREAM_GLASS_UI_H
#define AF_STREAM_GLASS_UI_H

#import <Foundation/Foundation.h>

#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

typedef struct {
  UIBlurEffectStyle style;
  CGFloat radius;
  CGFloat borderAlpha;
  float shadowOpacity;
  CGFloat shadowRadius;
  CGFloat shadowOffsetY;
} AFGlassSpec;

UIColor *AFGlassWhite(CGFloat alpha);
UIColor *AFGlassDarkTint(CGFloat alpha);
UIColor *AFGlassYellow(CGFloat alpha);
UIColor *AFGlassGreen(CGFloat alpha);
UIColor *AFGlassRed(CGFloat alpha);
UIColor *AFGlassInk(void);
UIColor *AFGlassBackdropColor(void);

UIImage * _Nullable AFGlassSymbolImage(NSString *name, CGFloat pt, UIImageSymbolWeight weight);
void AFGlassPinSize(UIView *view, CGFloat width, CGFloat height);
void AFGlassPinEdges(UIView *view, UIView *host, CGFloat vPad, CGFloat hPad);
UIStackView *AFGlassMakeStack(NSArray<UIView *> *views, UILayoutConstraintAxis axis, CGFloat spacing);
UILabel *AFGlassMakeLabel(NSString *text, CGFloat size, UIFontWeight weight, UIColor *color);
UIView *AFGlassMakeDot(CGFloat size, UIColor *color);
UIButton *AFGlassMakeCircleIconButton(NSString *sym, CGFloat pt, UIImageSymbolWeight weight,
                                      UIColor *fg, UIColor * _Nullable bg);
UIButton *AFGlassMakeCloseButton(BOOL zh, id target, SEL action);

UIVisualEffectView *AFGlassAttachBacking(UIView *host, AFGlassSpec spec, UIColor *tint,
                                         UIColor * _Nullable borderColor);
UIView *AFGlassMakeView(AFGlassSpec spec, UIColor *tint, UIColor * _Nullable borderColor,
                        UIVisualEffectView * _Nullable __strong * _Nullable outBlur);
UIView *AFGlassMakeModalCard(CGFloat radius, CGFloat borderAlpha, CGFloat tintAlpha,
                             CGFloat shadowOffsetY);

NS_ASSUME_NONNULL_END
#endif /* TARGET_OS_IPHONE */

#endif /* AF_STREAM_GLASS_UI_H */
