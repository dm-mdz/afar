/**
 ******************************************************************************
 * @file    AFStreamPlaybackUnit.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端独立下行 RemoteIO 播放音频单元实现（V2）。
 ******************************************************************************
 */

#import "AFStreamPlaybackUnit.h"

#if TARGET_OS_IPHONE

#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>

#include <math.h>
#include <string.h>
#include <time.h>

static const double kAFPlaybackSampleRate = 48000.0;

static OSStatus af_playback_render_cb(void *inRefCon,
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
  int16_t *outBuf = (int16_t *)ioData->mBuffers[0].mData;
  if (outBuf == NULL || inNumberFrames == 0u) {
    return noErr;
  }
  uint32_t maxFrames = ioData->mBuffers[0].mDataByteSize / 4u;
  uint32_t reqFrames = (inNumberFrames < maxFrames) ? inNumberFrames : maxFrames;
  af_aud_sync_t *sync = (af_aud_sync_t *)inRefCon;
  uint32_t active = 0u;
  if (sync == NULL) {
    memset(outBuf, 0, (size_t)reqFrames * 4u);
  } else {
    uint64_t nowUs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000ULL;
    active = af_aud_sync_pull_pcm(sync, outBuf, reqFrames, nowUs);
  }
  if (active == 0u && ioActionFlags != NULL) {
    *ioActionFlags |= kAudioUnitRenderAction_OutputIsSilence;
  }
  return noErr;
}

@interface AFStreamPlaybackUnit () {
  AFStreamAudioSync *_audioSync;
  AudioComponentInstance _audioUnit;
  BOOL _unitInitialized;
  BOOL _unitRunning;
}
@end

@implementation AFStreamPlaybackUnit

- (instancetype)initWithAudioSync:(AFStreamAudioSync *)audioSync {
  self = [super init];
  if (self != nil) {
    _audioSync = audioSync;
  }
  return self;
}

- (void)dealloc {
  [self disposeOnQueue];
}

- (BOOL)isRunning {
  return _unitRunning;
}

- (BOOL)hasUnit {
  return _audioUnit != NULL;
}

- (BOOL)ensureInitializedOnQueue {
  if (_audioUnit != NULL && _unitInitialized) {
    return YES;
  }
  [self disposeOnQueue];
  if (_audioSync == nil || _audioSync.rawSync == NULL) {
    return NO;
  }

  AudioComponentDescription desc = {
    .componentType = kAudioUnitType_Output,
    .componentSubType = kAudioUnitSubType_RemoteIO,
    .componentManufacturer = kAudioUnitManufacturer_Apple,
  };
  AudioComponent comp = AudioComponentFindNext(NULL, &desc);
  if (comp == NULL) {
    return NO;
  }
  OSStatus st = AudioComponentInstanceNew(comp, &_audioUnit);
  if (st != noErr || _audioUnit == NULL) {
    _audioUnit = NULL;
    return NO;
  }

  UInt32 enableOut = 1u;
  AudioStreamBasicDescription asbd = {
    .mSampleRate = kAFPlaybackSampleRate,
    .mFormatID = kAudioFormatLinearPCM,
    .mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked,
    .mFramesPerPacket = 1u,
    .mChannelsPerFrame = 2u,
    .mBitsPerChannel = 16u,
    .mBytesPerFrame = 4u,
    .mBytesPerPacket = 4u,
  };
  AURenderCallbackStruct cb = {
    .inputProc = af_playback_render_cb,
    .inputProcRefCon = _audioSync.rawSync,
  };
  UInt32 maxFrames = 4096u;

  st = AudioUnitSetProperty(_audioUnit, kAudioOutputUnitProperty_EnableIO,
                            kAudioUnitScope_Output, 0u, &enableOut, sizeof(enableOut));
  if (st == noErr) {
    st = AudioUnitSetProperty(_audioUnit, kAudioUnitProperty_StreamFormat,
                              kAudioUnitScope_Input, 0u, &asbd, sizeof(asbd));
  }
  if (st == noErr) {
    st = AudioUnitSetProperty(_audioUnit, kAudioUnitProperty_SetRenderCallback,
                              kAudioUnitScope_Input, 0u, &cb, sizeof(cb));
  }
  if (st == noErr) {
    (void)AudioUnitSetProperty(_audioUnit, kAudioUnitProperty_MaximumFramesPerSlice,
                               kAudioUnitScope_Global, 0u, &maxFrames, sizeof(maxFrames));
    st = AudioUnitInitialize(_audioUnit);
  }
  if (st != noErr) {
    NSLog(@"[AFStreamPlaybackUnit] RemoteIO setup/init failed err=%d", (int)st);
    [self disposeOnQueue];
    return NO;
  }
  _unitInitialized = YES;
  return YES;
}

- (OSStatus)startOnQueue {
  if (![self ensureInitializedOnQueue]) {
    return kAudio_ParamError;
  }
  [_audioSync reset];
  OSStatus st = AudioOutputUnitStart(_audioUnit);
  if (st == noErr) {
    _unitRunning = YES;
  }
  return st;
}

- (void)stopOnlyOnQueue {
  if (_unitRunning && _audioUnit != NULL) {
    (void)AudioOutputUnitStop(_audioUnit);
    _unitRunning = NO;
  }
}

- (void)disposeOnQueue {
  if (_audioUnit == NULL) {
    _unitInitialized = NO;
    _unitRunning = NO;
    return;
  }
  if (_unitRunning) {
    (void)AudioOutputUnitStop(_audioUnit);
    _unitRunning = NO;
  }
  if (_unitInitialized) {
    (void)AudioUnitUninitialize(_audioUnit);
    _unitInitialized = NO;
  }
  (void)AudioComponentInstanceDispose(_audioUnit);
  _audioUnit = NULL;
}

- (void)refreshOutputLatencyOnQueue {
  if (_audioSync == nil || _audioSync.rawSync == NULL) {
    return;
  }
  double latSec = [AVAudioSession sharedInstance].outputLatency;
  if (latSec < 0.0 || !isfinite(latSec)) {
    latSec = 0.0;
  }
  uint64_t latUs = (uint64_t)llround(latSec * 1000000.0);
  af_aud_sync_set_output_latency_us(_audioSync.rawSync, latUs);
}

@end

#endif /* TARGET_OS_IPHONE */
