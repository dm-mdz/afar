/**
 ******************************************************************************
 * @file    AFStreamAudioCoordinator.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 直连音频下行播放、麦克风上行与同步生命周期协调器接口。
 ******************************************************************************
 */

#ifndef AF_STREAM_AUDIO_COORDINATOR_H
#define AF_STREAM_AUDIO_COORDINATOR_H

#import <Foundation/Foundation.h>

#if TARGET_OS_IPHONE
#import "AFStreamDecoder.h"
#import "AFStreamMicPolicy.h"
#import "AFStreamTypes.h"

NS_ASSUME_NONNULL_BEGIN

@interface AFStreamAudioCoordinator : NSObject

@property (nonatomic, assign, readonly) BOOL userWantsAudioDown;
@property (nonatomic, assign, readonly) BOOL userWantsAudioUp;
@property (nonatomic, assign, readonly) BOOL audioDownActive;
@property (nonatomic, assign, readonly) AFStreamMicUserMode micUserMode;
@property (nonatomic, assign, readonly) AFStreamMicCaptureMode effectiveMicCaptureMode;
@property (nonatomic, assign, readonly) BOOL effectiveRouteIsBuiltInAcoustic;

@property (nonatomic, copy, nullable) BOOL (^isHostClosedPredicate)(void);
@property (nonatomic, copy, nullable) BOOL (^canAudioBeActivePredicate)(void);
@property (nonatomic, copy, nullable) void (^onAudioStateChanged)(void);
@property (nonatomic, copy, nullable) void (^onShowBanner)(NSString *text, NSTimeInterval autoHideSec);
@property (nonatomic, copy, nullable) void (^onSetMicEnabled)(BOOL enabled);

- (instancetype)initWithConfig:(AFStreamSessionConfig *)config decoder:(AFStreamDecoder *)decoder;
- (void)startIfAvailable;
- (void)pauseForInactive;
- (void)resumeForForeground;
- (void)stopAndReset;
- (void)applyComputerAudioDownEnabled:(BOOL)enabled;
- (void)applyMicUplinkUserEnabled:(BOOL)enabled;
- (void)applyMicUserMode:(AFStreamMicUserMode)mode;

@end

NS_ASSUME_NONNULL_END
#endif /* TARGET_OS_IPHONE */

#endif /* AF_STREAM_AUDIO_COORDINATOR_H */
