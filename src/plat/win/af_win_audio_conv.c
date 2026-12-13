/**
 ******************************************************************************
 * @file    af_win_audio_conv.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows WASAPI 音频采样转换、多声道折叠、有状态线性重采样、960 帧累加与 QPC 时钟对齐。
 ******************************************************************************
 */

#include "af_win_int.h"

#include <mmreg.h>
#include <string.h>

#define AF_AUD_QPC_JUMP_US 500000ULL
#define AF_AUD_MIX_INV_SQRT2 0.70710678f

static const GUID kAfConvSubFmtPcm = {
    0x00000001u, 0x0000u, 0x0010u, {0x80u, 0x00u, 0x00u, 0xaau, 0x00u, 0x38u, 0x9bu, 0x71u}};
static const GUID kAfConvSubFmtFloat = {
    0x00000003u, 0x0000u, 0x0010u, {0x80u, 0x00u, 0x00u, 0xaau, 0x00u, 0x38u, 0x9bu, 0x71u}};

static uint32 af__aud_sample_bytes(dm_in af_win_aud_sample_fmt_et eFmt)
{
  if (AF_WIN_AUD_FMT_S16 == eFmt)
  {
    return 2u;
  }
  if (AF_WIN_AUD_FMT_S24_3B == eFmt)
  {
    return 3u;
  }
  return 4u;
}

static float af__aud_read_sample_f32(dm_in const uint8 *pu8Src,
                                     dm_in af_win_aud_sample_fmt_et eFmt)
{
  if (AF_WIN_AUD_FMT_S16 == eFmt)
  {
    uint16 u16Raw = (uint16)((uint16)pu8Src[0] | ((uint16)pu8Src[1] << 8u));
    int16 i16Val = (int16)u16Raw;
    return (float)i16Val / 32768.0f;
  }
  if (AF_WIN_AUD_FMT_S24_3B == eFmt)
  {
    uint32 u32Raw = ((uint32)pu8Src[0] << 8u) | ((uint32)pu8Src[1] << 16u) |
                    ((uint32)pu8Src[2] << 24u);
    int32 i32Val = (int32)u32Raw;
    return (float)((double)i32Val / 2147483648.0);
  }
  if ((AF_WIN_AUD_FMT_S24_IN_32 == eFmt) || (AF_WIN_AUD_FMT_S32 == eFmt))
  {
    uint32 u32Raw = (uint32)pu8Src[0] | ((uint32)pu8Src[1] << 8u) |
                    ((uint32)pu8Src[2] << 16u) | ((uint32)pu8Src[3] << 24u);
    int32 i32Val = (int32)u32Raw;
    return (float)((double)i32Val / 2147483648.0);
  }
  if (AF_WIN_AUD_FMT_F32 == eFmt)
  {
    float fVal = 0.0f;
    memcpy(&fVal, pu8Src, sizeof(fVal));
    if (!(fVal == fVal))
    {
      return 0.0f;
    }
    return fVal;
  }
  return 0.0f;
}

static int16 af__aud_f32_to_s16(dm_in float fVal)
{
  float fScaled = 0.0f;

  if (!(fVal == fVal))
  {
    return 0;
  }
  fScaled = fVal * 32768.0f;
  if (fScaled >= 32767.0f)
  {
    return 32767;
  }
  if (fScaled <= -32768.0f)
  {
    return -32768;
  }
  if (fScaled >= 0.0f)
  {
    return (int16)(fScaled + 0.5f);
  }
  return (int16)(fScaled - 0.5f);
}

static void af__aud_decode_frame_lr(dm_in const af_win_aud_src_fmt_st *pstSrc,
                                    dm_in const uint8 *pu8Frame,
                                    dm_out float *pfL, dm_out float *pfR)
{
  uint32 u32Step = af__aud_sample_bytes(pstSrc->eSampleFmt);
  uint16 u16Ch = pstSrc->u16Channels;
  float fFl = af__aud_read_sample_f32(pu8Frame, pstSrc->eSampleFmt);
  float fFr = 0.0f;

  if (1u == u16Ch)
  {
    *pfL = fFl;
    *pfR = fFl;
    return;
  }
  fFr = af__aud_read_sample_f32(pu8Frame + u32Step, pstSrc->eSampleFmt);
  if (2u == u16Ch)
  {
    *pfL = fFl;
    *pfR = fFr;
    return;
  }
  if (3u == u16Ch)
  {
    float fFc = af__aud_read_sample_f32(pu8Frame + (2u * u32Step), pstSrc->eSampleFmt);
    *pfL = fFl + (AF_AUD_MIX_INV_SQRT2 * fFc);
    *pfR = fFr + (AF_AUD_MIX_INV_SQRT2 * fFc);
    return;
  }
  if (4u == u16Ch)
  {
    float fBl = af__aud_read_sample_f32(pu8Frame + (2u * u32Step), pstSrc->eSampleFmt);
    float fBr = af__aud_read_sample_f32(pu8Frame + (3u * u32Step), pstSrc->eSampleFmt);
    *pfL = fFl + (AF_AUD_MIX_INV_SQRT2 * fBl);
    *pfR = fFr + (AF_AUD_MIX_INV_SQRT2 * fBr);
    return;
  }
  if (6u == u16Ch)
  {
    float fFc = af__aud_read_sample_f32(pu8Frame + (2u * u32Step), pstSrc->eSampleFmt);
    float fBl = af__aud_read_sample_f32(pu8Frame + (4u * u32Step), pstSrc->eSampleFmt);
    float fBr = af__aud_read_sample_f32(pu8Frame + (5u * u32Step), pstSrc->eSampleFmt);
    *pfL = fFl + (AF_AUD_MIX_INV_SQRT2 * fFc) + (AF_AUD_MIX_INV_SQRT2 * fBl);
    *pfR = fFr + (AF_AUD_MIX_INV_SQRT2 * fFc) + (AF_AUD_MIX_INV_SQRT2 * fBr);
    return;
  }
  if (8u == u16Ch)
  {
    float fFc = af__aud_read_sample_f32(pu8Frame + (2u * u32Step), pstSrc->eSampleFmt);
    float fBl = af__aud_read_sample_f32(pu8Frame + (4u * u32Step), pstSrc->eSampleFmt);
    float fBr = af__aud_read_sample_f32(pu8Frame + (5u * u32Step), pstSrc->eSampleFmt);
    float fSl = af__aud_read_sample_f32(pu8Frame + (6u * u32Step), pstSrc->eSampleFmt);
    float fSr = af__aud_read_sample_f32(pu8Frame + (7u * u32Step), pstSrc->eSampleFmt);
    *pfL = fFl + (AF_AUD_MIX_INV_SQRT2 * fFc) + (0.5f * fBl) + (0.5f * fSl);
    *pfR = fFr + (AF_AUD_MIX_INV_SQRT2 * fFc) + (0.5f * fBr) + (0.5f * fSr);
    return;
  }
  *pfL = fFl;
  *pfR = fFr;
}

static void af__aud_emit_if_full(dm_io af_win_aud_conv_st *pstConv,
                                 dm_in af_plat_aud_pcm_cb pfOnPcm,
                                 dm_io void *pvUser)
{
  af_plat_aud_frame_st stFrame;

  if (pstConv->u32AccumFrames < (uint32)pstConv->u16FrameSamples)
  {
    return;
  }
  stFrame.pi16Pcm = pstConv->ai16Accum;
  stFrame.u32Frames = (uint32)pstConv->u16FrameSamples;
  stFrame.u64CaptureUs = pstConv->u64AccumStartUs;
  stFrame.bSilent = pstConv->bAccumSilent;
  stFrame.bDiscontinuity = pstConv->bPendingDiscont;
  if (NULL != pfOnPcm)
  {
    pfOnPcm(&stFrame, pvUser);
  }
  pstConv->u32AccumFrames = 0u;
  pstConv->bAccumSilent = DM_TRUE;
  pstConv->bPendingDiscont = DM_FALSE;
  pstConv->u64AccumStartUs = 0ULL;
}

static void af__aud_append_sample(dm_io af_win_aud_conv_st *pstConv,
                                  dm_in int16 i16L, dm_in int16 i16R,
                                  dm_in uint64 u64CapUs, dm_in bool_t bSilent)
{
  uint32 u32Pos = pstConv->u32AccumFrames;

  if (0u == u32Pos)
  {
    pstConv->u64AccumStartUs = u64CapUs;
    pstConv->bAccumSilent = DM_TRUE;
  }
  if (!bSilent)
  {
    pstConv->bAccumSilent = DM_FALSE;
  }
  pstConv->ai16Accum[u32Pos * 2u] = i16L;
  pstConv->ai16Accum[(u32Pos * 2u) + 1u] = i16R;
  pstConv->u32AccumFrames = u32Pos + 1u;
}

static uint64 af__aud_offset_us(dm_in uint64 u64BaseUs, dm_in double dSrcOffset,
                                dm_in uint32 u32SrcRate)
{
  double dDeltaUs = (dSrcOffset * 1000000.0) / (double)u32SrcRate;

  if (dDeltaUs >= 0.0)
  {
    return u64BaseUs + (uint64)(dDeltaUs + 0.5);
  }
  {
    uint64 u64Back = (uint64)((-dDeltaUs) + 0.5);
    return (u64BaseUs > u64Back) ? (u64BaseUs - u64Back) : 0ULL;
  }
}

static void af__aud_push_same_rate(dm_io af_win_aud_conv_st *pstConv,
                                   dm_in const af_win_aud_pkt_st *pstPkt,
                                   dm_in af_plat_aud_pcm_cb pfOnPcm,
                                   dm_io void *pvUser)
{
  const uint8 *pu8Base = (const uint8 *)pstPkt->pvData;
  uint32 u32Stride = (uint32)pstConv->stSrc.u16BlockAlign;
  uint32 u32Idx = 0u;
  bool_t bFastS16 = (!pstPkt->bSilent) && (AF_WIN_AUD_FMT_S16 == pstConv->stSrc.eSampleFmt) &&
                    (2u == pstConv->stSrc.u16Channels) && (4u == u32Stride);

  while (u32Idx < pstPkt->u32SrcFrames)
  {
    uint32 u32Need = (uint32)pstConv->u16FrameSamples - pstConv->u32AccumFrames;
    uint32 u32Take = pstPkt->u32SrcFrames - u32Idx;
    uint64 u64CapUs = pstPkt->u64CaptureUs +
                      (((uint64)u32Idx * 1000000ULL) / (uint64)pstConv->stSrc.u32SampleRate);

    if (u32Take > u32Need)
    {
      u32Take = u32Need;
    }
    if (0u == pstConv->u32AccumFrames)
    {
      pstConv->u64AccumStartUs = u64CapUs;
      pstConv->bAccumSilent = DM_TRUE;
    }
    if (pstPkt->bSilent)
    {
      memset(&pstConv->ai16Accum[pstConv->u32AccumFrames * 2u], 0,
             (size_t)u32Take * 2u * sizeof(int16));
    }
    else if (bFastS16)
    {
      pstConv->bAccumSilent = DM_FALSE;
      memcpy(&pstConv->ai16Accum[pstConv->u32AccumFrames * 2u],
             pu8Base + ((size_t)u32Idx * 4u), (size_t)u32Take * 4u);
    }
    else
    {
      uint32 u32K = 0u;
      pstConv->bAccumSilent = DM_FALSE;
      for (u32K = 0u; u32K < u32Take; u32K++)
      {
        float fL = 0.0f;
        float fR = 0.0f;
        af__aud_decode_frame_lr(&pstConv->stSrc,
                                pu8Base + ((size_t)(u32Idx + u32K) * (size_t)u32Stride),
                                &fL, &fR);
        pstConv->ai16Accum[(pstConv->u32AccumFrames + u32K) * 2u] = af__aud_f32_to_s16(fL);
        pstConv->ai16Accum[((pstConv->u32AccumFrames + u32K) * 2u) + 1u] = af__aud_f32_to_s16(fR);
      }
    }
    pstConv->u32AccumFrames += u32Take;
    u32Idx += u32Take;
    af__aud_emit_if_full(pstConv, pfOnPcm, pvUser);
  }
}

static void af__aud_get_src_lr(dm_in const af_win_aud_conv_st *pstConv,
                               dm_in const af_win_aud_pkt_st *pstPkt,
                               dm_in uint32 u32Idx, dm_out float *pfL, dm_out float *pfR)
{
  if (pstPkt->bSilent)
  {
    *pfL = 0.0f;
    *pfR = 0.0f;
    return;
  }
  af__aud_decode_frame_lr(
      &pstConv->stSrc,
      (const uint8 *)pstPkt->pvData + ((size_t)u32Idx * (size_t)pstConv->stSrc.u16BlockAlign),
      pfL, pfR);
}

static void af__aud_push_resample(dm_io af_win_aud_conv_st *pstConv,
                                  dm_in const af_win_aud_pkt_st *pstPkt,
                                  dm_in af_plat_aud_pcm_cb pfOnPcm,
                                  dm_io void *pvUser)
{
  double dStep = (double)pstConv->stSrc.u32SampleRate / (double)pstConv->u32DstRate;
  double dLimit = (double)pstPkt->u32SrcFrames - 1.0;
  float fLastL = 0.0f;
  float fLastR = 0.0f;

  while (pstConv->dPhase < dLimit)
  {
    float fL0 = 0.0f;
    float fR0 = 0.0f;
    float fL1 = 0.0f;
    float fR1 = 0.0f;
    float fFrac = 0.0f;
    float fOutL = 0.0f;
    float fOutR = 0.0f;
    uint64 u64CapUs = af__aud_offset_us(pstPkt->u64CaptureUs, pstConv->dPhase,
                                        pstConv->stSrc.u32SampleRate);

    if (pstConv->dPhase < 0.0)
    {
      fL0 = pstConv->bHasPrev ? pstConv->fPrevL : 0.0f;
      fR0 = pstConv->bHasPrev ? pstConv->fPrevR : 0.0f;
      af__aud_get_src_lr(pstConv, pstPkt, 0u, &fL1, &fR1);
      fFrac = (float)(pstConv->dPhase + 1.0);
    }
    else
    {
      uint32 u32I = (uint32)pstConv->dPhase;
      af__aud_get_src_lr(pstConv, pstPkt, u32I, &fL0, &fR0);
      af__aud_get_src_lr(pstConv, pstPkt, u32I + 1u, &fL1, &fR1);
      fFrac = (float)(pstConv->dPhase - (double)u32I);
    }
    fOutL = fL0 + (fFrac * (fL1 - fL0));
    fOutR = fR0 + (fFrac * (fR1 - fR0));
    af__aud_append_sample(pstConv, af__aud_f32_to_s16(fOutL), af__aud_f32_to_s16(fOutR),
                          u64CapUs, pstPkt->bSilent);
    af__aud_emit_if_full(pstConv, pfOnPcm, pvUser);
    pstConv->dPhase += dStep;
  }

  af__aud_get_src_lr(pstConv, pstPkt, pstPkt->u32SrcFrames - 1u, &fLastL, &fLastR);
  pstConv->fPrevL = fLastL;
  pstConv->fPrevR = fLastR;
  pstConv->bHasPrev = DM_TRUE;
  pstConv->dPhase -= (double)pstPkt->u32SrcFrames;
}

int af_win_aud_conv_init(dm_out af_win_aud_conv_st *pstConv,
                         dm_in const af_win_aud_src_fmt_st *pstSrc,
                         dm_in uint32 u32DstRate, dm_in uint16 u16FrameSamples)
{
  uint32 u32MinAlign = 0u;

  if ((NULL == pstConv) || (NULL == pstSrc) || (0u == u32DstRate) ||
      (0u == u16FrameSamples) || (u16FrameSamples > AF_WIN_AUD_MAX_FRAME) ||
      (0u == pstSrc->u32SampleRate) || (0u == pstSrc->u16Channels))
  {
    return DM_INVALID;
  }
  u32MinAlign = (uint32)pstSrc->u16Channels * af__aud_sample_bytes(pstSrc->eSampleFmt);
  if ((uint32)pstSrc->u16BlockAlign < u32MinAlign)
  {
    return DM_INVALID;
  }
  memset(pstConv, 0, sizeof(*pstConv));
  pstConv->stSrc = *pstSrc;
  pstConv->u32DstRate = u32DstRate;
  pstConv->u16FrameSamples = u16FrameSamples;
  pstConv->bAccumSilent = DM_TRUE;
  return DM_SUCCESS;
}

void af_win_aud_conv_reset(dm_io af_win_aud_conv_st *pstConv, dm_in bool_t bMarkDiscont)
{
  if (NULL == pstConv)
  {
    return;
  }
  pstConv->dPhase = 0.0;
  pstConv->fPrevL = 0.0f;
  pstConv->fPrevR = 0.0f;
  pstConv->bHasPrev = DM_FALSE;
  pstConv->u32AccumFrames = 0u;
  pstConv->bAccumSilent = DM_TRUE;
  pstConv->bPendingDiscont = bMarkDiscont;
  pstConv->u64AccumStartUs = 0ULL;
}

int af_win_aud_conv_push(dm_io af_win_aud_conv_st *pstConv,
                         dm_in const af_win_aud_pkt_st *pstPkt,
                         dm_in af_plat_aud_pcm_cb pfOnPcm, dm_io void *pvUser)
{
  if ((NULL == pstConv) || (NULL == pstPkt) || (0u == pstConv->u32DstRate) ||
      (0u == pstConv->stSrc.u32SampleRate))
  {
    return DM_INVALID;
  }
  if (0u == pstPkt->u32SrcFrames)
  {
    return DM_SUCCESS;
  }
  if ((!pstPkt->bSilent) && (NULL == pstPkt->pvData))
  {
    return DM_INVALID;
  }
  if (pstPkt->bDiscontinuity)
  {
    pstConv->bPendingDiscont = DM_TRUE;
  }
  if (pstConv->stSrc.u32SampleRate == pstConv->u32DstRate)
  {
    af__aud_push_same_rate(pstConv, pstPkt, pfOnPcm, pvUser);
  }
  else
  {
    af__aud_push_resample(pstConv, pstPkt, pfOnPcm, pvUser);
  }
  return DM_SUCCESS;
}

uint64 af_win_aud_align_qpc_us(dm_in uint64 u64QpcPos100ns, dm_in uint64 u64NowUs,
                               dm_in uint32 u32Frames, dm_in uint32 u32SrcRate,
                               dm_in bool_t bTsErr)
{
  if ((!bTsErr) && (0ULL != u64QpcPos100ns))
  {
    uint64 u64QpcUs = u64QpcPos100ns / 10ULL;
    uint64 u64Diff = (u64NowUs >= u64QpcUs) ? (u64NowUs - u64QpcUs) : (u64QpcUs - u64NowUs);
    if (u64Diff <= AF_AUD_QPC_JUMP_US)
    {
      return u64QpcUs;
    }
  }
  {
    uint64 u64DurUs = (u32SrcRate > 0u)
                          ? (((uint64)u32Frames * 1000000ULL) / (uint64)u32SrcRate)
                          : 0ULL;
    return (u64NowUs > u64DurUs) ? (u64NowUs - u64DurUs) : 0ULL;
  }
}

void af_win_aud_fill_wfx(dm_out void *pvWfx, dm_in uint32 u32Rate, dm_in bool_t bFloat,
                         dm_out af_win_aud_src_fmt_st *pstSrc)
{
  WAVEFORMATEX *pstWfx = (WAVEFORMATEX *)pvWfx;
  uint16 u16Bits = bFloat ? 32u : 16u;
  uint16 u16Align = (uint16)(AF_WIN_AUD_OUT_CH * (u16Bits / 8u));

  if ((NULL == pstWfx) || (NULL == pstSrc)) { return; }
  memset(pstWfx, 0, sizeof(*pstWfx));
  pstWfx->wFormatTag = bFloat ? WAVE_FORMAT_IEEE_FLOAT : WAVE_FORMAT_PCM;
  pstWfx->nChannels = AF_WIN_AUD_OUT_CH;
  pstWfx->nSamplesPerSec = u32Rate;
  pstWfx->wBitsPerSample = u16Bits;
  pstWfx->nBlockAlign = u16Align;
  pstWfx->nAvgBytesPerSec = u32Rate * (uint32)u16Align;
  pstSrc->u32SampleRate = u32Rate;
  pstSrc->u16Channels = AF_WIN_AUD_OUT_CH;
  pstSrc->u16BlockAlign = u16Align;
  pstSrc->eSampleFmt = bFloat ? AF_WIN_AUD_FMT_F32 : AF_WIN_AUD_FMT_S16;
}

static bool_t af__aud_parse_pcm_bits(dm_in uint16 u16Bits, dm_in uint16 u16Valid,
                                     dm_out af_win_aud_sample_fmt_et *peFmt)
{
  if (16u == u16Bits) { *peFmt = AF_WIN_AUD_FMT_S16; return DM_TRUE; }
  if (24u == u16Bits) { *peFmt = AF_WIN_AUD_FMT_S24_3B; return DM_TRUE; }
  if (32u == u16Bits)
  {
    *peFmt = (24u == u16Valid) ? AF_WIN_AUD_FMT_S24_IN_32 : AF_WIN_AUD_FMT_S32;
    return DM_TRUE;
  }
  return DM_FALSE;
}

bool_t af_win_aud_parse_wfx(dm_in const void *pvWfx, dm_out af_win_aud_src_fmt_st *pstSrc)
{
  const WAVEFORMATEX *pstWfx = (const WAVEFORMATEX *)pvWfx;

  if ((NULL == pstWfx) || (NULL == pstSrc) || (0u == pstWfx->nSamplesPerSec) ||
      (0u == pstWfx->nChannels) || (0u == pstWfx->nBlockAlign))
  {
    return DM_FALSE;
  }
  pstSrc->u32SampleRate = pstWfx->nSamplesPerSec;
  pstSrc->u16Channels = pstWfx->nChannels;
  pstSrc->u16BlockAlign = pstWfx->nBlockAlign;
  if (WAVE_FORMAT_PCM == pstWfx->wFormatTag)
  {
    return af__aud_parse_pcm_bits(pstWfx->wBitsPerSample, pstWfx->wBitsPerSample,
                                  &pstSrc->eSampleFmt);
  }
  if ((WAVE_FORMAT_IEEE_FLOAT == pstWfx->wFormatTag) && (32u == pstWfx->wBitsPerSample))
  {
    pstSrc->eSampleFmt = AF_WIN_AUD_FMT_F32;
    return DM_TRUE;
  }
  if ((WAVE_FORMAT_EXTENSIBLE == pstWfx->wFormatTag) && (pstWfx->cbSize >= 22u))
  {
    const WAVEFORMATEXTENSIBLE *pstExt = (const WAVEFORMATEXTENSIBLE *)(const void *)pstWfx;
    if (IsEqualGUID(&pstExt->SubFormat, &kAfConvSubFmtFloat) && (32u == pstWfx->wBitsPerSample))
    {
      pstSrc->eSampleFmt = AF_WIN_AUD_FMT_F32;
      return DM_TRUE;
    }
    if (IsEqualGUID(&pstExt->SubFormat, &kAfConvSubFmtPcm))
    {
      return af__aud_parse_pcm_bits(pstWfx->wBitsPerSample, pstExt->Samples.wValidBitsPerSample,
                                    &pstSrc->eSampleFmt);
    }
  }
  return DM_FALSE;
}
