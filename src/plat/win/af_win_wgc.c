/**
 ******************************************************************************
 * @file    af_win_wgc.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows WGC 纯 C11 手写 COM vtable 回退抓屏路径（严禁包含 C++ 专用 interop.h）。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_wgc"

#include "af_win_int.h"
#include <dm/module.h>
#include "af_modules.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.foundation.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.directx.direct3d11.h>

#include <stdatomic.h>
#include <string.h>

/* ---- 纯 C11 手写 5 槽 IGraphicsCaptureItemInterop 与 4 槽 IDirect3DDxgiInterfaceAccess ---- */

typedef struct af_wgc_item_interop af_wgc_item_interop_t;
typedef struct af_wgc_item_interop_vtbl
{
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(af_wgc_item_interop_t *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(af_wgc_item_interop_t *);
  ULONG(STDMETHODCALLTYPE *Release)(af_wgc_item_interop_t *);
  HRESULT(STDMETHODCALLTYPE *CreateForWindow)(af_wgc_item_interop_t *, HWND, REFIID, void **);
  HRESULT(STDMETHODCALLTYPE *CreateForMonitor)(af_wgc_item_interop_t *, HMONITOR, REFIID, void **);
} af_wgc_item_interop_vtbl_t;

struct af_wgc_item_interop
{
  const af_wgc_item_interop_vtbl_t *lpVtbl;
};

typedef struct af_wgc_dxgi_access af_wgc_dxgi_access_t;
typedef struct af_wgc_dxgi_access_vtbl
{
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(af_wgc_dxgi_access_t *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(af_wgc_dxgi_access_t *);
  ULONG(STDMETHODCALLTYPE *Release)(af_wgc_dxgi_access_t *);
  HRESULT(STDMETHODCALLTYPE *GetInterface)(af_wgc_dxgi_access_t *, REFIID, void **);
} af_wgc_dxgi_access_vtbl_t;

struct af_wgc_dxgi_access
{
  const af_wgc_dxgi_access_vtbl_t *lpVtbl;
};

typedef HRESULT(WINAPI *af_wgc_create_d3d_fn)(IDXGIDevice *, IInspectable **);

typedef __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureItem af_wgc_item_t;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFramePoolStatics2 af_wgc_pool_s2_t;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFramePool af_wgc_pool_t;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFrame af_wgc_frame_t;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession af_wgc_sess_t;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession2 af_wgc_sess2_t;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession3 af_wgc_sess3_t;
typedef __x_ABI_CWindows_CGraphics_CDirectX_CDirect3D11_CIDirect3DDevice af_wgc_d3d_dev_t;
typedef __x_ABI_CWindows_CGraphics_CDirectX_CDirect3D11_CIDirect3DSurface af_wgc_d3d_surf_t;
typedef __x_ABI_CWindows_CFoundation_CIClosable af_wgc_closable_t;
typedef __FITypedEventHandler_2_Windows__CGraphics__CCapture__CDirect3D11CaptureFramePool_IInspectable
    af_wgc_handler_t;
typedef __FITypedEventHandler_2_Windows__CGraphics__CCapture__CDirect3D11CaptureFramePool_IInspectableVtbl
    af_wgc_handler_vtbl_t;

/* 显式 IID 常量，避免依赖 C++ __uuidof 或外部 WinRT GUID 符号 */
static const GUID kAfIidItemInterop = {
    0x3628e81bu, 0x3cacu, 0x4c60u, {0xb7u, 0xf4u, 0x23u, 0xceu, 0x0eu, 0x0cu, 0x33u, 0x56u}};
static const GUID kAfIidDxgiAccess = {
    0xa9b3d012u, 0x3df2u, 0x4ee3u, {0xb8u, 0xd1u, 0x86u, 0x95u, 0xf4u, 0x57u, 0xd3u, 0xc1u}};
static const GUID kAfIidCaptureItem = {
    0x79c3f95bu, 0x31f7u, 0x4ec2u, {0xa4u, 0x64u, 0x63u, 0x2eu, 0xf5u, 0xd3u, 0x07u, 0x60u}};
static const GUID kAfIidPoolStatics2 = {
    0x589b103fu, 0x6bbcu, 0x5df5u, {0xa9u, 0x91u, 0x02u, 0xe2u, 0x8bu, 0x3bu, 0x66u, 0xd5u}};
static const GUID kAfIidSession2 = {
    0x2c39ae40u, 0x7d2eu, 0x5044u, {0x80u, 0x4eu, 0x8bu, 0x67u, 0x99u, 0xd4u, 0xcfu, 0x9eu}};
static const GUID kAfIidSession3 = {
    0xf2cdd966u, 0x22aeu, 0x5ea1u, {0x95u, 0x96u, 0x3au, 0x28u, 0x93u, 0x44u, 0xc3u, 0xbeu}};
static const GUID kAfIidWinRtD3dDev = {
    0xa37624abu, 0x8d5fu, 0x4650u, {0x9du, 0x3eu, 0x9eu, 0xaeu, 0x3du, 0x9bu, 0xc6u, 0x70u}};
static const GUID kAfIidClosable = {
    0x30d5a829u, 0x7fa4u, 0x4026u, {0x83u, 0xbbu, 0xd7u, 0x5bu, 0xaeu, 0x4eu, 0xa9u, 0x9eu}};
static const GUID kAfIidFrameArrived = {
    0x51a947f7u, 0x79cfu, 0x5a3eu, {0xa3u, 0xa5u, 0x12u, 0x89u, 0xcfu, 0xa6u, 0xdfu, 0xe8u}};
static const GUID kAfIidAgileObj = {
    0x94ea2b94u, 0xe9ccu, 0x49e0u, {0xc0u, 0xffu, 0xeeu, 0x64u, 0xcau, 0x8fu, 0x5bu, 0x90u}};

/* ============================ FrameArrived 纯 C 事件处理器 ============================ */

typedef struct af__wgc_cb_obj
{
  const af_wgc_handler_vtbl_t *lpVtbl;
  _Atomic LONG lRef;
  HANDLE hEv;
  _Atomic bool_t bClosed;
} af__wgc_cb_obj_st;

static HRESULT STDMETHODCALLTYPE af__wgc_cb_qi(af_wgc_handler_t *pThis, REFIID riid, void **ppv)
{
  if (NULL == ppv)
  {
    return E_POINTER;
  }
  if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &kAfIidFrameArrived) ||
      IsEqualIID(riid, &kAfIidAgileObj))
  {
    *ppv = pThis;
    pThis->lpVtbl->AddRef(pThis);
    return S_OK;
  }
  *ppv = NULL;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE af__wgc_cb_addref(af_wgc_handler_t *pThis)
{
  af__wgc_cb_obj_st *pstCb = (af__wgc_cb_obj_st *)(void *)pThis;
  return (ULONG)(atomic_fetch_add(&pstCb->lRef, 1) + 1);
}

static ULONG STDMETHODCALLTYPE af__wgc_cb_release(af_wgc_handler_t *pThis)
{
  af__wgc_cb_obj_st *pstCb = (af__wgc_cb_obj_st *)(void *)pThis;
  LONG lRem = atomic_fetch_sub(&pstCb->lRef, 1) - 1;

  if (0 == lRem)
  {
    if (NULL != pstCb->hEv)
    {
      (void)CloseHandle(pstCb->hEv);
    }
    dm_free_tag(pstCb);
  }
  return (ULONG)lRem;
}

static HRESULT STDMETHODCALLTYPE af__wgc_cb_invoke(af_wgc_handler_t *pThis, af_wgc_pool_t *pSender,
                                                   IInspectable *pArgs)
{
  af__wgc_cb_obj_st *pstCb = (af__wgc_cb_obj_st *)(void *)pThis;

  (void)pSender;
  (void)pArgs;
  if ((!atomic_load(&pstCb->bClosed)) && (NULL != pstCb->hEv))
  {
    (void)SetEvent(pstCb->hEv);
  }
  return S_OK;
}

static const af_wgc_handler_vtbl_t g_stAfWgcCbVtbl = {
    af__wgc_cb_qi,
    af__wgc_cb_addref,
    af__wgc_cb_release,
    af__wgc_cb_invoke,
};

/* ============================ WGC 采集上下文 ============================ */

typedef struct af_win_wgc_ctx
{
  af_wgc_d3d_dev_t *pWinRtDev;
  af_wgc_item_t *pItem;
  af_wgc_pool_t *pPool;
  af_wgc_sess_t *pSess;
  af__wgc_cb_obj_st *pstCb;
  EventRegistrationToken stToken;
  bool_t bHasToken;
  struct __x_ABI_CWindows_CGraphics_CSizeInt32 stSize;
} af_win_wgc_ctx_st;

static void af__wgc_close_iface(dm_io IUnknown *pObj)
{
  af_wgc_closable_t *pClosable = NULL;

  if (NULL == pObj)
  {
    return;
  }
  if (SUCCEEDED(IUnknown_QueryInterface(pObj, &kAfIidClosable, (void **)&pClosable)) &&
      (NULL != pClosable))
  {
    (void)pClosable->lpVtbl->Close(pClosable);
    (void)pClosable->lpVtbl->Release(pClosable);
  }
}

void af_win_wgc_close(dm_io af_win_wgc_ctx_st *pstWgc)
{
  if (NULL == pstWgc)
  {
    return;
  }
  if (NULL != pstWgc->pstCb)
  {
    atomic_store(&pstWgc->pstCb->bClosed, DM_TRUE);
  }
  if (pstWgc->bHasToken && (NULL != pstWgc->pPool))
  {
    (void)pstWgc->pPool->lpVtbl->remove_FrameArrived(pstWgc->pPool, pstWgc->stToken);
    pstWgc->bHasToken = DM_FALSE;
  }
  if (NULL != pstWgc->pSess)
  {
    af__wgc_close_iface((IUnknown *)pstWgc->pSess);
    (void)pstWgc->pSess->lpVtbl->Release(pstWgc->pSess);
  }
  if (NULL != pstWgc->pPool)
  {
    af__wgc_close_iface((IUnknown *)pstWgc->pPool);
    (void)pstWgc->pPool->lpVtbl->Release(pstWgc->pPool);
  }
  if (NULL != pstWgc->pItem)
  {
    (void)pstWgc->pItem->lpVtbl->Release(pstWgc->pItem);
  }
  if (NULL != pstWgc->pWinRtDev)
  {
    (void)pstWgc->pWinRtDev->lpVtbl->Release(pstWgc->pWinRtDev);
  }
  if (NULL != pstWgc->pstCb)
  {
    (void)af__wgc_cb_release((af_wgc_handler_t *)(void *)pstWgc->pstCb);
  }
  dm_free_tag(pstWgc);
}

static HRESULT af__wgc_wrap_d3d_device(dm_io ID3D11Device *pD3dDev,
                                       dm_out af_wgc_d3d_dev_t **ppOut)
{
  HMODULE hD3d = GetModuleHandleW(L"d3d11.dll");
  af_wgc_create_d3d_fn pfCreate = NULL;
  IDXGIDevice *pDxgiDev = NULL;
  IInspectable *pInsp = NULL;
  HRESULT hr = E_FAIL;

  *ppOut = NULL;
  if (NULL == hD3d)
  {
    return E_FAIL;
  }
  pfCreate = (af_wgc_create_d3d_fn)(void *)GetProcAddress(hD3d,
                                                          "CreateDirect3D11DeviceFromDXGIDevice");
  if (NULL == pfCreate)
  {
    return E_NOINTERFACE;
  }
  hr = ID3D11Device_QueryInterface(pD3dDev, &IID_IDXGIDevice, (void **)&pDxgiDev);
  if (FAILED(hr))
  {
    return hr;
  }
  hr = pfCreate(pDxgiDev, &pInsp);
  IDXGIDevice_Release(pDxgiDev);
  if (FAILED(hr) || (NULL == pInsp))
  {
    return FAILED(hr) ? hr : E_FAIL;
  }
  hr = IInspectable_QueryInterface(pInsp, &kAfIidWinRtD3dDev, (void **)ppOut);
  IInspectable_Release(pInsp);
  return hr;
}

static HRESULT af__wgc_create_monitor_item(dm_in HMONITOR hMon, dm_out af_wgc_item_t **ppItem)
{
  static const WCHAR kCls[] = L"Windows.Graphics.Capture.GraphicsCaptureItem";
  HSTRING hCls = NULL;
  af_wgc_item_interop_t *pInterop = NULL;
  HRESULT hr = E_FAIL;

  *ppItem = NULL;
  hr = WindowsCreateString(kCls, (UINT32)(sizeof(kCls) / sizeof(kCls[0]) - 1u), &hCls);
  if (FAILED(hr))
  {
    return hr;
  }
  hr = RoGetActivationFactory(hCls, &kAfIidItemInterop, (void **)&pInterop);
  (void)WindowsDeleteString(hCls);
  if (FAILED(hr) || (NULL == pInterop))
  {
    return FAILED(hr) ? hr : E_FAIL;
  }
  hr = pInterop->lpVtbl->CreateForMonitor(pInterop, hMon, &kAfIidCaptureItem, (void **)ppItem);
  (void)pInterop->lpVtbl->Release(pInterop);
  return hr;
}

static HRESULT af__wgc_create_pool(dm_io af_win_wgc_ctx_st *pstWgc)
{
  static const WCHAR kCls[] = L"Windows.Graphics.Capture.Direct3D11CaptureFramePool";
  HSTRING hCls = NULL;
  af_wgc_pool_s2_t *pStatics = NULL;
  HRESULT hr = E_FAIL;

  hr = WindowsCreateString(kCls, (UINT32)(sizeof(kCls) / sizeof(kCls[0]) - 1u), &hCls);
  if (FAILED(hr))
  {
    return hr;
  }
  hr = RoGetActivationFactory(hCls, &kAfIidPoolStatics2, (void **)&pStatics);
  (void)WindowsDeleteString(hCls);
  if (FAILED(hr) || (NULL == pStatics))
  {
    return FAILED(hr) ? hr : E_FAIL;
  }
  hr = pStatics->lpVtbl->CreateFreeThreaded(
      pStatics, pstWgc->pWinRtDev, DirectXPixelFormat_B8G8R8A8UIntNormalized, 2, pstWgc->stSize,
      &pstWgc->pPool);
  (void)pStatics->lpVtbl->Release(pStatics);
  return hr;
}

static void af__wgc_config_session(dm_io af_wgc_sess_t *pSess, dm_in bool_t bNoCursor,
                                   dm_out bool_t *pbEffNoCursor)
{
  af_wgc_sess2_t *pS2 = NULL;
  af_wgc_sess3_t *pS3 = NULL;
  bool_t bEff = DM_FALSE;

  if (SUCCEEDED(pSess->lpVtbl->QueryInterface(pSess, &kAfIidSession2, (void **)&pS2)) &&
      (NULL != pS2))
  {
    HRESULT hrCur = pS2->lpVtbl->put_IsCursorCaptureEnabled(pS2, bNoCursor ? 0u : 1u);
    if (bNoCursor && SUCCEEDED(hrCur))
    {
      bEff = DM_TRUE;
    }
    (void)pS2->lpVtbl->Release(pS2);
  }
  if (NULL != pbEffNoCursor)
  {
    *pbEffNoCursor = bEff;
  }
  if (SUCCEEDED(pSess->lpVtbl->QueryInterface(pSess, &kAfIidSession3, (void **)&pS3)) &&
      (NULL != pS3))
  {
    (void)pS3->lpVtbl->put_IsBorderRequired(pS3, 0u);
    (void)pS3->lpVtbl->Release(pS3);
  }
}

int af_win_wgc_open(dm_io ID3D11Device *pD3dDev, dm_in HMONITOR hMon, dm_in bool_t bNoCursor,
                    dm_out af_win_wgc_ctx_st **ppOut, dm_out af_win_wgc_open_res_st *pstRes)
{
  af_win_wgc_ctx_st *pstWgc = NULL;
  bool_t bEffNoCursor = DM_FALSE;
  HRESULT hr = S_OK;

  if ((NULL == pD3dDev) || (NULL == hMon) || (NULL == ppOut)) { return DM_INVALID; }
  *ppOut = NULL;
  if (NULL != pstRes) { memset(pstRes, 0, sizeof(*pstRes)); }
  pstWgc = (af_win_wgc_ctx_st *)dm_malloc_tag(sizeof(*pstWgc), AF_TAG_STREAM);
  if (NULL == pstWgc) { return DM_ALLOC; }
  memset(pstWgc, 0, sizeof(*pstWgc));
  pstWgc->pstCb = (af__wgc_cb_obj_st *)dm_malloc_tag(sizeof(*pstWgc->pstCb), AF_TAG_STREAM);
  if (NULL == pstWgc->pstCb) { af_win_wgc_close(pstWgc); return DM_ALLOC; }
  memset(pstWgc->pstCb, 0, sizeof(*pstWgc->pstCb));
  pstWgc->pstCb->lpVtbl = &g_stAfWgcCbVtbl;
  atomic_store(&pstWgc->pstCb->lRef, 1);
  atomic_store(&pstWgc->pstCb->bClosed, DM_FALSE);
  pstWgc->pstCb->hEv = CreateEventW(NULL, FALSE, FALSE, NULL);
  if (NULL == pstWgc->pstCb->hEv) { af_win_wgc_close(pstWgc); return DM_FAILD; }
  hr = af__wgc_wrap_d3d_device(pD3dDev, &pstWgc->pWinRtDev);
  if (SUCCEEDED(hr)) { hr = af__wgc_create_monitor_item(hMon, &pstWgc->pItem); }
  if (SUCCEEDED(hr)) { hr = pstWgc->pItem->lpVtbl->get_Size(pstWgc->pItem, &pstWgc->stSize); }
  if (SUCCEEDED(hr)) { hr = af__wgc_create_pool(pstWgc); }
  if (SUCCEEDED(hr))
  {
    hr = pstWgc->pPool->lpVtbl->add_FrameArrived(
        pstWgc->pPool, (af_wgc_handler_t *)(void *)pstWgc->pstCb, &pstWgc->stToken);
    pstWgc->bHasToken = SUCCEEDED(hr) ? DM_TRUE : DM_FALSE;
  }
  if (SUCCEEDED(hr))
  {
    hr = pstWgc->pPool->lpVtbl->CreateCaptureSession(pstWgc->pPool, pstWgc->pItem, &pstWgc->pSess);
  }
  if (SUCCEEDED(hr))
  {
    af__wgc_config_session(pstWgc->pSess, bNoCursor, &bEffNoCursor);
    hr = pstWgc->pSess->lpVtbl->StartCapture(pstWgc->pSess);
  }
  if (FAILED(hr) || (pstWgc->stSize.Width <= 0) || (pstWgc->stSize.Height <= 0))
  {
    DM_LOG_WARN("wgc open failed hr=0x%08lx", (unsigned long)hr);
    af_win_wgc_close(pstWgc);
    return DM_FAILD;
  }
  if (NULL != pstRes)
  {
    pstRes->u32W = (uint32)pstWgc->stSize.Width;
    pstRes->u32H = (uint32)pstWgc->stSize.Height;
    pstRes->bEffNoCursor = bEffNoCursor;
  }
  *ppOut = pstWgc;
  return DM_SUCCESS;
}

static af_wgc_frame_t *af__wgc_pop_latest(dm_io af_win_wgc_ctx_st *pstWgc)
{
  af_wgc_frame_t *pLatest = NULL;
  af_wgc_frame_t *pNext = NULL;

  while (SUCCEEDED(pstWgc->pPool->lpVtbl->TryGetNextFrame(pstWgc->pPool, &pNext)) &&
         (NULL != pNext))
  {
    if (NULL != pLatest)
    {
      af__wgc_close_iface((IUnknown *)pLatest);
      (void)pLatest->lpVtbl->Release(pLatest);
    }
    pLatest = pNext;
    pNext = NULL;
  }
  return pLatest;
}

int af_win_wgc_acquire(dm_io af_win_wgc_ctx_st *pstWgc, dm_io ID3D11DeviceContext *pCtx,
                       dm_io ID3D11Texture2D *pDstTex, dm_in uint32 u32TimeoutMs,
                       dm_out bool_t *pbSizeChanged)
{
  af_wgc_frame_t *pFrame = NULL;
  af_wgc_d3d_surf_t *pSurf = NULL;
  af_wgc_dxgi_access_t *pAcc = NULL;
  ID3D11Texture2D *pSrc = NULL;
  struct __x_ABI_CWindows_CGraphics_CSizeInt32 stSz;
  int iRc = DM_TIMEOUT;

  if (NULL != pbSizeChanged)
  {
    *pbSizeChanged = DM_FALSE;
  }
  if ((NULL == pstWgc) || (NULL == pCtx) || (NULL == pDstTex))
  {
    return DM_INVALID;
  }
  pFrame = af__wgc_pop_latest(pstWgc);
  if ((NULL == pFrame) && (u32TimeoutMs > 0u))
  {
    if (WAIT_OBJECT_0 == WaitForSingleObject(pstWgc->pstCb->hEv, (DWORD)u32TimeoutMs))
    {
      pFrame = af__wgc_pop_latest(pstWgc);
    }
  }
  if (NULL == pFrame)
  {
    return DM_TIMEOUT;
  }
  memset(&stSz, 0, sizeof(stSz));
  (void)pFrame->lpVtbl->get_ContentSize(pFrame, &stSz);
  if ((stSz.Width != pstWgc->stSize.Width) || (stSz.Height != pstWgc->stSize.Height))
  {
    HRESULT hrRec = S_OK;
    pstWgc->stSize = stSz;
    hrRec = pstWgc->pPool->lpVtbl->Recreate(pstWgc->pPool, pstWgc->pWinRtDev,
                                            DirectXPixelFormat_B8G8R8A8UIntNormalized, 2, stSz);
    if (FAILED(hrRec))
    {
      DM_LOG_WARN("wgc frame pool Recreate failed hr=0x%08lx size=%dx%d", (unsigned long)hrRec,
                  (int)stSz.Width, (int)stSz.Height);
    }
    if (NULL != pbSizeChanged)
    {
      *pbSizeChanged = DM_TRUE;
    }
    iRc = DM_BUSY;
  }
  else
  {
    HRESULT hrSurf = pFrame->lpVtbl->get_Surface(pFrame, &pSurf);
    iRc = DM_FAILD;
    if (SUCCEEDED(hrSurf) && (NULL != pSurf))
    {
      hrSurf = pSurf->lpVtbl->QueryInterface(pSurf, &kAfIidDxgiAccess, (void **)&pAcc);
      if (SUCCEEDED(hrSurf) && (NULL != pAcc))
      {
        hrSurf = pAcc->lpVtbl->GetInterface(pAcc, &IID_ID3D11Texture2D, (void **)&pSrc);
        if (SUCCEEDED(hrSurf) && (NULL != pSrc))
        {
          ID3D11DeviceContext_CopyResource(pCtx, (ID3D11Resource *)pDstTex, (ID3D11Resource *)pSrc);
          ID3D11Texture2D_Release(pSrc);
          iRc = DM_SUCCESS;
        }
        (void)pAcc->lpVtbl->Release(pAcc);
      }
      (void)pSurf->lpVtbl->Release(pSurf);
    }
    if (DM_SUCCESS != iRc)
    {
      DM_LOG_WARN("wgc frame surface acquire failed hr=0x%08lx", (unsigned long)hrSurf);
    }
  }
  af__wgc_close_iface((IUnknown *)pFrame);
  (void)pFrame->lpVtbl->Release(pFrame);
  return iRc;
}

/* ============================ WGC 管线捕获设备与共享纹理绑定 ============================ */

static bool_t af__wgc_warn_allow(dm_io _Atomic uint64 *pu64LastMs)
{
  uint64 u64Now = GetTickCount64();
  uint64 u64Prev = atomic_load(pu64LastMs);

  if ((0u != u64Prev) && (u64Now >= u64Prev) && ((u64Now - u64Prev) < 2000ULL))
  {
    return DM_FALSE;
  }
  return atomic_compare_exchange_strong(pu64LastMs, &u64Prev, (0u == u64Now) ? 1u : u64Now)
             ? DM_TRUE
             : DM_FALSE;
}

void af_win_pipe_release_wgc(dm_io af_win_pipe_st *pstP)
{
  if (NULL == pstP) { return; }
  if (NULL != pstP->stCap.pstWgc)
  {
    af_win_wgc_close(pstP->stCap.pstWgc);
    pstP->stCap.pstWgc = NULL;
  }
  af_win_pipe_rel((void **)&pstP->stCap.pCapMutex);
  af_win_pipe_rel((void **)&pstP->stCap.pCapSharedTex);
  af_win_pipe_rel((void **)&pstP->stCap.pRawDeskTex);
  af_win_pipe_rel((void **)&pstP->stCap.pCapCtx);
  af_win_pipe_rel((void **)&pstP->stCap.pCapDev);
  pstP->stCap.bUseWgc = DM_FALSE;
}

int af_win_pipe_open_wgc(dm_io af_win_pipe_st *pstP, dm_io IDXGIAdapter1 *pAdp)
{
  static _Atomic uint64 s_u64WarnMs = 0u;
  D3D_FEATURE_LEVEL eLvl = D3D_FEATURE_LEVEL_11_0;
  ID3D10Multithread *pMt = NULL;
  af_win_wgc_open_res_st stRes;
  HRESULT hr = D3D11CreateDevice((IDXGIAdapter *)pAdp, D3D_DRIVER_TYPE_UNKNOWN, NULL,
                                 D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0u, D3D11_SDK_VERSION,
                                 &pstP->stCap.pCapDev, &eLvl, &pstP->stCap.pCapCtx);

  if (FAILED(hr))
  {
    if (af__wgc_warn_allow(&s_u64WarnMs))
    {
      DM_LOG_WARN("create_devices wgc D3D11CreateDevice failed hr=0x%08lx", (unsigned long)hr);
    }
    return DM_FAILD;
  }
  if (SUCCEEDED(ID3D11Device_QueryInterface(pstP->stCap.pCapDev, &IID_ID3D10Multithread,
                                            (void **)&pMt)) &&
      (NULL != pMt))
  {
    (void)ID3D10Multithread_SetMultithreadProtected(pMt, TRUE);
    ID3D10Multithread_Release(pMt);
  }
  memset(&stRes, 0, sizeof(stRes));
  if (DM_SUCCESS != af_win_wgc_open(pstP->stCap.pCapDev, pstP->stCap.hMon, pstP->stCur.bNoCursor,
                                    &pstP->stCap.pstWgc, &stRes))
  {
    af_win_pipe_release_wgc(pstP);
    return DM_FAILD;
  }
  pstP->stCap.u32SrcW = stRes.u32W;
  pstP->stCap.u32SrcH = stRes.u32H;
  pstP->stCur.bEffNoCursor = stRes.bEffNoCursor;
  pstP->stCap.bUseWgc = DM_TRUE;
  pstP->stCap.stFsm.bUseWgc = DM_TRUE;
  pstP->stCur.bLastDrawCur = pstP->stCur.bEffNoCursor ? DM_FALSE : DM_TRUE;
  return DM_SUCCESS;
}

int af_win_pipe_bind_wgc_shared(dm_io af_win_pipe_st *pstP)
{
  D3D11_TEXTURE2D_DESC stTd;
  HRESULT hr = S_OK;

  memset(&stTd, 0, sizeof(stTd));
  stTd.Width = pstP->stCap.u32SrcW;
  stTd.Height = pstP->stCap.u32SrcH;
  stTd.MipLevels = 1u;
  stTd.ArraySize = 1u;
  stTd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  stTd.SampleDesc.Count = 1u;
  stTd.Usage = D3D11_USAGE_DEFAULT;
  stTd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  hr = ID3D11Device_CreateTexture2D(pstP->stCap.pCapDev, &stTd, NULL, &pstP->stCap.pRawDeskTex);
  if (SUCCEEDED(hr))
  {
    hr = ID3D11Device_OpenSharedResource(pstP->stCap.pCapDev, pstP->stEnc.hSharedHandle,
                                         &IID_ID3D11Texture2D,
                                         (void **)&pstP->stCap.pCapSharedTex);
  }
  if (SUCCEEDED(hr))
  {
    hr = ID3D11Texture2D_QueryInterface(pstP->stCap.pCapSharedTex, &IID_IDXGIKeyedMutex,
                                        (void **)&pstP->stCap.pCapMutex);
  }
  if (FAILED(hr))
  {
    DM_LOG_WARN("wgc bind shared failed hr=0x%08lx", (unsigned long)hr);
    return DM_FAILD;
  }
  return DM_SUCCESS;
}

bool_t af_win_pipe_upload_shared(dm_io af_win_pipe_st *pstP, dm_io ID3D11Texture2D *pSrcTex)
{
  static _Atomic uint64 s_u64WarnMs = 0u;
  bool_t bLocked = DM_FALSE;

  if ((NULL == pstP) || (NULL == pSrcTex) || (NULL == pstP->stCap.pCapSharedTex) ||
      (NULL == pstP->stCap.pCapCtx))
  {
    if (af__wgc_warn_allow(&s_u64WarnMs))
    {
      DM_LOG_WARN("upload_shared skipped: invalid capture texture/context");
    }
    return DM_FALSE;
  }
  if (NULL != pstP->stCap.pCapMutex)
  {
    HRESULT hrSync = IDXGIKeyedMutex_AcquireSync(pstP->stCap.pCapMutex, 0u, 100u);
    if (S_OK != hrSync)
    {
      if (af__wgc_warn_allow(&s_u64WarnMs))
      {
        DM_LOG_WARN("upload_shared AcquireSync failed hr=0x%08lx", (unsigned long)hrSync);
      }
      return DM_FALSE;
    }
    bLocked = DM_TRUE;
  }
  ID3D11DeviceContext_CopyResource(pstP->stCap.pCapCtx,
                                   (ID3D11Resource *)pstP->stCap.pCapSharedTex,
                                   (ID3D11Resource *)pSrcTex);
  if (bLocked) { (void)IDXGIKeyedMutex_ReleaseSync(pstP->stCap.pCapMutex, 0u); }
  else { ID3D11DeviceContext_Flush(pstP->stCap.pCapCtx); }
  return DM_TRUE;
}
