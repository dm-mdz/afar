/**
 ******************************************************************************
 * @file    af_win_mf_hevc.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows 异步 Media Foundation 硬件 HEVC MFT 编码器、4:4:4 实证探活与静止低 QP 锐化。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_mf_hevc"

#include "af_win_int.h"
#include <dm/module.h>
#include "af_direct_proto.h"
#include "af_modules.h"

#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>

#define INITGUID
#include <initguid.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <strmif.h>
#include <ks.h>
#include <codecapi.h>

#include <stdatomic.h>
#include <string.h>

DEFINE_GUID(IID_ICodecAPI, 0x901db4c7u, 0x31ceu, 0x41a2u, 0x85u, 0xdcu, 0x8fu, 0xa0u, 0xbfu, 0x41u, 0xb8u, 0xdau);
DEFINE_GUID(CODECAPI_AVLowLatencyMode, 0x9c27891au, 0xed7au, 0x40e1u, 0x88u, 0xe8u, 0xb2u, 0x27u, 0x27u, 0xa0u, 0x24u, 0xeeu);
DEFINE_GUID(CODECAPI_AVEncCommonRateControlMode, 0x1c0608e9u, 0x370cu, 0x4710u, 0x8au, 0x58u, 0xcbu, 0x61u, 0x81u, 0xc4u, 0x24u, 0x23u);
DEFINE_GUID(CODECAPI_AVEncCommonMeanBitRate, 0xf7222374u, 0x2144u, 0x4815u, 0xb5u, 0x50u, 0xa3u, 0x7fu, 0x8eu, 0x12u, 0xeeu, 0x52u);
DEFINE_GUID(CODECAPI_AVEncCommonMaxBitRate, 0x9651eae4u, 0x39b9u, 0x4ebfu, 0x85u, 0xefu, 0xd7u, 0xf4u, 0x44u, 0xecu, 0x74u, 0x65u);
DEFINE_GUID(CODECAPI_AVEncCommonQuality, 0xfcbf57a3u, 0x7ea5u, 0x4b0cu, 0x96u, 0x44u, 0x69u, 0xb4u, 0x0cu, 0x39u, 0xc3u, 0x91u);
DEFINE_GUID(CODECAPI_AVEncMPVDefaultBPictureCount, 0x8d390aacu, 0xdc5cu, 0x4200u, 0xb5u, 0x7fu, 0x81u, 0x4du, 0x04u, 0xbau, 0xbau, 0xb2u);
DEFINE_GUID(CODECAPI_AVEncMPVGOPSize, 0x95f31b26u, 0x95a4u, 0x41aau, 0x93u, 0x03u, 0x24u, 0x6au, 0x7fu, 0xc6u, 0xeeu, 0xf1u);
DEFINE_GUID(CODECAPI_AVEncVideoForceKeyFrame, 0x398c1b98u, 0x8353u, 0x475au, 0x9eu, 0xf2u, 0x8fu, 0x26u, 0x5du, 0x26u, 0x03u, 0x45u);
DEFINE_GUID(CODECAPI_AVEncVideoMinQP, 0x0ee22c6au, 0xa37cu, 0x4568u, 0xb5u, 0xf1u, 0x9du, 0x4cu, 0x2bu, 0x3au, 0xb8u, 0x86u);
DEFINE_GUID(CODECAPI_AVEncVideoMaxQP, 0x3daf6f66u, 0xa6a7u, 0x45e0u, 0xa8u, 0xe5u, 0xf2u, 0x74u, 0x3fu, 0x46u, 0xa3u, 0xa2u);
DEFINE_GUID(CODECAPI_AVEncVideoEncodeQP, 0x2cb5696bu, 0x23fbu, 0x4ce1u, 0xa0u, 0xf9u, 0xefu, 0x5bu, 0x90u, 0xfdu, 0x55u, 0xcau);
DEFINE_GUID(CODECAPI_AVEncCommonQualityVsSpeed, 0x98332df8u, 0x03cdu, 0x476bu, 0x89u, 0xfau, 0x3fu, 0x9eu, 0x44u, 0x2du, 0xecu, 0x9fu);

#define AF_WIN_MF_MIN_BPS      3000000u
#define AF_WIN_MF_META_RING    16u
#define AF_WIN_MF_SHARP_ENC_QP 16u

typedef struct af__mf_cb
{
  const IMFAsyncCallbackVtbl *lpVtbl;
  _Atomic LONG lRef; _Atomic uint32 u32NeedInput; _Atomic uint32 u32HaveOutput;
  _Atomic bool_t bFatalErr; _Atomic bool_t bClosing;
  HANDLE hInEv; HANDLE hOutEv;
} af__mf_cb_st;

typedef struct af__mf_meta
{
  LONGLONG i64Pts;
  uint64 u64CapUs;
  uint32 u32ExtraFlags;
  bool_t bWantIdr;
  bool_t bUsed;
} af__mf_meta_st;

struct af_win_mf_enc
{
  IMFTransform *pMft; IMFMediaEventGenerator *pGen;
  IMFDXGIDeviceManager *pDxgiMgr; ICodecAPI *pCodecApi; af__mf_cb_st *pstCb;
  CRITICAL_SECTION stMftMtx;
  _Atomic bool_t bFatalErr;
  _Atomic uint64 u64IdrOut;
  _Atomic uint64 u64IdrMiss;
  _Atomic uint64 u64IdrMissWarnMs;
  bool_t bMtxInit; bool_t bIsAsync; bool_t bEff444;
  bool_t bSupMinQp; bool_t bSupMaxQp; bool_t bSupQuality;
  bool_t bSupMeanBps; bool_t bSupMaxBps; bool_t bSupEncQp; bool_t bUseCqp; bool_t bSharpQpActive;
  uint16 u16EncW; uint16 u16EncH; uint16 u16Fps;
  uint32 u32BaseAvgBps; uint32 u32MaxBps; uint32 u32NormMaxQp;
  uint64 u64FrameIdx;
  af_win_hevc_ps_cache_st stPs;
  af__mf_meta_st astMeta[AF_WIN_MF_META_RING];
};

/* ============================ 异步 MFT 事件回调对象 ============================ */

static HRESULT STDMETHODCALLTYPE af__mf_cb_qi(IMFAsyncCallback *pT, REFIID r, void **pp)
{
  if (NULL == pp) { return E_POINTER; }
  if (IsEqualIID(r, &IID_IUnknown) || IsEqualIID(r, &IID_IMFAsyncCallback))
  { *pp = pT; IMFAsyncCallback_AddRef(pT); return S_OK; }
  *pp = NULL; return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE af__mf_cb_addref(IMFAsyncCallback *pT)
{ return (ULONG)(atomic_fetch_add(&((af__mf_cb_st *)(void *)pT)->lRef, 1) + 1); }

static ULONG STDMETHODCALLTYPE af__mf_cb_release(IMFAsyncCallback *pT)
{
  af__mf_cb_st *pstCb = (af__mf_cb_st *)(void *)pT;
  LONG lRem = atomic_fetch_sub(&pstCb->lRef, 1) - 1;
  if (0 == lRem)
  {
    if (NULL != pstCb->hInEv) { (void)CloseHandle(pstCb->hInEv); }
    if (NULL != pstCb->hOutEv) { (void)CloseHandle(pstCb->hOutEv); }
    dm_free_tag(pstCb);
  }
  return (ULONG)lRem;
}

static HRESULT STDMETHODCALLTYPE af__mf_cb_params(IMFAsyncCallback *pT, DWORD *pF, DWORD *pQ)
{ (void)pT; *pF = 0u; *pQ = MFASYNC_CALLBACK_QUEUE_MULTITHREADED; return S_OK; }

static void af__mf_cb_fail(dm_io af__mf_cb_st *pstCb, dm_in const char *pcStep, dm_in HRESULT hr)
{
  if (atomic_load(&pstCb->bClosing)) { return; }
  DM_LOG_WARN("mf async %s failed hr=0x%08lx", pcStep, (unsigned long)hr);
  atomic_store(&pstCb->bFatalErr, DM_TRUE);
  (void)SetEvent(pstCb->hInEv); (void)SetEvent(pstCb->hOutEv);
}

static HRESULT STDMETHODCALLTYPE af__mf_cb_invoke(IMFAsyncCallback *pT, IMFAsyncResult *pRes)
{
  af__mf_cb_st *pstCb = (af__mf_cb_st *)(void *)pT;
  IUnknown *pSt = NULL; IMFMediaEventGenerator *pGen = NULL;
  IMFMediaEvent *pEv = NULL; MediaEventType eT = MEUnknown; HRESULT hr = S_OK;

  if (FAILED(IMFAsyncResult_GetState(pRes, &pSt)) || (NULL == pSt)) { return S_OK; }
  pGen = (IMFMediaEventGenerator *)pSt;
  hr = IMFMediaEventGenerator_EndGetEvent(pGen, pRes, &pEv);
  if (FAILED(hr) || (NULL == pEv))
  { af__mf_cb_fail(pstCb, "EndGetEvent", FAILED(hr) ? hr : E_POINTER); IUnknown_Release(pSt); return S_OK; }
  hr = IMFMediaEvent_GetType(pEv, &eT);
  if (FAILED(hr)) { DM_LOG_WARN("mf async GetType failed hr=0x%08lx", (unsigned long)hr); }
  else if (METransformNeedInput == eT) { atomic_fetch_add(&pstCb->u32NeedInput, 1u); (void)SetEvent(pstCb->hInEv); }
  else if (METransformHaveOutput == eT) { atomic_fetch_add(&pstCb->u32HaveOutput, 1u); (void)SetEvent(pstCb->hOutEv); }
  else if (MEError == eT) { af__mf_cb_fail(pstCb, "MEError", E_FAIL); }
  IMFMediaEvent_Release(pEv);
  if (!atomic_load(&pstCb->bClosing))
  {
    hr = IMFMediaEventGenerator_BeginGetEvent(pGen, pT, pSt);
    if (FAILED(hr)) { af__mf_cb_fail(pstCb, "BeginGetEvent", hr); }
  }
  IUnknown_Release(pSt);
  return S_OK;
}

static const IMFAsyncCallbackVtbl g_stAfMfCbVtbl = {
    af__mf_cb_qi, af__mf_cb_addref, af__mf_cb_release, af__mf_cb_params, af__mf_cb_invoke};

/* ============================ 码控、QP 能力探活与媒体类型配置 ============================ */

static HRESULT af__mf_set_ui4(dm_io ICodecAPI *pApi, dm_in const GUID *pKey, dm_in uint32 u32Val)
{
  VARIANT stV;
  if (NULL == pApi) { return E_POINTER; }
  VariantInit(&stV); stV.vt = VT_UI4; stV.ulVal = (ULONG)u32Val;
  return ICodecAPI_SetValue(pApi, pKey, &stV);
}

static void af__mf_set_ui8(dm_io ICodecAPI *pApi, dm_in const GUID *pKey, dm_in uint64 u64Val)
{
  VARIANT stV;
  if (NULL == pApi) { return; }
  VariantInit(&stV); stV.vt = VT_UI8; stV.ullVal = (ULONGLONG)u64Val;
  (void)ICodecAPI_SetValue(pApi, pKey, &stV);
}

static uint32 af__mf_wired_cap(dm_in uint32 u32BaseCap)
{
  uint64 u64Boost = ((uint64)u32BaseCap * 140ULL) / 100ULL;
  return (u64Boost > (uint64)AF_WIN_MF_ABS_MAX_BPS) ? AF_WIN_MF_ABS_MAX_BPS : (uint32)u64Boost;
}

static uint32 af__mf_calc_max_bps(dm_in uint32 u32BaseBps, dm_in uint32 u32MaxCap)
{
  uint64 u64Peak = ((uint64)u32BaseBps * 3ULL) / 2ULL;
  uint64 u64Lim = (u32MaxCap > 0u) ? (uint64)u32MaxCap : (uint64)AF_WIN_MF_ABS_MAX_BPS;
  if (u64Lim > (uint64)AF_WIN_MF_ABS_MAX_BPS) { u64Lim = (uint64)AF_WIN_MF_ABS_MAX_BPS; }
  return (u64Peak > u64Lim) ? (uint32)u64Lim : (uint32)u64Peak;
}

static uint32 af__mf_clamp_norm_qp(dm_in uint32 u32DriverDefaultQp)
{ return ((u32DriverDefaultQp >= 20u) && (u32DriverDefaultQp < AF_WIN_MF_NORM_MAX_QP)) ? u32DriverDefaultQp : AF_WIN_MF_NORM_MAX_QP; }

static void af__mf_init_bitrate_bounds(dm_io af_win_mf_enc_st *pstEnc, dm_in const af_win_mf_cfg_st *pstCfg)
{
  bool_t bHigh = (pstEnc->u16Fps > 60u) ? DM_TRUE : DM_FALSE;
  uint32 u32ProfInit = (bHigh && pstEnc->bEff444) ? 26000000u : ((bHigh || pstEnc->bEff444) ? 18000000u : AF_WIN_DEFAULT_BPS);
  uint32 u32ProfMax = (bHigh && pstEnc->bEff444) ? 34000000u : ((bHigh || pstEnc->bEff444) ? 24000000u : 16000000u);
  uint32 u32Max = (pstCfg->u32MaxBps > u32ProfMax) ? pstCfg->u32MaxBps : u32ProfMax;
  uint32 u32Base = (0u != pstCfg->u32AvgBps) ? pstCfg->u32AvgBps : u32ProfInit;

  if ((10000000u == pstCfg->u32AvgBps) && (15000000u == pstCfg->u32MaxBps)) { u32Base = u32ProfInit; }
  if ((28000000u == pstCfg->u32AvgBps) && (35000000u == pstCfg->u32MaxBps)) { u32Base = u32ProfInit; u32Max = u32ProfMax; }
  if (u32Max > AF_WIN_MF_ABS_MAX_BPS) { u32Max = AF_WIN_MF_ABS_MAX_BPS; }
  if (u32Max < AF_WIN_MF_MIN_BPS) { u32Max = AF_WIN_MF_MIN_BPS; }
  if (u32Base < AF_WIN_MF_MIN_BPS) { u32Base = AF_WIN_MF_MIN_BPS; }
  if (u32Base > u32Max) { u32Base = u32Max; }
  pstEnc->u32MaxBps = u32Max;
  pstEnc->u32BaseAvgBps = u32Base;
}

static void af__mf_probe_codec_caps(dm_io af_win_mf_enc_st *pstEnc)
{
  ICodecAPI *pApi = pstEnc->pCodecApi;

  pstEnc->u32NormMaxQp = AF_WIN_MF_NORM_MAX_QP;
  if (NULL == pApi) { return; }
  pstEnc->bSupMinQp = (S_OK == ICodecAPI_IsSupported(pApi, &CODECAPI_AVEncVideoMinQP)) ? DM_TRUE : DM_FALSE;
  pstEnc->bSupMaxQp = (S_OK == ICodecAPI_IsSupported(pApi, &CODECAPI_AVEncVideoMaxQP)) ? DM_TRUE : DM_FALSE;
  pstEnc->bSupQuality = (S_OK == ICodecAPI_IsSupported(pApi, &CODECAPI_AVEncCommonQuality)) ? DM_TRUE : DM_FALSE;
  pstEnc->bSupMeanBps = (S_OK == ICodecAPI_IsSupported(pApi, &CODECAPI_AVEncCommonMeanBitRate)) ? DM_TRUE : DM_FALSE;
  pstEnc->bSupMaxBps = (S_OK == ICodecAPI_IsSupported(pApi, &CODECAPI_AVEncCommonMaxBitRate)) ? DM_TRUE : DM_FALSE;
  pstEnc->bSupEncQp = (S_OK == ICodecAPI_IsSupported(pApi, &CODECAPI_AVEncVideoEncodeQP)) ? DM_TRUE : DM_FALSE;
  pstEnc->bUseCqp = ((!pstEnc->bSupMaxQp) && pstEnc->bSupEncQp) ? DM_TRUE : DM_FALSE;
  if (pstEnc->bSupMaxQp)
  {
    VARIANT stV; VariantInit(&stV);
    if (SUCCEEDED(ICodecAPI_GetValue(pApi, &CODECAPI_AVEncVideoMaxQP, &stV)) && (VT_UI4 == stV.vt))
    { pstEnc->u32NormMaxQp = af__mf_clamp_norm_qp((uint32)stV.ulVal); }
    (void)VariantClear(&stV);
  }
}

static void af__mf_apply_codec_api(dm_io af_win_mf_enc_st *pstEnc, dm_in uint16 u16Fps)
{
  ICodecAPI *pApi = pstEnc->pCodecApi;
  VARIANT stV;
  uint32 u32Bps = (0u != pstEnc->u32BaseAvgBps) ? pstEnc->u32BaseAvgBps : AF_WIN_DEFAULT_BPS;
  uint32 u32Cap = (0u != pstEnc->u32MaxBps) ? pstEnc->u32MaxBps : AF_WIN_MF_ABS_MAX_BPS;

  if (NULL == pApi) { return; }
  VariantInit(&stV); stV.vt = VT_BOOL; stV.boolVal = VARIANT_TRUE;
  if (FAILED(ICodecAPI_SetValue(pApi, &CODECAPI_AVLowLatencyMode, &stV))) { (void)af__mf_set_ui4(pApi, &CODECAPI_AVLowLatencyMode, 1u); }
  if (pstEnc->bUseCqp)
  {
    if (SUCCEEDED(af__mf_set_ui4(pApi, &CODECAPI_AVEncCommonRateControlMode, (uint32)eAVEncCommonRateControlMode_Quality)))
    { af__mf_set_ui8(pApi, &CODECAPI_AVEncVideoEncodeQP, af_win_mf_pack_qp(af_win_mf_cqp_for_bps(u32Bps))); }
    else { pstEnc->bUseCqp = DM_FALSE; }
  }
  if (!pstEnc->bUseCqp)
  {
    if (FAILED(af__mf_set_ui4(pApi, &CODECAPI_AVEncCommonRateControlMode, (uint32)eAVEncCommonRateControlMode_LowDelayVBR)) &&
        FAILED(af__mf_set_ui4(pApi, &CODECAPI_AVEncCommonRateControlMode, (uint32)eAVEncCommonRateControlMode_PeakConstrainedVBR)))
    { (void)af__mf_set_ui4(pApi, &CODECAPI_AVEncCommonRateControlMode, (uint32)eAVEncCommonRateControlMode_CBR); }
    (void)af__mf_set_ui4(pApi, &CODECAPI_AVEncCommonMeanBitRate, u32Bps);
    (void)af__mf_set_ui4(pApi, &CODECAPI_AVEncCommonMaxBitRate, af__mf_calc_max_bps(u32Bps, u32Cap));
    if (pstEnc->bSupMaxQp) { (void)af__mf_set_ui4(pApi, &CODECAPI_AVEncVideoMaxQP, pstEnc->u32NormMaxQp); }
    if (pstEnc->bSupQuality) { (void)af__mf_set_ui4(pApi, &CODECAPI_AVEncCommonQuality, AF_WIN_MF_NORM_QUALITY); }
  }
  (void)af__mf_set_ui4(pApi, &CODECAPI_AVEncMPVDefaultBPictureCount, 0u);
  (void)af__mf_set_ui4(pApi, &CODECAPI_AVEncMPVGOPSize, (uint32)u16Fps * 30u);
  (void)af__mf_set_ui4(pApi, &CODECAPI_AVEncCommonQualityVsSpeed, AF_WIN_MF_QUALITY_VS_SPEED);
}

static void af__mf_apply_sharp_state(dm_io af_win_mf_enc_st *pstEnc, dm_in bool_t bWantSharp)
{
  ICodecAPI *pApi = pstEnc->pCodecApi;

  pstEnc->bSharpQpActive = bWantSharp;
  if (NULL == pApi) { return; }
  if (pstEnc->bUseCqp)
  {
    uint32 u32Qp = bWantSharp ? AF_WIN_MF_SHARP_ENC_QP : af_win_mf_cqp_for_bps(pstEnc->u32BaseAvgBps);
    af__mf_set_ui8(pApi, &CODECAPI_AVEncVideoEncodeQP, af_win_mf_pack_qp(u32Qp));
    return;
  }
  if (bWantSharp)
  {
    uint64 u64Boost = (uint64)pstEnc->u32BaseAvgBps * 2ULL;
    uint32 u32Boost = (u64Boost > (uint64)AF_WIN_MF_ABS_MAX_BPS) ? AF_WIN_MF_ABS_MAX_BPS : (uint32)u64Boost;
    if (pstEnc->bSupMinQp) { (void)af__mf_set_ui4(pApi, &CODECAPI_AVEncVideoMinQP, 8u); }
    if (pstEnc->bSupMaxQp) { (void)af__mf_set_ui4(pApi, &CODECAPI_AVEncVideoMaxQP, 16u); }
    if (pstEnc->bSupQuality) { (void)af__mf_set_ui4(pApi, &CODECAPI_AVEncCommonQuality, 95u); }
    if (pstEnc->bSupMeanBps) { (void)af__mf_set_ui4(pApi, &CODECAPI_AVEncCommonMeanBitRate, u32Boost); }
    if (pstEnc->bSupMaxBps) { (void)af__mf_set_ui4(pApi, &CODECAPI_AVEncCommonMaxBitRate, u32Boost); }
  }
  else
  {
    uint32 u32EffCap = (pstEnc->u32BaseAvgBps > pstEnc->u32MaxBps) ? af__mf_wired_cap(pstEnc->u32MaxBps) : pstEnc->u32MaxBps;
    uint32 u32NormMax = af__mf_calc_max_bps(pstEnc->u32BaseAvgBps, u32EffCap);
    if (pstEnc->bSupMaxQp) { (void)af__mf_set_ui4(pApi, &CODECAPI_AVEncVideoMaxQP, pstEnc->u32NormMaxQp); }
    if (pstEnc->bSupQuality) { (void)af__mf_set_ui4(pApi, &CODECAPI_AVEncCommonQuality, AF_WIN_MF_NORM_QUALITY); }
    if (pstEnc->bSupMeanBps) { (void)af__mf_set_ui4(pApi, &CODECAPI_AVEncCommonMeanBitRate, pstEnc->u32BaseAvgBps); }
    if (pstEnc->bSupMaxBps) { (void)af__mf_set_ui4(pApi, &CODECAPI_AVEncCommonMaxBitRate, u32NormMax); }
  }
}

static HRESULT af__mf_make_vtype(dm_in const GUID *pSub, dm_in const af_win_mf_cfg_st *pstCfg,
                                 dm_in uint16 u16Fps, dm_out IMFMediaType **ppOut)
{
  HRESULT hr = MFCreateMediaType(ppOut);

  if (FAILED(hr)) { return hr; }
  (void)IMFMediaType_SetGUID(*ppOut, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
  (void)IMFMediaType_SetGUID(*ppOut, &MF_MT_SUBTYPE, pSub);
  (void)IMFMediaType_SetUINT32(*ppOut, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  (void)IMFMediaType_SetUINT64(*ppOut, &MF_MT_FRAME_SIZE, ((UINT64)pstCfg->u16EncW << 32) | pstCfg->u16EncH);
  (void)IMFMediaType_SetUINT64(*ppOut, &MF_MT_FRAME_RATE, ((UINT64)u16Fps << 32) | 1ULL);
  (void)IMFMediaType_SetUINT64(*ppOut, &MF_MT_PIXEL_ASPECT_RATIO, (1ULL << 32) | 1ULL);
  (void)IMFMediaType_SetUINT32(*ppOut, &MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
  return S_OK;
}

static HRESULT af__mf_set_types(dm_io IMFTransform *pMft, dm_in const af_win_mf_cfg_st *pstCfg,
                                dm_in bool_t bUse444, dm_in uint16 u16Fps)
{
  IMFMediaType *pOut = NULL, *pIn = NULL;
  HRESULT hr = af__mf_make_vtype(&MFVideoFormat_HEVC, pstCfg, u16Fps, &pOut);

  if (FAILED(hr)) { return hr; }
  (void)IMFMediaType_SetUINT32(pOut, &MF_MT_AVG_BITRATE,
                               (0u != pstCfg->u32AvgBps) ? pstCfg->u32AvgBps : AF_WIN_DEFAULT_BPS);
  (void)IMFMediaType_SetUINT32(pOut, &MF_MT_MPEG2_PROFILE,
                               bUse444 ? (UINT32)eAVEncH265VProfile_Main_444_8
                                       : (UINT32)eAVEncH265VProfile_Main_420_8);
  (void)IMFMediaType_SetUINT32(pOut, &MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
  (void)IMFMediaType_SetUINT32(pOut, &MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
  (void)IMFMediaType_SetUINT32(pOut, &MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
  hr = IMFTransform_SetOutputType(pMft, 0u, pOut, 0u);
  IMFMediaType_Release(pOut);
  if (FAILED(hr)) { return hr; }
  hr = af__mf_make_vtype(bUse444 ? &MFVideoFormat_AYUV : &MFVideoFormat_NV12, pstCfg, u16Fps, &pIn);
  if (FAILED(hr)) { return hr; }
  hr = IMFTransform_SetInputType(pMft, 0u, pIn, 0u);
  IMFMediaType_Release(pIn);
  return hr;
}

static HRESULT af__mf_try_types_fps(dm_io IMFTransform *pMft, dm_in const af_win_mf_cfg_st *pstCfg,
                                    dm_in bool_t bUse444, dm_io uint16 *pu16Fps)
{
  HRESULT hr = af__mf_set_types(pMft, pstCfg, bUse444, *pu16Fps);

  if (FAILED(hr) && (*pu16Fps > 60u))
  {
    DM_LOG_WARN("mf types failed at %ufps (444=%d hr=0x%08lx), retrying 60fps",
                (unsigned)(*pu16Fps), (int)bUse444, (unsigned long)hr);
    (void)IMFTransform_SetOutputType(pMft, 0u, NULL, 0u);
    (void)IMFTransform_SetInputType(pMft, 0u, NULL, 0u);
    *pu16Fps = 60u;
    hr = af__mf_set_types(pMft, pstCfg, bUse444, 60u);
  }
  return hr;
}

static HRESULT af__mf_activate_hw(dm_in LUID stLuid, dm_out IMFTransform **ppMft)
{
  MFT_REGISTER_TYPE_INFO stOut = {MFMediaType_Video, MFVideoFormat_HEVC};
  IMFActivate **ppAct = NULL;
  UINT32 u32Cnt = 0u, u32Pick = 0u, i = 0u;
  HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
                         NULL, &stOut, &ppAct, &u32Cnt);

  *ppMft = NULL;
  if (FAILED(hr) || (0u == u32Cnt) || (NULL == ppAct)) { return FAILED(hr) ? hr : MF_E_TOPO_CODEC_NOT_FOUND; }
  for (i = 0u; i < u32Cnt; i++)
  {
    UINT64 u64L = 0u;
    if (SUCCEEDED(IMFActivate_GetUINT64(ppAct[i], &MFT_ENUM_ADAPTER_LUID, &u64L)))
    {
      LUID stCur;
      memcpy(&stCur, &u64L, sizeof(stCur));
      if ((stCur.LowPart == stLuid.LowPart) && (stCur.HighPart == stLuid.HighPart)) { u32Pick = i; break; }
    }
  }
  hr = IMFActivate_ActivateObject(ppAct[u32Pick], &IID_IMFTransform, (void **)ppMft);
  for (i = 0u; i < u32Cnt; i++) { IMFActivate_Release(ppAct[i]); }
  CoTaskMemFree(ppAct);
  return hr;
}

static void af__mf_read_seq_hdr(dm_io af_win_mf_enc_st *pstEnc)
{
  IMFMediaType *pCur = NULL;
  uint8 au8Hdr[AF_WIN_HEVC_PS_MAX * 3u];
  UINT32 u32Got = 0u;

  if (SUCCEEDED(IMFTransform_GetOutputCurrentType(pstEnc->pMft, 0u, &pCur)) && (NULL != pCur))
  {
    if (SUCCEEDED(IMFMediaType_GetBlob(pCur, &MF_MT_MPEG_SEQUENCE_HEADER, au8Hdr, (UINT32)sizeof(au8Hdr), &u32Got)) && (u32Got > 0u))
    { (void)af_win_hevc_ps_feed_annexb(&pstEnc->stPs, au8Hdr, u32Got); }
    IMFMediaType_Release(pCur);
  }
}

void af_win_mf_close(dm_io af_win_mf_enc_st *pstEnc)
{
  IMFShutdown *pShut = NULL;

  if (NULL == pstEnc) { return; }
  if (NULL != pstEnc->pstCb) { atomic_store(&pstEnc->pstCb->bClosing, DM_TRUE); }
  if (NULL != pstEnc->pMft)
  {
    (void)IMFTransform_ProcessMessage(pstEnc->pMft, MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0u);
    (void)IMFTransform_ProcessMessage(pstEnc->pMft, MFT_MESSAGE_COMMAND_FLUSH, 0u);
    if (SUCCEEDED(IMFTransform_QueryInterface(pstEnc->pMft, &IID_IMFShutdown, (void **)&pShut)) && (NULL != pShut))
    { (void)IMFShutdown_Shutdown(pShut); IMFShutdown_Release(pShut); }
  }
  af_win_pipe_rel((void **)&pstEnc->pCodecApi); af_win_pipe_rel((void **)&pstEnc->pGen);
  af_win_pipe_rel((void **)&pstEnc->pMft); af_win_pipe_rel((void **)&pstEnc->pDxgiMgr);
  if (NULL != pstEnc->pstCb) { (void)af__mf_cb_release((IMFAsyncCallback *)(void *)pstEnc->pstCb); }
  if (pstEnc->bMtxInit) { DeleteCriticalSection(&pstEnc->stMftMtx); }
  dm_free_tag(pstEnc);
}

static HRESULT af__mf_configure(dm_io af_win_mf_enc_st *pstEnc, dm_in const af_win_mf_cfg_st *pstCfg)
{
  IMFAttributes *pAttr = NULL;
  UINT32 u32Async = 0u; UINT u32Tok = 0u;
  uint16 u16ReqFps = pstEnc->u16Fps, u16EffFps = u16ReqFps;
  bool_t bTry444 = (pstCfg->bTry444 && (!pstCfg->bForce420)) ? DM_TRUE : DM_FALSE;
  HRESULT hr = af__mf_activate_hw(pstCfg->stAdapterLuid, &pstEnc->pMft);

  if (FAILED(hr)) { return hr; }
  if (SUCCEEDED(IMFTransform_GetAttributes(pstEnc->pMft, &pAttr)) && (NULL != pAttr))
  {
    (void)IMFAttributes_SetUINT32(pAttr, &MF_LOW_LATENCY, TRUE);
    if (SUCCEEDED(IMFAttributes_GetUINT32(pAttr, &MF_TRANSFORM_ASYNC, &u32Async)) && (0u != u32Async))
    {
      hr = IMFAttributes_SetUINT32(pAttr, &MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
      if (SUCCEEDED(hr))
      {
        hr = IMFTransform_QueryInterface(pstEnc->pMft, &IID_IMFMediaEventGenerator, (void **)&pstEnc->pGen);
        pstEnc->bIsAsync = SUCCEEDED(hr) ? DM_TRUE : DM_FALSE;
      }
    }
    IMFAttributes_Release(pAttr);
  }
  if (SUCCEEDED(hr)) { hr = MFCreateDXGIDeviceManager(&u32Tok, &pstEnc->pDxgiMgr); }
  if (SUCCEEDED(hr)) { hr = IMFDXGIDeviceManager_ResetDevice(pstEnc->pDxgiMgr, (IUnknown *)pstCfg->pD3dDev, u32Tok); }
  if (FAILED(hr)) { return hr; }
  (void)IMFTransform_ProcessMessage(pstEnc->pMft, MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)pstEnc->pDxgiMgr);
  (void)IMFTransform_QueryInterface(pstEnc->pMft, &IID_ICodecAPI, (void **)&pstEnc->pCodecApi);
  af__mf_probe_codec_caps(pstEnc);
  af__mf_init_bitrate_bounds(pstEnc, pstCfg);
  af__mf_apply_codec_api(pstEnc, u16EffFps);
  hr = af__mf_try_types_fps(pstEnc->pMft, pstCfg, bTry444, &u16EffFps);
  if (FAILED(hr) && bTry444)
  {
    (void)IMFTransform_SetOutputType(pstEnc->pMft, 0u, NULL, 0u);
    (void)IMFTransform_SetInputType(pstEnc->pMft, 0u, NULL, 0u);
    bTry444 = DM_FALSE; u16EffFps = u16ReqFps;
    hr = af__mf_try_types_fps(pstEnc->pMft, pstCfg, DM_FALSE, &u16EffFps);
  }
  if (SUCCEEDED(hr))
  {
    pstEnc->bEff444 = bTry444; pstEnc->u16Fps = u16EffFps;
    af__mf_init_bitrate_bounds(pstEnc, pstCfg); af__mf_apply_codec_api(pstEnc, pstEnc->u16Fps);
  }
  return hr;
}

int af_win_mf_open(dm_in const af_win_mf_cfg_st *pstCfg, dm_out af_win_mf_enc_st **ppOut, dm_out bool_t *pbEff444)
{
  af_win_mf_enc_st *pstEnc = NULL;
  HRESULT hr = S_OK;

  if ((NULL == pstCfg) || (NULL == pstCfg->pD3dDev) || (NULL == ppOut) || (NULL == pbEff444)) { return DM_INVALID; }
  *ppOut = NULL; *pbEff444 = DM_FALSE;
  pstEnc = (af_win_mf_enc_st *)dm_malloc_tag(sizeof(*pstEnc), AF_TAG_STREAM);
  if (NULL == pstEnc) { return DM_ALLOC; }
  memset(pstEnc, 0, sizeof(*pstEnc));
  InitializeCriticalSection(&pstEnc->stMftMtx);
  pstEnc->bMtxInit = DM_TRUE; pstEnc->u16EncW = pstCfg->u16EncW; pstEnc->u16EncH = pstCfg->u16EncH;
  pstEnc->u16Fps = (0u != pstCfg->u16Fps) ? pstCfg->u16Fps : 60u;
  hr = af__mf_configure(pstEnc, pstCfg);
  if (SUCCEEDED(hr) && pstEnc->bIsAsync)
  {
    pstEnc->pstCb = (af__mf_cb_st *)dm_malloc_tag(sizeof(*pstEnc->pstCb), AF_TAG_STREAM);
    if (NULL == pstEnc->pstCb) { hr = E_OUTOFMEMORY; }
    else
    {
      memset(pstEnc->pstCb, 0, sizeof(*pstEnc->pstCb));
      pstEnc->pstCb->lpVtbl = &g_stAfMfCbVtbl; atomic_store(&pstEnc->pstCb->lRef, 1);
      pstEnc->pstCb->hInEv = CreateEventW(NULL, FALSE, FALSE, NULL);
      pstEnc->pstCb->hOutEv = CreateEventW(NULL, FALSE, FALSE, NULL);
      hr = ((NULL != pstEnc->pstCb->hInEv) && (NULL != pstEnc->pstCb->hOutEv)) ? S_OK : E_FAIL;
    }
  }
  if (SUCCEEDED(hr)) { af__mf_read_seq_hdr(pstEnc); hr = IMFTransform_ProcessMessage(pstEnc->pMft, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0u); }
  if (SUCCEEDED(hr)) { hr = IMFTransform_ProcessMessage(pstEnc->pMft, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0u); }
  if (SUCCEEDED(hr) && pstEnc->bIsAsync)
  { hr = IMFMediaEventGenerator_BeginGetEvent(pstEnc->pGen, (IMFAsyncCallback *)(void *)pstEnc->pstCb, (IUnknown *)pstEnc->pGen); }
  if (FAILED(hr)) { DM_LOG_WARN("mf open failed hr=0x%08lx", (unsigned long)hr); af_win_mf_close(pstEnc); return DM_FAILD; }
  DM_LOG_INFO("mf enc open %ux%u@%ufps 444=%d cqp=%d maxqp=%d encqp=%d bps=%u",
              (unsigned)pstEnc->u16EncW, (unsigned)pstEnc->u16EncH, (unsigned)pstEnc->u16Fps,
              (int)pstEnc->bEff444, (int)pstEnc->bUseCqp, (int)pstEnc->bSupMaxQp,
              (int)pstEnc->bSupEncQp, (unsigned)pstEnc->u32BaseAvgBps);
  *pbEff444 = pstEnc->bEff444; *ppOut = pstEnc;
  return DM_SUCCESS;
}

/* ============================ 帧提交与排空输出 ============================ */

HANDLE af_win_mf_in_event(dm_in const af_win_mf_enc_st *pstEnc)
{ return ((NULL != pstEnc) && (NULL != pstEnc->pstCb)) ? pstEnc->pstCb->hInEv : NULL; }

HANDLE af_win_mf_out_event(dm_in const af_win_mf_enc_st *pstEnc)
{ return ((NULL != pstEnc) && (NULL != pstEnc->pstCb)) ? pstEnc->pstCb->hOutEv : NULL; }

static void af__mf_mark_fatal(dm_io af_win_mf_enc_st *pstEnc)
{ atomic_store(&pstEnc->bFatalErr, DM_TRUE); if (NULL != pstEnc->pstCb) { atomic_store(&pstEnc->pstCb->bFatalErr, DM_TRUE); } }

bool_t af_win_mf_is_fatal(dm_in const af_win_mf_enc_st *pstEnc)
{
  if (NULL == pstEnc) { return DM_FALSE; }
  if (atomic_load(&pstEnc->bFatalErr)) { return DM_TRUE; }
  return ((NULL != pstEnc->pstCb) && atomic_load(&pstEnc->pstCb->bFatalErr)) ? DM_TRUE : DM_FALSE;
}

void af_win_mf_get_stats(dm_in const af_win_mf_enc_st *pstEnc, dm_out uint64 *pu64IdrOut,
                         dm_out uint64 *pu64IdrMiss)
{
  if (NULL != pu64IdrOut)
  {
    *pu64IdrOut = (NULL != pstEnc) ? atomic_load(&pstEnc->u64IdrOut) : 0ULL;
  }
  if (NULL != pu64IdrMiss)
  {
    *pu64IdrMiss = (NULL != pstEnc) ? atomic_load(&pstEnc->u64IdrMiss) : 0ULL;
  }
}

void af_win_mf_set_bitrate(dm_io af_win_mf_enc_st *pstEnc, dm_in uint32 u32AvgBps)
{
  uint32 u32Cap = 0u, u32EffCap = 0u, u32Bps = 0u;

  if (NULL == pstEnc) { return; }
  EnterCriticalSection(&pstEnc->stMftMtx);
  u32Cap = (0u != pstEnc->u32MaxBps) ? pstEnc->u32MaxBps : AF_WIN_DEFAULT_BPS;
  u32EffCap = (u32AvgBps > u32Cap) ? af__mf_wired_cap(u32Cap) : u32Cap;
  u32Bps = (u32AvgBps < AF_WIN_MF_MIN_BPS) ? AF_WIN_MF_MIN_BPS : ((u32AvgBps > u32EffCap) ? u32EffCap : u32AvgBps);
  pstEnc->u32BaseAvgBps = u32Bps;
  if ((NULL != pstEnc->pCodecApi) && (!pstEnc->bSharpQpActive))
  {
    if (pstEnc->bUseCqp)
    { af__mf_set_ui8(pstEnc->pCodecApi, &CODECAPI_AVEncVideoEncodeQP, af_win_mf_pack_qp(af_win_mf_cqp_for_bps(u32Bps))); }
    else
    {
      (void)af__mf_set_ui4(pstEnc->pCodecApi, &CODECAPI_AVEncCommonMeanBitRate, u32Bps);
      (void)af__mf_set_ui4(pstEnc->pCodecApi, &CODECAPI_AVEncCommonMaxBitRate, af__mf_calc_max_bps(u32Bps, u32EffCap));
    }
  }
  LeaveCriticalSection(&pstEnc->stMftMtx);
}

int af_win_mf_submit(dm_io af_win_mf_enc_st *pstEnc, dm_io ID3D11Texture2D *pTex,
                     dm_in uint64 u64CapUs, dm_in bool_t bForceKey, dm_in uint32 u32ExtraFlags)
{
  IMFMediaBuffer *pBuf = NULL; IMF2DBuffer *p2d = NULL; IMFSample *pSample = NULL;
  DWORD dwLen = 0u; HRESULT hr = S_OK; uint32 u32Prev = 0u; int iRc = DM_IO;
  bool_t bWantSharp =
      (0u != (u32ExtraFlags & (AF_VFLAG_IDLE_SHARP | AF_WIN_MF_FLAG_KEEP_SHARP))) ? DM_TRUE : DM_FALSE;
  bool_t bSharpKey = (0u != (u32ExtraFlags & AF_VFLAG_IDLE_SHARP)) ? DM_TRUE : DM_FALSE;
  uint32 u32WireFlags = u32ExtraFlags & (~AF_WIN_MF_FLAG_KEEP_SHARP);

  if ((NULL == pstEnc) || (NULL == pTex)) { return DM_INVALID; }
  if (af_win_mf_is_fatal(pstEnc)) { return DM_IO; }
  if (pstEnc->bIsAsync && (0u == atomic_load(&pstEnc->pstCb->u32NeedInput))) { return DM_BUSY; }
  hr = MFCreateDXGISurfaceBuffer(&IID_ID3D11Texture2D, (IUnknown *)pTex, 0u, FALSE, &pBuf);
  if (SUCCEEDED(hr) && SUCCEEDED(IMFMediaBuffer_QueryInterface(pBuf, &IID_IMF2DBuffer, (void **)&p2d)))
  {
    if (SUCCEEDED(IMF2DBuffer_GetContiguousLength(p2d, &dwLen))) { (void)IMFMediaBuffer_SetCurrentLength(pBuf, dwLen); }
    IMF2DBuffer_Release(p2d);
  }
  if (SUCCEEDED(hr)) { hr = MFCreateSample(&pSample); }
  if (FAILED(hr))
  {
    DM_LOG_WARN("mf submit sample prep failed hr=0x%08lx", (unsigned long)hr);
    af_win_pipe_rel((void **)&pSample); af_win_pipe_rel((void **)&pBuf);
    return DM_IO;
  }
  EnterCriticalSection(&pstEnc->stMftMtx);
  u32Prev = pstEnc->bIsAsync ? atomic_load(&pstEnc->pstCb->u32NeedInput) : 0u;
  if (pstEnc->bIsAsync && (0u == u32Prev)) { iRc = DM_BUSY; }
  else
  {
    LONGLONG i64Dur = 10000000LL / (LONGLONG)pstEnc->u16Fps;
    LONGLONG i64Pts = (LONGLONG)pstEnc->u64FrameIdx * i64Dur;
    bool_t bWantKey = (bForceKey || bSharpKey) ? DM_TRUE : DM_FALSE;
    if (bWantSharp != pstEnc->bSharpQpActive) { af__mf_apply_sharp_state(pstEnc, bWantSharp); }
    if (bWantKey && (NULL != pstEnc->pCodecApi)) { (void)af__mf_set_ui4(pstEnc->pCodecApi, &CODECAPI_AVEncVideoForceKeyFrame, 1u); }
    (void)IMFSample_AddBuffer(pSample, pBuf);
    (void)IMFSample_SetSampleTime(pSample, i64Pts);
    (void)IMFSample_SetSampleDuration(pSample, i64Dur);
    hr = IMFTransform_ProcessInput(pstEnc->pMft, 0u, pSample, 0u);
    iRc = af_win_mf_token_commit(pstEnc->bIsAsync ? &pstEnc->pstCb->u32NeedInput : NULL, u32Prev, hr);
    if (DM_SUCCESS == iRc)
    {
      af__mf_meta_st *pstM = &pstEnc->astMeta[pstEnc->u64FrameIdx % AF_WIN_MF_META_RING];
      pstM->i64Pts = i64Pts;
      pstM->u64CapUs = u64CapUs;
      pstM->u32ExtraFlags = u32WireFlags;
      pstM->bWantIdr = bWantKey;
      pstM->bUsed = DM_TRUE;
      ++pstEnc->u64FrameIdx;
    }
    else if (DM_IO == iRc) { DM_LOG_WARN("mf ProcessInput failed hr=0x%08lx", (unsigned long)hr); af__mf_mark_fatal(pstEnc); }
  }
  LeaveCriticalSection(&pstEnc->stMftMtx);
  af_win_pipe_rel((void **)&pSample); af_win_pipe_rel((void **)&pBuf);
  return iRc;
}

int af_win_mf_flush(dm_io af_win_mf_enc_st *pstEnc)
{
  af__mf_cb_st *pstCb = ((NULL != pstEnc) && pstEnc->bIsAsync) ? pstEnc->pstCb : NULL;
  HRESULT hr = S_OK;
  if ((NULL == pstEnc) || (NULL == pstEnc->pMft)) { return DM_INVALID; }
  if (af_win_mf_is_fatal(pstEnc)) { return DM_IO; }
  EnterCriticalSection(&pstEnc->stMftMtx);
  if (NULL != pstCb)
  {
    atomic_store(&pstCb->u32NeedInput, 0u);
    (void)ResetEvent(pstCb->hInEv);
  }
  memset(pstEnc->astMeta, 0, sizeof(pstEnc->astMeta));
  if (pstEnc->bSharpQpActive) { af__mf_apply_sharp_state(pstEnc, DM_FALSE); }
  hr = IMFTransform_ProcessMessage(pstEnc->pMft, MFT_MESSAGE_COMMAND_FLUSH, 0u);
  if (SUCCEEDED(hr) && (NULL != pstCb))
  {
    atomic_store(&pstCb->u32HaveOutput, 0u);
    (void)ResetEvent(pstCb->hOutEv);
  }
  if (SUCCEEDED(hr)) { hr = IMFTransform_ProcessMessage(pstEnc->pMft, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0u); }
  LeaveCriticalSection(&pstEnc->stMftMtx);
  if (FAILED(hr))
  {
    DM_LOG_WARN("mf flush failed hr=0x%08lx", (unsigned long)hr);
    return DM_IO;
  }
  if (NULL != pstCb)
  {
    if (0u == atomic_load(&pstCb->u32NeedInput)) { (void)WaitForSingleObject(pstCb->hInEv, 200u); }
    if (af_win_mf_is_fatal(pstEnc) || (0u == atomic_load(&pstCb->u32NeedInput)))
    {
      DM_LOG_WARN("mf flush async input token not restored");
      return DM_TIMEOUT;
    }
  }
  return DM_SUCCESS;
}

static bool_t af__mf_extract_sample(dm_io af_win_mf_enc_st *pstEnc, dm_io IMFSample *pSample,
                                    dm_out af_win_hevc_conv_out_st *pstOut, dm_out uint64 *pu64CapUs)
{
  IMFMediaBuffer *pBuf = NULL;
  BYTE *pu8Raw = NULL;
  DWORD dwLen = 0u;
  UINT32 u32Clean = 0u;
  UINT32 u32Extra = 0u;
  UINT32 i = 0u;
  LONGLONG i64Pts = 0;
  bool_t bWantIdr = DM_FALSE;
  bool_t bOk = DM_FALSE;

  memset(pstOut, 0, sizeof(*pstOut));
  *pu64CapUs = dm_hrtime() / 1000ULL;
  if (FAILED(IMFSample_ConvertToContiguousBuffer(pSample, &pBuf)) || (NULL == pBuf)) { return DM_FALSE; }
  (void)IMFSample_GetUINT32(pSample, &MFSampleExtension_CleanPoint, &u32Clean);
  if (SUCCEEDED(IMFSample_GetSampleTime(pSample, &i64Pts)))
  {
    for (i = 0u; i < AF_WIN_MF_META_RING; i++)
    {
      if (pstEnc->astMeta[i].bUsed && (pstEnc->astMeta[i].i64Pts == i64Pts))
      {
        *pu64CapUs = pstEnc->astMeta[i].u64CapUs;
        u32Extra = pstEnc->astMeta[i].u32ExtraFlags;
        bWantIdr = pstEnc->astMeta[i].bWantIdr;
        pstEnc->astMeta[i].bUsed = DM_FALSE;
        break;
      }
    }
  }
  if (SUCCEEDED(IMFMediaBuffer_Lock(pBuf, &pu8Raw, NULL, &dwLen)) && (dwLen > 0u))
  {
    af_win_hevc_conv_in_st stIn = {pu8Raw, dwLen, pstEnc->u16EncW, pstEnc->u16EncH,
                                   (0u != u32Clean) ? DM_TRUE : DM_FALSE, pstEnc->bEff444, u32Extra};
    bOk = (DM_SUCCESS == af_win_hevc_convert_annexb(&pstEnc->stPs, &stIn, pstOut)) ? DM_TRUE : DM_FALSE;
    (void)IMFMediaBuffer_Unlock(pBuf);
  }
  if (bOk)
  {
    af_win_mf_record_idr_outcome(bWantIdr, pstOut->u32FrameFlags, &pstEnc->u64IdrOut,
                                 &pstEnc->u64IdrMiss, &pstEnc->u64IdrMissWarnMs);
  }
  IMFMediaBuffer_Release(pBuf);
  return bOk;
}

static IMFSample *af__mf_prepare_out_sample(dm_io IMFTransform *pMft)
{
  MFT_OUTPUT_STREAM_INFO stI; IMFSample *pAlloc = NULL; IMFMediaBuffer *pMem = NULL;

  memset(&stI, 0, sizeof(stI));
  (void)IMFTransform_GetOutputStreamInfo(pMft, 0u, &stI);
  if (0u != (stI.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) { return NULL; }
  if (SUCCEEDED(MFCreateSample(&pAlloc)) &&
      SUCCEEDED(MFCreateMemoryBuffer((stI.cbSize > 0u) ? stI.cbSize : (256u * 1024u), &pMem)))
  { (void)IMFSample_AddBuffer(pAlloc, pMem); }
  af_win_pipe_rel((void **)&pMem);
  return pAlloc;
}

static HRESULT af__mf_apply_stream_change(dm_io af_win_mf_enc_st *pstEnc)
{
  IMFMediaType *pNew = NULL;
  HRESULT hr = IMFTransform_GetOutputAvailableType(pstEnc->pMft, 0u, 0u, &pNew);
  if (FAILED(hr) || (NULL == pNew)) { return FAILED(hr) ? hr : E_FAIL; }
  hr = IMFTransform_SetOutputType(pstEnc->pMft, 0u, pNew, 0u);
  IMFMediaType_Release(pNew);
  if (SUCCEEDED(hr)) { af__mf_read_seq_hdr(pstEnc); }
  return hr;
}

int af_win_mf_drain(dm_io af_win_mf_enc_st *pstEnc, dm_in af_plat_vid_frame_cb pfOnFrame,
                    dm_in uint64 u64Gen, dm_io void *pvUser)
{
  int iEmit = 0; uint32 u32ChgRetry = 0u; bool_t bSkipTok = DM_FALSE;

  if ((NULL == pstEnc) || (NULL == pfOnFrame)) { return DM_INVALID; }
  if (af_win_mf_is_fatal(pstEnc)) { return DM_IO; }
  while (DM_TRUE)
  {
    MFT_OUTPUT_DATA_BUFFER stB = {0};
    af_win_hevc_conv_out_st stOut = {0};
    uint64 u64CapUs = 0u; DWORD dwSt = 0u; HRESULT hr = S_OK; bool_t bEmit = DM_FALSE;
    EnterCriticalSection(&pstEnc->stMftMtx);
    if (pstEnc->bIsAsync && (!bSkipTok))
    {
      if (0u == atomic_load(&pstEnc->pstCb->u32HaveOutput))
      {
        LeaveCriticalSection(&pstEnc->stMftMtx);
        break;
      }
      atomic_fetch_sub(&pstEnc->pstCb->u32HaveOutput, 1u);
    }
    bSkipTok = DM_FALSE;
    stB.pSample = af__mf_prepare_out_sample(pstEnc->pMft);
    hr = IMFTransform_ProcessOutput(pstEnc->pMft, 0u, 1u, &stB, &dwSt);
    if (MF_E_TRANSFORM_STREAM_CHANGE == hr)
    {
      HRESULT hrChg = af__mf_apply_stream_change(pstEnc);
      if (FAILED(hrChg)) { DM_LOG_WARN("mf drain stream change failed hr=0x%08lx", (unsigned long)hrChg); hr = hrChg; }
    }
    else if (SUCCEEDED(hr) && (NULL != stB.pSample)) { bEmit = af__mf_extract_sample(pstEnc, stB.pSample, &stOut, &u64CapUs); }
    LeaveCriticalSection(&pstEnc->stMftMtx);
    af_win_pipe_rel((void **)&stB.pEvents); af_win_pipe_rel((void **)&stB.pSample);
    if (MF_E_TRANSFORM_STREAM_CHANGE == hr)
    {
      if (++u32ChgRetry <= 2u) { bSkipTok = DM_TRUE; continue; }
      DM_LOG_WARN("mf drain stream change retry exceeded"); af__mf_mark_fatal(pstEnc); return DM_IO;
    }
    u32ChgRetry = 0u;
    if (bEmit) { af_win_mf_emit_out(&stOut, u64Gen, u64CapUs, pfOnFrame, pvUser); iEmit++; }
    if (MF_E_TRANSFORM_NEED_MORE_INPUT == hr) { break; }
    if (FAILED(hr))
    { DM_LOG_WARN("mf ProcessOutput failed hr=0x%08lx", (unsigned long)hr); af__mf_mark_fatal(pstEnc); return DM_IO; }
  }
  return af_win_mf_is_fatal(pstEnc) ? DM_IO : iEmit;
}

uint32 af_win_mf_test_calc_peak_bps(dm_in uint32 u32BaseBps, dm_in uint16 u16Fps,
                                    dm_in bool_t b444, dm_in uint32 u32ReqMaxBps)
{
  af_win_mf_enc_st stEnc = {.u16Fps = u16Fps, .bEff444 = b444};
  af_win_mf_cfg_st stCfg = {.u32AvgBps = u32BaseBps, .u32MaxBps = u32ReqMaxBps};
  af__mf_init_bitrate_bounds(&stEnc, &stCfg);
  return af__mf_calc_max_bps(stEnc.u32BaseAvgBps, stEnc.u32MaxBps);
}

uint32 af_win_mf_test_clamp_norm_qp(dm_in uint32 u32DriverDefaultQp) { return af__mf_clamp_norm_qp(u32DriverDefaultQp); }

void af_win_mf_test_set_bitrate(dm_in uint16 u16Fps, dm_in bool_t b444, dm_in uint32 u32SetBps,
                                dm_out uint32 *pu32OutMean, dm_out uint32 *pu32OutMax)
{
  af_win_mf_enc_st stEnc = {.u16Fps = u16Fps, .bEff444 = b444};
  af_win_mf_cfg_st stCfg = {0};
  uint32 u32EffCap = 0u;
  af__mf_init_bitrate_bounds(&stEnc, &stCfg);
  InitializeCriticalSection(&stEnc.stMftMtx);
  af_win_mf_set_bitrate(&stEnc, u32SetBps);
  DeleteCriticalSection(&stEnc.stMftMtx);
  u32EffCap = (stEnc.u32BaseAvgBps > stEnc.u32MaxBps) ? af__mf_wired_cap(stEnc.u32MaxBps) : stEnc.u32MaxBps;
  if (NULL != pu32OutMean) { *pu32OutMean = stEnc.u32BaseAvgBps; }
  if (NULL != pu32OutMax) { *pu32OutMax = af__mf_calc_max_bps(stEnc.u32BaseAvgBps, u32EffCap); }
}
