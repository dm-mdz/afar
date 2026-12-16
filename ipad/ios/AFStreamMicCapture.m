/**
 ******************************************************************************
 * @file    AFStreamMicCapture.m
 * @author  Afar_C
 * @version 1.2.0
 * @brief   iPad 端单 VoiceProcessingIO 全双工（采麦上行 + Bus 0 下行播放，回退 RemoteIO 采麦）实现。
 ******************************************************************************
 */

#import "AFStreamMicCapture.h"

#if TARGET_OS_IPHONE

#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>

#include "af_aud_udp.h"
#include <opus.h>

#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const double kAFMicSampleRate = 48000.0;
static const uint32_t kAFMicFrameSamples = 960u;
static const uint32_t kAFMicRenderBufFrames = 4096u;
static const uint32_t kAFMicRingCap = 16384u;
static const uint32_t kAFMicRingMask = 16383u;
static const opus_int32 kAFMicOpusBitrate = 64000;

/* Unity-gain mic cleanup DSP constants (48kHz mono, 20ms frame). */
static const float kAFDspHpfAlpha = 0.9896365f;       /* 80Hz 1st-order HPF @ 48kHz */
static const float kAFDspLimitThresh = 0.90f;         /* Soft limiter knee start (unity below) */
static const float kAFDspLimitHeadroom = 0.08f;       /* Soft knee into 0.98 ceiling */

typedef struct af_mic_dsp {
  float hpfPrevX;
  float hpfPrevY;
} af_mic_dsp_t;

typedef struct af_mic_rt_ctx {
  AudioComponentInstance unit;
  void *signalSource;
  af_aud_sync_t *downlinkSync;
  _Atomic bool running;
  _Atomic bool playbackEnabled;
  _Atomic bool overflowed;
  _Atomic uint32_t writePos;
  _Atomic uint32_t readPos;
  _Atomic uint64_t lastWriteUs;
  uint32_t bus0Channels;
  int16_t renderBuf[4096];
  int16_t stereoTmpBuf[4096 * 2];
  int16_t ring[16384];
} af_mic_rt_ctx_t;

static void af_mic_dsp_reset(af_mic_dsp_t *dsp) {
  dsp->hpfPrevX = 0.0f;
  dsp->hpfPrevY = 0.0f;
}

static inline float af_mic_soft_limit(float v) {
  if (!isfinite(v)) {
    return 0.0f;
  }
  float av = fabsf(v);
  if (av <= kAFDspLimitThresh) {
    return v;
  }
  float excess = (av - kAFDspLimitThresh) / kAFDspLimitHeadroom;
  float shaped = kAFDspLimitThresh + kAFDspLimitHeadroom * tanhf(excess);
  return (v < 0.0f) ? -shaped : shaped;
}

static void af_mic_dsp_process_frame(af_mic_dsp_t *dsp, int16_t *pcm, uint32_t count) {
  if (dsp == NULL || pcm == NULL || count == 0u || count > kAFMicFrameSamples) {
    return;
  }
  float prevX = dsp->hpfPrevX;
  float prevY = dsp->hpfPrevY;

  /* 80Hz 1st-order HPF + unity-gain smooth tanh soft limiter (no manual AGC noise boost). */
  for (uint32_t i = 0u; i < count; i++) {
    float x = (float)pcm[i] * (1.0f / 32768.0f);
    float y = kAFDspHpfAlpha * (prevY + x - prevX);
    prevX = x;
    prevY = y;

    float limited = af_mic_soft_limit(y);
    float scaled = limited * 32767.0f;
    if (scaled > 32767.0f) {
      scaled = 32767.0f;
    } else if (scaled < -32768.0f) {
      scaled = -32768.0f;
    }
    pcm[i] = (int16_t)lrintf(scaled);
  }
  dsp->hpfPrevX = prevX;
  dsp->hpfPrevY = prevY;
}

static void af_mic_ring_reset(af_mic_rt_ctx_t *ctx) {
  atomic_store_explicit(&ctx->overflowed, false, memory_order_relaxed);
  atomic_store_explicit(&ctx->writePos, 0u, memory_order_relaxed);
  atomic_store_explicit(&ctx->readPos, 0u, memory_order_relaxed);
  atomic_store_explicit(&ctx->lastWriteUs, 0ULL, memory_order_relaxed);
}

static void af_mic_ring_push(af_mic_rt_ctx_t *ctx,
                             const int16_t *samples,
                             uint32_t count,
                             uint64_t nowUs) {
  uint32_t w = atomic_load_explicit(&ctx->writePos, memory_order_relaxed);
  uint32_t r = atomic_load_explicit(&ctx->readPos, memory_order_acquire);
  uint32_t used = w - r;
  uint32_t freeSpace = kAFMicRingCap - used;
  if (count > freeSpace) {
    atomic_store_explicit(&ctx->overflowed, true, memory_order_release);
    return;
  }
  uint32_t idx = w & kAFMicRingMask;
  uint32_t first = kAFMicRingCap - idx;
  if (first > count) {
    first = count;
  }
  memcpy(&ctx->ring[idx], samples, (size_t)first * sizeof(int16_t));
  if (count > first) {
    memcpy(&ctx->ring[0], &samples[first], (size_t)(count - first) * sizeof(int16_t));
  }
  atomic_store_explicit(&ctx->lastWriteUs, nowUs, memory_order_relaxed);
  atomic_store_explicit(&ctx->writePos, w + count, memory_order_release);
}

static OSStatus af_mic_input_cb(void *inRefCon,
                                AudioUnitRenderActionFlags *ioActionFlags,
                                const AudioTimeStamp *inTimeStamp,
                                UInt32 inBusNumber,
                                UInt32 inNumberFrames,
                                AudioBufferList *ioData) {
  (void)ioData;
  af_mic_rt_ctx_t *ctx = (af_mic_rt_ctx_t *)inRefCon;
  if (ctx == NULL || ctx->unit == NULL || inNumberFrames == 0u ||
      inNumberFrames > kAFMicRenderBufFrames) {
    return noErr;
  }
  if (!atomic_load_explicit(&ctx->running, memory_order_acquire)) {
    return noErr;
  }
  AudioBufferList abl;
  abl.mNumberBuffers = 1u;
  abl.mBuffers[0].mNumberChannels = 1u;
  abl.mBuffers[0].mDataByteSize = inNumberFrames * (UInt32)sizeof(int16_t);
  abl.mBuffers[0].mData = ctx->renderBuf;

  OSStatus st = AudioUnitRender(ctx->unit, ioActionFlags, inTimeStamp,
                                inBusNumber, inNumberFrames, &abl);
  if (st != noErr) {
    return st;
  }
  uint32_t rendered = abl.mBuffers[0].mDataByteSize / (uint32_t)sizeof(int16_t);
  if (rendered > inNumberFrames) {
    rendered = inNumberFrames;
  }
  if (rendered == 0u) {
    return noErr;
  }
  uint64_t nowUs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000ULL;
  af_mic_ring_push(ctx, ctx->renderBuf, rendered, nowUs);
  if (ctx->signalSource != NULL) {
    dispatch_source_merge_data((__bridge dispatch_source_t)ctx->signalSource, 1u);
  }
  return noErr;
}

static OpusEncoder *af_mic_create_opus_encoder(void) {
  int opusErr = OPUS_OK;
  OpusEncoder *enc = opus_encoder_create((opus_int32)kAFMicSampleRate, 1,
                                         OPUS_APPLICATION_VOIP, &opusErr);
  if (enc == NULL || opusErr != OPUS_OK) {
    if (enc != NULL) {
      opus_encoder_destroy(enc);
    }
    return NULL;
  }
  (void)opus_encoder_ctl(enc, OPUS_SET_BITRATE(kAFMicOpusBitrate));
  (void)opus_encoder_ctl(enc, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
  (void)opus_encoder_ctl(enc, OPUS_SET_MAX_BANDWIDTH(OPUS_BANDWIDTH_FULLBAND));
  (void)opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(8));
  (void)opus_encoder_ctl(enc, OPUS_SET_INBAND_FEC(1));
  (void)opus_encoder_ctl(enc, OPUS_SET_PACKET_LOSS_PERC(10));
  return enc;
}

static void af_mic_zero_output_buffers(AudioBufferList *ioData,
                                       AudioUnitRenderActionFlags *ioActionFlags) {
  if (ioData != NULL) {
    for (UInt32 i = 0u; i < ioData->mNumberBuffers; i++) {
      if (ioData->mBuffers[i].mData != NULL && ioData->mBuffers[i].mDataByteSize > 0u) {
        memset(ioData->mBuffers[i].mData, 0, ioData->mBuffers[i].mDataByteSize);
      }
    }
  }
  if (ioActionFlags != NULL) {
    *ioActionFlags |= kAudioUnitRenderAction_OutputIsSilence;
  }
}

static uint32_t af_mic_render_mono_downlink(af_mic_rt_ctx_t *ctx,
                                            int16_t *outBuf,
                                            uint32_t reqFrames,
                                            uint64_t nowUs) {
  uint32_t offset = 0u;
  uint32_t totalActive = 0u;
  while (offset < reqFrames) {
    uint32_t chunk = reqFrames - offset;
    if (chunk > kAFMicRenderBufFrames) {
      chunk = kAFMicRenderBufFrames;
    }
    uint64_t chunkNowUs = nowUs + ((uint64_t)offset * 1000000ULL) / 48000ULL;
    totalActive += af_aud_sync_pull_pcm(ctx->downlinkSync,
                                        ctx->stereoTmpBuf,
                                        chunk,
                                        chunkNowUs);
    for (uint32_t i = 0u; i < chunk; i++) {
      int32_t l = (int32_t)ctx->stereoTmpBuf[i * 2u];
      int32_t r = (int32_t)ctx->stereoTmpBuf[i * 2u + 1u];
      outBuf[offset + i] = (int16_t)((l + r) / 2);
    }
    offset += chunk;
  }
  return totalActive;
}

static OSStatus af_mic_output_cb(void *inRefCon,
                                 AudioUnitRenderActionFlags *ioActionFlags,
                                 const AudioTimeStamp *inTimeStamp,
                                 UInt32 inBusNumber,
                                 UInt32 inNumberFrames,
                                 AudioBufferList *ioData) {
  (void)inTimeStamp;
  (void)inBusNumber;
  if (ioData == NULL || ioData->mNumberBuffers == 0u) {
    return noErr;
  }
  af_mic_rt_ctx_t *ctx = (af_mic_rt_ctx_t *)inRefCon;
  if (ctx == NULL || inNumberFrames == 0u ||
      !atomic_load_explicit(&ctx->running, memory_order_acquire) ||
      !atomic_load_explicit(&ctx->playbackEnabled, memory_order_acquire) ||
      ctx->downlinkSync == NULL) {
    af_mic_zero_output_buffers(ioData, ioActionFlags);
    return noErr;
  }
  int16_t *outBuf = (int16_t *)ioData->mBuffers[0].mData;
  if (outBuf == NULL) {
    af_mic_zero_output_buffers(ioData, ioActionFlags);
    return noErr;
  }
  uint32_t channels = (ctx->bus0Channels == 2u) ? 2u : 1u;
  uint32_t bytesPerFrame = channels * (uint32_t)sizeof(int16_t);
  uint32_t maxFrames = ioData->mBuffers[0].mDataByteSize / bytesPerFrame;
  uint32_t reqFrames = (inNumberFrames < maxFrames) ? inNumberFrames : maxFrames;
  if (reqFrames == 0u) {
    af_mic_zero_output_buffers(ioData, ioActionFlags);
    return noErr;
  }
  uint64_t nowUs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000ULL;
  uint32_t active = (channels == 2u)
      ? af_aud_sync_pull_pcm(ctx->downlinkSync, outBuf, reqFrames, nowUs)
      : af_mic_render_mono_downlink(ctx, outBuf, reqFrames, nowUs);
  if (active == 0u && ioActionFlags != NULL) {
    *ioActionFlags |= kAudioUnitRenderAction_OutputIsSilence;
  }
  return noErr;
}

static AudioStreamBasicDescription af_mic_pcm_s16_asbd(uint32_t channels) {
  AudioStreamBasicDescription asbd;
  memset(&asbd, 0, sizeof(asbd));
  asbd.mSampleRate = kAFMicSampleRate;
  asbd.mFormatID = kAudioFormatLinearPCM;
  asbd.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
  asbd.mFramesPerPacket = 1u;
  asbd.mChannelsPerFrame = channels;
  asbd.mBitsPerChannel = 16u;
  asbd.mBytesPerFrame = channels * (UInt32)sizeof(int16_t);
  asbd.mBytesPerPacket = asbd.mBytesPerFrame;
  return asbd;
}

static void af_mic_configure_vpio_properties(AudioComponentInstance unit) {
  UInt32 bypass = 0u;
  OSStatus st = AudioUnitSetProperty(unit, kAUVoiceIOProperty_BypassVoiceProcessing,
                                     kAudioUnitScope_Global, 0u, &bypass, sizeof(bypass));
  if (st != noErr) {
    NSLog(@"[AFStreamMicCapture] VPIO BypassVoiceProcessing=0 warn err=%d", (int)st);
  }

  UInt32 enableAgc = 1u;
  st = AudioUnitSetProperty(unit, kAUVoiceIOProperty_VoiceProcessingEnableAGC,
                            kAudioUnitScope_Global, 0u, &enableAgc, sizeof(enableAgc));
  if (st != noErr) {
    NSLog(@"[AFStreamMicCapture] VPIO EnableAGC=1 warn err=%d", (int)st);
  }

  /* Note: kAUVoiceIOProperty_MuteOutput mutes the processed microphone uplink (0 = unmuted).
   * Bus 0 downlink playback/silence is controlled atomically inside af_mic_output_cb. */
  UInt32 muteUplink = 0u;
  st = AudioUnitSetProperty(unit, kAUVoiceIOProperty_MuteOutput,
                            kAudioUnitScope_Global, 0u, &muteUplink, sizeof(muteUplink));
  if (st != noErr) {
    NSLog(@"[AFStreamMicCapture] VPIO MuteOutput=0 warn err=%d", (int)st);
  }

  if (@available(iOS 17.0, *)) {
    AUVoiceIOOtherAudioDuckingConfiguration duckCfg;
    memset(&duckCfg, 0, sizeof(duckCfg));
    duckCfg.mEnableAdvancedDucking = false;
    duckCfg.mDuckingLevel = kAUVoiceIOOtherAudioDuckingLevelMin;
    st = AudioUnitSetProperty(unit, kAUVoiceIOProperty_OtherAudioDuckingConfiguration,
                              kAudioUnitScope_Global, 0u, &duckCfg, sizeof(duckCfg));
    if (st != noErr) {
      NSLog(@"[AFStreamMicCapture] VPIO OtherAudioDucking=Min warn err=%d", (int)st);
    }
  }
}

static OSStatus af_mic_configure_vpio_bus0(AudioComponentInstance unit,
                                           af_mic_rt_ctx_t *ctx,
                                           bool preferStereo) {
  OSStatus st = kAudio_ParamError;
  if (preferStereo) {
    AudioStreamBasicDescription stereoAsbd = af_mic_pcm_s16_asbd(2u);
    st = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat,
                              kAudioUnitScope_Input, 0u,
                              &stereoAsbd, sizeof(stereoAsbd));
    if (st == noErr) {
      ctx->bus0Channels = 2u;
    }
  }
  if (st != noErr) {
    AudioStreamBasicDescription monoAsbd = af_mic_pcm_s16_asbd(1u);
    st = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat,
                              kAudioUnitScope_Input, 0u,
                              &monoAsbd, sizeof(monoAsbd));
    if (st != noErr) {
      ctx->bus0Channels = 0u;
      return st;
    }
    ctx->bus0Channels = 1u;
  }
  AURenderCallbackStruct outCb;
  outCb.inputProc = af_mic_output_cb;
  outCb.inputProcRefCon = ctx;
  return AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback,
                              kAudioUnitScope_Input, 0u, &outCb, sizeof(outCb));
}

static OSStatus af_mic_configure_io_unit(AudioComponentInstance unit,
                                         af_mic_rt_ctx_t *ctx,
                                         bool useVoiceProcessing,
                                         bool preferStereoBus0) {
  UInt32 enableIn = 1u;
  OSStatus st = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_EnableIO,
                                     kAudioUnitScope_Input, 1u, &enableIn, sizeof(enableIn));
  if (st != noErr) {
    return st;
  }
  /* VPIO drives Bus 0 downlink playback directly for full-duplex AEC without OtherAudio ducking. */
  UInt32 enableOut = useVoiceProcessing ? 1u : 0u;
  st = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_EnableIO,
                            kAudioUnitScope_Output, 0u, &enableOut, sizeof(enableOut));
  if (st != noErr) {
    return st;
  }
  AudioStreamBasicDescription monoAsbd = af_mic_pcm_s16_asbd(1u);
  st = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat,
                            kAudioUnitScope_Output, 1u, &monoAsbd, sizeof(monoAsbd));
  if (st != noErr) {
    return st;
  }
  if (useVoiceProcessing) {
    st = af_mic_configure_vpio_bus0(unit, ctx, preferStereoBus0);
    if (st != noErr) {
      return st;
    }
  } else {
    ctx->bus0Channels = 0u;
  }
  UInt32 shouldAlloc = 0u;
  (void)AudioUnitSetProperty(unit, kAudioUnitProperty_ShouldAllocateBuffer,
                             kAudioUnitScope_Output, 1u, &shouldAlloc, sizeof(shouldAlloc));
  UInt32 maxFrames = kAFMicRenderBufFrames;
  (void)AudioUnitSetProperty(unit, kAudioUnitProperty_MaximumFramesPerSlice,
                             kAudioUnitScope_Global, 0u, &maxFrames, sizeof(maxFrames));
  AURenderCallbackStruct cb;
  cb.inputProc = af_mic_input_cb;
  cb.inputProcRefCon = ctx;
  st = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_SetInputCallback,
                            kAudioUnitScope_Global, 0u, &cb, sizeof(cb));
  if (st == noErr && useVoiceProcessing) {
    af_mic_configure_vpio_properties(unit);
  }
  return st;
}

static AudioComponentInstance af_mic_create_io_unit(af_mic_rt_ctx_t *ctx,
                                                    bool useVoiceProcessing,
                                                    bool preferStereoBus0,
                                                    OSStatus *outErr) {
  AudioComponentDescription desc;
  memset(&desc, 0, sizeof(desc));
  desc.componentType = kAudioUnitType_Output;
  desc.componentSubType = useVoiceProcessing
      ? kAudioUnitSubType_VoiceProcessingIO
      : kAudioUnitSubType_RemoteIO;
  desc.componentManufacturer = kAudioUnitManufacturer_Apple;

  AudioComponent comp = AudioComponentFindNext(NULL, &desc);
  if (comp == NULL) {
    if (outErr != NULL) {
      *outErr = kAudio_ParamError;
    }
    return NULL;
  }
  AudioComponentInstance unit = NULL;
  OSStatus st = AudioComponentInstanceNew(comp, &unit);
  if (st != noErr || unit == NULL) {
    if (outErr != NULL) {
      *outErr = st;
    }
    return NULL;
  }
  st = af_mic_configure_io_unit(unit, ctx, useVoiceProcessing, preferStereoBus0);
  if (st == noErr) {
    st = AudioUnitInitialize(unit);
  }
  if (st != noErr) {
    (void)AudioComponentInstanceDispose(unit);
    if (outErr != NULL) {
      *outErr = st;
    }
    return NULL;
  }
  if (outErr != NULL) {
    *outErr = noErr;
  }
  return unit;
}

static void af_mic_dispose_io_unit(AudioComponentInstance unit, BOOL initialized) {
  if (unit == NULL) {
    return;
  }
  (void)AudioOutputUnitStop(unit);
  if (initialized) {
    (void)AudioUnitUninitialize(unit);
  }
  (void)AudioComponentInstanceDispose(unit);
}

@interface AFStreamMicCapture () {
  dispatch_queue_t _micQueue;
  dispatch_source_t _signalSource;
  af_mic_rt_ctx_t *_rtCtx;
  AFStreamAudioSync *_downlinkAudioSync;
  BOOL _unitInitialized;
  BOOL _usingVoiceProcessing;
  BOOL _running;
  BOOL _discontNext;
  OpusEncoder *_encoder;
  af_mic_dsp_t _dsp;
  AFStreamMicOpusBlock _opusBlock;
  AFStreamMicPcmBlock _pcmBlock;
}
@end

@implementation AFStreamMicCapture

- (instancetype)init {
  self = [super init];
  if (self != nil) {
    _micQueue = dispatch_queue_create("com.afar.stream.audio.mic", DISPATCH_QUEUE_SERIAL);
    _rtCtx = (af_mic_rt_ctx_t *)calloc(1u, sizeof(af_mic_rt_ctx_t));
    if (_rtCtx != NULL) {
      atomic_init(&_rtCtx->running, false);
      atomic_init(&_rtCtx->playbackEnabled, false);
      atomic_init(&_rtCtx->overflowed, false);
      atomic_init(&_rtCtx->writePos, 0u);
      atomic_init(&_rtCtx->readPos, 0u);
      atomic_init(&_rtCtx->lastWriteUs, 0ULL);
    }
    af_mic_dsp_reset(&_dsp);
  }
  return self;
}

- (void)dealloc {
  [self stopAndClearCallbacks:YES];
  if (_rtCtx != NULL) {
    free(_rtCtx);
    _rtCtx = NULL;
  }
}

- (BOOL)isRunning {
  return _running;
}

- (BOOL)isUsingVoiceProcessing {
  return _usingVoiceProcessing;
}

- (BOOL)handlesDownlinkPlayback {
  return _running && _usingVoiceProcessing;
}

- (uint32_t)bus0Channels {
  return (_rtCtx != NULL && _running && _usingVoiceProcessing) ? _rtCtx->bus0Channels : 0u;
}

- (void)setDownlinkPlaybackEnabled:(BOOL)enabled {
  if (_rtCtx == NULL) {
    return;
  }
  bool active = enabled && (_rtCtx->downlinkSync != NULL);
  atomic_store_explicit(&_rtCtx->playbackEnabled, active, memory_order_release);
}

- (BOOL)tryStartUnitWithVoiceProcessing:(BOOL)useVpio
                       preferStereoBus0:(BOOL)preferStereoBus0
                                 outErr:(OSStatus *)outErr {
  OSStatus err = noErr;
  AudioComponentInstance unit = af_mic_create_io_unit(_rtCtx,
                                                      useVpio ? true : false,
                                                      preferStereoBus0 ? true : false,
                                                      &err);
  if (unit == NULL) {
    if (outErr != NULL) {
      *outErr = err;
    }
    return NO;
  }
  _rtCtx->unit = unit;
  _unitInitialized = YES;
  atomic_store_explicit(&_rtCtx->running, true, memory_order_release);

  OSStatus st = AudioOutputUnitStart(unit);
  if (st != noErr) {
    atomic_store_explicit(&_rtCtx->running, false, memory_order_release);
    af_mic_dispose_io_unit(unit, YES);
    _rtCtx->unit = NULL;
    _unitInitialized = NO;
    if (outErr != NULL) {
      *outErr = st;
    }
    return NO;
  }
  _usingVoiceProcessing = useVpio;
  if (outErr != NULL) {
    *outErr = noErr;
  }
  return YES;
}

- (BOOL)startUnitWithVoiceProcessing:(BOOL)useVpio outErr:(OSStatus *)outErr {
  OSStatus err = noErr;
  if ([self tryStartUnitWithVoiceProcessing:useVpio preferStereoBus0:YES outErr:&err]) {
    if (outErr != NULL) {
      *outErr = noErr;
    }
    return YES;
  }
  if (useVpio && _rtCtx->bus0Channels == 2u) {
    NSLog(@"[AFStreamMicCapture] VPIO stereo Bus0 failed err=%d; retrying mono Bus0", (int)err);
    af_mic_ring_reset(_rtCtx);
    if ([self tryStartUnitWithVoiceProcessing:YES preferStereoBus0:NO outErr:&err]) {
      if (outErr != NULL) {
        *outErr = noErr;
      }
      return YES;
    }
  }
  if (outErr != NULL) {
    *outErr = err;
  }
  return NO;
}

- (BOOL)startWithOnOpus:(nullable AFStreamMicOpusBlock)onOpus
                  onPcm:(nullable AFStreamMicPcmBlock)onPcm
           downlinkSync:(nullable AFStreamAudioSync *)downlinkSync
        downlinkEnabled:(BOOL)downlinkEnabled {
  [self stopAndClearCallbacks:NO];
  if (_rtCtx == NULL) {
    return NO;
  }
  if ([AVAudioApplication sharedInstance].recordPermission != AVAudioApplicationRecordPermissionGranted) {
    return NO;
  }
  OpusEncoder *enc = af_mic_create_opus_encoder();
  if (enc == NULL) {
    return NO;
  }
  dispatch_source_t sig = dispatch_source_create(DISPATCH_SOURCE_TYPE_DATA_OR, 0u, 0u, _micQueue);
  if (sig == nil) {
    opus_encoder_destroy(enc);
    return NO;
  }
  __weak __typeof__(self) weakSelf = self;
  dispatch_source_set_event_handler(sig, ^{
    __strong __typeof__(weakSelf) strongSelf = weakSelf;
    if (strongSelf != nil) {
      [strongSelf drainRingOnQueue];
    }
  });

  af_mic_ring_reset(_rtCtx);
  _downlinkAudioSync = downlinkSync;
  _rtCtx->downlinkSync = (downlinkSync != nil) ? downlinkSync.rawSync : NULL;
  bool enableDown = downlinkEnabled && (_rtCtx->downlinkSync != NULL);
  atomic_store_explicit(&_rtCtx->playbackEnabled, enableDown, memory_order_release);
  _rtCtx->signalSource = (__bridge void *)sig;
  _signalSource = sig;

  dispatch_sync(_micQueue, ^{
    self->_encoder = enc;
    af_mic_dsp_reset(&self->_dsp);
    self->_discontNext = YES;
    self->_opusBlock = [onOpus copy];
    self->_pcmBlock = [onPcm copy];
  });

  dispatch_resume(sig);

  OSStatus vpioErr = noErr;
  BOOL started = [self startUnitWithVoiceProcessing:YES outErr:&vpioErr];
  if (!started) {
    NSLog(@"[AFStreamMicCapture] VoiceProcessingIO start failed err=%d; falling back to RemoteIO",
          (int)vpioErr);
    atomic_store_explicit(&_rtCtx->playbackEnabled, false, memory_order_release);
    af_mic_ring_reset(_rtCtx);
    OSStatus rioErr = noErr;
    started = [self startUnitWithVoiceProcessing:NO outErr:&rioErr];
    if (!started) {
      NSLog(@"[AFStreamMicCapture] RemoteIO fallback start failed err=%d", (int)rioErr);
      [self stopAndClearCallbacks:NO];
      return NO;
    }
  }

  _running = YES;
  AVAudioSession *s = [AVAudioSession sharedInstance];
  BOOL duplexDown = _usingVoiceProcessing &&
      atomic_load_explicit(&_rtCtx->playbackEnabled, memory_order_acquire) &&
      (_rtCtx->downlinkSync != NULL);
  NSLog(@"[AFStreamMicCapture] started vpio=%d duplex_down=%d bus0_ch=%u sr=%.0f ioBuf=%.1fms in=%@ out=%@ bitrate=%d",
        _usingVoiceProcessing ? 1 : 0,
        duplexDown ? 1 : 0,
        (unsigned int)_rtCtx->bus0Channels,
        s.sampleRate,
        s.IOBufferDuration * 1000.0,
        s.currentRoute.inputs.firstObject.portType ?: @"none",
        s.currentRoute.outputs.firstObject.portType ?: @"none",
        (int)kAFMicOpusBitrate);
  return YES;
}

- (void)stopAndClearCallbacks:(BOOL)clearCallbacks {
  _running = NO;
  _usingVoiceProcessing = NO;
  if (_rtCtx != NULL) {
    atomic_store_explicit(&_rtCtx->playbackEnabled, false, memory_order_release);
    atomic_store_explicit(&_rtCtx->running, false, memory_order_release);
    AudioComponentInstance unit = _rtCtx->unit;
    if (unit != NULL) {
      af_mic_dispose_io_unit(unit, _unitInitialized);
      _unitInitialized = NO;
      _rtCtx->unit = NULL;
    }
    _rtCtx->downlinkSync = NULL;
    _rtCtx->bus0Channels = 0u;
    _rtCtx->signalSource = NULL;
  }
  _downlinkAudioSync = nil;
  if (_signalSource != nil) {
    dispatch_source_cancel(_signalSource);
    _signalSource = nil;
  }
  dispatch_sync(_micQueue, ^{
    if (self->_encoder != NULL) {
      opus_encoder_destroy(self->_encoder);
      self->_encoder = NULL;
    }
    af_mic_dsp_reset(&self->_dsp);
    self->_discontNext = NO;
    if (self->_rtCtx != NULL) {
      af_mic_ring_reset(self->_rtCtx);
    }
    if (clearCallbacks) {
      self->_opusBlock = nil;
      self->_pcmBlock = nil;
    }
  });
}

- (void)drainRingOnQueue {
  af_mic_rt_ctx_t *ctx = _rtCtx;
  if (ctx == NULL || !atomic_load_explicit(&ctx->running, memory_order_acquire)) {
    return;
  }
  if (atomic_exchange_explicit(&ctx->overflowed, false, memory_order_acq_rel)) {
    _discontNext = YES;
  }
  int16_t frameBuf[960];
  for (;;) {
    if (!atomic_load_explicit(&ctx->running, memory_order_acquire)) {
      break;
    }
    uint32_t r = atomic_load_explicit(&ctx->readPos, memory_order_relaxed);
    uint32_t w = atomic_load_explicit(&ctx->writePos, memory_order_acquire);
    uint32_t avail = w - r;
    if (avail < kAFMicFrameSamples) {
      break;
    }
    uint32_t idx = r & kAFMicRingMask;
    uint32_t first = kAFMicRingCap - idx;
    if (first > kAFMicFrameSamples) {
      first = kAFMicFrameSamples;
    }
    memcpy(frameBuf, &ctx->ring[idx], (size_t)first * sizeof(int16_t));
    if (kAFMicFrameSamples > first) {
      memcpy(&frameBuf[first], &ctx->ring[0],
             (size_t)(kAFMicFrameSamples - first) * sizeof(int16_t));
    }
    uint64_t lastUs = atomic_load_explicit(&ctx->lastWriteUs, memory_order_relaxed);
    uint32_t rem = avail - kAFMicFrameSamples;
    uint64_t ageUs = ((uint64_t)rem * 1000000ULL) / 48000ULL;
    uint64_t capUs = (lastUs > ageUs) ? (lastUs - ageUs) : lastUs;
    atomic_store_explicit(&ctx->readPos, r + kAFMicFrameSamples, memory_order_release);

    [self processFrameOnQueue:frameBuf captureUs:capUs];
  }
}

- (void)processFrameOnQueue:(int16_t *)frameBuf captureUs:(uint64_t)captureUs {
  af_mic_dsp_process_frame(&_dsp, frameBuf, kAFMicFrameSamples);
  if (_pcmBlock != nil) {
    _pcmBlock(frameBuf, kAFMicFrameSamples, captureUs);
  }
  if (_opusBlock != nil && _encoder != NULL) {
    uint8_t opusBuf[AF_DP_AUD_PAYLOAD_MAX];
    opus_int32 encLen = opus_encode(_encoder, frameBuf, (int)kAFMicFrameSamples,
                                    opusBuf, (opus_int32)sizeof(opusBuf));
    if (encLen > 0) {
      uint8_t flags = (uint8_t)(AF_AUD_FLAG_MONO |
                                (_discontNext ? AF_AUD_FLAG_DISCONTINUITY : 0u));
      _discontNext = NO;
      NSData *pkt = [NSData dataWithBytes:opusBuf length:(NSUInteger)encLen];
      _opusBlock(pkt, (uint16_t)kAFMicFrameSamples, 1u, captureUs, flags);
    }
  }
}

@end

#endif /* TARGET_OS_IPHONE */
