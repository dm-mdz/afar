/**
 ******************************************************************************
 * @file    AFStreamTypes.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AFStreamSessionConfig 基础实现（同时编入 Afar 与 AfarHostTests）。
 ******************************************************************************
 */

#import "AFStreamTypes.h"

#include <math.h>
#include <stdatomic.h>
#include <string.h>

static _Atomic int s_afPreferredLangOverride = -1; /* -1 = system, 0 = en, 1 = zh */

BOOL AFStreamUseChinese(void) {
  int ov = atomic_load(&s_afPreferredLangOverride);
  if (ov == 0) { return NO; }
  if (ov == 1) { return YES; }
  NSString *lang = [NSLocale preferredLanguages].firstObject;
  if (lang.length == 0u) { return NO; }
  return [[lang lowercaseString] hasPrefix:@"zh"];
}

void AFStreamSetPreferredChinese(BOOL useChinese) {
  atomic_store(&s_afPreferredLangOverride, useChinese ? 1 : 0);
}

static const double kAFPointerUnhideMinDistPt = 1.5;
const double kAFHudDockTopMagnetPt = 64.0;
const double kAFFingerHoldRingDelaySec = 0.18;
const double kAFFingerLongPressSec = 0.55;
const double kAFFingerDirectDragSlopPt = 6.0;
const double kAFFingerHoldDragSlopPt = 5.0;
const double kAFFingerScrollSlopPt = 10.0;
NSString *const kAFHudBatteryPinnedDefaultsKey = @"afar.hud.battery_pinned";

static double af_clamp_double(double v, double lo, double hi) {
  if (!isfinite(v)) { return lo; }
  if (v < lo) { return lo; }
  if (v > hi) { return hi; }
  return v;
}

AFHudDockResult AFComputeHudDockPosition(double curX,
                                         double curY,
                                         double minX,
                                         double maxX,
                                         double minY,
                                         double maxY) {
  double hiX = (maxX >= minX) ? maxX : minX;
  double hiY = (maxY >= minY) ? maxY : minY;
  double cx = isfinite(curX) ? af_clamp_double(curX, minX, hiX) : hiX;
  double cy = isfinite(curY) ? af_clamp_double(curY, minY, hiY) : minY;
  double distTop = cy - minY;
  double distLeft = cx - minX;
  double distRight = hiX - cx;
  double minSide = (distLeft < distRight) ? distLeft : distRight;

  AFHudDockResult res;
  if (distTop <= kAFHudDockTopMagnetPt || distTop <= minSide) {
    res.edge = AFHudDockTop;
    res.targetX = cx;
    res.targetY = minY;
  } else if (distLeft < distRight) {
    res.edge = AFHudDockLeft;
    res.targetX = minX;
    res.targetY = cy;
  } else {
    res.edge = AFHudDockRight;
    res.targetX = hiX;
    res.targetY = cy;
  }
  return res;
}

AFHudDockResult AFClampHudDockedPosition(AFHudDockEdge edge,
                                         double curX,
                                         double curY,
                                         double minX,
                                         double maxX,
                                         double minY,
                                         double maxY) {
  double hiX = (maxX >= minX) ? maxX : minX;
  double hiY = (maxY >= minY) ? maxY : minY;
  double cx = isfinite(curX) ? af_clamp_double(curX, minX, hiX) : hiX;
  double cy = isfinite(curY) ? af_clamp_double(curY, minY, hiY) : minY;

  AFHudDockResult res;
  if (edge == AFHudDockTop) {
    res.edge = AFHudDockTop;
    res.targetX = cx;
    res.targetY = minY;
  } else if (edge == AFHudDockLeft) {
    res.edge = AFHudDockLeft;
    res.targetX = minX;
    res.targetY = cy;
  } else {
    res.edge = AFHudDockRight;
    res.targetX = hiX;
    res.targetY = cy;
  }
  return res;
}

AFHudLayoutSpec AFComputeHudLayoutSpec(BOOL supportsSidecar,
                                       NSUInteger pairedDeviceCount,
                                       BOOL hasAudioPort,
                                       BOOL hardwareKeyboardAttached,
                                       BOOL canArrange) {
  AFHudLayoutSpec spec;
  spec.showSwitchDevice = (pairedDeviceCount >= 2u);
  spec.showArrangeDirect = (!spec.showSwitchDevice && canArrange);
  spec.showKeyboard = !hardwareKeyboardAttached;
  spec.showAudio = hasAudioPort;
  spec.showProDraw = supportsSidecar;
  spec.showExit = YES;
  spec.visibleCount = ((spec.showSwitchDevice || spec.showArrangeDirect) ? 1u : 0u) +
                      (spec.showKeyboard ? 1u : 0u) +
                      (spec.showAudio ? 1u : 0u) +
                      (spec.showProDraw ? 1u : 0u) +
                      (spec.showExit ? 1u : 0u);
  return spec;
}

AFBatteryDisplayInfo AFMakeBatteryDisplayInfo(float rawLevel, BOOL isCharging) {
  AFBatteryDisplayInfo info = { 0, isCharging, NO, NO };
  if (!isfinite(rawLevel) || rawLevel < 0.0f) {
    return info;
  }
  double scaled = round((double)rawLevel * 100.0);
  int32_t pct = (scaled < 0.0) ? 0 : ((scaled > 100.0) ? 100 : (int32_t)scaled);
  info.percent = pct;
  info.charging = isCharging;
  info.lowBattery = (!isCharging && pct <= 20);
  info.valid = YES;
  return info;
}

NSString *AFBatterySymbolName(AFBatteryDisplayInfo info) {
  if (info.charging) {
    return @"battery.100.bolt";
  }
  if (!info.valid || info.percent < 13) {
    return @"battery.0";
  }
  if (info.percent >= 88) {
    return @"battery.100";
  }
  if (info.percent >= 63) {
    return @"battery.75";
  }
  if (info.percent >= 38) {
    return @"battery.50";
  }
  return @"battery.25";
}

AFPillBatterySpec AFComputePillBatterySpec(BOOL batteryPinned, AFBatteryDisplayInfo info) {
  AFPillBatterySpec spec = { NO, 60.0 };
  if (batteryPinned && info.valid) {
    spec.showBattery = YES;
    spec.estimatedMinWidthPt = (info.percent >= 100) ? 116.0 : 110.0;
  }
  return spec;
}

BOOL AFIsHudToggleShortcut(uint16_t hidUsage,
                           BOOL ctrl,
                           BOOL shift,
                           BOOL alt,
                           BOOL cmd) {
  if (hidUsage == 0x0Bu) {
    return (cmd && shift && !ctrl && !alt);
  }
  if (hidUsage == 0x0Au) {
    return (ctrl && (cmd || alt));
  }
  return NO;
}

AFStreamShortcutChord AFStreamShortcutChordForAction(AFStreamShortcutAction action,
                                                     BOOL isMacHost) {
  AFStreamShortcutChord res = { 0u, 0u, NO };
  uint16_t hostMod = isMacHost ? (uint16_t)AF_HID_KEY_LGUI : (uint16_t)AF_HID_KEY_LCTRL;
  switch (action) {
    case AFStreamShortcutPasteHost:
      res.modifierUsage = hostMod;
      res.keyUsage = 0x19u; /* USB HID Usage Page 0x07: 'V' */
      break;
    case AFStreamShortcutPasteIpad:
      res.isPasteIpad = YES;
      break;
    case AFStreamShortcutCopy:
      res.modifierUsage = hostMod;
      res.keyUsage = 0x06u; /* USB HID Usage Page 0x07: 'C' */
      break;
    case AFStreamShortcutSelectAll:
      res.modifierUsage = hostMod;
      res.keyUsage = (uint16_t)AF_HID_KEY_A;
      break;
    case AFStreamShortcutCtrlC:
      res.modifierUsage = (uint16_t)AF_HID_KEY_LCTRL;
      res.keyUsage = 0x06u; /* USB HID Usage Page 0x07: 'C' */
      break;
    case AFStreamShortcutTab:
      res.keyUsage = (uint16_t)AF_HID_KEY_TAB;
      break;
    case AFStreamShortcutEsc:
      res.keyUsage = (uint16_t)AF_HID_KEY_ESCAPE;
      break;
    case AFStreamShortcutReturn:
      res.keyUsage = (uint16_t)AF_HID_KEY_RETURN;
      break;
    case AFStreamShortcutArrowLeft:
      res.keyUsage = (uint16_t)AF_HID_KEY_LEFT;
      break;
    case AFStreamShortcutArrowUp:
      res.keyUsage = (uint16_t)AF_HID_KEY_UP;
      break;
    case AFStreamShortcutArrowDown:
      res.keyUsage = (uint16_t)AF_HID_KEY_DOWN;
      break;
    case AFStreamShortcutArrowRight:
      res.keyUsage = (uint16_t)AF_HID_KEY_RIGHT;
      break;
    case AFStreamShortcutBackspace:
      res.keyUsage = (uint16_t)AF_HID_KEY_BACKSPACE;
      break;
  }
  return res;
}

BOOL AFIsPointInVisibleHud(BOOL anyOverlayVisible,
                           double px,
                           double py,
                           const AFHudHitRect * _Nullable rects,
                           NSUInteger count) {
  if (anyOverlayVisible) { return YES; }
  if (!isfinite(px) || !isfinite(py) || rects == NULL || count == 0u) { return NO; }
  for (NSUInteger i = 0u; i < count; i++) {
    AFHudHitRect r = rects[i];
    if (!r.visible || !isfinite(r.x) || !isfinite(r.y) ||
        !isfinite(r.width) || !isfinite(r.height) ||
        r.width <= 0.0 || r.height <= 0.0) {
      continue;
    }
    if (px >= r.x && px < (r.x + r.width) && py >= r.y && py < (r.y + r.height)) {
      return YES;
    }
  }
  return NO;
}

BOOL AFShouldShowFloatingShortcutBar(BOOL userVisible,
                                     BOOL softKeyboardActive,
                                     BOOL anyOverlayVisible,
                                     BOOL hudHidden,
                                     BOOL inactiveOrClosed) {
  return (userVisible && !softKeyboardActive && !anyOverlayVisible && !hudHidden && !inactiveOrClosed);
}

const NSUInteger kAFIpadPasteMaxUtf8Bytes = 8192u;
const NSUInteger kAFStreamClipboardPngMaxBytes = 10u * 1024u * 1024u;

BOOL AFStreamValidateClipboardPngData(NSData * _Nullable data) {
  if (data == nil || data.length < 24u || data.length > kAFStreamClipboardPngMaxBytes) {
    return NO;
  }
  static const uint8_t kPngMagic[8] = { 0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au };
  return (memcmp(data.bytes, kPngMagic, sizeof(kPngMagic)) == 0);
}

AFStreamIpadPasteCheckResult AFStreamCheckIpadPasteText(NSString * _Nullable text) {
  if (text == nil || text.length == 0u) {
    return AFStreamIpadPasteEmpty;
  }
  /* Every valid UTF-16 code unit encodes to >= 1 UTF-8 byte (surrogate pair: 2 units -> 4 bytes). */
  if (text.length > kAFIpadPasteMaxUtf8Bytes) {
    return AFStreamIpadPasteTooLong;
  }
  NSUInteger utf8Bytes = [text lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
  if (utf8Bytes == 0u) {
    return AFStreamIpadPasteEmpty;
  }
  if (utf8Bytes > kAFIpadPasteMaxUtf8Bytes) {
    return AFStreamIpadPasteTooLong;
  }
  return AFStreamIpadPasteValid;
}

const double kAFKeyboardAvoidanceDefaultMarginPt = 56.0;

BOOL AFIsDockedKeyboardFrame(double viewWidth,
                             double viewHeight,
                             double interWidth,
                             double interHeight,
                             double interMaxY) {
  if (!isfinite(viewWidth) || !isfinite(viewHeight) ||
      !isfinite(interWidth) || !isfinite(interHeight) || !isfinite(interMaxY)) {
    return NO;
  }
  if (viewWidth <= 0.0 || viewHeight <= 0.0 || interWidth <= 0.0 || interHeight <= 1.0) {
    return NO;
  }
  if (interWidth < viewWidth * 0.55) {
    return NO;
  }
  return (interMaxY >= viewHeight - 48.0);
}

double AFComputeKeyboardAvoidanceShiftY(double viewHeight,
                                        double keyboardTopY,
                                        double anchorViewY,
                                        BOOL hasAnchor,
                                        double breathingMargin,
                                        AFKeyboardPanMode mode) {
  if (!isfinite(viewHeight) || !isfinite(keyboardTopY) ||
      viewHeight <= 0.0 || keyboardTopY <= 0.0 || keyboardTopY >= viewHeight) {
    return 0.0;
  }
  double maxShift = viewHeight - keyboardTopY;
  if (mode == AFKeyboardPanForceReset) {
    return 0.0;
  }
  if (mode == AFKeyboardPanForceUp) {
    return maxShift;
  }
  if (!hasAnchor || !isfinite(anchorViewY)) {
    return 0.0;
  }
  double margin = (isfinite(breathingMargin) && breathingMargin > 0.0) ? breathingMargin : 0.0;
  double safeLineY = keyboardTopY - margin;
  if (anchorViewY <= safeLineY) {
    return 0.0;
  }
  double need = anchorViewY - safeLineY;
  return (need < maxShift) ? need : maxShift;
}

AFSwitchOverlayLayoutSpec AFComputeSwitchOverlayLayoutSpec(BOOL supportsVirtualDisplay) {
  AFSwitchOverlayLayoutSpec spec;
  spec.showArrangeTop = supportsVirtualDisplay;
  spec.arrangeAboveDeviceList = YES;
  spec.showsVerticalScrollIndicator = YES;
  spec.scrollMaxHeightPt = 280.0;
  spec.showDisconnectFooter = YES;
  return spec;
}

AFArrangeModeSpec AFComputeArrangeModeSpec(BOOL hasLoadedSnapshot,
                                           NSUInteger displayCount,
                                           BOOL mirrored,
                                           BOOL applying) {
  AFArrangeModeSpec spec;
  spec.extendHighlighted = !mirrored;
  spec.mirrorHighlighted = mirrored;
  spec.extendEnabled = (hasLoadedSnapshot && !applying);
  spec.mirrorEnabled = (hasLoadedSnapshot && !applying && (mirrored || displayCount >= 2u));
  spec.showSingleDisplayMirrorHint = (hasLoadedSnapshot && !mirrored && displayCount < 2u);
  spec.canvasVisible = (hasLoadedSnapshot && !mirrored && displayCount >= 2u);
  return spec;
}

AFHudAudioTapAction AFComputeHudAudioTapBehavior(BOOL hasAudioPort,
                                                 BOOL audioOverlayVisible) {
  if (!hasAudioPort) {
    return AFHudAudioTapIgnore;
  }
  return audioOverlayVisible ? AFHudAudioTapDismissOverlay : AFHudAudioTapOpenOverlay;
}

BOOL AFDeriveIsMacHost(NSString * _Nullable startHostOs,
                       NSString * _Nullable entryHostOs,
                       BOOL fallbackIsMac) {
  if (startHostOs.length > 0u) {
    NSString *s = [startHostOs lowercaseString];
    if ([s isEqualToString:@"macos"]) {
      return YES;
    }
    if ([s isEqualToString:@"windows"] || [s isEqualToString:@"linux"]) {
      return NO;
    }
  }
  if (entryHostOs.length > 0u) {
    NSString *e = [entryHostOs lowercaseString];
    if ([e isEqualToString:@"macos"]) {
      return YES;
    }
    if ([e isEqualToString:@"windows"] || [e isEqualToString:@"linux"]) {
      return NO;
    }
  }
  return fallbackIsMac;
}

BOOL AFIsAnyHudOverlayVisible(BOOL switchVisible,
                              BOOL arrangeVisible,
                              BOOL audioVisible) {
  return switchVisible || arrangeVisible || audioVisible;
}

AFStreamDisappearPointerPolicy AFComputeStreamDisappearPointerPolicy(BOOL closed,
                                                                     BOOL minimizedToHome) {
  if (closed) {
    return AFStreamPointerDisableAndRemove;
  }
  if (minimizedToHome) {
    return AFStreamPointerDisableOnly;
  }
  return AFStreamPointerKeepAsIs;
}

BOOL AFShouldResumeStreamOnBecomeActive(BOOL closed,
                                        BOOL minimizedToHome,
                                        BOOL inBackground) {
  return (!closed && !minimizedToHome && inBackground);
}

BOOL AFShouldAllowStreamAudioActive(BOOL closed,
                                    BOOL inBackground,
                                    BOOL minimizedToHome) {
  return (!closed && !inBackground && !minimizedToHome);
}

@implementation AFSwitchDeviceItem

- (instancetype)init {
  self = [super init];
  if (self != nil) {
    _macId = @"";
    _name = @"";
    _statusText = @"";
  }
  return self;
}

- (id)copyWithZone:(NSZone *)zone {
  AFSwitchDeviceItem *c = [[[self class] allocWithZone:zone] init];
  c.macId = self.macId;
  c.name = self.name;
  c.isCurrent = self.isCurrent;
  c.canSwitch = self.canSwitch;
  c.probing = self.probing;
  c.statusText = self.statusText;
  return c;
}

@end

NSArray<NSString *> * _Nonnull AFSwitchProbeAddrs(NSArray<NSString *> * _Nullable addrs,
                                                  NSUInteger maxCount) {
  if (addrs == nil || addrs.count == 0u || maxCount == 0u) {
    return @[];
  }
  NSMutableArray<NSString *> *out = [NSMutableArray arrayWithCapacity:MIN(addrs.count, maxCount)];
  NSCharacterSet *ws = [NSCharacterSet whitespaceAndNewlineCharacterSet];
  for (id raw in addrs) {
    if (out.count >= maxCount) { break; }
    if (![raw isKindOfClass:[NSString class]]) { continue; }
    NSString *trimmed = [(NSString *)raw stringByTrimmingCharactersInSet:ws];
    if (trimmed.length == 0u || [out containsObject:trimmed]) { continue; }
    [out addObject:trimmed];
  }
  return [out copy];
}

BOOL AFShouldApplySwitchListUpdate(BOOL closed,
                                   BOOL overlayVisible,
                                   BOOL switchingDevice,
                                   NSUInteger reqGen,
                                   NSUInteger currentGen) {
  return (!closed && overlayVisible && !switchingDevice && reqGen == currentGen);
}

@implementation AFStreamSessionConfig

- (instancetype)init {
  self = [super init];
  if (self != nil) {
    _macId = @"";
    _macName = @"";
    _host = @"";
    _sessionIdHex = @"";
    _masterKeyB64 = @"";
    _expectedMacFpHex = @"";
    _tlsCertSha256Hex = @"";
    _fps = 60u;
    _useChineseUI = AFStreamUseChinese();
    _isMacHost = YES;
    _supportsSidecar = YES;
    _supportsVirtualDisplay = YES;
    _nativeTouch = NO;
    _micEnabled = YES;
    _pairedDeviceCount = 1u;
    _audioPort = 0u;
    _audioDownAvailable = NO;
    _audioUpAvailable = NO;
    _audioErr = nil;
  }
  return self;
}

- (id)copyWithZone:(NSZone *)zone {
  AFStreamSessionConfig *c = [[[self class] allocWithZone:zone] init];
  c.macId = self.macId;
  c.macName = self.macName;
  c.host = self.host;
  c.videoPort = self.videoPort;
  c.inputPort = self.inputPort;
  c.audioPort = self.audioPort;
  c.audioDownAvailable = self.audioDownAvailable;
  c.audioUpAvailable = self.audioUpAvailable;
  c.audioErr = self.audioErr;
  c.sessionIdHex = self.sessionIdHex;
  c.masterKeyB64 = self.masterKeyB64;
  c.expectedMacFpHex = self.expectedMacFpHex;
  c.tlsCertSha256Hex = self.tlsCertSha256Hex;
  c.width = self.width;
  c.height = self.height;
  c.fps = self.fps;
  c.chroma444 = self.chroma444;
  c.noCursor = self.noCursor;
  c.useChineseUI = self.useChineseUI;
  c.isMacHost = self.isMacHost;
  c.supportsSidecar = self.supportsSidecar;
  c.supportsVirtualDisplay = self.supportsVirtualDisplay;
  c.nativeTouch = self.nativeTouch;
  c.micEnabled = self.micEnabled;
  c.pairedDeviceCount = self.pairedDeviceCount;
  return c;
}

- (void)clearSecrets {
  self.masterKeyB64 = @"";
  self.sessionIdHex = @"";
}

@end

@interface AFNativePointerState ()
@property (nonatomic, assign, readwrite) BOOL noCursorEnabled;
@property (nonatomic, assign, readwrite) BOOL pointerHiddenByTouch;
@property (nonatomic, assign, readwrite) BOOL hasHiddenPointerAnchor;
@property (nonatomic, assign, readwrite) double hiddenPointerAnchorX;
@property (nonatomic, assign, readwrite) double hiddenPointerAnchorY;
@property (nonatomic, assign, readwrite) BOOL hasLastIndirectPointerPt;
@property (nonatomic, assign, readwrite) double lastIndirectPointerX;
@property (nonatomic, assign, readwrite) double lastIndirectPointerY;
@end

@implementation AFNativePointerState

- (instancetype)initWithNoCursor:(BOOL)noCursor {
  self = [super init];
  if (self != nil) {
    _noCursorEnabled = noCursor;
  }
  return self;
}

- (BOOL)updateNoCursorEnabled:(BOOL)noCursor {
  if (self.noCursorEnabled == noCursor) { return NO; }
  self.noCursorEnabled = noCursor;
  self.pointerHiddenByTouch = NO;
  self.hasHiddenPointerAnchor = NO;
  return YES;
}

- (BOOL)shouldHidePointerClosed:(BOOL)closed inBackground:(BOOL)inBackground {
  if (closed || inBackground) { return NO; }
  if (!self.noCursorEnabled) { return YES; }
  return self.pointerHiddenByTouch;
}

- (BOOL)handleDirectOrPencilInteraction {
  if (!self.noCursorEnabled || self.pointerHiddenByTouch) { return NO; }
  self.pointerHiddenByTouch = YES;
  if (self.hasLastIndirectPointerPt) {
    self.hiddenPointerAnchorX = self.lastIndirectPointerX;
    self.hiddenPointerAnchorY = self.lastIndirectPointerY;
    self.hasHiddenPointerAnchor = YES;
  } else {
    self.hasHiddenPointerAnchor = NO;
  }
  return YES;
}

- (BOOL)handleIndirectPointerTouchBeganAtX:(double)x y:(double)y {
  self.lastIndirectPointerX = x;
  self.lastIndirectPointerY = y;
  self.hasLastIndirectPointerPt = YES;
  if (!self.noCursorEnabled) { return NO; }
  self.hasHiddenPointerAnchor = NO;
  if (self.pointerHiddenByTouch) {
    self.pointerHiddenByTouch = NO;
    return YES;
  }
  return NO;
}

- (BOOL)handleIndirectPointerHoverAtX:(double)x y:(double)y {
  self.lastIndirectPointerX = x;
  self.lastIndirectPointerY = y;
  self.hasLastIndirectPointerPt = YES;
  if (!self.noCursorEnabled || !self.pointerHiddenByTouch) { return NO; }
  if (!self.hasHiddenPointerAnchor ||
      hypot(x - self.hiddenPointerAnchorX, y - self.hiddenPointerAnchorY) >= kAFPointerUnhideMinDistPt) {
    self.pointerHiddenByTouch = NO;
    self.hasHiddenPointerAnchor = NO;
    return YES;
  }
  return NO;
}

- (BOOL)handleTrackpadScrollOrPinch {
  if (!self.noCursorEnabled) { return NO; }
  self.hasHiddenPointerAnchor = NO;
  if (self.pointerHiddenByTouch) {
    self.pointerHiddenByTouch = NO;
    return YES;
  }
  return NO;
}

- (BOOL)handleTrackpadScrollAtX:(double)x y:(double)y {
  self.lastIndirectPointerX = x;
  self.lastIndirectPointerY = y;
  self.hasLastIndirectPointerPt = YES;
  return [self handleTrackpadScrollOrPinch];
}

- (void)resetForForegroundResume {
  self.pointerHiddenByTouch = NO;
  self.hasHiddenPointerAnchor = NO;
}

@end

@interface AFDirectFingerStateMachine ()
@property (nonatomic, assign, readwrite) AFFingerState state;
@property (nonatomic, assign, readwrite) BOOL brakedInertia;
@property (nonatomic, assign, readwrite) double startX;
@property (nonatomic, assign, readwrite) double startY;
@property (nonatomic, assign, readwrite) double lastX;
@property (nonatomic, assign, readwrite) double lastY;
@end

@implementation AFDirectFingerStateMachine

- (AFFingerState)beginAtX:(double)x
                        y:(double)y
                   timeMs:(double)tsMs
            brakedInertia:(BOOL)brakedInertia {
  (void)tsMs;
  double cx = isfinite(x) ? x : 0.0;
  double cy = isfinite(y) ? y : 0.0;
  self.brakedInertia = brakedInertia;
  self.startX = cx;
  self.startY = cy;
  self.lastX = cx;
  self.lastY = cy;
  self.state = AFFingerPending;
  return self.state;
}

- (double)activeHoldTimeoutSec {
  return (self.state == AFFingerPending) ? kAFFingerLongPressSec : 0.0;
}

- (AFFingerAction)handleHoldTimerFired {
  if (self.state == AFFingerPending) {
    self.state = AFFingerHoldArmed;
    self.brakedInertia = NO;
    return AFFingerActionHoldArmed;
  }
  return AFFingerActionNone;
}

- (AFFingerAction)moveToX:(double)x y:(double)y {
  if (self.state == AFFingerIdle) {
    return AFFingerActionNone;
  }
  double cx = isfinite(x) ? x : self.lastX;
  double cy = isfinite(y) ? y : self.lastY;
  AFFingerAction action = AFFingerActionNone;
  if (self.state == AFFingerPending) {
    double dist = hypot(cx - self.startX, cy - self.startY);
    if (isfinite(dist) && dist >= kAFFingerDirectDragSlopPt) {
      self.state = AFFingerLeftDrag;
      self.brakedInertia = NO;
      action = AFFingerActionBeginLeftDrag;
    }
  } else if (self.state == AFFingerLeftDrag) {
    action = AFFingerActionMoveLeftDrag;
  }
  self.lastX = cx;
  self.lastY = cy;
  return action;
}

- (AFFingerAction)endAtX:(double)x
                       y:(double)y
                  timeMs:(double)tsMs
               cancelled:(BOOL)cancelled {
  (void)tsMs;
  if (self.state == AFFingerIdle) {
    return AFFingerActionNone;
  }
  double cx = isfinite(x) ? x : self.lastX;
  double cy = isfinite(y) ? y : self.lastY;
  AFFingerState prev = self.state;
  BOOL wasBraked = self.brakedInertia;
  self.state = AFFingerIdle;
  self.brakedInertia = NO;
  self.lastX = cx;
  self.lastY = cy;
  if (prev == AFFingerPending) {
    return (!cancelled && !wasBraked) ? AFFingerActionEmitLeftClick : AFFingerActionNone;
  }
  if (prev == AFFingerHoldArmed) {
    return cancelled ? AFFingerActionNone : AFFingerActionEmitRightClick;
  }
  if (prev == AFFingerLeftDrag) {
    return AFFingerActionEndLeftDrag;
  }
  return AFFingerActionNone;
}

- (AFFingerAction)interruptAndClearTapHistory {
  BOOL wasDragging = (self.state == AFFingerLeftDrag);
  self.state = AFFingerIdle;
  self.brakedInertia = NO;
  return wasDragging ? AFFingerActionEndLeftDrag : AFFingerActionNone;
}

@end
