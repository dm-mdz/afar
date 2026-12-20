/**
 * @file    af_vw_win_gfx_mft.c
 * @brief   Windows 控端 Media Foundation HEVC MFT 能力探测、异步回调、输出协商与排空管线。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "vw_win_gfx"

#include "af_vw_win_gfx_internal.h"

#include <stdio.h>
#include <string.h>

static const GUID kAfIidCodecApi = {0x901db4c7u, 0x31ceu, 0x41a2u, {0x85u, 0xdcu, 0x8fu, 0xa0u, 0xbfu, 0x41u, 0xb8u, 0xdau}};
static const GUID kAfCodecApiLowLatency = {0x9c27891au, 0xed7au, 0x40e1u, {0x88u, 0xe8u, 0xb2u, 0x27u, 0x27u, 0xa0u, 0x24u, 0xeeu}};

typedef struct af__cand_res {
  char acName[96];
  HRESULT hrLast;
} af__cand_res_st;

/* ---- 1. MF 异步 MFT 回调对象（MTA 安全，持有独立重复事件句柄） ---- */

static HRESULT STDMETHODCALLTYPE af__dec_cb_qi(IMFAsyncCallback *pT, REFIID r, void **pp) {
  if (NULL == pp) { return E_POINTER; }
  if (IsEqualIID(r, &IID_IUnknown) || IsEqualIID(r, &IID_IMFAsyncCallback)) {
    *pp = pT;
    IMFAsyncCallback_AddRef(pT);
    return S_OK;
  }
  *pp = NULL;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE af__dec_cb_addref(IMFAsyncCallback *pT) {
  return (ULONG)(atomic_fetch_add(&((af_vw_dec_async_cb_st *)(void *)pT)->lRef, 1) + 1);
}

static ULONG STDMETHODCALLTYPE af__dec_cb_release(IMFAsyncCallback *pT) {
  af_vw_dec_async_cb_st *pstCb = (af_vw_dec_async_cb_st *)(void *)pT;
  LONG lRem = atomic_fetch_sub(&pstCb->lRef, 1) - 1;
  if (0 == lRem) {
    if (NULL != pstCb->hWakeDup) { (void)CloseHandle(pstCb->hWakeDup); }
    dm_free_tag(pstCb);
  }
  return (ULONG)lRem;
}

static HRESULT STDMETHODCALLTYPE af__dec_cb_params(IMFAsyncCallback *pT, DWORD *pF, DWORD *pQ) {
  (void)pT;
  *pF = 0u;
  *pQ = MFASYNC_CALLBACK_QUEUE_MULTITHREADED;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE af__dec_cb_invoke(IMFAsyncCallback *pT, IMFAsyncResult *pRes) {
  af_vw_dec_async_cb_st *pstCb = (af_vw_dec_async_cb_st *)(void *)pT;
  IUnknown *pSt = NULL;
  IMFMediaEventGenerator *pGen = NULL;
  IMFMediaEvent *pEv = NULL;
  MediaEventType eT = MEUnknown;
  HRESULT hr = S_OK;

  if (FAILED(IMFAsyncResult_GetState(pRes, &pSt)) || (NULL == pSt)) { return S_OK; }
  pGen = (IMFMediaEventGenerator *)pSt;
  hr = IMFMediaEventGenerator_EndGetEvent(pGen, pRes, &pEv);
  if (FAILED(hr) || (NULL == pEv)) {
    if (!atomic_load_explicit(&pstCb->abClosing, memory_order_acquire)) {
      atomic_store_explicit(&pstCb->abFatal, DM_TRUE, memory_order_release);
      if (NULL != pstCb->hWakeDup) { (void)SetEvent(pstCb->hWakeDup); }
    }
    IUnknown_Release(pSt);
    return S_OK;
  }
  if (SUCCEEDED(IMFMediaEvent_GetType(pEv, &eT))) {
    if (METransformNeedInput == eT) {
      (void)atomic_fetch_add_explicit(&pstCb->a32NeedInput, 1u, memory_order_acq_rel);
      if (NULL != pstCb->hWakeDup) { (void)SetEvent(pstCb->hWakeDup); }
    } else if (METransformHaveOutput == eT) {
      (void)atomic_fetch_add_explicit(&pstCb->a32HaveOutput, 1u, memory_order_acq_rel);
      if (NULL != pstCb->hWakeDup) { (void)SetEvent(pstCb->hWakeDup); }
    } else if (MEError == eT) {
      atomic_store_explicit(&pstCb->abFatal, DM_TRUE, memory_order_release);
      if (NULL != pstCb->hWakeDup) { (void)SetEvent(pstCb->hWakeDup); }
    }
  }
  IMFMediaEvent_Release(pEv);
  if (!atomic_load_explicit(&pstCb->abClosing, memory_order_acquire)) {
    if (FAILED(IMFMediaEventGenerator_BeginGetEvent(pGen, pT, pSt))) {
      atomic_store_explicit(&pstCb->abFatal, DM_TRUE, memory_order_release);
      if (NULL != pstCb->hWakeDup) { (void)SetEvent(pstCb->hWakeDup); }
    }
  }
  IUnknown_Release(pSt);
  return S_OK;
}

static const IMFAsyncCallbackVtbl g_stDecAsyncVtbl = {
    af__dec_cb_qi, af__dec_cb_addref, af__dec_cb_release, af__dec_cb_params, af__dec_cb_invoke};

/* ---- 2. MF HEVC 解码器通用枚举、低延迟属性与 4:2:0/4:4:4 能力探测 ---- */

static HRESULT af__set_mft_video_type(dm_io IMFTransform *pMft, dm_in bool_t bOut,
                                      dm_in const GUID *pSub, dm_in uint16 u16W, dm_in uint16 u16H) {
  IMFMediaType *pMt = NULL;
  HRESULT hr = MFCreateMediaType(&pMt);
  if (FAILED(hr) || (NULL == pMt)) { return hr; }
  (void)IMFMediaType_SetGUID(pMt, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
  (void)IMFMediaType_SetGUID(pMt, &MF_MT_SUBTYPE, pSub);
  (void)IMFMediaType_SetUINT32(pMt, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  if ((u16W > 0u) && (u16H > 0u)) {
    (void)IMFMediaType_SetUINT64(pMt, &MF_MT_FRAME_SIZE, (((UINT64)u16W) << 32u) | (UINT64)u16H);
  }
  hr = bOut ? IMFTransform_SetOutputType(pMft, 0u, pMt, 0u) : IMFTransform_SetInputType(pMft, 0u, pMt, 0u);
  IMFMediaType_Release(pMt);
  return hr;
}

static void af__config_mft_attrs(dm_io IMFTransform *pMft, dm_out bool_t *pbIsAsync,
                                 dm_out HRESULT *pHrUnlock) {
  IMFAttributes *pAttr = NULL;
  ICodecAPI *pApi = NULL;
  UINT32 u32Async = 0u;
  *pbIsAsync = DM_FALSE;
  *pHrUnlock = S_OK;
  if (SUCCEEDED(IMFTransform_GetAttributes(pMft, &pAttr)) && (NULL != pAttr)) {
    (void)IMFAttributes_SetUINT32(pAttr, &MF_LOW_LATENCY, TRUE);
    if (SUCCEEDED(IMFAttributes_GetUINT32(pAttr, &MF_TRANSFORM_ASYNC, &u32Async)) && (0u != u32Async)) {
      *pHrUnlock = IMFAttributes_SetUINT32(pAttr, &MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
      if (SUCCEEDED(*pHrUnlock)) { *pbIsAsync = DM_TRUE; }
    }
    IMFAttributes_Release(pAttr);
  }
  if (SUCCEEDED(IMFTransform_QueryInterface(pMft, &kAfIidCodecApi, (void **)&pApi)) && (NULL != pApi)) {
    VARIANT stV;
    VariantInit(&stV);
    stV.vt = VT_BOOL;
    stV.boolVal = VARIANT_TRUE;
    if (FAILED(ICodecAPI_SetValue(pApi, &kAfCodecApiLowLatency, &stV))) {
      VariantInit(&stV);
      stV.vt = VT_UI4;
      stV.ulVal = 1u;
      (void)ICodecAPI_SetValue(pApi, &kAfCodecApiLowLatency, &stV);
    }
    ICodecAPI_Release(pApi);
  }
}

static void af__read_act_name(dm_io IMFActivate *pAct, dm_out char *pcOut, dm_in size_t uCap) {
  wchar_t awcName[96];
  UINT32 u32Len = 0u;
  if ((NULL == pcOut) || (0u == uCap)) { return; }
  (void)snprintf(pcOut, uCap, "hevc_mft");
  if (NULL == pAct) { return; }
  memset(awcName, 0, sizeof(awcName));
  if (SUCCEEDED(IMFActivate_GetString(pAct, &MFT_FRIENDLY_NAME_Attribute, awcName, 96u, &u32Len)) &&
      (u32Len > 0u)) {
    (void)af_vw_win_w_to_u8(awcName, pcOut, uCap);
  }
}

static bool_t af__probe_mft_out_sub(dm_io IMFTransform *pMft, dm_in const GUID *pSub) {
  DWORD dwIdx = 0u;
  for (dwIdx = 0u; dwIdx < 32u; dwIdx++) {
    IMFMediaType *pMt = NULL;
    GUID stSub;
    if (FAILED(IMFTransform_GetOutputAvailableType(pMft, 0u, dwIdx, &pMt)) || (NULL == pMt)) { break; }
    memset(&stSub, 0, sizeof(stSub));
    if (SUCCEEDED(IMFMediaType_GetGUID(pMt, &MF_MT_SUBTYPE, &stSub)) && IsEqualGUID(&stSub, pSub)) {
      IMFMediaType_Release(pMt);
      return DM_TRUE;
    }
    IMFMediaType_Release(pMt);
  }
  return SUCCEEDED(af__set_mft_video_type(pMft, DM_TRUE, pSub, 1920u, 1080u)) ? DM_TRUE : DM_FALSE;
}

static IMFTransform *af__probe_create_hevc_mft(dm_io IMFDXGIDeviceManager *pMgr) {
  MFT_REGISTER_TYPE_INFO stIn = {MFMediaType_Video, MFVideoFormat_HEVC};
  UINT32 u32Flags = MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SYNCMFT |
                    MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER;
  IMFActivate **ppActs = NULL;
  UINT32 u32Cnt = 0u, i = 0u;
  IMFTransform *pMft = NULL;
  if (FAILED(MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, u32Flags, &stIn, NULL, &ppActs, &u32Cnt)) ||
      (0u == u32Cnt) || (NULL == ppActs)) {
    if (NULL != ppActs) { CoTaskMemFree(ppActs); }
    return NULL;
  }
  for (i = 0u; i < u32Cnt; i++) {
    if (NULL == pMft) {
      IMFTransform *pCand = NULL;
      if (SUCCEEDED(IMFActivate_ActivateObject(ppActs[i], &IID_IMFTransform, (void **)&pCand)) && (NULL != pCand)) {
        bool_t bAsync = DM_FALSE;
        HRESULT hrUnlock = S_OK;
        af__config_mft_attrs(pCand, &bAsync, &hrUnlock);
        if (SUCCEEDED(hrUnlock) &&
            ((NULL == pMgr) || SUCCEEDED(IMFTransform_ProcessMessage(pCand, MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)pMgr)))) {
          pMft = pCand;
        } else {
          IMFTransform_Release(pCand);
        }
      }
    }
    IMFActivate_Release(ppActs[i]);
  }
  CoTaskMemFree(ppActs);
  return pMft;
}

void af_vw_win_gfx_probe(dm_out af_vw_codec_probe_st *pstOut) {
  D3D_FEATURE_LEVEL aeLv[2] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  ID3D11Device *pDev = NULL;
  ID3D11DeviceContext *pCtx = NULL;
  ID3D11VideoDevice *pVidDev = NULL;
  IMFDXGIDeviceManager *pMgr = NULL;
  IMFTransform *pMft = NULL;
  UINT uTok = 0u;
  HRESULT hrCo = E_FAIL;
  bool_t bMf = DM_FALSE;
  if (NULL == pstOut) { return; }
  memset(pstOut, 0, sizeof(*pstOut));
  (void)snprintf(pstOut->acBackend, sizeof(pstOut->acBackend), "d3d11va");
  (void)snprintf(pstOut->acDisplay, sizeof(pstOut->acDisplay), "dxgi_dcomp");
  hrCo = CoInitializeEx(NULL, COINIT_MULTITHREADED);
  if (SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) { bMf = DM_TRUE; }
  if (SUCCEEDED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL,
                                  D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                  aeLv, 2u, D3D11_SDK_VERSION, &pDev, NULL, &pCtx)) &&
      (NULL != pDev) && bMf && SUCCEEDED(MFCreateDXGIDeviceManager(&uTok, &pMgr)) && (NULL != pMgr)) {
    (void)ID3D11Device_QueryInterface(pDev, &kAfGfxIidD3d11VidDev, (void **)&pVidDev);
    (void)IMFDXGIDeviceManager_ResetDevice(pMgr, (IUnknown *)pDev, uTok);
    pMft = af__probe_create_hevc_mft(pMgr);
    if ((NULL != pMft) && SUCCEEDED(af__set_mft_video_type(pMft, DM_FALSE, &MFVideoFormat_HEVC, 1920u, 1080u))) {
      bool_t bAyuv = af_vw_win_gfx_vp_supports_in_fmt(pVidDev, DXGI_FORMAT_AYUV) &&
                     af__probe_mft_out_sub(pMft, &MFVideoFormat_AYUV);
      bool_t bY410 = af_vw_win_gfx_vp_supports_in_fmt(pVidDev, DXGI_FORMAT_Y410) &&
                     af__probe_mft_out_sub(pMft, &kAfGfxMfSubY410);
      pstOut->bHevc420 = af__probe_mft_out_sub(pMft, &MFVideoFormat_NV12);
      pstOut->bHevc444 = (bAyuv || bY410) ? DM_TRUE : DM_FALSE;
    }
  }
  if (NULL != pMft) {
    IMFShutdown *pShut = NULL;
    if (SUCCEEDED(IMFTransform_QueryInterface(pMft, &IID_IMFShutdown, (void **)&pShut)) && (NULL != pShut)) {
      (void)IMFShutdown_Shutdown(pShut);
      IMFShutdown_Release(pShut);
    }
  }
  af_vw_win_gfx_rel((void **)&pMft);
  af_vw_win_gfx_rel((void **)&pMgr);
  af_vw_win_gfx_rel((void **)&pVidDev);
  af_vw_win_gfx_rel((void **)&pCtx);
  af_vw_win_gfx_rel((void **)&pDev);
  if (bMf) { (void)MFShutdown(); }
  pstOut->bWebViewReady = af_vw_win_probe_webview(pstOut->acWebViewVer, sizeof(pstOut->acWebViewVer));
  if (SUCCEEDED(hrCo)) { CoUninitialize(); }
}

/* ---- 3. 输出元数据读取、输出类型协商与 MFT 候选激活 ---- */

static void af__dec_refresh_out_info(dm_io af_vw_dec_rt_st *pstRt) {
  MFT_OUTPUT_STREAM_INFO stInfo;
  pstRt->bMftAllocOut = DM_FALSE;
  pstRt->u32OutCbSize = 0u;
  if (NULL == pstRt->pDec) { return; }
  memset(&stInfo, 0, sizeof(stInfo));
  if (SUCCEEDED(IMFTransform_GetOutputStreamInfo(pstRt->pDec, 0u, &stInfo))) {
    DWORD dwProv = MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES;
    pstRt->bMftAllocOut = (0u != (stInfo.dwFlags & dwProv)) ? DM_TRUE : DM_FALSE;
    pstRt->u32OutCbSize = stInfo.cbSize;
  }
}

static void af__dec_read_current_out_meta(dm_io af_vw_dec_rt_st *pstRt) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  IMFMediaType *pCur = NULL;
  UINT64 u64Sz = 0u;
  UINT32 u32Stride = 0u;
  UINT32 u32Blob = 0u;
  MFVideoArea stArea;
  uint32 u32Cw = 0u, u32Ch = 0u, u32VisW = 0u, u32VisH = 0u;
  if ((NULL == pstRt->pDec) || FAILED(IMFTransform_GetOutputCurrentType(pstRt->pDec, 0u, &pCur)) ||
      (NULL == pCur)) {
    return;
  }
  (void)IMFMediaType_GetGUID(pCur, &MF_MT_SUBTYPE, &pstRt->stOutSub);
  if (SUCCEEDED(IMFMediaType_GetUINT64(pCur, &MF_MT_FRAME_SIZE, &u64Sz))) {
    u32Cw = (uint32)(u64Sz >> 32u);
    u32Ch = (uint32)(u64Sz & 0xFFFFFFFFu);
    if ((u32Cw > 0u) && (u32Ch > 0u)) {
      pstRt->u32CodedW = u32Cw;
      pstRt->u32CodedH = u32Ch;
      u32VisW = u32Cw;
      u32VisH = u32Ch;
    }
  }
  memset(&stArea, 0, sizeof(stArea));
  if (SUCCEEDED(IMFMediaType_GetBlob(pCur, &MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8 *)&stArea,
                                     (UINT32)sizeof(stArea), &u32Blob)) &&
      (u32Blob >= (UINT32)sizeof(stArea)) && (stArea.Area.cx > 0) && (stArea.Area.cy > 0)) {
    u32VisW = (uint32)stArea.Area.cx;
    u32VisH = (uint32)stArea.Area.cy;
  }
  if ((u32VisW > 0u) && (u32VisH > 0u) && (u32VisW <= 65535u) && (u32VisH <= 65535u)) {
    pstRt->u16SrcW = (uint16)u32VisW;
    pstRt->u16SrcH = (uint16)u32VisH;
    atomic_store_explicit(&pstG->a32SrcW, u32VisW, memory_order_relaxed);
    atomic_store_explicit(&pstG->a32SrcH, u32VisH, memory_order_relaxed);
  }
  if (SUCCEEDED(IMFMediaType_GetUINT32(pCur, &MF_MT_DEFAULT_STRIDE, &u32Stride)) && (0u != u32Stride)) {
    INT32 i32S = (INT32)u32Stride;
    pstRt->u32OutStride = (i32S < 0) ? (UINT32)(-i32S) : (UINT32)i32S;
  } else if (pstRt->u32CodedW > 0u) {
    pstRt->u32OutStride = IsEqualGUID(&pstRt->stOutSub, &MFVideoFormat_NV12) ? pstRt->u32CodedW
                                                                             : (pstRt->u32CodedW * 4u);
  }
  {
    UINT32 u32Nom = 0u, u32Mat = 0u;
    pstRt->u32MfNomRange = 0u;
    pstRt->bMfHasMatrix = DM_FALSE;
    pstRt->bMfMatrixBt601 = DM_FALSE;
    if (SUCCEEDED(IMFMediaType_GetUINT32(pCur, &MF_MT_VIDEO_NOMINAL_RANGE, &u32Nom))) {
      if (MFNominalRange_0_255 == u32Nom) {
        pstRt->u32MfNomRange = (UINT32)D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
      } else if (MFNominalRange_16_235 == u32Nom) {
        pstRt->u32MfNomRange = (UINT32)D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
      }
    }
    if (SUCCEEDED(IMFMediaType_GetUINT32(pCur, &MF_MT_YUV_MATRIX, &u32Mat))) {
      if (MFVideoTransferMatrix_BT601 == u32Mat) {
        pstRt->bMfHasMatrix = DM_TRUE;
        pstRt->bMfMatrixBt601 = DM_TRUE;
      } else if (MFVideoTransferMatrix_BT709 == u32Mat) {
        pstRt->bMfHasMatrix = DM_TRUE;
        pstRt->bMfMatrixBt601 = DM_FALSE;
      }
    }
  }
  IMFMediaType_Release(pCur);
  af__dec_refresh_out_info(pstRt);
}

static IMFMediaType *af__dec_find_best_out_type(dm_io af_vw_dec_rt_st *pstRt, dm_in bool_t bVpAyuv,
                                                dm_in bool_t bVpY410, dm_out int *piBestPrio) {
  IMFMediaType *pBest = NULL;
  int iBestPrio = 0;
  DWORD dwIdx = 0u;
  for (dwIdx = 0u; dwIdx < 64u; dwIdx++) {
    IMFMediaType *pMt = NULL;
    GUID stSub;
    int iPrio = 0;
    if (FAILED(IMFTransform_GetOutputAvailableType(pstRt->pDec, 0u, dwIdx, &pMt)) || (NULL == pMt)) {
      break;
    }
    memset(&stSub, 0, sizeof(stSub));
    if (SUCCEEDED(IMFMediaType_GetGUID(pMt, &MF_MT_SUBTYPE, &stSub))) {
      if (pstRt->bWant444) {
        if (bVpAyuv && IsEqualGUID(&stSub, &MFVideoFormat_AYUV)) { iPrio = 3; }
        else if (bVpY410 && IsEqualGUID(&stSub, &kAfGfxMfSubY410)) { iPrio = 2; }
        else if (IsEqualGUID(&stSub, &MFVideoFormat_NV12)) { iPrio = 1; }
      } else if (IsEqualGUID(&stSub, &MFVideoFormat_NV12)) {
        iPrio = 3;
      }
    }
    if (iPrio > iBestPrio) {
      af_vw_win_gfx_rel((void **)&pBest);
      pBest = pMt;
      iBestPrio = iPrio;
      if (3 == iBestPrio) { break; }
    } else {
      IMFMediaType_Release(pMt);
    }
  }
  *piBestPrio = iBestPrio;
  return pBest;
}

static HRESULT af__dec_select_output_type(dm_io af_vw_dec_rt_st *pstRt, dm_in bool_t bOnStreamChange) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  IMFMediaType *pBest = NULL;
  int iBestPrio = 0;
  HRESULT hr = MF_E_TRANSFORM_TYPE_NOT_SET;
  bool_t bVpAyuv = DM_TRUE, bVpY410 = DM_TRUE;
  bool_t bGot444 = DM_FALSE;
  uint16 u16W = (pstRt->u16SrcW > 0u) ? pstRt->u16SrcW : 1920u;
  uint16 u16H = (pstRt->u16SrcH > 0u) ? pstRt->u16SrcH : 1080u;
  if (NULL == pstRt->pDec) { return E_POINTER; }
  if (pstRt->bWant444 && (NULL != pstG->pVidDev)) {
    bVpAyuv = af_vw_win_gfx_vp_supports_in_fmt(pstG->pVidDev, DXGI_FORMAT_AYUV);
    bVpY410 = af_vw_win_gfx_vp_supports_in_fmt(pstG->pVidDev, DXGI_FORMAT_Y410);
  }
  pBest = af__dec_find_best_out_type(pstRt, bVpAyuv, bVpY410, &iBestPrio);

  if (pstRt->bWant444 && (iBestPrio >= 2) && (NULL != pBest)) {
    hr = IMFTransform_SetOutputType(pstRt->pDec, 0u, pBest, 0u);
    af_vw_win_gfx_rel((void **)&pBest);
    if (SUCCEEDED(hr)) { bGot444 = DM_TRUE; }
  }
  if (pstRt->bWant444 && (!bGot444)) {
    if (bVpAyuv && SUCCEEDED(hr = af__set_mft_video_type(pstRt->pDec, DM_TRUE, &MFVideoFormat_AYUV, u16W, u16H))) {
      bGot444 = DM_TRUE;
    } else if (bVpY410 && SUCCEEDED(hr = af__set_mft_video_type(pstRt->pDec, DM_TRUE, &kAfGfxMfSubY410, u16W, u16H))) {
      bGot444 = DM_TRUE;
    }
  }
  if ((!pstRt->bWant444) || (!bGot444)) {
    if (pstRt->bWant444 && bOnStreamChange) { af_vw_win_gfx_dec_report_444_fallback(pstRt, "StreamChangeOutputType", hr); }
    if (NULL != pBest) {
      hr = IMFTransform_SetOutputType(pstRt->pDec, 0u, pBest, 0u);
      af_vw_win_gfx_rel((void **)&pBest);
    } else {
      hr = af__set_mft_video_type(pstRt->pDec, DM_TRUE, &MFVideoFormat_NV12, u16W, u16H);
    }
  }
  af_vw_win_gfx_rel((void **)&pBest);
  if (SUCCEEDED(hr)) {
    af__dec_read_current_out_meta(pstRt);
    af_vw_win_gfx_rel((void **)&pstRt->pVp);
    af_vw_win_gfx_rel((void **)&pstRt->pVpEnum);
    if (bOnStreamChange && (!pstRt->bLoggedStreamChg)) {
      UINT32 u32Nom = 0u;
      bool_t bBt601 = DM_FALSE;
      af_vw_win_gfx_dec_resolve_cs(pstRt, &u32Nom, &bBt601);
      pstRt->bLoggedStreamChg = DM_TRUE;
      DM_LOG_INFO("[vw_win_gfx] stream change negotiated: fmt=%s range=%s matrix=%s vis=%ux%u coded=%ux%u stride=%u mft_alloc=%d cb=%u",
                  af_vw_win_gfx_sub_name(&pstRt->stOutSub), af_vw_win_gfx_nom_range_name(u32Nom),
                  bBt601 ? "bt601" : "bt709", (unsigned)pstRt->u16SrcW, (unsigned)pstRt->u16SrcH,
                  (unsigned)pstRt->u32CodedW, (unsigned)pstRt->u32CodedH, (unsigned)pstRt->u32OutStride,
                  pstRt->bMftAllocOut ? 1 : 0, (unsigned)pstRt->u32OutCbSize);
    }
  }
  return hr;
}

static void af__dec_clear_cand_state(dm_io af_vw_dec_rt_st *pstRt) {
  if (NULL != pstRt->pstAsyncCb) {
    atomic_store_explicit(&pstRt->pstAsyncCb->abClosing, DM_TRUE, memory_order_release);
    (void)af__dec_cb_release((IMFAsyncCallback *)(void *)pstRt->pstAsyncCb);
    pstRt->pstAsyncCb = NULL;
  }
  af_vw_win_gfx_rel((void **)&pstRt->pEvtGen);
  af_vw_win_gfx_rel((void **)&pstRt->pDec);
  pstRt->bIsAsync = DM_FALSE;
  pstRt->bD3dBound = DM_FALSE;
}

static HRESULT af__dec_init_async_cb(dm_io af_vw_dec_rt_st *pstRt, dm_io IMFTransform *pCand) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  HANDLE hDup = NULL;
  HRESULT hr = IMFTransform_QueryInterface(pCand, &IID_IMFMediaEventGenerator, (void **)&pstRt->pEvtGen);
  if (FAILED(hr)) { return hr; }
  if ((NULL == pstRt->pEvtGen) || (NULL == pstG->hWakeEv) ||
      (!DuplicateHandle(GetCurrentProcess(), pstG->hWakeEv, GetCurrentProcess(), &hDup, 0u, FALSE,
                        DUPLICATE_SAME_ACCESS))) {
    return E_FAIL;
  }
  pstRt->pstAsyncCb = (af_vw_dec_async_cb_st *)dm_calloc_tag(1u, sizeof(*pstRt->pstAsyncCb), AF_TAG_VIEWER_GFX);
  if (NULL == pstRt->pstAsyncCb) {
    (void)CloseHandle(hDup);
    return E_OUTOFMEMORY;
  }
  pstRt->pstAsyncCb->lpVtbl = &g_stDecAsyncVtbl;
  atomic_init(&pstRt->pstAsyncCb->lRef, 1);
  atomic_init(&pstRt->pstAsyncCb->a32NeedInput, 0u);
  atomic_init(&pstRt->pstAsyncCb->a32HaveOutput, 0u);
  atomic_init(&pstRt->pstAsyncCb->abFatal, DM_FALSE);
  atomic_init(&pstRt->pstAsyncCb->abClosing, DM_FALSE);
  pstRt->pstAsyncCb->hWakeDup = hDup;
  return S_OK;
}

static bool_t af__dec_try_candidate(dm_io af_vw_dec_rt_st *pstRt, dm_io IMFActivate *pAct,
                                    dm_in bool_t bRequireD3d, dm_out af__cand_res_st *pstRes) {
  IMFTransform *pCand = NULL;
  bool_t bAsync = DM_FALSE, bD3d = DM_FALSE;
  HRESULT hrUnlock = S_OK, hr = S_OK;
  uint16 u16W = (pstRt->u16SrcW > 0u) ? pstRt->u16SrcW : 1920u;
  uint16 u16H = (pstRt->u16SrcH > 0u) ? pstRt->u16SrcH : 1080u;

  af__read_act_name(pAct, pstRes->acName, sizeof(pstRes->acName));
  hr = IMFActivate_ActivateObject(pAct, &IID_IMFTransform, (void **)&pCand);
  if (FAILED(hr) || (NULL == pCand)) { pstRes->hrLast = hr; return DM_FALSE; }
  af__config_mft_attrs(pCand, &bAsync, &hrUnlock);
  if (FAILED(hrUnlock)) { pstRes->hrLast = hrUnlock; IMFTransform_Release(pCand); return DM_FALSE; }
  if (NULL != pstRt->pDxgiMgr) {
    HRESULT hrD3d = IMFTransform_ProcessMessage(pCand, MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)pstRt->pDxgiMgr);
    if (SUCCEEDED(hrD3d)) { bD3d = DM_TRUE; }
    else if (bRequireD3d) { pstRes->hrLast = hrD3d; IMFTransform_Release(pCand); return DM_FALSE; }
  }
  hr = af__set_mft_video_type(pCand, DM_FALSE, &MFVideoFormat_HEVC, u16W, u16H);
  if (FAILED(hr)) { pstRes->hrLast = hr; IMFTransform_Release(pCand); return DM_FALSE; }
  pstRt->pDec = pCand;
  pstRt->bIsAsync = bAsync;
  pstRt->bD3dBound = bD3d;
  hr = af__dec_select_output_type(pstRt, DM_FALSE);
  if (FAILED(hr)) { pstRes->hrLast = hr; af__dec_clear_cand_state(pstRt); return DM_FALSE; }
  if (bAsync) {
    hr = af__dec_init_async_cb(pstRt, pCand);
    if (FAILED(hr)) { pstRes->hrLast = hr; af__dec_clear_cand_state(pstRt); return DM_FALSE; }
  }
  (void)IMFTransform_ProcessMessage(pstRt->pDec, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0u);
  (void)IMFTransform_ProcessMessage(pstRt->pDec, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0u);
  if (pstRt->bIsAsync && (NULL != pstRt->pEvtGen) && (NULL != pstRt->pstAsyncCb)) {
    hr = IMFMediaEventGenerator_BeginGetEvent(
        pstRt->pEvtGen, (IMFAsyncCallback *)(void *)pstRt->pstAsyncCb, (IUnknown *)pstRt->pEvtGen);
    if (FAILED(hr)) { pstRes->hrLast = hr; af__dec_clear_cand_state(pstRt); return DM_FALSE; }
  }
  pstRes->hrLast = S_OK;
  return DM_TRUE;
}

void af_vw_win_gfx_dec_open_mft(dm_io af_vw_dec_rt_st *pstRt) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  MFT_REGISTER_TYPE_INFO stIn = {MFMediaType_Video, MFVideoFormat_HEVC};
  UINT32 u32Flags = MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SYNCMFT |
                    MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER;
  IMFActivate **ppActs = NULL;
  UINT32 u32Cnt = 0u, i = 0u;
  int iPass = 0;
  af__cand_res_st stRes;
  memset(&stRes, 0, sizeof(stRes));
  (void)snprintf(stRes.acName, sizeof(stRes.acName), "none");
  stRes.hrLast = MF_E_TOPO_CODEC_NOT_FOUND;

  if ((NULL != pstG->pDev) && SUCCEEDED(MFCreateDXGIDeviceManager(&pstRt->uResetTok, &pstRt->pDxgiMgr)) &&
      (NULL != pstRt->pDxgiMgr)) {
    (void)IMFDXGIDeviceManager_ResetDevice(pstRt->pDxgiMgr, (IUnknown *)pstG->pDev, pstRt->uResetTok);
  }
  stRes.hrLast = MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, u32Flags, &stIn, NULL, &ppActs, &u32Cnt);
  if (FAILED(stRes.hrLast) || (0u == u32Cnt) || (NULL == ppActs)) {
    if (NULL != ppActs) { CoTaskMemFree(ppActs); }
    DM_LOG_WARN("[vw_win_gfx] hevc decoder enum failed cands=%u hr=0x%08lx", (unsigned)u32Cnt,
                (unsigned long)stRes.hrLast);
    return;
  }
  for (iPass = 0; (iPass < 2) && (NULL == pstRt->pDec); iPass++) {
    bool_t bReqD3d = ((0 == iPass) && (NULL != pstRt->pDxgiMgr)) ? DM_TRUE : DM_FALSE;
    for (i = 0u; (i < u32Cnt) && (NULL == pstRt->pDec); i++) {
      (void)af__dec_try_candidate(pstRt, ppActs[i], bReqD3d, &stRes);
    }
  }
  for (i = 0u; i < u32Cnt; i++) { IMFActivate_Release(ppActs[i]); }
  CoTaskMemFree(ppActs);

  if (NULL != pstRt->pDec) {
    DM_LOG_INFO("[vw_win_gfx] hevc decoder activated: name=%s async=%d d3d_bound=%d fmt=%s mft_alloc=%d cb=%u",
                stRes.acName, pstRt->bIsAsync ? 1 : 0, pstRt->bD3dBound ? 1 : 0,
                af_vw_win_gfx_sub_name(&pstRt->stOutSub),
                pstRt->bMftAllocOut ? 1 : 0, (unsigned)pstRt->u32OutCbSize);
  } else {
    DM_LOG_WARN("[vw_win_gfx] hevc decoder activation failed: cands=%u hr=0x%08lx", (unsigned)u32Cnt,
                (unsigned long)stRes.hrLast);
    af_vw_win_gfx_dec_report_444_fallback(pstRt, "OpenMft", stRes.hrLast);
  }
}

void af_vw_win_gfx_dec_close_mft(dm_io af_vw_dec_rt_st *pstRt) {
  if (NULL != pstRt->pstAsyncCb) {
    atomic_store_explicit(&pstRt->pstAsyncCb->abClosing, DM_TRUE, memory_order_release);
  }
  if (NULL != pstRt->pDec) {
    IMFShutdown *pShut = NULL;
    (void)IMFTransform_ProcessMessage(pstRt->pDec, MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0u);
    (void)IMFTransform_ProcessMessage(pstRt->pDec, MFT_MESSAGE_COMMAND_FLUSH, 0u);
    if (SUCCEEDED(IMFTransform_QueryInterface(pstRt->pDec, &IID_IMFShutdown, (void **)&pShut)) &&
        (NULL != pShut)) {
      (void)IMFShutdown_Shutdown(pShut);
      IMFShutdown_Release(pShut);
    }
  }
  af_vw_win_gfx_rel((void **)&pstRt->pEvtGen);
  af_vw_win_gfx_rel((void **)&pstRt->pDec);
  af_vw_win_gfx_rel((void **)&pstRt->pDxgiMgr);
  if (NULL != pstRt->pstAsyncCb) {
    (void)af__dec_cb_release((IMFAsyncCallback *)(void *)pstRt->pstAsyncCb);
    pstRt->pstAsyncCb = NULL;
  }
  af_vw_win_gfx_rel((void **)&pstRt->pLastTex);
  pstRt->u32LastTexW = 0u;
  pstRt->u32LastTexH = 0u;
  pstRt->eLastTexFmt = DXGI_FORMAT_UNKNOWN;
  pstRt->bHasLastFrame = DM_FALSE;
  af_vw_win_gfx_rel((void **)&pstRt->pCpuTex);
  af_vw_win_gfx_rel((void **)&pstRt->pVp);
  af_vw_win_gfx_rel((void **)&pstRt->pVpEnum);
}

/* ---- 4. 输出样本分配与 ProcessOutput 排空 ---- */

static IMFSample *af__dec_alloc_out_sample(dm_in const af_vw_dec_rt_st *pstRt) {
  IMFSample *pSample = NULL;
  IMFMediaBuffer *pBuf = NULL;
  UINT32 u32Cb = pstRt->u32OutCbSize;
  if (0u == u32Cb) {
    uint32 u32W = (pstRt->u32CodedW > 0u) ? pstRt->u32CodedW : ((pstRt->u16SrcW > 0u) ? pstRt->u16SrcW : 1920u);
    uint32 u32H = (pstRt->u32CodedH > 0u) ? pstRt->u32CodedH : ((pstRt->u16SrcH > 0u) ? pstRt->u16SrcH : 1080u);
    u32Cb = IsEqualGUID(&pstRt->stOutSub, &MFVideoFormat_NV12) ? ((u32W * u32H * 3u) / 2u) : (u32W * u32H * 4u);
    if (u32Cb < 65536u) { u32Cb = 65536u; }
  }
  if (SUCCEEDED(MFCreateSample(&pSample)) && SUCCEEDED(MFCreateMemoryBuffer(u32Cb, &pBuf))) {
    (void)IMFSample_AddBuffer(pSample, pBuf);
    IMFMediaBuffer_Release(pBuf);
    return pSample;
  }
  af_vw_win_gfx_rel((void **)&pBuf);
  af_vw_win_gfx_rel((void **)&pSample);
  return NULL;
}

void af_vw_win_gfx_dec_drain_output(dm_io af_vw_dec_rt_st *pstRt, dm_in bool_t bSingleAsyncEvent) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  uint32 u32Chg = 0u;
  uint32 u32Out = 0u;
  if (NULL == pstRt->pDec) { return; }
  while ((!atomic_load_explicit(&pstG->abStopDec, memory_order_acquire)) &&
         (u32Out < AF_VW_SYNC_DRAIN_MAX) && (u32Chg <= AF_VW_STREAM_CHG_MAX)) {
    MFT_OUTPUT_DATA_BUFFER stOut;
    DWORD dwSt = 0u;
    HRESULT hr = S_OK;
    memset(&stOut, 0, sizeof(stOut));
    if (!pstRt->bMftAllocOut) {
      stOut.pSample = af__dec_alloc_out_sample(pstRt);
      if (NULL == stOut.pSample) { break; }
    }
    hr = IMFTransform_ProcessOutput(pstRt->pDec, 0u, 1u, &stOut, &dwSt);
    af_vw_win_gfx_rel((void **)&stOut.pEvents);
    if (SUCCEEDED(hr)) {
      if (NULL != stOut.pSample) {
        af_vw_win_gfx_dec_present_sample(pstRt, stOut.pSample);
        IMFSample_Release(stOut.pSample);
      }
      u32Out++;
      if (bSingleAsyncEvent) { break; }
    } else if (MF_E_TRANSFORM_STREAM_CHANGE == hr) {
      af_vw_win_gfx_rel((void **)&stOut.pSample);
      u32Chg++;
      hr = af__dec_select_output_type(pstRt, DM_TRUE);
      if (FAILED(hr)) {
        af_vw_win_gfx_dec_warn_hr(pstRt, "StreamChange SetOutputType", hr);
        af_vw_win_gfx_dec_report_444_fallback(pstRt, "StreamChangeSetOutputType", hr);
        break;
      }
    } else if (MF_E_TRANSFORM_NEED_MORE_INPUT == hr) {
      af_vw_win_gfx_rel((void **)&stOut.pSample);
      break;
    } else {
      af_vw_win_gfx_rel((void **)&stOut.pSample);
      af_vw_win_gfx_dec_warn_hr(pstRt, "ProcessOutput", hr);
      if (pstRt->u64DecErrCnt >= 3u) { af_vw_win_gfx_dec_report_444_fallback(pstRt, "ProcessOutput", hr); }
      break;
    }
  }
}
