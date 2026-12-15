/**
 ******************************************************************************
 * @file    af_plat_stream.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   macOS ScreenCaptureKit 屏幕采集、350ms 静止补帧与生命周期编排。
 ******************************************************************************
 */

#define DM_LOG_MOD "plat_stream"

#include <dm.h>
#include <dm/log.h>
#include <dm/module.h>
#include "af_direct_proto.h"
#include "af_modules.h"
#include "plat/mac/af_plat_stream_int.h"
#include "plat/af_objc_undef.h"

#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <stdatomic.h>
#include <string.h>

#define AF_PLAT_IDLE_SHARP_NS (350ULL * NSEC_PER_MSEC)
#define AF_PLAT_SC_WAIT_NS (5ULL * NSEC_PER_SEC)
#define AF_PLAT_STOP_WAIT_NS (2ULL * NSEC_PER_SEC)

@interface AFPlatStreamDel : NSObject <SCStreamDelegate, SCStreamOutput>
@property(nonatomic, assign) uint64 u64Gen;
@property(nonatomic, assign) uint64 revision;
@property(nonatomic, assign) af_video_view_st view;
@property(nonatomic, assign) BOOL showsCursor;
@property(nonatomic, strong) id pendingSample;
@end

@interface AFPlatStartGate : NSObject
{
@public
  _Atomic int iState; /* 0=pending, 1=timed out, 2=started, 3=failed */
}
@end

@implementation AFPlatStartGate
@end

af__plat_stream_ctx_st g_stAfPs;
static SCStream *g_oScStream = nil;
static AFPlatStreamDel *g_oScDel = nil;
static id g_oSleepObs = nil;
static dispatch_source_t g_oIdleTimer = nil;
static dispatch_queue_t g_oCapQueue = nil;
static dispatch_group_t g_oStopGrp = nil;
static uint32 g_u32StopInflight = 0u;
_Atomic uint64 g_u64PsGen = 0u;
_Atomic uint64 g_u64PsRev = AF_PLAT_REV_NONE;
_Atomic uint64 g_u64PsFirstKeyRev = AF_PLAT_REV_NONE;

static void af__ps_on_sample(AFPlatStreamDel *delegate, CMSampleBufferRef sample);

@implementation AFPlatStreamDel
- (void)stream:(SCStream *)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
                   ofType:(SCStreamOutputType)type
{
  (void)stream;
  if ((SCStreamOutputTypeScreen == type) && (NULL != sampleBuffer))
  {
    af__ps_on_sample(self, sampleBuffer);
  }
}

- (void)stream:(SCStream *)stream didStopWithError:(NSError *)error
{
  const char *pcDom = error.domain.UTF8String;
  const char *pcMsg = error.localizedDescription.UTF8String;
  (void)stream;
  af_diag_inc(&g_stAfPsDiag.u64ErrCnt);
  DM_LOG_WARN("SCStream didStopWithError gen=%llu rev=%llu dom=%s code=%ld msg=%s",
              (unsigned long long)self.u64Gen, (unsigned long long)self.revision,
              (NULL != pcDom) ? pcDom : "none", (long)error.code,
              (NULL != pcMsg) ? pcMsg : "unknown");
  af__ps_on_sc_error(self.u64Gen, self.revision, DM_IO);
}
@end

/* ============================ 串行队列与 350ms 静止补帧 ============================ */

static void af__ps_init_gcd(void)
{
  static dispatch_once_t tOnce;

  dispatch_once(&tOnce, ^{
    dispatch_queue_attr_t oAttr = dispatch_queue_attr_make_with_qos_class(
        DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
    g_oCapQueue = dispatch_queue_create("com.afar.stream.capture", oAttr);
    g_oStopGrp = dispatch_group_create();
  });
}

dispatch_queue_t af__ps_queue(void)
{
  af__ps_init_gcd();
  return g_oCapQueue;
}

static dispatch_group_t af__ps_stop_grp(void)
{
  af__ps_init_gcd();
  return g_oStopGrp;
}

static void af__ps_arm_idle_timer(void)
{
  if (nil == g_oIdleTimer)
  {
    g_oIdleTimer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0u, 0u, af__ps_queue());
    dispatch_source_set_event_handler(g_oIdleTimer, ^{
      if (g_stAfPs.bActive && (!g_stAfPs.bStopping) && (NULL != g_stAfPs.pLastBuf))
      {
        af__ps_vt_encode_buf(g_stAfPs.pLastBuf, DM_FALSE, AF_VFLAG_IDLE_SHARP,
                             dm_hrtime() / 1000ULL);
      }
      if (nil != g_oIdleTimer)
      {
        dispatch_source_set_timer(g_oIdleTimer, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0u);
      }
    });
    dispatch_resume(g_oIdleTimer);
  }
  dispatch_source_set_timer(g_oIdleTimer, dispatch_time(DISPATCH_TIME_NOW, AF_PLAT_IDLE_SHARP_NS),
                            DISPATCH_TIME_FOREVER, 10ULL * NSEC_PER_MSEC);
}

static void af__ps_cancel_idle_timer(void)
{
  if (nil != g_oIdleTimer)
  {
    dispatch_source_cancel(g_oIdleTimer);
    g_oIdleTimer = nil;
  }
}

bool_t af__ps_current(uint64 gen, uint64 revision)
{
  return g_stAfPs.bActive && !g_stAfPs.bStopping && g_stAfPs.stCfg.u64Gen == gen &&
         g_stAfPs.stCfg.u64Revision == revision;
}

static void af__ps_on_sample(AFPlatStreamDel *delegate, CMSampleBufferRef pSample)
{
  uint64 u64CapUs = dm_hrtime() / 1000ULL;
  CVPixelBufferRef pBuf = NULL;
  bool_t bForceKey = DM_FALSE;

  if (!af__ps_current(delegate.u64Gen, delegate.revision) || !CMSampleBufferDataIsReady(pSample))
  {
    return;
  }
  pBuf = CMSampleBufferGetImageBuffer(pSample);
  NSArray *attachments = (__bridge NSArray *)CMSampleBufferGetSampleAttachmentsArray(pSample, false);
  NSNumber *status = attachments.firstObject[SCStreamFrameInfoStatus];
  if (!pBuf || !status || (status.integerValue != SCFrameStatusComplete &&
                           status.integerValue != SCFrameStatusStarted))
  {
    return;
  }
  /* SC 可以在 start completion 之前投第一帧，静止桌面可能不会再投。 */
  if (delegate != g_oScDel)
  {
    delegate.pendingSample = (__bridge id)pSample;
    return;
  }
  if (NULL != g_stAfPs.pLastBuf)
  {
    CVPixelBufferRelease(g_stAfPs.pLastBuf);
  }
  g_stAfPs.pLastBuf = CVPixelBufferRetain(pBuf);
  af_diag_inc(&g_stAfPsDiag.u64FramesCap);
  bForceKey = g_stAfPs.bForceNextIdr;
  g_stAfPs.bForceNextIdr = DM_FALSE;
  af__ps_vt_encode_buf(pBuf, bForceKey, 0u, u64CapUs);
  af__ps_arm_idle_timer();
}

static void af__ps_diag_note_err(dm_in const char *pcTag, dm_in uint64 u64Gen, dm_in uint64 u64Rev,
                                 dm_in int iCode)
{
  af_diag_inc(&g_stAfPsDiag.u64ErrCnt);
  DM_LOG_WARN("mac_stream %s gen=%llu rev=%llu code=%d", pcTag, (unsigned long long)u64Gen,
              (unsigned long long)u64Rev, iCode);
}

void af__ps_on_sc_error(uint64 u64Gen, uint64 revision, int iReason)
{
  dispatch_async(af__ps_queue(), ^{
    if (!af__ps_current(u64Gen, revision)) { return; }
    if (g_stAfPs.stCfg.pfOnSource)
    {
      g_stAfPs.stCfg.pfOnSource(u64Gen, revision, iReason, NULL, g_stAfPs.stCfg.pvUser);
    }
    else if (g_stAfPs.stCfg.pfOnStopped)
    {
      g_stAfPs.stCfg.pfOnStopped(u64Gen, iReason, g_stAfPs.stCfg.pvUser);
    }
  });
}

/* ============================ SCStream 创建与启停 ============================ */

static SCDisplay *af__ps_pick_display(dm_in SCShareableContent *oContent, dm_in uint32 u32DispId)
{
  if (nil == oContent)
  {
    return nil;
  }
  for (SCDisplay *oD in oContent.displays)
  {
    if ((0u == u32DispId) || (oD.displayID == u32DispId))
    {
      return oD;
    }
  }
  return nil;
}

static SCDisplay *af__ps_find_display_once(dm_in uint32 u32DispId)
{
  __block SCDisplay *oFound = nil;
  dispatch_semaphore_t oSem = dispatch_semaphore_create(0);

  [SCShareableContent
      getShareableContentExcludingDesktopWindows:NO
                             onScreenWindowsOnly:NO
                               completionHandler:^(SCShareableContent *oContent, NSError *oErr) {
                                 if (nil == oErr) { oFound = af__ps_pick_display(oContent, u32DispId); }
                                 dispatch_semaphore_signal(oSem);
                               }];
  if (dispatch_semaphore_wait(oSem, dispatch_time(DISPATCH_TIME_NOW, AF_PLAT_SC_WAIT_NS)))
  {
    return nil;
  }
  return oFound;
}

static SCDisplay *af__ps_find_display(dm_in uint32 u32DispId)
{
  SCDisplay *oFound = af__ps_find_display_once(u32DispId);
  uint32 u32Try = 0u;

  while ((nil == oFound) && (0u != u32DispId) && (u32Try < 10u))
  {
    dm_sleep(100u);
    oFound = af__ps_find_display_once(u32DispId);
    u32Try++;
  }
  return oFound;
}

static void af__ps_leave_stop_on_q(void)
{
  if (g_u32StopInflight > 0u)
  {
    g_u32StopInflight--;
  }
  dispatch_group_leave(af__ps_stop_grp());
}

static void af__ps_stop_orphan_sc(dm_in SCStream *oSt)
{
  if (nil == oSt)
  {
    return;
  }
  dispatch_group_enter(af__ps_stop_grp());
  dispatch_async(af__ps_queue(), ^{
    g_u32StopInflight++;
    [oSt stopCaptureWithCompletionHandler:^(NSError *oErr) {
      (void)oErr;
      dispatch_async(af__ps_queue(), ^{
        af__ps_leave_stop_on_q();
      });
    }];
  });
}

bool_t af_plat_video_view(uint32 display, const af_rect_f_st *bounds, uint16 width, uint16 height,
                          af_video_view_st *view)
{
  if (!display || !bounds || !view || !width || !height || !isfinite(bounds->dX) || !isfinite(bounds->dY) ||
      !isfinite(bounds->dW) || !isfinite(bounds->dH) || bounds->dW <= 0 || bounds->dH <= 0)
  { return DM_FALSE; }
  double scale = fmin(width / bounds->dW, height / bounds->dH);
  double w = fmax(1, round(bounds->dW * scale));
  double h = fmax(1, round(bounds->dH * scale));
  view->u32DispId = display;
  view->stBounds = *bounds;
  view->stContent = (af_rect_f_st){floor((width - w) / 2) / width,
                                   floor((height - h) / 2) / height, w / width, h / height};
  return DM_TRUE;
}

static SCStreamConfiguration *af__ps_make_sc_cfg(dm_in const af_plat_stream_cfg_st *pstCfg,
                                                 dm_in const af_video_view_st *pstView,
                                                 dm_in bool_t bEff444)
{
  SCStreamConfiguration *oCfg = [[SCStreamConfiguration alloc] init];
  int32 i32Fps = (0u != pstCfg->u16Fps) ? (int32)pstCfg->u16Fps : 60;

  oCfg.width = pstCfg->u16EncW;
  oCfg.height = pstCfg->u16EncH;
  oCfg.destinationRect = CGRectMake(round(pstView->stContent.dX * oCfg.width),
                                    round(pstView->stContent.dY * oCfg.height),
                                    round(pstView->stContent.dW * oCfg.width),
                                    round(pstView->stContent.dH * oCfg.height));
  oCfg.backgroundColor = CGColorGetConstantColor(kCGColorBlack);
  oCfg.minimumFrameInterval = CMTimeMake(1000, i32Fps * 1100);
  oCfg.queueDepth = 6;
  oCfg.showsCursor = af__ps_cur_showing_host() ? YES : NO;
  oCfg.pixelFormat = bEff444 ? kCVPixelFormatType_444YpCbCr8BiPlanarFullRange
                             : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
  if (@available(macOS 13.0, *))
  {
    /* AF-058: 创建即常开系统音频采集（未推流时音频回调 O(1) 早退），规避运行时 updateConfiguration 静默无声 */
    oCfg.capturesAudio = YES;
    oCfg.excludesCurrentProcessAudio = YES;
    oCfg.sampleRate = 48000;
    oCfg.channelCount = 2;
  }
  return oCfg;
}

static void af__ps_attach_audio_out(dm_in SCStream *oSt)
{
  if (@available(macOS 13.0, *))
  {
    id<SCStreamOutput> oAudOut = (id<SCStreamOutput>)af__pa_stream_output();
    dispatch_queue_t oAudQ = af__pa_audio_queue();
    NSError *oAudErr = nil;

    if ((nil == oAudOut) || (nil == oAudQ))
    {
      DM_LOG_WARN("SCStream addStreamOutput(audio) skipped: out=%d q=%d",
                  (nil != oAudOut) ? 1 : 0, (nil != oAudQ) ? 1 : 0);
      return;
    }
    if (![oSt addStreamOutput:oAudOut
                         type:SCStreamOutputTypeAudio
           sampleHandlerQueue:oAudQ
                        error:&oAudErr])
    {
      const char *pcMsg = oAudErr.localizedDescription.UTF8String;
      DM_LOG_WARN("SCStream addStreamOutput(audio) failed: %s",
                  (NULL != pcMsg) ? pcMsg : "unknown");
      return;
    }
    DM_LOG_INFO("SCStream addStreamOutput(audio) attached");
  }
}

static int af__ps_build_and_start_sc(dm_in SCDisplay *oDisp,
                                     dm_in const af_plat_stream_cfg_st *pstCfg,
                                     dm_in bool_t bEff444, dm_out SCStream *__strong *poOutSt,
                                     dm_out AFPlatStreamDel *__strong *poOutDel)
{
  @autoreleasepool
  {
    SCContentFilter *oFilter = [[SCContentFilter alloc] initWithDisplay:oDisp excludingWindows:@[]];
    AFPlatStreamDel *oDel = [[AFPlatStreamDel alloc] init];
    SCStreamConfiguration *oCfg = nil;
    SCStream *oSt = nil;
    NSError *oErr = nil;
    AFPlatStartGate *oGate = [[AFPlatStartGate alloc] init];
    dispatch_semaphore_t oSem = dispatch_semaphore_create(0);

    *poOutSt = nil;
    *poOutDel = nil;
    af_rect_f_st bounds;
    af_video_view_st view;
    if (!af_plat_disp_bounds(oDisp.displayID, &bounds) ||
        !af_plat_video_view(oDisp.displayID, &bounds, pstCfg->u16EncW, pstCfg->u16EncH, &view))
    { return DM_NOT_FOUND; }
    oCfg = af__ps_make_sc_cfg(pstCfg, &view, bEff444);
    oDel.u64Gen = pstCfg->u64Gen;
    oDel.revision = pstCfg->u64Revision;
    oDel.view = view;
    oDel.showsCursor = oCfg.showsCursor;
    oSt = [[SCStream alloc] initWithFilter:oFilter configuration:oCfg delegate:oDel];
    if ((nil == oSt) || (![oSt addStreamOutput:oDel
                                          type:SCStreamOutputTypeScreen
                            sampleHandlerQueue:af__ps_queue()
                                         error:&oErr]))
    {
      return DM_FAILD;
    }
    af__ps_attach_audio_out(oSt);
    atomic_store(&oGate->iState, 0);
    [oSt startCaptureWithCompletionHandler:^(NSError *oStartErr) {
      int iExp = 0;
      if (atomic_compare_exchange_strong(&oGate->iState, &iExp, oStartErr ? 3 : 2))
      {
        dispatch_semaphore_signal(oSem);
      }
      else if (nil == oStartErr)
      {
        af__ps_stop_orphan_sc(oSt);
      }
    }];
    if (0 != dispatch_semaphore_wait(oSem, dispatch_time(DISPATCH_TIME_NOW, AF_PLAT_SC_WAIT_NS)))
    {
      int iExp = 0;
      if (!atomic_compare_exchange_strong(&oGate->iState, &iExp, 1) && iExp == 2)
      {
        af__ps_stop_orphan_sc(oSt);
      }
      return DM_TIMEOUT;
    }
    if (atomic_load(&oGate->iState) != 2)
    {
      return DM_FAILD;
    }
    *poOutSt = oSt;
    *poOutDel = oDel;
    return DM_SUCCESS;
  }
}

static void af__ps_teardown_all_locked(void)
{
  af__ps_vt_teardown_locked();
  g_oScDel = nil;
}

static void af__ps_remove_sleep_obs(void)
{
  if (nil != g_oSleepObs)
  {
    [[[NSWorkspace sharedWorkspace] notificationCenter] removeObserver:g_oSleepObs];
    g_oSleepObs = nil;
  }
}

static void af__ps_attach_sleep_obs(dm_in uint64 u64Gen)
{
  af__ps_remove_sleep_obs();
  g_oSleepObs = [[[NSWorkspace sharedWorkspace] notificationCenter]
      addObserverForName:NSWorkspaceWillSleepNotification
                  object:nil
                   queue:nil
              usingBlock:^(NSNotification *oNote) {
                (void)oNote;
                dispatch_async(af__ps_queue(), ^{
                  if (g_stAfPs.bActive && g_stAfPs.stCfg.u64Gen == u64Gen && g_stAfPs.stCfg.pfOnStopped)
                  { g_stAfPs.stCfg.pfOnStopped(u64Gen, DM_SHUTTING_DOWN, g_stAfPs.stCfg.pvUser); }
                });
              }];
}

void af__ps_apply_sc_cursor_on_q(dm_in bool_t bShowCursor)
{
  SCStream *oSt = g_oScStream;
  SCStreamConfiguration *oCfg = nil;

  if ((nil == oSt) || (nil == g_oScDel) || (!g_stAfPs.bActive) || g_stAfPs.bStopping)
  {
    return;
  }
  oCfg = af__ps_make_sc_cfg(&g_stAfPs.stCfg, &g_stAfPs.stView, g_stAfPs.bEff444);
  oCfg.showsCursor = bShowCursor ? YES : NO;
  g_oScDel.showsCursor = oCfg.showsCursor;
  [oSt updateConfiguration:oCfg
         completionHandler:^(NSError *oErr) {
           if (nil != oErr)
           {
             const char *pcMsg = oErr.localizedDescription.UTF8String;
             DM_LOG_WARN("SCStream updateConfiguration(cursor=%d) failed: %s",
                         bShowCursor ? 1 : 0, (NULL != pcMsg) ? pcMsg : "unknown");
           }
         }];
}

void af__ps_audio_apply_enabled(dm_in bool_t bEnable)
{
  /* AF-058: SCStream 创建即固定 capturesAudio=YES，无需运行时 updateConfiguration 切换 */
  (void)bEnable;
}

static void af__ps_install_sc(SCStream *stream, AFPlatStreamDel *delegate)
{
  bool_t bWantCur = af__ps_cur_showing_host();

  g_oScStream = stream;
  g_oScDel = delegate;
  g_stAfPs.stView = delegate.view;
  af__pa_on_stream_rebuilt();
  af__ps_cur_arm_on_q();
  if ((bWantCur ? YES : NO) != delegate.showsCursor)
  {
    af__ps_apply_sc_cursor_on_q(bWantCur);
  }
  if (delegate.pendingSample)
  {
    af__ps_on_sample(delegate, (__bridge CMSampleBufferRef)delegate.pendingSample);
    delegate.pendingSample = nil;
  }
  uint64 gen = delegate.u64Gen, revision = delegate.revision;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, AF_PLAT_SC_WAIT_NS), af__ps_queue(), ^{
    if (af__ps_current(gen, revision) && (atomic_load(&g_u64PsFirstKeyRev) != revision))
    {
      af__ps_diag_note_err("first_idr_timeout", gen, revision, DM_TIMEOUT);
      af__ps_on_sc_error(gen, revision, DM_TIMEOUT);
    }
  });
}

int af_plat_stream_start(dm_in const af_plat_stream_cfg_st *pstCfg, dm_out bool_t *pbEff444,
                         dm_out bool_t *pbEffNoCursor)
{
  SCDisplay *oDisp = nil;
  SCStream *oNewSt = nil;
  AFPlatStreamDel *oNewDel = nil;
  __block int iErr = DM_FAILD;
  __block bool_t bEff = DM_FALSE;

  if ((NULL == pstCfg) || (NULL == pbEff444) || (0u == pstCfg->u16EncW) || (0u == pstCfg->u16EncH))
  {
    return DM_INVALID;
  }
  if (NULL != pbEffNoCursor)
  {
    *pbEffNoCursor = DM_FALSE;
  }
  if (!af_plat_perm_screen_capture())
  {
    af__ps_diag_log_start(pstCfg, DM_FALSE, AF_ERR_PERM_SC);
    return AF_ERR_PERM_SC;
  }
  /* H3: SCShareableContent 枚举在 Q_capture 之外执行，严禁在串行队列内等 5s 信号量 */
  oDisp = af__ps_find_display(pstCfg->u32DispId);
  if (nil == oDisp)
  {
    af__ps_diag_log_start(pstCfg, DM_FALSE, DM_NOT_FOUND);
    return DM_NOT_FOUND;
  }
  dispatch_sync(af__ps_queue(), ^{
    if (g_stAfPs.bActive || (g_u32StopInflight > 0u))
    {
      iErr = AF_ERR_STREAM_BUSY;
      return;
    }
    memset(&g_stAfPs, 0, sizeof(g_stAfPs));
    g_stAfPs.stCfg = *pstCfg;
    af__ps_cur_init_on_q(pstCfg->bNoCursor);
    g_stAfPs.bForceNextIdr = DM_TRUE;
    iErr = af__ps_vt_create(pstCfg, &bEff);
    if (DM_SUCCESS == iErr)
    {
      g_stAfPs.bActive = DM_TRUE;
      atomic_store(&g_u64PsGen, pstCfg->u64Gen);
      atomic_store(&g_u64PsRev, pstCfg->u64Revision);
      atomic_store(&g_u64PsFirstKeyRev, AF_PLAT_REV_NONE);
    }
  });
  if (DM_SUCCESS != iErr)
  {
    af__ps_diag_log_start(pstCfg, bEff, iErr);
    return iErr;
  }
  iErr = af__ps_build_and_start_sc(oDisp, pstCfg, bEff, &oNewSt, &oNewDel);
  dispatch_sync(af__ps_queue(), ^{
    bool_t bSame = g_stAfPs.bActive && (!g_stAfPs.bStopping) &&
                   (g_stAfPs.stCfg.u64Gen == pstCfg->u64Gen) &&
                   (atomic_load(&g_u64PsGen) == pstCfg->u64Gen);
    if ((DM_SUCCESS != iErr) || (!bSame))
    {
      if (nil != oNewSt) { af__ps_stop_orphan_sc(oNewSt); }
      if (atomic_load(&g_u64PsGen) == pstCfg->u64Gen) { af__ps_teardown_all_locked(); }
      iErr = (DM_SUCCESS != iErr) ? iErr : DM_SHUTTING_DOWN;
      return;
    }
    af__ps_install_sc(oNewSt, oNewDel);
    af__ps_activity_begin();
    af__ps_attach_sleep_obs(pstCfg->u64Gen);
  });
  *pbEff444 = bEff;
  if ((DM_SUCCESS == iErr) && (NULL != pbEffNoCursor)) { *pbEffNoCursor = pstCfg->bNoCursor ? DM_TRUE : DM_FALSE; }
  af__ps_diag_log_start(pstCfg, bEff, iErr);
  return iErr;
}

static void af__ps_finish_stop_on_q(dm_in uint64 u64Gen, dm_in af_plat_vid_stop_cb pfOnDone,
                                    dm_io void *pvUser)
{
  /* H1: 严格校验代次，过期停流绝不破坏新流 pVt 也不向新流回调 STOPPED */
  if (u64Gen != atomic_load(&g_u64PsGen))
  {
    return;
  }
  af__ps_teardown_all_locked();
  if (NULL != pfOnDone)
  {
    pfOnDone(u64Gen, DM_SUCCESS, pvUser);
  }
}

void af_plat_stream_stop_async(dm_in uint64 u64Gen, dm_in af_plat_vid_stop_cb pfOnDone,
                               dm_io void *pvUser)
{
  dispatch_group_enter(af__ps_stop_grp());
  dispatch_async(af__ps_queue(), ^{
    SCStream *oSt = nil;
    if (u64Gen != atomic_load(&g_u64PsGen))
    {
      dispatch_group_leave(af__ps_stop_grp());
      return;
    }
    oSt = g_oScStream;
    g_oScStream = nil;
    g_stAfPs.bStopping = DM_TRUE;
    g_stAfPs.bActive = DM_FALSE;
    atomic_store(&g_u64PsRev, AF_PLAT_REV_NONE);
    af__ps_activity_end();
    af__ps_cancel_idle_timer();
    af__ps_cur_stop_on_q();
    af__ps_remove_sleep_obs();
    if (nil == oSt)
    {
      af__ps_finish_stop_on_q(u64Gen, pfOnDone, pvUser);
      dispatch_group_leave(af__ps_stop_grp());
      return;
    }
    g_u32StopInflight++;
    [oSt stopCaptureWithCompletionHandler:^(NSError *oErr) {
      (void)oErr;
      dispatch_async(af__ps_queue(), ^{
        af__ps_finish_stop_on_q(u64Gen, pfOnDone, pvUser);
        af__ps_leave_stop_on_q();
      });
    }];
  });
}

void af_plat_stream_stop_sync(void)
{
  uint64 u64Gen = atomic_load(&g_u64PsGen);

  af_plat_stream_stop_async(u64Gen, NULL, NULL);
  (void)dispatch_group_wait(af__ps_stop_grp(),
                            dispatch_time(DISPATCH_TIME_NOW, AF_PLAT_STOP_WAIT_NS));
  dispatch_sync(af__ps_queue(), ^{
    if (u64Gen == atomic_load(&g_u64PsGen))
    {
      af__ps_teardown_all_locked();
    }
  });
}

void af_plat_stream_force_idr(dm_in uint64 u64Gen)
{
  dispatch_async(af__ps_queue(), ^{
    if ((!g_stAfPs.bActive) || g_stAfPs.bStopping || (g_stAfPs.stCfg.u64Gen != u64Gen))
    {
      return;
    }
    if ((NULL != g_stAfPs.pLastBuf) && (NULL != g_stAfPs.pVt))
    {
      af__ps_vt_encode_buf(g_stAfPs.pLastBuf, DM_TRUE, 0u, dm_hrtime() / 1000ULL);
    }
    else
    {
      g_stAfPs.bForceNextIdr = DM_TRUE;
    }
  });
}

void af_plat_stream_set_bitrate(dm_in uint64 u64Gen, dm_in uint32 u32AvgBps)
{
  uint32 u32Clamped = (u32AvgBps < AF_PLAT_MIN_BITRATE)
                          ? AF_PLAT_MIN_BITRATE
                          : ((u32AvgBps > AF_PLAT_MAX_BITRATE) ? AF_PLAT_MAX_BITRATE : u32AvgBps);
  uint32 u32Peak = (uint32)(((uint64)u32Clamped * 3ULL) / 16ULL);

  dispatch_async(af__ps_queue(), ^{
    if ((!g_stAfPs.bActive) || g_stAfPs.bStopping || (g_stAfPs.stCfg.u64Gen != u64Gen) ||
        (NULL == g_stAfPs.pVt))
    {
      return;
    }
    af__ps_vt_apply_bitrate(g_stAfPs.pVt, u32Clamped, u32Peak);
  });
}

static void af__ps_rebuild_sc_async(dm_in const af_plat_stream_cfg_st *pstSnap,
                                    dm_in bool_t bEff444)
{
  af_plat_stream_cfg_st stCfg = *pstSnap;

  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    SCDisplay *oDisp = af__ps_find_display(stCfg.u32DispId);
    SCStream *oNewSt = nil;
    AFPlatStreamDel *oNewDel = nil;
    int iErr = (nil != oDisp) ? af__ps_build_and_start_sc(oDisp, &stCfg, bEff444, &oNewSt, &oNewDel)
                              : DM_NOT_FOUND;
    dispatch_async(af__ps_queue(), ^{
      if (!af__ps_current(stCfg.u64Gen, stCfg.u64Revision))
      {
        af__ps_stop_orphan_sc(oNewSt);
      }
      else if (DM_SUCCESS != iErr)
      {
        af__ps_diag_note_err("switch_rebuild", stCfg.u64Gen, stCfg.u64Revision, iErr);
        af__ps_on_sc_error(stCfg.u64Gen, stCfg.u64Revision, iErr);
      }
      else
      {
        af__ps_install_sc(oNewSt, oNewDel);
      }
    });
  });
}

void af_plat_stream_switch_source(uint64 u64Gen, uint32 u32NewDispId, uint64 revision)
{
  dispatch_async(af__ps_queue(), ^{
    SCStream *oOld = nil;
    af_plat_stream_cfg_st stSnap;
    bool_t bEff444 = DM_FALSE;

    if ((!g_stAfPs.bActive) || g_stAfPs.bStopping || (g_stAfPs.stCfg.u64Gen != u64Gen) ||
        (atomic_load(&g_u64PsGen) != u64Gen))
    {
      return;
    }
    oOld = g_oScStream;
    g_oScStream = nil;
    g_oScDel = nil;
    af__ps_cancel_idle_timer();
    af__ps_cur_stop_on_q();
    /* VT 输出按提交时的代数过滤；连静止补帧也必须来自新源。 */
    if (g_stAfPs.pLastBuf) { CVPixelBufferRelease(g_stAfPs.pLastBuf); g_stAfPs.pLastBuf = NULL; }
    g_stAfPs.stCfg.u64Revision = revision ? revision : g_stAfPs.stCfg.u64Revision + 1;
    atomic_store(&g_u64PsRev, g_stAfPs.stCfg.u64Revision);
    atomic_store(&g_u64PsFirstKeyRev, AF_PLAT_REV_NONE);
    g_stAfPs.stCfg.u32DispId = u32NewDispId;
    g_stAfPs.bForceNextIdr = DM_TRUE;
    af_diag_inc(&g_stAfPsDiag.u64SwitchCnt);
    DM_LOG_INFO("mac_stream switch_source gen=%llu disp=%u rev=%llu",
                (unsigned long long)u64Gen, (unsigned)u32NewDispId,
                (unsigned long long)g_stAfPs.stCfg.u64Revision);
    stSnap = g_stAfPs.stCfg;
    bEff444 = g_stAfPs.bEff444;
    if (nil == oOld)
    {
      af__ps_rebuild_sc_async(&stSnap, bEff444);
      return;
    }
    dispatch_group_enter(af__ps_stop_grp());
    g_u32StopInflight++;
    __block BOOL stopDone = NO; /* 仅在 Q_capture 访问，不能用其他停机操作的计数判断本次超时。 */
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, AF_PLAT_SC_WAIT_NS), af__ps_queue(), ^{
      if (!stopDone && af__ps_current(u64Gen, stSnap.u64Revision))
      {
        af__ps_diag_note_err("switch_stop_timeout", u64Gen, stSnap.u64Revision, DM_TIMEOUT);
        af__ps_on_sc_error(u64Gen, stSnap.u64Revision, DM_TIMEOUT);
      }
    });
    [oOld stopCaptureWithCompletionHandler:^(NSError *oErr) {
      dispatch_async(af__ps_queue(), ^{
        stopDone = YES;
        if (af__ps_current(u64Gen, stSnap.u64Revision))
        {
          if (oErr)
          {
            af__ps_diag_note_err("switch_stop_err", u64Gen, stSnap.u64Revision, (int)oErr.code);
            af__ps_on_sc_error(u64Gen, stSnap.u64Revision, DM_IO);
          }
          else { af__ps_rebuild_sc_async(&stSnap, bEff444); }
        }
        af__ps_leave_stop_on_q();
      });
    }];
  });
}

void af_plat_stream_switch_disp(uint64 gen, uint32 source)
{
  af_plat_stream_switch_source(gen, source, 0);
}
