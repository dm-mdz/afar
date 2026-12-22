/**
 ******************************************************************************
 * @file    AFStreamAudioEngine.m
 * @author  Afar_C
 * @version 2.0.0
 * @brief   iPad 端异步串行生命周期 AVAudioSession + 按需双单元采集 / 独立下行播放协调实现（V2）。
 ******************************************************************************
 */

#import "AFStreamAudioEngine.h"

#if TARGET_OS_IPHONE

#import <AVFoundation/AVFoundation.h>

#import "AFStreamMicCapture.h"
#import "AFStreamPlaybackUnit.h"

#include <stdatomic.h>
#include <time.h>

static const double kAFAudioSampleRate = 48000.0;
static const NSTimeInterval kAFAudioPreferredBufferSec = 0.010;

static uint64_t af_audio_mono_ms(void) {
  return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000ULL;
}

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

@interface AFStreamAudioEngine () {
  dispatch_queue_t _lifecycleQueue;
  AFStreamAudioSync *_audioSync;
  AFStreamPlaybackUnit *_playbackUnit;
  BOOL _sessionActivated;
  BOOL _desiredPlaying;
  BOOL _interruptedWhilePlaying;
  BOOL _stopped;
  NSArray *_sessionObservers;

  BOOL _micUplinkDesired;
  BOOL _micUplinkRunning;
  BOOL _duplexDownlinkRunning;
  AFStreamMicUserMode _micUserMode;
  AFStreamMicCaptureMode _lastNotifiedEffectiveMode;
  BOOL _lastNotifiedBuiltInAcoustic;
  AFStreamMicCapture *_micCapture;
  AFStreamMicOpusBlock _micOpusBlock;
  uint64_t _lastMicStartMonoMs;
  NSArray<NSString *> *_lastMicOutputPorts;
  uint64_t _stormWindowStartMs;
  uint32_t _stormCountInWindow;
  AFStreamMicCaptureMode _lastStormRebuildMode;
  uint32_t _routeLogCount;

  _Atomic BOOL _isPlayingAtomic;
  _Atomic BOOL _isMicUplinkActiveAtomic;
  _Atomic NSInteger _effectiveMicCaptureModeAtomic;
  _Atomic BOOL _effectiveRouteIsBuiltInAcousticAtomic;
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
    _playbackUnit = [[AFStreamPlaybackUnit alloc] initWithAudioSync:audioSync];
    _lastNotifiedBuiltInAcoustic = YES;
    atomic_init(&_preferHighQualityBluetoothAtomic, YES);
    atomic_init(&_isPlayingAtomic, NO);
    atomic_init(&_isMicUplinkActiveAtomic, NO);
    atomic_init(&_effectiveMicCaptureModeAtomic, (NSInteger)AFStreamMicModeNone);
    atomic_init(&_effectiveRouteIsBuiltInAcousticAtomic, YES);
    atomic_init(&_stoppedAtomic, NO);
    atomic_init(&_lifecycleGen, 0ULL);
    _micCapture = [[AFStreamMicCapture alloc] init];
    __weak __typeof__(self) weakSelf = self;
    dispatch_async(_lifecycleQueue, ^{
      __strong __typeof__(weakSelf) s = weakSelf;
      if (s != nil && !s->_stopped && !atomic_load_explicit(&s->_stoppedAtomic, memory_order_acquire)) {
        [s registerSessionObserversOnQueue];
      }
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

- (AFStreamMicCaptureMode)effectiveMicCaptureMode {
  return (AFStreamMicCaptureMode)atomic_load_explicit(&_effectiveMicCaptureModeAtomic,
                                                      memory_order_acquire);
}

- (BOOL)effectiveRouteIsBuiltInAcoustic {
  return atomic_load_explicit(&_effectiveRouteIsBuiltInAcousticAtomic, memory_order_acquire);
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
                 micUserMode:(AFStreamMicUserMode)micUserMode
                      onOpus:(nullable AFStreamMicOpusBlock)onOpus
                  completion:(nullable AFStreamAudioApplyCompletion)completion {
  AFStreamMicUserMode safeMode = AFSanitizeMicUserMode((NSInteger)micUserMode);
  AFStreamMicOpusBlock copiedOpus = [onOpus copy];
  AFStreamAudioApplyCompletion copiedCompletion = [completion copy];
  [self enqueueLifecycleWork:^(AFStreamAudioEngine *s, uint64_t gen) {
    AFStreamAudioMicResult micRes = [s applyDesiredPlayback:playbackEnabled
                                                 micEnabled:micEnabled
                                                micUserMode:safeMode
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
  return _stopped ||
         atomic_load_explicit(&_stoppedAtomic, memory_order_acquire) ||
         atomic_load_explicit(&_lifecycleGen, memory_order_acquire) != gen;
}

- (BOOL)isPlaybackActiveOnQueue {
  return _playbackUnit.isRunning || _duplexDownlinkRunning;
}

- (NSArray<NSString *> *)currentOutputPortTypesOnQueue {
  NSMutableArray<NSString *> *types = [NSMutableArray array];
  for (AVAudioSessionPortDescription *desc in [AVAudioSession sharedInstance].currentRoute.outputs) {
    if (desc.portType.length > 0u) {
      [types addObject:desc.portType];
    }
  }
  return types;
}

- (AFStreamMicCaptureMode)desiredMicModeOnQueue {
  NSArray<NSString *> *ports = [self currentOutputPortTypesOnQueue];
  return AFResolveMicCaptureMode(_micUplinkDesired, _desiredPlaying, ports, _micUserMode);
}

- (void)syncAtomicStateOnQueue {
  BOOL playing = [self isPlaybackActiveOnQueue];
  AFStreamMicCaptureMode effMode = _micUplinkRunning
      ? _micCapture.captureMode
      : AFStreamMicModeNone;
  BOOL builtIn = AFRouteHasBuiltInAcousticOutput([self currentOutputPortTypesOnQueue]);
  atomic_store_explicit(&_isPlayingAtomic, playing, memory_order_release);
  atomic_store_explicit(&_isMicUplinkActiveAtomic, _micUplinkRunning, memory_order_release);
  atomic_store_explicit(&_effectiveMicCaptureModeAtomic, (NSInteger)effMode, memory_order_release);
  atomic_store_explicit(&_effectiveRouteIsBuiltInAcousticAtomic, builtIn, memory_order_release);

  if (effMode != _lastNotifiedEffectiveMode || builtIn != _lastNotifiedBuiltInAcoustic) {
    _lastNotifiedEffectiveMode = effMode;
    _lastNotifiedBuiltInAcoustic = builtIn;
    void (^cb)(AFStreamMicCaptureMode) = self.onEffectiveMicModeChanged;
    if (cb != nil && !_stopped) {
      dispatch_async(dispatch_get_main_queue(), ^{
        cb(effMode);
      });
    }
  }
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
                                   micUserMode:(AFStreamMicUserMode)micUserMode
                                        onOpus:(nullable AFStreamMicOpusBlock)onOpus
                                           gen:(uint64_t)gen {
  AFStreamAudioMicResult micRes = AFStreamAudioMicResultDisabled;
  BOOL wantMic = [self resolveDesiredMic:micEnabled outResult:&micRes];
  _desiredPlaying = playbackEnabled && (_audioSync != nil && _audioSync.rawSync != NULL);
  _micUserMode = AFSanitizeMicUserMode((NSInteger)micUserMode);
  [self resetMicStormBreakerOnQueue];

  if (!wantMic) {
    [self applyPlaybackOnlyOnQueueWithGen:gen];
  } else {
    micRes = [self applyWithMicOnQueue:onOpus gen:gen];
  }
  [self syncAtomicStateOnQueue];
  return micRes;
}

- (void)applyPlaybackOnlyOnQueueWithGen:(uint64_t)gen {
  if (!_desiredPlaying && !_micUplinkDesired && !_micUplinkRunning &&
      !_sessionActivated && !_playbackUnit.hasUnit) {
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
      [_playbackUnit disposeOnQueue];
      [self deactivateSessionToPlaybackOnQueue];
    } else {
      _interruptedWhilePlaying = NO;
      [_playbackUnit stopOnlyOnQueue];
    }
    return;
  }
  if (wasMicOrPlayAndRecord || ![self isSessionCategoryActiveOnQueue:session]) {
    [_playbackUnit disposeOnQueue];
  }
  [self ensurePlaybackRunningOnQueueWithGen:gen];
}

- (void)applyDuplexDownlinkEnabledOnQueue:(BOOL)enabled {
  BOOL wantDown = enabled && (_audioSync != nil && _audioSync.rawSync != NULL);
  if (wantDown) {
    if (!_duplexDownlinkRunning) {
      [_audioSync reset];
      [_micCapture setDownlinkPlaybackEnabled:YES];
      _duplexDownlinkRunning = YES;
    }
    [_playbackUnit refreshOutputLatencyOnQueue];
  } else {
    [_micCapture setDownlinkPlaybackEnabled:NO];
    _duplexDownlinkRunning = NO;
  }
  _interruptedWhilePlaying = NO;
}

- (AFStreamAudioMicResult)applyWithMicOnQueue:(nullable AFStreamMicOpusBlock)onOpus
                                          gen:(uint64_t)gen {
  AVAudioSession *session = [AVAudioSession sharedInstance];
  BOOL micAlreadyAlive = _micUplinkRunning && _micCapture.isRunning;
  _micUplinkDesired = YES;
  BOOL catActive = [self isSessionCategoryActiveOnQueue:session];

  /* Invariant 1: always activate PlayAndRecord session before reading currentRoute.outputs. */
  if (!catActive) {
    [_playbackUnit disposeOnQueue];
    if (![self configureAndActivateSessionOnQueue]) {
      return [self handleMicStartFailureOnQueueWithGen:gen];
    }
    if ([self isStaleOrStoppedGen:gen]) {
      return AFStreamAudioMicResultDisabled;
    }
  }

  AFStreamMicCaptureMode targetMode = [self desiredMicModeOnQueue];
  /* Invariant 2: compare against requestedMode (NEVER captureMode) to prevent fallback loops. */
  BOOL modeMatches = (_micCapture.requestedMode == targetMode);

  if (!micAlreadyAlive || !catActive || !modeMatches) {
    _micOpusBlock = [onOpus copy];
    [_playbackUnit disposeOnQueue];
    if (![self startMicCaptureOnQueueWithMode:targetMode]) {
      return [self handleMicStartFailureOnQueueWithGen:gen];
    }
    if ([self isStaleOrStoppedGen:gen]) {
      return AFStreamAudioMicResultDisabled;
    }
  } else if (onOpus != nil) {
    _micOpusBlock = [onOpus copy];
  }

  if (_micCapture.handlesDownlinkPlayback) {
    [_playbackUnit disposeOnQueue];
    [self applyDuplexDownlinkEnabledOnQueue:_desiredPlaying];
  } else if (_desiredPlaying) {
    [self ensurePlaybackRunningOnQueueWithGen:gen];
  } else {
    _interruptedWhilePlaying = NO;
    [_playbackUnit stopOnlyOnQueue];
  }
  return AFStreamAudioMicResultActive;
}

- (AFStreamAudioMicResult)handleMicStartFailureOnQueueWithGen:(uint64_t)gen {
  _micUplinkDesired = NO;
  [self teardownMicCaptureOnQueue:YES];
  if ([self isStaleOrStoppedGen:gen]) {
    return AFStreamAudioMicResultStartFailed;
  }
  [_playbackUnit disposeOnQueue];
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
  [self resetMicStormBreakerOnQueue];
  [self teardownMicCaptureOnQueue:YES];
  [_playbackUnit disposeOnQueue];
  [self deactivateSessionToPlaybackOnQueue];
  [self syncAtomicStateOnQueue];
}

- (void)stopPlaybackOnQueue {
  if (_stopped) {
    return;
  }
  _stopped = YES;
  self.onEffectiveMicModeChanged = nil;
  [self removeSessionObserversOnQueue];
  [self pauseAllOnQueue];
}

- (void)ensurePlaybackRunningOnQueueWithGen:(uint64_t)gen {
  if (!_desiredPlaying || _audioSync == nil || _audioSync.rawSync == NULL ||
      [self isStaleOrStoppedGen:gen]) {
    return;
  }
  if (_micUplinkRunning && _micCapture.handlesDownlinkPlayback) {
    [_playbackUnit disposeOnQueue];
    [self applyDuplexDownlinkEnabledOnQueue:YES];
    return;
  }
  if (_playbackUnit.isRunning &&
      [self isSessionCategoryActiveOnQueue:[AVAudioSession sharedInstance]]) {
    [_playbackUnit refreshOutputLatencyOnQueue];
    return;
  }
  if (![self configureAndActivateSessionOnQueue] || [self isStaleOrStoppedGen:gen]) {
    return;
  }
  OSStatus st = [_playbackUnit startOnQueue];
  if (st != noErr) {
    NSLog(@"[AFStreamAudioEngine] playback start err=%d; retrying with fresh RemoteIO", (int)st);
    [_playbackUnit disposeOnQueue];
    _sessionActivated = NO;
    if ([self isStaleOrStoppedGen:gen] || ![self configureAndActivateSessionOnQueue]) {
      return;
    }
    st = [_playbackUnit startOnQueue];
    if (st != noErr) {
      NSLog(@"[AFStreamAudioEngine] playback retry failed err=%d", (int)st);
      return;
    }
  }
  if ([self isStaleOrStoppedGen:gen]) {
    [_playbackUnit disposeOnQueue];
    return;
  }
  _interruptedWhilePlaying = NO;
  [_playbackUnit refreshOutputLatencyOnQueue];
  AVAudioSession *s = [AVAudioSession sharedInstance];
  NSLog(@"[AFStreamAudioEngine] playback started cat=%@ mode=%@ sr=%.0f mic=%d out=%@",
        s.category, s.mode, s.sampleRate, _micUplinkRunning ? 1 : 0,
        s.currentRoute.outputs.firstObject.portType ?: @"none");
}

- (void)rebuildActivePipelineOnQueueWithForceRestart:(BOOL)forceRestart {
  uint64_t gen = atomic_load_explicit(&_lifecycleGen, memory_order_acquire);
  if (_micUplinkDesired) {
    BOOL micAlive = _micUplinkRunning && _micCapture.isRunning;
    if (![self isSessionCategoryActiveOnQueue:[AVAudioSession sharedInstance]]) {
      [_playbackUnit disposeOnQueue];
      if (![self configureAndActivateSessionOnQueue]) {
        return;
      }
    }
    AFStreamMicCaptureMode targetMode = [self desiredMicModeOnQueue];
    BOOL modeMatches = (_micCapture.requestedMode == targetMode);
    if (!micAlive || forceRestart || !modeMatches) {
      [_playbackUnit disposeOnQueue];
      (void)[self startMicCaptureOnQueueWithMode:targetMode];
    }
    if (_micUplinkRunning && _micCapture.handlesDownlinkPlayback) {
      [_playbackUnit disposeOnQueue];
      [self applyDuplexDownlinkEnabledOnQueue:_desiredPlaying];
      return;
    }
  }
  if (_desiredPlaying) {
    if (forceRestart) {
      [_playbackUnit disposeOnQueue];
    }
    [self ensurePlaybackRunningOnQueueWithGen:gen];
  } else {
    _interruptedWhilePlaying = NO;
    [_playbackUnit stopOnlyOnQueue];
  }
}

#pragma mark - AVAudioSession & Mic Capture Setup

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

- (BOOL)isSessionCategoryActiveOnQueue:(AVAudioSession *)session {
  return _sessionActivated &&
         [session.category isEqualToString:[self desiredCategoryOnQueue]];
}

- (BOOL)isSessionConfiguredOnQueue:(AVAudioSession *)session {
  AVAudioSessionCategoryOptions wantOpts = [self desiredSessionOptionsOnQueue];
  return [self isSessionCategoryActiveOnQueue:session] &&
         ((session.categoryOptions & wantOpts) == wantOpts);
}

- (void)resetMicStormBreakerOnQueue {
  _stormWindowStartMs = 0ULL;
  _stormCountInWindow = 0u;
  _lastStormRebuildMode = AFStreamMicModeNone;
}

- (BOOL)configureAndActivateSessionOnQueue {
  AVAudioSession *session = [AVAudioSession sharedInstance];
  NSError *err = nil;
  if (![self isSessionConfiguredOnQueue:session]) {
    AVAudioSessionCategory targetCat = [self desiredCategoryOnQueue];
    AVAudioSessionCategoryOptions targetOpts = [self desiredSessionOptionsOnQueue];
    /* ModeDefault preserves 48kHz stereo speaker/A2DP + ADC gain. */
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
    NSLog(@"[AFStreamAudioEngine] session active cat=%@ mode=%@ opts=0x%lx(want=0x%lx) sr=%.0f out=%@",
          session.category, session.mode,
          (unsigned long)session.categoryOptions, (unsigned long)targetOpts,
          session.sampleRate,
          session.currentRoute.outputs.firstObject.portType ?: @"none");
  }
  [_playbackUnit refreshOutputLatencyOnQueue];
  return YES;
}

- (void)deactivateSessionToPlaybackOnQueue {
  AVAudioSession *session = [AVAudioSession sharedInstance];
  NSError *err = nil;
  BOOL wasActivated = _sessionActivated;
  _sessionActivated = NO;
  if (wasActivated || [session.category isEqualToString:AVAudioSessionCategoryPlayAndRecord]) {
    (void)[session setCategory:AVAudioSessionCategoryPlayback mode:AVAudioSessionModeDefault options:0 error:&err];
  }
  if (wasActivated) {
    (void)[session setActive:NO withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation error:&err];
  }
}

- (BOOL)startMicCaptureOnQueueWithMode:(AFStreamMicCaptureMode)mode {
  if (_micCapture == nil || mode == AFStreamMicModeNone) {
    return NO;
  }
  BOOL wantDuplexDown = _desiredPlaying && (_audioSync != nil && _audioSync.rawSync != NULL);
  if (wantDuplexDown) {
    [_audioSync reset];
  }
  BOOL ok = [_micCapture startWithMode:mode
                                onOpus:_micOpusBlock
                                 onPcm:nil
                          downlinkSync:_audioSync
                       downlinkEnabled:wantDuplexDown];
  _micUplinkRunning = ok;
  if (ok) {
    _lastMicStartMonoMs = af_audio_mono_ms();
    _lastMicOutputPorts = [self currentOutputPortTypesOnQueue];
  }
  _duplexDownlinkRunning = ok && _micCapture.handlesDownlinkPlayback && wantDuplexDown;
  if (_duplexDownlinkRunning) {
    _interruptedWhilePlaying = NO;
    [_playbackUnit refreshOutputLatencyOnQueue];
  }
  return ok;
}

- (void)teardownMicCaptureOnQueue:(BOOL)clearCallbacks {
  _micUplinkRunning = NO;
  _duplexDownlinkRunning = NO;
  [_micCapture stopAndClearCallbacks:clearCallbacks];
  if (clearCallbacks) {
    _micOpusBlock = nil;
  }
}

#pragma mark - Audio Session Interruptions & Route Changes

- (id)observeSessionNotification:(NSNotificationName)name
                         handler:(void (^)(AFStreamAudioEngine *s, NSNotification *note))handler {
  __weak __typeof__(self) weakSelf = self;
  return [[NSNotificationCenter defaultCenter] addObserverForName:name
                                                           object:[AVAudioSession sharedInstance]
                                                            queue:nil
                                                       usingBlock:^(NSNotification *note) {
    __strong __typeof__(weakSelf) s = weakSelf;
    if (s == nil || atomic_load_explicit(&s->_stoppedAtomic, memory_order_acquire)) {
      return;
    }
    dispatch_async(s->_lifecycleQueue, ^{ handler(s, note); });
  }];
}

- (void)registerSessionObserversOnQueue {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  id intr = [self observeSessionNotification:AVAudioSessionInterruptionNotification
                                     handler:^(AFStreamAudioEngine *s, NSNotification *n) { [s handleInterruptionOnQueue:n]; }];
#pragma clang diagnostic pop
  id route = [self observeSessionNotification:AVAudioSessionRouteChangeNotification
                                      handler:^(AFStreamAudioEngine *s, NSNotification *n) { [s handleRouteChangeOnQueue:n]; }];
  id reset = [self observeSessionNotification:AVAudioSessionMediaServicesWereResetNotification
                                      handler:^(AFStreamAudioEngine *s, NSNotification *n) { (void)n; [s handleMediaServicesResetOnQueue]; }];
  _sessionObservers = @[intr, route, reset];
}

- (void)removeSessionObserversOnQueue {
  for (id obs in _sessionObservers) {
    [[NSNotificationCenter defaultCenter] removeObserver:obs];
  }
  _sessionObservers = nil;
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
- (void)handleInterruptionOnQueue:(NSNotification *)note {
  NSNumber *typeNum = note.userInfo[AVAudioSessionInterruptionTypeKey];
  if (_stopped || ![typeNum isKindOfClass:[NSNumber class]]) {
    return;
  }
  AVAudioSessionInterruptionType type =
      (AVAudioSessionInterruptionType)[typeNum unsignedIntegerValue];
  if (type == AVAudioSessionInterruptionTypeBegan) {
    _sessionActivated = NO;
    _interruptedWhilePlaying = _interruptedWhilePlaying || [self isPlaybackActiveOnQueue];
    [_playbackUnit stopOnlyOnQueue];
    if (_micUplinkRunning) {
      [self teardownMicCaptureOnQueue:NO];
    }
    [self syncAtomicStateOnQueue];
  } else if (type == AVAudioSessionInterruptionTypeEnded) {
    _sessionActivated = NO;
    [self resetMicStormBreakerOnQueue];
    BOOL wasInterrupted = _interruptedWhilePlaying;
    _interruptedWhilePlaying = NO;
    if (_micUplinkDesired || (_desiredPlaying && wasInterrupted)) {
      [self rebuildActivePipelineOnQueueWithForceRestart:YES];
    }
    [self syncAtomicStateOnQueue];
  }
}
#pragma clang diagnostic pop

- (void)handleMicRouteChangeOnQueue:(AVAudioSessionRouteChangeReason)reason
                            session:(AVAudioSession *)session {
  BOOL isPhys = (reason == AVAudioSessionRouteChangeReasonOldDeviceUnavailable ||
                 reason == AVAudioSessionRouteChangeReasonNewDeviceAvailable);
  BOOL micAlive = _micUplinkRunning && _micCapture.isRunning;
  BOOL catOk = [self isSessionCategoryActiveOnQueue:session];
  NSArray<NSString *> *ports = [self currentOutputPortTypesOnQueue];
  AFStreamMicCaptureMode reqMode = _micCapture.requestedMode;
  AFStreamMicCaptureMode wantMode =
      AFResolveMicCaptureMode(YES, _desiredPlaying, ports, _micUserMode);
  const char *action = "skip_same_mode";
  BOOL doRebuild = NO;
  BOOL stormSuppressed = NO;

  if (!isPhys && micAlive && ports.count == 0u) {
    wantMode = reqMode;
    action = "skip_empty_route";
  } else if (AFShouldRebuildMicForRouteChange(reqMode, wantMode, micAlive, !isPhys, catOk)) {
    uint64_t nowMs = af_audio_mono_ms();
    if (!isPhys && micAlive && catOk && reqMode == wantMode && (nowMs - _lastMicStartMonoMs) < 500ULL) {
      action = "skip_same_mode";
    } else if (isPhys && micAlive && catOk && reqMode == wantMode &&
               !AFRouteOutputPortsChanged(_lastMicOutputPorts, ports)) {
      action = "skip_same_mode";
    } else if (AFShouldSuppressMicRebuildStorm(nowMs, &_stormWindowStartMs, &_stormCountInWindow,
                                               _lastStormRebuildMode, wantMode)) {
      stormSuppressed = YES;
      action = "suppress_storm";
    } else {
      _lastStormRebuildMode = wantMode;
      doRebuild = YES;
      action = "rebuild";
    }
  }

  if (doRebuild || stormSuppressed || _routeLogCount < 5u) {
    _routeLogCount += 1u;
    NSLog(@"[AFStreamAudioEngine] routeChange reason=%lu phys=%d alive=%d catOk=%d "
          @"req=%s want=%s sessMode=%@ opts=0x%lx out=%@ -> %s",
          (unsigned long)reason, isPhys ? 1 : 0, micAlive ? 1 : 0, catOk ? 1 : 0,
          AFMicCaptureModeCName(reqMode), AFMicCaptureModeCName(wantMode),
          session.mode, (unsigned long)session.categoryOptions,
          ports.firstObject ?: @"none", action);
  }
  if (doRebuild) {
    [self rebuildActivePipelineOnQueueWithForceRestart:YES];
  } else if (_desiredPlaying && ![self isPlaybackActiveOnQueue]) {
    [self rebuildActivePipelineOnQueueWithForceRestart:NO];
  }
  [self syncAtomicStateOnQueue];
}

- (void)handleRouteChangeOnQueue:(NSNotification *)note {
  if (_stopped) {
    return;
  }
  NSNumber *reasonNum = note.userInfo[AVAudioSessionRouteChangeReasonKey];
  AVAudioSessionRouteChangeReason reason = [reasonNum isKindOfClass:[NSNumber class]]
      ? (AVAudioSessionRouteChangeReason)[reasonNum unsignedIntegerValue]
      : AVAudioSessionRouteChangeReasonUnknown;
  [_playbackUnit refreshOutputLatencyOnQueue];
  if ((!_desiredPlaying && !_micUplinkDesired) || _interruptedWhilePlaying) {
    [self syncAtomicStateOnQueue];
    return;
  }
  AVAudioSession *session = [AVAudioSession sharedInstance];
  if (_micUplinkDesired) {
    [self handleMicRouteChangeOnQueue:reason session:session];
    return;
  }
  BOOL catOk = [self isSessionCategoryActiveOnQueue:session];
  BOOL isPhys = (reason == AVAudioSessionRouteChangeReasonOldDeviceUnavailable ||
                 reason == AVAudioSessionRouteChangeReasonNewDeviceAvailable);
  BOOL playingAlive = [self isPlaybackActiveOnQueue];
  if (!isPhys && (!_desiredPlaying || playingAlive) && catOk) {
    [self syncAtomicStateOnQueue];
    return;
  }
  if ((_desiredPlaying && !playingAlive) || isPhys) {
    [self rebuildActivePipelineOnQueueWithForceRestart:isPhys];
    [self syncAtomicStateOnQueue];
  }
}

- (void)handleMediaServicesResetOnQueue {
  if (_stopped) {
    return;
  }
  NSLog(@"[AFStreamAudioEngine] media services reset; rebuilding audio pipeline");
  [self resetMicStormBreakerOnQueue];
  [self teardownMicCaptureOnQueue:NO];
  [_playbackUnit disposeOnQueue];
  _sessionActivated = NO;
  if (!_interruptedWhilePlaying) {
    [self rebuildActivePipelineOnQueueWithForceRestart:YES];
  }
  [self syncAtomicStateOnQueue];
}

@end

#endif /* TARGET_OS_IPHONE */
