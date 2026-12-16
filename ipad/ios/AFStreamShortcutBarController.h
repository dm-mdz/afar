/**
 ******************************************************************************
 * @file    AFStreamShortcutBarController.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 直连悬浮快捷胶囊与平板截图粘贴控制器接口。
 ******************************************************************************
 */

#ifndef AF_STREAM_SHORTCUT_BAR_CONTROLLER_H
#define AF_STREAM_SHORTCUT_BAR_CONTROLLER_H

#import <Foundation/Foundation.h>

#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#import "AFStreamViewController.h"

NS_ASSUME_NONNULL_BEGIN

@class AFStreamShortcutBarController;

@protocol AFStreamShortcutBarDelegate <NSObject>
- (BOOL)shortcutBarUseChineseUI:(AFStreamShortcutBarController *)controller;
- (BOOL)shortcutBarIsHostInactive:(AFStreamShortcutBarController *)controller;
- (BOOL)shortcutBarIsAnyOverlayVisible:(AFStreamShortcutBarController *)controller;
- (BOOL)shortcutBarIsHudHidden:(AFStreamShortcutBarController *)controller;
- (BOOL)shortcutBarIsSecureInputActive:(AFStreamShortcutBarController *)controller;
- (void)shortcutBarDidChangeUserVisible:(AFStreamShortcutBarController *)controller;
- (void)shortcutBar:(AFStreamShortcutBarController *)controller didTriggerAction:(AFStreamShortcutAction)action;
- (void)shortcutBar:(AFStreamShortcutBarController *)controller showBanner:(NSString *)text autoHideSec:(NSTimeInterval)sec;
- (nullable void (^)(NSData *pngData, AFStreamSwitchResultBlock completion))shortcutBarClipboardPngSyncHandler:(AFStreamShortcutBarController *)controller;
@end

@interface AFStreamShortcutBarController : NSObject

@property (nonatomic, weak, nullable) id<AFStreamShortcutBarDelegate> delegate;
@property (nonatomic, assign, readonly) BOOL userVisible;
@property (nonatomic, assign) BOOL softKeyboardVisible;

- (instancetype)initWithHostView:(UIView *)hostView videoHostView:(UIView *)videoHostView;
- (void)setupInHostView;
- (void)toggleUserVisible;
- (void)updateVisibilityAnimated:(BOOL)animated;
- (void)clampPositionIfNeeded;
- (void)hideForLifecycle;
- (void)refreshLocalizedUI;
- (void)handlePasteIpadImage:(UIImage *)image;
- (BOOL)isBarVisible;
- (CGRect)barFrame;
- (BOOL)ownsTouchView:(UIView *)view;

@end

NS_ASSUME_NONNULL_END
#endif /* TARGET_OS_IPHONE */

#endif /* AF_STREAM_SHORTCUT_BAR_CONTROLLER_H */
