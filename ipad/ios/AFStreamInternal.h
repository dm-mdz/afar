/**
 ******************************************************************************
 * @file    AFStreamInternal.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AFStreamViewController 瘦身内部扩展接口（iOS 专用）。
 ******************************************************************************
 */

#ifndef AF_STREAM_INTERNAL_H
#define AF_STREAM_INTERNAL_H

#import "AFStreamViewController.h"

#if TARGET_OS_IPHONE

#import "AFStreamAudioCoordinator.h"
#import "AFStreamDecoder.h"
#import "AFStreamHudController.h"
#import "AFStreamInput.h"
#import "AFStreamKeyboardAvoidance.h"
#import "AFStreamShortcutBarController.h"
#import "AFStreamSwitchPopoverController.h"
#import "Afar-Swift.h"

NS_ASSUME_NONNULL_BEGIN

@interface AFStreamViewController () <AFStreamCryptoDelegate,
                                      AFStreamDecoderDelegate,
                                      AFStreamInputDelegate,
                                      AFStreamHudControllerDelegate,
                                      AFStreamSwitchPopoverDelegate,
                                      AFStreamShortcutBarDelegate,
                                      UIPointerInteractionDelegate>

@property (nonatomic, strong, readwrite) AFStreamSessionConfig *config;
@property (atomic, strong, nullable) AFStreamCrypto *crypto;
@property (atomic, strong, nullable) AFStreamDecoder *decoder;
@property (atomic, strong, nullable) AFStreamInput *input;
@property (atomic, assign, readwrite) BOOL closed;
@property (nonatomic, assign, readwrite) BOOL minimizedToHome;
@property (nonatomic, assign) BOOL inBackground;
@property (nonatomic, assign) BOOL switchingToProDraw;

@property (nonatomic, strong) UIView *videoHostView;
@property (nonatomic, strong, nullable) UIPointerInteraction *videoPointerInteraction;
@property (nonatomic, strong) AFNativePointerState *pointerState;
@property (nonatomic, strong, nullable) UITapGestureRecognizer *hudRestoreTapRecognizer;

@property (nonatomic, strong, nullable) AFStreamAudioCoordinator *audioCoordinator;
@property (nonatomic, strong) AFStreamHudController *hudController;
@property (nonatomic, strong) AFStreamSwitchPopoverController *switchPopoverController;
@property (nonatomic, strong) AFStreamShortcutBarController *shortcutBarController;
@property (nonatomic, strong) AFStreamKeyboardAvoidance *keyboardAvoidance;

@end

NS_ASSUME_NONNULL_END
#endif /* TARGET_OS_IPHONE */

#endif /* AF_STREAM_INTERNAL_H */
