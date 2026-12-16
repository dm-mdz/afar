/**
 ******************************************************************************
 * @file    AFStreamAudioEngine.m
 * @author  Afar_C
 * @version 1.4.0
 * @brief   iPad 端异步串行生命周期 AVAudioSession + 单 VoiceProcessingIO 全双工 / RemoteIO 外放协调实现。
 ******************************************************************************
 */

#import "AFStreamAudioEngine.h"

#if TARGET_OS_IPHONE

#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>

#import "AFStreamMicCapture.h"

#include <math.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>

static const double kAFAudioSampleRate = 48000.0;
static const NSTimeInterval kAFAudioPreferredBufferSec = 0.010;

static dispatch_queue_t AFStreamAudioLifecycleQueue(void) {
  static dispatch_queue_t sQueue = nil;
  static dispatch_once_t onceToken;
  dispatch_once(&onceToken, ^{
    dispatch_queue_attr_t attr = dispatch_queue_attr_make_with_qos_class(
        DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0);
    sQueue = dispatch_queue_create("com.afar.stream.audio.lifecycle", attr);
  });
  return sQueue;
}

static OSStatus af_audio_render_cb(void *inRefCon,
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

@interface AFStreamAudioEngine () {
  dispatch_queue_t _lifecycleQueue;
  AFStreamAudioSync *_audioSync;
  AudioComponentInstance _audioUnit;
  BOOL _unitInitialized;
  BOOL _unitRunning;
  BOOL _sessionActivated;
  BOOL _desiredPlaying;
  BOOL _interruptedWhilePlaying;
  BOOL _stopped;
  NSArray *_sessionObservers;

  BOOL _micUplinkDesired;
  BOOL _micUplinkRunning;
  BOOL _vpioDownlinkRunning;
  AFStreamMicCapture *_micCapture;
  AFStreamMicOpusBlock _micOpusBlock;

  _Atomic BOOL _isPlayingAtomic;
  _Atomic BOOL _isMicUplinkActiveAtomic;
  _Atomic BOOL _stoppedAtomic;
  _Atomic BOOL _preferHighQualityBluetoothAtomic;
  _Atomic uint64_t _lifecycleGen;
}
@end

@implementation AFStreamAudioEngine

- (instancetype)initWithAudioSync:(AFStreamAudioSync *)audioSync {
  self = [super init];
  if (self != nil) {
    _lifecycleQueue = AFStreamAudioLifecycleQueue();
    _audioSync = audioSync;
    atomic_init(&_preferHighQualityBluetoothAtomic, YES);
    atomic_init(&_isPlayingAtomic, NO);
    atomic_init(&_isMicUplinkActiveAtomic, NO);
    atomic_init(&_stoppedAtomic, NO);
    atomic_init(&_lifecycleGen, 0ULL);
    _micCapture = [[AFStreamMicCapture alloc] init];
    __weak __typeof__(self) weakSelf = self;
    dispatch_async(_lifecycleQueue, ^{
      __strong __typeof__(weakSelf) s = weakSelf;
      if (s == nil || s->_stopped ||
          atomic_load_explicit(&s->_stoppedAtomic, memory_order_acquire)) {
        return;
      }
      [s registerSessionObserversOnQueue];
    });
  }
  return self;
}

- (void)dealloc {
  atomic_store_explicit(&_stoppedAtomic, YES, memory_order_release);
  if (!_stopped) {
    [self stopPlaybackOnQueue];
  }
}

- (BOOL)isPlaying {
  return atomic_load_explicit(&_isPlayingAtomic, memory_order_acquire);
}

- (BOOL)isMicUplinkActive {
  return atomic_load_explicit(&_isMicUplinkActiveAtomic, memory_order_acquire);
}

- (BOOL)preferHighQualityBluetooth {
  return atomic_load_explicit(&_preferHighQualityBluetoothAtomic, memory_order_acquire);
}

- (void)setPreferHighQualityBluetooth:(BOOL)preferHighQualityBluetooth {
  atomic_store_explicit(&_preferHighQualityBluetoothAtomic,
                        preferHighQualityBluetooth,
                        memory_order_release);
}

#pragma mark - Public Async Lifecycle

- (void)enqueueLifecycleWork:(void (^)(AFStreamAudioEngine *s, uint64_t gen))work {
  if (atomic_load_explicit(&_stoppedAtomic, memory_order_acquire)) {
    return;
  }
  uint64_t gen = atomic_fetch_add_explicit(&_lifecycleGen, 1ULL, memory_order_acq_rel) + 1ULL;
  __weak __typeof__(self) weakSelf = self;
  dispatch_async(_lifecycleQueue, ^{
    __strong __typeof__(weakSelf) s = weakSelf;
    if (s == nil || [s isStaleOrStoppedGen:gen]) {
      return;
    }
    work(s, gen);
  });
}

- (void)applyPlaybackEnabled:(BOOL)playbackEnabled
            micUplinkEnabled:(BOOL)micEnabled
                      onOpus:(nullable AFStreamMicOpusBlock)onOpus
                  completion:(nullable AFStreamAudioApplyCompletion)completion {
  AFStreamMicOpusBlock copiedOpus = [onOpus copy];
  AFStreamAudioApplyCompletion copiedCompletion = [completion copy];
  [self enqueueLifecycleWork:^(AFStreamAudioEngine *s, uint64_t gen) {
    AFStreamAudioMicResult micRes = [s applyDesiredPlayback:playbackEnabled
                                                 micEnabled:micEnabled
                                                     onOpus:copiedOpus
                                                        gen:gen];
    if (copiedCompletion != nil && ![s isStaleOrStoppedGen:gen]) {
      BOOL playing = [s isPlaybackActiveOnQueue];
      dispatch_async(dispatch_get_main_queue(), ^{
        copiedCompletion(playing, micRes);
      });
    }
  }];
}

- (void)pauseAll {
  [self enqueueLifecycleWork:^(AFStreamAudioEngine *s, uint64_t gen) {
    (void)gen;
    [s pauseAllOnQueue];
  }];
}

- (void)stopPlayback {
  BOOL alreadyStopped = atomic_exchange_explicit(&_stoppedAtomic, YES, memory_order_acq_rel);
  atomic_fetch_add_explicit(&_lifecycleGen, 1ULL, memory_order_acq_rel);
  if (alreadyStopped) {
    return;
  }
  /* Strongly capture self so AudioUnit teardown always completes before dealloc. */
  dispatch_async(_lifecycleQueue, ^{
    [self stopPlaybackOnQueue];
  });
}

#pragma mark - Queue-Confined Lifecycle State Machine

- (BOOL)isStaleOrStoppedGen:(uint64_t)gen {
  if (_stopped || atomic_load_explicit(&_stoppedAtomic, memory_order_acquire)) {
    return YES;
  }
  return atomic_load_explicit(&_lifecycleGen, memory_order_acquire) != gen;
}

- (BOOL)isPlaybackActiveOnQueue {
  return _unitRunning || _vpioDownlinkRunning;
}

- (void)syncAtomicStateOnQueue {
  atomic_store_explicit(&_isPlayingAtomic, [self isPlaybackActiveOnQueue], memory_order_release);
  atomic_store_explicit(&_isMicUplinkActiveAtomic, _micUplinkRunning, memory_order_release);
}

- (BOOL)resolveDesiredMic:(BOOL)micEnabled outResult:(AFStreamAudioMicResult *)outResult {
  if (!micEnabled) {
    *outResult = AFStreamAudioMicResultDisabled;
    return NO;
  }
  AVAudioApplicationRecordPermission perm = [AVAudioApplication sharedInstance].recordPermission;
  if (perm == AVAudioApplicationRecordPermissionGranted) {
    *outResult = AFStreamAudioMicResultActive;
    return YES;
  }
  if (perm == AVAudioApplicationRecordPermissionUndetermined) {
    *outResult = AFStreamAudioMicResultPermissionUndetermined;
    return NO;
  }
  NSLog(@"[AFStreamAudioEngine] mic uplink refused: recordPermission=%ld", (long)perm);
  *outResult = AFStreamAudioMicResultPermissionDenied;
  return NO;
}

- (AFStreamAudioMicResult)applyDesiredPlayback:(BOOL)playbackEnabled
                                    micEnabled:(BOOL)micEnabled
                                        onOpus:(nullable AFStreamMicOpusBlock)onOpus
                                           gen:(uint64_t)gen {
  AFStreamAudioMicResult micRes = AFStreamAudioMicResultDisabled;
  BOOL wantMic = [self resolveDesiredMic:micEnabled outResult:&micRes];
  _desiredPlaying = playbackEnabled && (_audioSync != nil && _audioSync.rawSync != NULL);

  if (!wantMic) {
    [self applyPlaybackOnlyOnQueueWithGen:gen];
    [self syncAtomicStateOnQueue];
    return micRes;
  }
  AFStreamAudioMicResult res = [self applyWithMicOnQueue:onOpus gen:gen];
  [self syncAtomicStateOnQueue];
  return res;
}

- (void)applyPlaybackOnlyOnQueueWithGen:(uint64_t)gen {
  if (!_desiredPlaying && !_micUplinkDesired && !_micUplinkRunning &&
      !_sessionActivated && _audioUnit == NULL) {
    return;
  }
  AVAudioSession *session = [AVAudioSession sharedInstance];
  BOOL wasMicOrPlayAndRecord = _micUplinkDesired || _micUplinkRunning ||
      (_sessionActivated &&
       [session.category isEqualToString:AVAudioSessionCategoryPlayAndRecord]);
  _micUplinkDesired = NO;
  [self teardownMicCaptureOnQueue:YES];
  if ([self isStaleOrStoppedGen:gen]) {
    return;
  }
  if (!_desiredPlaying) {
    if (wasMicOrPlayAndRecord) {
      [self disposeAudioUnitOnQueue];
      [self deactivateSessionToPlaybackOnQueue];
    } else {
      [self stopPlaybackUnitOnlyOnQueue];
    }
    return;
  }
  if (wasMicOrPlayAndRecord || ![self isSessionMatchingDesiredOnQueue:session]) {
    [self disposeAudioUnitOnQueue];
  }
  [self ensurePlaybackRunningOnQueueWithGen:gen];
}

- (void)applyVpioDownlinkEnabledOnQueue:(BOOL)enabled {
  BOOL wantDown = enabled && (_audioSync != nil && _audioSync.rawSync != NULL);
  if (wantDown) {
    if (!_vpioDownlinkRunning) {
      [_audioSync reset];
      [_micCapture setDownlinkPlaybackEnabled:YES];
      _vpioDownlinkRunning = YES;
    }
    [self refreshOutputLatencyOnQueue];
  } else {
    [_micCapture setDownlinkPlaybackEnabled:NO];
    _vpioDownlinkRunning = NO;
  }
  _interruptedWhilePlaying = NO;
}

- (AFStreamAudioMicResult)applyWithMicOnQueue:(nullable AFStreamMicOpusBlock)onOpus
                                          gen:(uint64_t)gen {
  AVAudioSession *session = [AVAudioSession sharedInstance];
  BOOL micAlreadyAlive = _micUplinkRunning && _micCapture.isRunning;
  _micUplinkDesired = YES;
  BOOL sessionMatches = [self isSessionMatchingDesiredOnQueue:session];

  if (!micAlreadyAlive || !sessionMatches) {
    _micOpusBlock = [onOpus copy];
    /* Always tear down standalone RemoteIO before starting VPIO to prevent dual-unit ducking. */
    [self disposeAudioUnitOnQueue];
    if (![self configureAndActivateSessionOnQueue]) {
      return [self handleMicStartFailureOnQueueWithGen:gen];
    }
    if ([self isStaleOrStoppedGen:gen]) {
      return AFStreamAudioMicResultDisabled;
    }
    if (![self startMicCaptureOnQueue]) {
      return [self handleMicStartFailureOnQueueWithGen:gen];
    }
    if ([self isStaleOrStoppedGen:gen]) {
      return AFStreamAudioMicResultDisabled;
    }
  }

  if (_micCapture.handlesDownlinkPlayback) {
    [self disposeAudioUnitOnQueue];
    [self applyVpioDownlinkEnabledOnQueue:_desiredPlaying];
  } else if (_desiredPlaying) {
    [self ensurePlaybackRunningOnQueueWithGen:gen];
  } else {
    [self stopPlaybackUnitOnlyOnQueue];
  }
  return AFStreamAudioMicResultActive;
}

- (AFStreamAudioMicResult)handleMicStartFailureOnQueueWithGen:(uint64_t)gen {
  _micUplinkDesired = NO;
  [self teardownMicCaptureOnQueue:YES];
  if ([self isStaleOrStoppedGen:gen]) {
    return AFStreamAudioMicResultStartFailed;
  }
  [self disposeAudioUnitOnQueue];
  if (_desiredPlaying) {
    [self ensurePlaybackRunningOnQueueWithGen:gen];
  } else {
    [self deactivateSessionToPlaybackOnQueue];
  }
  return AFStreamAudioMicResultStartFailed;
}

- (void)pauseAllOnQueue {
  _desiredPlaying = NO;
  _interruptedWhilePlaying = NO;
  _micUplinkDesired = NO;
  [self teardownMicCaptureOnQueue:YES];
  [self disposeAudioUnitOnQueue];
  [self deactivateSessionToPlaybackOnQueue];
  [self syncAtomicStateOnQueue];
}

- (void)stopPlaybackOnQueue {
  if (_stopped) {
    return;
  }
  _stopped = YES;
  [self removeSessionObserversOnQueue];
  [self pauseAllOnQueue];
}

- (void)stopPlaybackUnitOnlyOnQueue {
  _interruptedWhilePlaying = NO;
  if (_unitRunning && _audioUnit != NULL) {
    (void)AudioOutputUnitStop(_audioUnit);
    _unitRunning = NO;
  }
}

- (void)ensurePlaybackRunningOnQueueWithGen:(uint64_t)gen {
  if (!_desiredPlaying || _audioSync == nil || _audioSync.rawSync == NULL ||
      [self isStaleOrStoppedGen:gen]) {
    return;
  }
  if (_micUplinkRunning && _micCapture.handlesDownlinkPlayback) {
    [self disposeAudioUnitOnQueue];
    [self applyVpioDownlinkEnabledOnQueue:YES];
    return;
  }
  if (_unitRunning && [self isSessionMatchingDesiredOnQueue:[AVAudioSession sharedInstance]]) {
    [self refreshOutputLatencyOnQueue];
    return;
  }
  if (![self configureAndActivateSessionOnQueue] || [self isStaleOrStoppedGen:gen]) {
    return;
  }
  if (![self ensureAudioUnitOnQueue]) {
    NSLog(@"[AFStreamAudioEngine] startPlayback failed: ensureAudioUnit");
    return;
  }
  if ([self isStaleOrStoppedGen:gen]) {
    [self disposeAudioUnitOnQueue];
    return;
  }
  [_audioSync reset];
  OSStatus st = AudioOutputUnitStart(_audioUnit);
  if (st != noErr) {
    NSLog(@"[AFStreamAudioEngine] AudioOutputUnitStart err=%d; retrying with fresh RemoteIO",
          (int)st);
    [self disposeAudioUnitOnQueue];
    _sessionActivated = NO;
    if ([self isStaleOrStoppedGen:gen] ||
        ![self configureAndActivateSessionOnQueue] ||
        ![self ensureAudioUnitOnQueue]) {
      return;
    }
    st = AudioOutputUnitStart(_audioUnit);
    if (st != noErr) {
      NSLog(@"[AFStreamAudioEngine] AudioOutputUnitStart retry failed err=%d", (int)st);
      return;
    }
  }
  _unitRunning = YES;
  _interruptedWhilePlaying = NO;
  [self refreshOutputLatencyOnQueue];
  AVAudioSession *s = [AVAudioSession sharedInstance];
  NSLog(@"[AFStreamAudioEngine] playback started cat=%@ mode=%@ sr=%.0f mic=%d out=%@",
        s.category, s.mode, s.sampleRate, _micUplinkRunning ? 1 : 0,
        s.currentRoute.outputs.firstObject.portType ?: @"none");
}

- (void)rebuildActivePipelineOnQueueWithForceRestart:(BOOL)forceRestart {
  uint64_t gen = atomic_load_explicit(&_lifecycleGen, memory_order_acquire);
  if (_micUplinkDesired) {
    BOOL micAlive = _micUplinkRunning && _micCapture.isRunning;
    if (!micAlive || forceRestart) {
      [self disposeAudioUnitOnQueue];
      if ([self configureAndActivateSessionOnQueue]) {
        (void)[self startMicCaptureOnQueue];
      }
    }
    if (_micUplinkRunning && _micCapture.handlesDownlinkPlayback) {
      [self disposeAudioUnitOnQueue];
      [self applyVpioDownlinkEnabledOnQueue:_desiredPlaying];
      return;
    }
  }
  if (_desiredPlaying) {
    if (forceRestart) {
      [self disposeAudioUnitOnQueue];
    }
    [self ensurePlaybackRunningOnQueueWithGen:gen];
  } else {
    [self stopPlaybackUnitOnlyOnQueue];
  }
}

#pragma mark - AVAudioSession & RemoteIO Setup

- (AVAudioSessionCategoryOptions)desiredSessionOptionsOnQueue {
  if (!_micUplinkDesired) {
    return 0;
  }
  AVAudioSessionCategoryOptions opts = AVAudioSessionCategoryOptionDefaultToSpeaker |
                                       AVAudioSessionCategoryOptionAllowBluetoothA2DP;
  if (!self.preferHighQualityBluetooth) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    opts |= AVAudioSessionCategoryOptionAllowBluetooth;
#pragma clang diagnostic pop
  }
  return opts;
}

- (AVAudioSessionCategory)desiredCategoryOnQueue {
  return _micUplinkDesired ? AVAudioSessionCategoryPlayAndRecord : AVAudioSessionCategoryPlayback;
}

- (BOOL)isSessionMatchingDesiredOnQueue:(AVAudioSession *)session {
  return _sessionActivated &&
         [session.category isEqualToString:[self desiredCategoryOnQueue]] &&
         [session.mode isEqualToString:AVAudioSessionModeDefault] &&
         session.categoryOptions == [self desiredSessionOptionsOnQueue];
}

- (BOOL)configureAndActivateSessionOnQueue {
  AVAudioSession *session = [AVAudioSession sharedInstance];
  NSError *err = nil;
  if (![self isSessionMatchingDesiredOnQueue:session]) {
    AVAudioSessionCategory targetCat = [self desiredCategoryOnQueue];
    AVAudioSessionCategoryOptions targetOpts = [self desiredSessionOptionsOnQueue];
    /* Default mode preserves 48kHz stereo speaker/A2DP playback alongside mic uplink. */
    if (![session setCategory:targetCat mode:AVAudioSessionModeDefault options:targetOpts error:&err]) {
      NSLog(@"[AFStreamAudioEngine] setCategory(%@) failed: %@", targetCat, err);
      return NO;
    }
    (void)[session setPreferredSampleRate:kAFAudioSampleRate error:&err];
    (void)[session setPreferredIOBufferDuration:kAFAudioPreferredBufferSec error:&err];
    if (![session setActive:YES error:&err]) {
      NSLog(@"[AFStreamAudioEngine] setActive(YES) failed: %@", err);
      return NO;
    }
    _sessionActivated = YES;
  }
  [self refreshOutputLatencyOnQueue];
  return YES;
}

- (void)deactivateSessionToPlaybackOnQueue {
  AVAudioSession *session = [AVAudioSession sharedInstance];
  NSError *err = nil;
  BOOL wasActivated = _sessionActivated;
  _sessionActivated = NO;
  if (wasActivated || [session.category isEqualToString:AVAudioSessionCategoryPlayAndRecord]) {
    (void)[session setCategory:AVAudioSessionCategoryPlayback
                          mode:AVAudioSessionModeDefault
                       options:0
                         error:&err];
  }
  if (wasActivated) {
    (void)[session setActive:NO
                 withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation
                       error:&err];
  }
}

- (BOOL)startMicCaptureOnQueue {
  if (_micCapture == nil) {
    return NO;
  }
  BOOL wantVpioDown = _desiredPlaying && (_audioSync != nil && _audioSync.rawSync != NULL);
  if (wantVpioDown) {
    [_audioSync reset];
  }
  BOOL ok = [_micCapture startWithOnOpus:_micOpusBlock
                                   onPcm:nil
                            downlinkSync:_audioSync
                         downlinkEnabled:wantVpioDown];
  _micUplinkRunning = ok;
  _vpioDownlinkRunning = ok && _micCapture.handlesDownlinkPlayback && wantVpioDown;
  if (_vpioDownlinkRunning) {
    _interruptedWhilePlaying = NO;
    [self refreshOutputLatencyOnQueue];
  }
  return ok;
}

- (void)teardownMicCaptureOnQueue:(BOOL)clearCallbacks {
  _micUplinkRunning = NO;
  _vpioDownlinkRunning = NO;
  [_micCapture stopAndClearCallbacks:clearCallbacks];
  if (clearCallbacks) {
    _micOpusBlock = nil;
  }
}

- (void)refreshOutputLatencyOnQueue {
  if (_audioSync == nil || _audioSync.rawSync == NULL) {
    return;
  }
  AVAudioSession *session = [AVAudioSession sharedInstance];
  double latSec = session.outputLatency;
  if (latSec < 0.0 || !isfinite(latSec)) {
    latSec = 0.0;
  }
  uint64_t latUs = (uint64_t)llround(latSec * 1000000.0);
  af_aud_sync_set_output_latency_us(_audioSync.rawSync, latUs);
}

- (BOOL)ensureAudioUnitOnQueue {
  if (_audioUnit != NULL && _unitInitialized) {
    return YES;
  }
  [self disposeAudioUnitOnQueue];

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
    .mSampleRate = kAFAudioSampleRate,
    .mFormatID = kAudioFormatLinearPCM,
    .mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked,
    .mFramesPerPacket = 1u,
    .mChannelsPerFrame = 2u,
    .mBitsPerChannel = 16u,
    .mBytesPerFrame = 4u,
    .mBytesPerPacket = 4u,
  };
  AURenderCallbackStruct cb = {
    .inputProc = af_audio_render_cb,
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
    NSLog(@"[AFStreamAudioEngine] RemoteIO setup/init failed err=%d", (int)st);
    [self disposeAudioUnitOnQueue];
    return NO;
  }
  _unitInitialized = YES;
  return YES;
}

- (void)disposeAudioUnitOnQueue {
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

#pragma mark - Audio Session Interruptions & Route Changes

- (id)observeSessionNotification:(NSNotificationName)name
                         handler:(void (^)(AFStreamAudioEngine *s, NSNotification *note))handler {
  NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
  AVAudioSession *session = [AVAudioSession sharedInstance];
  __weak __typeof__(self) weakSelf = self;
  return [nc addObserverForName:name
                         object:session
                          queue:nil
                     usingBlock:^(NSNotification *note) {
    __strong __typeof__(weakSelf) s = weakSelf;
    if (s == nil || atomic_load_explicit(&s->_stoppedAtomic, memory_order_acquire)) {
      return;
    }
    dispatch_async(s->_lifecycleQueue, ^{
      handler(s, note);
    });
  }];
}

- (void)registerSessionObserversOnQueue {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  id intr = [self observeSessionNotification:AVAudioSessionInterruptionNotification
                                     handler:^(AFStreamAudioEngine *s, NSNotification *n) {
    [s handleInterruptionOnQueue:n];
  }];
#pragma clang diagnostic pop
  id route = [self observeSessionNotification:AVAudioSessionRouteChangeNotification
                                      handler:^(AFStreamAudioEngine *s, NSNotification *n) {
    [s handleRouteChangeOnQueue:n];
  }];
  id reset = [self observeSessionNotification:AVAudioSessionMediaServicesWereResetNotification
                                      handler:^(AFStreamAudioEngine *s, NSNotification *n) {
    (void)n;
    [s handleMediaServicesResetOnQueue];
  }];
  _sessionObservers = @[intr, route, reset];
}

- (void)removeSessionObserversOnQueue {
  NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
  for (id obs in _sessionObservers) {
    [nc removeObserver:obs];
  }
  _sessionObservers = nil;
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
- (void)handleInterruptionOnQueue:(NSNotification *)note {
  if (_stopped) {
    return;
  }
  NSNumber *typeNum = note.userInfo[AVAudioSessionInterruptionTypeKey];
  if (![typeNum isKindOfClass:[NSNumber class]]) {
    return;
  }
  AVAudioSessionInterruptionType type =
      (AVAudioSessionInterruptionType)[typeNum unsignedIntegerValue];
  if (type == AVAudioSessionInterruptionTypeBegan) {
    _sessionActivated = NO;
    if ([self isPlaybackActiveOnQueue]) {
      _interruptedWhilePlaying = YES;
    }
    if (_unitRunning && _audioUnit != NULL) {
      (void)AudioOutputUnitStop(_audioUnit);
      _unitRunning = NO;
    }
    if (_micUplinkRunning) {
      [self teardownMicCaptureOnQueue:NO];
    }
    [self syncAtomicStateOnQueue];
    return;
  }
  if (type == AVAudioSessionInterruptionTypeEnded) {
    _sessionActivated = NO;
    BOOL wasInterrupted = _interruptedWhilePlaying;
    _interruptedWhilePlaying = NO;
    if (_micUplinkDesired || (_desiredPlaying && wasInterrupted)) {
      [self rebuildActivePipelineOnQueueWithForceRestart:YES];
    }
    [self syncAtomicStateOnQueue];
  }
}
#pragma clang diagnostic pop

- (void)handleRouteChangeOnQueue:(NSNotification *)note {
  if (_stopped) {
    return;
  }
  NSNumber *reasonNum = note.userInfo[AVAudioSessionRouteChangeReasonKey];
  AVAudioSessionRouteChangeReason reason = [reasonNum isKindOfClass:[NSNumber class]]
      ? (AVAudioSessionRouteChangeReason)[reasonNum unsignedIntegerValue]
      : AVAudioSessionRouteChangeReasonUnknown;
  [self refreshOutputLatencyOnQueue];
  if ((!_desiredPlaying && !_micUplinkDesired) || _interruptedWhilePlaying) {
    return;
  }
  BOOL micAlive = _micUplinkRunning && _micCapture.isRunning;
  BOOL playingAlive = [self isPlaybackActiveOnQueue];
  if (reason == AVAudioSessionRouteChangeReasonCategoryChange &&
      (!_desiredPlaying || playingAlive) &&
      (!_micUplinkDesired || micAlive) &&
      [self isSessionMatchingDesiredOnQueue:[AVAudioSession sharedInstance]]) {
    return;
  }
  BOOL routeSwitched = (reason == AVAudioSessionRouteChangeReasonOldDeviceUnavailable ||
                        reason == AVAudioSessionRouteChangeReasonNewDeviceAvailable ||
                        reason == AVAudioSessionRouteChangeReasonOverride ||
                        reason == AVAudioSessionRouteChangeReasonCategoryChange);
  BOOL needsRestart = (_desiredPlaying && !playingAlive) ||
                      (_micUplinkDesired && !micAlive) ||
                      routeSwitched;
  if (needsRestart) {
    [self rebuildActivePipelineOnQueueWithForceRestart:routeSwitched];
    [self syncAtomicStateOnQueue];
  }
}

- (void)handleMediaServicesResetOnQueue {
  if (_stopped) {
    return;
  }
  NSLog(@"[AFStreamAudioEngine] media services reset; rebuilding audio pipeline");
  [self teardownMicCaptureOnQueue:NO];
  [self disposeAudioUnitOnQueue];
  _sessionActivated = NO;
  if (!_interruptedWhilePlaying) {
    [self rebuildActivePipelineOnQueueWithForceRestart:YES];
  }
  [self syncAtomicStateOnQueue];
}

@end

#endif /* TARGET_OS_IPHONE */
