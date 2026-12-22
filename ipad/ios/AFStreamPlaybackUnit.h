/**
 ******************************************************************************
 * @file    AFStreamPlaybackUnit.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端独立下行 RemoteIO 播放音频单元封装（V2 从 AFStreamAudioEngine 抽离）。
 ******************************************************************************
 */

#ifndef AF_STREAM_PLAYBACK_UNIT_H
#define AF_STREAM_PLAYBACK_UNIT_H

#import <Foundation/Foundation.h>

#if TARGET_OS_IPHONE

#import <AudioToolbox/AudioToolbox.h>
#import "AFStreamAudioSync.h"

NS_ASSUME_NONNULL_BEGIN

/**
 * @brief 独立下行 48kHz 立体声 RemoteIO 播放单元（所有方法仅在音频生命周期串行队列调用）。
 */
@interface AFStreamPlaybackUnit : NSObject

@property (nonatomic, assign, readonly) BOOL isRunning;
@property (nonatomic, assign, readonly) BOOL hasUnit;

- (instancetype)initWithAudioSync:(AFStreamAudioSync *)audioSync;
- (OSStatus)startOnQueue;
- (void)stopOnlyOnQueue;
- (void)disposeOnQueue;
- (void)refreshOutputLatencyOnQueue;

@end

NS_ASSUME_NONNULL_END
#endif /* TARGET_OS_IPHONE */

#endif /* AF_STREAM_PLAYBACK_UNIT_H */
