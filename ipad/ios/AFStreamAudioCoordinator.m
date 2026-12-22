/**
 ******************************************************************************
 * @file    AFStreamAudioCoordinator.m
 * @author  Afar_C
 * @version 1.1.0
 * @brief   iPad 直连音频下行播放、麦克风上行与异步单次生命周期协调器实现。
 ******************************************************************************
 */

#import "AFStreamAudioCoordinator.h"

#if TARGET_OS_IPHONE

#import <AVFoundation/AVFoundation.h>

#include <stdatomic.h>
#include <string.h>

#import "AFStreamAudioEngine.h"
#import "AFStreamAudioSync.h"
#import "Afar-Swift.h"

static NSString *AFAudioPrefKeyForMacId(NSString *macId) {
  return [NSString stringWithFormat:@"AFStreamAudioDownOn.%@",
          (macId.length > 0u) ? macId : @"default"];
}

@interface AFStreamAudioCoordinator () <AFStreamAudioCryptoDelegate> {
  _Atomic uint64_t _upTxPkts;
  _Atomic uint64_t _upTxBytes;
}
@property (nonatomic, strong) AFStreamSessionConfig *config;
@property (atomic, strong, nullable) AFStreamAudioSync *audioSync;
@property (atomic, strong, nullable) AFStreamAudioEngine *audioEngine;
@property (atomic, strong, nullable) AFStreamAudioCrypto *audioCrypto;
@property (nonatomic, assign, readwrite) BOOL userWantsAudioDown;
@property (nonatomic, assign, readwrite) BOOL userWantsAudioUp;
@property (nonatomic, assign, readwrite) BOOL audioDownActive;
@property (nonatomic, assign, readwrite) AFStreamMicUserMode micUserMode;
@property (nonatomic, assign) BOOL micPermissionRequestInFlight;
@property (nonatomic, assign) BOOL applyInFlight;
@property (atomic, assign) BOOL stopped;
@property (nonatomic, assign) NSUInteger micReqGen;
@property (nonatomic, assign) NSUInteger audioStateGen;
@end

@implementation AFStreamAudioCoordinator

- (instancetype)initWithConfig:(AFStreamSessionConfig *)config decoder:(AFStreamDecoder *)decoder {
  self = [super init];
  if (self != nil) {
    atomic_init(&_upTxPkts, 0ULL);
    atomic_init(&_upTxBytes, 0ULL);
    _config = config;
    _micUserMode = AFSanitizeMicUserMode(
        [[NSUserDefaults standardUserDefaults] integerForKey:kAFStreamMicUserModeDefaultsKey]);
    if (config.audioPort != 0u) {
      _userWantsAudioDown =
          [[NSUserDefaults standardUserDefaults] boolForKey:AFAudioPrefKeyForMacId(config.macId)];
      /* enable mic uplink by default only when host exposes a virtual mic sink and card setting is on. */
      _userWantsAudioUp = config.audioUpAvailable && config.micEnabled;
      AFStreamAudioSync *sync = [[AFStreamAudioSync alloc] init];
      _audioSync = sync;
      decoder.onVideoAnchor = ^(uint64_t hostCapUs, uint64_t localUs) {
        [sync setVideoAnchorHostUs:hostCapUs localUs:localUs];
      };
      AFStreamAudioEngine *engine = [[AFStreamAudioEngine alloc] initWithAudioSync:sync];
      __weak __typeof__(self) weakSelf = self;
      engine.onEffectiveMicModeChanged = ^(AFStreamMicCaptureMode mode) {
        (void)mode;
        __strong __typeof__(weakSelf) s = weakSelf;
        if (s == nil || s.stopped || s.isHostClosed) {
          return;
        }
        [s notifyAudioStateChangedOnMain];
      };
      _audioEngine = engine;
      /* Copy config BEFORE AFStreamCrypto.start clears its secrets. */
      AFStreamSessionConfig *audioCfg = [config copy];
      AFStreamAudioCrypto *ac = [[AFStreamAudioCrypto alloc] initWithConfig:audioCfg
                                                                  audioSync:sync
                                                                   delegate:self];
      ac.onUplinkStateChanged = ^(BOOL upActive, uint8_t statusCode) {
        __strong __typeof__(weakSelf) s = weakSelf;
        if (s == nil || s.stopped || s.isHostClosed) {
          return;
        }
        if (!upActive && statusCode == 2u && s.userWantsAudioUp) {
          s.micReqGen++;
          s.userWantsAudioUp = NO;
          s.config.micEnabled = NO;
          [s.audioCrypto setDesiredUpEnabled:NO];
          [s reconcileAudioEngineUserInitiatedMic:NO notifyOnMicSuccess:NO];
          [s notifyAudioStateChangedOnMain];
        }
      };
      _audioCrypto = ac;
    }
  }
  return self;
}

- (AFStreamMicCaptureMode)effectiveMicCaptureMode {
  AFStreamAudioEngine *engine = self.audioEngine;
  return (engine != nil) ? engine.effectiveMicCaptureMode : AFStreamMicModeNone;
}

- (BOOL)effectiveRouteIsBuiltInAcoustic {
  AFStreamAudioEngine *engine = self.audioEngine;
  return (engine != nil) ? engine.effectiveRouteIsBuiltInAcoustic : YES;
}

- (BOOL)isHostClosed {
  return (self.isHostClosedPredicate != nil) ? self.isHostClosedPredicate() : NO;
}

- (BOOL)canAudioBeActive {
  if (self.stopped) {
    return NO;
  }
  return (self.canAudioBeActivePredicate != nil)
      ? self.canAudioBeActivePredicate()
      : !self.isHostClosed;
}

- (void)runOnMainAsync:(dispatch_block_t)block {
  if ([NSThread isMainThread]) {
    block();
  } else {
    dispatch_async(dispatch_get_main_queue(), block);
  }
}

- (void)notifyAudioStateChangedOnMain {
  __weak __typeof__(self) weakSelf = self;
  [self runOnMainAsync:^{
    __strong __typeof__(weakSelf) s = weakSelf;
    if (s == nil || s.stopped || s.isHostClosed) {
      return;
    }
    if (s.onAudioStateChanged != nil) {
      s.onAudioStateChanged();
    }
  }];
}

- (void)emitBannerOnMain:(nullable NSString *)text autoHideSec:(NSTimeInterval)sec {
  if (text.length == 0u) {
    return;
  }
  NSString *copied = [text copy];
  __weak __typeof__(self) weakSelf = self;
  [self runOnMainAsync:^{
    __strong __typeof__(weakSelf) s = weakSelf;
    if (s == nil || s.stopped || s.isHostClosed) {
      return;
    }
    if (s.onShowBanner != nil) {
      s.onShowBanner(copied, sec);
    }
  }];
}

- (void)notifyMicStateChanged {
  BOOL micOn = self.userWantsAudioUp;
  __weak __typeof__(self) weakSelf = self;
  [self runOnMainAsync:^{
    __strong __typeof__(weakSelf) s = weakSelf;
    if (s == nil || s.stopped || s.isHostClosed) {
      return;
    }
    void (^micCb)(BOOL) = s.onSetMicEnabled;
    if (micCb != nil) {
      micCb(micOn);
    }
    if (s.onAudioStateChanged != nil) {
      s.onAudioStateChanged();
    }
  }];
}

- (void)deactivateMicUplinkWithBanner:(nullable NSString *)bannerText {
  self.userWantsAudioUp = NO;
  self.config.micEnabled = NO;
  [self.audioCrypto setDesiredUpEnabled:NO];
  [self emitBannerOnMain:bannerText autoHideSec:3.0];
  [self notifyMicStateChanged];
}

- (void)requestMicPermissionUserInitiated:(BOOL)userInitiated {
  if (self.micPermissionRequestInFlight || self.stopped) {
    return;
  }
  self.micPermissionRequestInFlight = YES;
  NSUInteger reqGen = ++self.micReqGen;
  __weak __typeof__(self) weakSelf = self;
  [AVAudioApplication requestRecordPermissionWithCompletionHandler:^(BOOL granted) {
    dispatch_async(dispatch_get_main_queue(), ^{
      __strong __typeof__(weakSelf) s = weakSelf;
      if (s == nil) {
        return;
      }
      s.micPermissionRequestInFlight = NO;
      if (s.stopped || s.isHostClosed || s.micReqGen != reqGen || !s.userWantsAudioUp) {
        return;
      }
      if (granted) {
        if (!s.canAudioBeActive) {
          return;
        }
        [s reconcileAudioEngineUserInitiatedMic:userInitiated notifyOnMicSuccess:YES];
      } else {
        [s deactivateMicUplinkWithBanner:nil];
      }
    });
  }];
}

- (void)handleApplyMicResult:(AFStreamAudioMicResult)micResult
               userInitiated:(BOOL)userInitiated
             notifyOnSuccess:(BOOL)notifyOnSuccess {
  BOOL zh = self.config.useChineseUI;
  switch (micResult) {
    case AFStreamAudioMicResultActive:
      if (!self.userWantsAudioUp || !self.canAudioBeActive) {
        return;
      }
      [self.audioCrypto setDesiredUpEnabled:YES];
      if (userInitiated || notifyOnSuccess) {
        [self notifyMicStateChanged];
      }
      break;
    case AFStreamAudioMicResultPermissionUndetermined:
      if (!self.userWantsAudioUp || !self.canAudioBeActive) {
        return;
      }
      [self requestMicPermissionUserInitiated:userInitiated];
      break;
    case AFStreamAudioMicResultPermissionDenied:
      if (self.userWantsAudioUp) {
        NSString *msg = userInitiated
            ? (zh ? @"麦克风权限未开启，请前往「设置 › 隐私与安全性 › 麦克风」中允许 Afar"
                  : @"Microphone permission denied — enable Afar in Settings › Privacy & Security › Microphone")
            : nil;
        [self deactivateMicUplinkWithBanner:msg];
      }
      break;
    case AFStreamAudioMicResultStartFailed:
      if (self.userWantsAudioUp) {
        NSString *msg = userInitiated
            ? (zh ? @"无法开启麦克风，请检查系统麦克风权限"
                  : @"Could not enable microphone — check permission")
            : nil;
        [self deactivateMicUplinkWithBanner:msg];
      }
      break;
    case AFStreamAudioMicResultDisabled:
    default:
      break;
  }
}

- (void)reconcileAudioEngineUserInitiatedMic:(BOOL)userInitiated
                          notifyOnMicSuccess:(BOOL)notifyOnSuccess {
  AFStreamAudioEngine *engine = self.audioEngine;
  if (engine == nil || self.stopped || !self.canAudioBeActive || self.config.audioPort == 0u) {
    return;
  }
  BOOL wantDown = self.userWantsAudioDown;
  BOOL wantUp = self.userWantsAudioUp && self.config.audioUpAvailable;
  NSUInteger reqGen = ++self.audioStateGen;
  self.applyInFlight = YES;

  __weak __typeof__(self) weakSelf = self;
  AFStreamMicOpusBlock opusBlock = wantUp
      ? ^(NSData *pkt, uint16_t smps, uint8_t ch, uint64_t capUs, uint8_t flags) {
          __strong __typeof__(weakSelf) strongSelf = weakSelf;
          if (strongSelf == nil) {
            return;
          }
          atomic_fetch_add_explicit(&strongSelf->_upTxPkts, 1ULL, memory_order_relaxed);
          atomic_fetch_add_explicit(&strongSelf->_upTxBytes, (uint64_t)pkt.length, memory_order_relaxed);
          [strongSelf.audioCrypto sendUplinkOpusPacket:pkt
                                           sampleCount:smps
                                              channels:ch
                                             captureUs:capUs
                                                 flags:flags];
        }
      : nil;

  [engine applyPlaybackEnabled:wantDown
              micUplinkEnabled:wantUp
                   micUserMode:self.micUserMode
                        onOpus:opusBlock
                    completion:^(BOOL playbackActive, AFStreamAudioMicResult micResult) {
    (void)playbackActive;
    __strong __typeof__(weakSelf) s = weakSelf;
    if (s == nil || s.stopped || s.isHostClosed || s.audioStateGen != reqGen) {
      return;
    }
    s.applyInFlight = NO;
    [s handleApplyMicResult:micResult
              userInitiated:userInitiated
            notifyOnSuccess:notifyOnSuccess];
  }];
}

- (void)startIfAvailable {
  AFStreamAudioCrypto *ac = self.audioCrypto;
  if (ac == nil || self.stopped) {
    return;
  }
  if (self.userWantsAudioDown) {
    [ac setDesiredDownEnabled:YES];
    if (!self.config.audioDownAvailable &&
        [self.config.audioErr isEqualToString:@"no_output_device"]) {
      BOOL zh = self.config.useChineseUI;
      [self emitBannerOnMain:(zh ? @"主机当前无可用音频输出设备，接入后自动恢复"
                                 : @"Host has no audio output device — will resume when connected")
                 autoHideSec:3.0];
    }
  }
  [self reconcileAudioEngineUserInitiatedMic:NO notifyOnMicSuccess:NO];
  [ac start];
}

- (void)pauseForInactive {
  if (self.stopped) {
    return;
  }
  self.audioStateGen++;
  self.applyInFlight = NO;
  [self.audioCrypto setAppBackgroundPaused:YES];
  [self.audioEngine pauseAll];
}

- (void)resumeForForeground {
  if (self.stopped) {
    return;
  }
  [self.audioCrypto setAppBackgroundPaused:NO];
  if (self.userWantsAudioDown && self.config.audioPort != 0u) {
    [self.audioSync reset];
  }
  [self reconcileAudioEngineUserInitiatedMic:NO notifyOnMicSuccess:NO];
}

- (void)stopAndReset {
  BOOL wasStopped = self.stopped;
  self.stopped = YES;
  if (!wasStopped && self.config.audioPort != 0u) {
    af_aud_sync_stats_t st;
    memset(&st, 0, sizeof(st));
    AFStreamAudioSync *sync = self.audioSync;
    if (sync != nil) {
      st = [sync statsSnapshot];
    }
    uint64_t upPkts = atomic_load_explicit(&_upTxPkts, memory_order_relaxed);
    uint64_t upBytes = atomic_load_explicit(&_upTxBytes, memory_order_relaxed);
    NSLog(@"[AFAudio] stop down_want=%d up_want=%d down_ok=%llu fec=%llu plc=%llu "
          @"sil=%llu drop=%llu disc=%llu jit=%u off_us=%lld up_pkts=%llu up_bytes=%llu",
          self.userWantsAudioDown ? 1 : 0, self.userWantsAudioUp ? 1 : 0,
          (unsigned long long)st.frames_ok, (unsigned long long)st.frames_fec,
          (unsigned long long)st.frames_plc, (unsigned long long)st.frames_silence,
          (unsigned long long)st.frames_dropped, (unsigned long long)st.discontinuity_fades,
          st.jitter_depth, (long long)st.ewma_offset_us,
          (unsigned long long)upPkts, (unsigned long long)upBytes);
  }
  self.micReqGen++;
  self.audioStateGen++;
  self.applyInFlight = NO;
  self.micPermissionRequestInFlight = NO;
  [self.audioCrypto stop];
  self.audioEngine.onEffectiveMicModeChanged = nil;
  [self.audioEngine stopPlayback];
  [self.audioSync reset];
  self.onSetMicEnabled = nil;
}

- (void)applyComputerAudioDownEnabled:(BOOL)enabled {
  if (self.stopped || self.isHostClosed || self.config.audioPort == 0u) {
    return;
  }
  self.userWantsAudioDown = enabled;
  [[NSUserDefaults standardUserDefaults] setBool:enabled
                                          forKey:AFAudioPrefKeyForMacId(self.config.macId)];
  [self.audioCrypto setDesiredDownEnabled:enabled];
  if (!enabled) {
    [self.audioSync reset];
  }
  [self reconcileAudioEngineUserInitiatedMic:NO notifyOnMicSuccess:NO];
  [self notifyAudioStateChangedOnMain];
}

- (void)applyMicUplinkUserEnabled:(BOOL)enabled {
  if (self.stopped || self.isHostClosed || self.config.audioPort == 0u ||
      !self.config.audioUpAvailable) {
    return;
  }
  if (enabled) {
    self.userWantsAudioUp = YES;
    self.config.micEnabled = YES;
    [self reconcileAudioEngineUserInitiatedMic:YES notifyOnMicSuccess:YES];
  } else {
    self.micReqGen++;
    self.userWantsAudioUp = NO;
    self.config.micEnabled = NO;
    [self.audioCrypto setDesiredUpEnabled:NO];
    [self reconcileAudioEngineUserInitiatedMic:NO notifyOnMicSuccess:NO];
    [self notifyMicStateChanged];
  }
}

- (void)applyMicUserMode:(AFStreamMicUserMode)mode {
  if (self.stopped || self.isHostClosed || self.config.audioPort == 0u ||
      !self.config.audioUpAvailable) {
    return;
  }
  AFStreamMicUserMode safeMode = AFSanitizeMicUserMode((NSInteger)mode);
  if (self.micUserMode == safeMode) {
    return;
  }
  self.micUserMode = safeMode;
  [[NSUserDefaults standardUserDefaults] setInteger:(NSInteger)safeMode
                                             forKey:kAFStreamMicUserModeDefaultsKey];
  if (self.userWantsAudioUp) {
    [self reconcileAudioEngineUserInitiatedMic:NO notifyOnMicSuccess:NO];
  }
  [self notifyAudioStateChangedOnMain];
}

#pragma mark - AFStreamAudioCryptoDelegate

- (void)streamAudioCryptoDidUpdateActive:(BOOL)downActive statusCode:(uint8_t)statusCode {
  (void)statusCode;
  if (self.stopped || self.isHostClosed) {
    return;
  }
  self.audioDownActive = downActive;
  [self notifyAudioStateChangedOnMain];
  if (downActive && self.userWantsAudioDown && self.canAudioBeActive &&
      !self.audioEngine.isPlaying && !self.applyInFlight) {
    [self reconcileAudioEngineUserInitiatedMic:NO notifyOnMicSuccess:NO];
  }
}

- (void)streamAudioCryptoDidEncounterNoOutputDevice {
  if (self.stopped || self.isHostClosed) {
    return;
  }
  BOOL zh = self.config.useChineseUI;
  [self emitBannerOnMain:(zh ? @"主机当前无可用音频输出设备，接入后自动恢复"
                             : @"Host has no audio output device — will resume when connected")
             autoHideSec:3.0];
}

- (void)streamAudioCryptoDidRecoverOutputDevice {
  if (self.stopped || self.isHostClosed) {
    return;
  }
  if (self.userWantsAudioDown && self.canAudioBeActive) {
    if (!self.audioEngine.isPlaying && !self.applyInFlight) {
      [self reconcileAudioEngineUserInitiatedMic:NO notifyOnMicSuccess:NO];
    }
    BOOL zh = self.config.useChineseUI;
    [self emitBannerOnMain:(zh ? @"主机音频设备已就绪，声音已恢复"
                               : @"Host audio device ready — audio resumed")
               autoHideSec:2.0];
  }
}

@end

#endif /* TARGET_OS_IPHONE */
