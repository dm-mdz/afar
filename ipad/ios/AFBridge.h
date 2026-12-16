/**
 ******************************************************************************
 * @file    AFBridge.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   WKScriptMessageHandlerWithReply 桥接层头文件（17 条冻结命令契约编排）。
 ******************************************************************************
 */

#ifndef AF_BRIDGE_H
#define AF_BRIDGE_H

#include "af_ipad_core.h"

#import <Foundation/Foundation.h>
#import <WebKit/WebKit.h>

#import "AFClient.h"
#import "AFDiscover.h"
#import "AFStore.h"
#import "AFStreamTypes.h"

NS_ASSUME_NONNULL_BEGIN

typedef void (^AFBiometricResultBlock)(BOOL allowed, NSString *_Nullable errCode, NSString *_Nullable errMsg);
typedef void (^AFBiometricProvider)(NSString *reason, AFBiometricResultBlock completion);
typedef CGSize (^AFScreenBoundsProvider)(void);
typedef NSInteger (^AFScreenMaxFpsProvider)(void);
typedef NSString *_Nonnull (^AFDeviceNameProvider)(void);
typedef uint64_t (^AFClockProvider)(void);
typedef void (^AFDisplayResultBlock)(NSDictionary<NSString *, id> *_Nullable data,
                                     NSString *_Nullable errCode,
                                     NSString *_Nullable errMsg);
typedef void (^AFDisplayFetchBlock)(AFDisplayResultBlock completion);
typedef void (^AFDisplayApplyBlock)(NSDictionary<NSString *, id> *payload,
                                    AFDisplayResultBlock completion);
typedef void (^AFSwitchDeviceListBlock)(NSArray<AFSwitchDeviceItem *> *items, BOOL isFinal);
typedef void (^AFSwitchDeviceFetchBlock)(AFSwitchDeviceListBlock completion);
typedef void (^AFSwitchDeviceResultBlock)(BOOL ok, NSString *_Nullable errMsg);
typedef void (^AFSwitchDeviceRequestBlock)(NSString *targetMacId,
                                           AFSwitchDeviceResultBlock completion);

/**
 * @brief 直连全屏 HUD 回调集合（含显示器排列兼容回调与 一键切设备回调）。
 */
@interface AFStreamDisplayCallbacks : NSObject

@property (nonatomic, copy, nullable) AFDisplayFetchBlock onFetchDisplays;
@property (nonatomic, copy, nullable) AFDisplayApplyBlock onApplyLayout;
@property (nonatomic, copy, nullable) AFSwitchDeviceFetchBlock onFetchSwitchDevices;
@property (nonatomic, copy, nullable) AFSwitchDeviceRequestBlock onRequestSwitchDevice;
@property (nonatomic, copy, nullable) void (^onCancelSwitchDevice)(void);
@property (nonatomic, copy, nullable) void (^onSetMicEnabled)(BOOL enabled);
@property (nonatomic, copy, nullable) void (^onSyncClipboardPng)(NSData *pngData,
                                                             AFSwitchDeviceResultBlock completion);

@end

typedef void (^AFStreamPresentProvider)(AFStreamSessionConfig *config,
                                        AFStreamDismissBlock onDismiss,
                                        void (^onSwitchProDraw)(void),
                                        void (^onStopSession)(void),
                                        AFStreamDisplayCallbacks *displayCallbacks);
typedef BOOL (^AFStreamResumeProvider)(NSString *macId);
typedef NSString *_Nullable (^AFStreamTeardownMinimizedProvider)(NSString *_Nullable macId, BOOL sendStop);
typedef void (^AFStreamEndedCallback)(NSString *macId,
                                      AFStreamExitReason reason,
                                      NSString *_Nullable message);

typedef af_unlock_err_et (^AFSshUnlockProvider)(NSString *host,
                                                uint16_t port,
                                                NSString *user,
                                                NSString *password,
                                                NSArray<NSString *> *pinnedKeys,
                                                af_unlock_stage_et *stageOut,
                                                NSString *_Nullable *_Nullable errMsgOut);

/**
 * @brief 17 条冻结命令的原生实现与 WKWebView 消息桥（实现 WKScriptMessageHandlerWithReply）。
 */
@interface AFBridge : NSObject <WKScriptMessageHandlerWithReply>

@property (nonatomic, strong, readonly) AFStore *store;
@property (nonatomic, strong, readonly) id<AFKeychainStore> keychain;
@property (nonatomic, strong, readonly) id<AFClientProtocol> client;
@property (nonatomic, strong, readonly) id<AFDiscoverProtocol> discover;

@property (nonatomic, copy, nullable) AFScreenBoundsProvider screenBoundsProvider;
@property (nonatomic, copy, nullable) AFScreenMaxFpsProvider screenMaxFpsProvider;
@property (nonatomic, copy, nullable) AFDeviceNameProvider deviceNameProvider;
@property (nonatomic, copy, nullable) AFBiometricProvider biometricProvider;
@property (nonatomic, copy, nullable) AFSshUnlockProvider sshUnlockProvider;
@property (nonatomic, copy, nullable) AFClockProvider clockProvider;
@property (nonatomic, copy, nullable) AFStreamPresentProvider streamPresentProvider;
@property (nonatomic, copy, nullable) AFStreamResumeProvider streamResumeProvider;
@property (nonatomic, copy, nullable) AFStreamTeardownMinimizedProvider streamTeardownMinimizedProvider;
@property (nonatomic, copy, nullable) AFStreamEndedCallback onDirectStreamEnded;
@property (nonatomic, copy, nullable) void (^reviewPromptProvider)(void (^markPrompted)(void));
@property (nonatomic, strong) AFReviewTracker *reviewTracker;
@property (nonatomic, strong) NSUserDefaults *sidecarDefaults;
@property (nonatomic, assign, readonly) BOOL isDirectStreamActive;
@property (nonatomic, assign) uint32_t discoverTimeoutMs;
@property (nonatomic, assign) uint32_t sshProbeTimeoutMs;
@property (nonatomic, assign) uint16_t sshPort;

- (instancetype)init;
- (instancetype)initWithStore:(AFStore *)store
                     keychain:(id<AFKeychainStore>)keychain
                       client:(id<AFClientProtocol>)client
                     discover:(id<AFDiscoverProtocol>)discover;

- (nullable NSArray<NSNumber *> *)currentScreenPixels;
- (NSInteger)currentScreenMaxFps;
- (void)recordAppLaunch;
- (void)cancelPendingDirectSwitch;
- (void)noteAppDidEnterBackground;
- (void)disconnectActiveSidecarOnForegroundReturn;

- (void)invokeCommand:(NSString *)cmd
                 args:(NSDictionary<NSString *, id> *)args
           completion:(void (^)(NSDictionary<NSString *, id> *reply))completion;

@end

@interface AFBridge (DirectNegotiation)

- (uint16_t)preferredDirectFps;
- (uint16_t)preferredDirectFpsForArgs:(nullable NSDictionary<NSString *, id> *)args;

@end

NS_ASSUME_NONNULL_END

#endif /* AF_BRIDGE_H */
