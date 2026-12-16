/**
 ******************************************************************************
 * @file    AFStreamAudioOverlayView.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 直连全屏深色液态毛玻璃声音与麦克风开关弹层视图。
 ******************************************************************************
 */

#ifndef AF_STREAM_AUDIO_OVERLAY_VIEW_H
#define AF_STREAM_AUDIO_OVERLAY_VIEW_H

#import <Foundation/Foundation.h>

#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

@interface AFStreamAudioOverlayView : UIView

@property (nonatomic, copy, nullable) void (^onRequestClose)(void);
@property (nonatomic, copy, nullable) void (^onToggleAudioDown)(BOOL enabled);
@property (nonatomic, copy, nullable) void (^onToggleMicUp)(BOOL enabled);

- (instancetype)initWithChineseUI:(BOOL)useChineseUI
                      audioDownOn:(BOOL)audioDownOn
                     micAvailable:(BOOL)micAvailable
                            micOn:(BOOL)micOn;
- (void)syncAudioDown:(BOOL)audioDownOn micOn:(BOOL)micOn;

@end

NS_ASSUME_NONNULL_END
#endif /* TARGET_OS_IPHONE */

#endif /* AF_STREAM_AUDIO_OVERLAY_VIEW_H */
