/**
 ******************************************************************************
 * @file    AFStreamAudioSync.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端纯 C11 音频无锁 SPSC、抖动重排、libopus 解码/PLC/FEC 与音画追齐核心。
 *          零 UIKit / CoreAudio 依赖，可同时在 iOS 与 macOS AfarHostTests 编译运行。
 ******************************************************************************
 */

#ifndef AF_STREAM_AUDIO_SYNC_H
#define AF_STREAM_AUDIO_SYNC_H

#include "af_aud_udp.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct af_aud_sync af_aud_sync_t;

typedef struct af_aud_sync_stats
{
  uint64_t frames_ok;
  uint64_t frames_fec;
  uint64_t frames_plc;
  uint64_t frames_silence;
  uint64_t frames_dropped;
  uint64_t discontinuity_fades;
  uint32_t jitter_depth;
  int64_t ewma_offset_us;
  int64_t last_drift_us;
  double last_ratio;
} af_aud_sync_stats_t;

#ifdef __OBJC__
#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
#define AF_AUD_NULLABLE _Nullable
#else
#define AF_AUD_NULLABLE
#endif

af_aud_sync_t * AF_AUD_NULLABLE af_aud_sync_create(void);
void af_aud_sync_destroy(af_aud_sync_t * AF_AUD_NULLABLE sync);
void af_aud_sync_reset(af_aud_sync_t * AF_AUD_NULLABLE sync);
bool af_aud_sync_push_packet(af_aud_sync_t * AF_AUD_NULLABLE sync,
                             const af_dp_aud_data_hdr_t * AF_AUD_NULLABLE hdr,
                             const uint8_t * AF_AUD_NULLABLE opus_payload,
                             size_t payload_len);
void af_aud_sync_set_video_anchor(af_aud_sync_t * AF_AUD_NULLABLE sync,
                                  uint64_t host_capture_us,
                                  uint64_t local_us);
void af_aud_sync_set_output_latency_us(af_aud_sync_t * AF_AUD_NULLABLE sync, uint64_t latency_us);
uint32_t af_aud_sync_pull_pcm(af_aud_sync_t * AF_AUD_NULLABLE sync,
                              int16_t * AF_AUD_NULLABLE out_interleaved_pcm,
                              uint32_t frame_count,
                              uint64_t now_local_us);
uint32_t af_aud_sync_take_loss_permille(af_aud_sync_t * AF_AUD_NULLABLE sync);
void af_aud_sync_get_stats(const af_aud_sync_t * AF_AUD_NULLABLE sync,
                           af_aud_sync_stats_t * AF_AUD_NULLABLE out_stats);

#ifdef __OBJC__
NS_ASSUME_NONNULL_END
#endif
#undef AF_AUD_NULLABLE

#ifdef __cplusplus
}
#endif

#ifdef __OBJC__
#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

/**
 * @brief af_aud_sync_t 的轻量 Objective-C / Swift 桥接封装（渲染回调直接调 C API，不经 ObjC）。
 */
@interface AFStreamAudioSync : NSObject

@property (nonatomic, readonly, nullable) af_aud_sync_t *rawSync;

- (void)reset;
- (BOOL)pushPacketWithHeader:(af_dp_aud_data_hdr_t)hdr
                     payload:(nullable const uint8_t *)payload
               payloadLength:(NSUInteger)payloadLength;
- (void)setVideoAnchorHostUs:(uint64_t)hostCaptureUs localUs:(uint64_t)localUs;
- (void)setOutputLatencyUs:(uint64_t)latencyUs;
- (uint32_t)pullPcm:(int16_t *)outInterleavedPcm
         frameCount:(uint32_t)frameCount
         nowLocalUs:(uint64_t)nowLocalUs;
- (uint32_t)takeLossPermille;
- (af_aud_sync_stats_t)statsSnapshot;

@end

NS_ASSUME_NONNULL_END
#endif /* __OBJC__ */

#endif /* AF_STREAM_AUDIO_SYNC_H */
