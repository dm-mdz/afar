/**
 ******************************************************************************
 * @file    AFStreamKeyboardAvoidance.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 直连全屏软键盘通知监听与上中下分区平移避让引擎。
 ******************************************************************************
 */

#ifndef AF_STREAM_KEYBOARD_AVOIDANCE_H
#define AF_STREAM_KEYBOARD_AVOIDANCE_H

#import <Foundation/Foundation.h>

#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#import "AFStreamInput.h"

NS_ASSUME_NONNULL_BEGIN

@interface AFStreamKeyboardAvoidance : NSObject

@property (nonatomic, assign, readonly) CGFloat currentShiftY;
@property (nonatomic, assign, readonly) BOOL keyboardVisible;
@property (nonatomic, copy, nullable) BOOL (^canAvoidPredicate)(void);

- (instancetype)initWithHostView:(UIView *)hostView
                   videoHostView:(UIView *)videoHostView
                           input:(AFStreamInput *)input;
- (void)startObserving;
- (void)stopObserving;
- (void)syncVideoHostFrame;
- (void)applyAnimated:(BOOL)animated duration:(NSTimeInterval)duration curve:(UIViewAnimationCurve)curve;
- (void)handleInteractionAnchorUpdated;
- (void)resetAnimated:(BOOL)animated;
- (void)toggleManualPan;

@end

NS_ASSUME_NONNULL_END
#endif /* TARGET_OS_IPHONE */

#endif /* AF_STREAM_KEYBOARD_AVOIDANCE_H */
