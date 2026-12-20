/**
 * @file    af_vw_mac_gfx.m
 * @brief   macOS VideoToolbox HEVC(4:2:0/4:4:4) 硬解、AVSampleBufferDisplayLayer 零拷贝与同窗透明 HUD。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "vw_mac_gfx"

#include "af_vw_mac_internal.h"
#include <dm/log.h>
#include <dm/mem.h>
#include "plat/af_objc_undef.h"

#import <AVFoundation/AVFoundation.h>
#import <Cocoa/Cocoa.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <QuartzCore/QuartzCore.h>
#import <VideoToolbox/VideoToolbox.h>
#import <WebKit/WebKit.h>

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/sysctl.h>

/* ---- 纯坐标计算与 HUD 命中穿透判定（支持单测直调） ---- */

bool_t af_vw_mac_gfx_hit_test_point(dm_in double dViewX, dm_in double dViewY, dm_in double dViewH,
                                    dm_in const af_vw_hit_rect_st *pastRects, dm_in uint32 u32Cnt) {
  double dCssY = dViewH - dViewY;
  uint32 i = 0u;
  if ((NULL == pastRects) || (0u == u32Cnt) || (dViewH <= 0.0)) { return DM_FALSE; }
  for (i = 0u; i < u32Cnt; i++) {
    const af_vw_hit_rect_st *pstR = &pastRects[i];
    if ((pstR->i32W <= 0) || (pstR->i32H <= 0)) { continue; }
    if ((dViewX >= (double)pstR->i32X) && (dViewX <= (double)(pstR->i32X + pstR->i32W)) &&
        (dCssY >= (double)pstR->i32Y) && (dCssY <= (double)(pstR->i32Y + pstR->i32H))) {
      return DM_TRUE;
    }
  }
  return DM_FALSE;
}

static void af__compute_letterbox_norm(dm_in NSPoint stLocal, dm_in NSSize stView,
                                       dm_in NSSize stVideo, dm_out float *pfNx, dm_out float *pfNy) {
  double dVw = (stView.width > 1.0) ? stView.width : 1.0, dVh = (stView.height > 1.0) ? stView.height : 1.0;
  double dRx = 0.0, dRy = 0.0, dRw = dVw, dRh = dVh, dCssY = dVh - stLocal.y;
  if ((stVideo.width > 1.0) && (stVideo.height > 1.0)) {
    double dSrcAr = stVideo.width / stVideo.height, dDstAr = dVw / dVh;
    if (dDstAr > dSrcAr) { dRw = dVh * dSrcAr; dRx = (dVw - dRw) * 0.5; }
    else { dRh = dVw / dSrcAr; dRy = (dVh - dRh) * 0.5; }
  }
  double dNx = (stLocal.x - dRx) / ((dRw > 1.0) ? dRw : 1.0);
  double dNy = (dCssY - dRy) / ((dRh > 1.0) ? dRh : 1.0);
  *pfNx = (float)((dNx < 0.0) ? 0.0 : ((dNx > 1.0) ? 1.0 : dNx));
  *pfNy = (float)((dNy < 0.0) ? 0.0 : ((dNy > 1.0) ? 1.0 : dNy));
}

void af_vw_mac_gfx_probe_hevc(dm_out bool_t *pbHevc420, dm_out bool_t *pbHevc444) {
  bool_t b420 = VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC) ? DM_TRUE : DM_FALSE, b444 = DM_FALSE;
  if (b420) {
#if defined(__arm64__) || defined(__aarch64__)
    b444 = DM_TRUE;
#else
    int iArm64 = 0; size_t uSz = sizeof(iArm64);
    if ((0 == sysctlbyname("hw.optional.arm64", &iArm64, &uSz, NULL, 0)) && (0 != iArm64)) { b444 = DM_TRUE; }
#endif
  }
  if (NULL != pbHevc420) { *pbHevc420 = b420; }
  if (NULL != pbHevc444) { *pbHevc444 = b444; }
}

/* ---- 同窗透明 HUD WebView（Y 轴翻转矩形外 100% 原生穿透） ---- */
@interface AFHudOverlayWebView : WKWebView {
  af_vw_hit_rect_st _astHitRects[AF_VW_MAC_HUD_RECT_MAX];
  uint32 _u32HitCnt;
}
- (void)updateHitRects:(const af_vw_hit_rect_st *)pastRects count:(uint32)u32Cnt;
@end

@implementation AFHudOverlayWebView
- (instancetype)initWithFrame:(NSRect)stFrame configuration:(WKWebViewConfiguration *)oCfg {
  self = [super initWithFrame:stFrame configuration:oCfg];
  if (nil != self) {
    _u32HitCnt = 0u; [self setValue:@NO forKey:@"drawsBackground"];
    self.wantsLayer = YES; self.layer.backgroundColor = [NSColor clearColor].CGColor;
  }
  return self;
}
- (void)updateHitRects:(const af_vw_hit_rect_st *)pastRects count:(uint32)u32Cnt {
  uint32 u32N = (u32Cnt > AF_VW_MAC_HUD_RECT_MAX) ? AF_VW_MAC_HUD_RECT_MAX : u32Cnt;
  if ((NULL != pastRects) && (u32N > 0u)) {
    memcpy(_astHitRects, pastRects, (size_t)u32N * sizeof(af_vw_hit_rect_st)); _u32HitCnt = u32N;
  } else { _u32HitCnt = 0u; }
}
- (NSView *)hitTest:(NSPoint)stPoint {
  NSPoint stLocal = (nil != self.superview) ? [self convertPoint:stPoint fromView:self.superview] : stPoint;
  if (!af_vw_mac_gfx_hit_test_point(stLocal.x, stLocal.y, self.bounds.size.height, _astHitRects, _u32HitCnt)) { return nil; }
  return [super hitTest:stPoint];
}
@end

/* ---- 串流视频承载视图（AVSampleBufferDisplayLayer + NSTextInputClient + 键鼠） ---- */

static NSCursor *af__hidden_cursor(void) {
  static NSCursor *s_oCur = nil;
  if (nil == s_oCur) {
    NSImage *oImg = [[NSImage alloc] initWithSize:NSMakeSize(1.0, 1.0)];
    s_oCur = [[NSCursor alloc] initWithImage:oImg hotSpot:NSZeroPoint];
  }
  return s_oCur;
}

@interface AFStreamContentView : NSView <NSTextInputClient> {
  NSString *_oMarkedText;
  NSRange _stMarkedSel;
}
@property(nonatomic, strong) AVSampleBufferDisplayLayer *displayLayer;
@property(nonatomic, assign) NSSize videoSize;
@property(nonatomic, strong) NSTrackingArea *trackArea;
@property(nonatomic, assign) BOOL hideLocalCursor;
@end

@implementation AFStreamContentView

- (instancetype)initWithFrame:(NSRect)stFrame {
  self = [super initWithFrame:stFrame];
  if (nil != self) {
    self.wantsLayer = YES;
    _displayLayer = [[AVSampleBufferDisplayLayer alloc] init];
    _displayLayer.videoGravity = AVLayerVideoGravityResizeAspect;
    _displayLayer.backgroundColor = CGColorGetConstantColor(kCGColorBlack);
    _displayLayer.frame = self.bounds;
    _displayLayer.autoresizingMask = kCALayerWidthSizable | kCALayerHeightSizable;
    [self.layer addSublayer:_displayLayer];
  }
  return self;
}

- (BOOL)acceptsFirstResponder { return YES; }

- (void)layout {
  [super layout];
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  self.displayLayer.frame = self.bounds;
  [CATransaction commit];
}

- (void)updateTrackingAreas {
  [super updateTrackingAreas];
  if (nil != self.trackArea) { [self removeTrackingArea:self.trackArea]; }
  NSTrackingAreaOptions uOpts = NSTrackingMouseMoved | NSTrackingActiveInKeyWindow |
                                NSTrackingInVisibleRect | NSTrackingMouseEnteredAndExited;
  self.trackArea = [[NSTrackingArea alloc] initWithRect:self.bounds options:uOpts owner:self userInfo:nil];
  [self addTrackingArea:self.trackArea];
}

- (void)resetCursorRects {
  [super resetCursorRects];
  if (self.hideLocalCursor) { [self addCursorRect:self.bounds cursor:af__hidden_cursor()]; }
}

- (void)mouseExited:(NSEvent *)oEv { (void)oEv; [[NSCursor arrowCursor] set]; }

- (void)forwardMouseMove:(NSEvent *)oEv {
  float fNx = 0.0f, fNy = 0.0f;
  NSPoint stLoc = [self convertPoint:oEv.locationInWindow fromView:nil];
  af__compute_letterbox_norm(stLoc, self.bounds.size, self.videoSize, &fNx, &fNy);
  af_vw_mac_input_handle_mouse_move(fNx, fNy, 0, 0);
}

- (void)forwardMouseBtn:(NSEvent *)oEv btn:(uint8)u8Btn down:(bool_t)bDown {
  float fNx = 0.0f, fNy = 0.0f;
  NSPoint stLoc = [self convertPoint:oEv.locationInWindow fromView:nil];
  af__compute_letterbox_norm(stLoc, self.bounds.size, self.videoSize, &fNx, &fNy);
  af_vw_mac_input_handle_mouse_btn(u8Btn, bDown, fNx, fNy);
}

- (void)mouseMoved:(NSEvent *)oEv { [self forwardMouseMove:oEv]; }
- (void)mouseDragged:(NSEvent *)oEv { [self forwardMouseMove:oEv]; }
- (void)rightMouseDragged:(NSEvent *)oEv { [self forwardMouseMove:oEv]; }
- (void)otherMouseDragged:(NSEvent *)oEv { [self forwardMouseMove:oEv]; }
- (void)mouseDown:(NSEvent *)oEv { [self forwardMouseBtn:oEv btn:0u down:DM_TRUE]; }
- (void)mouseUp:(NSEvent *)oEv { [self forwardMouseBtn:oEv btn:0u down:DM_FALSE]; }
- (void)rightMouseDown:(NSEvent *)oEv { [self forwardMouseBtn:oEv btn:1u down:DM_TRUE]; }
- (void)rightMouseUp:(NSEvent *)oEv { [self forwardMouseBtn:oEv btn:1u down:DM_FALSE]; }
- (void)otherMouseDown:(NSEvent *)oEv {
  NSInteger iBtn = oEv.buttonNumber;
  if ((iBtn >= 2) && (iBtn <= 4)) { [self forwardMouseBtn:oEv btn:(uint8)iBtn down:DM_TRUE]; }
}
- (void)otherMouseUp:(NSEvent *)oEv {
  NSInteger iBtn = oEv.buttonNumber;
  if ((iBtn >= 2) && (iBtn <= 4)) { [self forwardMouseBtn:oEv btn:(uint8)iBtn down:DM_FALSE]; }
}
- (void)scrollWheel:(NSEvent *)oEv {
  af_vw_mac_input_handle_scroll_raw(oEv.scrollingDeltaX, oEv.scrollingDeltaY,
                                    oEv.hasPreciseScrollingDeltas ? DM_TRUE : DM_FALSE);
}
- (void)keyDown:(NSEvent *)oEv {
  bool_t bEsc = DM_FALSE;
  if (af_vw_mac_input_has_active_tap()) { [self interpretKeyEvents:@[oEv]]; return; }
  if (!af_vw_mac_input_process_key(oEv.keyCode, DM_TRUE, DM_FALSE, (uint64)oEv.modifierFlags, &bEsc)) {
    [self interpretKeyEvents:@[oEv]];
  }
}
- (void)keyUp:(NSEvent *)oEv {
  bool_t bEsc = DM_FALSE;
  if (af_vw_mac_input_has_active_tap()) { return; }
  (void)af_vw_mac_input_process_key(oEv.keyCode, DM_FALSE, DM_FALSE, (uint64)oEv.modifierFlags, &bEsc);
}
- (void)flagsChanged:(NSEvent *)oEv {
  bool_t bEsc = DM_FALSE;
  if (af_vw_mac_input_has_active_tap()) { [super flagsChanged:oEv]; return; }
  if (!af_vw_mac_input_process_key(oEv.keyCode, DM_FALSE, DM_TRUE, (uint64)oEv.modifierFlags, &bEsc)) {
    [super flagsChanged:oEv];
  }
}
- (void)insertText:(id)oStr replacementRange:(NSRange)stRng {
  NSString *oPlain = [oStr isKindOfClass:[NSAttributedString class]] ? [(NSAttributedString *)oStr string] : (NSString *)oStr;
  (void)stRng; _oMarkedText = nil; _stMarkedSel = NSMakeRange(0u, 0u);
  af_vw_mac_input_set_ime_composing(DM_FALSE);
  if ([oPlain isKindOfClass:[NSString class]] && (oPlain.length > 0u)) { af_vw_mac_input_on_ime_commit(oPlain.UTF8String); }
}
- (void)setMarkedText:(id)oStr selectedRange:(NSRange)stSel replacementRange:(NSRange)stRng {
  NSString *oPlain = [oStr isKindOfClass:[NSAttributedString class]] ? [(NSAttributedString *)oStr string] : (NSString *)oStr;
  (void)stRng; _oMarkedText = [oPlain isKindOfClass:[NSString class]] ? [oPlain copy] : nil; _stMarkedSel = stSel;
  af_vw_mac_input_set_ime_composing((_oMarkedText.length > 0u) ? DM_TRUE : DM_FALSE);
}
- (void)unmarkText { _oMarkedText = nil; _stMarkedSel = NSMakeRange(0u, 0u); af_vw_mac_input_set_ime_composing(DM_FALSE); }
- (NSRange)selectedRange { return _stMarkedSel; }
- (NSRange)markedRange { return (_oMarkedText.length > 0u) ? NSMakeRange(0u, _oMarkedText.length) : NSMakeRange(NSNotFound, 0u); }
- (BOOL)hasMarkedText { return (_oMarkedText.length > 0u) ? YES : NO; }
- (NSAttributedString *)attributedSubstringForProposedRange:(NSRange)stR actualRange:(NSRangePointer)pA { (void)stR; (void)pA; return nil; }
- (NSArray<NSAttributedStringKey> *)validAttributesForMarkedText { return @[]; }
- (NSRect)firstRectForCharacterRange:(NSRange)stR actualRange:(NSRangePointer)pA {
  (void)stR; (void)pA;
  return (nil != self.window) ? [self.window convertRectToScreen:NSMakeRect(24.0, 24.0, 1.0, 16.0)] : NSZeroRect;
}
- (NSUInteger)characterIndexForPoint:(NSPoint)stPt { (void)stPt; return NSNotFound; }
- (void)doCommandBySelector:(SEL)pSel { (void)pSel; }

@end

/* ---- VideoToolbox HEVC 硬解与零拷贝上屏控制器 ---- */

@interface AFVwStreamController : NSObject <NSWindowDelegate, WKNavigationDelegate> {
  CMVideoFormatDescriptionRef _pFmtDesc;
  VTDecompressionSessionRef _pVtSess;
  CMSampleBufferRef _pPendingSample;
  AVSampleBufferDisplayLayer *_oDisplayLayer;
  dispatch_queue_t _oDecQueue;
  _Atomic uint64 _u64Gen;
  _Atomic bool_t _bClosing;
  _Atomic bool_t _bCursorKnown;
  _Atomic bool_t _bCursorBaked;
  uint64 _u64DecGen;
  uint64 _u64UiGen;
  bool_t _bChroma444, _bFirstRendered, _bFallbackSent, _bHasKeyframe;
}
@property(nonatomic, strong) NSWindow *streamWin;
@property(nonatomic, strong) AFStreamContentView *contentView;
@property(nonatomic, strong) AFHudOverlayWebView *hudView;
@property(nonatomic, assign) BOOL isKeyWin;
- (void)prepareDecodeForGen:(uint64)u64Gen chroma444:(bool_t)b444;
- (void)beginCloseDecodeForGen:(uint64)u64Gen;
- (void)openUiOnMainForGen:(uint64)u64Gen title:(NSString *)oTitle width:(uint16)u16W height:(uint16)u16H;
- (void)closeGen:(uint64)u64Gen;
- (void)toggleFullscreenOnMain;
- (void)submitFrame:(NSData *)oData gen:(uint64)u64Gen flags:(uint32)u32Flags captureUs:(uint64)u64CapUs;
- (void)setHitRects:(const af_vw_hit_rect_st *)pastRects count:(uint32)u32Cnt;
- (void)onDecodedPixelBuffer:(CVPixelBufferRef)pPixBuf pts:(CMTime)stPts status:(OSStatus)iSt;
@end

static pthread_mutex_t g_stCtrlMtx = PTHREAD_MUTEX_INITIALIZER;
static AFVwStreamController *g_oStreamCtrl = nil;
static _Atomic bool_t g_bStreamIsKey = DM_FALSE;
static _Atomic bool_t g_bStreamFullscreen = DM_FALSE;

static void af__vt_output_cb(void *pvDecompRefCon, void *pvSrcRefCon, OSStatus iStatus,
                             VTDecodeInfoFlags u32InfoFlags, CVImageBufferRef pImageBuf,
                             CMTime stPts, CMTime stDur) {
  AFVwStreamController *oCtrl = (__bridge AFVwStreamController *)pvDecompRefCon;
  (void)pvSrcRefCon; (void)u32InfoFlags; (void)stDur;
  if (nil != oCtrl) { [oCtrl onDecodedPixelBuffer:pImageBuf pts:stPts status:iStatus]; }
}

static void af__enqueue_layer(dm_in AVSampleBufferDisplayLayer *oLayer,
                              dm_in CMSampleBufferRef pSample) {
  if ((nil == oLayer) || (NULL == pSample)) { return; }
  if (@available(macOS 14.0, *)) {
    AVSampleBufferVideoRenderer *oRend = oLayer.sampleBufferRenderer;
    if (oRend.requiresFlushToResumeDecoding || (AVQueuedSampleBufferRenderingStatusFailed == oRend.status)) {
      [oRend flush];
    }
    if ([oRend isReadyForMoreMediaData]) { [oRend enqueueSampleBuffer:pSample]; }
    return;
  }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  if (AVQueuedSampleBufferRenderingStatusFailed == oLayer.status) { [oLayer flush]; }
  if ([oLayer isReadyForMoreMediaData]) { [oLayer enqueueSampleBuffer:pSample]; }
#pragma clang diagnostic pop
}

static void af__flush_layer(dm_in AVSampleBufferDisplayLayer *oLayer) {
  if (nil == oLayer) { return; }
  if (@available(macOS 14.0, *)) {
    [oLayer.sampleBufferRenderer flushWithRemovalOfDisplayedImage:YES completionHandler:nil];
    return;
  }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  [oLayer flushAndRemoveImage];
#pragma clang diagnostic pop
}

@implementation AFVwStreamController

- (instancetype)init {
  self = [super init];
  if (nil != self) {
    dispatch_queue_attr_t oAttr = dispatch_queue_attr_make_with_qos_class(
        DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
    _oDecQueue = dispatch_queue_create("com.afar.vw.mac.decode", oAttr);
    atomic_init(&_u64Gen, 0ULL);
    atomic_init(&_bClosing, DM_FALSE);
    atomic_init(&_bCursorKnown, DM_FALSE);
    atomic_init(&_bCursorBaked, DM_FALSE);
  }
  return self;
}

- (void)dealloc {
  if (NULL != _pVtSess) { VTDecompressionSessionInvalidate(_pVtSess); CFRelease(_pVtSess); _pVtSess = NULL; }
  if (NULL != _pFmtDesc) { CFRelease(_pFmtDesc); _pFmtDesc = NULL; }
  if (NULL != _pPendingSample) { CFRelease(_pPendingSample); _pPendingSample = NULL; }
}

- (void)clearPendingSampleOnQueue {
  if (NULL != _pPendingSample) { CFRelease(_pPendingSample); _pPendingSample = NULL; }
}

- (void)destroyVtOnQueue {
  if (NULL != _pVtSess) { VTDecompressionSessionInvalidate(_pVtSess); CFRelease(_pVtSess); _pVtSess = NULL; }
  if (NULL != _pFmtDesc) { CFRelease(_pFmtDesc); _pFmtDesc = NULL; }
  [self clearPendingSampleOnQueue];
  _oDisplayLayer = nil;
  _bHasKeyframe = DM_FALSE;
}

- (void)prepareDecodeForGen:(uint64)u64Gen chroma444:(bool_t)b444 {
  atomic_store(&_u64Gen, u64Gen);
  atomic_store(&_bClosing, DM_FALSE);
  __weak AFVwStreamController *oWeak = self;
  dispatch_async(_oDecQueue, ^{
    AFVwStreamController *oSelf = oWeak;
    if ((nil == oSelf) || (u64Gen != atomic_load(&oSelf->_u64Gen))) { return; }
    [oSelf destroyVtOnQueue];
    oSelf->_u64DecGen = u64Gen;
    oSelf->_bChroma444 = b444;
    oSelf->_bFirstRendered = DM_FALSE;
    oSelf->_bFallbackSent = DM_FALSE;
    oSelf->_bHasKeyframe = DM_FALSE;
  });
}

- (void)beginCloseDecodeForGen:(uint64)u64Gen {
  if (0ULL == u64Gen) {
    atomic_store(&_bClosing, DM_TRUE);
    atomic_store(&_u64Gen, 0ULL);
  } else {
    uint64 u64Exp = u64Gen;
    if (!atomic_compare_exchange_strong(&_u64Gen, &u64Exp, 0ULL)) { return; }
    atomic_store(&_bClosing, DM_TRUE);
  }
  __weak AFVwStreamController *oWeak = self;
  dispatch_async(_oDecQueue, ^{
    AFVwStreamController *oSelf = oWeak;
    if (nil == oSelf) { return; }
    if ((0ULL == u64Gen) || (u64Gen == oSelf->_u64DecGen)) {
      [oSelf destroyVtOnQueue];
      oSelf->_u64DecGen = 0ULL;
    }
  });
}

- (void)attachLayerOnQueue:(AVSampleBufferDisplayLayer *)oLayer forGen:(uint64)u64Gen {
  if ((u64Gen != _u64DecGen) || (u64Gen != atomic_load(&_u64Gen)) || atomic_load(&_bClosing)) { return; }
  _oDisplayLayer = oLayer;
  if ((nil != _oDisplayLayer) && (NULL != _pPendingSample)) {
    af__enqueue_layer(_oDisplayLayer, _pPendingSample);
    _bFirstRendered = DM_TRUE;
    [self clearPendingSampleOnQueue];
  }
}

- (void)triggerFallback420OnQueue:(uint64)u64Gen {
  if (_bFallbackSent) { return; }
  _bFallbackSent = DM_TRUE;
  DM_LOG_WARN("macOS VideoToolbox 4:4:4 unsupported, fallback to 4:2:0 gen=%llu", (unsigned long long)u64Gen);
  af_client_on_decoder_444_unsupported(u64Gen);
}

- (BOOL)recreateVtSessionOnQueue:(CMVideoFormatDescriptionRef)pDesc gen:(uint64)u64Gen {
  OSType uPixFmt = _bChroma444 ? kCVPixelFormatType_444YpCbCr8BiPlanarFullRange
                               : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
  NSDictionary *oSpec = @{(__bridge NSString *)kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder : @YES};
  NSDictionary *oDst = @{
    (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey : @(uPixFmt),
    (__bridge NSString *)kCVPixelBufferMetalCompatibilityKey : @YES,
    (__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey : @{}
  };
  VTDecompressionOutputCallbackRecord stCb = {af__vt_output_cb, (__bridge void *)self};
  VTDecompressionSessionRef pSess = NULL;
  OSStatus iSt = VTDecompressionSessionCreate(kCFAllocatorDefault, pDesc, (__bridge CFDictionaryRef)oSpec,
                                              (__bridge CFDictionaryRef)oDst, &stCb, &pSess);
  if ((noErr != iSt) || (NULL == pSess)) {
    DM_LOG_WARN("VTDecompressionSessionCreate failed st=%d chroma444=%d", (int)iSt, _bChroma444 ? 1 : 0);
    if (_bChroma444 && (!_bFirstRendered)) { [self triggerFallback420OnQueue:u64Gen]; }
    return NO;
  }
  if (NULL != _pVtSess) { VTDecompressionSessionInvalidate(_pVtSess); CFRelease(_pVtSess); }
  _pVtSess = pSess;
  return YES;
}

- (void)handleConfigOnQueue:(NSData *)oData gen:(uint64)u64Gen flags:(uint32)u32Flags {
  af_dp_vid_config_t stCfg;
  CMVideoFormatDescriptionRef pNewDesc = NULL;
  bool_t bNew444 = (0u != (u32Flags & AF_VFLAG_CHROMA_444)) ? DM_TRUE : DM_FALSE;
  bool_t bChromaChanged = (bNew444 != _bChroma444) ? DM_TRUE : DM_FALSE;
  memset(&stCfg, 0, sizeof(stCfg));
  if (AF_DP_OK != af_dp_vid_config_decode(&stCfg, (const uint8_t *)oData.bytes, oData.length)) { return; }
  _bChroma444 = bNew444;
  const uint8_t *const apPtrs[3] = {stCfg.vps, stCfg.sps, stCfg.pps};
  const size_t auSizes[3] = {(size_t)stCfg.vps_len, (size_t)stCfg.sps_len, (size_t)stCfg.pps_len};
  OSStatus iSt = CMVideoFormatDescriptionCreateFromHEVCParameterSets(kCFAllocatorDefault, 3u, apPtrs,
                                                                     auSizes, 4, NULL, &pNewDesc);
  if ((noErr != iSt) || (NULL == pNewDesc)) {
    if (_bChroma444 && (!_bFirstRendered)) { [self triggerFallback420OnQueue:u64Gen]; }
    return;
  }
  if ((!bChromaChanged) && (NULL != _pFmtDesc) && CMFormatDescriptionEqual(_pFmtDesc, pNewDesc) &&
      (NULL != _pVtSess)) {
    CFRelease(pNewDesc);
    return;
  }
  if (NULL != _pFmtDesc) { CFRelease(_pFmtDesc); }
  _pFmtDesc = pNewDesc;
  _bHasKeyframe = DM_FALSE;
  [self clearPendingSampleOnQueue];
  if (nil != _oDisplayLayer) { af__flush_layer(_oDisplayLayer); }
  if (![self recreateVtSessionOnQueue:_pFmtDesc gen:u64Gen]) { return; }
  NSSize stSz = NSMakeSize((CGFloat)stCfg.width, (CGFloat)stCfg.height);
  dispatch_async(dispatch_get_main_queue(), ^{
    if ((u64Gen == self->_u64UiGen) && (nil != self.contentView)) { self.contentView.videoSize = stSz; }
  });
}

- (void)onDecodedPixelBuffer:(CVPixelBufferRef)pPixBuf pts:(CMTime)stPts status:(OSStatus)iSt {
  if ((noErr != iSt) || (NULL == pPixBuf)) {
    if (_bChroma444 && (!_bFirstRendered) && (0ULL != _u64DecGen)) {
      [self triggerFallback420OnQueue:_u64DecGen];
    }
    return;
  }
  CMVideoFormatDescriptionRef pImgDesc = NULL;
  if (noErr != CMVideoFormatDescriptionCreateForImageBuffer(kCFAllocatorDefault, pPixBuf, &pImgDesc)) { return; }
  CMSampleTimingInfo stTiming = {kCMTimeInvalid, stPts, kCMTimeInvalid};
  CMSampleBufferRef pSample = NULL;
  OSStatus iCr = CMSampleBufferCreateReadyWithImageBuffer(kCFAllocatorDefault, pPixBuf, pImgDesc, &stTiming, &pSample);
  CFRelease(pImgDesc);
  if ((noErr != iCr) || (NULL == pSample)) { return; }
  CFArrayRef pAtts = CMSampleBufferGetSampleAttachmentsArray(pSample, true);
  if ((NULL != pAtts) && (CFArrayGetCount(pAtts) > 0)) {
    CFMutableDictionaryRef pDict = (CFMutableDictionaryRef)CFArrayGetValueAtIndex(pAtts, 0);
    CFDictionarySetValue(pDict, kCMSampleAttachmentKey_DisplayImmediately, kCFBooleanTrue);
  }
  if (nil != _oDisplayLayer) {
    _bFirstRendered = DM_TRUE;
    af__enqueue_layer(_oDisplayLayer, pSample);
  } else {
    [self clearPendingSampleOnQueue];
    _pPendingSample = (CMSampleBufferRef)CFRetain(pSample);
  }
  CFRelease(pSample);
}

- (void)decodeFrameOnQueue:(NSData *)oData gen:(uint64)u64Gen flags:(uint32)u32Flags captureUs:(uint64)u64CapUs {
  if ((u64Gen != atomic_load(&_u64Gen)) || atomic_load(&_bClosing) || _bFallbackSent) { return; }
  if (0u != (u32Flags & AF_VFLAG_CONFIG)) { [self handleConfigOnQueue:oData gen:u64Gen flags:u32Flags]; return; }
  if ((NULL == _pFmtDesc) || (NULL == _pVtSess)) { return; }
  if (AF_DP_OK != af_dp_hvcc_validate((const uint8_t *)oData.bytes, oData.length)) { return; }
  bool_t bKey = (0u != (u32Flags & AF_VFLAG_KEYFRAME)) ? DM_TRUE : DM_FALSE;
  if ((!_bHasKeyframe) && (!bKey)) { return; }
  if (bKey) { _bHasKeyframe = DM_TRUE; }

  CMBlockBufferRef pBlk = NULL;
  if ((kCMBlockBufferNoErr != CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, NULL, oData.length,
                                                                 kCFAllocatorDefault, NULL, 0u,
                                                                 oData.length, 0u, &pBlk)) ||
      (NULL == pBlk)) { return; }
  if (kCMBlockBufferNoErr != CMBlockBufferReplaceDataBytes(oData.bytes, pBlk, 0u, oData.length)) {
    CFRelease(pBlk); return;
  }
  CMSampleTimingInfo stTm = {kCMTimeInvalid, CMTimeMake((int64_t)u64CapUs, 1000000), kCMTimeInvalid};
  size_t uSz = oData.length;
  CMSampleBufferRef pSb = NULL;
  OSStatus iSt = CMSampleBufferCreateReady(kCFAllocatorDefault, pBlk, _pFmtDesc, 1, 1, &stTm, 1, &uSz, &pSb);
  CFRelease(pBlk);
  if ((noErr != iSt) || (NULL == pSb)) { return; }
  VTDecodeInfoFlags u32OutFl = 0u;
  OSStatus iDec = VTDecompressionSessionDecodeFrame(_pVtSess, pSb, 0u, NULL, &u32OutFl);
  CFRelease(pSb);
  if ((noErr != iDec) && _bChroma444 && (!_bFirstRendered)) { [self triggerFallback420OnQueue:u64Gen]; }
}

- (void)submitFrame:(NSData *)oData gen:(uint64)u64Gen flags:(uint32)u32Flags captureUs:(uint64)u64CapUs {
  if ((nil == oData) || (0u == oData.length) || atomic_load(&_bClosing)) { return; }
  if (0u != (u32Flags & AF_VFLAG_CURSOR_VALID)) {
    bool_t bBaked = (0u == (u32Flags & AF_VFLAG_NO_CURSOR)) ? DM_TRUE : DM_FALSE;
    if ((!atomic_exchange(&_bCursorKnown, DM_TRUE)) || (bBaked != atomic_exchange(&_bCursorBaked, bBaked))) {
      __weak AFVwStreamController *oW = self;
      dispatch_async(dispatch_get_main_queue(), ^{
        AFVwStreamController *oS = oW;
        if ((nil != oS) && (nil != oS.contentView) &&
            (oS.contentView.hideLocalCursor != (bBaked ? YES : NO))) {
          oS.contentView.hideLocalCursor = bBaked ? YES : NO;
          if (nil != oS.streamWin) { [oS.streamWin invalidateCursorRectsForView:oS.contentView]; }
        }
      });
    }
  }
  __weak AFVwStreamController *oWeak = self;
  dispatch_async(_oDecQueue, ^{
    AFVwStreamController *oSelf = oWeak;
    if (nil != oSelf) { [oSelf decodeFrameOnQueue:oData gen:u64Gen flags:u32Flags captureUs:u64CapUs]; }
  });
}

- (void)openUiOnMainForGen:(uint64)u64Gen title:(NSString *)oTitle width:(uint16)u16W height:(uint16)u16H {
  if ((u64Gen != atomic_load(&_u64Gen)) || atomic_load(&_bClosing)) { return; }
  [self closeUiInternal:0ULL replacing:YES];
  af_vw_mac_media_set_audio_accepting(DM_TRUE);

  CGFloat fW = ((u16W >= 640u) && (u16W <= 1600u)) ? (CGFloat)u16W : 1280.0;
  CGFloat fH = ((u16H >= 480u) && (u16H <= 1000u)) ? (CGFloat)u16H : 800.0;
  NSRect stRect = NSMakeRect(0.0, 0.0, fW, fH);
  NSWindowStyleMask uMask = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                            NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
  self.streamWin = [[NSWindow alloc] initWithContentRect:stRect styleMask:uMask
                                                 backing:NSBackingStoreBuffered defer:NO];
  self.streamWin.title = ((nil != oTitle) && (oTitle.length > 0u)) ? oTitle : @"Afar Stream";
  self.streamWin.backgroundColor = [NSColor blackColor];
  self.streamWin.releasedWhenClosed = NO;
  self.streamWin.delegate = self;
  self.streamWin.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
  [self.streamWin center];

  self.contentView = [[AFStreamContentView alloc] initWithFrame:stRect];
  self.contentView.videoSize = NSMakeSize((CGFloat)((u16W > 0u) ? u16W : 1920u),
                                          (CGFloat)((u16H > 0u) ? u16H : 1080u));
  self.contentView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  self.streamWin.contentView = self.contentView;
  _u64UiGen = u64Gen;

  AVSampleBufferDisplayLayer *oLayer = self.contentView.displayLayer;
  __weak AFVwStreamController *oWeak = self;
  dispatch_async(_oDecQueue, ^{
    AFVwStreamController *oSelf = oWeak;
    if (nil != oSelf) { [oSelf attachLayerOnQueue:oLayer forGen:u64Gen]; }
  });

  WKWebViewConfiguration *oHudCfg = [[WKWebViewConfiguration alloc] init];
  af_vw_mac_configure_webview_cfg((__bridge void *)oHudCfg);
  self.hudView = [[AFHudOverlayWebView alloc] initWithFrame:self.contentView.bounds configuration:oHudCfg];
  self.hudView.navigationDelegate = self;
  self.hudView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  [self.contentView addSubview:self.hudView positioned:NSWindowAbove relativeTo:nil];
  af_vw_mac_register_hud_webview((__bridge void *)self.hudView, DM_FALSE);
  NSURL *oHudUrl = [NSURL URLWithString:@"afar://ui/hud.html"];
  if (nil != oHudUrl) { [self.hudView loadRequest:[NSURLRequest requestWithURL:oHudUrl]]; }

  af_vw_mac_set_stream_open(DM_TRUE);
  af_vw_mac_media_set_display_sleep_inhibit(DM_TRUE);
  atomic_store(&_bCursorKnown, DM_FALSE);
  atomic_store(&_bCursorBaked, DM_FALSE);
  [self.streamWin makeKeyAndOrderFront:nil];
  [self.streamWin makeFirstResponder:self.contentView];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  [NSApp activateIgnoringOtherApps:YES];
#pragma clang diagnostic pop
}

- (void)closeUiInternal:(uint64)u64Gen replacing:(BOOL)bReplacing {
  if ((0ULL != u64Gen) && (u64Gen != _u64UiGen)) {
    if ((0ULL == _u64UiGen) && (0ULL == atomic_load(&_u64Gen))) { af_vw_mac_media_stop_audio(); }
    return;
  }
  atomic_store(&g_bStreamIsKey, DM_FALSE);
  atomic_store(&g_bStreamFullscreen, DM_FALSE);
  self.isKeyWin = NO;
  af_vw_mac_input_on_stream_active(DM_FALSE);
  af_vw_mac_media_stop_audio();
  if (!bReplacing) {
    [self beginCloseDecodeForGen:u64Gen];
    dispatch_sync(_oDecQueue, ^{
      if ((0ULL == u64Gen) || (u64Gen == self->_u64DecGen)) {
        [self destroyVtOnQueue];
        self->_u64DecGen = 0ULL;
      }
    });
  } else if (nil != self.contentView) {
    AVSampleBufferDisplayLayer *oOldLayer = self.contentView.displayLayer;
    dispatch_sync(_oDecQueue, ^{
      if (self->_oDisplayLayer == oOldLayer) { self->_oDisplayLayer = nil; }
    });
  }
  _u64UiGen = 0ULL;
  af_vw_mac_register_hud_webview(NULL, DM_FALSE);
  if (nil != self.hudView) {
    [self.hudView.configuration.userContentController removeScriptMessageHandlerForName:@"afarBridge"];
    self.hudView.navigationDelegate = nil;
    [self.hudView stopLoading];
    [self.hudView removeFromSuperview];
    self.hudView = nil;
  }
  if (nil != self.contentView) {
    self.contentView.hideLocalCursor = NO;
    [[NSCursor arrowCursor] set];
    af__flush_layer(self.contentView.displayLayer);
    self.contentView = nil;
  }
  if (nil != self.streamWin) {
    self.streamWin.delegate = nil; [self.streamWin setContentView:nil];
    [self.streamWin orderOut:nil]; [self.streamWin close]; self.streamWin = nil;
    if (!bReplacing) {
      af_vw_mac_media_set_display_sleep_inhibit(DM_FALSE);
      af_vw_mac_set_stream_open(DM_FALSE);
    }
  }
}

- (void)closeGen:(uint64)u64Gen { [self closeUiInternal:u64Gen replacing:NO]; }
- (void)toggleFullscreenOnMain { if (nil != self.streamWin) { [self.streamWin toggleFullScreen:nil]; } }
- (void)setHitRects:(const af_vw_hit_rect_st *)pastRects count:(uint32)u32Cnt {
  if (nil != self.hudView) { [self.hudView updateHitRects:pastRects count:u32Cnt]; }
}
- (void)webView:(WKWebView *)oWv didFinishNavigation:(WKNavigation *)oNav {
  (void)oNav; if (oWv == self.hudView) { af_vw_mac_register_hud_webview((__bridge void *)self.hudView, DM_TRUE); }
}
- (void)windowDidBecomeKey:(NSNotification *)oNote {
  if (oNote.object != self.streamWin) { return; }
  self.isKeyWin = YES; atomic_store(&g_bStreamIsKey, DM_TRUE);
  af_vw_mac_input_on_become_key();
  if (nil != self.contentView) { [self.streamWin invalidateCursorRectsForView:self.contentView]; }
}
- (void)windowDidResignKey:(NSNotification *)oNote {
  if (oNote.object != self.streamWin) { return; }
  self.isKeyWin = NO; atomic_store(&g_bStreamIsKey, DM_FALSE);
  [[NSCursor arrowCursor] set];
  af_vw_mac_input_on_resign_key();
}
- (void)windowDidEnterFullScreen:(NSNotification *)oNote {
  if (oNote.object != self.streamWin) { return; }
  atomic_store(&g_bStreamFullscreen, DM_TRUE);
  af_vw_mac_ui_eval_js("hud", "window.__afarHudFullscreen&&window.__afarHudFullscreen(true);");
}
- (void)windowDidExitFullScreen:(NSNotification *)oNote {
  if (oNote.object != self.streamWin) { return; }
  atomic_store(&g_bStreamFullscreen, DM_FALSE);
  af_vw_mac_ui_eval_js("hud", "window.__afarHudFullscreen&&window.__afarHudFullscreen(false);");
}
- (void)windowDidFailToEnterFullScreen:(NSWindow *)oWin {
  if (oWin != self.streamWin) { return; }
  atomic_store(&g_bStreamFullscreen, DM_FALSE);
  af_vw_mac_ui_eval_js("hud", "window.__afarHudFullscreen&&window.__afarHudFullscreen(false);");
}
- (void)windowDidFailToExitFullScreen:(NSWindow *)oWin {
  if (oWin != self.streamWin) { return; }
  bool_t bFs = (0u != (self.streamWin.styleMask & NSWindowStyleMaskFullScreen)) ? DM_TRUE : DM_FALSE;
  atomic_store(&g_bStreamFullscreen, bFs);
  af_vw_mac_ui_eval_js("hud", bFs ? "window.__afarHudFullscreen&&window.__afarHudFullscreen(true);"
                                  : "window.__afarHudFullscreen&&window.__afarHudFullscreen(false);");
}
- (void)windowWillClose:(NSNotification *)oNote {
  if (oNote.object != self.streamWin) { return; }
  uint64 u64ClosedGen = _u64UiGen;
  af_vw_mac_media_set_audio_accepting(DM_FALSE);
  if (0ULL != u64ClosedGen) { af_client_on_stream_win_closed(u64ClosedGen); }
  [self closeUiInternal:u64ClosedGen replacing:NO];
}

@end

/* ---- C 桥接出口 ---- */
static void af__gfx_on_main(void (^oBlk)(void)) {
  if ([NSThread isMainThread]) { oBlk(); } else { dispatch_async(dispatch_get_main_queue(), oBlk); }
}
static AFVwStreamController *af__get_stream_ctrl(void) {
  AFVwStreamController *oCtrl = nil;
  (void)pthread_mutex_lock(&g_stCtrlMtx); oCtrl = g_oStreamCtrl; (void)pthread_mutex_unlock(&g_stCtrlMtx);
  return oCtrl;
}
static AFVwStreamController *af__ensure_stream_ctrl(void) {
  AFVwStreamController *oCtrl = nil;
  (void)pthread_mutex_lock(&g_stCtrlMtx);
  if (nil == g_oStreamCtrl) { g_oStreamCtrl = [[AFVwStreamController alloc] init]; }
  oCtrl = g_oStreamCtrl; (void)pthread_mutex_unlock(&g_stCtrlMtx);
  return oCtrl;
}
bool_t af_vw_mac_gfx_is_stream_key_window(void) { return atomic_load(&g_bStreamIsKey) ? DM_TRUE : DM_FALSE; }
bool_t af_vw_mac_gfx_is_fullscreen(void) {
  if ([NSThread isMainThread]) {
    AFVwStreamController *oCtrl = af__get_stream_ctrl();
    bool_t bFs = ((nil != oCtrl) && (nil != oCtrl.streamWin) &&
                  (0u != (oCtrl.streamWin.styleMask & NSWindowStyleMaskFullScreen))) ? DM_TRUE : DM_FALSE;
    atomic_store(&g_bStreamFullscreen, bFs);
    return bFs;
  }
  return atomic_load(&g_bStreamFullscreen) ? DM_TRUE : DM_FALSE;
}
void af_vw_mac_gfx_toggle_fullscreen(void) {
  @autoreleasepool {
    af__gfx_on_main(^{ AFVwStreamController *oC = af__get_stream_ctrl(); if (nil != oC) { [oC toggleFullscreenOnMain]; } });
  }
}
int af_vw_mac_stream_open(dm_in uint64 u64Gen, dm_in const char *pcTitle, dm_in uint16 u16W,
                          dm_in uint16 u16H, dm_in bool_t bChroma444) {
  @autoreleasepool {
    NSString *oTitle = (NULL != pcTitle) ? ([NSString stringWithUTF8String:pcTitle] ?: @"Afar") : @"Afar";
    AFVwStreamController *oCtrl = af__ensure_stream_ctrl();
    [oCtrl prepareDecodeForGen:u64Gen chroma444:bChroma444];
    af__gfx_on_main(^{ [oCtrl openUiOnMainForGen:u64Gen title:oTitle width:u16W height:u16H]; });
  }
  return DM_SUCCESS;
}
void af_vw_mac_stream_close(dm_in uint64 u64Gen) {
  @autoreleasepool {
    AFVwStreamController *oCtrl = af__get_stream_ctrl();
    if (nil == oCtrl) { return; }
    [oCtrl beginCloseDecodeForGen:u64Gen];
    af__gfx_on_main(^{ [oCtrl closeGen:u64Gen]; });
  }
}
int af_vw_mac_video_submit(dm_in const af_cli_vid_frame_st *pstFrame) {
  if ((NULL == pstFrame) || (NULL == pstFrame->pu8Data) || (0u == pstFrame->u32Len)) { return DM_INVALID; }
  @autoreleasepool {
    AFVwStreamController *oCtrl = af__get_stream_ctrl();
    if (nil == oCtrl) { return DM_SUCCESS; }
    NSData *oCopy = [NSData dataWithBytes:pstFrame->pu8Data length:pstFrame->u32Len];
    [oCtrl submitFrame:oCopy gen:pstFrame->u64Gen flags:pstFrame->u32Flags captureUs:pstFrame->u64CaptureUs];
  }
  return DM_SUCCESS;
}
void af_vw_plat_set_hud_hit_rects(dm_in const af_vw_hit_rect_st *pastRects, dm_in uint32 u32Cnt) {
  af_vw_hit_rect_st astCopy[AF_VW_MAC_HUD_RECT_MAX];
  uint32 u32N = (u32Cnt > AF_VW_MAC_HUD_RECT_MAX) ? AF_VW_MAC_HUD_RECT_MAX : u32Cnt;
  if ((NULL != pastRects) && (u32N > 0u)) { memcpy(astCopy, pastRects, (size_t)u32N * sizeof(af_vw_hit_rect_st)); }
  else { u32N = 0u; }
  @autoreleasepool {
    NSData *oBox = (u32N > 0u) ? [NSData dataWithBytes:astCopy length:(size_t)u32N * sizeof(af_vw_hit_rect_st)] : nil;
    af__gfx_on_main(^{
      AFVwStreamController *oCtrl = af__get_stream_ctrl();
      if (nil != oCtrl) { [oCtrl setHitRects:(const af_vw_hit_rect_st *)oBox.bytes count:u32N]; }
    });
  }
}
void af_vw_mac_gfx_fini(void) {
  @autoreleasepool {
    AFVwStreamController *oCtrl = nil;
    (void)pthread_mutex_lock(&g_stCtrlMtx); oCtrl = g_oStreamCtrl; g_oStreamCtrl = nil; (void)pthread_mutex_unlock(&g_stCtrlMtx);
    if (nil != oCtrl) {
      [oCtrl beginCloseDecodeForGen:0ULL];
      af__gfx_on_main(^{ [oCtrl closeGen:0ULL]; });
    }
  }
}
