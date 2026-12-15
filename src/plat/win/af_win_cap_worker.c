/**
 ******************************************************************************
 * @file    af_win_cap_worker.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows 纯净 DXGI 抓屏 Worker 线程（零 COM/WinRT/MF/UI 污染）与桌面切换恢复状态机。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_cap_worker"

#include "af_win_int.h"
#include <dm/module.h>
#include "af_modules.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <process.h>

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define AF_WIN_CAP_READY_WAIT_MS  2500u
#define AF_WIN_CAP_DESK_CHK_MS    100ULL
#define AF_WIN_CAP_WARN_INT_MS    2000ULL
#define AF_WIN_CAP_PAUSE_SLEEP_MS 10u

typedef struct af__cap_worker_cfg
{
  WCHAR awcDev[CCHDEVICENAME];
  HANDLE hSharedHandle;
  uint32 u32ExpW;
  uint32 u32ExpH;
  uint16 u16Fps;
  bool_t bNoCursor;
  HANDLE hMainWakeEv;
  const _Atomic bool_t *pbPauseCap;
} af__cap_worker_cfg_st;

typedef struct af__cap_dev
{
  ID3D11Device *pCapDev;
  ID3D11DeviceContext *pCapCtx;
  ID3D11Texture2D *pRawDeskTex;
  ID3D11Texture2D *pCapSharedTex;
  IDXGIKeyedMutex *pCapMutex;
  IDXGIOutputDuplication *pDupl;
  af_win_cursor_ctx_st *pstCur;
} af__cap_dev_st;

struct af_win_cap_worker
{
  af__cap_worker_cfg_st stCfg;
  HANDLE hThread;
  HANDLE hStopEv;
  HANDLE hReadyEv;
  HANDLE hRedrawEv;
  _Atomic bool_t bRunning;
  _Atomic int32 i32StartRc;
  _Atomic uint32 u32ActualW;
  _Atomic uint32 u32ActualH;
  _Atomic uint64 u64FrameSeq;
  _Atomic bool_t bHaveDesk;
  _Atomic bool_t bLastTinyDirty;
  _Atomic bool_t bWantDrawCur;
  _Atomic uint32 u32CurRedrawSeq;
  _Atomic int32 i32ExitEv;
  _Atomic int32 i32ExitHr;
  uint64 u64StartUs;
  wchar_t awcBoundDesk[128];
};

/* ============================ 纯 C 抓屏恢复状态机（TC-UAC-01） ============================ */

af_win_cap_event_et af_win_cap_classify_hr(dm_in HRESULT hrErr)
{
  if (SUCCEEDED(hrErr)) { return AF_CAP_EV_FRAME; }
  if (DXGI_ERROR_WAIT_TIMEOUT == hrErr) { return AF_CAP_EV_TIMEOUT; }
  if ((DXGI_ERROR_DEVICE_REMOVED == hrErr) || (DXGI_ERROR_DEVICE_RESET == hrErr))
  {
    return AF_CAP_EV_TDR;
  }
  return AF_CAP_EV_CAP_ERR;
}

static af_win_cap_action_et af__cap_fsm_tdr_or_mf(dm_io af_win_cap_fsm_st *pstFsm)
{
  pstFsm->u32TdrFails++;
  if ((pstFsm->u32MaxTdrFails > 0u) && (pstFsm->u32TdrFails >= pstFsm->u32MaxTdrFails))
  {
    return AF_CAP_ACT_FATAL_STOP;
  }
  return AF_CAP_ACT_REBUILD_PIPE;
}

af_win_cap_action_et af_win_cap_fsm_step(dm_io af_win_cap_fsm_st *pstFsm,
                                         dm_in af_win_cap_event_et eEv, dm_in HRESULT hrErr,
                                         dm_in bool_t bDeskChanged)
{
  af_win_cap_event_et eEff = eEv;

  if (NULL == pstFsm) { return AF_CAP_ACT_CONTINUE; }
  if ((AF_CAP_EV_NONE == eEff) && FAILED(hrErr)) { eEff = af_win_cap_classify_hr(hrErr); }
  if ((AF_CAP_EV_CAP_ERR == eEff) &&
      ((DXGI_ERROR_DEVICE_REMOVED == hrErr) || (DXGI_ERROR_DEVICE_RESET == hrErr)))
  {
    eEff = AF_CAP_EV_TDR;
  }
  if ((AF_CAP_EV_FRAME == eEff) || (AF_CAP_EV_TIMEOUT == eEff))
  {
    if (AF_CAP_EV_FRAME == eEff) { pstFsm->u32TdrFails = 0u; }
    if (bDeskChanged)
    {
      pstFsm->bUseWgc = DM_FALSE;
      return AF_CAP_ACT_RESTART_WORKER;
    }
    return AF_CAP_ACT_CONTINUE;
  }
  if ((AF_CAP_EV_DESK_CHG == eEff) || (AF_CAP_EV_CAP_ERR == eEff))
  {
    return AF_CAP_ACT_RESTART_WORKER;
  }
  if (AF_CAP_EV_WGC_NON_DEF == eEff)
  {
    pstFsm->bUseWgc = DM_FALSE;
    return AF_CAP_ACT_RESTART_WORKER;
  }
  if (AF_CAP_EV_SIZE_CHG == eEff) { return AF_CAP_ACT_REBUILD_PIPE; }
  if ((AF_CAP_EV_TDR == eEff) || (AF_CAP_EV_MF_FATAL == eEff))
  {
    return af__cap_fsm_tdr_or_mf(pstFsm);
  }
  if (AF_CAP_EV_WGC_FALLBACK == eEff)
  {
    pstFsm->bUseWgc = DM_TRUE;
    return AF_CAP_ACT_FALLBACK_WGC;
  }
  return AF_CAP_ACT_CONTINUE;
}

/* ============================ Worker 私有设备管理与共享纹理上传 ============================ */

static bool_t af__cap_warn_allow(dm_io _Atomic uint64 *pu64LastMs)
{
  uint64 u64Now = GetTickCount64();
  uint64 u64Prev = atomic_load(pu64LastMs);

  if ((0u != u64Prev) && (u64Now >= u64Prev) && ((u64Now - u64Prev) < AF_WIN_CAP_WARN_INT_MS))
  {
    return DM_FALSE;
  }
  return atomic_compare_exchange_strong(pu64LastMs, &u64Prev, (0u == u64Now) ? 1u : u64Now)
             ? DM_TRUE
             : DM_FALSE;
}

static void af__cap_wide_or_unk(dm_in const wchar_t *pwcIn, dm_out char *pcOut, dm_in size_t uCap)
{
  if ((NULL == pcOut) || (0u == uCap)) { return; }
  if ((NULL == pwcIn) || (L'\0' == pwcIn[0]) ||
      (DM_SUCCESS != af_win_wide_to_utf8(pwcIn, pcOut, uCap)))
  {
    snprintf(pcOut, uCap, "unknown");
  }
}

static void af__cap_dev_release(dm_io af__cap_dev_st *pstDev)
{
  if (NULL == pstDev) { return; }
  af_win_pipe_rel((void **)&pstDev->pDupl);
  if (NULL != pstDev->pstCur)
  {
    af_win_cursor_destroy(pstDev->pstCur);
    pstDev->pstCur = NULL;
  }
  af_win_pipe_rel((void **)&pstDev->pCapMutex);
  af_win_pipe_rel((void **)&pstDev->pCapSharedTex);
  af_win_pipe_rel((void **)&pstDev->pRawDeskTex);
  af_win_pipe_rel((void **)&pstDev->pCapCtx);
  af_win_pipe_rel((void **)&pstDev->pCapDev);
}

static bool_t af__cap_upload_shared(dm_io af__cap_dev_st *pstDev, dm_in bool_t bDrawCur)
{
  static _Atomic uint64 s_u64WarnMs = 0u;
  HRESULT hrSync = S_OK;

  if ((NULL == pstDev) || (NULL == pstDev->pRawDeskTex) || (NULL == pstDev->pCapSharedTex) ||
      (NULL == pstDev->pCapCtx) || (NULL == pstDev->pCapMutex))
  {
    return DM_FALSE;
  }
  hrSync = IDXGIKeyedMutex_AcquireSync(pstDev->pCapMutex, 0u, 100u);
  if (S_OK != hrSync)
  {
    if (af__cap_warn_allow(&s_u64WarnMs))
    {
      DM_LOG_WARN("cap_worker AcquireSync failed hr=0x%08lx", (unsigned long)hrSync);
    }
    return DM_FALSE;
  }
  ID3D11DeviceContext_CopyResource(pstDev->pCapCtx, (ID3D11Resource *)pstDev->pCapSharedTex,
                                   (ID3D11Resource *)pstDev->pRawDeskTex);
  if (bDrawCur && (NULL != pstDev->pstCur))
  {
    af_win_cursor_draw_d3d(pstDev->pstCur, pstDev->pCapDev, pstDev->pCapCtx, pstDev->pCapSharedTex);
  }
  (void)IDXGIKeyedMutex_ReleaseSync(pstDev->pCapMutex, 0u);
  return DM_TRUE;
}

static bool_t af__cap_desk_changed(dm_in const wchar_t *pwcBound, dm_out char *pcCurUtf8,
                                   dm_in size_t uCurCap)
{
  wchar_t awcCur[128];

  memset(awcCur, 0, sizeof(awcCur));
  if (!af_win_input_desktop_name(awcCur, sizeof(awcCur) / sizeof(awcCur[0])))
  {
    snprintf(pcCurUtf8, uCurCap, "inaccessible");
    return (0 == _wcsicmp(pwcBound, L"Default")) ? DM_TRUE : DM_FALSE;
  }
  af__cap_wide_or_unk(awcCur, pcCurUtf8, uCurCap);
  return (0 != _wcsicmp(awcCur, pwcBound)) ? DM_TRUE : DM_FALSE;
}

static int af__cap_open_shared_and_raw(dm_io af_win_cap_worker_st *pstW,
                                       dm_io af__cap_dev_st *pstDev, dm_in uint32 u32W,
                                       dm_in uint32 u32H)
{
  D3D11_TEXTURE2D_DESC stTd;
  HRESULT hr = S_OK;

  hr = ID3D11Device_OpenSharedResource(pstDev->pCapDev, pstW->stCfg.hSharedHandle,
                                       &IID_ID3D11Texture2D, (void **)&pstDev->pCapSharedTex);
  if (SUCCEEDED(hr))
  {
    hr = ID3D11Texture2D_QueryInterface(pstDev->pCapSharedTex, &IID_IDXGIKeyedMutex,
                                        (void **)&pstDev->pCapMutex);
  }
  if (SUCCEEDED(hr))
  {
    memset(&stTd, 0, sizeof(stTd));
    stTd.Width = u32W;
    stTd.Height = u32H;
    stTd.MipLevels = 1u;
    stTd.ArraySize = 1u;
    stTd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    stTd.SampleDesc.Count = 1u;
    stTd.Usage = D3D11_USAGE_DEFAULT;
    stTd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    hr = ID3D11Device_CreateTexture2D(pstDev->pCapDev, &stTd, NULL, &pstDev->pRawDeskTex);
  }
  if (FAILED(hr))
  {
    DM_LOG_WARN("cap_worker shared/raw tex open failed hr=0x%08lx", (unsigned long)hr);
    atomic_store(&pstW->i32ExitEv, (int32)af_win_cap_classify_hr(hr));
    atomic_store(&pstW->i32ExitHr, (int32)hr);
    return DM_FAILD;
  }
  pstDev->pstCur = af_win_cursor_create();
  return DM_SUCCESS;
}

static int af__cap_dev_init(dm_io af_win_cap_worker_st *pstW, dm_io af__cap_dev_st *pstDev,
                            dm_in bool_t bBoundDef)
{
  IDXGIAdapter1 *pAdp = NULL;
  IDXGIOutput1 *pOut1 = NULL;
  LUID stLuid;
  D3D_FEATURE_LEVEL eLvl = D3D_FEATURE_LEVEL_11_0;
  DXGI_OUTDUPL_DESC stDd;
  HRESULT hr = S_OK;
  char acDesk[64];

  af__cap_wide_or_unk(pstW->awcBoundDesk, acDesk, sizeof(acDesk));
  hr = af_win_pipe_find_adapter_output(pstW->stCfg.awcDev, &pAdp, &pOut1, &stLuid);
  if (FAILED(hr))
  {
    atomic_store(&pstW->i32ExitEv, (int32)AF_CAP_EV_CAP_ERR);
    atomic_store(&pstW->i32ExitHr, (int32)hr);
    return DM_BUSY;
  }
  hr = D3D11CreateDevice((IDXGIAdapter *)pAdp, D3D_DRIVER_TYPE_UNKNOWN, NULL,
                         D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0u, D3D11_SDK_VERSION,
                         &pstDev->pCapDev, &eLvl, &pstDev->pCapCtx);
  af_win_pipe_rel((void **)&pAdp);
  if (FAILED(hr))
  {
    af_win_pipe_rel((void **)&pOut1);
    DM_LOG_WARN("cap_worker D3D11CreateDevice failed hr=0x%08lx desk=%s", (unsigned long)hr, acDesk);
    atomic_store(&pstW->i32ExitEv, (int32)af_win_cap_classify_hr(hr));
    atomic_store(&pstW->i32ExitHr, (int32)hr);
    return DM_FAILD;
  }
  hr = IDXGIOutput1_DuplicateOutput(pOut1, (IUnknown *)pstDev->pCapDev, &pstDev->pDupl);
  af_win_pipe_rel((void **)&pOut1);
  if (FAILED(hr) || (NULL == pstDev->pDupl))
  {
    bool_t bTdr = ((DXGI_ERROR_DEVICE_REMOVED == hr) || (DXGI_ERROR_DEVICE_RESET == hr)) ? DM_TRUE
                                                                                          : DM_FALSE;
    bool_t bRetryDxgi = ((!bBoundDef) || (E_ACCESSDENIED == hr) ||
                         (DXGI_ERROR_SESSION_DISCONNECTED == hr))
                            ? DM_TRUE
                            : DM_FALSE;
    DM_LOG_WARN("cap_worker DuplicateOutput failed hr=0x%08lx desk=%s default=%d", (unsigned long)hr,
                acDesk, (int)bBoundDef);
    atomic_store(&pstW->i32ExitHr, (int32)hr);
    if (bTdr) { atomic_store(&pstW->i32ExitEv, (int32)AF_CAP_EV_TDR); return DM_IO; }
    if (bRetryDxgi) { atomic_store(&pstW->i32ExitEv, (int32)AF_CAP_EV_CAP_ERR); return DM_BUSY; }
    atomic_store(&pstW->i32ExitEv, (int32)AF_CAP_EV_WGC_FALLBACK);
    return DM_FAILD;
  }
  memset(&stDd, 0, sizeof(stDd));
  IDXGIOutputDuplication_GetDesc(pstDev->pDupl, &stDd);
  atomic_store(&pstW->u32ActualW, stDd.ModeDesc.Width);
  atomic_store(&pstW->u32ActualH, stDd.ModeDesc.Height);
  if ((0u != pstW->stCfg.u32ExpW) && ((stDd.ModeDesc.Width != pstW->stCfg.u32ExpW) ||
                                      (stDd.ModeDesc.Height != pstW->stCfg.u32ExpH)))
  {
    DM_LOG_WARN("cap_worker size mismatch exp=%ux%u actual=%ux%u desk=%s", pstW->stCfg.u32ExpW,
                pstW->stCfg.u32ExpH, stDd.ModeDesc.Width, stDd.ModeDesc.Height, acDesk);
    atomic_store(&pstW->i32ExitEv, (int32)AF_CAP_EV_SIZE_CHG);
    return DM_BUSY;
  }
  return af__cap_open_shared_and_raw(pstW, pstDev, stDd.ModeDesc.Width, stDd.ModeDesc.Height);
}

bool_t af_win_cap_dirty_is_tiny(dm_in const RECT *pastRects, dm_in uint32 u32Cnt,
                                dm_in uint32 u32SrcW, dm_in uint32 u32SrcH)
{
  uint64 u64Area = 0u;
  uint32 i = 0u;

  if ((NULL == pastRects) || (0u == u32Cnt) || (0u == u32SrcW) || (0u == u32SrcH))
  {
    return DM_FALSE;
  }
  for (i = 0u; i < u32Cnt; i++)
  {
    LONG lL = (pastRects[i].left < 0) ? 0 : pastRects[i].left;
    LONG lT = (pastRects[i].top < 0) ? 0 : pastRects[i].top;
    LONG lR = (pastRects[i].right > (LONG)u32SrcW) ? (LONG)u32SrcW : pastRects[i].right;
    LONG lB = (pastRects[i].bottom > (LONG)u32SrcH) ? (LONG)u32SrcH : pastRects[i].bottom;
    if ((lR > lL) && (lB > lT))
    {
      u64Area += (uint64)(lR - lL) * (uint64)(lB - lT);
      if (u64Area > 16384ULL) { return DM_FALSE; }
    }
  }
  return (u64Area > 0ULL) ? DM_TRUE : DM_FALSE;
}

static bool_t af__cap_probe_tiny_dirty(dm_io IDXGIOutputDuplication *pDupl,
                                       dm_in const DXGI_OUTDUPL_FRAME_INFO *pstFi,
                                       dm_in uint32 u32SrcW, dm_in uint32 u32SrcH)
{
  RECT astDirty[8];
  DXGI_OUTDUPL_MOVE_RECT stMove;
  UINT uMoveBytes = 0u;
  UINT uDirtyBytes = 0u;

  if ((NULL == pDupl) || (NULL == pstFi) || (0u == pstFi->TotalMetadataBufferSize) ||
      (pstFi->TotalMetadataBufferSize > (UINT)sizeof(astDirty)))
  {
    return DM_FALSE;
  }
  if (FAILED(IDXGIOutputDuplication_GetFrameMoveRects(pDupl, (UINT)sizeof(stMove), &stMove,
                                                      &uMoveBytes)) ||
      (uMoveBytes > 0u))
  {
    return DM_FALSE;
  }
  if (FAILED(IDXGIOutputDuplication_GetFrameDirtyRects(pDupl, (UINT)sizeof(astDirty), astDirty,
                                                       &uDirtyBytes)))
  {
    return DM_FALSE;
  }
  return af_win_cap_dirty_is_tiny(astDirty, uDirtyBytes / (UINT)sizeof(RECT), u32SrcW, u32SrcH);
}

static void af__cap_log_first_frame(dm_in const af_win_cap_worker_st *pstW)
{
  uint64 u64NowUs = dm_hrtime() / 1000ULL;
  uint64 u64ElMs =
      (u64NowUs >= pstW->u64StartUs) ? ((u64NowUs - pstW->u64StartUs) / 1000ULL) : 0ULL;
  char acDesk[64];

  af__cap_wide_or_unk(pstW->awcBoundDesk, acDesk, sizeof(acDesk));
  DM_LOG_INFO("cap_worker bound desk=%s src=%ux%u first_frame=%llums", acDesk,
              atomic_load(&pstW->u32ActualW), atomic_load(&pstW->u32ActualH),
              (unsigned long long)u64ElMs);
}

static bool_t af__cap_step_frame(dm_io af_win_cap_worker_st *pstW, dm_io af__cap_dev_st *pstDev,
                                 dm_io bool_t *pbHaveDesk, dm_io uint64 *pu64LastDeskMs)
{
  DXGI_OUTDUPL_FRAME_INFO stFi;
  IDXGIResource *pRes = NULL;
  ID3D11Texture2D *pTex = NULL;
  uint32 u32WaitMs = (pstW->stCfg.u16Fps > 60u) ? 8u : 16u;
  HRESULT hr = S_OK;
  bool_t bHasImg = DM_FALSE;
  bool_t bTinyDirty = DM_FALSE;
  bool_t bDrawCur = DM_FALSE;
  char acBound[64];
  char acCur[64];

  memset(&stFi, 0, sizeof(stFi));
  hr = IDXGIOutputDuplication_AcquireNextFrame(pstDev->pDupl, u32WaitMs, &stFi, &pRes);
  if (FAILED(hr))
  {
    if (DXGI_ERROR_WAIT_TIMEOUT == hr)
    {
      *pu64LastDeskMs = GetTickCount64();
      if (af__cap_desk_changed(pstW->awcBoundDesk, acCur, sizeof(acCur)))
      {
        af__cap_wide_or_unk(pstW->awcBoundDesk, acBound, sizeof(acBound));
        DM_LOG_WARN("cap_worker desktop changed %s -> %s on timeout", acBound, acCur);
        atomic_store(&pstW->i32ExitEv, (int32)AF_CAP_EV_DESK_CHG);
        return DM_FALSE;
      }
      return DM_TRUE;
    }
    af__cap_wide_or_unk(pstW->awcBoundDesk, acBound, sizeof(acBound));
    (void)af__cap_desk_changed(pstW->awcBoundDesk, acCur, sizeof(acCur));
    DM_LOG_WARN("cap_worker AcquireNextFrame failed hr=0x%08lx bound=%s cur=%s", (unsigned long)hr,
                acBound, acCur);
    atomic_store(&pstW->i32ExitEv, (int32)af_win_cap_classify_hr(hr));
    atomic_store(&pstW->i32ExitHr, (int32)hr);
    return DM_FALSE;
  }
  (void)af_win_cursor_update_dxgi(pstDev->pstCur, pstDev->pDupl, &stFi);
  bHasImg = ((0 != stFi.LastPresentTime.QuadPart) || (stFi.AccumulatedFrames > 0u)) ? DM_TRUE
                                                                                     : DM_FALSE;
  if (bHasImg && (NULL != pRes) &&
      SUCCEEDED(IDXGIResource_QueryInterface(pRes, &IID_ID3D11Texture2D, (void **)&pTex)))
  {
    bool_t bPrevHave = *pbHaveDesk;
    ID3D11DeviceContext_CopyResource(pstDev->pCapCtx, (ID3D11Resource *)pstDev->pRawDeskTex,
                                     (ID3D11Resource *)pTex);
    ID3D11Texture2D_Release(pTex);
    if (bPrevHave)
    {
      bTinyDirty = af__cap_probe_tiny_dirty(pstDev->pDupl, &stFi, atomic_load(&pstW->u32ActualW),
                                            atomic_load(&pstW->u32ActualH));
    }
    else
    {
      af__cap_log_first_frame(pstW);
    }
    *pbHaveDesk = DM_TRUE;
    atomic_store(&pstW->bHaveDesk, DM_TRUE);
  }
  af_win_pipe_rel((void **)&pRes);
  (void)IDXGIOutputDuplication_ReleaseFrame(pstDev->pDupl);
  bDrawCur = atomic_load(&pstW->bWantDrawCur);
  if ((*pbHaveDesk) && (bHasImg || (bDrawCur && (0 != stFi.LastMouseUpdateTime.QuadPart))))
  {
    atomic_store(&pstW->bLastTinyDirty, bHasImg ? bTinyDirty : DM_TRUE);
    if (af__cap_upload_shared(pstDev, bDrawCur))
    {
      atomic_fetch_add(&pstW->u64FrameSeq, 1u);
      if (NULL != pstW->stCfg.hMainWakeEv) { (void)SetEvent(pstW->stCfg.hMainWakeEv); }
    }
  }
  return DM_TRUE;
}

static void af__cap_worker_loop(dm_io af_win_cap_worker_st *pstW, dm_io af__cap_dev_st *pstDev)
{
  bool_t bHaveDesk = DM_FALSE;
  uint32 u32SeenCurSeq = atomic_load(&pstW->u32CurRedrawSeq);
  uint64 u64LastDeskMs = GetTickCount64();

  while (WAIT_OBJECT_0 != WaitForSingleObject(pstW->hStopEv, 0u))
  {
    uint32 u32CurSeq = atomic_load(&pstW->u32CurRedrawSeq);
    uint64 u64NowMs = GetTickCount64();

    if ((NULL != pstW->stCfg.pbPauseCap) && atomic_load(pstW->stCfg.pbPauseCap))
    {
      HANDLE ahP[2] = {pstW->hStopEv, pstW->hRedrawEv};
      (void)WaitForMultipleObjects(2u, ahP, FALSE, AF_WIN_CAP_PAUSE_SLEEP_MS);
      continue;
    }
    if ((u32CurSeq != u32SeenCurSeq) && bHaveDesk)
    {
      u32SeenCurSeq = u32CurSeq;
      if (af__cap_upload_shared(pstDev, atomic_load(&pstW->bWantDrawCur)))
      {
        atomic_fetch_add(&pstW->u64FrameSeq, 1u);
        if (NULL != pstW->stCfg.hMainWakeEv) { (void)SetEvent(pstW->stCfg.hMainWakeEv); }
      }
    }
    if (!af__cap_step_frame(pstW, pstDev, &bHaveDesk, &u64LastDeskMs)) { break; }
    if ((u64NowMs >= u64LastDeskMs) && ((u64NowMs - u64LastDeskMs) >= AF_WIN_CAP_DESK_CHK_MS))
    {
      char acCur[64];
      char acBound[64];
      u64LastDeskMs = u64NowMs;
      if (af__cap_desk_changed(pstW->awcBoundDesk, acCur, sizeof(acCur)))
      {
        af__cap_wide_or_unk(pstW->awcBoundDesk, acBound, sizeof(acBound));
        DM_LOG_WARN("cap_worker desktop changed %s -> %s on poll", acBound, acCur);
        atomic_store(&pstW->i32ExitEv, (int32)AF_CAP_EV_DESK_CHG);
        break;
      }
    }
  }
}

static unsigned __stdcall af__cap_worker_thread(void *pvArg)
{
  af_win_cap_worker_st *pstW = (af_win_cap_worker_st *)pvArg;
  af__cap_dev_st stDev;
  bool_t bBoundDef = DM_FALSE;
  bool_t bAttached = DM_FALSE;
  int iRc = DM_FAILD;

  /* 入口第一条 Win32 调用：纯净线程零 UI/COM/WinRT 状态，先绑当前活动桌面 */
  pstW->u64StartUs = dm_hrtime() / 1000ULL;
  bAttached = af_win_attach_input_desktop_ex(
      &bBoundDef, pstW->awcBoundDesk, sizeof(pstW->awcBoundDesk) / sizeof(pstW->awcBoundDesk[0]));
  (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
  memset(&stDev, 0, sizeof(stDev));
  if (!bAttached)
  {
    atomic_store(&pstW->i32ExitEv, (int32)AF_CAP_EV_CAP_ERR);
    atomic_store(&pstW->i32ExitHr, (int32)E_ACCESSDENIED);
    atomic_store(&pstW->i32StartRc, DM_BUSY);
    (void)SetEvent(pstW->hReadyEv);
    if (NULL != pstW->stCfg.hMainWakeEv) { (void)SetEvent(pstW->stCfg.hMainWakeEv); }
    return 0u;
  }
  iRc = af__cap_dev_init(pstW, &stDev, bBoundDef);
  atomic_store(&pstW->i32StartRc, iRc);
  if (DM_SUCCESS == iRc)
  {
    atomic_store(&pstW->bRunning, DM_TRUE);
    (void)SetEvent(pstW->hReadyEv);
    af__cap_worker_loop(pstW, &stDev);
  }
  else
  {
    (void)SetEvent(pstW->hReadyEv);
  }
  af__cap_dev_release(&stDev);
  atomic_store(&pstW->bRunning, DM_FALSE);
  if (NULL != pstW->stCfg.hMainWakeEv) { (void)SetEvent(pstW->stCfg.hMainWakeEv); }
  return 0u;
}

/* ============================ 公开 Worker 控制与统一抓帧步进接口 ============================ */

void af_win_cap_worker_stop(dm_io af_win_pipe_st *pstP)
{
  af_win_cap_worker_st *pstW = NULL;

  if ((NULL == pstP) || (NULL == pstP->stCap.pstCapWk)) { return; }
  pstW = pstP->stCap.pstCapWk;
  pstP->stCap.pstCapWk = NULL;
  if (NULL != pstW->hStopEv) { (void)SetEvent(pstW->hStopEv); }
  if (NULL != pstW->hRedrawEv) { (void)SetEvent(pstW->hRedrawEv); }
  if (NULL != pstW->hThread)
  {
    (void)WaitForSingleObject(pstW->hThread, INFINITE);
    (void)CloseHandle(pstW->hThread);
  }
  if (NULL != pstW->hStopEv) { (void)CloseHandle(pstW->hStopEv); }
  if (NULL != pstW->hReadyEv) { (void)CloseHandle(pstW->hReadyEv); }
  if (NULL != pstW->hRedrawEv) { (void)CloseHandle(pstW->hRedrawEv); }
  dm_free_tag(pstW);
}

int af_win_cap_worker_start(dm_io af_win_pipe_st *pstP, dm_out af_win_cap_event_et *peEvOut)
{
  af_win_cap_worker_st *pstW = NULL;
  uintptr_t uTh = 0u;
  int iRc = DM_FAILD;

  if (NULL != peEvOut) { *peEvOut = AF_CAP_EV_NONE; }
  if ((NULL == pstP) || (NULL == pstP->stEnc.hSharedHandle)) { return DM_INVALID; }
  af_win_cap_worker_stop(pstP);
  pstW = (af_win_cap_worker_st *)dm_malloc_tag(sizeof(*pstW), AF_TAG_STREAM);
  if (NULL == pstW) { return DM_ALLOC; }
  memset(pstW, 0, sizeof(*pstW));
  memcpy(pstW->stCfg.awcDev, pstP->stCap.awcDev, sizeof(pstW->stCfg.awcDev));
  pstW->stCfg.hSharedHandle = pstP->stEnc.hSharedHandle;
  pstW->stCfg.u32ExpW = pstP->stCap.u32SrcW;
  pstW->stCfg.u32ExpH = pstP->stCap.u32SrcH;
  pstW->stCfg.u16Fps = pstP->stPace.u16Fps;
  pstW->stCfg.bNoCursor = pstP->stCur.bNoCursor;
  pstW->stCfg.hMainWakeEv = pstP->stCap.hMainWakeEv;
  pstW->stCfg.pbPauseCap = pstP->stCap.pbPauseCap;
  atomic_store(&pstW->bWantDrawCur, pstP->stCur.bLastDrawCur);
  atomic_store(&pstW->i32StartRc, DM_TIMEOUT);
  pstW->hStopEv = CreateEventW(NULL, TRUE, FALSE, NULL);
  pstW->hReadyEv = CreateEventW(NULL, TRUE, FALSE, NULL);
  pstW->hRedrawEv = CreateEventW(NULL, FALSE, FALSE, NULL);
  pstP->stCap.pstCapWk = pstW;
  if ((NULL == pstW->hStopEv) || (NULL == pstW->hReadyEv) || (NULL == pstW->hRedrawEv))
  {
    af_win_cap_worker_stop(pstP);
    return DM_FAILD;
  }
  uTh = _beginthreadex(NULL, 0u, af__cap_worker_thread, pstW, 0u, NULL);
  if (0u == uTh)
  {
    af_win_cap_worker_stop(pstP);
    return DM_FAILD;
  }
  pstW->hThread = (HANDLE)uTh;
  if (WAIT_OBJECT_0 != WaitForSingleObject(pstW->hReadyEv, AF_WIN_CAP_READY_WAIT_MS))
  {
    DM_LOG_WARN("cap_worker start timed out");
    if (NULL != peEvOut) { *peEvOut = AF_CAP_EV_CAP_ERR; }
    af_win_cap_worker_stop(pstP);
    return DM_TIMEOUT;
  }
  iRc = atomic_load(&pstW->i32StartRc);
  if (DM_SUCCESS != iRc)
  {
    af_win_cap_event_et eEv = (af_win_cap_event_et)atomic_load(&pstW->i32ExitEv);
    uint32 u32Aw = atomic_load(&pstW->u32ActualW);
    uint32 u32Ah = atomic_load(&pstW->u32ActualH);
    if ((AF_CAP_EV_SIZE_CHG == eEv) && (u32Aw > 0u) && (u32Ah > 0u))
    {
      pstP->stCap.u32SrcW = u32Aw;
      pstP->stCap.u32SrcH = u32Ah;
    }
    if (NULL != peEvOut) { *peEvOut = eEv; }
    af_win_cap_worker_stop(pstP);
    return iRc;
  }
  pstP->stCur.bEffNoCursor = pstP->stCur.bNoCursor ? DM_TRUE : DM_FALSE;
  pstP->stCap.bUseWgc = DM_FALSE;
  pstP->stCap.u64SeenCapSeq = 0u;
  return DM_SUCCESS;
}

static void af__cap_step_wgc(dm_io af_win_pipe_st *pstP, dm_in uint32 u32WaitMs,
                             dm_out af_win_cap_step_res_st *pstRes)
{
  bool_t bSzChg = DM_FALSE;
  int iStep = af_win_wgc_acquire(pstP->stCap.pstWgc, pstP->stCap.pCapCtx, pstP->stCap.pRawDeskTex,
                                 u32WaitMs, &bSzChg);
  uint64 u64NowMs = GetTickCount64();

  if (DM_SUCCESS == iStep)
  {
    if (af_win_pipe_upload_shared(pstP, pstP->stCap.pRawDeskTex)) { pstRes->bGotFrame = DM_TRUE; }
  }
  else if (bSzChg)
  {
    pstRes->eAct = af_win_cap_fsm_step(&pstP->stCap.stFsm, AF_CAP_EV_SIZE_CHG, S_OK, DM_FALSE);
    return;
  }
  if ((DM_SUCCESS != iStep) || (0u == pstP->stCap.u64WgcDeskChkMs) ||
      ((u64NowMs >= pstP->stCap.u64WgcDeskChkMs) &&
       ((u64NowMs - pstP->stCap.u64WgcDeskChkMs) >= AF_WIN_CAP_DESK_CHK_MS)))
  {
    pstP->stCap.u64WgcDeskChkMs = u64NowMs;
    if (!af_win_input_desktop_is_default())
    {
      pstRes->eAct = af_win_cap_fsm_step(&pstP->stCap.stFsm, AF_CAP_EV_WGC_NON_DEF, S_OK, DM_TRUE);
      pstRes->bDeskChg = DM_TRUE;
      DM_LOG_WARN("wgc detected non-default desktop, switching back to DXGI worker");
    }
  }
}

static void af__cap_step_dxgi(dm_io af_win_pipe_st *pstP, dm_in uint32 u32WaitMs,
                              dm_out af_win_cap_step_res_st *pstRes)
{
  af_win_cap_worker_st *pstW = pstP->stCap.pstCapWk;
  uint64 u64Seq = (NULL != pstW) ? atomic_load(&pstW->u64FrameSeq) : 0u;

  if ((u64Seq == pstP->stCap.u64SeenCapSeq) && (NULL != pstW) && atomic_load(&pstW->bRunning) &&
      (NULL != pstP->stCap.hMainWakeEv))
  {
    (void)WaitForSingleObject(pstP->stCap.hMainWakeEv, u32WaitMs);
    u64Seq = atomic_load(&pstW->u64FrameSeq);
  }
  if (u64Seq != pstP->stCap.u64SeenCapSeq)
  {
    pstP->stCap.u64SeenCapSeq = u64Seq;
    pstP->stCap.u32WorkerRetryStreak = 0u;
    pstRes->bGotFrame = DM_TRUE;
  }
  if ((NULL != pstW) && (!atomic_load(&pstW->bRunning)))
  {
    af_win_cap_event_et eExitEv = (af_win_cap_event_et)atomic_load(&pstW->i32ExitEv);
    HRESULT hrExit = (HRESULT)atomic_load(&pstW->i32ExitHr);
    bool_t bDeskChg = ((AF_CAP_EV_DESK_CHG == eExitEv) || (DXGI_ERROR_ACCESS_LOST == hrExit))
                          ? DM_TRUE
                          : DM_FALSE;
    pstRes->eAct = af_win_cap_fsm_step(&pstP->stCap.stFsm, eExitEv, hrExit, bDeskChg);
    pstRes->bIsTdr = (AF_CAP_EV_TDR == eExitEv) ? DM_TRUE : DM_FALSE;
    pstRes->bDeskChg = bDeskChg;
  }
}

void af_win_cap_step(dm_io af_win_pipe_st *pstP, dm_in uint32 u32WaitMs,
                     dm_out af_win_cap_step_res_st *pstRes)
{
  if (NULL == pstRes) { return; }
  memset(pstRes, 0, sizeof(*pstRes));
  pstRes->eAct = AF_CAP_ACT_CONTINUE;
  if (NULL == pstP) { return; }
  if (pstP->stCap.bUseWgc) { af__cap_step_wgc(pstP, u32WaitMs, pstRes); }
  else { af__cap_step_dxgi(pstP, u32WaitMs, pstRes); }
}

bool_t af_win_cap_worker_last_tiny_dirty(dm_in const af_win_cap_worker_st *pstW)
{
  return ((NULL != pstW) && atomic_load(&pstW->bLastTinyDirty)) ? DM_TRUE : DM_FALSE;
}

void af_win_cap_worker_set_cursor_draw(dm_io af_win_cap_worker_st *pstW, dm_in bool_t bDraw,
                                       dm_in bool_t bForceRedraw)
{
  if (NULL == pstW) { return; }
  atomic_store(&pstW->bWantDrawCur, bDraw);
  if (bForceRedraw)
  {
    atomic_fetch_add(&pstW->u32CurRedrawSeq, 1u);
    if (NULL != pstW->hRedrawEv) { (void)SetEvent(pstW->hRedrawEv); }
  }
}
