/**
 ******************************************************************************
 * @file    AFStreamViewController.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端独立模态全屏直连串流容器视图控制器契约（S3-Pre 冻结）。
 ******************************************************************************
 */

#ifndef AF_STREAM_VIEW_CONTROLLER_H
#define AF_STREAM_VIEW_CONTROLLER_H

#import <Foundation/Foundation.h>

#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#import "AFStreamTypes.h"

NS_ASSUME_NONNULL_BEGIN

typedef void (^AFStreamSwitchListBlock)(NSArray<AFSwitchDeviceItem *> *items, BOOL isFinal);
typedef void (^AFStreamSwitchResultBlock)(BOOL ok, NSString *_Nullable errMsg);
typedef void (^AFStreamDisplayResultBlock)(NSDictionary<NSString *, id> *_Nullable data,
                                           NSString *_Nullable errCode,
                                           NSString *_Nullable errMsg);

/**
 * @brief 锁定横屏全屏模态串流容器，承载解码渲染、全输入并发与极简 Afar 胶囊 HUD。
 */
@interface AFStreamViewController : UIViewController

@property (nonatomic, strong, readonly) AFStreamSessionConfig *config;
@property (atomic, assign, readonly) BOOL closed;
@property (nonatomic, assign, readonly) BOOL minimizedToHome;
@property (nonatomic, copy, nullable) AFStreamDismissBlock onDismiss;
@property (nonatomic, copy, nullable) void (^onRequestSwitchProDraw)(void);
@property (nonatomic, copy, nullable) void (^onRequestStopSession)(void);
@property (nonatomic, copy, nullable) void (^onRequestMinimizeToHome)(void);
@property (nonatomic, copy, nullable) void (^onSetMicEnabled)(BOOL enabled);
@property (nonatomic, copy, nullable) void (^onFetchDisplays)(AFStreamDisplayResultBlock completion);
@property (nonatomic, copy, nullable) void (^onApplyLayout)(NSDictionary<NSString *, id> *payload,
                                                          AFStreamDisplayResultBlock completion);
@property (nonatomic, copy, nullable) void (^onFetchSwitchDevices)(AFStreamSwitchListBlock completion);
@property (nonatomic, copy, nullable) void (^onRequestSwitchDevice)(NSString *targetMacId,
                                                                  AFStreamSwitchResultBlock completion);
@property (nonatomic, copy, nullable) void (^onCancelSwitchDevice)(void);
@property (nonatomic, copy, nullable) void (^onSyncClipboardPng)(NSData *pngData,
                                                             AFStreamSwitchResultBlock completion);

- (instancetype)initWithConfig:(AFStreamSessionConfig *)config;
- (void)forceCloseWithReason:(AFStreamExitReason)reason message:(nullable NSString *)message;
- (void)teardownForReplacementWithReason:(AFStreamExitReason)reason;
- (void)terminateActiveStreamForAppExit;

@end

@interface AFStreamViewController (MinimizeLifecycle)

- (void)prepareForMinimizeToHome;
- (void)resumeFromHomePresentation;

@end

NS_ASSUME_NONNULL_END
#endif /* TARGET_OS_IPHONE */

#endif /* AF_STREAM_VIEW_CONTROLLER_H */
