/**
 ******************************************************************************
 * @file    af_plat_stream_vt.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   macOS VideoToolbox HEVC 硬编会话管理、码率调控与 CONFIG/帧打包。
 ******************************************************************************
 */

#define DM_LOG_MOD "plat_stream"

#include <dm.h>
#include <dm/diag.h>
#include <dm/log.h>
#include "af_direct_proto.h"
#include "af_modules.h"
#include "plat/mac/af_plat_stream_int.h"
#include "plat/af_objc_undef.h"

#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>

#include <math.h>
#include <stdatomic.h>
#include <string.h>

#define AF_VT_MIN_BITRATE           3000000u
#define AF_VT_ABS_MAX_BITRATE       40000000u
#define AF_VT_NORM_MAX_QP           28
#define AF_VT_PS_CACHE_MAX          512u
#define AF_PLAT_PHYS_MOUSE_GUARD_NS 180000000ULL
#define AF_PLAT_CUR_POLL_NS         (50ULL * NSEC_PER_MSEC)

typedef struct af__ps_emit_ctx
{
  uint64 u64Gen;
  uint64 u64Rev;
  uint16 u16EncW;
  uint16 u16EncH;
  bool_t bEff444;
  bool_t bForceKey;
  uint32 u32ExtraFlags;
  uint64 u64CapUs;
  af_plat_vid_frame_cb pfOnFrame;
  af_video_source_cb pfOnSource;
  af_video_view_st stView;
  void *pvUser;
} af__ps_emit_ctx_st;

typedef struct af__vt_ps_cache
{
  bool_t bValid;
  uint64 u64CachedGen;
  uint64 u64CachedRev;
  uint16 u16EncW;
  uint16 u16EncH;
  uint16 au16Len[3];
  uint8 aau8Ps[3][AF_VT_PS_CACHE_MAX];
} af__vt_ps_cache_st;

af__plat_stream_diag_st g_stAfPsDiag;
static af__vt_ps_cache_st g_stAfVtPsCache;
static id<NSObject> g_oAfActivity = nil;
static dm_diag_u64_st g_u64AfVtLastDropLogNs = DM_DIAG_INIT;
static dm_diag_u64_st g_u64AfVtLastErrLogNs = DM_DIAG_INIT;
static _Atomic uint64 g_u64AfRemoteInNs = 0u;
static _Atomic bool_t g_bAfHostCurVis = DM_TRUE;
static _Atomic bool_t g_bAfNoCursorMode = DM_FALSE;
static _Atomic bool_t g_bAfCurStreamActive = DM_FALSE;
static _Atomic uint64 g_u64AfCurEpoch = 0u;
static dispatch_source_t g_oAfCurTimer = nil;
static uint64 g_u64AfCurPosEpoch = 0u;
static CGPoint g_stAfCurLastPos = {0.0, 0.0};

static dispatch_queue_t af__ps_cur_queue(void)
{
  static dispatch_once_t tOnce;
  static dispatch_queue_t oCurQ = nil;

  dispatch_once(&tOnce, ^{
    dispatch_queue_attr_t oAttr =
        dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0);
    oCurQ = dispatch_queue_create("com.afar.stream.cursor", oAttr);
  });
  return oCurQ;
}

bool_t af__ps_cur_showing_host(void)
{
  if (!atomic_load(&g_bAfNoCursorMode))
  {
    return DM_TRUE;
  }
  return atomic_load(&g_bAfHostCurVis) ? DM_TRUE : DM_FALSE;
}

static void af__ps_cur_poll_tick(dm_in uint64 u64Epoch)
{
  CGEventRef pEv = NULL;
  CGPoint stPos;
  uint64 u64NowNs = 0u;
  uint64 u64LastRem = 0u;

  if ((!atomic_load(&g_bAfCurStreamActive)) || (!atomic_load(&g_bAfNoCursorMode)) ||
      (atomic_load(&g_u64AfCurEpoch) != u64Epoch))
  {
    return;
  }
  pEv = CGEventCreate(NULL);
  if (NULL == pEv)
  {
    return;
  }
  stPos = CGEventGetLocation(pEv);
  CFRelease(pEv);
  if ((!atomic_load(&g_bAfCurStreamActive)) || (!atomic_load(&g_bAfNoCursorMode)) ||
      (atomic_load(&g_u64AfCurEpoch) != u64Epoch))
  {
    return;
  }
  if (g_u64AfCurPosEpoch != u64Epoch)
  {
    g_stAfCurLastPos = stPos;
    g_u64AfCurPosEpoch = u64Epoch;
    return;
  }
  if ((fabs(stPos.x - g_stAfCurLastPos.x) < 1.0) &&
      (fabs(stPos.y - g_stAfCurLastPos.y) < 1.0))
  {
    return;
  }
  g_stAfCurLastPos = stPos;
  u64NowNs = dm_hrtime();
  u64LastRem = atomic_load(&g_u64AfRemoteInNs);
  if ((u64NowNs >= u64LastRem) && ((u64NowNs - u64LastRem) > AF_PLAT_PHYS_MOUSE_GUARD_NS) &&
      (!atomic_exchange(&g_bAfHostCurVis, DM_TRUE)))
  {
    if (atomic_load(&g_u64AfRemoteInNs) != u64LastRem)
    {
      atomic_store(&g_bAfHostCurVis, DM_FALSE);
    }
    else if (atomic_load(&g_u64AfCurEpoch) == u64Epoch)
    {
      dispatch_async(af__ps_queue(), ^{
        if (g_stAfPs.bActive && (!g_stAfPs.bStopping) && g_stAfPs.stCfg.bNoCursor &&
            (atomic_load(&g_u64AfCurEpoch) == u64Epoch) && atomic_load(&g_bAfHostCurVis))
        {
          af__ps_apply_sc_cursor_on_q(DM_TRUE);
        }
      });
    }
  }
}

void af__ps_cur_init_on_q(dm_in bool_t bNoCursor)
{
  atomic_store(&g_u64AfRemoteInNs, 0u);
  atomic_store(&g_bAfCurStreamActive, DM_FALSE);
  atomic_store(&g_bAfNoCursorMode, bNoCursor ? DM_TRUE : DM_FALSE);
  atomic_store(&g_bAfHostCurVis, bNoCursor ? DM_FALSE : DM_TRUE);
}

void af__ps_cur_stop_on_q(void)
{
  atomic_store(&g_bAfCurStreamActive, DM_FALSE);
  atomic_fetch_add(&g_u64AfCurEpoch, 1u);
  if (nil != g_oAfCurTimer)
  {
    dispatch_source_cancel(g_oAfCurTimer);
    g_oAfCurTimer = nil;
  }
}

void af__ps_cur_arm_on_q(void)
{
  dispatch_queue_t oCurQ = nil;
  uint64 u64Epoch = 0u;

  af__ps_cur_stop_on_q();
  if (!g_stAfPs.stCfg.bNoCursor)
  {
    return;
  }
  oCurQ = af__ps_cur_queue();
  if (nil == oCurQ)
  {
    return;
  }
  g_oAfCurTimer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0u, 0u, oCurQ);
  if (nil == g_oAfCurTimer)
  {
    return;
  }
  u64Epoch = atomic_fetch_add(&g_u64AfCurEpoch, 1u) + 1u;
  atomic_store(&g_bAfCurStreamActive, DM_TRUE);
  dispatch_source_set_timer(g_oAfCurTimer,
                            dispatch_time(DISPATCH_TIME_NOW, AF_PLAT_CUR_POLL_NS),
                            AF_PLAT_CUR_POLL_NS, 10ULL * NSEC_PER_MSEC);
  dispatch_source_set_event_handler(g_oAfCurTimer, ^{
    af__ps_cur_poll_tick(u64Epoch);
  });
  dispatch_resume(g_oAfCurTimer);
}

void af_plat_stream_note_remote_input(void)
{
  atomic_store(&g_u64AfRemoteInNs, dm_hrtime());
  if (atomic_load(&g_bAfNoCursorMode) && atomic_exchange(&g_bAfHostCurVis, DM_FALSE))
  {
    dispatch_async(af__ps_queue(), ^{
      if (g_stAfPs.bActive && (!g_stAfPs.bStopping) && g_stAfPs.stCfg.bNoCursor &&
          (!atomic_load(&g_bAfHostCurVis)))
      {
        af__ps_apply_sc_cursor_on_q(DM_FALSE);
      }
    });
  }
}

bool_t af_plat_perm_screen_capture(void)
{
  return CGPreflightScreenCaptureAccess() ? DM_TRUE : DM_FALSE;
}

bool_t af_plat_hevc444_supported(void)
{
  static dispatch_once_t tOnce;
  static bool_t bSup = DM_FALSE;

  dispatch_once(&tOnce, ^{
    VTCompressionSessionRef pVt = NULL;
    OSStatus iSt = VTCompressionSessionCreate(kCFAllocatorDefault, 256, 256, kCMVideoCodecType_HEVC,
                                              NULL, NULL, NULL, NULL, NULL, &pVt);
    if ((noErr == iSt) && (NULL != pVt))
    {
      if ((noErr == VTSessionSetProperty(pVt, kVTCompressionPropertyKey_ProfileLevel,
                                         CFSTR("HEVC_Main444_AutoLevel"))) &&
          (noErr == VTCompressionSessionPrepareToEncodeFrames(pVt)))
      {
        bSup = DM_TRUE;
      }
      VTCompressionSessionInvalidate(pVt);
      CFRelease(pVt);
    }
  });
  return bSup;
}

static bool_t af__ps_is_keyframe(dm_in CMSampleBufferRef pSample)
{
  CFArrayRef pArr = CMSampleBufferGetSampleAttachmentsArray(pSample, false);
  CFDictionaryRef pDict = NULL;
  CFBooleanRef pNotSync = NULL;

  if ((NULL == pArr) || (0 == CFArrayGetCount(pArr)))
  {
    return DM_TRUE;
  }
  pDict = (CFDictionaryRef)CFArrayGetValueAtIndex(pArr, 0);
  if (NULL == pDict)
  {
    return DM_TRUE;
  }
  pNotSync = (CFBooleanRef)CFDictionaryGetValue(pDict, kCMSampleAttachmentKey_NotSync);
  return ((NULL == pNotSync) || (!CFBooleanGetValue(pNotSync))) ? DM_TRUE : DM_FALSE;
}

static dispatch_queue_t af__ps_emit_queue(void)
{
  static dispatch_once_t tOnce;
  static dispatch_queue_t g_oEmitQueue = nil;

  dispatch_once(&tOnce, ^{
    dispatch_queue_attr_t oAttr = dispatch_queue_attr_make_with_qos_class(
        DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
    g_oEmitQueue = dispatch_queue_create("com.afar.stream.emit", oAttr);
  });
  return g_oEmitQueue;
}

void af__ps_activity_begin(void)
{
  if (nil == g_oAfActivity)
  {
    g_oAfActivity = [[NSProcessInfo processInfo]
        beginActivityWithOptions:(NSActivityUserInitiated | NSActivityLatencyCritical)
                          reason:@"Afar low-latency screen streaming"];
  }
}

void af__ps_activity_end(void)
{
  if (nil != g_oAfActivity)
  {
    [[NSProcessInfo processInfo] endActivity:g_oAfActivity];
    g_oAfActivity = nil;
  }
}

static void af__ps_vt_note_drop(void)
{
  dm_diag_inc(&g_stAfPsDiag.u64FramesDrop);
  if (dm_diag_warn_allow(&g_u64AfVtLastDropLogNs, DM_DIAG_WARN_WIN_NS))
  {
    DM_LOG_WARN("VT encoder dropped frame (total=%llu)",
                (unsigned long long)dm_diag_load(&g_stAfPsDiag.u64FramesDrop));
  }
}

static void af__ps_vt_note_err(dm_in const char *pcStep, dm_in OSStatus iSt)
{
  dm_diag_inc(&g_stAfPsDiag.u64ErrCnt);
  if (dm_diag_warn_allow(&g_u64AfVtLastErrLogNs, DM_DIAG_WARN_WIN_NS))
  {
    DM_LOG_WARN("VT %s failed status=%d (total_err=%llu)", pcStep, (int)iSt,
                (unsigned long long)dm_diag_load(&g_stAfPsDiag.u64ErrCnt));
  }
}

static void af__ps_vt_note_enc_us(dm_in uint64 u64Us)
{
  uint64 u64Prev = atomic_load_explicit(&g_stAfPsDiag.u64EncUsMax, memory_order_relaxed);

  dm_diag_add(&g_stAfPsDiag.u64EncUsSum, u64Us);
  while ((u64Us > u64Prev) &&
         (!atomic_compare_exchange_weak_explicit(&g_stAfPsDiag.u64EncUsMax, &u64Prev, u64Us,
                                                 memory_order_relaxed, memory_order_relaxed)))
  {
  }
}

static void af__ps_diag_reset(dm_in uint16 u16W, dm_in uint16 u16H, dm_in bool_t b444,
                              dm_in uint32 u32InitBps)
{
  memset(&g_stAfPsDiag, 0, sizeof(g_stAfPsDiag));
  atomic_store_explicit(&g_stAfPsDiag.u32EncW, u16W, memory_order_relaxed);
  atomic_store_explicit(&g_stAfPsDiag.u32EncH, u16H, memory_order_relaxed);
  atomic_store_explicit(&g_stAfPsDiag.bChroma444, b444 ? DM_TRUE : DM_FALSE, memory_order_relaxed);
  atomic_store_explicit(&g_stAfPsDiag.bActive, DM_TRUE, memory_order_relaxed);
  dm_diag_store(&g_u64AfVtLastDropLogNs, 0ULL);
  dm_diag_store(&g_u64AfVtLastErrLogNs, 0ULL);
  DM_LOG_INFO("mac_vt ready %ux%u 444=%d bps=%u", (unsigned)u16W, (unsigned)u16H, (int)b444,
              (unsigned)u32InitBps);
}

void af__ps_diag_log_start(dm_in const af_plat_stream_cfg_st *pstCfg, dm_in bool_t bEff444,
                           dm_in int iErr)
{
  if (NULL == pstCfg) { return; }
  if (DM_SUCCESS == iErr)
  {
    DM_LOG_INFO("mac_stream started gen=%llu disp=%u %ux%u@%u 444=%d nocursor=%d",
                (unsigned long long)pstCfg->u64Gen, (unsigned)pstCfg->u32DispId,
                (unsigned)pstCfg->u16EncW, (unsigned)pstCfg->u16EncH, (unsigned)pstCfg->u16Fps,
                (int)bEff444, (int)pstCfg->bNoCursor);
    return;
  }
  dm_diag_inc(&g_stAfPsDiag.u64ErrCnt);
  DM_LOG_WARN("mac_stream start failed gen=%llu disp=%u rc=%d",
              (unsigned long long)pstCfg->u64Gen, (unsigned)pstCfg->u32DispId, iErr);
}

void af_plat_stream_diag_get(dm_out af_plat_stream_diag_st *pstOut)
{
  if (NULL == pstOut) { return; }
  memset(pstOut, 0, sizeof(*pstOut));
  pstOut->u64FramesCap = dm_diag_load(&g_stAfPsDiag.u64FramesCap);
  pstOut->u64FramesEnc = dm_diag_load(&g_stAfPsDiag.u64FramesEnc);
  pstOut->u64FramesDrop = dm_diag_load(&g_stAfPsDiag.u64FramesDrop);
  pstOut->u64IdrReq = dm_diag_load(&g_stAfPsDiag.u64IdrReq);
  pstOut->u64IdrOut = dm_diag_load(&g_stAfPsDiag.u64IdrOut);
  pstOut->u64IdleSharp = dm_diag_load(&g_stAfPsDiag.u64IdleSharp);
  pstOut->u64SwitchCnt = dm_diag_load(&g_stAfPsDiag.u64SwitchCnt);
  pstOut->u64ErrCnt = dm_diag_load(&g_stAfPsDiag.u64ErrCnt);
  pstOut->u32EncW = atomic_load_explicit(&g_stAfPsDiag.u32EncW, memory_order_relaxed);
  pstOut->u32EncH = atomic_load_explicit(&g_stAfPsDiag.u32EncH, memory_order_relaxed);
  pstOut->bActive = atomic_load_explicit(&g_stAfPsDiag.bActive, memory_order_relaxed);
  pstOut->bChroma444 = atomic_load_explicit(&g_stAfPsDiag.bChroma444, memory_order_relaxed);
}

static bool_t af__ps_emit_is_current(dm_in uint64 u64Gen, dm_in uint64 u64Rev)
{
  return ((AF_PLAT_REV_NONE != u64Rev) && (atomic_load(&g_u64PsGen) == u64Gen) &&
          (atomic_load(&g_u64PsRev) == u64Rev))
             ? DM_TRUE
             : DM_FALSE;
}

static bool_t af__ps_cache_same(dm_in const af__ps_emit_ctx_st *pstCtx,
                                dm_in const uint8 *const apu8Ps[3], dm_in const size_t auLen[3])
{
  if ((!g_stAfVtPsCache.bValid) || (g_stAfVtPsCache.u64CachedGen != pstCtx->u64Gen) ||
      (g_stAfVtPsCache.u64CachedRev != pstCtx->u64Rev) ||
      (g_stAfVtPsCache.u16EncW != pstCtx->u16EncW) ||
      (g_stAfVtPsCache.u16EncH != pstCtx->u16EncH))
  {
    return DM_FALSE;
  }
  for (size_t i = 0u; i < 3u; i++)
  {
    if ((auLen[i] > AF_VT_PS_CACHE_MAX) || (g_stAfVtPsCache.au16Len[i] != (uint16)auLen[i]) ||
        (0 != memcmp(g_stAfVtPsCache.aau8Ps[i], apu8Ps[i], auLen[i])))
    {
      return DM_FALSE;
    }
  }
  return DM_TRUE;
}

static void af__ps_cache_store(dm_in const af__ps_emit_ctx_st *pstCtx,
                               dm_in const uint8 *const apu8Ps[3], dm_in const size_t auLen[3])
{
  g_stAfVtPsCache.bValid = DM_FALSE;
  if ((auLen[0] > AF_VT_PS_CACHE_MAX) || (auLen[1] > AF_VT_PS_CACHE_MAX) ||
      (auLen[2] > AF_VT_PS_CACHE_MAX))
  {
    return;
  }
  g_stAfVtPsCache.u64CachedGen = pstCtx->u64Gen;
  g_stAfVtPsCache.u64CachedRev = pstCtx->u64Rev;
  g_stAfVtPsCache.u16EncW = pstCtx->u16EncW;
  g_stAfVtPsCache.u16EncH = pstCtx->u16EncH;
  for (size_t i = 0u; i < 3u; i++)
  {
    g_stAfVtPsCache.au16Len[i] = (uint16)auLen[i];
    memcpy(g_stAfVtPsCache.aau8Ps[i], apu8Ps[i], auLen[i]);
  }
  g_stAfVtPsCache.bValid = DM_TRUE;
}

static bool_t af__ps_emit_config(dm_in const af__ps_emit_ctx_st *pstCtx,
                                 dm_in CMSampleBufferRef pSample, dm_in uint64 u64CapUs)
{
  CMVideoFormatDescriptionRef pFmt = CMSampleBufferGetFormatDescription(pSample);
  const uint8 *apu8Ps[3] = {NULL, NULL, NULL};
  size_t auLen[3] = {0u, 0u, 0u};
  size_t uNeed = 0u;
  size_t uOut = 0u;
  uint8 *pu8Buf = NULL;

  if (NULL == pFmt)
  {
    return DM_FALSE;
  }
  for (size_t i = 0u; i < 3u; i++)
  {
    if ((noErr != CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(pFmt, i, &apu8Ps[i], &auLen[i],
                                                                     NULL, NULL)) ||
        (NULL == apu8Ps[i]) || (0u == auLen[i]) || (auLen[i] > 65535u))
    {
      return DM_FALSE;
    }
  }
  if ((!pstCtx->bForceKey) && af__ps_cache_same(pstCtx, apu8Ps, auLen))
  {
    return DM_TRUE;
  }
  uNeed = 10u + auLen[0] + auLen[1] + auLen[2];
  pu8Buf = (uint8 *)dm_malloc_tag(uNeed, AF_TAG_STREAM_FRAME);
  if (NULL == pu8Buf)
  {
    return DM_FALSE;
  }
  af_dp_vid_config_t stCfg = {pstCtx->u16EncW, pstCtx->u16EncH, apu8Ps[0], (uint16)auLen[0],
                              apu8Ps[1], (uint16)auLen[1], apu8Ps[2], (uint16)auLen[2]};
  if (AF_DP_OK != af_dp_vid_config_encode(&stCfg, pu8Buf, uNeed, &uOut))
  {
    dm_free_tag(pu8Buf);
    return DM_FALSE;
  }
  af_plat_vid_frame_st stF = {pstCtx->u64Gen,
                              AF_VFLAG_CONFIG | (pstCtx->bEff444 ? AF_VFLAG_CHROMA_444 : 0u),
                              u64CapUs, pu8Buf, (uint32)uOut};
  pstCtx->pfOnFrame(&stF, pstCtx->pvUser);
  af__ps_cache_store(pstCtx, apu8Ps, auLen);
  return DM_TRUE;
}

static void af__ps_emit_sample(dm_in const af__ps_emit_ctx_st *pstCtx,
                               dm_in CMSampleBufferRef pSample)
{
  CMBlockBufferRef pBlock = NULL;
  size_t uLen = 0u;
  uint8 *pu8Data = NULL;
  uint64 u64CapUs = pstCtx->u64CapUs;
  bool_t bKey = DM_FALSE;

  if ((!CMSampleBufferDataIsReady(pSample)) || (NULL == pstCtx->pfOnFrame) ||
      (NULL == (pBlock = CMSampleBufferGetDataBuffer(pSample))))
  {
    return;
  }
  uLen = CMBlockBufferGetDataLength(pBlock);
  if ((0u == uLen) || (uLen > AF_DP_VID_PAYLOAD_MAX))
  {
    return;
  }
  if (0u == u64CapUs)
  {
    u64CapUs = dm_hrtime() / 1000ULL;
  }
  bKey = af__ps_is_keyframe(pSample);
  if (bKey && !af__ps_emit_config(pstCtx, pSample, u64CapUs))
  {
    return;
  }
  pu8Data = (uint8 *)dm_malloc_tag(uLen, AF_TAG_STREAM_FRAME);
  if (NULL == pu8Data)
  {
    return;
  }
  if (noErr != CMBlockBufferCopyDataBytes(pBlock, 0u, uLen, pu8Data))
  {
    dm_free_tag(pu8Data);
    return;
  }
  uint32 u32CurFlags = AF_VFLAG_CURSOR_VALID | (af__ps_cur_showing_host() ? 0u : AF_VFLAG_NO_CURSOR);
  af_plat_vid_frame_st stF = {pstCtx->u64Gen,
                              (bKey ? AF_VFLAG_KEYFRAME : 0u) | pstCtx->u32ExtraFlags |
                                  u32CurFlags | (pstCtx->bEff444 ? AF_VFLAG_CHROMA_444 : 0u),
                              u64CapUs, pu8Data, (uint32)uLen};
  pstCtx->pfOnFrame(&stF, pstCtx->pvUser);
  if (bKey) { dm_diag_inc(&g_stAfPsDiag.u64IdrOut); }
  if (bKey && (atomic_load(&g_u64PsFirstKeyRev) != pstCtx->u64Rev) &&
      af__ps_emit_is_current(pstCtx->u64Gen, pstCtx->u64Rev))
  {
    atomic_store(&g_u64PsFirstKeyRev, pstCtx->u64Rev);
    if (NULL != pstCtx->pfOnSource)
    {
      pstCtx->pfOnSource(pstCtx->u64Gen, pstCtx->u64Rev, DM_SUCCESS, &pstCtx->stView,
                         pstCtx->pvUser);
    }
  }
}

static uint32 af__ps_vt_calc_peak(dm_in uint32 u32AvgBps)
{
  uint64 u64Peak = ((uint64)u32AvgBps * 3ULL) / 16ULL;
  uint64 u64AbsCap = (uint64)AF_VT_ABS_MAX_BITRATE / 8ULL;

  return (u64Peak > u64AbsCap) ? (uint32)u64AbsCap : (uint32)u64Peak;
}

void af__ps_vt_apply_bitrate(dm_in VTCompressionSessionRef pVt, dm_in uint32 u32AvgBps,
                             dm_in uint32 u32PeakBytes)
{
  uint32 u32Bps = (u32AvgBps < AF_VT_MIN_BITRATE)
                      ? AF_VT_MIN_BITRATE
                      : ((u32AvgBps > AF_VT_ABS_MAX_BITRATE) ? AF_VT_ABS_MAX_BITRATE : u32AvgBps);
  uint32 u32CalcPeak = af__ps_vt_calc_peak(u32Bps);
  uint32 u32Peak = ((0u != u32PeakBytes) && (u32PeakBytes < u32CalcPeak))
                       ? u32PeakBytes
                       : u32CalcPeak;

  if (NULL == pVt)
  {
    return;
  }
  @autoreleasepool
  {
    NSArray *oLimits = @[ @(u32Peak), @(1) ];
    (void)VTSessionSetProperty(pVt, kVTCompressionPropertyKey_AverageBitRate,
                               (__bridge CFNumberRef) @(u32Bps));
    (void)VTSessionSetProperty(pVt, kVTCompressionPropertyKey_DataRateLimits,
                               (__bridge CFArrayRef)oLimits);
  }
}

int af__ps_vt_create(dm_in const af_plat_stream_cfg_st *pstCfg, dm_out bool_t *pbEff444)
{
  VTCompressionSessionRef pVt = NULL;
  int32 i32Fps = (0u != pstCfg->u16Fps) ? (int32)pstCfg->u16Fps : 60;
  bool_t bEff444 = DM_FALSE;
  /* Low-latency rate control bounds HW encode delay (measured 8-14ms vs random ~50ms without). */
  NSDictionary *oSpec =
      @{(__bridge NSString *)kVTVideoEncoderSpecification_EnableLowLatencyRateControl : @YES};

  if (((noErr != VTCompressionSessionCreate(kCFAllocatorDefault, (int32)pstCfg->u16EncW,
                                            (int32)pstCfg->u16EncH, kCMVideoCodecType_HEVC,
                                            (__bridge CFDictionaryRef)oSpec, NULL, NULL,
                                            NULL, NULL, &pVt)) ||
       (NULL == pVt)) &&
      ((noErr != VTCompressionSessionCreate(kCFAllocatorDefault, (int32)pstCfg->u16EncW,
                                            (int32)pstCfg->u16EncH, kCMVideoCodecType_HEVC, NULL,
                                            NULL, NULL, NULL, NULL, &pVt)) ||
       (NULL == pVt)))
  {
    dm_diag_inc(&g_stAfPsDiag.u64ErrCnt);
    DM_LOG_WARN("mac_vt create failed %ux%u", (unsigned)pstCfg->u16EncW, (unsigned)pstCfg->u16EncH);
    return DM_FAILD;
  }
  (void)VTSessionSetProperty(pVt, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
  (void)VTSessionSetProperty(pVt, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
  (void)VTSessionSetProperty(pVt, kVTCompressionPropertyKey_ColorPrimaries,
                             kCVImageBufferColorPrimaries_ITU_R_709_2);
  (void)VTSessionSetProperty(pVt, kVTCompressionPropertyKey_TransferFunction,
                             kCVImageBufferTransferFunction_sRGB);
  (void)VTSessionSetProperty(pVt, kVTCompressionPropertyKey_YCbCrMatrix,
                             kCVImageBufferYCbCrMatrix_ITU_R_709_2);
  @autoreleasepool
  {
    (void)VTSessionSetProperty(pVt, kVTCompressionPropertyKey_MaxFrameDelayCount,
                               (__bridge CFNumberRef) @(0));
    (void)VTSessionSetProperty(pVt, kVTCompressionPropertyKey_ExpectedFrameRate,
                               (__bridge CFNumberRef) @(i32Fps));
    (void)VTSessionSetProperty(pVt, kVTCompressionPropertyKey_MaxKeyFrameInterval,
                               (__bridge CFNumberRef) @(i32Fps * 30));
    /* Static MaxAllowedFrameQP only: runtime mutation poisons Apple Silicon 4:4:4 LLRC into 30fps drops. */
    (void)VTSessionSetProperty(pVt, CFSTR("MaxAllowedFrameQP"),
                               (__bridge CFNumberRef) @(AF_VT_NORM_MAX_QP));
  }
  if (pstCfg->bChroma444 &&
      (noErr == VTSessionSetProperty(pVt, kVTCompressionPropertyKey_ProfileLevel,
                                     CFSTR("HEVC_Main444_AutoLevel"))))
  {
    bEff444 = DM_TRUE;
  }
  else
  {
    (void)VTSessionSetProperty(pVt, kVTCompressionPropertyKey_ProfileLevel,
                               kVTProfileLevel_HEVC_Main_AutoLevel);
  }
  af__ps_vt_apply_bitrate(pVt, AF_DEFAULT_BITRATE_BPS, 0u);
  if (noErr != VTCompressionSessionPrepareToEncodeFrames(pVt))
  {
    dm_diag_inc(&g_stAfPsDiag.u64ErrCnt);
    DM_LOG_WARN("mac_vt prepare failed %ux%u", (unsigned)pstCfg->u16EncW, (unsigned)pstCfg->u16EncH);
    VTCompressionSessionInvalidate(pVt);
    CFRelease(pVt);
    return DM_FAILD;
  }
  g_stAfPs.pVt = pVt;
  g_stAfPs.bEff444 = bEff444;
  g_stAfPs.u64LastPtsUs = 0u;
  af__ps_diag_reset(pstCfg->u16EncW, pstCfg->u16EncH, bEff444, AF_DEFAULT_BITRATE_BPS);
  *pbEff444 = bEff444;
  return DM_SUCCESS;
}

void af__ps_vt_encode_buf(dm_in CVPixelBufferRef pBuf, dm_in bool_t bForceKey,
                          dm_in uint32 u32ExtraFlags, dm_in uint64 u64CapUs)
{
  int32 i32Fps = (0u != g_stAfPs.stCfg.u16Fps) ? (int32)g_stAfPs.stCfg.u16Fps : 60;
  uint64 u64NowUs = (0u != u64CapUs) ? u64CapUs : (dm_hrtime() / 1000ULL);
  uint64 u64PtsUs = 0u;
  uint64 u64SubmitNs = 0u;
  CMTime stPts;
  CMTime stDur = CMTimeMake(1, i32Fps);
  CFDictionaryRef pProps = NULL;
  bool_t bSendKey = bForceKey ? DM_TRUE : DM_FALSE;
  af__ps_emit_ctx_st stCtx;

  if ((NULL == pBuf) || (NULL == g_stAfPs.pVt))
  {
    return;
  }
  u64PtsUs = (u64NowUs > g_stAfPs.u64LastPtsUs) ? u64NowUs : (g_stAfPs.u64LastPtsUs + 1ULL);
  g_stAfPs.u64LastPtsUs = u64PtsUs;
  stPts = CMTimeMake((int64_t)u64PtsUs, 1000000);
  stCtx = (af__ps_emit_ctx_st){.u64Gen = g_stAfPs.stCfg.u64Gen,
                               .u64Rev = g_stAfPs.stCfg.u64Revision,
                               .u16EncW = g_stAfPs.stCfg.u16EncW,
                               .u16EncH = g_stAfPs.stCfg.u16EncH,
                               .bEff444 = g_stAfPs.bEff444,
                               .bForceKey = bSendKey,
                               .u32ExtraFlags = u32ExtraFlags & ~AF_PS_VT_FLAG_KEEP_SHARP,
                               .u64CapUs = u64NowUs,
                               .pfOnFrame = g_stAfPs.stCfg.pfOnFrame,
                               .pfOnSource = g_stAfPs.stCfg.pfOnSource,
                               .stView = g_stAfPs.stView,
                               .pvUser = g_stAfPs.stCfg.pvUser};
  dm_diag_inc(&g_stAfPsDiag.u64FramesEnc);
  if (bSendKey) { dm_diag_inc(&g_stAfPsDiag.u64IdrReq); }
  if (0u != (u32ExtraFlags & AF_VFLAG_IDLE_SHARP)) { dm_diag_inc(&g_stAfPsDiag.u64IdleSharp); }
  if (0u != (u32ExtraFlags & AF_PS_VT_FLAG_KEEP_SHARP)) { dm_diag_inc(&g_stAfPsDiag.u64KeepSharp); }
  u64SubmitNs = dm_hrtime();
  @autoreleasepool
  {
    NSDictionary *oProps =
        bSendKey
            ? @{(__bridge NSString *)kVTEncodeFrameOptionKey_ForceKeyFrame : @YES}
            : nil;
    pProps = (__bridge CFDictionaryRef)oProps;
    OSStatus rc = VTCompressionSessionEncodeFrameWithOutputHandler(
        g_stAfPs.pVt, pBuf, stPts, stDur, pProps, NULL,
        ^(OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sample) {
          if (status != noErr) { af__ps_vt_note_err("output", status); af__ps_on_sc_error(stCtx.u64Gen, stCtx.u64Rev, (int)status); return; }
          if (flags & kVTEncodeInfo_FrameDropped) { af__ps_vt_note_drop(); return; }
          uint64 u64EndNs = dm_hrtime();
          af__ps_vt_note_enc_us((u64EndNs >= u64SubmitNs) ? ((u64EndNs - u64SubmitNs) / 1000ULL) : 0ULL);
          if (!sample) { return; }
          CFRetain(sample);
          dispatch_async(af__ps_emit_queue(), ^{
            if (af__ps_emit_is_current(stCtx.u64Gen, stCtx.u64Rev))
            {
              af__ps_emit_sample(&stCtx, sample);
            }
            CFRelease(sample);
          });
        });
    if (rc != noErr) { af__ps_vt_note_err("submit", rc); af__ps_on_sc_error(stCtx.u64Gen, stCtx.u64Rev, (int)rc); }
  }
}

void af__ps_vt_teardown_locked(void)
{
  bool_t bWasActive = atomic_exchange_explicit(&g_stAfPsDiag.bActive, DM_FALSE, memory_order_relaxed);
  atomic_store(&g_u64PsRev, AF_PLAT_REV_NONE);
  atomic_store(&g_u64PsFirstKeyRev, AF_PLAT_REV_NONE);
  if (NULL != g_stAfPs.pVt)
  {
    (void)VTCompressionSessionCompleteFrames(g_stAfPs.pVt, kCMTimeInvalid);
    VTCompressionSessionInvalidate(g_stAfPs.pVt);
    CFRelease(g_stAfPs.pVt);
    g_stAfPs.pVt = NULL;
  }
  dispatch_sync(af__ps_emit_queue(), ^{
    memset(&g_stAfVtPsCache, 0, sizeof(g_stAfVtPsCache));
  });
  if (bWasActive)
  {
    af_plat_stream_diag_st stS;
    uint64 u64KSharp = dm_diag_load(&g_stAfPsDiag.u64KeepSharp);
    uint64 u64EncSum = dm_diag_load(&g_stAfPsDiag.u64EncUsSum);
    uint64 u64EncMax = atomic_load_explicit(&g_stAfPsDiag.u64EncUsMax, memory_order_relaxed);
    af_plat_stream_diag_get(&stS);
    uint64 u64EncAvg = u64EncSum / ((stS.u64FramesEnc > 0u) ? stS.u64FramesEnc : 1u);
    DM_LOG_INFO("mac_stream stop summary: cap=%llu enc=%llu drop=%llu idr=%llu/%llu sharp=%llu "
                "sw=%llu err=%llu %ux%u 444=%d ksharp=%llu enc_avg_us=%llu enc_max_us=%llu",
                (unsigned long long)stS.u64FramesCap, (unsigned long long)stS.u64FramesEnc,
                (unsigned long long)stS.u64FramesDrop, (unsigned long long)stS.u64IdrReq,
                (unsigned long long)stS.u64IdrOut, (unsigned long long)stS.u64IdleSharp,
                (unsigned long long)stS.u64SwitchCnt, (unsigned long long)stS.u64ErrCnt,
                (unsigned)stS.u32EncW, (unsigned)stS.u32EncH, (int)stS.bChroma444,
                (unsigned long long)u64KSharp, (unsigned long long)u64EncAvg,
                (unsigned long long)u64EncMax);
  }
  if (NULL != g_stAfPs.pLastBuf)
  {
    CVPixelBufferRelease(g_stAfPs.pLastBuf);
    g_stAfPs.pLastBuf = NULL;
  }
  af__ps_activity_end();
  af__ps_cur_stop_on_q();
  atomic_store(&g_bAfNoCursorMode, DM_FALSE);
  atomic_store(&g_bAfHostCurVis, DM_TRUE);
  g_stAfPs.u64LastPtsUs = 0u;
  g_stAfPs.bActive = DM_FALSE;
  g_stAfPs.bStopping = DM_FALSE;
}
