/**
 ******************************************************************************
 * @file    AFStreamAudioEngine.h
 * @author  Afar_C
 * @version 1.4.0
 * @brief   iPad 端异步串行生命周期音频引擎：纯外放 RemoteIO / 开麦单 VoiceProcessingIO 全双工。
 ******************************************************************************
 */

#ifndef AF_STREAM_AUDIO_ENGINE_H
#define AF_STREAM_AUDIO_ENGINE_H

#import <Foundation/Foundation.h>

#if TARGET_OS_IPHONE

#import "AFStreamAudioSync.h"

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
 * @brief 双态异步音频引擎：仅外放时走 AVAudioSessionCategoryPlayback + 独立 RemoteIO 48kHz 立体声；
 *        开麦时切换为单 VoiceProcessingIO 全双工（Bus 0 下行外放 + Bus 1 采麦上行，彻底消除
 *        OtherAudio Ducking 并启用硬件 AEC；仅当 VPIO 失败回退 RemoteIO 采麦时才启用独立 RemoteIO 下行）。
 *        所有生命周期操作全部串行执行于 com.afar.stream.audio.lifecycle 队列，绝不阻塞 UI 主线程。
 */
@interface AFStreamAudioEngine : NSObject

@property (nonatomic, assign, readonly) BOOL isPlaying;
@property (nonatomic, assign, readonly) BOOL isMicUplinkActive;
@property (nonatomic, assign) BOOL preferHighQualityBluetooth;

- (instancetype)initWithAudioSync:(AFStreamAudioSync *)audioSync;

- (void)applyPlaybackEnabled:(BOOL)playbackEnabled
            micUplinkEnabled:(BOOL)micEnabled
                      onOpus:(nullable AFStreamMicOpusBlock)onOpus
                  completion:(nullable AFStreamAudioApplyCompletion)completion;

- (void)pauseAll;
- (void)stopPlayback;

@end

NS_ASSUME_NONNULL_END
#endif /* TARGET_OS_IPHONE */

#endif /* AF_STREAM_AUDIO_ENGINE_H */
