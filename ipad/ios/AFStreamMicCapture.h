/**
 ******************************************************************************
 * @file    AFStreamMicCapture.h
 * @author  Afar_C
 * @version 1.2.0
 * @brief   iPad 端单 VoiceProcessingIO 全双工（采麦上行 + Bus 0 下行外放）与 RemoteIO 回退实现。
 ******************************************************************************
 */

#ifndef AF_STREAM_MIC_CAPTURE_H
#define AF_STREAM_MIC_CAPTURE_H

#import <Foundation/Foundation.h>

#if TARGET_OS_IPHONE

#import "AFStreamAudioEngine.h"
#import "AFStreamAudioSync.h"

NS_ASSUME_NONNULL_BEGIN

/**
 * @brief 单 VoiceProcessingIO 全双工音频单元（失败自动回退 RemoteIO 仅采麦）。
 *        VPIO 模式下同时驱动 Bus 1（20ms 采麦 + 80Hz HPF + 软限幅 + 64kbps Fullband Opus）
 *        与 Bus 0（48kHz 立体声优先/单声道降级下行外放，原生硬件 AEC 参考且消除 OtherAudio Ducking）；
 *        下行静音通过原子标志 0ms 切换，无需拆建 VPIO。
 */
@interface AFStreamMicCapture : NSObject

@property (nonatomic, assign, readonly) BOOL isRunning;
@property (nonatomic, assign, readonly) BOOL isUsingVoiceProcessing;
@property (nonatomic, assign, readonly) BOOL handlesDownlinkPlayback;
@property (nonatomic, assign, readonly) uint32_t bus0Channels;

- (instancetype)init;
- (BOOL)startWithOnOpus:(nullable AFStreamMicOpusBlock)onOpus
                  onPcm:(nullable AFStreamMicPcmBlock)onPcm
           downlinkSync:(nullable AFStreamAudioSync *)downlinkSync
        downlinkEnabled:(BOOL)downlinkEnabled;
- (void)setDownlinkPlaybackEnabled:(BOOL)enabled;
- (void)stopAndClearCallbacks:(BOOL)clearCallbacks;

@end

NS_ASSUME_NONNULL_END
#endif /* TARGET_OS_IPHONE */

#endif /* AF_STREAM_MIC_CAPTURE_H */
