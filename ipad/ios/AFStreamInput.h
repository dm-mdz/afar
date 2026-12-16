/**
 ******************************************************************************
 * @file    AFStreamInput.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端全输入并发采集（鼠/键/触屏/240Hz Pencil+预测笔迹/中文 IME）契约（S3-Pre 冻结）。
 ******************************************************************************
 */

#ifndef AF_STREAM_INPUT_H
#define AF_STREAM_INPUT_H

#import <Foundation/Foundation.h>

#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#import "AFStreamTypes.h"

NS_ASSUME_NONNULL_BEGIN

@class AFStreamInput;

@protocol AFStreamInputDelegate <NSObject>

- (void)streamInput:(AFStreamInput *)input hardwareKeyboardChanged:(BOOL)attached;
- (void)streamInput:(AFStreamInput *)input hardwareMouseChanged:(BOOL)attached;
@optional
- (void)streamInputDidRequestToggleHud:(AFStreamInput *)input;
- (void)streamInputDidRequestCloseOverlay:(AFStreamInput *)input;
- (void)streamInput:(AFStreamInput *)input didEmitBannerHint:(NSString *)message;
- (void)streamInput:(AFStreamInput *)input softKeyboardVisibilityChanged:(BOOL)visible;
- (void)streamInputDidToggleKeyboardPan:(AFStreamInput *)input;
- (void)streamInputDidUpdateInteractionAnchor:(AFStreamInput *)input;
- (void)streamInput:(AFStreamInput *)input didRequestPasteIpadImage:(UIImage *)image;

@end

/**
 * @brief 四路零切换并发输入管理器（GCMouse + GCKeyboard + Touch + Pencil + 隐藏 IME）。
 */
@interface AFStreamInput : NSObject

@property (nonatomic, weak, nullable) id<AFStreamInputDelegate> delegate;
@property (nonatomic, assign, readonly) BOOL hardwareKeyboardAttached;
@property (nonatomic, assign, readonly) BOOL hardwareMouseAttached;
@property (nonatomic, assign, readonly) BOOL softKeyboardActive;
@property (nonatomic, assign) BOOL suspendedForOverlay;
@property (nonatomic, assign) BOOL nativeTouchEnabled;
@property (nonatomic, assign) BOOL useChineseUI;
@property (nonatomic, assign) BOOL isMacHost;
@property (nonatomic, assign) CGRect videoRenderRect;
@property (nonatomic, assign, readonly) CGFloat lastInteractionNormY;
@property (nonatomic, assign, readonly) NSTimeInterval lastInteractionTimestamp;
@property (nonatomic, assign, readonly) BOOL hasInteractionAnchor;

- (instancetype)initWithSink:(id<AFStreamInputSink>)sink hostView:(UIView *)hostView;

- (void)start;
- (void)stopAndReleaseAll;
- (void)resetTransientState;
- (void)refreshAfterBecomeActive;

- (void)toggleSoftKeyboard;
- (void)dismissSoftKeyboard;
- (void)performShortcutAction:(AFStreamShortcutAction)action;
- (void)updateImePanButtonShifted:(BOOL)shifted;
- (void)refreshLocalizedUI;
- (BOOL)hasRecentInteractionWithin:(NSTimeInterval)maxAgeSec;
- (BOOL)isSelectionCapsuleView:(nullable UIView *)view;

- (void)handleTouchesBegan:(NSSet<UITouch *> *)touches withEvent:(nullable UIEvent *)event;
- (void)handleTouchesMoved:(NSSet<UITouch *> *)touches withEvent:(nullable UIEvent *)event;
- (void)handleTouchesEnded:(NSSet<UITouch *> *)touches withEvent:(nullable UIEvent *)event;
- (void)handleTouchesCancelled:(NSSet<UITouch *> *)touches withEvent:(nullable UIEvent *)event;
- (void)handleHoverRecognizer:(UIHoverGestureRecognizer *)recognizer;
- (void)handlePointerHoverRecognizer:(UIHoverGestureRecognizer *)recognizer;
- (void)handleTrackpadScrollRecognizer:(UIPanGestureRecognizer *)recognizer;
- (void)handleTrackpadPinchRecognizer:(UIPinchGestureRecognizer *)recognizer;

@end

NS_ASSUME_NONNULL_END
#endif /* TARGET_OS_IPHONE */

#endif /* AF_STREAM_INPUT_H */
