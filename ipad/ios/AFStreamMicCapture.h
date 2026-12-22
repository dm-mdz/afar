/**
 ******************************************************************************
 * @file    AFStreamMicCapture.h
 * @author  Afar_C
 * @version 2.0.0
 * @brief   iPad 端按需双单元（RemoteIO 原声透传 / VoiceProcessingIO EnableAGC=0 防啸叫与降噪）采麦接口（V2）。
 ******************************************************************************
 */

#ifndef AF_STREAM_MIC_CAPTURE_H
#define AF_STREAM_MIC_CAPTURE_H

#import <Foundation/Foundation.h>

#if TARGET_OS_IPHONE

#import "AFStreamAudioEngine.h"
#import "AFStreamAudioSync.h"
#import "AFStreamMicPolicy.h"

NS_ASSUME_NONNULL_BEGIN

/**
 * @brief 按需双单元采集器：
 *        - RawInputOnly / RawFullDuplex：实例化 RemoteIO（零 NS/AGC/AEC，零软件 DSP）；
 *        - VpioSpeakerAec / VpioVoiceDenoise：实例化 VoiceProcessingIO（Bypass=0, EnableAGC=0）；
 *        - 上行统一 Opus AUDIO/64kbps/OPUS_AUTO/FULLBAND/COMPLEXITY=8/DTX=0/FEC=0/LOSS=0 纯 CELT；
 *        - 严格区分 requestedMode（引擎请求态）与 captureMode（实际跑通态），杜绝降级重入死循环。
 */
@interface AFStreamMicCapture : NSObject

@property (nonatomic, assign, readonly) BOOL isRunning;
@property (nonatomic, assign, readonly) AFStreamMicCaptureMode requestedMode;
@property (nonatomic, assign, readonly) AFStreamMicCaptureMode captureMode;
@property (nonatomic, assign, readonly) BOOL isUsingVoiceProcessing;
@property (nonatomic, assign, readonly) BOOL handlesDownlinkPlayback;
@property (nonatomic, assign, readonly) uint32_t bus0Channels;

- (instancetype)init;
- (BOOL)startWithMode:(AFStreamMicCaptureMode)mode
               onOpus:(nullable AFStreamMicOpusBlock)onOpus
                onPcm:(nullable AFStreamMicPcmBlock)onPcm
         downlinkSync:(nullable AFStreamAudioSync *)downlinkSync
      downlinkEnabled:(BOOL)downlinkEnabled;
- (void)setDownlinkPlaybackEnabled:(BOOL)enabled;
- (void)stopAndClearCallbacks:(BOOL)clearCallbacks;

@end

NS_ASSUME_NONNULL_END
#endif /* TARGET_OS_IPHONE */

#endif /* AF_STREAM_MIC_CAPTURE_H */
