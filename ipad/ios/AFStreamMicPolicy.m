/**
 ******************************************************************************
 * @file    AFStreamMicPolicy.m
 * @author  Afar_C
 * @version 2.0.0
 * @brief   iPad 端远程麦克风 5 态策略求值、路由防死循环与弹层提示态映射实现（V2，纯 Foundation）。
 ******************************************************************************
 */

#import "AFStreamMicPolicy.h"

#if TARGET_OS_IPHONE
#import <AVFoundation/AVFoundation.h>
#endif

NSString *const kAFStreamMicUserModeDefaultsKey = @"AFStreamMicUserMode";

AFStreamMicUserMode AFSanitizeMicUserMode(NSInteger rawValue) {
  if (rawValue == (NSInteger)AFStreamMicUserModeVoiceDenoise) {
    return AFStreamMicUserModeVoiceDenoise;
  }
  return AFStreamMicUserModeRaw;
}

BOOL AFIsBuiltInAcousticOutputPort(NSString * _Nullable portType) {
  if (portType.length == 0u) {
    return NO;
  }
#if TARGET_OS_IPHONE
  if ([portType isEqualToString:AVAudioSessionPortBuiltInSpeaker] ||
      [portType isEqualToString:AVAudioSessionPortBuiltInReceiver]) {
    return YES;
  }
#endif
  return [portType isEqualToString:@"Speaker"] ||
         [portType isEqualToString:@"Receiver"] ||
         [portType isEqualToString:@"BuiltInSpeaker"] ||
         [portType isEqualToString:@"BuiltInReceiver"];
}

BOOL AFRouteHasBuiltInAcousticOutput(NSArray<NSString *> * _Nullable outputPortTypes) {
  if (outputPortTypes == nil || outputPortTypes.count == 0u) {
    /* Conservative anti-howling fallback for transient empty route under DefaultToSpeaker. */
    return YES;
  }
  for (NSString *port in outputPortTypes) {
    if (AFIsBuiltInAcousticOutputPort(port)) {
      return YES;
    }
  }
  return NO;
}

AFStreamMicCaptureMode AFResolveMicCaptureMode(BOOL micEnabled,
                                               BOOL downlinkEnabled,
                                               NSArray<NSString *> * _Nullable outputPortTypes,
                                               AFStreamMicUserMode userMode) {
  if (!micEnabled) {
    return AFStreamMicModeNone;
  }
  AFStreamMicUserMode safeUser = AFSanitizeMicUserMode((NSInteger)userMode);
  if (safeUser == AFStreamMicUserModeVoiceDenoise) {
    return AFStreamMicModeVpioVoiceDenoise;
  }
  if (!downlinkEnabled) {
    return AFStreamMicModeRawInputOnly;
  }
  return AFRouteHasBuiltInAcousticOutput(outputPortTypes)
      ? AFStreamMicModeVpioSpeakerAec
      : AFStreamMicModeRawFullDuplex;
}

BOOL AFShouldRebuildMicForRouteChange(AFStreamMicCaptureMode requestedMode,
                                      AFStreamMicCaptureMode desiredMode,
                                      BOOL micAlive,
                                      BOOL isNonPhysicalReason,
                                      BOOL categoryMatches) {
  if (desiredMode == AFStreamMicModeNone) {
    return micAlive || (requestedMode != AFStreamMicModeNone);
  }
  if (!micAlive || !categoryMatches || requestedMode != desiredMode) {
    return YES;
  }
  return !isNonPhysicalReason;
}

BOOL AFRouteOutputPortsChanged(NSArray<NSString *> * _Nullable prevPorts,
                               NSArray<NSString *> * _Nullable curPorts) {
  NSSet<NSString *> *prevSet = (prevPorts.count > 0u)
      ? [NSSet setWithArray:prevPorts]
      : [NSSet set];
  NSSet<NSString *> *curSet = (curPorts.count > 0u)
      ? [NSSet setWithArray:curPorts]
      : [NSSet set];
  return ![prevSet isEqualToSet:curSet];
}

BOOL AFShouldSuppressMicRebuildStorm(uint64_t nowMs,
                                     uint64_t * _Nonnull ioWindowStartMs,
                                     uint32_t * _Nonnull ioCountInWindow,
                                     AFStreamMicCaptureMode lastRebuildMode,
                                     AFStreamMicCaptureMode desiredMode) {
  static const uint64_t kAFMicStormWindowMs = 3000ULL;
  static const uint32_t kAFMicStormMaxRebuilds = 2u;
  if (ioWindowStartMs == NULL || ioCountInWindow == NULL) {
    return NO;
  }
  BOOL expired = (*ioCountInWindow == 0u) ||
                 (nowMs < *ioWindowStartMs) ||
                 ((nowMs - *ioWindowStartMs) >= kAFMicStormWindowMs);
  if (expired || lastRebuildMode != desiredMode) {
    *ioWindowStartMs = nowMs;
    *ioCountInWindow = 1u;
    return NO;
  }
  if (*ioCountInWindow >= kAFMicStormMaxRebuilds) {
    *ioCountInWindow += 1u;
    return YES;
  }
  *ioCountInWindow += 1u;
  return NO;
}

BOOL AFMicCaptureModeUsesVpio(AFStreamMicCaptureMode mode) {
  return (mode == AFStreamMicModeVpioSpeakerAec ||
          mode == AFStreamMicModeVpioVoiceDenoise);
}

BOOL AFMicCaptureModeEnablesVpioAgc(AFStreamMicCaptureMode mode) {
  /* V2 engineering decision: EnableAGC=0 across ALL modes (incl. VpioVoiceDenoise). */
  (void)mode;
  return NO;
}

BOOL AFMicCaptureModeHandlesBus0(AFStreamMicCaptureMode mode) {
  return (mode == AFStreamMicModeRawFullDuplex ||
          mode == AFStreamMicModeVpioSpeakerAec ||
          mode == AFStreamMicModeVpioVoiceDenoise);
}

const char *AFMicCaptureModeCName(AFStreamMicCaptureMode mode) {
  switch (mode) {
    case AFStreamMicModeNone:
      return "none";
    case AFStreamMicModeRawInputOnly:
      return "raw_input_only";
    case AFStreamMicModeRawFullDuplex:
      return "raw_full_duplex";
    case AFStreamMicModeVpioSpeakerAec:
      return "vpio_speaker_aec";
    case AFStreamMicModeVpioVoiceDenoise:
      return "vpio_voice_denoise";
    default:
      return "unknown";
  }
}

AFStreamMicHintKind AFResolveMicOverlayHintKind(BOOL micOn,
                                                BOOL downlinkEnabled,
                                                AFStreamMicUserMode userMode,
                                                AFStreamMicCaptureMode effectiveMode,
                                                BOOL builtInAcousticRoute) {
  if (!micOn) {
    return AFStreamMicHintMicOff;
  }
  AFStreamMicUserMode safeUser = AFSanitizeMicUserMode((NSInteger)userMode);
  switch (effectiveMode) {
    case AFStreamMicModeVpioSpeakerAec:
      return AFStreamMicHintSpeakerAecGuard;
    case AFStreamMicModeVpioVoiceDenoise:
      if (!downlinkEnabled) {
        return AFStreamMicHintDenoiseActive;
      }
      return builtInAcousticRoute
          ? AFStreamMicHintDenoiseSpeakerAec
          : AFStreamMicHintDenoiseHeadsetCaveat;
    case AFStreamMicModeRawFullDuplex:
      return downlinkEnabled
          ? AFStreamMicHintRawHeadsetDuplex
          : AFStreamMicHintRawActive;
    case AFStreamMicModeRawInputOnly:
      return AFStreamMicHintRawActive;
    case AFStreamMicModeNone:
    default:
      if (safeUser == AFStreamMicUserModeVoiceDenoise) {
        if (!downlinkEnabled) {
          return AFStreamMicHintDenoiseActive;
        }
        return builtInAcousticRoute
            ? AFStreamMicHintDenoiseSpeakerAec
            : AFStreamMicHintDenoiseHeadsetCaveat;
      }
      if (!downlinkEnabled) {
        return AFStreamMicHintRawActive;
      }
      return builtInAcousticRoute
          ? AFStreamMicHintSpeakerAecGuard
          : AFStreamMicHintRawHeadsetDuplex;
  }
}
