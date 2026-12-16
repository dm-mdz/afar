/**
 ******************************************************************************
 * @file    AFArrangeCanvasView.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 直连全屏 HUD 原生屏幕排列画布视图声明（调用 af_ipad_layout.c，iOS 专用）。
 ******************************************************************************
 */

#ifndef AF_ARRANGE_CANVAS_VIEW_H
#define AF_ARRANGE_CANVAS_VIEW_H

#include "af_ipad_layout.h"
#import <Foundation/Foundation.h>

#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

@class AFArrangeCanvasView;

@protocol AFArrangeCanvasViewDelegate <NSObject>

- (void)arrangeCanvasView:(AFArrangeCanvasView *)canvas didSelectIndex:(NSInteger)index;
- (void)arrangeCanvasViewDidModifyDraft:(AFArrangeCanvasView *)canvas;

@end

@interface AFArrangeCanvasView : UIView

@property (nonatomic, weak, nullable) id<AFArrangeCanvasViewDelegate> delegate;
@property (nonatomic, assign) BOOL useChineseUI;
@property (nonatomic, assign, readonly) uint32_t itemCount;
@property (nonatomic, assign, readonly) BOOL mirrored;
@property (nonatomic, assign, readonly) NSInteger selectedIndex;

- (void)setItems:(const af_ipad_layout_item_t *)items
           count:(uint32_t)count
        mirrored:(BOOL)mirrored;
- (void)selectIndex:(NSInteger)index;
- (void)setSelectedAsMain;
- (void)applyQuickSide:(const char *)side;
- (BOOL)itemAtIndex:(NSInteger)index outItem:(af_ipad_layout_item_t *)outItem;
- (uint32_t)copyItemsOut:(af_ipad_layout_item_t *)outItems maxCount:(uint32_t)maxCount;

@end

NS_ASSUME_NONNULL_END
#endif /* TARGET_OS_IPHONE */

#endif /* AF_ARRANGE_CANVAS_VIEW_H */
