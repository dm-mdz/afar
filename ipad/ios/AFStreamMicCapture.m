/**
 ******************************************************************************
 * @file    AFStreamMicCapture.m
 * @author  Afar_C
 * @version 2.0.0
 * @brief   iPad 端按需双单元（RemoteIO 原声 / VPIO EnableAGC=0）采麦与纯 CELT 上行编码实现（V2）。
 ******************************************************************************
 */

#import "AFStreamMicCapture.h"

#if TARGET_OS_IPHONE

#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>

#include "af_aud_udp.h"
#include <opus.h>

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
  /* V2: unified pure-CELT fullband passthrough (zero VoIP hp_cutoff / SILK lock). */
  OpusEncoder *enc = opus_encoder_create((opus_int32)kAFMicSampleRate, 1,
                                         OPUS_APPLICATION_AUDIO, &opusErr);
  if (enc == NULL || opusErr != OPUS_OK) {
    if (enc != NULL) {
      opus_encoder_destroy(enc);
    }
    return NULL;
  }
  (void)opus_encoder_ctl(enc, OPUS_SET_BITRATE(kAFMicOpusBitrate));
  (void)opus_encoder_ctl(enc, OPUS_SET_SIGNAL(OPUS_AUTO));
  (void)opus_encoder_ctl(enc, OPUS_SET_MAX_BANDWIDTH(OPUS_BANDWIDTH_FULLBAND));
  (void)opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(8));
  (void)opus_encoder_ctl(enc, OPUS_SET_DTX(0));
  (void)opus_encoder_ctl(enc, OPUS_SET_INBAND_FEC(0));
  (void)opus_encoder_ctl(enc, OPUS_SET_PACKET_LOSS_PERC(0));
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

static void af_mic_configure_vpio_properties(AudioComponentInstance unit, BOOL enableAgc) {
  UInt32 bypass = 0u;
  OSStatus st = AudioUnitSetProperty(unit, kAUVoiceIOProperty_BypassVoiceProcessing,
                                     kAudioUnitScope_Global, 0u, &bypass, sizeof(bypass));
  if (st != noErr) {
    NSLog(@"[AFStreamMicCapture] VPIO BypassVoiceProcessing=0 warn err=%d", (int)st);
  }

  /* V2: EnableAGC=0 for both VpioSpeakerAec and VpioVoiceDenoise (prevent noise pumping). */
  UInt32 agcVal = enableAgc ? 1u : 0u;
  st = AudioUnitSetProperty(unit, kAUVoiceIOProperty_VoiceProcessingEnableAGC,
                            kAudioUnitScope_Global, 0u, &agcVal, sizeof(agcVal));
  if (st != noErr) {
    NSLog(@"[AFStreamMicCapture] VPIO EnableAGC=%u warn err=%d", (unsigned int)agcVal, (int)st);
  }

  /* kAUVoiceIOProperty_MuteOutput mutes the processed uplink (0 = unmuted).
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

static OSStatus af_mic_configure_bus0(AudioComponentInstance unit,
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
                                         AFStreamMicCaptureMode unitMode,
                                         bool preferStereoBus0) {
  bool useVpio = AFMicCaptureModeUsesVpio(unitMode) ? true : false;
  bool enableBus0 = AFMicCaptureModeHandlesBus0(unitMode) ? true : false;

  UInt32 enableIn = 1u;
  OSStatus st = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_EnableIO,
                                     kAudioUnitScope_Input, 1u, &enableIn, sizeof(enableIn));
  if (st != noErr) {
    return st;
  }
  UInt32 enableOut = enableBus0 ? 1u : 0u;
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
  if (enableBus0) {
    st = af_mic_configure_bus0(unit, ctx, preferStereoBus0);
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
  if (st == noErr && useVpio) {
    af_mic_configure_vpio_properties(unit, AFMicCaptureModeEnablesVpioAgc(unitMode));
  }
  return st;
}

static AudioComponentInstance af_mic_create_io_unit(af_mic_rt_ctx_t *ctx,
                                                    AFStreamMicCaptureMode unitMode,
                                                    bool preferStereoBus0,
                                                    OSStatus *outErr) {
  bool useVpio = AFMicCaptureModeUsesVpio(unitMode) ? true : false;
  AudioComponentDescription desc;
  memset(&desc, 0, sizeof(desc));
  desc.componentType = kAudioUnitType_Output;
  desc.componentSubType = useVpio
      ? kAudioUnitSubType_VoiceProcessingIO
      : kAudioUnitSubType_RemoteIO;
  desc.componentManufacturer = kAudioUnitManufacturer_Apple;

  AudioComponent comp = AudioComponentFindNext(NULL, &desc);
  AudioComponentInstance unit = NULL;
  OSStatus st = (comp != NULL) ? AudioComponentInstanceNew(comp, &unit) : kAudio_ParamError;
  if (st == noErr && unit != NULL) {
    st = af_mic_configure_io_unit(unit, ctx, unitMode, preferStereoBus0);
    if (st == noErr) {
      st = AudioUnitInitialize(unit);
    }
    if (st != noErr) {
      ctx->bus0Channels = 0u;
      (void)AudioComponentInstanceDispose(unit);
      unit = NULL;
    }
  }
  if (outErr != NULL) {
    *outErr = st;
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
  AFStreamMicCaptureMode _requestedMode;
  AFStreamMicCaptureMode _captureMode;
  BOOL _running;
  BOOL _discontNext;
  OpusEncoder *_encoder;
  _Atomic uint64_t _framesEncoded;
  _Atomic uint64_t _discontSent;
  AFStreamMicOpusBlock _opusBlock;
  AFStreamMicPcmBlock _pcmBlock;
}
@end

@implementation AFStreamMicCapture

- (instancetype)init {
  self = [super init];
  if (self != nil) {
    _micQueue = dispatch_queue_create("com.afar.stream.audio.mic", DISPATCH_QUEUE_SERIAL);
    atomic_init(&_framesEncoded, 0ULL);
    atomic_init(&_discontSent, 0ULL);
    _rtCtx = (af_mic_rt_ctx_t *)calloc(1u, sizeof(af_mic_rt_ctx_t));
    if (_rtCtx != NULL) {
      atomic_init(&_rtCtx->running, false);
      atomic_init(&_rtCtx->playbackEnabled, false);
      atomic_init(&_rtCtx->overflowed, false);
      atomic_init(&_rtCtx->writePos, 0u);
      atomic_init(&_rtCtx->readPos, 0u);
      atomic_init(&_rtCtx->lastWriteUs, 0ULL);
    }
    _requestedMode = AFStreamMicModeNone;
    _captureMode = AFStreamMicModeNone;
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

- (AFStreamMicCaptureMode)requestedMode {
  return _requestedMode;
}

- (AFStreamMicCaptureMode)captureMode {
  return _captureMode;
}

- (BOOL)isUsingVoiceProcessing {
  return _running && AFMicCaptureModeUsesVpio(_captureMode);
}

- (BOOL)handlesDownlinkPlayback {
  return _running &&
         AFMicCaptureModeHandlesBus0(_captureMode) &&
         (_rtCtx != NULL) &&
         (_rtCtx->bus0Channels > 0u);
}

- (uint32_t)bus0Channels {
  return (_rtCtx != NULL && _running && AFMicCaptureModeHandlesBus0(_captureMode))
      ? _rtCtx->bus0Channels
      : 0u;
}

- (void)setDownlinkPlaybackEnabled:(BOOL)enabled {
  if (_rtCtx == NULL) {
    return;
  }
  bool active = enabled && _running &&
                AFMicCaptureModeHandlesBus0(_captureMode) &&
                (_rtCtx->bus0Channels > 0u) &&
                (_rtCtx->downlinkSync != NULL);
  atomic_store_explicit(&_rtCtx->playbackEnabled, active, memory_order_release);
}

- (BOOL)tryStartUnitForMode:(AFStreamMicCaptureMode)unitMode
           preferStereoBus0:(BOOL)preferStereoBus0
                     outErr:(OSStatus *)outErr {
  OSStatus err = noErr;
  AudioComponentInstance unit = af_mic_create_io_unit(_rtCtx,
                                                      unitMode,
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
    _rtCtx->bus0Channels = 0u;
    _unitInitialized = NO;
    if (outErr != NULL) {
      *outErr = st;
    }
    return NO;
  }
  _captureMode = unitMode;
  if (outErr != NULL) {
    *outErr = noErr;
  }
  return YES;
}

- (BOOL)startDuplexUnitForMode:(AFStreamMicCaptureMode)unitMode outErr:(OSStatus *)outErr {
  OSStatus err = noErr;
  if ([self tryStartUnitForMode:unitMode preferStereoBus0:YES outErr:&err]) {
    if (outErr != NULL) {
      *outErr = noErr;
    }
    return YES;
  }
  NSLog(@"[AFStreamMicCapture] %s stereo Bus0 failed err=%d; retrying mono Bus0",
        AFMicCaptureModeCName(unitMode), (int)err);
  af_mic_ring_reset(_rtCtx);
  return [self tryStartUnitForMode:unitMode preferStereoBus0:NO outErr:outErr];
}

- (BOOL)startUnitCascadeForMode:(AFStreamMicCaptureMode)mode outErr:(OSStatus *)outErr {
  OSStatus err = noErr;
  if (AFMicCaptureModeUsesVpio(mode)) {
    if ([self startDuplexUnitForMode:mode outErr:&err]) {
      return YES;
    }
    NSLog(@"[AFStreamMicCapture] VPIO (%s) failed err=%d; falling back to RemoteIO full-duplex",
          AFMicCaptureModeCName(mode), (int)err);
    af_mic_ring_reset(_rtCtx);
  }
  if (AFMicCaptureModeHandlesBus0(mode)) {
    if ([self startDuplexUnitForMode:AFStreamMicModeRawFullDuplex outErr:&err]) {
      return YES;
    }
    NSLog(@"[AFStreamMicCapture] RemoteIO full-duplex failed err=%d; falling back to input-only",
          (int)err);
    af_mic_ring_reset(_rtCtx);
  }
  if (mode != AFStreamMicModeNone) {
    atomic_store_explicit(&_rtCtx->playbackEnabled, false, memory_order_release);
    return [self tryStartUnitForMode:AFStreamMicModeRawInputOnly
                    preferStereoBus0:NO
                              outErr:outErr];
  }
  if (outErr != NULL) {
    *outErr = kAudio_ParamError;
  }
  return NO;
}

- (BOOL)startWithMode:(AFStreamMicCaptureMode)mode
               onOpus:(nullable AFStreamMicOpusBlock)onOpus
                onPcm:(nullable AFStreamMicPcmBlock)onPcm
         downlinkSync:(nullable AFStreamAudioSync *)downlinkSync
      downlinkEnabled:(BOOL)downlinkEnabled {
  [self stopAndClearCallbacks:NO];
  if (_rtCtx == NULL || mode == AFStreamMicModeNone) {
    return NO;
  }
  if ([AVAudioApplication sharedInstance].recordPermission !=
      AVAudioApplicationRecordPermissionGranted) {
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
  _requestedMode = mode;
  _captureMode = AFStreamMicModeNone;
  _downlinkAudioSync = downlinkSync;
  _rtCtx->downlinkSync = (downlinkSync != nil) ? downlinkSync.rawSync : NULL;
  bool enableDown = downlinkEnabled && AFMicCaptureModeHandlesBus0(mode) &&
                    (_rtCtx->downlinkSync != NULL);
  atomic_store_explicit(&_rtCtx->playbackEnabled, enableDown, memory_order_release);
  _rtCtx->signalSource = (__bridge void *)sig;
  _signalSource = sig;

  dispatch_sync(_micQueue, ^{
    self->_encoder = enc;
    self->_discontNext = YES;
    atomic_store_explicit(&self->_framesEncoded, 0ULL, memory_order_relaxed);
    atomic_store_explicit(&self->_discontSent, 0ULL, memory_order_relaxed);
    self->_opusBlock = [onOpus copy];
    self->_pcmBlock = [onPcm copy];
  });

  dispatch_resume(sig);

  OSStatus startErr = noErr;
  if (![self startUnitCascadeForMode:mode outErr:&startErr]) {
    NSLog(@"[AFStreamMicCapture] start failed req=%s err=%d",
          AFMicCaptureModeCName(mode), (int)startErr);
    [self stopAndClearCallbacks:NO];
    return NO;
  }

  _running = YES;
  if (!self.handlesDownlinkPlayback) {
    atomic_store_explicit(&_rtCtx->playbackEnabled, false, memory_order_release);
  }
  AVAudioSession *s = [AVAudioSession sharedInstance];
  const char *unitName = AFMicCaptureModeUsesVpio(_captureMode) ? "vpio" : "remoteio";
  unsigned int agcFlag = AFMicCaptureModeEnablesVpioAgc(_captureMode) ? 1u : 0u;
  NSLog(@"[AFStreamMicCapture] started req=%s mode=%s unit=%s bus0_ch=%u agc=%u dsp=raw "
        @"sr=%.0f ioBuf=%.1fms in=%@ out=%@ sessMode=%@ opts=0x%lx opus=AUDIO/%d",
        AFMicCaptureModeCName(_requestedMode),
        AFMicCaptureModeCName(_captureMode),
        unitName,
        (unsigned int)_rtCtx->bus0Channels,
        agcFlag,
        s.sampleRate,
        s.IOBufferDuration * 1000.0,
        s.currentRoute.inputs.firstObject.portType ?: @"none",
        s.currentRoute.outputs.firstObject.portType ?: @"none",
        s.mode,
        (unsigned long)s.categoryOptions,
        (int)kAFMicOpusBitrate);
  return YES;
}

- (void)stopAndClearCallbacks:(BOOL)clearCallbacks {
  BOOL wasRunning = _running;
  AFStreamMicCaptureMode prevReq = _requestedMode;
  AFStreamMicCaptureMode prevMode = _captureMode;
  _running = NO;
  _requestedMode = AFStreamMicModeNone;
  _captureMode = AFStreamMicModeNone;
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
    self->_discontNext = NO;
    if (self->_rtCtx != NULL) {
      af_mic_ring_reset(self->_rtCtx);
    }
    if (clearCallbacks) {
      self->_opusBlock = nil;
      self->_pcmBlock = nil;
    }
  });
  if (wasRunning) {
    uint64_t frames = atomic_load_explicit(&_framesEncoded, memory_order_relaxed);
    uint64_t discont = atomic_load_explicit(&_discontSent, memory_order_relaxed);
    NSLog(@"[AFStreamMicCapture] stopped req=%s mode=%s frames=%llu discont=%llu",
          AFMicCaptureModeCName(prevReq),
          AFMicCaptureModeCName(prevMode),
          (unsigned long long)frames,
          (unsigned long long)discont);
  }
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
  if (_pcmBlock != nil) {
    _pcmBlock(frameBuf, kAFMicFrameSamples, captureUs);
  }
  if (_opusBlock != nil && _encoder != NULL) {
    uint8_t opusBuf[AF_DP_AUD_PAYLOAD_MAX];
    opus_int32 encLen = opus_encode(_encoder, frameBuf, (int)kAFMicFrameSamples,
                                    opusBuf, (opus_int32)sizeof(opusBuf));
    if (encLen > 0) {
      BOOL sentDiscont = _discontNext;
      uint8_t flags = (uint8_t)(AF_AUD_FLAG_MONO |
                                (sentDiscont ? AF_AUD_FLAG_DISCONTINUITY : 0u));
      _discontNext = NO;
      atomic_fetch_add_explicit(&_framesEncoded, 1ULL, memory_order_relaxed);
      if (sentDiscont) {
        atomic_fetch_add_explicit(&_discontSent, 1ULL, memory_order_relaxed);
      }
      NSData *pkt = [NSData dataWithBytes:opusBuf length:(NSUInteger)encLen];
      _opusBlock(pkt, (uint16_t)kAFMicFrameSamples, 1u, captureUs, flags);
    }
  }
}

@end

#endif /* TARGET_OS_IPHONE */
