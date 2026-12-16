/**
 ******************************************************************************
 * @file    af_plat_stream_idle.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   macOS 屏幕采集微小脏区免重置分类与 350ms 单次静止锐化补帧定时器。
 ******************************************************************************
 */

#define DM_LOG_MOD "plat_stream"

#include <dm.h>
#include <dm/log.h>
#include "af_direct_proto.h"
#include "plat/mac/af_plat_stream_int.h"
#include "plat/af_objc_undef.h"

#import <CoreGraphics/CoreGraphics.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#define AF_PLAT_IDLE_SHARP_NS  (350ULL * NSEC_PER_MSEC)
#define AF_PLAT_TINY_DIRTY_PPM 6000u

static dispatch_source_t g_oIdleTimer = nil;
static bool_t g_bIdleProbeLogged = DM_FALSE;

bool_t af__ps_dirty_is_tiny(dm_in CFArrayRef pRects, dm_in double dRefArea)
{
  CFIndex nCnt = 0;
  double dArea = 0.0;
  double dLimit = 0.0;

  if ((NULL == pRects) || (!(dRefArea > 0.0)))
  {
    return DM_FALSE;
  }
  nCnt = CFArrayGetCount(pRects);
  if (0 == nCnt)
  {
    return DM_TRUE;
  }
  dLimit = dRefArea * (double)AF_PLAT_TINY_DIRTY_PPM;
  for (CFIndex i = 0; i < nCnt; i++)
  {
    CFTypeRef pItem = CFArrayGetValueAtIndex(pRects, i);
    CGRect stR = CGRectZero;
    if ((NULL == pItem) || (CFGetTypeID(pItem) != CFDictionaryGetTypeID()) ||
        (!CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)pItem, &stR)))
    {
      return DM_FALSE;
    }
    if ((stR.size.width <= 0.0) || (stR.size.height <= 0.0))
    {
      continue;
    }
    dArea += (double)stR.size.width * (double)stR.size.height;
    if ((dArea * 1e6) > dLimit)
    {
      return DM_FALSE;
    }
  }
  return DM_TRUE;
}

/* Tiny dirty non-key frames skip resetting the 350ms timer and return KEEP_SHARP for diag only
 * (no VT QP switch, preventing LLRC drop storms); only 350ms expiry emits IDLE_SHARP (QP=16). */
uint32 af__ps_idle_flags(dm_in bool_t bTiny, dm_in bool_t bForceKey, dm_out bool_t *pbArm)
{
  if (NULL != pbArm)
  {
    *pbArm = ((!bTiny) || bForceKey) ? DM_TRUE : DM_FALSE;
  }
  return (bTiny && (!bForceKey)) ? AF_PS_VT_FLAG_KEEP_SHARP : 0u;
}

static double af__ps_dirty_probe_area(dm_in CFArrayRef pRects, dm_out uint32 *pu32Cnt)
{
  double dArea = 0.0;
  CFIndex nCnt = 0;

  if (NULL != pu32Cnt)
  {
    *pu32Cnt = 0u;
  }
  if (NULL == pRects)
  {
    return 0.0;
  }
  nCnt = CFArrayGetCount(pRects);
  if (NULL != pu32Cnt)
  {
    *pu32Cnt = (nCnt > 0) ? (uint32)nCnt : 0u;
  }
  for (CFIndex i = 0; i < nCnt; i++)
  {
    CFTypeRef pItem = CFArrayGetValueAtIndex(pRects, i);
    CGRect stR = CGRectZero;
    if ((NULL != pItem) && (CFGetTypeID(pItem) == CFDictionaryGetTypeID()) &&
        CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)pItem, &stR) &&
        (stR.size.width > 0.0) && (stR.size.height > 0.0))
    {
      dArea += (double)stR.size.width * (double)stR.size.height;
    }
  }
  return dArea;
}

static void af__ps_idle_fallback_ref(dm_in CFDictionaryRef pInfo, dm_out double *pdRefW,
                                     dm_out double *pdRefH)
{
  CFTypeRef pRawContent =
      CFDictionaryGetValue(pInfo, (__bridge CFStringRef)SCStreamFrameInfoContentRect);
  CFTypeRef pRawScale =
      CFDictionaryGetValue(pInfo, (__bridge CFStringRef)SCStreamFrameInfoScaleFactor);
  CGRect stContent = CGRectZero;
  double dScale = 1.0;

  if ((NULL != pRawScale) && (CFGetTypeID(pRawScale) == CFNumberGetTypeID()))
  {
    double dTmp = 0.0;
    if (CFNumberGetValue((CFNumberRef)pRawScale, kCFNumberDoubleType, &dTmp) && (dTmp > 0.0))
    {
      dScale = dTmp;
    }
  }
  if ((NULL != pRawContent) && (CFGetTypeID(pRawContent) == CFDictionaryGetTypeID()) &&
      CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)pRawContent, &stContent) &&
      (stContent.size.width > 0.0) && (stContent.size.height > 0.0))
  {
    *pdRefW = (double)stContent.size.width * dScale;
    *pdRefH = (double)stContent.size.height * dScale;
  }
}

uint32 af__ps_idle_on_frame(dm_in CMSampleBufferRef pSample, dm_in CVPixelBufferRef pBuf,
                            dm_in bool_t bForceKey)
{
  CFArrayRef pArr =
      (NULL != pSample) ? CMSampleBufferGetSampleAttachmentsArray(pSample, false) : NULL;
  CFDictionaryRef pInfo = NULL;
  CFArrayRef pRects = NULL;
  size_t uBufW = (NULL != pBuf) ? CVPixelBufferGetWidth(pBuf) : 0u;
  size_t uBufH = (NULL != pBuf) ? CVPixelBufferGetHeight(pBuf) : 0u;
  double dRefW = (double)uBufW;
  double dRefH = (double)uBufH;
  double dRefArea = 0.0;
  bool_t bTiny = DM_FALSE;
  bool_t bArm = DM_TRUE;
  uint32 u32Flags = 0u;

  if ((NULL != pArr) && (CFArrayGetCount(pArr) > 0))
  {
    CFTypeRef pFirst = CFArrayGetValueAtIndex(pArr, 0);
    if ((NULL != pFirst) && (CFGetTypeID(pFirst) == CFDictionaryGetTypeID()))
    {
      pInfo = (CFDictionaryRef)pFirst;
    }
  }
  if (NULL != pInfo)
  {
    CFTypeRef pRawRects =
        CFDictionaryGetValue(pInfo, (__bridge CFStringRef)SCStreamFrameInfoDirtyRects);
    if ((NULL != pRawRects) && (CFGetTypeID(pRawRects) == CFArrayGetTypeID()))
    {
      pRects = (CFArrayRef)pRawRects;
    }
    if ((0u == uBufW) || (0u == uBufH))
    {
      af__ps_idle_fallback_ref(pInfo, &dRefW, &dRefH);
    }
  }
  dRefArea = dRefW * dRefH;
  bTiny = af__ps_dirty_is_tiny(pRects, dRefArea);
  if (!g_bIdleProbeLogged)
  {
    uint32 u32Cnt = 0u;
    double dArea = af__ps_dirty_probe_area(pRects, &u32Cnt);
    double dPpm = (dRefArea > 0.0) ? ((dArea * 1e6) / dRefArea) : 0.0;
    g_bIdleProbeLogged = DM_TRUE;
    DM_LOG_INFO("mac_stream dirty_probe n=%u area=%.0f ref=%.0fx%.0f ppm=%.0f buf=%zux%zu tiny=%d",
                (unsigned)u32Cnt, dArea, dRefW, dRefH, dPpm, uBufW, uBufH, (int)bTiny);
  }
  u32Flags = af__ps_idle_flags(bTiny, bForceKey, &bArm);
  if (bArm)
  {
    af__ps_idle_arm();
  }
  return u32Flags;
}

void af__ps_idle_arm(void)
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

void af__ps_idle_cancel(void)
{
  g_bIdleProbeLogged = DM_FALSE;
  if (nil != g_oIdleTimer)
  {
    dispatch_source_cancel(g_oIdleTimer);
    g_oIdleTimer = nil;
  }
}
