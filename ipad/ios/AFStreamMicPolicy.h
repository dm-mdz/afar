/**
 ******************************************************************************
 * @file    AFStreamMicPolicy.h
 * @author  Afar_C
 * @version 2.0.0
 * @brief   iPad 端远程麦克风 5 态策略求值、路由防死循环与弹层提示态映射（V2，纯 Foundation）。
 ******************************************************************************
 */

#ifndef AF_STREAM_MIC_POLICY_H
#define AF_STREAM_MIC_POLICY_H

#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, AFStreamMicUserMode) {
  AFStreamMicUserModeRaw = 0,          /* 默认：原声透传 */
  AFStreamMicUserModeVoiceDenoise = 1, /* 可选：系统语音降噪（VPIO NS+AEC, EnableAGC=0） */
};

typedef NS_ENUM(NSInteger, AFStreamMicCaptureMode) {
  AFStreamMicModeNone = 0,
  AFStreamMicModeRawInputOnly = 1,     /* RemoteIO: 仅 Bus 1 采麦 */
  AFStreamMicModeRawFullDuplex = 2,    /* RemoteIO: Bus 1 采麦 + Bus 0 48kHz 立体声下行 */
  AFStreamMicModeVpioSpeakerAec = 3,   /* VPIO: 全双工外放防啸叫 (Bypass=0, EnableAGC=0) */
  AFStreamMicModeVpioVoiceDenoise = 4, /* VPIO: 语音降噪模式 (Bypass=0, EnableAGC=0, Bus0 按需) */
};

typedef NS_ENUM(NSInteger, AFStreamMicHintKind) {
  AFStreamMicHintNone = 0,
  AFStreamMicHintMicUnavailable = AFStreamMicHintNone,
  AFStreamMicHintMicOff = 1,
  AFStreamMicHintRawActive = 2,
  AFStreamMicHintRawHeadsetDuplex = 3,
  AFStreamMicHintSpeakerAecGuard = 4,
  AFStreamMicHintDenoiseActive = 5,
  AFStreamMicHintDenoiseHeadsetCaveat = 6,
  AFStreamMicHintDenoiseSpeakerAec = 7,
};

FOUNDATION_EXTERN NSString *const kAFStreamMicUserModeDefaultsKey;

FOUNDATION_EXTERN AFStreamMicUserMode AFSanitizeMicUserMode(NSInteger rawValue);
FOUNDATION_EXTERN BOOL AFIsBuiltInAcousticOutputPort(NSString * _Nullable portType);
FOUNDATION_EXTERN BOOL AFRouteHasBuiltInAcousticOutput(NSArray<NSString *> * _Nullable outputPortTypes);

FOUNDATION_EXTERN AFStreamMicCaptureMode AFResolveMicCaptureMode(
    BOOL micEnabled,
    BOOL downlinkEnabled,
    NSArray<NSString *> * _Nullable outputPortTypes,
    AFStreamMicUserMode userMode);

FOUNDATION_EXTERN BOOL AFShouldRebuildMicForRouteChange(
    AFStreamMicCaptureMode requestedMode,
    AFStreamMicCaptureMode desiredMode,
    BOOL micAlive,
    BOOL isNonPhysicalReason,
    BOOL categoryMatches);

FOUNDATION_EXTERN BOOL AFRouteOutputPortsChanged(
    NSArray<NSString *> * _Nullable prevPorts,
    NSArray<NSString *> * _Nullable curPorts);

FOUNDATION_EXTERN BOOL AFShouldSuppressMicRebuildStorm(
    uint64_t nowMs,
    uint64_t * _Nonnull ioWindowStartMs,
    uint32_t * _Nonnull ioCountInWindow,
    AFStreamMicCaptureMode lastRebuildMode,
    AFStreamMicCaptureMode desiredMode);

FOUNDATION_EXTERN BOOL AFMicCaptureModeUsesVpio(AFStreamMicCaptureMode mode);
FOUNDATION_EXTERN BOOL AFMicCaptureModeEnablesVpioAgc(AFStreamMicCaptureMode mode);
FOUNDATION_EXTERN BOOL AFMicCaptureModeHandlesBus0(AFStreamMicCaptureMode mode);
FOUNDATION_EXTERN const char *AFMicCaptureModeCName(AFStreamMicCaptureMode mode);

FOUNDATION_EXTERN AFStreamMicHintKind AFResolveMicOverlayHintKind(
    BOOL micOn,
    BOOL downlinkEnabled,
    AFStreamMicUserMode userMode,
    AFStreamMicCaptureMode effectiveMode,
    BOOL builtInAcousticRoute);

NS_ASSUME_NONNULL_END

#endif /* AF_STREAM_MIC_POLICY_H */
