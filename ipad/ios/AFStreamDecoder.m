/**
 ******************************************************************************
 * @file    AFStreamDecoder.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端 HEVC (4:2:0 / 4:4:4) 硬件解码与低延迟 AVSampleBufferDisplayLayer 封装。
 ******************************************************************************
 */

#import "AFStreamDecoder.h"

#if TARGET_OS_IPHONE

#include "af_direct_proto.h"

#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <QuartzCore/QuartzCore.h>
#import <VideoToolbox/VideoToolbox.h>

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>

static const uint64_t kAFStallTimeoutNs = 1000000000ULL;
static const uint64_t kAFStallPollIntervalNs = 250000000ULL;
static const uint64_t kAFIdrThrottleNs = 350000000ULL;
static const uint64_t kAFStallIdrThrottleNs = 1000000000ULL;
static const uint64_t kAFFirstFrameMinFrames = 15ULL;
static const uint64_t kAFFirstFrameMinWindowNs = 500000000ULL;
static const uint64_t kAFWarnThrottleNs = 3000000000ULL;

static uint64_t AFDecoderNowNs(void) {
  return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

static BOOL AFDeviceSupportsHevc444Machine(void) {
  char machine[64];
  size_t len = sizeof(machine);
  memset(machine, 0, sizeof(machine));
  if (sysctlbyname("hw.machine", machine, &len, NULL, 0) != 0) {
    return YES;
  }
  if (strncmp(machine, "iPad", 4) != 0) {
    return YES;
  }
  char *endPtr = NULL;
  long major = strtol(machine + 4, &endPtr, 10);
  if (endPtr == machine + 4) {
    return YES;
  }
  /* iPad13,* (A14 / M1) and newer include hardware HEVC 4:4:4 decode. */
  return (major >= 13L) ? YES : NO;
}

@interface AFStreamDecoder () {
  _Atomic BOOL _invalidatedFlag;
  CMVideoFormatDescriptionRef _formatDesc;
  dispatch_queue_t _decodeQueue;
  dispatch_source_t _stallTimer;
  BOOL _hasStarted;
  BOOL _hasKeyframe;
  BOOL _hasRenderedFirstFrame;
  BOOL _streamChroma444;
  BOOL _fallback420Sent;
  uint32_t _lastFrameSeq;
  uint64_t _enqueuedCount;
  uint64_t _firstKeyframeEnqueueNs;
  uint64_t _lastFrameNs;
  uint64_t _lastIdrReqNs;
  uint64_t _diagRxFrames;
  uint64_t _diagKeyframes;
  uint64_t _diagConfigCount;
  uint64_t _diagDropFrames;
  uint64_t _diagStallCount;
  uint64_t _diagDecodeFailCount;
  uint64_t _diagIdrReqCount;
  uint64_t _diagLastWarnNs;
  BOOL _diagLoggedFirstSize;
  id _rendererFailObs;
  id _layerFailObs;
  id _flushNeedObs;
}

@property (nonatomic, strong, readwrite) AVSampleBufferDisplayLayer *displayLayer;
@property (nonatomic, assign, readwrite) CGSize videoSize;
@property (nonatomic, assign, readwrite) BOOL expectingChroma444;

@end

@implementation AFStreamDecoder

+ (BOOL)supportsHardwareHevc444 {
  static dispatch_once_t onceToken;
  static BOOL supported = NO;
  dispatch_once(&onceToken, ^{
    if (!VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC)) {
      supported = NO;
      return;
    }
    supported = AFDeviceSupportsHevc444Machine();
  });
  return supported;
}

- (instancetype)initWithChroma444:(BOOL)chroma444 {
  self = [super init];
  if (self != nil) {
    atomic_init(&_invalidatedFlag, NO);
    _expectingChroma444 = chroma444;
    _streamChroma444 = chroma444;
    _videoSize = CGSizeZero;
    _displayLayer = [[AVSampleBufferDisplayLayer alloc] init];
    _displayLayer.videoGravity = AVLayerVideoGravityResizeAspect;
    _displayLayer.opaque = YES;

    dispatch_queue_attr_t attr = dispatch_queue_attr_make_with_qos_class(
        DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
    _decodeQueue = dispatch_queue_create("com.afar.stream.decoder", attr);

    [self registerNotifications];
    [self startStallTimer];
  }
  return self;
}

- (void)dealloc {
  atomic_store(&_invalidatedFlag, YES);
  [self removeNotifications];
  if (_stallTimer != nil) {
    dispatch_source_cancel(_stallTimer);
    _stallTimer = nil;
  }
  if (_formatDesc != NULL) {
    CFRelease(_formatDesc);
    _formatDesc = NULL;
  }
}

#pragma mark - Public API

- (void)enqueueFrameData:(NSData *)payload
                   flags:(uint32_t)flags
                frameSeq:(uint32_t)frameSeq
               captureUs:(uint64_t)captureUs {
  if (payload == nil || atomic_load(&_invalidatedFlag)) {
    return;
  }
  NSData *safePayload = [payload isKindOfClass:[NSMutableData class]]
                            ? (NSData *)[payload copy]
                            : payload;
  __weak __typeof__(self) weakSelf = self;
  dispatch_async(_decodeQueue, ^{
    AFStreamDecoder *strongSelf = weakSelf;
    if (strongSelf == nil || atomic_load(&strongSelf->_invalidatedFlag)) {
      return;
    }
    [strongSelf processFrameOnQueue:safePayload
                              flags:flags
                           frameSeq:frameSeq
                          captureUs:captureUs];
  });
}

- (void)flushAndReset {
  if (atomic_load(&_invalidatedFlag)) {
    return;
  }
  __weak __typeof__(self) weakSelf = self;
  dispatch_async(_decodeQueue, ^{
    AFStreamDecoder *strongSelf = weakSelf;
    if (strongSelf == nil || atomic_load(&strongSelf->_invalidatedFlag)) {
      return;
    }
    [strongSelf.displayLayer.sampleBufferRenderer flush];
    strongSelf->_hasKeyframe = NO;
    strongSelf->_lastFrameSeq = 0u;
    strongSelf->_enqueuedCount = 0ULL;
    strongSelf->_firstKeyframeEnqueueNs = 0ULL;
    strongSelf->_lastFrameNs = AFDecoderNowNs();
  });
}

- (void)invalidate {
  if (atomic_exchange(&_invalidatedFlag, YES)) {
    return;
  }
  [self removeNotifications];
  AVSampleBufferDisplayLayer *layer = _displayLayer;
  dispatch_async(_decodeQueue, ^{
    NSLog(@"[AFDecoder] stop size=%.0fx%.0f chroma444=%d fallback420=%d "
          @"frames=%llu key=%llu cfg=%llu drop=%llu stall=%llu fail=%llu idr=%llu",
          self->_videoSize.width, self->_videoSize.height,
          self->_streamChroma444 ? 1 : 0, self->_fallback420Sent ? 1 : 0,
          (unsigned long long)self->_diagRxFrames,
          (unsigned long long)self->_diagKeyframes,
          (unsigned long long)self->_diagConfigCount,
          (unsigned long long)self->_diagDropFrames,
          (unsigned long long)self->_diagStallCount,
          (unsigned long long)self->_diagDecodeFailCount,
          (unsigned long long)self->_diagIdrReqCount);
    if (self->_stallTimer != nil) {
      dispatch_source_cancel(self->_stallTimer);
      self->_stallTimer = nil;
    }
    if (self->_formatDesc != NULL) {
      CFRelease(self->_formatDesc);
      self->_formatDesc = NULL;
    }
    self->_hasKeyframe = NO;
    self->_hasStarted = NO;
    self->_enqueuedCount = 0ULL;
    self->_firstKeyframeEnqueueNs = 0ULL;
    [layer.sampleBufferRenderer flushWithRemovalOfDisplayedImage:YES completionHandler:nil];
  });
}

#pragma mark - Notifications & Stall Watchdog

- (void)registerNotifications {
  NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
  AVSampleBufferVideoRenderer *renderer = _displayLayer.sampleBufferRenderer;
  __weak __typeof__(self) weakSelf = self;

  _rendererFailObs = [nc addObserverForName:AVSampleBufferVideoRendererDidFailToDecodeNotification
                                     object:renderer
                                      queue:nil
                                 usingBlock:^(NSNotification *note) {
    (void)note;
    [weakSelf scheduleFailureHandlingWithReason:@"decode_failed"];
  }];

  _layerFailObs = [nc addObserverForName:AVSampleBufferDisplayLayerFailedToDecodeNotification
                                  object:_displayLayer
                                   queue:nil
                              usingBlock:^(NSNotification *note) {
    (void)note;
    [weakSelf scheduleFailureHandlingWithReason:@"layer_decode_failed"];
  }];

  _flushNeedObs = [nc addObserverForName:AVSampleBufferVideoRendererRequiresFlushToResumeDecodingDidChangeNotification
                                  object:renderer
                                   queue:nil
                              usingBlock:^(NSNotification *note) {
    (void)note;
    [weakSelf scheduleFlushResumeOnQueue];
  }];
}

- (void)removeNotifications {
  NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
  if (_rendererFailObs != nil) {
    [nc removeObserver:_rendererFailObs];
    _rendererFailObs = nil;
  }
  if (_layerFailObs != nil) {
    [nc removeObserver:_layerFailObs];
    _layerFailObs = nil;
  }
  if (_flushNeedObs != nil) {
    [nc removeObserver:_flushNeedObs];
    _flushNeedObs = nil;
  }
}

- (void)startStallTimer {
  _stallTimer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0u, 0u, _decodeQueue);
  dispatch_source_set_timer(_stallTimer,
                            dispatch_time(DISPATCH_TIME_NOW, (int64_t)kAFStallPollIntervalNs),
                            kAFStallPollIntervalNs,
                            50000000ULL);
  __weak __typeof__(self) weakSelf = self;
  dispatch_source_set_event_handler(_stallTimer, ^{
    AFStreamDecoder *strongSelf = weakSelf;
    if (strongSelf == nil || atomic_load(&strongSelf->_invalidatedFlag)) {
      return;
    }
    [strongSelf checkStallOnQueue];
  });
  dispatch_resume(_stallTimer);
}

- (void)checkStallOnQueue {
  if (!_hasStarted || _hasKeyframe || _lastFrameNs == 0ULL) {
    return;
  }
  uint64_t now = AFDecoderNowNs();
  if (now > _lastFrameNs && (now - _lastFrameNs) >= kAFStallTimeoutNs) {
    _diagStallCount += 1ULL;
    [self logThrottledWarnOnQueue:@"stall" detail:@"awaiting_keyframe"];
    [self requestIdrThrottledOnQueue:@"stall_timeout" minIntervalNs:kAFStallIdrThrottleNs];
  }
}

- (void)scheduleFailureHandlingWithReason:(NSString *)reason {
  if (atomic_load(&_invalidatedFlag)) {
    return;
  }
  __weak __typeof__(self) weakSelf = self;
  dispatch_async(_decodeQueue, ^{
    AFStreamDecoder *strongSelf = weakSelf;
    if (strongSelf == nil || atomic_load(&strongSelf->_invalidatedFlag)) {
      return;
    }
    [strongSelf handleDecodeFailureOnQueueWithReason:reason];
  });
}

- (void)scheduleFlushResumeOnQueue {
  if (atomic_load(&_invalidatedFlag)) {
    return;
  }
  __weak __typeof__(self) weakSelf = self;
  dispatch_async(_decodeQueue, ^{
    AFStreamDecoder *strongSelf = weakSelf;
    if (strongSelf == nil || atomic_load(&strongSelf->_invalidatedFlag)) {
      return;
    }
    AVSampleBufferVideoRenderer *renderer = strongSelf.displayLayer.sampleBufferRenderer;
    if (renderer.requiresFlushToResumeDecoding) {
      [renderer flush];
      strongSelf->_hasKeyframe = NO;
      [strongSelf requestIdrThrottledOnQueue:@"requires_flush" minIntervalNs:kAFIdrThrottleNs];
    }
  });
}

#pragma mark - Decode Pipeline (Serial Queue)

- (void)processFrameOnQueue:(NSData *)payload
                      flags:(uint32_t)flags
                   frameSeq:(uint32_t)frameSeq
                  captureUs:(uint64_t)captureUs {
  if (_fallback420Sent) {
    return;
  }
  _hasStarted = YES;
  _lastFrameNs = AFDecoderNowNs();

  if ((flags & AF_VFLAG_CHROMA_444) != 0u) {
    _streamChroma444 = YES;
  }
  if ((_expectingChroma444 || _streamChroma444) && !_hasRenderedFirstFrame &&
      ![AFStreamDecoder supportsHardwareHevc444]) {
    [self triggerFallback420OnQueue];
    return;
  }
  if ((flags & AF_VFLAG_CONFIG) != 0u) {
    [self handleConfigPayloadOnQueue:payload flags:flags];
    return;
  }
  [self handleVideoPayloadOnQueue:payload flags:flags frameSeq:frameSeq captureUs:captureUs];
}

- (void)handleConfigPayloadOnQueue:(NSData *)payload flags:(uint32_t)flags {
  af_dp_vid_config_t cfg;
  memset(&cfg, 0, sizeof(cfg));
  int rc = af_dp_vid_config_decode(&cfg, (const uint8_t *)payload.bytes, payload.length);
  if (rc != AF_DP_OK) {
    _diagDropFrames += 1ULL;
    [self logThrottledWarnOnQueue:@"bad_config" detail:@"decode_err"];
    [self requestIdrThrottledOnQueue:@"bad_config" minIntervalNs:kAFIdrThrottleNs];
    return;
  }
  _diagConfigCount += 1ULL;

  const uint8_t * const paramPtrs[3] = {cfg.vps, cfg.sps, cfg.pps};
  const size_t paramSizes[3] = {(size_t)cfg.vps_len, (size_t)cfg.sps_len, (size_t)cfg.pps_len};
  CMVideoFormatDescriptionRef newDesc = NULL;
  OSStatus st = CMVideoFormatDescriptionCreateFromHEVCParameterSets(
      kCFAllocatorDefault, 3u, paramPtrs, paramSizes, 4, NULL, &newDesc);
  if (st != noErr || newDesc == NULL) {
    _diagDecodeFailCount += 1ULL;
    [self logThrottledWarnOnQueue:@"format_desc_failed" detail:@"hevc_param_set"];
    if ((_expectingChroma444 || ((flags & AF_VFLAG_CHROMA_444) != 0u)) && !_hasRenderedFirstFrame) {
      [self triggerFallback420OnQueue];
    } else {
      [self requestIdrThrottledOnQueue:@"format_desc_failed" minIntervalNs:kAFIdrThrottleNs];
    }
    return;
  }

  CGSize newSize = CGSizeMake((CGFloat)cfg.width, (CGFloat)cfg.height);
  BOOL sizeChanged = !CGSizeEqualToSize(_videoSize, newSize);
  if (!_diagLoggedFirstSize || sizeChanged) {
    _diagLoggedFirstSize = YES;
    id frExt = (__bridge id)CMFormatDescriptionGetExtension(
        newDesc, kCMFormatDescriptionExtension_FullRangeVideo);
    int fullRange = [frExt isKindOfClass:[NSNumber class]] ? ([(NSNumber *)frExt boolValue] ? 1 : 0) : -1;
    id tfExt = (__bridge id)CMFormatDescriptionGetExtension(
        newDesc, kCMFormatDescriptionExtension_TransferFunction);
    NSString *tfStr = [tfExt isKindOfClass:[NSString class]] ? (NSString *)tfExt : @"none";
    NSLog(@"[AFDecoder] format %.0fx%.0f chroma444=%d full_range=%d tf=%@",
          newSize.width, newSize.height, _streamChroma444 ? 1 : 0, fullRange, tfStr);
  }
  if (_formatDesc != NULL && CMFormatDescriptionEqual(_formatDesc, newDesc)) {
    CFRelease(newDesc);
    if (sizeChanged) {
      _videoSize = newSize;
      [self notifyVideoSizeChanged:newSize];
    }
    return;
  }
  if (_formatDesc != NULL && sizeChanged) {
    [_displayLayer.sampleBufferRenderer flush];
    _hasKeyframe = NO;
  }
  if (_formatDesc != NULL) {
    CFRelease(_formatDesc);
  }
  _formatDesc = newDesc;

  if (sizeChanged) {
    _videoSize = newSize;
    [self notifyVideoSizeChanged:newSize];
  }
}

- (void)handleVideoPayloadOnQueue:(NSData *)payload
                            flags:(uint32_t)flags
                         frameSeq:(uint32_t)frameSeq
                        captureUs:(uint64_t)captureUs {
  const uint8_t *bytes = (const uint8_t *)payload.bytes;
  size_t length = payload.length;
  if (bytes == NULL || length == 0u || af_dp_hvcc_validate(bytes, length) != AF_DP_OK) {
    _hasKeyframe = NO;
    _diagDropFrames += 1ULL;
    [self logThrottledWarnOnQueue:@"drop" detail:@"invalid_hvcc"];
    [self requestIdrThrottledOnQueue:@"invalid_hvcc" minIntervalNs:kAFIdrThrottleNs];
    return;
  }

  BOOL isKeyframe = ((flags & AF_VFLAG_KEYFRAME) != 0u);
  if (_formatDesc == NULL) {
    _diagDropFrames += 1ULL;
    [self requestIdrThrottledOnQueue:@"missing_config" minIntervalNs:kAFIdrThrottleNs];
    return;
  }
  if (!_hasKeyframe && !isKeyframe) {
    _diagDropFrames += 1ULL;
    [self requestIdrThrottledOnQueue:@"awaiting_keyframe" minIntervalNs:kAFIdrThrottleNs];
    return;
  }
  if (_hasKeyframe && !isKeyframe && _lastFrameSeq != 0u &&
      frameSeq != ((_lastFrameSeq == UINT32_MAX) ? 1u : (_lastFrameSeq + 1u))) {
    _hasKeyframe = NO;
    _diagDropFrames += 1ULL;
    [self logThrottledWarnOnQueue:@"drop" detail:@"seq_gap"];
    [self requestIdrThrottledOnQueue:@"seq_gap" minIntervalNs:kAFIdrThrottleNs];
    return;
  }

  AVSampleBufferVideoRenderer *renderer = _displayLayer.sampleBufferRenderer;
  if (renderer.status == AVQueuedSampleBufferRenderingStatusFailed ||
      renderer.requiresFlushToResumeDecoding) {
    if ([self handleDecodeFailureOnQueueWithReason:@"renderer_failed"]) {
      return;
    }
    if (!isKeyframe) {
      return;
    }
  }

  CMSampleBufferRef sampleBuf = [self createSampleBufferWithBytes:bytes
                                                           length:length
                                                        captureUs:captureUs
                                                       isKeyframe:isKeyframe];
  if (sampleBuf == NULL) {
    _hasKeyframe = NO;
    _diagDropFrames += 1ULL;
    [self logThrottledWarnOnQueue:@"drop" detail:@"sample_alloc_failed"];
    [self requestIdrThrottledOnQueue:@"sample_alloc_failed" minIntervalNs:kAFIdrThrottleNs];
    return;
  }

  BOOL isIdleSharp = ((flags & AF_VFLAG_IDLE_SHARP) != 0u);
  [self submitDecodedSampleOnQueue:sampleBuf
                          frameSeq:frameSeq
                         captureUs:captureUs
                        isKeyframe:isKeyframe
                       isIdleSharp:isIdleSharp];
}

- (void)submitDecodedSampleOnQueue:(CMSampleBufferRef)sampleBuf
                          frameSeq:(uint32_t)frameSeq
                         captureUs:(uint64_t)captureUs
                        isKeyframe:(BOOL)isKeyframe
                       isIdleSharp:(BOOL)isIdleSharp {
  if (sampleBuf == NULL) {
    return;
  }
  AVSampleBufferVideoRenderer *renderer = _displayLayer.sampleBufferRenderer;
  if (![renderer isReadyForMoreMediaData]) {
    if (!isKeyframe) {
      CFRelease(sampleBuf);
      _hasKeyframe = NO;
      _diagDropFrames += 1ULL;
      [self logThrottledWarnOnQueue:@"drop" detail:@"renderer_backpressure"];
      [self requestIdrThrottledOnQueue:@"renderer_backpressure" minIntervalNs:kAFIdrThrottleNs];
      return;
    }
    [renderer flush];
    if (![renderer isReadyForMoreMediaData]) {
      CFRelease(sampleBuf);
      _hasKeyframe = NO;
      _diagDropFrames += 1ULL;
      [self logThrottledWarnOnQueue:@"drop" detail:@"renderer_backpressure"];
      [self requestIdrThrottledOnQueue:@"renderer_backpressure" minIntervalNs:kAFIdrThrottleNs];
      return;
    }
  }
  if (isKeyframe) {
    _hasKeyframe = YES;
  }
  _lastFrameSeq = frameSeq;
  [renderer enqueueSampleBuffer:sampleBuf];
  CFRelease(sampleBuf);
  if (renderer.status == AVQueuedSampleBufferRenderingStatusFailed) {
    [self handleDecodeFailureOnQueueWithReason:@"enqueue_failed"];
    return;
  }
  if (!isIdleSharp && captureUs != 0ULL) {
    void (^anchorCb)(uint64_t, uint64_t) = self.onVideoAnchor;
    if (anchorCb != nil) {
      anchorCb(captureUs, AFDecoderNowNs() / 1000ULL);
    }
  }
  [self recordEnqueuedFrameOnQueueWithRenderer:renderer
                                      frameSeq:frameSeq
                                    isKeyframe:isKeyframe];
}

- (void)recordEnqueuedFrameOnQueueWithRenderer:(AVSampleBufferVideoRenderer *)renderer
                                      frameSeq:(uint32_t)frameSeq
                                    isKeyframe:(BOOL)isKeyframe {
  (void)frameSeq;
  uint64_t nowNs = AFDecoderNowNs();
  if (isKeyframe && _firstKeyframeEnqueueNs == 0ULL) {
    _firstKeyframeEnqueueNs = nowNs;
  }
  _diagRxFrames += 1ULL;
  if (isKeyframe) {
    _diagKeyframes += 1ULL;
  }
  _enqueuedCount += 1ULL;
  if (!_hasRenderedFirstFrame &&
      _firstKeyframeEnqueueNs != 0ULL &&
      renderer.status == AVQueuedSampleBufferRenderingStatusRendering &&
      _enqueuedCount >= kAFFirstFrameMinFrames &&
      nowNs > _firstKeyframeEnqueueNs &&
      (nowNs - _firstKeyframeEnqueueNs) >= kAFFirstFrameMinWindowNs) {
    _hasRenderedFirstFrame = YES;
    NSLog(@"[AFDecoder] first_render %.0fx%.0f chroma444=%d frames=%llu",
          _videoSize.width, _videoSize.height, _streamChroma444 ? 1 : 0,
          (unsigned long long)_diagRxFrames);
  }
}

- (nullable CMSampleBufferRef)createSampleBufferWithBytes:(const uint8_t *)bytes
                                                   length:(size_t)length
                                                captureUs:(uint64_t)captureUs
                                               isKeyframe:(BOOL)isKeyframe {
  CMBlockBufferRef blockBuf = NULL;
  OSStatus st = CMBlockBufferCreateWithMemoryBlock(
      kCFAllocatorDefault, NULL, length, kCFAllocatorDefault, NULL, 0u, length, 0u, &blockBuf);
  if (st != kCMBlockBufferNoErr || blockBuf == NULL) {
    return NULL;
  }
  st = CMBlockBufferReplaceDataBytes(bytes, blockBuf, 0u, length);
  if (st != kCMBlockBufferNoErr) {
    CFRelease(blockBuf);
    return NULL;
  }

  CMSampleTimingInfo timing;
  timing.duration = kCMTimeInvalid;
  timing.presentationTimeStamp = CMTimeMake((int64_t)captureUs, 1000000);
  timing.decodeTimeStamp = kCMTimeInvalid;

  size_t sampleSize = length;
  CMSampleBufferRef sampleBuf = NULL;
  st = CMSampleBufferCreateReady(kCFAllocatorDefault, blockBuf, _formatDesc, 1, 1, &timing, 1,
                                 &sampleSize, &sampleBuf);
  CFRelease(blockBuf);
  if (st != noErr || sampleBuf == NULL) {
    return NULL;
  }

  CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(sampleBuf, true);
  if (attachments != NULL && CFArrayGetCount(attachments) > 0) {
    CFMutableDictionaryRef dict =
        (CFMutableDictionaryRef)CFArrayGetValueAtIndex(attachments, 0);
    CFDictionarySetValue(dict, kCMSampleAttachmentKey_DisplayImmediately, kCFBooleanTrue);
    if (!isKeyframe) {
      CFDictionarySetValue(dict, kCMSampleAttachmentKey_NotSync, kCFBooleanTrue);
    }
  }
  return sampleBuf;
}

#pragma mark - Recovery & Delegate Dispatch

- (void)logThrottledWarnOnQueue:(NSString *)tag detail:(NSString *)detail {
  uint64_t now = AFDecoderNowNs();
  if (_diagLastWarnNs != 0ULL && now >= _diagLastWarnNs && (now - _diagLastWarnNs) < kAFWarnThrottleNs) {
    return;
  }
  _diagLastWarnNs = now;
  NSLog(@"[AFDecoder] warn %@ detail=%@ frames=%llu drop=%llu stall=%llu fail=%llu",
        tag, detail ?: @"unknown",
        (unsigned long long)_diagRxFrames, (unsigned long long)_diagDropFrames,
        (unsigned long long)_diagStallCount, (unsigned long long)_diagDecodeFailCount);
}

- (BOOL)handleDecodeFailureOnQueueWithReason:(NSString *)reason {
  _diagDecodeFailCount += 1ULL;
  [self logThrottledWarnOnQueue:@"decode_fail" detail:reason];
  _enqueuedCount = 0ULL;
  _firstKeyframeEnqueueNs = 0ULL;
  if ((_expectingChroma444 || _streamChroma444) && !_hasRenderedFirstFrame) {
    [self triggerFallback420OnQueue];
    return YES;
  }
  [_displayLayer.sampleBufferRenderer flush];
  _hasKeyframe = NO;
  [self requestIdrThrottledOnQueue:reason minIntervalNs:kAFIdrThrottleNs];
  return NO;
}

- (void)triggerFallback420OnQueue {
  [_displayLayer.sampleBufferRenderer flush];
  _hasKeyframe = NO;
  if (_fallback420Sent) {
    return;
  }
  _fallback420Sent = YES;
  NSLog(@"[AFDecoder] fallback_420 expect444=%d stream444=%d hw444=%d frames=%llu",
        _expectingChroma444 ? 1 : 0, _streamChroma444 ? 1 : 0,
        [AFStreamDecoder supportsHardwareHevc444] ? 1 : 0,
        (unsigned long long)_diagRxFrames);
  __weak __typeof__(self) weakSelf = self;
  dispatch_async(dispatch_get_main_queue(), ^{
    AFStreamDecoder *strongSelf = weakSelf;
    if (strongSelf == nil || atomic_load(&strongSelf->_invalidatedFlag)) {
      return;
    }
    [strongSelf.delegate streamDecoderNeedsFallback420:strongSelf];
  });
}

- (void)requestIdrThrottledOnQueue:(NSString *)reason minIntervalNs:(uint64_t)minIntervalNs {
  uint64_t now = AFDecoderNowNs();
  if (_lastIdrReqNs != 0ULL && now > _lastIdrReqNs && (now - _lastIdrReqNs) < minIntervalNs) {
    return;
  }
  _lastIdrReqNs = now;
  _diagIdrReqCount += 1ULL;
  NSString *reasonCopy = [reason copy];
  __weak __typeof__(self) weakSelf = self;
  dispatch_async(dispatch_get_main_queue(), ^{
    AFStreamDecoder *strongSelf = weakSelf;
    if (strongSelf == nil || atomic_load(&strongSelf->_invalidatedFlag)) {
      return;
    }
    [strongSelf.delegate streamDecoderNeedsIdr:strongSelf reason:reasonCopy];
  });
}

- (void)notifyVideoSizeChanged:(CGSize)newSize {
  __weak __typeof__(self) weakSelf = self;
  dispatch_async(dispatch_get_main_queue(), ^{
    AFStreamDecoder *strongSelf = weakSelf;
    if (strongSelf == nil || atomic_load(&strongSelf->_invalidatedFlag)) {
      return;
    }
    [strongSelf.delegate streamDecoder:strongSelf didUpdateVideoSize:newSize];
  });
}

@end

#endif /* TARGET_OS_IPHONE */
