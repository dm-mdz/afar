/**
 ******************************************************************************
 * @file    AFStreamHudController.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 直连液态毛玻璃胶囊 HUD、展开栏、电量、声音/麦弹层与提示横幅控制器。
 ******************************************************************************
 */

#ifndef AF_STREAM_HUD_CONTROLLER_H
#define AF_STREAM_HUD_CONTROLLER_H

#import <Foundation/Foundation.h>

#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#import "AFStreamMicPolicy.h"
#import "AFStreamTypes.h"

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, AFHudVisualState) {
  AFHudStateCollapsed = 0,
  AFHudStateExpanded = 1,
  AFHudStateHidden = 2,
};

@class AFStreamHudController;

@protocol AFStreamHudControllerDelegate <NSObject>
- (AFStreamSessionConfig *)hudControllerConfig:(AFStreamHudController *)controller;
- (BOOL)hudControllerIsHostClosed:(AFStreamHudController *)controller;
- (BOOL)hudControllerIsAnyOverlayVisible:(AFStreamHudController *)controller;
- (BOOL)hudControllerIsSwitchingDevice:(AFStreamHudController *)controller;
- (BOOL)hudControllerIsHardwareKeyboardAttached:(AFStreamHudController *)controller;
- (BOOL)hudControllerIsShortcutBarUserVisible:(AFStreamHudController *)controller;
- (BOOL)hudControllerUserWantsAudioDown:(AFStreamHudController *)controller;
- (BOOL)hudControllerUserWantsAudioUp:(AFStreamHudController *)controller;
- (AFStreamMicUserMode)hudControllerMicUserMode:(AFStreamHudController *)controller;
- (AFStreamMicCaptureMode)hudControllerEffectiveMicCaptureMode:(AFStreamHudController *)controller;
- (BOOL)hudControllerEffectiveRouteIsBuiltInAcoustic:(AFStreamHudController *)controller;
- (void)hudController:(AFStreamHudController *)controller
    didChangeHudState:(AFHudVisualState)newState
             animated:(BOOL)animated;
- (void)hudControllerDidTapSwitchDevice:(AFStreamHudController *)controller;
- (void)hudControllerDidTapSoftKeyboard:(AFStreamHudController *)controller;
- (void)hudControllerDidTapShortcuts:(AFStreamHudController *)controller;
- (void)hudControllerDidTapProDraw:(AFStreamHudController *)controller;
- (void)hudControllerDidTapExit:(AFStreamHudController *)controller;
- (void)hudController:(AFStreamHudController *)controller setAudioDownEnabled:(BOOL)enabled;
- (void)hudController:(AFStreamHudController *)controller setMicUplinkEnabled:(BOOL)enabled;
- (void)hudController:(AFStreamHudController *)controller setMicUserMode:(AFStreamMicUserMode)mode;
- (void)hudControllerWillPresentAudioOverlay:(AFStreamHudController *)controller;
- (void)hudControllerDidDismissAudioOverlay:(AFStreamHudController *)controller animated:(BOOL)animated;
@end

@interface AFStreamHudController : NSObject

@property (nonatomic, weak, nullable) id<AFStreamHudControllerDelegate> delegate;
@property (nonatomic, assign, readonly) AFHudVisualState hudState;
@property (nonatomic, assign, readonly) BOOL audioOverlayVisible;
@property (nonatomic, assign, readonly) BOOL secureInputActive;

- (instancetype)initWithHostView:(UIView *)hostView;
- (void)setupInHostView;
- (void)clampPillPositionIfNeeded;
- (void)updateButtonVisibility;
- (void)updateAudioButtonAppearance;
- (void)updateShortcutButtonAppearance;
- (void)applyHudState:(AFHudVisualState)newState animated:(BOOL)animated;
- (void)handleLocalHudShortcutToggle;
- (void)cancelAutoCollapseTimer;
- (void)setProDrawButtonEnabled:(BOOL)enabled;

- (void)showBannerText:(NSString *)text autoHideSec:(NSTimeInterval)sec;
- (void)updateSecureInputBannerActive:(BOOL)active isMacHost:(BOOL)isMacHost;
- (void)bringBannerToFront;

- (void)presentAudioOverlay;
- (void)dismissAudioOverlayAnimated:(BOOL)animated;
- (void)syncAudioOverlaySwitches;

- (void)startBatteryMonitoring;
- (void)stopBatteryMonitoring;
- (void)updateBatteryIndicator;
- (void)refreshLocalizedUI;
- (void)invalidateTimers;

- (BOOL)isPillVisible;
- (CGRect)pillFrame;
- (BOOL)isHudContainerVisible;
- (CGRect)hudContainerFrame;
- (BOOL)ownsTouchView:(UIView *)view;

@end

NS_ASSUME_NONNULL_END
#endif /* TARGET_OS_IPHONE */

#endif /* AF_STREAM_HUD_CONTROLLER_H */
