/**
 ******************************************************************************
 * @file    AFStreamAudioEngine.h
 * @author  Afar_C
 * @version 2.0.0
 * @brief   iPad 端异步串行生命周期音频引擎：按需 RemoteIO 原声 / VPIO 防啸叫与降噪协调（V2）。
 ******************************************************************************
 */

#ifndef AF_STREAM_AUDIO_ENGINE_H
#define AF_STREAM_AUDIO_ENGINE_H

#import <Foundation/Foundation.h>

#if TARGET_OS_IPHONE

#import "AFStreamAudioSync.h"
#import "AFStreamMicPolicy.h"

NS_ASSUME_NONNULL_BEGIN

typedef void (^AFStreamMicPcmBlock)(const int16_t *pcmSamples,
                                    uint32_t frameCount,
                                    uint64_t captureUs);

typedef void (^AFStreamMicOpusBlock)(NSData *opusPacket,
                                     uint16_t sampleCount,
                                     uint8_t channels,
                                     uint64_t captureUs,
                                     uint8_t flags);

typedef NS_ENUM(NSInteger, AFStreamAudioMicResult) {
  AFStreamAudioMicResultDisabled = 0,
  AFStreamAudioMicResultActive = 1,
  AFStreamAudioMicResultPermissionUndetermined = 2,
  AFStreamAudioMicResultPermissionDenied = 3,
  AFStreamAudioMicResultStartFailed = 4,
};

typedef void (^AFStreamAudioApplyCompletion)(BOOL playbackActive,
                                             AFStreamAudioMicResult micResult);

/**
 * @brief 异步串行音频引擎：仅外放走独立 AFStreamPlaybackUnit (RemoteIO)；开麦按 5 态策略
 *        (AFStreamMicPolicy) 按需拉起 RemoteIO（默认原声透传）或 VoiceProcessingIO
 *        （外放防啸叫 / 可选语音降噪，统一 EnableAGC=0）。
 */
@interface AFStreamAudioEngine : NSObject

@property (nonatomic, assign, readonly) BOOL isPlaying;
@property (nonatomic, assign, readonly) BOOL isMicUplinkActive;
@property (nonatomic, assign, readonly) AFStreamMicCaptureMode effectiveMicCaptureMode;
@property (nonatomic, assign, readonly) BOOL effectiveRouteIsBuiltInAcoustic;
@property (nonatomic, assign) BOOL preferHighQualityBluetooth;
@property (atomic, copy, nullable) void (^onEffectiveMicModeChanged)(AFStreamMicCaptureMode mode);

- (instancetype)initWithAudioSync:(AFStreamAudioSync *)audioSync;

- (void)applyPlaybackEnabled:(BOOL)playbackEnabled
            micUplinkEnabled:(BOOL)micEnabled
                 micUserMode:(AFStreamMicUserMode)micUserMode
                      onOpus:(nullable AFStreamMicOpusBlock)onOpus
                  completion:(nullable AFStreamAudioApplyCompletion)completion;

- (void)pauseAll;
- (void)stopPlayback;

@end

NS_ASSUME_NONNULL_END
#endif /* TARGET_OS_IPHONE */

#endif /* AF_STREAM_AUDIO_ENGINE_H */
