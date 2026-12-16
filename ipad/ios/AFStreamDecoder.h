/**
 ******************************************************************************
 * @file    AFStreamDecoder.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端 HEVC 硬解与 AVSampleBufferDisplayLayer 渲染契约（S3-Pre 冻结）。
 ******************************************************************************
 */

#ifndef AF_STREAM_DECODER_H
#define AF_STREAM_DECODER_H

#import <Foundation/Foundation.h>

#if TARGET_OS_IPHONE
#import <AVFoundation/AVFoundation.h>
#import <CoreGraphics/CoreGraphics.h>

NS_ASSUME_NONNULL_BEGIN

@class AFStreamDecoder;

@protocol AFStreamDecoderDelegate <NSObject>

- (void)streamDecoderNeedsIdr:(AFStreamDecoder *)decoder reason:(NSString *)reason;
- (void)streamDecoder:(AFStreamDecoder *)decoder didUpdateVideoSize:(CGSize)videoSize;
- (void)streamDecoderNeedsFallback420:(AFStreamDecoder *)decoder;

@end

/**
 * @brief HEVC (4:2:0 / 4:4:4) 硬件解码与低延迟展示层封装。
 */
@interface AFStreamDecoder : NSObject

@property (nonatomic, weak, nullable) id<AFStreamDecoderDelegate> delegate;
@property (atomic, copy, nullable) void (^onVideoAnchor)(uint64_t hostCapUs, uint64_t localUs);
@property (nonatomic, strong, readonly) AVSampleBufferDisplayLayer *displayLayer;
@property (nonatomic, assign, readonly) CGSize videoSize;
@property (nonatomic, assign, readonly) BOOL expectingChroma444;

+ (BOOL)supportsHardwareHevc444;

- (instancetype)initWithChroma444:(BOOL)chroma444;

- (void)enqueueFrameData:(NSData *)payload
                   flags:(uint32_t)flags
                frameSeq:(uint32_t)frameSeq
               captureUs:(uint64_t)captureUs;

- (void)flushAndReset;
- (void)invalidate;

@end

NS_ASSUME_NONNULL_END
#endif /* TARGET_OS_IPHONE */

#endif /* AF_STREAM_DECODER_H */
