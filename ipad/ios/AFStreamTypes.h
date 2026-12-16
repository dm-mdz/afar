/**
 ******************************************************************************
 * @file    AFStreamTypes.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端直连串流共享类型、会话配置与 Swift/ObjC 跨层协议（S3-Pre 冻结）。
 *          纯 Foundation + MIT af_direct_proto.h，无 UIKit 依赖，兼容 iOS 与 macOS HostTests。
 ******************************************************************************
 */

#ifndef AF_STREAM_TYPES_H
#define AF_STREAM_TYPES_H

#include "af_direct_proto.h"

#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, AFStreamExitReason) {
  AFStreamExitUser = 0,
  AFStreamExitSwitchProDraw = 1,
  AFStreamExitFallback420 = 2,
  AFStreamExitDisconnected = 3,
  AFStreamExitAuthFailed = 4,
  AFStreamExitError = 5,
  AFStreamExitSwitchDevice = 6
};

/** @brief 精简 HUD 按钮可见性纯计算结果（Windows 至多 4 颗 / Mac 至多 5 颗）。 */
typedef struct AFHudLayoutSpec {
  BOOL showSwitchDevice;
  BOOL showArrangeDirect;
  BOOL showKeyboard;
  BOOL showAudio;
  BOOL showProDraw;
  BOOL showExit;
  NSUInteger visibleCount;
} AFHudLayoutSpec;

/** @brief 计算精简 HUD 各按钮可见性（配对 >=2 台显切设备；单台且支持虚屏原位复用为排列，互斥）。 */
FOUNDATION_EXTERN AFHudLayoutSpec AFComputeHudLayoutSpec(BOOL supportsSidecar,
                                                         NSUInteger pairedDeviceCount,
                                                         BOOL hasAudioPort,
                                                         BOOL hardwareKeyboardAttached,
                                                         BOOL canArrange);

/** @brief 判断当前是否应使用中文界面文案（优先遵循显式偏好，否则自动跟随系统首选语言）。 */
FOUNDATION_EXTERN BOOL AFStreamUseChinese(void);

/** @brief 显式设置原生层界面与错误提示语言偏好（与 WebView 切换保持同步）。 */
FOUNDATION_EXTERN void AFStreamSetPreferredChinese(BOOL useChinese);

/** @brief iPad 展开 HUD 实时电量展示模型（纯 Foundation，兼容 AfarHostTests）。 */
typedef struct AFBatteryDisplayInfo {
  int32_t percent;
  BOOL charging;
  BOOL lowBattery;
  BOOL valid;
} AFBatteryDisplayInfo;

/** @brief 根据 UIDevice.batteryLevel（[0,1] 或未知 <0）与充电态构造电量展示模型。 */
FOUNDATION_EXTERN AFBatteryDisplayInfo AFMakeBatteryDisplayInfo(float rawLevel, BOOL isCharging);

/** @brief 根据电量展示模型返回跨 iOS 15+ 通用的 SF Symbol 名称。 */
FOUNDATION_EXTERN NSString *AFBatterySymbolName(AFBatteryDisplayInfo info);

/** @brief HUD 电池电量固定态持久化 NSUserDefaults 键。 */
FOUNDATION_EXTERN NSString *const kAFHudBatteryPinnedDefaultsKey;

/** @brief 收缩胶囊态电池电量显示与尺寸估算纯模型（纯 Foundation，兼容 AfarHostTests）。 */
typedef struct AFPillBatterySpec {
  BOOL showBattery;
  double estimatedMinWidthPt;
} AFPillBatterySpec;

/** @brief 计算收缩胶囊态是否显示电量及估算最小宽度（未固定或电量无效时保持原始紧凑尺寸）。 */
FOUNDATION_EXTERN AFPillBatterySpec AFComputePillBatterySpec(BOOL batteryPinned,
                                                             AFBatteryDisplayInfo info);

/** @brief 校验外接键盘本地 HUD 隐藏/恢复快捷键（主 ⌘⇧H，兼容 Ctrl+Cmd+G / Ctrl+Alt+G）。 */
FOUNDATION_EXTERN BOOL AFIsHudToggleShortcut(uint16_t hidUsage,
                                             BOOL ctrl,
                                             BOOL shift,
                                             BOOL alt,
                                             BOOL cmd);

/** @brief 软键盘顶栏与独立悬浮快捷胶囊支持的快捷动作（纯 Foundation，兼容 AfarHostTests）。 */
typedef NS_ENUM(NSInteger, AFStreamShortcutAction) {
  AFStreamShortcutPasteHost = 0,
  AFStreamShortcutPasteIpad = 1,
  AFStreamShortcutCopy = 2,
  AFStreamShortcutSelectAll = 3,
  AFStreamShortcutCtrlC = 4,
  AFStreamShortcutTab = 5,
  AFStreamShortcutEsc = 6,
  AFStreamShortcutReturn = 7,
  AFStreamShortcutArrowLeft = 8,
  AFStreamShortcutArrowUp = 9,
  AFStreamShortcutArrowDown = 10,
  AFStreamShortcutArrowRight = 11,
  AFStreamShortcutBackspace = 12
};

/** @brief 单个快捷动作对应的 USB HID 组合键映射或 iPad 剪贴板文本注入标识。 */
typedef struct AFStreamShortcutChord {
  uint16_t modifierUsage;
  uint16_t keyUsage;
  BOOL isPasteIpad;
} AFStreamShortcutChord;

/** @brief 按宿主 OS（Mac=LGUI / Windows=LCTRL）计算快捷动作的 HID 键码（纯 Foundation，可单测）。 */
FOUNDATION_EXTERN AFStreamShortcutChord AFStreamShortcutChordForAction(AFStreamShortcutAction action,
                                                                       BOOL isMacHost);

/** @brief HUD 命中测试用纯矩形描述（避免依赖 CoreGraphics/UIKit，兼容 AfarHostTests）。 */
typedef struct AFHudHitRect {
  BOOL visible;
  double x;
  double y;
  double width;
  double height;
} AFHudHitRect;

/** @brief 判定触控/悬停坐标是否命中可见 HUD（任一弹层 / 胶囊 / 展开栏 / 悬浮快捷胶囊）。 */
FOUNDATION_EXTERN BOOL AFIsPointInVisibleHud(BOOL anyOverlayVisible,
                                             double px,
                                             double py,
                                             const AFHudHitRect * _Nullable rects,
                                             NSUInteger count);

/** @brief 计算独立悬浮快捷胶囊当前是否应显示（软键盘弹起、弹层打开、HUD 隐藏或离场时自动隐藏）。 */
FOUNDATION_EXTERN BOOL AFShouldShowFloatingShortcutBar(BOOL userVisible,
                                                       BOOL softKeyboardActive,
                                                       BOOL anyOverlayVisible,
                                                       BOOL hudHidden,
                                                       BOOL inactiveOrClosed);

/** @brief 「贴平板」UTF-8 单次注入安全上限（字节，防打满 64 槽 txq 与卡主线程）。 */
FOUNDATION_EXTERN const NSUInteger kAFIpadPasteMaxUtf8Bytes;

/** @brief 「贴平板」剪贴板文本前置校验结果（纯 Foundation，可单测）。 */
typedef NS_ENUM(NSInteger, AFStreamIpadPasteCheckResult) {
  AFStreamIpadPasteEmpty = 0,
  AFStreamIpadPasteValid = 1,
  AFStreamIpadPasteTooLong = 2
};

/** @brief 校验 iPad 剪贴板文本是否可安全注入（空 / 合法 / 超过 8KB UTF-8 上限）。 */
FOUNDATION_EXTERN AFStreamIpadPasteCheckResult AFStreamCheckIpadPasteText(NSString * _Nullable text);

/** @brief 「贴平板」PNG 截图同步单次体积上限（10MB）。 */
FOUNDATION_EXTERN const NSUInteger kAFStreamClipboardPngMaxBytes;

/** @brief 校验待同步到电脑剪贴板的 PNG 二进制数据（非空、长度 [24B, 10MB]、前 8B PNG 魔数）。 */
FOUNDATION_EXTERN BOOL AFStreamValidateClipboardPngData(NSData * _Nullable data);

/** @brief 软键盘避让画面上移模式（纯 Foundation，兼容 AfarHostTests）。 */
typedef NS_ENUM(NSInteger, AFKeyboardPanMode) {
  AFKeyboardPanAuto = 0,
  AFKeyboardPanForceUp = 1,
  AFKeyboardPanForceReset = 2
};

/** @brief 软键盘避让默认安全边距（pt，56pt 在 44pt 键盘工具条上方留出适度呼吸空间）。 */
FOUNDATION_EXTERN const double kAFKeyboardAvoidanceDefaultMarginPt;

/** @brief 判定键盘与宿主视图的交集矩形是否属于底部停靠常规键盘（过滤浮空小键盘与离屏态）。 */
FOUNDATION_EXTERN BOOL AFIsDockedKeyboardFrame(double viewWidth,
                                               double viewHeight,
                                               double interWidth,
                                               double interHeight,
                                               double interMaxY);

/** @brief 计算软键盘弹起时视频层应上移的距离（pt，纯 Foundation，零 UIKit/CG 依赖，可单测）。 */
FOUNDATION_EXTERN double AFComputeKeyboardAvoidanceShiftY(double viewHeight,
                                                          double keyboardTopY,
                                                          double anchorViewY,
                                                          BOOL hasAnchor,
                                                          double breathingMargin,
                                                          AFKeyboardPanMode mode);

/** @brief 切设备弹层布局规格（屏幕排列置顶 + 显式滚动条限高 280pt + 底部断开连接）。 */
typedef struct AFSwitchOverlayLayoutSpec {
  BOOL showArrangeTop;
  BOOL arrangeAboveDeviceList;
  BOOL showsVerticalScrollIndicator;
  double scrollMaxHeightPt;
  BOOL showDisconnectFooter;
} AFSwitchOverlayLayoutSpec;

/** @brief 计算切设备弹层布局规格（纯 Foundation，可单测）。 */
FOUNDATION_EXTERN AFSwitchOverlayLayoutSpec AFComputeSwitchOverlayLayoutSpec(BOOL supportsVirtualDisplay);

/** @brief 屏幕排列「扩展屏 / 复制主屏」分段按钮状态规格。 */
typedef struct AFArrangeModeSpec {
  BOOL extendHighlighted;
  BOOL mirrorHighlighted;
  BOOL extendEnabled;
  BOOL mirrorEnabled;
  BOOL showSingleDisplayMirrorHint;
  BOOL canvasVisible;
} AFArrangeModeSpec;

/** @brief 计算屏幕排列分段按钮与画布可见性状态（纯 Foundation，可单测）。 */
FOUNDATION_EXTERN AFArrangeModeSpec AFComputeArrangeModeSpec(BOOL hasLoadedSnapshot,
                                                             NSUInteger displayCount,
                                                             BOOL mirrored,
                                                             BOOL applying);

/** @brief 点击 HUD「声音」按钮的行为分发（Win/Mac 双端统一弹双开关浮层）。 */
typedef NS_ENUM(NSInteger, AFHudAudioTapAction) {
  AFHudAudioTapIgnore = 0,
  AFHudAudioTapOpenOverlay = 1,
  AFHudAudioTapDismissOverlay = 2
};

/** @brief 计算点击 HUD「声音」按钮的响应动作（纯 Foundation，可单测）。 */
FOUNDATION_EXTERN AFHudAudioTapAction AFComputeHudAudioTapBehavior(BOOL hasAudioPort,
                                                                   BOOL audioOverlayVisible);

/** @brief 按 /direct/start host_os -> AFMacEntry.hostOs -> supportsSidecar 三级优先级派生 isMacHost。 */
FOUNDATION_EXTERN BOOL AFDeriveIsMacHost(NSString * _Nullable startHostOs,
                                         NSString * _Nullable entryHostOs,
                                         BOOL fallbackIsMac);

/** @brief 判断任意 HUD 弹层（切设备 / 屏幕排列 / 声音与麦）是否处于打开态。 */
FOUNDATION_EXTERN BOOL AFIsAnyHudOverlayVisible(BOOL switchVisible,
                                                BOOL arrangeVisible,
                                                BOOL audioVisible);

/** @brief 串流视图 viewWillDisappear 时的指针交互处置策略（防最小化误删 pointerInteraction）。 */
typedef NS_ENUM(NSInteger, AFStreamDisappearPointerPolicy) {
  AFStreamPointerKeepAsIs = 0,
  AFStreamPointerDisableOnly = 1,
  AFStreamPointerDisableAndRemove = 2
};

/** @brief 计算 viewWillDisappear 指针处置策略（仅 closed 移除交互，minimizedToHome 仅禁用）。 */
FOUNDATION_EXTERN AFStreamDisappearPointerPolicy AFComputeStreamDisappearPointerPolicy(BOOL closed,
                                                                                       BOOL minimizedToHome);

/** @brief 计算应用回前台时串流视图是否应自动唤醒（minimizedToHome 期间严禁误唤醒）。 */
FOUNDATION_EXTERN BOOL AFShouldResumeStreamOnBecomeActive(BOOL closed,
                                                          BOOL minimizedToHome,
                                                          BOOL inBackground);

/** @brief 判断串流音频引擎（下行播放与上行麦）当前是否允许被激活或唤醒（最小化回主页期间严禁误拉起）。 */
FOUNDATION_EXTERN BOOL AFShouldAllowStreamAudioActive(BOOL closed,
                                                      BOOL inBackground,
                                                      BOOL minimizedToHome);

/** @brief HUD「切设备」弹层中的单台已配对设备项（纯 Foundation，可单测）。 */
@interface AFSwitchDeviceItem : NSObject <NSCopying>

@property (nonatomic, copy) NSString *macId;
@property (nonatomic, copy) NSString *name;
@property (nonatomic, assign) BOOL isCurrent;
@property (nonatomic, assign) BOOL canSwitch;
@property (nonatomic, assign) BOOL probing;
@property (nonatomic, copy) NSString *statusText;

@end

/** @brief 截取切设备短探测优先地址（过滤空串、去重且最多前 maxCount 个，纯 Foundation，可单测）。 */
FOUNDATION_EXTERN NSArray<NSString *> *AFSwitchProbeAddrs(NSArray<NSString *> * _Nullable addrs,
                                                          NSUInteger maxCount);

/** @brief 判定切设备增量列表快照是否允许应用到 UI（防止切换中或过期请求覆盖界面）。 */
FOUNDATION_EXTERN BOOL AFShouldApplySwitchListUpdate(BOOL closed,
                                                     BOOL overlayVisible,
                                                     BOOL switchingDevice,
                                                     NSUInteger reqGen,
                                                     NSUInteger currentGen);

/** @brief 悬浮胶囊停靠边（左/右/顶三边停靠，刻意不停靠底边以避免与 iPadOS Home 条冲突）。 */
typedef NS_ENUM(NSInteger, AFHudDockEdge) {
  AFHudDockLeft = 0,
  AFHudDockRight = 1,
  AFHudDockTop = 2
};

/** @brief 悬浮胶囊停靠位置纯计算结果。 */
typedef struct AFHudDockResult {
  AFHudDockEdge edge;
  double targetX;
  double targetY;
} AFHudDockResult;

/** @brief 顶边磁吸阈值（pt）：距顶边不超过此值时吸附到顶边并保持水平落点。 */
FOUNDATION_EXTERN const double kAFHudDockTopMagnetPt;

/** @brief 拖拽松手后计算三边（左/右/顶）停靠目标与坐标（纯 Foundation，可单测）。 */
FOUNDATION_EXTERN AFHudDockResult AFComputeHudDockPosition(double curX,
                                                           double curY,
                                                           double minX,
                                                           double maxX,
                                                           double minY,
                                                           double maxY);

/** @brief 旋转或窗口尺寸变化时按既有停靠边重新夹紧胶囊坐标（纯 Foundation，可单测）。 */
FOUNDATION_EXTERN AFHudDockResult AFClampHudDockedPosition(AFHudDockEdge edge,
                                                           double curX,
                                                           double curY,
                                                           double minX,
                                                           double maxX,
                                                           double minY,
                                                           double maxY);

typedef void (^AFStreamDismissBlock)(AFStreamExitReason reason, NSString *_Nullable message);

/**
 * @brief 单次直连会话的不可变/配置参数（来自 POST /direct/start 响应与本地 Mac 条目）。
 */
@interface AFStreamSessionConfig : NSObject <NSCopying>

@property (nonatomic, copy) NSString *macId;
@property (nonatomic, copy) NSString *macName;
@property (nonatomic, copy) NSString *host;
@property (nonatomic, assign) uint16_t videoPort;
@property (nonatomic, assign) uint16_t inputPort;
@property (nonatomic, assign) uint16_t audioPort;
@property (nonatomic, assign) BOOL audioDownAvailable;
@property (nonatomic, assign) BOOL audioUpAvailable;
@property (nonatomic, copy, nullable) NSString *audioErr;
@property (nonatomic, copy) NSString *sessionIdHex;
@property (nonatomic, copy) NSString *masterKeyB64;
@property (nonatomic, copy) NSString *expectedMacFpHex;
@property (nonatomic, copy) NSString *tlsCertSha256Hex;
@property (nonatomic, assign) uint16_t width;
@property (nonatomic, assign) uint16_t height;
@property (nonatomic, assign) uint16_t fps;
@property (nonatomic, assign) BOOL chroma444;
@property (nonatomic, assign) BOOL noCursor;
@property (nonatomic, assign) BOOL useChineseUI;
@property (nonatomic, assign) BOOL isMacHost;
@property (nonatomic, assign) BOOL supportsSidecar;
@property (nonatomic, assign) BOOL supportsVirtualDisplay;
@property (nonatomic, assign) BOOL nativeTouch;
@property (nonatomic, assign) BOOL micEnabled;
@property (nonatomic, assign) NSUInteger pairedDeviceCount;

/** @brief 结束会话时擦除内存中的 masterKeyB64 引用。 */
- (void)clearSecrets;

@end

/**
 * @brief 日常直连原生指针可见性状态机（纯 Foundation，无 UIKit 依赖，兼容 AfarHostTests）。
 */
@interface AFNativePointerState : NSObject

@property (nonatomic, assign, readonly) BOOL noCursorEnabled;
@property (nonatomic, assign, readonly) BOOL pointerHiddenByTouch;
@property (nonatomic, assign, readonly) BOOL hasHiddenPointerAnchor;
@property (nonatomic, assign, readonly) double hiddenPointerAnchorX;
@property (nonatomic, assign, readonly) double hiddenPointerAnchorY;
@property (nonatomic, assign, readonly) BOOL hasLastIndirectPointerPt;
@property (nonatomic, assign, readonly) double lastIndirectPointerX;
@property (nonatomic, assign, readonly) double lastIndirectPointerY;

- (instancetype)initWithNoCursor:(BOOL)noCursor;
- (BOOL)updateNoCursorEnabled:(BOOL)noCursor;
- (BOOL)shouldHidePointerClosed:(BOOL)closed inBackground:(BOOL)inBackground;
- (BOOL)handleDirectOrPencilInteraction;
- (BOOL)handleIndirectPointerTouchBeganAtX:(double)x y:(double)y;
- (BOOL)handleIndirectPointerHoverAtX:(double)x y:(double)y;
- (BOOL)handleTrackpadScrollOrPinch;
- (BOOL)handleTrackpadScrollAtX:(double)x y:(double)y;
- (void)resetForForegroundResume;

@end

/** @brief 单指直连触控状态机状态（单指直拖 >=6pt 立即左键拖移 + 0.55s 静止蓄力松手右键 + 轻点左键连击）。 */
typedef NS_ENUM(NSInteger, AFFingerState) {
  AFFingerIdle = 0,
  AFFingerPending = 1,
  AFFingerScrolling = 2,
  AFFingerHoldArmed = 3,
  AFFingerLeftDrag = 4
};

/** @brief 单指直连触控状态机输出的动作指令。 */
typedef NS_ENUM(NSInteger, AFFingerAction) {
  AFFingerActionNone = 0,
  AFFingerActionEmitLeftClick = 1,
  AFFingerActionEmitRightClick = 2,
  AFFingerActionBeginScroll = 3,
  AFFingerActionContinueScroll = 4,
  AFFingerActionEndScrollInertia = 5,
  AFFingerActionBeginLeftDrag = 6,
  AFFingerActionMoveLeftDrag = 7,
  AFFingerActionEndLeftDrag = 8,
  AFFingerActionHoldArmed = 9
};

/** @brief 单指蓄力环静默延迟（秒）：短按与直拖不闪烁。 */
FOUNDATION_EXTERN const double kAFFingerHoldRingDelaySec;
/** @brief 单指静止按住进入 HoldArmed 阈值（秒，0.55s）。 */
FOUNDATION_EXTERN const double kAFFingerLongPressSec;
/** @brief 单指落点后立即进入左键拖移的位移阈值（pt，6pt）。 */
FOUNDATION_EXTERN const double kAFFingerDirectDragSlopPt;
/** @brief 历史保留容差常量（pt）。 */
FOUNDATION_EXTERN const double kAFFingerHoldDragSlopPt;
/** @brief 历史保留容差常量（pt，与 AF_TOUCH_SCROLL_SLOP_PT 对齐）。 */
FOUNDATION_EXTERN const double kAFFingerScrollSlopPt;

/**
 * @brief 单指直连触控纯状态机（纯 Foundation，无 UIKit 依赖，兼容 AfarHostTests）。
 */
@interface AFDirectFingerStateMachine : NSObject

@property (nonatomic, assign, readonly) AFFingerState state;
@property (nonatomic, assign, readonly) BOOL brakedInertia;
@property (nonatomic, assign, readonly) double startX;
@property (nonatomic, assign, readonly) double startY;
@property (nonatomic, assign, readonly) double lastX;
@property (nonatomic, assign, readonly) double lastY;

- (AFFingerState)beginAtX:(double)x
                        y:(double)y
                   timeMs:(double)tsMs
            brakedInertia:(BOOL)brakedInertia;
- (double)activeHoldTimeoutSec;
- (AFFingerAction)handleHoldTimerFired;
- (AFFingerAction)moveToX:(double)x y:(double)y;
- (AFFingerAction)endAtX:(double)x
                       y:(double)y
                  timeMs:(double)tsMs
               cancelled:(BOOL)cancelled;
- (AFFingerAction)interruptAndClearTapHistory;

@end

/**
 * @brief AFStreamCrypto.swift -> AFStreamViewController.m 回调协议。
 */
@protocol AFStreamCryptoDelegate <NSObject>

- (void)streamCryptoDidConnect;
- (void)streamCryptoDidReceiveVideoFrame:(NSData *)payload
                                   flags:(uint32_t)flags
                                frameSeq:(uint32_t)frameSeq
                               captureUs:(uint64_t)captureUs;
- (void)streamCryptoDidUpdateSecureInput:(BOOL)active;
- (void)streamCryptoDidUpdateRttMs:(uint32_t)rttMs;
- (void)streamCryptoDidDisconnectWithError:(nullable NSError *)error
                                authFailed:(BOOL)authFailed;

@end

/**
 * @brief AFStreamAudioCrypto.swift -> AFStreamViewController.m 音频通道状态回调协议。
 */
@protocol AFStreamAudioCryptoDelegate <NSObject>

- (void)streamAudioCryptoDidUpdateActive:(BOOL)downActive statusCode:(uint8_t)statusCode;
- (void)streamAudioCryptoDidEncounterNoOutputDevice;
- (void)streamAudioCryptoDidRecoverOutputDevice;

@end

/**
 * @brief AFStreamInput.m -> AFStreamCrypto.swift 输入事件下沉协议（严格 ≤ 5 参数风格）。
 */
@protocol AFStreamInputSink <NSObject>

- (void)addRelativeDeltaX:(int32_t)dx dy:(int32_t)dy;
- (void)addScrollDeltaX:(int32_t)wx wy:(int32_t)wy;
- (void)sendAbsoluteX:(float)nx y:(float)ny;
- (void)sendMouseButton:(uint8_t)btn
                   down:(BOOL)down
                 hasAbs:(BOOL)hasAbs
                     nx:(float)nx
                     ny:(float)ny;
- (void)sendKeyHidUsage:(uint16_t)hidUsage down:(BOOL)down;
- (void)sendKeyChordWithModifier:(uint16_t)modifierUsage key:(uint16_t)keyUsage;
- (void)sendZoomSteps:(int32_t)steps;
- (void)sendCopyChord;
- (void)sendPencilPhase:(uint8_t)phase
                     nx:(float)nx
                     ny:(float)ny
               pressure:(float)pressure
                  tiltX:(float)tiltX
                  tiltY:(float)tiltY;
- (void)sendTouchContact:(uint8_t)contactId
                   phase:(uint8_t)phase
                      nx:(float)nx
                      ny:(float)ny;
- (void)sendTextCommit:(NSString *)utf8Text;
- (void)sendReleaseAll;
- (void)requestIdr;

@end

NS_ASSUME_NONNULL_END

#endif /* AF_STREAM_TYPES_H */
