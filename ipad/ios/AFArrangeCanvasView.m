/**
 ******************************************************************************
 * @file    AFArrangeCanvasView.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 直连全屏 HUD 纯原生屏幕排列画布（32pt 磁吸、虚线对齐、拖黑条换主屏、镜像与单屏空态）。
 ******************************************************************************
 */

#import "AFArrangeCanvasView.h"

#if TARGET_OS_IPHONE

#include <math.h>
#include <string.h>

static UIColor *AFInk(void) { return [UIColor colorWithWhite:17.0 / 255.0 alpha:1.0]; }
static UIColor *AFSub(void) { return [UIColor colorWithWhite:107.0 / 255.0 alpha:1.0]; }
static UIColor *AFYel(void) { return [UIColor colorWithRed:1.0 green:228.0 / 255.0 blue:92.0 / 255.0 alpha:1.0]; }
static UIColor *AFYelSoft(void) { return [UIColor colorWithRed:1.0 green:251.0 / 255.0 blue:224.0 / 255.0 alpha:1.0]; }

static void AFDrawCentered(NSString *s, CGRect r, UIFont *font, UIColor *color) {
  NSMutableParagraphStyle *ps = [[NSMutableParagraphStyle alloc] init];
  ps.alignment = NSTextAlignmentCenter;
  ps.lineBreakMode = NSLineBreakByTruncatingTail;
  [s drawInRect:r withAttributes:@{
    NSFontAttributeName : font, NSForegroundColorAttributeName : color, NSParagraphStyleAttributeName : ps
  }];
}

@interface AFArrangeCanvasView () {
  af_ipad_layout_item_t _items[AF_IPAD_LAYOUT_MAX];
  af_ipad_layout_item_t _dragBase[AF_IPAD_LAYOUT_MAX];
  uint32_t _count;
  af_ipad_snap_guide_t _guide;
}
@property (nonatomic, assign, readwrite) BOOL mirrored;
@property (nonatomic, assign, readwrite) NSInteger selectedIndex;
@property (nonatomic, assign) CGFloat viewScale, offX, offY;
@property (nonatomic, assign) NSInteger dragIdx, mbDropIdx;
@property (nonatomic, assign) BOOL draggingMenubar;
@property (nonatomic, assign) CGPoint mbGhostPt;
@end

@implementation AFArrangeCanvasView

- (instancetype)initWithFrame:(CGRect)frame {
  self = [super initWithFrame:frame];
  if (self != nil) {
    _dragIdx = -1; _mbDropIdx = -1; _selectedIndex = -1; _viewScale = 0.12;
    self.backgroundColor = [UIColor colorWithRed:250.0 / 255.0 green:250.0 / 255.0 blue:247.0 / 255.0 alpha:1.0];
    self.layer.cornerRadius = 14.0;
    self.layer.borderWidth = 2.0;
    self.layer.borderColor = AFInk().CGColor;
    self.clipsToBounds = YES;
    NSArray *types = @[ @(UITouchTypeDirect), @(UITouchTypePencil), @(UITouchTypeIndirectPointer) ];
    UIPanGestureRecognizer *pan = [[UIPanGestureRecognizer alloc] initWithTarget:self action:@selector(handlePan:)];
    pan.allowedTouchTypes = types;
    [self addGestureRecognizer:pan];
    UITapGestureRecognizer *tap = [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(handleTap:)];
    tap.allowedTouchTypes = types;
    [self addGestureRecognizer:tap];
  }
  return self;
}

- (uint32_t)itemCount { return _count; }

- (void)setItems:(const af_ipad_layout_item_t *)items count:(uint32_t)count mirrored:(BOOL)mirrored {
  _count = (items != NULL && count <= AF_IPAD_LAYOUT_MAX) ? count : 0u;
  if (_count > 0u) { memcpy(_items, items, sizeof(af_ipad_layout_item_t) * _count); }
  self.mirrored = mirrored;
  self.dragIdx = -1; self.draggingMenubar = NO; self.mbDropIdx = -1;
  memset(&_guide, 0, sizeof(_guide));
  if (_count == 0u) {
    self.selectedIndex = -1;
  } else if (self.selectedIndex < 0 || (uint32_t)self.selectedIndex >= _count) {
    self.selectedIndex = 0;
    for (uint32_t i = 0u; i < _count; i++) {
      if (_items[i].eRole == AF_IPAD_LROLE_IPAD) { self.selectedIndex = (NSInteger)i; break; }
    }
  }
  [self recomputeTransform];
  [self setNeedsDisplay];
}

- (void)selectIndex:(NSInteger)index {
  if (index < 0 || (uint32_t)index >= _count) { return; }
  self.selectedIndex = index;
  [self setNeedsDisplay];
}

- (void)setSelectedAsMain {
  if (_count < 2u || self.mirrored || self.selectedIndex < 0 || (uint32_t)self.selectedIndex >= _count) { return; }
  for (uint32_t i = 0u; i < _count; i++) { _items[i].bMain = ((NSInteger)i == self.selectedIndex); }
  (void)af_ipad_layout_normalize(_items, _count, _items[self.selectedIndex].acKey);
  [self recomputeTransform]; [self setNeedsDisplay];
  [self.delegate arrangeCanvasViewDidModifyDraft:self];
}

- (void)applyQuickSide:(const char *)side {
  if (_count < 2u || self.mirrored || side == NULL || self.selectedIndex < 0 || (uint32_t)self.selectedIndex >= _count) { return; }
  if (0 == af_ipad_layout_quick_place(_items, _count, (uint32_t)self.selectedIndex, side)) {
    [self recomputeTransform]; [self setNeedsDisplay];
    [self.delegate arrangeCanvasViewDidModifyDraft:self];
  }
}

- (BOOL)itemAtIndex:(NSInteger)index outItem:(af_ipad_layout_item_t *)outItem {
  if (outItem == NULL || index < 0 || (uint32_t)index >= _count) { return NO; }
  *outItem = _items[index];
  return YES;
}

- (uint32_t)copyItemsOut:(af_ipad_layout_item_t *)outItems maxCount:(uint32_t)maxCount {
  if (outItems == NULL || _count == 0u) { return 0u; }
  uint32_t n = (_count < maxCount) ? _count : maxCount;
  memcpy(outItems, _items, sizeof(af_ipad_layout_item_t) * n);
  return n;
}

- (void)layoutSubviews {
  [super layoutSubviews];
  if (self.dragIdx < 0) { [self recomputeTransform]; }
  [self setNeedsDisplay];
}

- (void)recomputeTransform {
  CGRect b = self.bounds;
  if (_count == 0u || b.size.width < 10.0 || b.size.height < 10.0) { return; }
  CGFloat minX = (CGFloat)_items[0].i32X, minY = (CGFloat)_items[0].i32Y;
  CGFloat maxX = minX + (CGFloat)_items[0].u32W, maxY = minY + (CGFloat)_items[0].u32H;
  for (uint32_t i = 1u; i < _count; i++) {
    CGFloat x0 = (CGFloat)_items[i].i32X, y0 = (CGFloat)_items[i].i32Y;
    minX = MIN(minX, x0); minY = MIN(minY, y0);
    maxX = MAX(maxX, x0 + (CGFloat)_items[i].u32W); maxY = MAX(maxY, y0 + (CGFloat)_items[i].u32H);
  }
  CGFloat sx = (b.size.width - 68.0) / (MAX(maxX - minX, 1600.0) + 800.0);
  CGFloat sy = (b.size.height - 64.0) / (MAX(maxY - minY, 1000.0) + 640.0);
  self.viewScale = MAX(0.045, MIN(0.14, MIN(sx, sy)));
  self.offX = b.size.width * 0.5 - ((minX + maxX) * 0.5) * self.viewScale;
  self.offY = b.size.height * 0.5 - ((minY + maxY) * 0.5) * self.viewScale;
}

- (CGRect)rectForItemIndex:(uint32_t)idx {
  const af_ipad_layout_item_t *it = &_items[idx];
  return CGRectMake(self.offX + (CGFloat)it->i32X * self.viewScale,
                    self.offY + (CGFloat)it->i32Y * self.viewScale,
                    MAX(82.0, (CGFloat)it->u32W * self.viewScale),
                    MAX(58.0, (CGFloat)it->u32H * self.viewScale));
}

- (NSInteger)hitTestTileAtPoint:(CGPoint)pt {
  if (self.selectedIndex >= 0 && (uint32_t)self.selectedIndex < _count &&
      CGRectContainsPoint([self rectForItemIndex:(uint32_t)self.selectedIndex], pt)) {
    return self.selectedIndex;
  }
  for (NSInteger i = (NSInteger)_count - 1; i >= 0; i--) {
    if (CGRectContainsPoint([self rectForItemIndex:(uint32_t)i], pt)) { return i; }
  }
  return -1;
}

- (void)handleTap:(UITapGestureRecognizer *)tap {
  if (_count < 2u || self.mirrored) { return; }
  NSInteger hit = [self hitTestTileAtPoint:[tap locationInView:self]];
  if (hit >= 0) {
    self.selectedIndex = hit; [self setNeedsDisplay];
    [self.delegate arrangeCanvasView:self didSelectIndex:hit];
  }
}

- (void)finishPanWithState:(UIGestureRecognizerState)st {
  if (self.draggingMenubar) {
    NSInteger src = self.dragIdx, dst = self.mbDropIdx;
    self.draggingMenubar = NO; self.dragIdx = -1; self.mbDropIdx = -1;
    if (st == UIGestureRecognizerStateEnded && dst >= 0 && dst != src && (uint32_t)dst < _count) {
      self.selectedIndex = dst;
      for (uint32_t i = 0u; i < _count; i++) { _items[i].bMain = ((NSInteger)i == dst); }
      (void)af_ipad_layout_normalize(_items, _count, _items[dst].acKey);
      [self recomputeTransform];
      [self.delegate arrangeCanvasView:self didSelectIndex:dst];
      [self.delegate arrangeCanvasViewDidModifyDraft:self];
    }
    [self setNeedsDisplay];
    return;
  }
  NSInteger idx = self.dragIdx;
  self.dragIdx = -1;
  memset(&_guide, 0, sizeof(_guide));
  if (st == UIGestureRecognizerStateEnded && idx >= 0 && (uint32_t)idx < _count) {
    const char *anchor = NULL;
    for (uint32_t i = 0u; i < _count; i++) {
      if ((NSInteger)i != idx && (_items[i].bMain || anchor == NULL)) {
        anchor = _items[i].acKey;
        if (_items[i].bMain) { break; }
      }
    }
    (void)af_ipad_layout_normalize(_items, _count, anchor);
    [self recomputeTransform];
    [self.delegate arrangeCanvasViewDidModifyDraft:self];
  } else {
    memcpy(_items, _dragBase, sizeof(af_ipad_layout_item_t) * _count);
  }
  [self setNeedsDisplay];
}

- (void)handlePan:(UIPanGestureRecognizer *)pan {
  if (_count < 2u || self.mirrored) { return; }
  CGPoint loc = [pan locationInView:self];
  if (pan.state == UIGestureRecognizerStateBegan) {
    NSInteger hit = [self hitTestTileAtPoint:loc];
    if (hit < 0) { self.dragIdx = -1; return; }
    memcpy(_dragBase, _items, sizeof(af_ipad_layout_item_t) * _count);
    self.dragIdx = hit;
    self.draggingMenubar = (_items[hit].bMain && loc.y <= [self rectForItemIndex:(uint32_t)hit].origin.y + 24.0);
    if (self.draggingMenubar) {
      self.mbGhostPt = loc; self.mbDropIdx = hit;
    } else if (self.selectedIndex != hit) {
      self.selectedIndex = hit;
      [self.delegate arrangeCanvasView:self didSelectIndex:hit];
    }
    [self setNeedsDisplay];
    return;
  }
  if (self.dragIdx < 0) { return; }
  if (pan.state == UIGestureRecognizerStateChanged) {
    if (self.draggingMenubar) {
      self.mbGhostPt = loc; self.mbDropIdx = [self hitTestTileAtPoint:loc];
    } else {
      CGPoint tr = [pan translationInView:self];
      memcpy(_items, _dragBase, sizeof(af_ipad_layout_item_t) * _count);
      _items[self.dragIdx].i32X = _dragBase[self.dragIdx].i32X + (int32_t)llround((double)(tr.x / self.viewScale));
      _items[self.dragIdx].i32Y = _dragBase[self.dragIdx].i32Y + (int32_t)llround((double)(tr.y / self.viewScale));
      (void)af_ipad_layout_snap(_items, _count, (uint32_t)self.dragIdx, &_guide);
    }
    [self setNeedsDisplay];
    return;
  }
  [self finishPanWithState:pan.state];
}

#pragma mark - Drawing

- (void)drawSingleOrMirroredInRect:(CGRect)rect {
  BOOL zh = self.useChineseUI;
  if (_count < 2u) {
    CGRect box = CGRectMake((rect.size.width - 54.0) * 0.5, rect.size.height * 0.5 - 48.0, 54.0, 36.0);
    UIBezierPath *bp = [UIBezierPath bezierPathWithRoundedRect:box cornerRadius:8.0];
    [[UIColor whiteColor] setFill]; [bp fill]; [AFInk() setStroke]; bp.lineWidth = 2.0; [bp stroke];
    AFDrawCentered(zh ? @"1 屏" : @"1 Disp", CGRectOffset(box, 0, 10), [UIFont systemFontOfSize:11.5 weight:UIFontWeightBold], AFSub());
    AFDrawCentered(zh ? @"当前仅有 1 台显示器在线" : @"Only 1 Display Online", CGRectMake(20, CGRectGetMaxY(box) + 10, rect.size.width - 40, 20), [UIFont systemFontOfSize:13.5 weight:UIFontWeightBold], AFInk());
    AFDrawCentered(zh ? @"接入实体显示器后即可在此排布主副屏与位置。" : @"Connect a physical monitor to arrange displays.", CGRectMake(24, CGRectGetMaxY(box) + 32, rect.size.width - 48, 30), [UIFont systemFontOfSize:11.5], AFSub());
    return;
  }
  CGFloat w = MIN(236.0, rect.size.width - 40.0), h = 122.0;
  CGRect r = CGRectMake((rect.size.width - w) * 0.5, (rect.size.height - h) * 0.5, w, h);
  [AFInk() setFill]; [[UIBezierPath bezierPathWithRoundedRect:CGRectOffset(r, 3, 4) cornerRadius:9] fill];
  UIBezierPath *tile = [UIBezierPath bezierPathWithRoundedRect:r cornerRadius:9.0];
  [AFYelSoft() setFill]; [tile fill]; [AFInk() setStroke]; tile.lineWidth = 2.5; [tile stroke];
  [[UIBezierPath bezierPathWithRoundedRect:CGRectMake(r.origin.x, r.origin.y, w, 20.0) byRoundingCorners:(UIRectCornerTopLeft | UIRectCornerTopRight) cornerRadii:CGSizeMake(9.0, 9.0)] fill];
  [(zh ? @" 镜像输出" : @" Mirrored") drawAtPoint:CGPointMake(r.origin.x + 8.0, r.origin.y + 4.0) withAttributes:@{ NSFontAttributeName : [UIFont systemFontOfSize:10 weight:UIFontWeightBold], NSForegroundColorAttributeName : [UIColor whiteColor] }];
  NSMutableArray<NSString *> *names = [NSMutableArray array];
  for (uint32_t i = 0u; i < _count; i++) { [names addObject:[NSString stringWithUTF8String:_items[i].acName]]; }
  AFDrawCentered([names componentsJoinedByString:@" ⇄ "], CGRectMake(r.origin.x + 8, r.origin.y + 46, w - 16, 20), [UIFont systemFontOfSize:12 weight:UIFontWeightBold], AFInk());
  AFDrawCentered(zh ? @"共享同一画面 · 不可独立排布" : @"Mirroring active · Restore extended first", CGRectMake(r.origin.x + 8, r.origin.y + 70, w - 16, 18), [UIFont systemFontOfSize:10.5], AFSub());
}

- (void)drawTileAtIndex:(uint32_t)idx ctx:(CGContextRef)ctx {
  const af_ipad_layout_item_t *it = &_items[idx];
  BOOL isSel = ((NSInteger)idx == self.selectedIndex), isDrag = (!self.draggingMenubar && (NSInteger)idx == self.dragIdx);
  BOOL isDrop = (self.draggingMenubar && (NSInteger)idx == self.mbDropIdx && !it->bMain), zh = self.useChineseUI;
  CGRect r = [self rectForItemIndex:idx];
  if (isSel || isDrag) {
    CGFloat off = isDrag ? 5.0 : 3.0;
    [AFInk() setFill]; [[UIBezierPath bezierPathWithRoundedRect:CGRectOffset(r, off, off + 1.0) cornerRadius:9.0] fill];
  }
  if (isDrop) {
    UIBezierPath *ring = [UIBezierPath bezierPathWithRoundedRect:CGRectInset(r, -3.5, -3.5) cornerRadius:11.0];
    [AFYel() setStroke]; ring.lineWidth = 3.0; [ring stroke];
  }
  UIBezierPath *body = [UIBezierPath bezierPathWithRoundedRect:r cornerRadius:9.0];
  [(isSel ? AFYelSoft() : [UIColor whiteColor]) setFill]; [body fill];
  CGContextSaveGState(ctx); [body addClip];
  [(it->bMain ? AFInk() : [UIColor colorWithWhite:244.0 / 255.0 alpha:1.0]) setFill];
  UIRectFill(CGRectMake(r.origin.x, r.origin.y, r.size.width, 18.0));
  [(it->bMain ? AFInk() : [UIColor colorWithWhite:217.0 / 255.0 alpha:1.0]) setFill];
  UIRectFill(CGRectMake(r.origin.x, r.origin.y + 18.0, r.size.width, 1.0));
  if (it->bMain) {
    [@"" drawAtPoint:CGPointMake(r.origin.x + 6, r.origin.y + 2) withAttributes:@{ NSFontAttributeName : [UIFont systemFontOfSize:10.5 weight:UIFontWeightBold], NSForegroundColorAttributeName : [UIColor whiteColor] }];
    CGRect br = CGRectMake(CGRectGetMaxX(r) - 34.0, r.origin.y + 2.5, 28.0, 13.0);
    [AFYel() setFill]; [[UIBezierPath bezierPathWithRoundedRect:br cornerRadius:3.5] fill];
    AFDrawCentered(zh ? @"主屏" : @"Main", CGRectOffset(br, 0, 0.5), [UIFont systemFontOfSize:9 weight:UIFontWeightBold], AFInk());
  } else {
    [(zh ? @"副屏" : @"Sub") drawAtPoint:CGPointMake(r.origin.x + 6, r.origin.y + 3) withAttributes:@{ NSFontAttributeName : [UIFont systemFontOfSize:9.5 weight:UIFontWeightSemibold], NSForegroundColorAttributeName : AFSub() }];
  }
  CGContextRestoreGState(ctx);
  [AFInk() setStroke]; body.lineWidth = isSel ? 2.5 : 2.0; [body stroke];

  CGFloat midY = r.origin.y + 18.0 + (r.size.height - 18.0) * 0.5;
  AFDrawCentered([NSString stringWithUTF8String:it->acName], CGRectMake(r.origin.x + 4, midY - 19, r.size.width - 8, 15), [UIFont systemFontOfSize:11 weight:UIFontWeightBold], AFInk());
  AFDrawCentered([NSString stringWithFormat:@"%u×%u", it->u32W, it->u32H], CGRectMake(r.origin.x + 4, midY - 4, r.size.width - 8, 13), [UIFont monospacedSystemFontOfSize:9.5 weight:UIFontWeightRegular], AFSub());
  AFDrawCentered([NSString stringWithFormat:@"(%d, %d)", it->i32X, it->i32Y], CGRectMake(r.origin.x + 4, midY + 9, r.size.width - 8, 12), [UIFont monospacedSystemFontOfSize:9 weight:(isSel ? UIFontWeightBold : UIFontWeightRegular)], isSel ? AFInk() : AFSub());
}

- (void)drawRect:(CGRect)rect {
  CGContextRef ctx = UIGraphicsGetCurrentContext();
  if (ctx == NULL) { return; }
  if (_count < 2u || self.mirrored) { [self drawSingleOrMirroredInRect:rect]; return; }
  CGContextSetFillColorWithColor(ctx, [UIColor colorWithRed:213.0 / 255.0 green:213.0 / 255.0 blue:206.0 / 255.0 alpha:1.0].CGColor);
  for (CGFloat y = 12.0; y < rect.size.height; y += 16.0) {
    for (CGFloat x = 12.0; x < rect.size.width; x += 16.0) { CGContextFillEllipseInRect(ctx, CGRectMake(x - 0.8, y - 0.8, 1.6, 1.6)); }
  }
  if (self.dragIdx >= 0 && !self.draggingMenubar) {
    CGContextSaveGState(ctx);
    CGFloat dash[2] = {4.0, 3.0};
    CGContextSetLineDash(ctx, 0.0, dash, 2);
    CGContextSetStrokeColorWithColor(ctx, [AFInk() colorWithAlphaComponent:0.55].CGColor);
    CGContextSetLineWidth(ctx, 1.5);
    if (_guide.bHasGuideX) { CGFloat gx = self.offX + (CGFloat)_guide.i32GuideX * self.viewScale; CGContextMoveToPoint(ctx, gx, 0); CGContextAddLineToPoint(ctx, gx, rect.size.height); }
    if (_guide.bHasGuideY) { CGFloat gy = self.offY + (CGFloat)_guide.i32GuideY * self.viewScale; CGContextMoveToPoint(ctx, 0, gy); CGContextAddLineToPoint(ctx, rect.size.width, gy); }
    CGContextStrokePath(ctx);
    CGContextRestoreGState(ctx);
  }
  for (uint32_t i = 0u; i < _count; i++) {
    if ((NSInteger)i != self.selectedIndex && (NSInteger)i != self.dragIdx) { [self drawTileAtIndex:i ctx:ctx]; }
  }
  if (self.selectedIndex >= 0 && (uint32_t)self.selectedIndex < _count && self.selectedIndex != self.dragIdx) {
    [self drawTileAtIndex:(uint32_t)self.selectedIndex ctx:ctx];
  }
  if (self.dragIdx >= 0 && (uint32_t)self.dragIdx < _count) { [self drawTileAtIndex:(uint32_t)self.dragIdx ctx:ctx]; }
  if (self.draggingMenubar) {
    CGRect gr = CGRectMake(self.mbGhostPt.x - 46.0, self.mbGhostPt.y - 10.0, 92.0, 20.0);
    UIBezierPath *gp = [UIBezierPath bezierPathWithRoundedRect:gr cornerRadius:5.0];
    [AFInk() setFill]; [gp fill]; [AFYel() setStroke]; gp.lineWidth = 1.5; [gp stroke];
    AFDrawCentered(self.useChineseUI ? @" 主屏菜单栏" : @" Menu Bar", CGRectOffset(gr, 0, 3), [UIFont systemFontOfSize:10 weight:UIFontWeightBold], AFYel());
  }
  [(self.useChineseUI ? @"拖动屏幕磁吸贴边 · 拖顶部黑色条可换主屏" : @"Drag to snap · Drag black bar to switch main")
      drawAtPoint:CGPointMake(10.0, rect.size.height - 18.0)
      withAttributes:@{ NSFontAttributeName : [UIFont systemFontOfSize:10 weight:UIFontWeightMedium], NSForegroundColorAttributeName : AFSub() }];
}

@end

#endif /* TARGET_OS_IPHONE */
