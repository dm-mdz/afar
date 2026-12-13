/**
 ******************************************************************************
 * @file    af_win_stream_pipe.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows 编码域共享纹理归属、VideoProcessor/AYUV 管线装配与纯净抓屏 Worker 桥接。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_stream"

#include "af_win_int.h"
#include <dm/module.h>
#include "af_modules.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <process.h>

#include <math.h>
#include <stdatomic.h>
#include <string.h>

#define AF_WIN_GATE_60FPS_US    14000ULL
#define AF_WIN_PIPE_WARN_MS     2000ULL
#define AF_WIN_DESK_REFRESH_US  180000ULL

#ifndef PROCESS_POWER_THROTTLING_EXECUTION_SPEED
#define PROCESS_POWER_THROTTLING_EXECUTION_SPEED 0x1u
#endif
#ifndef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
#define PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION 0x4u
#endif

static bool_t af__pipe_warn_allow(dm_io _Atomic uint64 *pu64LastMs)
{
  uint64 u64Now = GetTickCount64();
  uint64 u64Prev = atomic_load(pu64LastMs);

  if ((0u != u64Prev) && (u64Now >= u64Prev) && ((u64Now - u64Prev) < AF_WIN_PIPE_WARN_MS))
  {
    return DM_FALSE;
  }
  return atomic_compare_exchange_strong(pu64LastMs, &u64Prev, (0u == u64Now) ? 1u : u64Now)
             ? DM_TRUE
             : DM_FALSE;
}

void af_win_disable_power_throttling(void)
{
  PROCESS_POWER_THROTTLING_STATE stPt = {
      .Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION,
      .ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED |
                     PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION,
      .StateMask = 0u,
  };

  if (!SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &stPt,
                             (DWORD)sizeof(stPt)))
  {
    stPt.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    (void)SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &stPt,
                                (DWORD)sizeof(stPt));
  }
}

void af_win_pipe_rel(dm_io void **ppObj)
{
  if ((NULL != ppObj) && (NULL != *ppObj)) { IUnknown_Release((IUnknown *)(*ppObj)); *ppObj = NULL; }
}

static bool_t af__pipe_match_adapter(dm_io IDXGIAdapter1 *pAdp, dm_in const WCHAR *pwcDev,
                                     dm_out IDXGIOutput1 **ppExact,
                                     dm_io IDXGIOutput1 **ppFallback)
{
  IDXGIOutput *pOut = NULL;
  UINT uO = 0u;

  for (uO = 0u; SUCCEEDED(IDXGIAdapter1_EnumOutputs(pAdp, uO, &pOut)) && (NULL != pOut); uO++)
  {
    DXGI_OUTPUT_DESC stOd;
    IDXGIOutput1 *pO1 = NULL;
    memset(&stOd, 0, sizeof(stOd));
    (void)IDXGIOutput_GetDesc(pOut, &stOd);
    if (SUCCEEDED(IDXGIOutput_QueryInterface(pOut, &IID_IDXGIOutput1, (void **)&pO1)))
    {
      if (0 == _wcsicmp(stOd.DeviceName, pwcDev))
      {
        *ppExact = pO1;
        IDXGIOutput_Release(pOut);
        return DM_TRUE;
      }
      if (NULL == *ppFallback) { *ppFallback = pO1; }
      else { IDXGIOutput1_Release(pO1); }
    }
    IDXGIOutput_Release(pOut);
  }
  return DM_FALSE;
}

HRESULT af_win_pipe_find_adapter_output(dm_in const WCHAR *pwcDev, dm_out IDXGIAdapter1 **ppAdp,
                                        dm_out IDXGIOutput1 **ppOut1, dm_out LUID *pstLuid)
{
  static _Atomic uint64 s_u64WarnMs = 0u;
  IDXGIFactory1 *pFac = NULL;
  IDXGIAdapter1 *pFbAdp = NULL;
  IDXGIOutput1 *pFbOut = NULL;
  UINT uA = 0u;
  HRESULT hr = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&pFac);

  *ppAdp = NULL;
  *ppOut1 = NULL;
  if (FAILED(hr))
  {
    if (af__pipe_warn_allow(&s_u64WarnMs))
    {
      DM_LOG_WARN("find_adapter_output CreateDXGIFactory1 failed hr=0x%08lx", (unsigned long)hr);
    }
    return hr;
  }
  for (uA = 0u; SUCCEEDED(IDXGIFactory1_EnumAdapters1(pFac, uA, ppAdp)) && (NULL != *ppAdp); uA++)
  {
    IDXGIOutput1 *pTmpFb = NULL;
    if (af__pipe_match_adapter(*ppAdp, pwcDev, ppOut1, &pTmpFb))
    {
      DXGI_ADAPTER_DESC1 stAd;
      (void)IDXGIAdapter1_GetDesc1(*ppAdp, &stAd);
      *pstLuid = stAd.AdapterLuid;
      af_win_pipe_rel((void **)&pTmpFb);
      af_win_pipe_rel((void **)&pFbOut);
      af_win_pipe_rel((void **)&pFbAdp);
      IDXGIFactory1_Release(pFac);
      return S_OK;
    }
    if ((NULL == pFbOut) && (NULL != pTmpFb))
    {
      pFbOut = pTmpFb;
      pFbAdp = *ppAdp;
      IDXGIAdapter1_AddRef(pFbAdp);
    }
    else { af_win_pipe_rel((void **)&pTmpFb); }
    af_win_pipe_rel((void **)ppAdp);
  }
  IDXGIFactory1_Release(pFac);
  if ((NULL != pFbAdp) && (NULL != pFbOut))
  {
    DXGI_ADAPTER_DESC1 stAd;
    (void)IDXGIAdapter1_GetDesc1(pFbAdp, &stAd);
    *pstLuid = stAd.AdapterLuid;
    *ppAdp = pFbAdp;
    *ppOut1 = pFbOut;
    return S_OK;
  }
  af_win_pipe_rel((void **)&pFbOut);
  af_win_pipe_rel((void **)&pFbAdp);
  if (af__pipe_warn_allow(&s_u64WarnMs)) { DM_LOG_WARN("find_adapter_output found no DXGI output"); }
  return DXGI_ERROR_NOT_FOUND;
}

static void af__pipe_stop_enc_vp(dm_io af_win_pipe_st *pstP)
{
  af_win_pipe_enc_st *pstE = &pstP->stEnc;
  uint32 i = 0u;

  if (NULL != pstE->hDrainStopEv) { (void)SetEvent(pstE->hDrainStopEv); }
  if (NULL != pstE->hDrainTh)
  {
    (void)WaitForSingleObject(pstE->hDrainTh, INFINITE);
    (void)CloseHandle(pstE->hDrainTh);
    pstE->hDrainTh = NULL;
  }
  if (NULL != pstE->hDrainStopEv) { (void)CloseHandle(pstE->hDrainStopEv); pstE->hDrainStopEv = NULL; }
  if (NULL != pstE->pstMf) { af_win_mf_close(pstE->pstMf); pstE->pstMf = NULL; }
  if (NULL != pstE->pstAyuv) { af_win_ayuv_destroy(pstE->pstAyuv); pstE->pstAyuv = NULL; }
  for (i = 0u; i < AF_WIN_YUV_RING; i++)
  {
    af_win_pipe_rel((void **)&pstE->apVpOutView[i]);
    af_win_pipe_rel((void **)&pstE->apYuvTex[i]);
  }
  af_win_pipe_rel((void **)&pstE->pVpInView); af_win_pipe_rel((void **)&pstE->pEncMutex);
  af_win_pipe_rel((void **)&pstE->pEncSharedTex); pstE->hSharedHandle = NULL;
  af_win_pipe_rel((void **)&pstE->pVp); af_win_pipe_rel((void **)&pstE->pVpEnum);
  af_win_pipe_rel((void **)&pstE->pVCtx); af_win_pipe_rel((void **)&pstE->pVDev);
}

void af_win_pipe_release_all(dm_io af_win_pipe_st *pstP)
{
  uint16 u16Fps = 0u;
  bool_t bNoCur = DM_FALSE;

  if (NULL == pstP) { return; }
  af_win_cap_worker_stop(pstP);
  af_win_pipe_release_wgc(pstP);
  af__pipe_stop_enc_vp(pstP);
  af_win_pipe_rel((void **)&pstP->stEnc.pEncCtx); af_win_pipe_rel((void **)&pstP->stEnc.pEncDev);
  pstP->stEnc.bHasYuv = DM_FALSE; pstP->stCap.bUseWgc = DM_FALSE;
  pstP->stCap.u32WorkerRetryStreak = 0u; pstP->stCap.u64SeenCapSeq = 0u;
  pstP->stCap.u64WgcDeskChkMs = 0u;
  u16Fps = pstP->stPace.u16Fps; memset(&pstP->stPace, 0, sizeof(pstP->stPace));
  pstP->stPace.u16Fps = u16Fps;
  bNoCur = pstP->stCur.bNoCursor; memset(&pstP->stCur, 0, sizeof(pstP->stCur));
  pstP->stCur.bNoCursor = bNoCur;
}

static void af__pipe_enable_mt(dm_io ID3D11Device *pDev)
{
  ID3D10Multithread *pMt = NULL;

  if (NULL == pDev) { return; }
  if (SUCCEEDED(ID3D11Device_QueryInterface(pDev, &IID_ID3D10Multithread, (void **)&pMt)) &&
      (NULL != pMt))
  {
    (void)ID3D10Multithread_SetMultithreadProtected(pMt, TRUE);
    ID3D10Multithread_Release(pMt);
  }
}

static HRESULT af__pipe_create_enc_device(dm_io af_win_pipe_st *pstP, dm_io IDXGIAdapter1 *pAdp)
{
  static _Atomic uint64 s_u64WarnMs = 0u;
  D3D_FEATURE_LEVEL eLvl = D3D_FEATURE_LEVEL_11_0;
  HRESULT hr = D3D11CreateDevice(
      (IDXGIAdapter *)pAdp, D3D_DRIVER_TYPE_UNKNOWN, NULL,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, NULL, 0u,
      D3D11_SDK_VERSION, &pstP->stEnc.pEncDev, &eLvl, &pstP->stEnc.pEncCtx);

  if (SUCCEEDED(hr)) { af__pipe_enable_mt(pstP->stEnc.pEncDev); }
  else if (af__pipe_warn_allow(&s_u64WarnMs))
  {
    DM_LOG_WARN("create_devices enc D3D11CreateDevice failed hr=0x%08lx", (unsigned long)hr);
  }
  return hr;
}

static void af__pipe_init_tex_desc(dm_out D3D11_TEXTURE2D_DESC *pstTd, dm_in uint32 u32W,
                                   dm_in uint32 u32H, dm_in DXGI_FORMAT eFmt, dm_in UINT uBind)
{
  memset(pstTd, 0, sizeof(*pstTd));
  pstTd->Width = u32W;
  pstTd->Height = u32H;
  pstTd->MipLevels = 1u;
  pstTd->ArraySize = 1u;
  pstTd->Format = eFmt;
  pstTd->SampleDesc.Count = 1u;
  pstTd->Usage = D3D11_USAGE_DEFAULT;
  pstTd->BindFlags = uBind;
}

/* L-04: 反转共享纹理归属——由保活的编码域 pEncDev 创建并持有 pEncSharedTex + hSharedHandle */
static HRESULT af__pipe_alloc_enc_shared(dm_io af_win_pipe_st *pstP)
{
  static _Atomic uint64 s_u64WarnMs = 0u;
  af_win_pipe_enc_st *pstE = &pstP->stEnc;
  D3D11_TEXTURE2D_DESC stTd;
  IDXGIResource *pRes = NULL;
  HRESULT hr = S_OK;

  if ((0u == pstP->stCap.u32SrcW) || (0u == pstP->stCap.u32SrcH)) { return E_INVALIDARG; }
  af__pipe_init_tex_desc(&stTd, pstP->stCap.u32SrcW, pstP->stCap.u32SrcH,
                         DXGI_FORMAT_B8G8R8A8_UNORM,
                         D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
  stTd.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
  hr = ID3D11Device_CreateTexture2D(pstE->pEncDev, &stTd, NULL, &pstE->pEncSharedTex);
  if (SUCCEEDED(hr))
  {
    hr = ID3D11Texture2D_QueryInterface(pstE->pEncSharedTex, &IID_IDXGIKeyedMutex,
                                        (void **)&pstE->pEncMutex);
  }
  if (SUCCEEDED(hr))
  {
    hr = ID3D11Texture2D_QueryInterface(pstE->pEncSharedTex, &IID_IDXGIResource, (void **)&pRes);
    if (SUCCEEDED(hr))
    {
      hr = IDXGIResource_GetSharedHandle(pRes, &pstE->hSharedHandle);
      af_win_pipe_rel((void **)&pRes);
    }
  }
  if (FAILED(hr) || (NULL == pstE->hSharedHandle))
  {
    hr = FAILED(hr) ? hr : E_HANDLE;
    if (af__pipe_warn_allow(&s_u64WarnMs))
    {
      DM_LOG_WARN("alloc_enc_shared failed hr=0x%08lx src=%ux%u", (unsigned long)hr,
                  pstP->stCap.u32SrcW, pstP->stCap.u32SrcH);
    }
    return hr;
  }
  return S_OK;
}

static HRESULT af__pipe_alloc_textures(dm_io af_win_pipe_st *pstP)
{
  af_win_pipe_enc_st *pstE = &pstP->stEnc;
  D3D11_TEXTURE2D_DESC stTd;
  D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC stIvd = {.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D};
  D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC stOvd = {.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D};
  uint32 i = 0u;
  HRESULT hr = af__pipe_alloc_enc_shared(pstP);

  if (SUCCEEDED(hr))
  {
    hr = ID3D11VideoDevice_CreateVideoProcessorInputView(
        pstE->pVDev, (ID3D11Resource *)pstE->pEncSharedTex, pstE->pVpEnum, &stIvd,
        &pstE->pVpInView);
  }
  af__pipe_init_tex_desc(&stTd, pstE->u16EncW, pstE->u16EncH,
                         pstE->bEff444 ? DXGI_FORMAT_AYUV : DXGI_FORMAT_NV12,
                         D3D11_BIND_RENDER_TARGET);
  for (i = 0u; SUCCEEDED(hr) && (i < AF_WIN_YUV_RING); i++)
  {
    hr = ID3D11Device_CreateTexture2D(pstE->pEncDev, &stTd, NULL, &pstE->apYuvTex[i]);
    if (SUCCEEDED(hr))
    {
      hr = ID3D11VideoDevice_CreateVideoProcessorOutputView(
          pstE->pVDev, (ID3D11Resource *)pstE->apYuvTex[i], pstE->pVpEnum, &stOvd,
          &pstE->apVpOutView[i]);
    }
  }
  return hr;
}

bool_t af_win_pipe_calc_dst_rect(dm_in uint32 u32SrcW, dm_in uint32 u32SrcH, dm_in uint16 u16EncW,
                                 dm_in uint16 u16EncH, dm_out RECT *pstDstOut)
{
  af_rect_f_st stBounds = {0.0, 0.0, (double)u32SrcW, (double)u32SrcH};
  af_video_view_st stView;
  LONG lX = 0, lY = 0, lW = 0, lH = 0;

  if ((NULL == pstDstOut) || (0u == u16EncW) || (0u == u16EncH)) { return DM_FALSE; }
  *pstDstOut = (RECT){0, 0, (LONG)u16EncW, (LONG)u16EncH};
  if (!af_plat_video_view(1u, &stBounds, u16EncW, u16EncH, &stView)) { return DM_FALSE; }
  lX = (LONG)llround(stView.stContent.dX * (double)u16EncW);
  lY = (LONG)llround(stView.stContent.dY * (double)u16EncH);
  lW = (LONG)llround(stView.stContent.dW * (double)u16EncW);
  lH = (LONG)llround(stView.stContent.dH * (double)u16EncH);
  if (lX < 0) { lX = 0; }
  if (lY < 0) { lY = 0; }
  if (lW < 1) { lW = 1; }
  if (lH < 1) { lH = 1; }
  if ((lX + lW) > (LONG)u16EncW) { lW = (LONG)u16EncW - lX; }
  if ((lY + lH) > (LONG)u16EncH) { lH = (LONG)u16EncH - lY; }
  if ((lX <= 1) && (lY <= 1) && (((LONG)u16EncW - lW) <= 2) && (((LONG)u16EncH - lH) <= 2))
  {
    return DM_FALSE;
  }
  *pstDstOut = (RECT){lX, lY, lX + lW, lY + lH};
  return DM_TRUE;
}

static int af__pipe_create_vp(dm_io af_win_pipe_st *pstP)
{
  af_win_pipe_enc_st *pstE = &pstP->stEnc;
  D3D11_VIDEO_PROCESSOR_CONTENT_DESC stCd = {
      .InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE,
      .InputFrameRate = {pstP->stPace.u16Fps, 1u},
      .InputWidth = pstP->stCap.u32SrcW,
      .InputHeight = pstP->stCap.u32SrcH,
      .OutputFrameRate = {pstP->stPace.u16Fps, 1u},
      .OutputWidth = pstE->u16EncW,
      .OutputHeight = pstE->u16EncH,
      .Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED,
  };
  D3D11_VIDEO_PROCESSOR_COLOR_SPACE stCsIn = {0};
  D3D11_VIDEO_PROCESSOR_COLOR_SPACE stCsOut = {.YCbCr_Matrix = 1u, .Nominal_Range = 1u};
  D3D11_VIDEO_COLOR stBg;
  RECT stSrcR = {0, 0, (LONG)pstP->stCap.u32SrcW, (LONG)pstP->stCap.u32SrcH};
  RECT stOutR = {0, 0, (LONG)pstE->u16EncW, (LONG)pstE->u16EncH};
  RECT stDstR = stOutR;
  bool_t bLetterbox = af_win_pipe_calc_dst_rect(pstP->stCap.u32SrcW, pstP->stCap.u32SrcH,
                                                pstE->u16EncW, pstE->u16EncH, &stDstR);
  HRESULT hr = ID3D11Device_QueryInterface(pstE->pEncDev, &IID_ID3D11VideoDevice,
                                           (void **)&pstE->pVDev);

  memset(&stBg, 0, sizeof(stBg));
  stBg.RGBA.A = 1.0f;
  if (SUCCEEDED(hr))
  {
    hr = ID3D11DeviceContext_QueryInterface(pstE->pEncCtx, &IID_ID3D11VideoContext,
                                            (void **)&pstE->pVCtx);
  }
  if (SUCCEEDED(hr))
  {
    hr = ID3D11VideoDevice_CreateVideoProcessorEnumerator(pstE->pVDev, &stCd, &pstE->pVpEnum);
  }
  if (SUCCEEDED(hr))
  {
    hr = ID3D11VideoDevice_CreateVideoProcessor(pstE->pVDev, pstE->pVpEnum, 0u, &pstE->pVp);
  }
  if (SUCCEEDED(hr)) { hr = af__pipe_alloc_textures(pstP); }
  if (FAILED(hr))
  {
    DM_LOG_WARN("vp fail hr=0x%08lx", (unsigned long)hr);
    return DM_FAILD;
  }
  ID3D11VideoContext_VideoProcessorSetStreamFrameFormat(pstE->pVCtx, pstE->pVp, 0u,
                                                        D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
  ID3D11VideoContext_VideoProcessorSetStreamColorSpace(pstE->pVCtx, pstE->pVp, 0u, &stCsIn);
  ID3D11VideoContext_VideoProcessorSetOutputColorSpace(pstE->pVCtx, pstE->pVp, &stCsOut);
  if (bLetterbox)
  {
    ID3D11VideoContext_VideoProcessorSetOutputBackgroundColor(pstE->pVCtx, pstE->pVp, FALSE, &stBg);
  }
  ID3D11VideoContext_VideoProcessorSetStreamSourceRect(pstE->pVCtx, pstE->pVp, 0u, TRUE, &stSrcR);
  ID3D11VideoContext_VideoProcessorSetStreamDestRect(pstE->pVCtx, pstE->pVp, 0u, TRUE, &stDstR);
  ID3D11VideoContext_VideoProcessorSetOutputTargetRect(pstE->pVCtx, pstE->pVp, TRUE, &stOutR);
  return DM_SUCCESS;
}

static void af__pipe_calc_bitrate(dm_in uint16 u16Fps, dm_in bool_t b444,
                                  dm_out uint32 *pu32InitBps, dm_out uint32 *pu32MaxBps)
{
  if (u16Fps > 60u)
  {
    *pu32InitBps = b444 ? 28000000u : 18000000u;
    *pu32MaxBps = b444 ? 35000000u : 24000000u;
  }
  else
  {
    *pu32InitBps = b444 ? 18000000u : AF_WIN_DEFAULT_BPS;
    *pu32MaxBps = b444 ? 24000000u : 15000000u;
  }
}

static int af__pipe_create_ayuv_cs(dm_io af_win_pipe_st *pstP)
{
  af_win_pipe_enc_st *pstE = &pstP->stEnc;
  D3D11_TEXTURE2D_DESC stTd;
  uint32 i = 0u;
  HRESULT hr = af__pipe_alloc_enc_shared(pstP);

  if (FAILED(hr)) { return DM_FAILD; }
  af__pipe_init_tex_desc(&stTd, pstE->u16EncW, pstE->u16EncH, DXGI_FORMAT_AYUV,
                         D3D11_BIND_UNORDERED_ACCESS);
  for (i = 0u; SUCCEEDED(hr) && (i < AF_WIN_YUV_RING); i++)
  {
    hr = ID3D11Device_CreateTexture2D(pstE->pEncDev, &stTd, NULL, &pstE->apYuvTex[i]);
  }
  if (FAILED(hr))
  {
    DM_LOG_WARN("ayuv cs tex alloc failed hr=0x%08lx", (unsigned long)hr);
    return DM_FAILD;
  }
  return af_win_ayuv_create(pstE->pEncDev, pstE->pEncSharedTex, pstE->u16EncW, pstE->u16EncH,
                            &pstE->pstAyuv);
}

static bool_t af__pipe_vp_supports_ayuv(dm_io af_win_pipe_st *pstP)
{
  ID3D11VideoDevice *pVDev = NULL;
  ID3D11VideoProcessorEnumerator *pEnum = NULL;
  D3D11_VIDEO_PROCESSOR_CONTENT_DESC stCd = {
      .InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE,
      .InputFrameRate = {pstP->stPace.u16Fps, 1u},
      .InputWidth = (pstP->stCap.u32SrcW > 0u) ? pstP->stCap.u32SrcW : pstP->stEnc.u16EncW,
      .InputHeight = (pstP->stCap.u32SrcH > 0u) ? pstP->stCap.u32SrcH : pstP->stEnc.u16EncH,
      .OutputFrameRate = {pstP->stPace.u16Fps, 1u},
      .OutputWidth = pstP->stEnc.u16EncW,
      .OutputHeight = pstP->stEnc.u16EncH,
      .Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED,
  };
  UINT uSup = 0u;
  bool_t bOk = DM_FALSE;

  if (SUCCEEDED(ID3D11Device_QueryInterface(pstP->stEnc.pEncDev, &IID_ID3D11VideoDevice,
                                            (void **)&pVDev)) &&
      (NULL != pVDev))
  {
    if (SUCCEEDED(ID3D11VideoDevice_CreateVideoProcessorEnumerator(pVDev, &stCd, &pEnum)) &&
        (NULL != pEnum))
    {
      if (SUCCEEDED(ID3D11VideoProcessorEnumerator_CheckVideoProcessorFormat(
              pEnum, DXGI_FORMAT_AYUV, &uSup)) &&
          (0u != (uSup & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT)))
      {
        bOk = DM_TRUE;
      }
      ID3D11VideoProcessorEnumerator_Release(pEnum);
    }
    ID3D11VideoDevice_Release(pVDev);
  }
  return bOk;
}

static int af__pipe_start_encoder(dm_io af_win_pipe_st *pstP, dm_in const af_win_pipe_init_st *pstI,
                                  dm_in bool_t bForce420)
{
  af_win_pipe_enc_st *pstE = &pstP->stEnc;
  bool_t bTry444 = (pstI->pstCfg->bChroma444 && (!bForce420)) ? DM_TRUE : DM_FALSE;
  uint32 u32InitBps = AF_WIN_DEFAULT_BPS;
  uint32 u32MaxBps = 15000000u;
  uint32 u32ReqBps = 0u;
  af_win_mf_cfg_st stMf;
  int iRc = DM_SUCCESS;

  af__pipe_calc_bitrate(pstP->stPace.u16Fps, bTry444, &u32InitBps, &u32MaxBps);
  u32ReqBps = (0u != pstE->u32CurBps) ? pstE->u32CurBps : u32InitBps;
  stMf = (af_win_mf_cfg_st){pstE->pEncDev, pstP->stCap.stLuid, pstE->u16EncW, pstE->u16EncH,
                            pstP->stPace.u16Fps, bTry444, bForce420, u32ReqBps, u32MaxBps};
  iRc = af_win_mf_open(&stMf, &pstE->pstMf, &pstE->bEff444);
  if (DM_SUCCESS == iRc)
  {
    if ((0u == pstE->u32CurBps) && (pstE->bEff444 != bTry444))
    {
      af__pipe_calc_bitrate(pstP->stPace.u16Fps, pstE->bEff444, &u32InitBps, &u32MaxBps);
      af_win_mf_set_bitrate(pstE->pstMf, u32InitBps);
    }
    if (0u == pstE->u32CurBps) { pstE->u32CurBps = u32InitBps; }
  }
  if ((DM_SUCCESS == iRc) && (NULL != af_win_mf_out_event(pstE->pstMf)) &&
      (NULL != pstI->pfDrainFn))
  {
    uintptr_t uTh = 0u;
    pstE->hDrainStopEv = CreateEventW(NULL, TRUE, FALSE, NULL);
    uTh = (NULL != pstE->hDrainStopEv)
              ? _beginthreadex(NULL, 0u, pstI->pfDrainFn, pstP, 0u, NULL)
              : 0u;
    if (0u == uTh) { iRc = DM_FAILD; }
    else { pstE->hDrainTh = (HANDLE)uTh; }
  }
  return iRc;
}

static int af__pipe_start_enc_and_vp(dm_io af_win_pipe_st *pstP,
                                     dm_in const af_win_pipe_init_st *pstInit)
{
  bool_t bForce420 = pstInit->bForce420;
  bool_t bUseCsAyuv = DM_FALSE;
  RECT stDstR;
  bool_t bLetterbox = af_win_pipe_calc_dst_rect(pstP->stCap.u32SrcW, pstP->stCap.u32SrcH,
                                                pstP->stEnc.u16EncW, pstP->stEnc.u16EncH, &stDstR);
  int iRc = DM_SUCCESS;

  if (pstInit->pstCfg->bChroma444 && (!bForce420) && (!af__pipe_vp_supports_ayuv(pstP)))
  {
    if ((!bLetterbox) && af_win_ayuv_supported(pstP->stEnc.pEncDev)) { bUseCsAyuv = DM_TRUE; }
    else
    {
      DM_LOG_WARN("vp lacks AYUV%s, forcing 4:2:0",
                  bLetterbox ? " (letterbox active)" : " & cs unsupported");
      bForce420 = DM_TRUE;
    }
  }
  iRc = af__pipe_start_encoder(pstP, pstInit, bForce420);
  if (DM_SUCCESS == iRc)
  {
    iRc = (pstP->stEnc.bEff444 && bUseCsAyuv) ? af__pipe_create_ayuv_cs(pstP)
                                              : af__pipe_create_vp(pstP);
  }
  if ((DM_SUCCESS != iRc) && pstP->stEnc.bEff444)
  {
    DM_LOG_WARN("ayuv converter failed in 4:4:4 mode, falling back to 4:2:0");
    af__pipe_stop_enc_vp(pstP);
    pstP->stEnc.bEff444 = DM_FALSE;
    iRc = af__pipe_start_encoder(pstP, pstInit, DM_TRUE);
    if (DM_SUCCESS == iRc) { iRc = af__pipe_create_vp(pstP); }
  }
  return iRc;
}

static void af__pipe_apply_recompute(dm_io af_win_pipe_st *pstP,
                                     dm_in const af_win_pipe_init_st *pstInit)
{
  if (pstInit->bRecomputeEnc && (pstP->stCap.u32SrcW > 0u) && (pstP->stCap.u32SrcH > 0u))
  {
    af_win_calc_enc_size(pstP->stCap.u32SrcW, pstP->stCap.u32SrcH, &pstP->stEnc.u16EncW,
                         &pstP->stEnc.u16EncH);
    if (NULL != pstInit->pu16OutEncW) { *pstInit->pu16OutEncW = pstP->stEnc.u16EncW; }
    if (NULL != pstInit->pu16OutEncH) { *pstInit->pu16OutEncH = pstP->stEnc.u16EncH; }
  }
}

static int af__pipe_start_capture(dm_io af_win_pipe_st *pstP,
                                  dm_in const af_win_pipe_init_st *pstInit,
                                  dm_io IDXGIAdapter1 *pAdp)
{
  af_win_cap_event_et eEv = AF_CAP_EV_NONE;
  int iRc = DM_SUCCESS;

  if (pstInit->bForceWgc)
  {
    iRc = af_win_pipe_open_wgc(pstP, pAdp);
    if (DM_SUCCESS == iRc) { af__pipe_apply_recompute(pstP, pstInit); }
    if (DM_SUCCESS == iRc) { iRc = af__pipe_start_enc_and_vp(pstP, pstInit); }
    if (DM_SUCCESS == iRc) { iRc = af_win_pipe_bind_wgc_shared(pstP); }
    return iRc;
  }
  af__pipe_apply_recompute(pstP, pstInit);
  pstP->stCur.bLastDrawCur =
      ((!pstP->stCur.bNoCursor) || af_win_stream_host_cur_visible()) ? DM_TRUE : DM_FALSE;
  iRc = af__pipe_start_enc_and_vp(pstP, pstInit);
  if (DM_SUCCESS != iRc) { return iRc; }
  iRc = af_win_cap_worker_start(pstP, &eEv);
  if ((DM_SUCCESS != iRc) && (AF_CAP_EV_SIZE_CHG == eEv))
  {
    af__pipe_stop_enc_vp(pstP);
    af__pipe_apply_recompute(pstP, pstInit);
    iRc = af__pipe_start_enc_and_vp(pstP, pstInit);
    if (DM_SUCCESS == iRc) { iRc = af_win_cap_worker_start(pstP, &eEv); }
  }
  if ((DM_SUCCESS != iRc) && (AF_CAP_EV_WGC_FALLBACK == eEv))
  {
    uint32 u32OldW = pstP->stCap.u32SrcW;
    uint32 u32OldH = pstP->stCap.u32SrcH;
    DM_LOG_WARN("dxgi worker requested WGC fallback on default desktop");
    iRc = af_win_pipe_open_wgc(pstP, pAdp);
    if ((DM_SUCCESS == iRc) &&
        ((pstP->stCap.u32SrcW != u32OldW) || (pstP->stCap.u32SrcH != u32OldH)))
    {
      af__pipe_stop_enc_vp(pstP);
      af__pipe_apply_recompute(pstP, pstInit);
      iRc = af__pipe_start_enc_and_vp(pstP, pstInit);
    }
    if (DM_SUCCESS == iRc) { iRc = af_win_pipe_bind_wgc_shared(pstP); }
  }
  return iRc;
}

int af_win_pipe_init_all(dm_io af_win_pipe_st *pstP, dm_in const af_win_pipe_init_st *pstInit)
{
  static _Atomic uint64 s_u64DispWarnMs = 0u;
  IDXGIAdapter1 *pAdp = NULL;
  IDXGIOutput1 *pOut1 = NULL;
  DXGI_OUTPUT_DESC stOd;
  RECT stRect;
  HRESULT hr = S_OK;
  int iRc = DM_SUCCESS;

  if ((NULL == pstP) || (NULL == pstInit) || (NULL == pstInit->pstCfg)) { return DM_INVALID; }
  af_win_pipe_release_all(pstP);
  pstP->stCap.u32DispId = pstInit->u32DispId;
  pstP->stEnc.u16EncW = pstInit->pstCfg->u16EncW;
  pstP->stEnc.u16EncH = pstInit->pstCfg->u16EncH;
  pstP->stPace.u16Fps = (0u != pstInit->pstCfg->u16Fps) ? pstInit->pstCfg->u16Fps : 60u;
  pstP->stCur.bNoCursor = pstInit->pstCfg->bNoCursor;
  pstP->stCap.hMainWakeEv = pstInit->hMainWakeEv;
  pstP->stCap.pbPauseCap = pstInit->pbPauseCap;
  pstP->stCap.stFsm.u32MaxTdrFails = 5u;
  pstP->stCap.stFsm.bUseWgc = DM_FALSE;
  memset(&stRect, 0, sizeof(stRect));
  if (!af_win_disp_resolve(pstInit->u32DispId, &pstP->stCap.hMon, pstP->stCap.awcDev,
                           &pstP->stCap.stLuid, &stRect))
  {
    if (af__pipe_warn_allow(&s_u64DispWarnMs))
    {
      DM_LOG_WARN("disp_resolve failed disp_id=0x%08x", pstInit->u32DispId);
    }
    return DM_NOT_FOUND;
  }
  hr = af_win_pipe_find_adapter_output(pstP->stCap.awcDev, &pAdp, &pOut1, &pstP->stCap.stLuid);
  if (FAILED(hr)) { return DM_NOT_FOUND; }
  memset(&stOd, 0, sizeof(stOd));
  if (SUCCEEDED(IDXGIOutput1_GetDesc(pOut1, &stOd)) &&
      (stOd.DesktopCoordinates.right > stOd.DesktopCoordinates.left) &&
      (stOd.DesktopCoordinates.bottom > stOd.DesktopCoordinates.top))
  {
    pstP->stCap.u32SrcW = (uint32)(stOd.DesktopCoordinates.right - stOd.DesktopCoordinates.left);
    pstP->stCap.u32SrcH = (uint32)(stOd.DesktopCoordinates.bottom - stOd.DesktopCoordinates.top);
  }
  else if ((stRect.right > stRect.left) && (stRect.bottom > stRect.top))
  {
    pstP->stCap.u32SrcW = (uint32)(stRect.right - stRect.left);
    pstP->stCap.u32SrcH = (uint32)(stRect.bottom - stRect.top);
  }
  af_win_pipe_rel((void **)&pOut1);
  hr = af__pipe_create_enc_device(pstP, pAdp);
  if (FAILED(hr))
  {
    af_win_pipe_rel((void **)&pAdp);
    af_win_pipe_release_all(pstP);
    return DM_FAILD;
  }
  iRc = af__pipe_start_capture(pstP, pstInit, pAdp);
  af_win_pipe_rel((void **)&pAdp);
  if (DM_SUCCESS != iRc)
  {
    DM_LOG_WARN("pipe init failed rc=%d", iRc);
    af_win_pipe_release_all(pstP);
  }
  return iRc;
}

int af_win_pipe_restart_cap_worker(dm_io af_win_pipe_st *pstP, dm_out af_win_cap_event_et *peEvOut)
{
  if (NULL == pstP) { return DM_INVALID; }
  af_win_pipe_release_wgc(pstP);
  af_win_cap_worker_stop(pstP);
  return af_win_cap_worker_start(pstP, peEvOut);
}

void af_win_stream_on_worker_restarted(dm_io af_win_pipe_st *pstP, dm_in bool_t bDeskChg,
                                       dm_in uint64 u64NowUs)
{
  if (NULL == pstP) { return; }
  pstP->stCap.u32WorkerRetryStreak = 0u;
  pstP->stEnc.bHasYuv = DM_FALSE;
  pstP->stPace.bDirtyPending = DM_FALSE;
  pstP->stPace.bIdleArmed = DM_FALSE;
  pstP->stPace.bSharpActive = DM_FALSE;
  pstP->stPace.u64DeskRefreshAtUs = bDeskChg ? (u64NowUs + AF_WIN_DESK_REFRESH_US) : 0u;
}

bool_t af_win_pipe_blt_yuv(dm_io af_win_pipe_st *pstP, dm_in uint32 u32Slot)
{
  static _Atomic uint64 s_u64WarnMs = 0u;
  af_win_pipe_enc_st *pstE = (NULL != pstP) ? &pstP->stEnc : NULL;
  D3D11_VIDEO_PROCESSOR_STREAM stVs = {.Enable = TRUE, .pInputSurface = NULL};
  bool_t bOk = DM_FALSE;
  bool_t bLocked = DM_FALSE;

  if ((NULL == pstE) || (u32Slot >= AF_WIN_YUV_RING))
  {
    if (af__pipe_warn_allow(&s_u64WarnMs)) { DM_LOG_WARN("blt_yuv invalid args slot=%u", u32Slot); }
    return DM_FALSE;
  }
  if (NULL != pstE->pEncMutex)
  {
    HRESULT hrSync = IDXGIKeyedMutex_AcquireSync(pstE->pEncMutex, 0u, 100u);
    if (S_OK != hrSync)
    {
      if (af__pipe_warn_allow(&s_u64WarnMs))
      {
        DM_LOG_WARN("blt_yuv AcquireSync failed hr=0x%08lx", (unsigned long)hrSync);
      }
      return DM_FALSE;
    }
    bLocked = DM_TRUE;
  }
  if (NULL != pstE->pstAyuv)
  {
    bOk = af_win_ayuv_blt(pstE->pstAyuv, pstE->pEncCtx, pstE->apYuvTex[u32Slot]);
    if ((!bOk) && af__pipe_warn_allow(&s_u64WarnMs))
    {
      DM_LOG_WARN("blt_yuv ayuv_blt failed slot=%u", u32Slot);
    }
  }
  else if ((NULL != pstE->pVpInView) && (NULL != pstE->pVCtx))
  {
    HRESULT hrBlt = S_OK;
    stVs.pInputSurface = pstE->pVpInView;
    hrBlt = ID3D11VideoContext_VideoProcessorBlt(pstE->pVCtx, pstE->pVp, pstE->apVpOutView[u32Slot],
                                                 0u, 1u, &stVs);
    bOk = SUCCEEDED(hrBlt) ? DM_TRUE : DM_FALSE;
    if ((!bOk) && af__pipe_warn_allow(&s_u64WarnMs))
    {
      DM_LOG_WARN("blt_yuv VideoProcessorBlt failed hr=0x%08lx slot=%u", (unsigned long)hrBlt,
                  u32Slot);
    }
    if (bOk && (!bLocked)) { ID3D11DeviceContext_Flush(pstE->pEncCtx); }
  }
  else if (af__pipe_warn_allow(&s_u64WarnMs))
  {
    DM_LOG_WARN("blt_yuv skipped: missing VP/AYUV converter");
  }
  if (bLocked) { (void)IDXGIKeyedMutex_ReleaseSync(pstE->pEncMutex, 0u); }
  return bOk;
}

uint64 af_win_pipe_min_us(dm_in const af_win_pipe_st *pstP)
{ return (pstP->stPace.u16Fps > 0u) ? (1000000ULL / (uint64)pstP->stPace.u16Fps) : 16666ULL; }

uint64 af_win_pipe_gate_us(dm_in const af_win_pipe_st *pstP)
{ return (60u == pstP->stPace.u16Fps) ? AF_WIN_GATE_60FPS_US : ((af_win_pipe_min_us(pstP) * 84ULL) / 100ULL); }

uint64 af_win_pipe_flush_delay_us(dm_in const af_win_pipe_st *pstP)
{ return (af_win_pipe_min_us(pstP) >= 10000ULL) ? 1000ULL : 500ULL; }

static void af__pipe_clamp_wait(dm_in uint64 u64Now, dm_in uint64 u64Target,
                                dm_io uint32 *pu32Wait)
{
  uint64 u64Rem = (u64Now >= u64Target) ? 1ULL : (((u64Target - u64Now) + 999ULL) / 1000ULL);
  if (u64Rem < *pu32Wait) { *pu32Wait = (u64Rem > 0u) ? (uint32)u64Rem : 1u; }
}

uint32 af_win_pipe_wait_ms(dm_in const af_win_pipe_st *pstP)
{
  uint64 u64Now = dm_hrtime() / 1000ULL;
  uint32 u32Base = (uint32)(af_win_pipe_min_us(pstP) / 1000ULL);
  uint32 u32Wait = (u32Base > 16u) ? 16u : ((u32Base > 0u) ? u32Base : 1u);

  if (pstP->stPace.bDirtyPending && pstP->stEnc.bHasYuv)
  {
    uint64 u64FlushAt =
        pstP->stPace.u64LastEncUs + af_win_pipe_min_us(pstP) + af_win_pipe_flush_delay_us(pstP);
    af__pipe_clamp_wait(u64Now, u64FlushAt, &u32Wait);
  }
  if (pstP->stPace.bIdleArmed) { af__pipe_clamp_wait(u64Now, pstP->stPace.u64IdleAtUs, &u32Wait); }
  if (0u != pstP->stPace.u64DeskRefreshAtUs)
  {
    af__pipe_clamp_wait(u64Now, pstP->stPace.u64DeskRefreshAtUs, &u32Wait);
  }
  return u32Wait;
}
