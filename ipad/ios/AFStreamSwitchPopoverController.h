/**
 ******************************************************************************
 * @file    AFStreamSwitchPopoverController.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 直连 HUD 切设备弹层与屏幕排列浮层协同控制器接口。
 ******************************************************************************
 */

#ifndef AF_STREAM_SWITCH_POPOVER_CONTROLLER_H
#define AF_STREAM_SWITCH_POPOVER_CONTROLLER_H

#import <Foundation/Foundation.h>

#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#import "AFStreamViewController.h"

NS_ASSUME_NONNULL_BEGIN

@class AFStreamSwitchPopoverController;

@protocol AFStreamSwitchPopoverDelegate <NSObject>
- (AFStreamSessionConfig *)switchPopoverConfig:(AFStreamSwitchPopoverController *)controller;
- (BOOL)switchPopoverIsHostClosed:(AFStreamSwitchPopoverController *)controller;
- (void)switchPopoverWillPresentOverlay:(AFStreamSwitchPopoverController *)controller
                            fromHandoff:(BOOL)fromHandoff;
- (void)switchPopoverDidDismissOverlay:(AFStreamSwitchPopoverController *)controller
                              animated:(BOOL)animated;
- (void)switchPopoverBringBannerToFront:(AFStreamSwitchPopoverController *)controller;
- (void)switchPopover:(AFStreamSwitchPopoverController *)controller
           showBanner:(NSString *)text
          autoHideSec:(NSTimeInterval)sec;
- (void)switchPopoverRequestDisconnectSession:(AFStreamSwitchPopoverController *)controller;
- (nullable void (^)(AFStreamSwitchListBlock completion))switchPopoverFetchDevicesHandler:(AFStreamSwitchPopoverController *)controller;
- (nullable void (^)(NSString *targetMacId, AFStreamSwitchResultBlock completion))switchPopoverRequestSwitchHandler:(AFStreamSwitchPopoverController *)controller;
- (nullable void (^)(AFStreamDisplayResultBlock completion))switchPopoverFetchDisplaysHandler:(AFStreamSwitchPopoverController *)controller;
- (nullable void (^)(NSDictionary<NSString *, id> *payload, AFStreamDisplayResultBlock completion))switchPopoverApplyLayoutHandler:(AFStreamSwitchPopoverController *)controller;
@end

@interface AFStreamSwitchPopoverController : NSObject

@property (nonatomic, weak, nullable) id<AFStreamSwitchPopoverDelegate> delegate;
@property (nonatomic, assign, readonly) BOOL switchOverlayVisible;
@property (nonatomic, assign, readonly) BOOL switchingDevice;
@property (nonatomic, assign, readonly) BOOL arrangeOverlayVisible;
@property (nonatomic, assign, readonly) BOOL arrangeInFlight;

- (instancetype)initWithHostView:(UIView *)hostView;
- (void)handleSwitchDeviceButtonTapped;
- (void)presentArrangeOverlayFromSwitchHandoff:(BOOL)fromSwitch;
- (void)dismissSwitchOverlayAnimated:(BOOL)animated;
- (void)dismissArrangeOverlayAnimated:(BOOL)animated;
- (void)dismissAllAnimated:(BOOL)animated;
- (BOOL)ownsTouchView:(UIView *)view;

@end

NS_ASSUME_NONNULL_END
#endif /* TARGET_OS_IPHONE */

#endif /* AF_STREAM_SWITCH_POPOVER_CONTROLLER_H */
