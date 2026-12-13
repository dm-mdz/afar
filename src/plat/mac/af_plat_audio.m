/**
 ******************************************************************************
 * @file    af_plat_audio.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   macOS ScreenCaptureKit 系统音频采集、PCM 归一化与 960 样本分帧（AF-016）。
 ******************************************************************************
 */

#define DM_LOG_MOD "plat_audio"

#include <dm.h>
#include <dm/log.h>
#include <dm/mem.h>
#include "af_modules.h"
#include "plat/af_plat.h"
#include "plat/mac/af_plat_stream_int.h"
#include "plat/af_objc_undef.h"

#import <AudioToolbox/AudioToolbox.h>
#import <CoreMedia/CoreMedia.h>
#import <Foundation/Foundation.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <stdatomic.h>
#include <stddef.h>
#include <string.h>

#define AF_PA_RATE        48000u
#define AF_PA_CHANNELS    2u
#define AF_PA_FRAME_SMPS  960u
#define AF_PA_FRAME_TOTAL (AF_PA_FRAME_SMPS * AF_PA_CHANNELS)
#define AF_PA_MAX_ABUFS   8u
#define AF_PA_MAX_ABL_SZ     4096u
#define AF_PA_SILENT_PEAK    8u
#define AF_PA_FRAME_US       20000ULL
#define AF_PA_CLOCK_DRIFT_US 60000ULL

typedef union af__pa_abl_buf
{
  AudioBufferList stHead;
  uint8 au8Raw[offsetof(AudioBufferList, mBuffers) + (sizeof(AudioBuffer) * AF_PA_MAX_ABUFS)];
} af__pa_abl_buf_ut;

typedef struct af__plat_audio_ctx
{
  af_plat_aud_cfg_st stCfg;
  af_plat_aud_ev_cb pfWatchEv;
  void *pvWatchUser;
  bool_t bRunning;
  bool_t bDiscontNext;
  bool_t bHasClock;
  uint64 u64FrameClockUs;
  uint32 u32CbCnt;
  uint32 u32Emitted;
  uint32 u32AblErrs;
  uint64 u64LastCbUs;
  uint64 u64MaxGapUs;
  _Atomic bool_t bFirstSampleLogged;
  _Atomic bool_t bIdleCbLogged;
  _Atomic bool_t bErrLogged;
  _Atomic bool_t bFirstNonSilentLogged;
  uint32 u32AccumFrames;
  int16 ai16Accum[AF_PA_FRAME_TOTAL];
} af__plat_audio_ctx_st;

@interface AFPlatAudioDel : NSObject <SCStreamOutput>
@end

static af__plat_audio_ctx_st g_stAfPa;
static _Atomic bool_t g_bAfPaEnabled = DM_FALSE;
static dispatch_queue_t g_oAudQueue = nil;
static AFPlatAudioDel *g_oAudDel = nil;

static void af__pa_on_sample(dm_in CMSampleBufferRef pSample);

@implementation AFPlatAudioDel
- (void)stream:(SCStream *)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
                   ofType:(SCStreamOutputType)type
{
  (void)stream;
  if (@available(macOS 13.0, *))
  {
    if ((SCStreamOutputTypeAudio == type) && (NULL != sampleBuffer))
    {
      af__pa_on_sample(sampleBuffer);
    }
  }
}
@end

/* ============================ 独立音频串行队列与桥接 ============================ */

static void af__pa_init_gcd(void)
{
  static dispatch_once_t tOnce;

  dispatch_once(&tOnce, ^{
    dispatch_queue_attr_t oAttr = dispatch_queue_attr_make_with_qos_class(
        DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
    g_oAudQueue = dispatch_queue_create("com.afar.audio.capture", oAttr);
    g_oAudDel = [[AFPlatAudioDel alloc] init];
  });
}

id af__pa_stream_output(void)
{
  af__pa_init_gcd();
  return g_oAudDel;
}

dispatch_queue_t af__pa_audio_queue(void)
{
  af__pa_init_gcd();
  return g_oAudQueue;
}

void af__pa_on_stream_rebuilt(void)
{
  af__pa_init_gcd();
  dispatch_async(g_oAudQueue, ^{
    g_stAfPa.u32AccumFrames = 0u;
    if (g_stAfPa.bRunning)
    {
      g_stAfPa.bDiscontNext = DM_TRUE;
      g_stAfPa.bHasClock = DM_FALSE;
      if (NULL != g_stAfPa.stCfg.pfOnEv)
      {
        g_stAfPa.stCfg.pfOnEv(AF_PLAT_AUD_EV_DISCONTINUITY, g_stAfPa.stCfg.pvUser);
      }
    }
  });
}

/* ============================ PCM 转换与 960 样本分帧 ============================ */

static int16 af__pa_f32_to_s16(dm_in float fVal)
{
  float fScaled = 0.0f;

  if (fVal >= 1.0f)
  {
    return 32767;
  }
  if (fVal <= -1.0f)
  {
    return -32768;
  }
  if (fVal != fVal)
  {
    return 0;
  }
  fScaled = fVal * 32767.0f;
  return (int16)((fScaled >= 0.0f) ? (fScaled + 0.5f) : (fScaled - 0.5f));
}

static uint32 af__pa_peak_s16(dm_in const int16 *pi16Pcm, dm_in uint32 u32Samples)
{
  uint32 u32Peak = 0u;

  for (uint32 i = 0u; i < u32Samples; i++)
  {
    int32 i32V = (int32)pi16Pcm[i];
    uint32 u32Abs = (i32V < 0) ? (uint32)(-i32V) : (uint32)i32V;
    if (u32Abs > u32Peak)
    {
      u32Peak = u32Abs;
    }
  }
  return u32Peak;
}

static void af__pa_emit_accum(dm_in uint64 u64NowUs, dm_in uint32 u32RemainFrames,
                              dm_in uint32 u32Rate)
{
  uint64 u64PendingFrames = (uint64)AF_PA_FRAME_SMPS + (uint64)u32RemainFrames;
  uint64 u64PendingUs = (u64PendingFrames * 1000000ULL) / (uint64)u32Rate;
  uint64 u64CapUs = (u64NowUs > u64PendingUs) ? (u64NowUs - u64PendingUs) : 0ULL;
  uint32 u32Peak = af__pa_peak_s16(g_stAfPa.ai16Accum, AF_PA_FRAME_TOTAL);
  af_plat_aud_frame_st stFrame;

  if ((!g_stAfPa.bHasClock) || g_stAfPa.bDiscontNext)
  {
    g_stAfPa.u64FrameClockUs = u64CapUs;
    g_stAfPa.bHasClock = DM_TRUE;
  }
  else
  {
    uint64 u64PredUs = g_stAfPa.u64FrameClockUs + AF_PA_FRAME_US;
    uint64 u64DriftUs = (u64CapUs >= u64PredUs) ? (u64CapUs - u64PredUs) : (u64PredUs - u64CapUs);
    g_stAfPa.u64FrameClockUs = (u64DriftUs > AF_PA_CLOCK_DRIFT_US) ? u64CapUs : u64PredUs;
  }
  stFrame.pi16Pcm = g_stAfPa.ai16Accum;
  stFrame.u32Frames = AF_PA_FRAME_SMPS;
  stFrame.u64CaptureUs = g_stAfPa.u64FrameClockUs;
  stFrame.bSilent = (u32Peak < AF_PA_SILENT_PEAK) ? DM_TRUE : DM_FALSE;
  stFrame.bDiscontinuity = g_stAfPa.bDiscontNext;
  g_stAfPa.bDiscontNext = DM_FALSE;
  g_stAfPa.u32AccumFrames = 0u;
  g_stAfPa.u32Emitted++;
  if ((!stFrame.bSilent) &&
      (!atomic_exchange_explicit(&g_stAfPa.bFirstNonSilentLogged, DM_TRUE, memory_order_acq_rel)))
  {
    DM_LOG_INFO("mac SCStream audio first non-silent frame peak=%u", (unsigned)u32Peak);
  }
  if (NULL != g_stAfPa.stCfg.pfOnPcm)
  {
    g_stAfPa.stCfg.pfOnPcm(&stFrame, g_stAfPa.stCfg.pvUser);
  }
}

static void af__pa_push_pair(dm_in int16 i16L, dm_in int16 i16R, dm_in uint64 u64NowUs,
                             dm_in uint32 u32RemainFrames, dm_in uint32 u32Rate)
{
  uint32 u32Idx = g_stAfPa.u32AccumFrames * AF_PA_CHANNELS;

  g_stAfPa.ai16Accum[u32Idx] = i16L;
  g_stAfPa.ai16Accum[u32Idx + 1u] = i16R;
  g_stAfPa.u32AccumFrames++;
  if (AF_PA_FRAME_SMPS == g_stAfPa.u32AccumFrames)
  {
    af__pa_emit_accum(u64NowUs, u32RemainFrames, u32Rate);
  }
}

static void af__pa_feed_f32_planar(dm_in const AudioBufferList *pstAbl, dm_in uint32 u32Frames,
                                   dm_in uint64 u64NowUs, dm_in uint32 u32Rate)
{
  const float *pfL = NULL;
  const float *pfR = NULL;
  uint32 u32MaxL = 0u;
  uint32 u32Avail = 0u;

  if ((NULL == pstAbl->mBuffers[0].mData) || (0u == pstAbl->mBuffers[0].mDataByteSize))
  {
    return;
  }
  pfL = (const float *)pstAbl->mBuffers[0].mData;
  pfR = pfL;
  u32MaxL = pstAbl->mBuffers[0].mDataByteSize / (uint32)sizeof(float);
  u32Avail = (u32Frames < u32MaxL) ? u32Frames : u32MaxL;
  if ((pstAbl->mNumberBuffers >= 2u) && (NULL != pstAbl->mBuffers[1].mData))
  {
    uint32 u32MaxR = pstAbl->mBuffers[1].mDataByteSize / (uint32)sizeof(float);
    if (u32MaxR < u32Avail)
    {
      u32Avail = u32MaxR;
    }
    pfR = (const float *)pstAbl->mBuffers[1].mData;
  }
  for (uint32 i = 0u; i < u32Avail; i++)
  {
    af__pa_push_pair(af__pa_f32_to_s16(pfL[i]), af__pa_f32_to_s16(pfR[i]), u64NowUs,
                     (u32Avail - 1u) - i, u32Rate);
  }
}

static void af__pa_feed_f32_interleaved(dm_in const AudioBufferList *pstAbl, dm_in uint32 u32Frames,
                                        dm_in uint32 u32Ch, dm_in uint64 u64NowUs,
                                        dm_in uint32 u32Rate)
{
  const float *pfSrc = NULL;
  uint32 u32MaxF = 0u;
  uint32 u32Avail = 0u;

  if ((NULL == pstAbl->mBuffers[0].mData) || (0u == u32Ch))
  {
    return;
  }
  pfSrc = (const float *)pstAbl->mBuffers[0].mData;
  u32MaxF = pstAbl->mBuffers[0].mDataByteSize / (u32Ch * (uint32)sizeof(float));
  u32Avail = (u32Frames < u32MaxF) ? u32Frames : u32MaxF;
  for (uint32 i = 0u; i < u32Avail; i++)
  {
    uint32 u32Off = i * u32Ch;
    int16 i16L = af__pa_f32_to_s16(pfSrc[u32Off]);
    int16 i16R = (u32Ch >= 2u) ? af__pa_f32_to_s16(pfSrc[u32Off + 1u]) : i16L;
    af__pa_push_pair(i16L, i16R, u64NowUs, (u32Avail - 1u) - i, u32Rate);
  }
}

static void af__pa_feed_s16_planar(dm_in const AudioBufferList *pstAbl, dm_in uint32 u32Frames,
                                   dm_in uint64 u64NowUs, dm_in uint32 u32Rate)
{
  const int16 *pi16L = NULL;
  const int16 *pi16R = NULL;
  uint32 u32MaxL = 0u;
  uint32 u32Avail = 0u;

  if ((NULL == pstAbl->mBuffers[0].mData) || (0u == pstAbl->mBuffers[0].mDataByteSize))
  {
    return;
  }
  pi16L = (const int16 *)pstAbl->mBuffers[0].mData;
  pi16R = pi16L;
  u32MaxL = pstAbl->mBuffers[0].mDataByteSize / (uint32)sizeof(int16);
  u32Avail = (u32Frames < u32MaxL) ? u32Frames : u32MaxL;
  if ((pstAbl->mNumberBuffers >= 2u) && (NULL != pstAbl->mBuffers[1].mData))
  {
    uint32 u32MaxR = pstAbl->mBuffers[1].mDataByteSize / (uint32)sizeof(int16);
    if (u32MaxR < u32Avail)
    {
      u32Avail = u32MaxR;
    }
    pi16R = (const int16 *)pstAbl->mBuffers[1].mData;
  }
  for (uint32 i = 0u; i < u32Avail; i++)
  {
    af__pa_push_pair(pi16L[i], pi16R[i], u64NowUs, (u32Avail - 1u) - i, u32Rate);
  }
}

static void af__pa_feed_s16_interleaved(dm_in const AudioBufferList *pstAbl, dm_in uint32 u32Frames,
                                        dm_in uint32 u32Ch, dm_in uint64 u64NowUs,
                                        dm_in uint32 u32Rate)
{
  const int16 *pi16Src = NULL;
  uint32 u32MaxF = 0u;
  uint32 u32Avail = 0u;

  if ((NULL == pstAbl->mBuffers[0].mData) || (0u == u32Ch))
  {
    return;
  }
  pi16Src = (const int16 *)pstAbl->mBuffers[0].mData;
  u32MaxF = pstAbl->mBuffers[0].mDataByteSize / (u32Ch * (uint32)sizeof(int16));
  u32Avail = (u32Frames < u32MaxF) ? u32Frames : u32MaxF;
  for (uint32 i = 0u; i < u32Avail; i++)
  {
    uint32 u32Off = i * u32Ch;
    int16 i16L = pi16Src[u32Off];
    int16 i16R = (u32Ch >= 2u) ? pi16Src[u32Off + 1u] : i16L;
    af__pa_push_pair(i16L, i16R, u64NowUs, (u32Avail - 1u) - i, u32Rate);
  }
}

static void af__pa_feed_s32_planar(dm_in const AudioBufferList *pstAbl, dm_in uint32 u32Frames,
                                   dm_in uint64 u64NowUs, dm_in uint32 u32Rate)
{
  const int32 *pi32L = NULL;
  const int32 *pi32R = NULL;
  uint32 u32MaxL = 0u;
  uint32 u32Avail = 0u;

  if ((NULL == pstAbl->mBuffers[0].mData) || (0u == pstAbl->mBuffers[0].mDataByteSize))
  {
    return;
  }
  pi32L = (const int32 *)pstAbl->mBuffers[0].mData;
  pi32R = pi32L;
  u32MaxL = pstAbl->mBuffers[0].mDataByteSize / (uint32)sizeof(int32);
  u32Avail = (u32Frames < u32MaxL) ? u32Frames : u32MaxL;
  if ((pstAbl->mNumberBuffers >= 2u) && (NULL != pstAbl->mBuffers[1].mData))
  {
    uint32 u32MaxR = pstAbl->mBuffers[1].mDataByteSize / (uint32)sizeof(int32);
    if (u32MaxR < u32Avail) { u32Avail = u32MaxR; }
    pi32R = (const int32 *)pstAbl->mBuffers[1].mData;
  }
  for (uint32 i = 0u; i < u32Avail; i++)
  {
    af__pa_push_pair((int16)(pi32L[i] >> 16), (int16)(pi32R[i] >> 16), u64NowUs,
                     (u32Avail - 1u) - i, u32Rate);
  }
}

static void af__pa_feed_s32_interleaved(dm_in const AudioBufferList *pstAbl, dm_in uint32 u32Frames,
                                        dm_in uint32 u32Ch, dm_in uint64 u64NowUs,
                                        dm_in uint32 u32Rate)
{
  const int32 *pi32Src = NULL;
  uint32 u32MaxF = 0u;
  uint32 u32Avail = 0u;

  if ((NULL == pstAbl->mBuffers[0].mData) || (0u == u32Ch)) { return; }
  pi32Src = (const int32 *)pstAbl->mBuffers[0].mData;
  u32MaxF = pstAbl->mBuffers[0].mDataByteSize / (u32Ch * (uint32)sizeof(int32));
  u32Avail = (u32Frames < u32MaxF) ? u32Frames : u32MaxF;
  for (uint32 i = 0u; i < u32Avail; i++)
  {
    uint32 u32Off = i * u32Ch;
    int16 i16L = (int16)(pi32Src[u32Off] >> 16);
    int16 i16R = (u32Ch >= 2u) ? (int16)(pi32Src[u32Off + 1u] >> 16) : i16L;
    af__pa_push_pair(i16L, i16R, u64NowUs, (u32Avail - 1u) - i, u32Rate);
  }
}

static void af__pa_consume_abl(dm_in const AudioStreamBasicDescription *pstAsbd,
                               dm_in const AudioBufferList *pstAbl, dm_in uint32 u32Frames,
                               dm_in uint64 u64NowUs)
{
  bool_t bFloat = (0u != (pstAsbd->mFormatFlags & kAudioFormatFlagIsFloat)) &&
                  (32u == pstAsbd->mBitsPerChannel);
  bool_t bInt16 = (0u != (pstAsbd->mFormatFlags & kAudioFormatFlagIsSignedInteger)) &&
                  (16u == pstAsbd->mBitsPerChannel);
  bool_t bInt32 = (0u != (pstAsbd->mFormatFlags & kAudioFormatFlagIsSignedInteger)) &&
                  (32u == pstAsbd->mBitsPerChannel);
  bool_t bPlanar = (0u != (pstAsbd->mFormatFlags & kAudioFormatFlagIsNonInterleaved));
  uint32 u32Ch = (uint32)pstAsbd->mChannelsPerFrame;
  uint32 u32Rate = (pstAsbd->mSampleRate > 1.0) ? (uint32)(pstAsbd->mSampleRate + 0.5) : AF_PA_RATE;

  if (bFloat)
  {
    if (bPlanar) { af__pa_feed_f32_planar(pstAbl, u32Frames, u64NowUs, u32Rate); }
    else { af__pa_feed_f32_interleaved(pstAbl, u32Frames, u32Ch, u64NowUs, u32Rate); }
    return;
  }
  if (bInt16)
  {
    if (bPlanar) { af__pa_feed_s16_planar(pstAbl, u32Frames, u64NowUs, u32Rate); }
    else { af__pa_feed_s16_interleaved(pstAbl, u32Frames, u32Ch, u64NowUs, u32Rate); }
    return;
  }
  if (bInt32)
  {
    if (bPlanar) { af__pa_feed_s32_planar(pstAbl, u32Frames, u64NowUs, u32Rate); }
    else { af__pa_feed_s32_interleaved(pstAbl, u32Frames, u32Ch, u64NowUs, u32Rate); }
    return;
  }
  if (!atomic_exchange_explicit(&g_stAfPa.bErrLogged, DM_TRUE, memory_order_acq_rel))
  {
    DM_LOG_WARN("mac SCStream audio unsupported PCM flags=0x%x bits=%u ch=%u",
                (unsigned)pstAsbd->mFormatFlags, (unsigned)pstAsbd->mBitsPerChannel,
                (unsigned)u32Ch);
  }
}

static OSStatus af__pa_extract_abl(dm_in CMSampleBufferRef pSample,
                                   dm_out af__pa_abl_buf_ut *puStack,
                                   dm_out AudioBufferList **ppDyn,
                                   dm_out CMBlockBufferRef *ppBlock,
                                   dm_out size_t *puNeed)
{
  OSStatus iSt = noErr;
  size_t uNeed = 0u;
  AudioBufferList *pstTarget = &puStack->stHead;

  *ppDyn = NULL;
  *ppBlock = NULL;
  *puNeed = 0u;
  memset(puStack, 0, sizeof(*puStack));
  /* macOS 27 CoreMedia requires passing exact bufferListSizeNeededOut (over-sized buffers fail -12737). */
  iSt = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
      pSample, &uNeed, NULL, 0u, NULL, NULL, 0u, NULL);
  *puNeed = uNeed;
  if ((noErr != iSt) || (uNeed < sizeof(AudioBufferList)) || (uNeed > AF_PA_MAX_ABL_SZ))
  {
    return (noErr != iSt) ? iSt : kCMSampleBufferError_ArrayTooSmall;
  }
  if (uNeed > sizeof(*puStack))
  {
    *ppDyn = (AudioBufferList *)dm_malloc_tag(uNeed, AF_TAG_AUDIO);
    if (NULL == *ppDyn) { return kCMSampleBufferError_AllocationFailed; }
    memset(*ppDyn, 0, uNeed);
    pstTarget = *ppDyn;
  }
  iSt = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
      pSample, NULL, pstTarget, uNeed, kCFAllocatorDefault, kCFAllocatorDefault,
      kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment, ppBlock);
  if (noErr != iSt)
  {
    if (NULL != *ppBlock) { CFRelease(*ppBlock); *ppBlock = NULL; }
    memset(pstTarget, 0, uNeed);
    iSt = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
        pSample, NULL, pstTarget, uNeed, kCFAllocatorDefault, kCFAllocatorDefault, 0u, ppBlock);
  }
  return iSt;
}

static void af__pa_track_cb(dm_in uint64 u64NowUs)
{
  g_stAfPa.u32CbCnt++;
  if ((0ULL != g_stAfPa.u64LastCbUs) && (u64NowUs >= g_stAfPa.u64LastCbUs))
  {
    uint64 u64GapUs = u64NowUs - g_stAfPa.u64LastCbUs;
    if (u64GapUs > g_stAfPa.u64MaxGapUs) { g_stAfPa.u64MaxGapUs = u64GapUs; }
  }
  g_stAfPa.u64LastCbUs = u64NowUs;
}

static void af__pa_on_sample(dm_in CMSampleBufferRef pSample)
{
  uint64 u64NowUs = dm_hrtime() / 1000ULL;
  CMFormatDescriptionRef pFmt = NULL;
  const AudioStreamBasicDescription *pstAsbd = NULL;
  CMBlockBufferRef pBlock = NULL;
  af__pa_abl_buf_ut uAbl;
  AudioBufferList *pstDyn = NULL;
  const AudioBufferList *pstAbl = NULL;
  size_t uNeed = 0u;
  CMItemCount iNumFrames = 0;
  OSStatus iSt = noErr;

  if ((!g_stAfPa.bRunning) || (NULL == g_stAfPa.stCfg.pfOnPcm))
  {
    if (!atomic_exchange_explicit(&g_stAfPa.bIdleCbLogged, DM_TRUE, memory_order_acq_rel))
    {
      DM_LOG_INFO("mac SCStream audio callback while idle (running=%d frames=%ld)",
                  g_stAfPa.bRunning ? 1 : 0, (long)CMSampleBufferGetNumSamples(pSample));
    }
    return;
  }
  af__pa_track_cb(u64NowUs);
  if (!CMSampleBufferDataIsReady(pSample))
  {
    if (!atomic_exchange_explicit(&g_stAfPa.bErrLogged, DM_TRUE, memory_order_acq_rel))
    {
      DM_LOG_WARN("mac SCStream audio sample not ready");
    }
    return;
  }
  iNumFrames = CMSampleBufferGetNumSamples(pSample);
  pFmt = CMSampleBufferGetFormatDescription(pSample);
  pstAsbd = (NULL != pFmt) ? CMAudioFormatDescriptionGetStreamBasicDescription(pFmt) : NULL;
  if ((iNumFrames <= 0) || (NULL == pstAsbd) ||
      (kAudioFormatLinearPCM != pstAsbd->mFormatID) || (0u == pstAsbd->mChannelsPerFrame) ||
      (0u != (pstAsbd->mFormatFlags & kAudioFormatFlagIsBigEndian)))
  {
    if (!atomic_exchange_explicit(&g_stAfPa.bErrLogged, DM_TRUE, memory_order_acq_rel))
    {
      DM_LOG_WARN("mac SCStream audio rejected frames=%ld asbd=%d fmt=0x%x ch=%u bits=%u flags=0x%x",
                  (long)iNumFrames, (NULL != pstAsbd) ? 1 : 0,
                  (NULL != pstAsbd) ? (unsigned)pstAsbd->mFormatID : 0u,
                  (NULL != pstAsbd) ? (unsigned)pstAsbd->mChannelsPerFrame : 0u,
                  (NULL != pstAsbd) ? (unsigned)pstAsbd->mBitsPerChannel : 0u,
                  (NULL != pstAsbd) ? (unsigned)pstAsbd->mFormatFlags : 0u);
    }
    return;
  }
  iSt = af__pa_extract_abl(pSample, &uAbl, &pstDyn, &pBlock, &uNeed);
  pstAbl = (NULL != pstDyn) ? pstDyn : &uAbl.stHead;
  if ((noErr == iSt) && (pstAbl->mNumberBuffers > 0u))
  {
    if (!atomic_exchange_explicit(&g_stAfPa.bFirstSampleLogged, DM_TRUE, memory_order_acq_rel))
    {
      uint32 u32Rate = (pstAsbd->mSampleRate > 1.0) ? (uint32)(pstAsbd->mSampleRate + 0.5)
                                                    : AF_PA_RATE;
      DM_LOG_INFO("mac SCStream audio first sample rate=%u ch=%u bits=%u flags=0x%x nbufs=%u frames=%u",
                  (unsigned)u32Rate, (unsigned)pstAsbd->mChannelsPerFrame,
                  (unsigned)pstAsbd->mBitsPerChannel, (unsigned)pstAsbd->mFormatFlags,
                  (unsigned)pstAbl->mNumberBuffers, (unsigned)iNumFrames);
    }
    af__pa_consume_abl(pstAsbd, pstAbl, (uint32)iNumFrames, u64NowUs);
  }
  else
  {
    g_stAfPa.u32AblErrs++;
    if (!atomic_exchange_explicit(&g_stAfPa.bErrLogged, DM_TRUE, memory_order_acq_rel))
    {
      DM_LOG_WARN("mac SCStream audio ABL failed st=%d need=%zu nbufs=%u", (int)iSt, uNeed,
                  (unsigned)pstAbl->mNumberBuffers);
    }
  }
  if (NULL != pstDyn) { dm_free_tag(pstDyn); }
  if (NULL != pBlock) { CFRelease(pBlock); }
}

/* ============================ 公共平台音频原语 ============================ */

bool_t af_plat_audio_is_available(void)
{
  if (@available(macOS 13.0, *))
  {
    return DM_TRUE;
  }
  return DM_FALSE;
}

int af_plat_audio_start(dm_in const af_plat_aud_cfg_st *pstCfg)
{
  __block int iErr = DM_SUCCESS;

  if ((NULL == pstCfg) || (NULL == pstCfg->pfOnPcm))
  {
    return DM_INVALID;
  }
  if (((0u != pstCfg->u32SampleRate) && (AF_PA_RATE != pstCfg->u32SampleRate)) ||
      ((0u != pstCfg->u8Channels) && (AF_PA_CHANNELS != pstCfg->u8Channels)) ||
      ((0u != pstCfg->u16FrameSamples) && (AF_PA_FRAME_SMPS != pstCfg->u16FrameSamples)))
  {
    return DM_INVALID;
  }
  if (!af_plat_audio_is_available())
  {
    return DM_UNSUPPORTED;
  }
  af__pa_init_gcd();
  dispatch_sync(g_oAudQueue, ^{
    if (g_stAfPa.bRunning)
    {
      iErr = AF_ERR_AUDIO_BUSY;
      return;
    }
    g_stAfPa.stCfg = *pstCfg;
    g_stAfPa.u32AccumFrames = 0u;
    g_stAfPa.bDiscontNext = DM_FALSE;
    g_stAfPa.bHasClock = DM_FALSE;
    g_stAfPa.u64FrameClockUs = 0ULL;
    g_stAfPa.u32CbCnt = 0u;
    g_stAfPa.u32Emitted = 0u;
    g_stAfPa.u32AblErrs = 0u;
    g_stAfPa.u64LastCbUs = 0ULL;
    g_stAfPa.u64MaxGapUs = 0ULL;
    atomic_store_explicit(&g_stAfPa.bFirstSampleLogged, DM_FALSE, memory_order_relaxed);
    atomic_store_explicit(&g_stAfPa.bErrLogged, DM_FALSE, memory_order_relaxed);
    atomic_store_explicit(&g_stAfPa.bFirstNonSilentLogged, DM_FALSE, memory_order_relaxed);
    g_stAfPa.bRunning = DM_TRUE;
    atomic_store(&g_bAfPaEnabled, DM_TRUE);
  });
  if (DM_SUCCESS == iErr)
  {
    af__ps_audio_apply_enabled(DM_TRUE);
  }
  DM_LOG_INFO("mac SCStream audio start rc=%d", iErr);
  return iErr;
}

void af_plat_audio_stop(void)
{
  __block bool_t bWasRunning = DM_FALSE;
  __block uint32 u32CbCnt = 0u;
  __block uint32 u32Emitted = 0u;
  __block uint32 u32AblErrs = 0u;
  __block uint64 u64MaxGapUs = 0ULL;

  atomic_store(&g_bAfPaEnabled, DM_FALSE);
  af__ps_audio_apply_enabled(DM_FALSE);
  af__pa_init_gcd();
  dispatch_sync(g_oAudQueue, ^{
    bWasRunning = g_stAfPa.bRunning;
    u32CbCnt = g_stAfPa.u32CbCnt;
    u32Emitted = g_stAfPa.u32Emitted;
    u32AblErrs = g_stAfPa.u32AblErrs;
    u64MaxGapUs = g_stAfPa.u64MaxGapUs;
    g_stAfPa.bRunning = DM_FALSE;
    g_stAfPa.u32AccumFrames = 0u;
    g_stAfPa.bDiscontNext = DM_FALSE;
    g_stAfPa.bHasClock = DM_FALSE;
    g_stAfPa.u64FrameClockUs = 0ULL;
    g_stAfPa.u32CbCnt = 0u;
    g_stAfPa.u32Emitted = 0u;
    g_stAfPa.u32AblErrs = 0u;
    g_stAfPa.u64LastCbUs = 0ULL;
    g_stAfPa.u64MaxGapUs = 0ULL;
    atomic_store_explicit(&g_stAfPa.bFirstSampleLogged, DM_FALSE, memory_order_relaxed);
    atomic_store_explicit(&g_stAfPa.bIdleCbLogged, DM_FALSE, memory_order_relaxed);
    atomic_store_explicit(&g_stAfPa.bErrLogged, DM_FALSE, memory_order_relaxed);
    atomic_store_explicit(&g_stAfPa.bFirstNonSilentLogged, DM_FALSE, memory_order_relaxed);
    memset(&g_stAfPa.stCfg, 0, sizeof(g_stAfPa.stCfg));
  });
  if (bWasRunning)
  {
    DM_LOG_INFO("mac SCStream audio stop summary cb_cnt=%u emitted=%u max_gap_ms=%llu abl_errs=%u",
                (unsigned)u32CbCnt, (unsigned)u32Emitted,
                (unsigned long long)(u64MaxGapUs / 1000ULL), (unsigned)u32AblErrs);
  }
  else
  {
    DM_LOG_INFO("mac SCStream audio stop");
  }
}

int af_plat_audio_watch_start(dm_in af_plat_aud_ev_cb pfOnEv, dm_io void *pvUser)
{
  if (NULL == pfOnEv)
  {
    return DM_INVALID;
  }
  af__pa_init_gcd();
  dispatch_sync(g_oAudQueue, ^{
    g_stAfPa.pfWatchEv = pfOnEv;
    g_stAfPa.pvWatchUser = pvUser;
  });
  return DM_SUCCESS;
}

void af_plat_audio_watch_stop(void)
{
  af__pa_init_gcd();
  dispatch_sync(g_oAudQueue, ^{
    g_stAfPa.pfWatchEv = NULL;
    g_stAfPa.pvWatchUser = NULL;
  });
}
