/**
 ******************************************************************************
 * @file    AFArrangeOverlayView.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 直连全屏 HUD 居中深色液态毛玻璃排列轻浮层容器视图声明（iOS 专用）。
 ******************************************************************************
 */

#ifndef AF_ARRANGE_OVERLAY_VIEW_H
#define AF_ARRANGE_OVERLAY_VIEW_H

#import <Foundation/Foundation.h>

#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

@interface AFArrangeOverlayView : UIView

@property (nonatomic, copy, nullable) void (^onRequestApply)(NSDictionary<NSString *, id> *payload);
@property (nonatomic, copy, nullable) void (^onRequestMirror)(void);
@property (nonatomic, copy, nullable) void (^onRequestUnmirror)(void);
@property (nonatomic, copy, nullable) void (^onRequestClose)(void);
@property (nonatomic, copy, nullable) void (^onRequestRetry)(void);

- (instancetype)initWithChineseUI:(BOOL)useChineseUI;

- (void)setLoading:(BOOL)loading;
- (void)setApplying:(BOOL)applying;
- (void)showErrorMessage:(NSString *)message showRetry:(BOOL)showRetry;
- (void)applySnapshotDictionary:(NSDictionary<NSString *, id> *)snapshot;

@end

NS_ASSUME_NONNULL_END
#endif /* TARGET_OS_IPHONE */

#endif /* AF_ARRANGE_OVERLAY_VIEW_H */
