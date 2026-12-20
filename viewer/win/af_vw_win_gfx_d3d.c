/**
 * @file    af_vw_win_gfx_d3d.c
 * @brief   Windows 控端 D3D11/DXGI/DirectComposition 初始化、SPS VUI 色彩解析、VP Blit 与末帧纹理缓存。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "vw_win_gfx"

#include "af_vw_win_gfx_internal.h"

#include <string.h>

STDAPI DCompositionCreateDevice(IDXGIDevice *pDxgiDevice, REFIID riid, void **ppDcompDevice);

static const GUID kAfIidDcompDev = {0xc37ea93au, 0xe7aau, 0x450du, {0xb1u, 0x6fu, 0x97u, 0x46u, 0xcbu, 0x04u, 0x07u, 0xf3u}};
static const GUID kAfIidDxgiDev = {0x54ec77fau, 0x1377u, 0x44e6u, {0x8cu, 0x32u, 0x88u, 0xfdu, 0x5fu, 0x44u, 0xc8u, 0x4cu}};
static const GUID kAfIidDxgiFac2 = {0x50c83a1cu, 0xe072u, 0x4c48u, {0x87u, 0xb0u, 0x36u, 0x30u, 0xfau, 0x36u, 0xa6u, 0xd0u}};
static const GUID kAfIidD3d10Mt = {0x9b7e4e00u, 0x342cu, 0x4106u, {0xa1u, 0x9fu, 0x4fu, 0x27u, 0x04u, 0xf6u, 0x89u, 0xf0u}};
static const GUID kAfIidD3d11VidCtx = {0x61f21c45u, 0x3c0eu, 0x4a74u, {0x9cu, 0xeau, 0x67u, 0x10u, 0x0du, 0x9au, 0xd5u, 0xe4u}};
static const GUID kAfIidD3d11Tex2D = {0x6f15aaf2u, 0xd208u, 0x4e89u, {0x9au, 0xb4u, 0x48u, 0x95u, 0x35u, 0xd3u, 0x4fu, 0x9cu}};
static const GUID kAfIidMfDxgiBuf = {0xe7174cfau, 0x1c9eu, 0x48b1u, {0x88u, 0x66u, 0x62u, 0x62u, 0x26u, 0xbfu, 0xc2u, 0x58u}};
static const GUID kAfIidMf2dBuf = {0x7dc9d5f9u, 0x9ed9u, 0x44ecu, {0x9bu, 0xbfu, 0x06u, 0x00u, 0xbbu, 0x58u, 0x9fu, 0xbbu}};

const GUID kAfGfxIidD3d11VidDev = {0x10ec4d5bu, 0x975au, 0x4689u, {0xb9u, 0xe4u, 0xd0u, 0xaau, 0xc3u, 0x0fu, 0xe3u, 0x33u}};
const GUID kAfGfxIidWv2Ctrl = {0x4d00c0d1u, 0x9434u, 0x4eb6u, {0x80u, 0x78u, 0x86u, 0x97u, 0xa5u, 0x60u, 0x33u, 0x4fu}};
const GUID kAfGfxIidWv2CompDone = {0x02fab84bu, 0x1428u, 0x4fb7u, {0xadu, 0x45u, 0x1bu, 0x2eu, 0x64u, 0x73u, 0x61u, 0x84u}};
const GUID kAfGfxMfSubY410 = {0x30313459u, 0x0000u, 0x0010u, {0x80u, 0x00u, 0x00u, 0xaau, 0x00u, 0x38u, 0x9bu, 0x71u}};

typedef struct af__sps_br {
  const uint8 *pu8Buf;
  uint32 u32Bytes;
  uint32 u32BitPos;
} af__sps_br_st;

/* ---- 1. 通用 COM 释放、子类型名称、IID 导出与日志告警 ---- */

void af_vw_win_gfx_rel(dm_io void **ppObj) {
  if ((NULL != ppObj) && (NULL != *ppObj)) {
    IUnknown_Release((IUnknown *)(*ppObj));
    *ppObj = NULL;
  }
}

const char *af_vw_win_gfx_sub_name(dm_in const GUID *pSub) {
  if (NULL == pSub) { return "none"; }
  if (IsEqualGUID(pSub, &MFVideoFormat_NV12)) { return "NV12"; }
  if (IsEqualGUID(pSub, &MFVideoFormat_AYUV)) { return "AYUV"; }
  if (IsEqualGUID(pSub, &kAfGfxMfSubY410)) { return "Y410"; }
  return "other";
}

const char *af_vw_win_gfx_nom_range_name(dm_in UINT32 u32Nom) {
  if ((UINT32)D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255 == u32Nom) { return "full"; }
  if ((UINT32)D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235 == u32Nom) { return "studio"; }
  return "undef";
}

const GUID *af_vw_win_gfx_iid(dm_in uint32 u32Kind) {
  static const GUID *const apstIds[5] = {
      &kAfIidD3d11VidCtx, &kAfGfxIidWv2CompDone, &kAfGfxIidWv2Ctrl, &kAfGfxIidD3d11VidDev, &kAfIidDcompDev};
  return (u32Kind < 5u) ? apstIds[u32Kind] : NULL;
}

void af_vw_win_gfx_dec_warn_hr(dm_io af_vw_dec_rt_st *pstRt, dm_in const char *pcStep, dm_in HRESULT hr) {
  pstRt->u64DecErrCnt++;
  if (dm_diag_warn_allow(&pstRt->stWarnDecNs, DM_DIAG_SLOW_WARN_WIN_NS)) {
    DM_LOG_WARN("[vw_win_gfx] %s failed hr=0x%08lx err_cnt=%llu", pcStep, (unsigned long)hr,
                (unsigned long long)pstRt->u64DecErrCnt);
  }
}

void af_vw_win_gfx_dec_report_444_fallback(dm_io af_vw_dec_rt_st *pstRt, dm_in const char *pcStep,
                                           dm_in HRESULT hr) {
  if ((!pstRt->bWant444) || pstRt->bFirstPresented || pstRt->bReported444Fail) { return; }
  pstRt->bReported444Fail = DM_TRUE;
  DM_LOG_WARN("[vw_win_gfx] 4:4:4 fallback to 4:2:0 at %s: gen=%llu fmt=%s hr=0x%08lx",
              pcStep, (unsigned long long)pstRt->u64Gen, af_vw_win_gfx_sub_name(&pstRt->stOutSub),
              (unsigned long)hr);
  af_client_on_decoder_444_unsupported(pstRt->u64Gen);
}

/* ---- 2. D3D11 / SwapChainForComposition / DirectComposition 初始化与释放（UI 线程） ---- */

bool_t af_vw_win_gfx_vp_supports_in_fmt(dm_io ID3D11VideoDevice *pVidDev, dm_in DXGI_FORMAT eFmt) {
  ID3D11VideoProcessorEnumerator *pEnum = NULL;
  D3D11_VIDEO_PROCESSOR_CONTENT_DESC stCd;
  UINT uSup = 0u;
  bool_t bOk = DM_FALSE;
  if (NULL == pVidDev) { return DM_FALSE; }
  memset(&stCd, 0, sizeof(stCd));
  stCd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
  stCd.InputWidth = 256u;
  stCd.InputHeight = 256u;
  stCd.OutputWidth = 256u;
  stCd.OutputHeight = 256u;
  stCd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_QUALITY;
  if (FAILED(ID3D11VideoDevice_CreateVideoProcessorEnumerator(pVidDev, &stCd, &pEnum)) ||
      (NULL == pEnum)) {
    stCd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    if (FAILED(ID3D11VideoDevice_CreateVideoProcessorEnumerator(pVidDev, &stCd, &pEnum)) ||
        (NULL == pEnum)) {
      return DM_FALSE;
    }
  }
  if (SUCCEEDED(ID3D11VideoProcessorEnumerator_CheckVideoProcessorFormat(pEnum, eFmt, &uSup)) &&
      (0u != (uSup & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT))) {
    bOk = DM_TRUE;
  }
  ID3D11VideoProcessorEnumerator_Release(pEnum);
  return bOk;
}

bool_t af_vw_win_gfx_init_d3d_dcomp(dm_in HWND hWnd, dm_in uint32 u32W, dm_in uint32 u32H) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  D3D_FEATURE_LEVEL aeLv[2] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  ID3D10Multithread *pMt = NULL;
  IDXGIDevice *pDxgiDev = NULL;
  IDXGIAdapter *pAdp = NULL;
  IDXGIFactory2 *pFac = NULL;
  DXGI_SWAP_CHAIN_DESC1 stSc;
  if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL,
                               D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                               aeLv, 2u, D3D11_SDK_VERSION, &pstG->pDev, NULL, &pstG->pCtx))) {
    return DM_FALSE;
  }
  if (SUCCEEDED(ID3D11Device_QueryInterface(pstG->pDev, &kAfIidD3d10Mt, (void **)&pMt)) && (NULL != pMt)) {
    (void)ID3D10Multithread_SetMultithreadProtected(pMt, TRUE);
    af_vw_win_gfx_rel((void **)&pMt);
  }
  (void)ID3D11Device_QueryInterface(pstG->pDev, &kAfGfxIidD3d11VidDev, (void **)&pstG->pVidDev);
  (void)ID3D11DeviceContext_QueryInterface(pstG->pCtx, &kAfIidD3d11VidCtx, (void **)&pstG->pVidCtx);
  if (FAILED(ID3D11Device_QueryInterface(pstG->pDev, &kAfIidDxgiDev, (void **)&pDxgiDev)) ||
      FAILED(IDXGIDevice_GetAdapter(pDxgiDev, &pAdp)) ||
      FAILED(IDXGIAdapter_GetParent(pAdp, &kAfIidDxgiFac2, (void **)&pFac))) {
    af_vw_win_gfx_rel((void **)&pFac);
    af_vw_win_gfx_rel((void **)&pAdp);
    af_vw_win_gfx_rel((void **)&pDxgiDev);
    return DM_FALSE;
  }
  memset(&stSc, 0, sizeof(stSc));
  stSc.Width = (u32W > 0u) ? u32W : 1280u;
  stSc.Height = (u32H > 0u) ? u32H : 720u;
  stSc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  stSc.SampleDesc.Count = 1u;
  stSc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  stSc.BufferCount = 2u;
  stSc.Scaling = DXGI_SCALING_STRETCH;
  stSc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  stSc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
  if (SUCCEEDED(IDXGIFactory2_CreateSwapChainForComposition(pFac, (IUnknown *)pstG->pDev, &stSc, NULL,
                                                            &pstG->pSwap)) &&
      SUCCEEDED(DCompositionCreateDevice(pDxgiDev, &kAfIidDcompDev, (void **)&pstG->pDcomp)) &&
      SUCCEEDED(pstG->pDcomp->lpVtbl->CreateTargetForHwnd(pstG->pDcomp, hWnd, TRUE, &pstG->pTarget)) &&
      SUCCEEDED(pstG->pDcomp->lpVtbl->CreateVisual(pstG->pDcomp, &pstG->pRootVis)) &&
      SUCCEEDED(pstG->pDcomp->lpVtbl->CreateVisual(pstG->pDcomp, &pstG->pVidVis)) &&
      SUCCEEDED(pstG->pDcomp->lpVtbl->CreateVisual(pstG->pDcomp, &pstG->pHudVis))) {
    (void)pstG->pVidVis->lpVtbl->SetContent(pstG->pVidVis, (IUnknown *)pstG->pSwap);
    (void)pstG->pRootVis->lpVtbl->AddVisual(pstG->pRootVis, pstG->pVidVis, FALSE, NULL);
    (void)pstG->pRootVis->lpVtbl->AddVisual(pstG->pRootVis, pstG->pHudVis, TRUE, pstG->pVidVis);
    (void)pstG->pTarget->lpVtbl->SetRoot(pstG->pTarget, pstG->pRootVis);
    (void)pstG->pDcomp->lpVtbl->Commit(pstG->pDcomp);
  }
  af_vw_win_gfx_rel((void **)&pFac);
  af_vw_win_gfx_rel((void **)&pAdp);
  af_vw_win_gfx_rel((void **)&pDxgiDev);
  return (NULL != pstG->pSwap) ? DM_TRUE : DM_FALSE;
}

void af_vw_win_gfx_release_d3d_dcomp_on_ui(void) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  af_vw_win_gfx_rel((void **)&pstG->pVidCtx);
  af_vw_win_gfx_rel((void **)&pstG->pVidDev);
  af_vw_win_gfx_rel((void **)&pstG->pHudVis);
  af_vw_win_gfx_rel((void **)&pstG->pVidVis);
  af_vw_win_gfx_rel((void **)&pstG->pRootVis);
  af_vw_win_gfx_rel((void **)&pstG->pTarget);
  af_vw_win_gfx_rel((void **)&pstG->pDcomp);
  af_vw_win_gfx_rel((void **)&pstG->pSwap);
  af_vw_win_gfx_rel((void **)&pstG->pCtx);
  af_vw_win_gfx_rel((void **)&pstG->pDev);
}

/* ---- 3. HEVC SPS VUI 色彩范围/矩阵解析与 VP 色彩空间同步 ---- */

void af_vw_win_gfx_dec_resolve_cs(dm_in const af_vw_dec_rt_st *pstRt, dm_out UINT32 *pu32NomRange,
                                  dm_out bool_t *pbBt601) {
  UINT32 u32Nom = (UINT32)D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
  bool_t bBt601 = DM_FALSE;
  if (0u != pstRt->u32SpsNomRange) { u32Nom = pstRt->u32SpsNomRange; }
  else if (0u != pstRt->u32MfNomRange) { u32Nom = pstRt->u32MfNomRange; }
  if (pstRt->bSpsHasMatrix) { bBt601 = pstRt->bSpsMatrixBt601; }
  else if (pstRt->bMfHasMatrix) { bBt601 = pstRt->bMfMatrixBt601; }
  *pu32NomRange = u32Nom;
  *pbBt601 = bBt601;
}

static void af__dec_apply_vp_cs(dm_io af_vw_dec_rt_st *pstRt) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  D3D11_VIDEO_PROCESSOR_COLOR_SPACE stInCs;
  D3D11_VIDEO_PROCESSOR_COLOR_SPACE stOutCs;
  UINT32 u32Nom = (UINT32)D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
  bool_t bBt601 = DM_FALSE;
  if ((NULL == pstG->pVidCtx) || (NULL == pstRt->pVp)) { return; }
  af_vw_win_gfx_dec_resolve_cs(pstRt, &u32Nom, &bBt601);
  memset(&stInCs, 0, sizeof(stInCs));
  stInCs.Usage = 0u;
  stInCs.RGB_Range = 0u;
  stInCs.YCbCr_Matrix = bBt601 ? 0u : 1u;
  stInCs.YCbCr_xvYCC = 0u;
  stInCs.Nominal_Range = u32Nom;
  memset(&stOutCs, 0, sizeof(stOutCs));
  stOutCs.Usage = 0u;
  stOutCs.RGB_Range = 0u;
  stOutCs.YCbCr_Matrix = 1u;
  stOutCs.YCbCr_xvYCC = 0u;
  stOutCs.Nominal_Range = (UINT)D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
  ID3D11VideoContext_VideoProcessorSetStreamColorSpace(pstG->pVidCtx, pstRt->pVp, 0u, &stInCs);
  ID3D11VideoContext_VideoProcessorSetOutputColorSpace(pstG->pVidCtx, pstRt->pVp, &stOutCs);
  pstRt->u32VpNomRange = u32Nom;
  pstRt->bVpMatrixBt601 = bBt601;
}

static bool_t af__sps_bits(dm_io af__sps_br_st *pstBr, dm_in uint32 u32N, dm_out uint32 *pu32Val) {
  uint32 u32Tot = pstBr->u32Bytes * 8u, u32Acc = 0u, i = 0u;
  if ((u32N > 32u) || (pstBr->u32BitPos > u32Tot) || (u32N > (u32Tot - pstBr->u32BitPos))) { return DM_FALSE; }
  for (i = 0u; i < u32N; i++) {
    uint32 u32B = pstBr->u32BitPos >> 3u;
    uint32 u32S = 7u - (pstBr->u32BitPos & 7u);
    u32Acc = (u32Acc << 1u) | (((uint32)(pstBr->pu8Buf[u32B] >> u32S)) & 1u);
    pstBr->u32BitPos++;
  }
  *pu32Val = u32Acc;
  return DM_TRUE;
}

static bool_t af__sps_skip(dm_io af__sps_br_st *pstBr, dm_in uint32 u32N) {
  uint32 u32Tot = pstBr->u32Bytes * 8u;
  if ((pstBr->u32BitPos > u32Tot) || (u32N > (u32Tot - pstBr->u32BitPos))) { return DM_FALSE; }
  pstBr->u32BitPos += u32N;
  return DM_TRUE;
}

static bool_t af__sps_ue(dm_io af__sps_br_st *pstBr, dm_out uint32 *pu32Val) {
  uint32 u32Z = 0u, u32Bit = 0u, u32Suf = 0u;
  while (DM_TRUE) {
    if (!af__sps_bits(pstBr, 1u, &u32Bit)) { return DM_FALSE; }
    if (0u != u32Bit) { break; }
    if (++u32Z >= 31u) { return DM_FALSE; }
  }
  if (0u == u32Z) { *pu32Val = 0u; return DM_TRUE; }
  if (!af__sps_bits(pstBr, u32Z, &u32Suf)) { return DM_FALSE; }
  *pu32Val = ((1u << u32Z) - 1u) + u32Suf;
  return DM_TRUE;
}

static bool_t af__sps_skip_ptl(dm_io af__sps_br_st *pstBr, dm_in uint32 u32MaxSub) {
  uint8 au8P[8], au8L[8];
  uint32 i = 0u;
  if ((u32MaxSub > 7u) || (!af__sps_skip(pstBr, 96u))) { return DM_FALSE; }
  for (i = 0u; i < u32MaxSub; i++) {
    uint32 u32P = 0u, u32L = 0u;
    if ((!af__sps_bits(pstBr, 1u, &u32P)) || (!af__sps_bits(pstBr, 1u, &u32L))) { return DM_FALSE; }
    au8P[i] = (uint8)u32P;
    au8L[i] = (uint8)u32L;
  }
  if ((u32MaxSub > 0u) && (!af__sps_skip(pstBr, (8u - u32MaxSub) * 2u))) { return DM_FALSE; }
  for (i = 0u; i < u32MaxSub; i++) {
    if ((0u != au8P[i]) && (!af__sps_skip(pstBr, 88u))) { return DM_FALSE; }
    if ((0u != au8L[i]) && (!af__sps_skip(pstBr, 8u))) { return DM_FALSE; }
  }
  return DM_TRUE;
}

static bool_t af__sps_skip_scaling_mat(dm_io af__sps_br_st *pstBr, dm_in uint32 u32Sz) {
  uint32 u32Pred = 0u, u32Tmp = 0u, u32Coef = 0u, k = 0u;
  if (!af__sps_bits(pstBr, 1u, &u32Pred)) { return DM_FALSE; }
  if (0u == u32Pred) { return af__sps_ue(pstBr, &u32Tmp); }
  u32Coef = 1u << (4u + (u32Sz << 1u));
  if (u32Coef > 64u) { u32Coef = 64u; }
  if ((u32Sz > 1u) && (!af__sps_ue(pstBr, &u32Tmp))) { return DM_FALSE; }
  for (k = 0u; k < u32Coef; k++) {
    if (!af__sps_ue(pstBr, &u32Tmp)) { return DM_FALSE; }
  }
  return DM_TRUE;
}

static bool_t af__sps_skip_scaling_list(dm_io af__sps_br_st *pstBr) {
  uint32 u32Sz = 0u;
  for (u32Sz = 0u; u32Sz < 4u; u32Sz++) {
    uint32 u32Step = (3u == u32Sz) ? 3u : 1u, u32Mat = 0u;
    for (u32Mat = 0u; u32Mat < 6u; u32Mat += u32Step) {
      if (!af__sps_skip_scaling_mat(pstBr, u32Sz)) { return DM_FALSE; }
    }
  }
  return DM_TRUE;
}

static bool_t af__sps_skip_st_rps(dm_io af__sps_br_st *pstBr, dm_in uint32 u32Num) {
  uint32 au32Delta[65];
  uint32 idx = 0u;
  if (u32Num > 64u) { return DM_FALSE; }
  memset(au32Delta, 0, sizeof(au32Delta));
  for (idx = 0u; idx < u32Num; idx++) {
    uint32 u32Inter = 0u, u32Tmp = 0u;
    if ((idx > 0u) && (!af__sps_bits(pstBr, 1u, &u32Inter))) { return DM_FALSE; }
    if (0u != u32Inter) {
      uint32 u32RefN = au32Delta[idx - 1u], u32Cur = 0u, j = 0u;
      if ((!af__sps_skip(pstBr, 1u)) || (!af__sps_ue(pstBr, &u32Tmp))) { return DM_FALSE; }
      for (j = 0u; j <= u32RefN; j++) {
        uint32 u32Used = 0u, u32UseD = 1u;
        if (!af__sps_bits(pstBr, 1u, &u32Used)) { return DM_FALSE; }
        if ((0u == u32Used) && (!af__sps_bits(pstBr, 1u, &u32UseD))) { return DM_FALSE; }
        if ((0u != u32Used) || (0u != u32UseD)) { u32Cur++; }
      }
      au32Delta[idx] = u32Cur;
    } else {
      uint32 u32Neg = 0u, u32Pos = 0u, j = 0u;
      if ((!af__sps_ue(pstBr, &u32Neg)) || (!af__sps_ue(pstBr, &u32Pos)) ||
          ((u32Neg + u32Pos) > 64u)) {
        return DM_FALSE;
      }
      au32Delta[idx] = u32Neg + u32Pos;
      for (j = 0u; j < u32Neg; j++) {
        if ((!af__sps_ue(pstBr, &u32Tmp)) || (!af__sps_skip(pstBr, 1u))) { return DM_FALSE; }
      }
      for (j = 0u; j < u32Pos; j++) {
        if ((!af__sps_ue(pstBr, &u32Tmp)) || (!af__sps_skip(pstBr, 1u))) { return DM_FALSE; }
      }
    }
  }
  return DM_TRUE;
}

static bool_t af__sps_parse_vui_color(dm_io af__sps_br_st *pstBr, dm_out UINT32 *pu32NomRange,
                                      dm_out bool_t *pbHasMatrix, dm_out bool_t *pbBt601) {
  uint32 u32Flag = 0u, u32Tmp = 0u;
  if ((!af__sps_skip(pstBr, 2u)) || (!af__sps_bits(pstBr, 1u, &u32Flag)) || (0u == u32Flag)) {
    return DM_FALSE;
  }
  if (!af__sps_bits(pstBr, 1u, &u32Flag)) { return DM_FALSE; }
  if (0u != u32Flag) {
    uint32 u32Ar = 0u;
    if (!af__sps_bits(pstBr, 8u, &u32Ar)) { return DM_FALSE; }
    if ((255u == u32Ar) && (!af__sps_skip(pstBr, 32u))) { return DM_FALSE; }
  }
  if (!af__sps_bits(pstBr, 1u, &u32Flag)) { return DM_FALSE; }
  if ((0u != u32Flag) && (!af__sps_skip(pstBr, 1u))) { return DM_FALSE; }
  if ((!af__sps_bits(pstBr, 1u, &u32Flag)) || (0u == u32Flag)) { return DM_FALSE; }
  if ((!af__sps_skip(pstBr, 3u)) || (!af__sps_bits(pstBr, 1u, &u32Tmp))) { return DM_FALSE; }
  *pu32NomRange = (0u != u32Tmp) ? (UINT32)D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255
                                 : (UINT32)D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
  if (af__sps_bits(pstBr, 1u, &u32Flag) && (0u != u32Flag)) {
    uint32 u32Mat = 0u;
    if (af__sps_skip(pstBr, 16u) && af__sps_bits(pstBr, 8u, &u32Mat)) {
      *pbHasMatrix = DM_TRUE;
      *pbBt601 = ((5u == u32Mat) || (6u == u32Mat)) ? DM_TRUE : DM_FALSE;
    }
  }
  return DM_TRUE;
}

bool_t af_vw_win_gfx_parse_sps_vui(dm_in const uint8 *pu8Sps, dm_in uint32 u32Len,
                                   dm_out UINT32 *pu32NomRange, dm_out bool_t *pbHasMatrix,
                                   dm_out bool_t *pbBt601) {
  uint8 au8Rbsp[512];
  af__sps_br_st stBr;
  uint32 u32Out = 0u, u32Zeros = 0u, i = 0u;
  uint32 u32MaxSub = 0u, u32Chroma = 0u, u32Flag = 0u, u32Log2Poc = 0u, u32Tmp = 0u;
  *pu32NomRange = 0u;
  *pbHasMatrix = DM_FALSE;
  *pbBt601 = DM_FALSE;
  if ((NULL == pu8Sps) || (u32Len <= 2u) || (33u != ((pu8Sps[0] >> 1u) & 0x3Fu))) { return DM_FALSE; }
  for (i = 2u; (i < u32Len) && (u32Out < sizeof(au8Rbsp)); i++) {
    uint8 u8B = pu8Sps[i];
    if ((u32Zeros >= 2u) && (0x03u == u8B)) { u32Zeros = 0u; continue; }
    au8Rbsp[u32Out++] = u8B;
    u32Zeros = (0x00u == u8B) ? (u32Zeros + 1u) : 0u;
  }
  stBr.pu8Buf = au8Rbsp; stBr.u32Bytes = u32Out; stBr.u32BitPos = 0u;
  if ((!af__sps_skip(&stBr, 4u)) || (!af__sps_bits(&stBr, 3u, &u32MaxSub)) ||
      (u32MaxSub > 6u) || (!af__sps_skip(&stBr, 1u)) || (!af__sps_skip_ptl(&stBr, u32MaxSub)) ||
      (!af__sps_ue(&stBr, &u32Tmp)) || (!af__sps_ue(&stBr, &u32Chroma))) {
    return DM_FALSE;
  }
  if ((3u == u32Chroma) && (!af__sps_skip(&stBr, 1u))) { return DM_FALSE; }
  if ((!af__sps_ue(&stBr, &u32Tmp)) || (!af__sps_ue(&stBr, &u32Tmp)) ||
      (!af__sps_bits(&stBr, 1u, &u32Flag))) {
    return DM_FALSE;
  }
  if ((0u != u32Flag) &&
      ((!af__sps_ue(&stBr, &u32Tmp)) || (!af__sps_ue(&stBr, &u32Tmp)) ||
       (!af__sps_ue(&stBr, &u32Tmp)) || (!af__sps_ue(&stBr, &u32Tmp)))) {
    return DM_FALSE;
  }
  if ((!af__sps_ue(&stBr, &u32Tmp)) || (!af__sps_ue(&stBr, &u32Tmp)) ||
      (!af__sps_ue(&stBr, &u32Log2Poc)) || (u32Log2Poc > 12u) ||
      (!af__sps_bits(&stBr, 1u, &u32Flag))) {
    return DM_FALSE;
  }
  for (i = (0u != u32Flag) ? 0u : u32MaxSub; i <= u32MaxSub; i++) {
    if ((!af__sps_ue(&stBr, &u32Tmp)) || (!af__sps_ue(&stBr, &u32Tmp)) ||
        (!af__sps_ue(&stBr, &u32Tmp))) {
      return DM_FALSE;
    }
  }
  for (i = 0u; i < 6u; i++) {
    if (!af__sps_ue(&stBr, &u32Tmp)) { return DM_FALSE; }
  }
  if (!af__sps_bits(&stBr, 1u, &u32Flag)) { return DM_FALSE; }
  if (0u != u32Flag) {
    if (!af__sps_bits(&stBr, 1u, &u32Flag)) { return DM_FALSE; }
    if ((0u != u32Flag) && (!af__sps_skip_scaling_list(&stBr))) { return DM_FALSE; }
  }
  if ((!af__sps_skip(&stBr, 2u)) || (!af__sps_bits(&stBr, 1u, &u32Flag))) { return DM_FALSE; }
  if ((0u != u32Flag) &&
      ((!af__sps_skip(&stBr, 8u)) || (!af__sps_ue(&stBr, &u32Tmp)) ||
       (!af__sps_ue(&stBr, &u32Tmp)) || (!af__sps_skip(&stBr, 1u)))) {
    return DM_FALSE;
  }
  if ((!af__sps_ue(&stBr, &u32Tmp)) || (!af__sps_skip_st_rps(&stBr, u32Tmp)) ||
      (!af__sps_bits(&stBr, 1u, &u32Flag))) {
    return DM_FALSE;
  }
  if (0u != u32Flag) {
    uint32 u32Lt = 0u;
    if ((!af__sps_ue(&stBr, &u32Lt)) || (u32Lt > 32u)) { return DM_FALSE; }
    for (i = 0u; i < u32Lt; i++) {
      if (!af__sps_skip(&stBr, u32Log2Poc + 5u)) { return DM_FALSE; }
    }
  }
  return af__sps_parse_vui_color(&stBr, pu32NomRange, pbHasMatrix, pbBt601);
}

/* ---- 4. ResizeBuffers、VideoProcessor Blit、末帧纹理缓存与 CPU 兜底上传（解码线程） ---- */

void af_vw_win_gfx_dec_apply_resize_if_dirty(dm_io af_vw_dec_rt_st *pstRt) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  uint32 u32NewW = 0u, u32NewH = 0u;
  if (!atomic_exchange_explicit(&pstG->abResizeDirty, DM_FALSE, memory_order_acq_rel)) { return; }
  u32NewW = atomic_load_explicit(&pstG->a32TargetWinW, memory_order_relaxed);
  u32NewH = atomic_load_explicit(&pstG->a32TargetWinH, memory_order_relaxed);
  if ((0u == u32NewW) || (0u == u32NewH) ||
      ((u32NewW == pstRt->u32CurWinW) && (u32NewH == pstRt->u32CurWinH))) {
    return;
  }
  af_vw_win_gfx_rel((void **)&pstRt->pVp);
  af_vw_win_gfx_rel((void **)&pstRt->pVpEnum);
  if (NULL != pstG->pCtx) { ID3D11DeviceContext_ClearState(pstG->pCtx); }
  if (NULL != pstG->pSwap) {
    HRESULT hr = IDXGISwapChain1_ResizeBuffers(pstG->pSwap, 0u, u32NewW, u32NewH, DXGI_FORMAT_UNKNOWN, 0u);
    if (SUCCEEDED(hr)) {
      pstRt->u32CurWinW = u32NewW;
      pstRt->u32CurWinH = u32NewH;
    } else {
      af_vw_win_gfx_dec_warn_hr(pstRt, "ResizeBuffers", hr);
    }
  }
}

static void af__dec_ensure_vp(dm_io af_vw_dec_rt_st *pstRt, dm_in uint32 u32InW, dm_in uint32 u32InH) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  if ((NULL != pstRt->pVp) && (u32InW == pstRt->u32VpInW) && (u32InH == pstRt->u32VpInH) &&
      (pstRt->u32CurWinW == pstRt->u32VpOutW) && (pstRt->u32CurWinH == pstRt->u32VpOutH)) {
    UINT32 u32Nom = 0u;
    bool_t bBt601 = DM_FALSE;
    af_vw_win_gfx_dec_resolve_cs(pstRt, &u32Nom, &bBt601);
    if ((u32Nom != pstRt->u32VpNomRange) || (bBt601 != pstRt->bVpMatrixBt601)) {
      af__dec_apply_vp_cs(pstRt);
    }
    return;
  }
  {
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC stCd;
    HRESULT hrVp = E_FAIL;
    af_vw_win_gfx_rel((void **)&pstRt->pVp);
    af_vw_win_gfx_rel((void **)&pstRt->pVpEnum);
    memset(&stCd, 0, sizeof(stCd));
    stCd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    stCd.InputWidth = u32InW;
    stCd.InputHeight = u32InH;
    stCd.OutputWidth = (pstRt->u32CurWinW > 0u) ? pstRt->u32CurWinW : 1280u;
    stCd.OutputHeight = (pstRt->u32CurWinH > 0u) ? pstRt->u32CurWinH : 720u;
    stCd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_QUALITY;
    hrVp = ID3D11VideoDevice_CreateVideoProcessorEnumerator(pstG->pVidDev, &stCd, &pstRt->pVpEnum);
    if (FAILED(hrVp) || (NULL == pstRt->pVpEnum)) {
      stCd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
      hrVp = ID3D11VideoDevice_CreateVideoProcessorEnumerator(pstG->pVidDev, &stCd, &pstRt->pVpEnum);
    }
    if (SUCCEEDED(hrVp) && (NULL != pstRt->pVpEnum)) {
      hrVp = ID3D11VideoDevice_CreateVideoProcessor(pstG->pVidDev, pstRt->pVpEnum, 0u, &pstRt->pVp);
    }
    if (SUCCEEDED(hrVp) && (NULL != pstRt->pVp)) {
      D3D11_VIDEO_COLOR stBg;
      memset(&stBg, 0, sizeof(stBg));
      stBg.RGBA.A = 1.0f;
      ID3D11VideoContext_VideoProcessorSetStreamFrameFormat(
          pstG->pVidCtx, pstRt->pVp, 0u, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
      ID3D11VideoContext_VideoProcessorSetStreamAutoProcessingMode(
          pstG->pVidCtx, pstRt->pVp, 0u, FALSE);
      ID3D11VideoContext_VideoProcessorSetOutputBackgroundColor(pstG->pVidCtx, pstRt->pVp, FALSE, &stBg);
      af__dec_apply_vp_cs(pstRt);
      pstRt->u32VpInW = u32InW;
      pstRt->u32VpInH = u32InH;
      pstRt->u32VpOutW = stCd.OutputWidth;
      pstRt->u32VpOutH = stCd.OutputHeight;
    } else {
      af_vw_win_gfx_dec_warn_hr(pstRt, "CreateVideoProcessor", hrVp);
      af_vw_win_gfx_dec_report_444_fallback(pstRt, "CreateVideoProcessor", hrVp);
    }
  }
}

static void af__dec_cache_last_frame(dm_io af_vw_dec_rt_st *pstRt, dm_in ID3D11Texture2D *pTex,
                                     dm_in UINT uSubIdx, dm_in const D3D11_TEXTURE2D_DESC *pstDesc) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  if ((NULL == pstRt) || (NULL == pTex) || (NULL == pstDesc) ||
      (NULL == pstG->pDev) || (NULL == pstG->pCtx) || (pTex == pstRt->pLastTex)) {
    return;
  }
  if ((NULL == pstRt->pLastTex) || (pstDesc->Format != pstRt->eLastTexFmt) ||
      (pstDesc->Width != pstRt->u32LastTexW) || (pstDesc->Height != pstRt->u32LastTexH)) {
    D3D11_TEXTURE2D_DESC stLastDesc;
    af_vw_win_gfx_rel((void **)&pstRt->pLastTex);
    pstRt->u32LastTexW = 0u;
    pstRt->u32LastTexH = 0u;
    pstRt->eLastTexFmt = DXGI_FORMAT_UNKNOWN;
    pstRt->bHasLastFrame = DM_FALSE;
    memset(&stLastDesc, 0, sizeof(stLastDesc));
    stLastDesc.Width = pstDesc->Width;
    stLastDesc.Height = pstDesc->Height;
    stLastDesc.MipLevels = 1u;
    stLastDesc.ArraySize = 1u;
    stLastDesc.Format = pstDesc->Format;
    stLastDesc.SampleDesc.Count = 1u;
    stLastDesc.SampleDesc.Quality = 0u;
    stLastDesc.Usage = D3D11_USAGE_DEFAULT;
    stLastDesc.BindFlags = 0u;
    stLastDesc.CPUAccessFlags = 0u;
    stLastDesc.MiscFlags = 0u;
    if (FAILED(ID3D11Device_CreateTexture2D(pstG->pDev, &stLastDesc, NULL, &pstRt->pLastTex)) ||
        (NULL == pstRt->pLastTex)) {
      return;
    }
    pstRt->u32LastTexW = pstDesc->Width;
    pstRt->u32LastTexH = pstDesc->Height;
    pstRt->eLastTexFmt = pstDesc->Format;
  }
  ID3D11DeviceContext_CopySubresourceRegion(
      pstG->pCtx, (ID3D11Resource *)pstRt->pLastTex, 0u, 0u, 0u, 0u,
      (ID3D11Resource *)pTex, uSubIdx, NULL);
  pstRt->bHasLastFrame = DM_TRUE;
}

void af_vw_win_gfx_dec_blit_and_present(dm_io af_vw_dec_rt_st *pstRt, dm_io ID3D11Texture2D *pTex,
                                        dm_in UINT uSubIdx, dm_in const char *pcPath) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  ID3D11Texture2D *pBack = NULL;
  ID3D11VideoProcessorInputView *pInV = NULL;
  ID3D11VideoProcessorOutputView *pOutV = NULL;
  D3D11_TEXTURE2D_DESC stDesc;
  D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC stIvd;
  D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC stOvd;
  D3D11_VIDEO_PROCESSOR_STREAM stStrm;
  HRESULT hrIn = E_FAIL, hrOut = E_FAIL, hrBlt = E_FAIL, hrPres = S_OK;

  af_vw_win_gfx_dec_apply_resize_if_dirty(pstRt);
  if ((NULL == pstG->pSwap) || (NULL == pstG->pVidDev) || (NULL == pstG->pVidCtx) || (NULL == pTex)) {
    return;
  }
  if (FAILED(IDXGISwapChain1_GetBuffer(pstG->pSwap, 0u, &kAfIidD3d11Tex2D, (void **)&pBack)) ||
      (NULL == pBack)) {
    return;
  }
  ID3D11Texture2D_GetDesc(pTex, &stDesc);
  af__dec_ensure_vp(pstRt, stDesc.Width, stDesc.Height);
  if ((NULL == pstRt->pVp) || (NULL == pstRt->pVpEnum)) { af_vw_win_gfx_rel((void **)&pBack); return; }

  memset(&stIvd, 0, sizeof(stIvd));
  stIvd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
  stIvd.Texture2D.ArraySlice = uSubIdx;
  memset(&stOvd, 0, sizeof(stOvd));
  stOvd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
  hrIn = ID3D11VideoDevice_CreateVideoProcessorInputView(
      pstG->pVidDev, (ID3D11Resource *)pTex, pstRt->pVpEnum, &stIvd, &pInV);
  if (SUCCEEDED(hrIn)) {
    hrOut = ID3D11VideoDevice_CreateVideoProcessorOutputView(
        pstG->pVidDev, (ID3D11Resource *)pBack, pstRt->pVpEnum, &stOvd, &pOutV);
  }
  if (SUCCEEDED(hrIn) && SUCCEEDED(hrOut)) {
    af_cli_hit_rect_st stC;
    RECT stSrcRc, stWinRc, stDstRc;
    uint32 u32VisW = ((pstRt->u16SrcW > 0u) && (pstRt->u16SrcW <= stDesc.Width)) ? pstRt->u16SrcW : stDesc.Width;
    uint32 u32VisH = ((pstRt->u16SrcH > 0u) && (pstRt->u16SrcH <= stDesc.Height)) ? pstRt->u16SrcH : stDesc.Height;
    af_vw_win_gfx_calc_content_rect(pstRt->u32CurWinW, pstRt->u32CurWinH, u32VisW, u32VisH, &stC);
    stSrcRc.left = 0; stSrcRc.top = 0; stSrcRc.right = (LONG)u32VisW; stSrcRc.bottom = (LONG)u32VisH;
    stWinRc.left = 0; stWinRc.top = 0; stWinRc.right = (LONG)pstRt->u32CurWinW; stWinRc.bottom = (LONG)pstRt->u32CurWinH;
    stDstRc.left = (LONG)stC.i32X; stDstRc.top = (LONG)stC.i32Y;
    stDstRc.right = (LONG)(stC.i32X + stC.i32W); stDstRc.bottom = (LONG)(stC.i32Y + stC.i32H);
    ID3D11VideoContext_VideoProcessorSetStreamSourceRect(pstG->pVidCtx, pstRt->pVp, 0u, TRUE, &stSrcRc);
    ID3D11VideoContext_VideoProcessorSetOutputTargetRect(pstG->pVidCtx, pstRt->pVp, TRUE, &stWinRc);
    ID3D11VideoContext_VideoProcessorSetStreamDestRect(pstG->pVidCtx, pstRt->pVp, 0u, TRUE, &stDstRc);
    memset(&stStrm, 0, sizeof(stStrm));
    stStrm.Enable = TRUE;
    stStrm.pInputSurface = pInV;
    hrBlt = ID3D11VideoContext_VideoProcessorBlt(pstG->pVidCtx, pstRt->pVp, pOutV, 0u, 1u, &stStrm);
    if (SUCCEEDED(hrBlt)) {
      /* syncInterval 必须为 0，绝不阻塞解码渲染线程 */
      hrPres = IDXGISwapChain1_Present(pstG->pSwap, 0u, 0u);
      if (SUCCEEDED(hrPres) && (pTex != pstRt->pLastTex)) {
        af__dec_cache_last_frame(pstRt, pTex, uSubIdx, &stDesc);
      }
      if (SUCCEEDED(hrPres) && (!pstRt->bFirstPresented)) {
        pstRt->bFirstPresented = DM_TRUE;
        DM_LOG_INFO("[vw_win_gfx] first frame presented: gen=%llu fmt=%s range=%s matrix=%s vis=%ux%u tex=%ux%u win=%ux%u path=%s",
                    (unsigned long long)pstRt->u64Gen, af_vw_win_gfx_sub_name(&pstRt->stOutSub),
                    af_vw_win_gfx_nom_range_name(pstRt->u32VpNomRange), pstRt->bVpMatrixBt601 ? "bt601" : "bt709",
                    (unsigned)u32VisW, (unsigned)u32VisH, (unsigned)stDesc.Width, (unsigned)stDesc.Height,
                    (unsigned)pstRt->u32CurWinW, (unsigned)pstRt->u32CurWinH, pcPath);
      } else if (FAILED(hrPres)) {
        af_vw_win_gfx_dec_warn_hr(pstRt, "Present", hrPres);
      }
    } else {
      af_vw_win_gfx_dec_warn_hr(pstRt, "VideoProcessorBlt", hrBlt);
      af_vw_win_gfx_dec_report_444_fallback(pstRt, "VideoProcessorBlt", hrBlt);
    }
  } else {
    HRESULT hrView = FAILED(hrIn) ? hrIn : hrOut;
    af_vw_win_gfx_dec_warn_hr(pstRt, FAILED(hrIn) ? "CreateVPInputView" : "CreateVPOutputView", hrView);
    af_vw_win_gfx_dec_report_444_fallback(pstRt, FAILED(hrIn) ? "CreateVPInputView" : "CreateVPOutputView", hrView);
  }
  af_vw_win_gfx_rel((void **)&pOutV);
  af_vw_win_gfx_rel((void **)&pInV);
  af_vw_win_gfx_rel((void **)&pBack);
}

static bool_t af__dec_ensure_cpu_tex(dm_io af_vw_dec_rt_st *pstRt, dm_in uint32 u32W, dm_in uint32 u32H,
                                     dm_in DXGI_FORMAT eFmt) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  D3D11_TEXTURE2D_DESC stTd;
  uint32 u32Ew = (DXGI_FORMAT_NV12 == eFmt) ? ((u32W + 1u) & ~1u) : u32W;
  uint32 u32Eh = (DXGI_FORMAT_NV12 == eFmt) ? ((u32H + 1u) & ~1u) : u32H;
  if ((NULL == pstG->pDev) || (0u == u32Ew) || (0u == u32Eh)) { return DM_FALSE; }
  if ((NULL != pstRt->pCpuTex) && (pstRt->u32CpuTexW == u32Ew) && (pstRt->u32CpuTexH == u32Eh) &&
      (pstRt->eCpuTexFmt == eFmt)) {
    return DM_TRUE;
  }
  af_vw_win_gfx_rel((void **)&pstRt->pCpuTex);
  memset(&stTd, 0, sizeof(stTd));
  stTd.Width = u32Ew;
  stTd.Height = u32Eh;
  stTd.MipLevels = 1u;
  stTd.ArraySize = 1u;
  stTd.Format = eFmt;
  stTd.SampleDesc.Count = 1u;
  stTd.Usage = D3D11_USAGE_DEFAULT;
  stTd.BindFlags = 0u;
  if (FAILED(ID3D11Device_CreateTexture2D(pstG->pDev, &stTd, NULL, &pstRt->pCpuTex)) ||
      (NULL == pstRt->pCpuTex)) {
    return DM_FALSE;
  }
  pstRt->u32CpuTexW = u32Ew;
  pstRt->u32CpuTexH = u32Eh;
  pstRt->eCpuTexFmt = eFmt;
  return DM_TRUE;
}

static void af__dec_present_cpu_buf(dm_io af_vw_dec_rt_st *pstRt, dm_io IMFMediaBuffer *pBuf) {
  af_vw_win_gfx_ctx_st *pstG = af_vw_win_gfx_ctx();
  IMF2DBuffer *p2d = NULL;
  uint32 u32W = (pstRt->u32CodedW > 0u) ? pstRt->u32CodedW : pstRt->u16SrcW;
  uint32 u32H = (pstRt->u32CodedH > 0u) ? pstRt->u32CodedH : pstRt->u16SrcH;
  DXGI_FORMAT eFmt = IsEqualGUID(&pstRt->stOutSub, &MFVideoFormat_AYUV)
                         ? DXGI_FORMAT_AYUV
                         : (IsEqualGUID(&pstRt->stOutSub, &kAfGfxMfSubY410) ? DXGI_FORMAT_Y410 : DXGI_FORMAT_NV12);
  bool_t bUploaded = DM_FALSE;

  if ((NULL == pstG->pCtx) || (!af__dec_ensure_cpu_tex(pstRt, u32W, u32H, eFmt))) {
    af_vw_win_gfx_dec_warn_hr(pstRt, "EnsureCpuTex", E_FAIL);
    af_vw_win_gfx_dec_report_444_fallback(pstRt, "EnsureCpuTex", E_FAIL);
    return;
  }
  if (SUCCEEDED(IMFMediaBuffer_QueryInterface(pBuf, &kAfIidMf2dBuf, (void **)&p2d)) && (NULL != p2d)) {
    BYTE *pScan0 = NULL;
    LONG lPitch = 0;
    if (SUCCEEDED(IMF2DBuffer_Lock2D(p2d, &pScan0, &lPitch)) && (NULL != pScan0)) {
      if (lPitch > 0) {
        ID3D11DeviceContext_UpdateSubresource(pstG->pCtx, (ID3D11Resource *)pstRt->pCpuTex, 0u, NULL,
                                              pScan0, (UINT)lPitch, 0u);
        bUploaded = DM_TRUE;
      }
      (void)IMF2DBuffer_Unlock2D(p2d);
    }
    IMF2DBuffer_Release(p2d);
  }
  if (!bUploaded) {
    BYTE *pRaw = NULL;
    DWORD dwMax = 0u, dwCur = 0u;
    if (SUCCEEDED(IMFMediaBuffer_Lock(pBuf, &pRaw, &dwMax, &dwCur)) && (NULL != pRaw)) {
      UINT uPitch = (pstRt->u32OutStride > 0u)
                        ? pstRt->u32OutStride
                        : ((DXGI_FORMAT_NV12 == eFmt) ? pstRt->u32CpuTexW : (pstRt->u32CpuTexW * 4u));
      uint64 u64Rows = (DXGI_FORMAT_NV12 == eFmt) ? (((uint64)pstRt->u32CpuTexH * 3ULL) / 2ULL)
                                                  : (uint64)pstRt->u32CpuTexH;
      if ((uPitch > 0u) && ((uint64)dwCur >= ((uint64)uPitch * u64Rows))) {
        ID3D11DeviceContext_UpdateSubresource(pstG->pCtx, (ID3D11Resource *)pstRt->pCpuTex, 0u, NULL,
                                              pRaw, uPitch, 0u);
        bUploaded = DM_TRUE;
      }
      (void)IMFMediaBuffer_Unlock(pBuf);
    }
  }
  if (bUploaded) { af_vw_win_gfx_dec_blit_and_present(pstRt, pstRt->pCpuTex, 0u, "sysmem_upload"); }
}

void af_vw_win_gfx_dec_present_sample(dm_io af_vw_dec_rt_st *pstRt, dm_io IMFSample *pSample) {
  IMFMediaBuffer *pBuf = NULL;
  IMFDXGIBuffer *pDxgiBuf = NULL;
  ID3D11Texture2D *pTex = NULL;
  UINT uSub = 0u;
  if ((NULL == pSample) || FAILED(IMFSample_GetBufferByIndex(pSample, 0u, &pBuf)) || (NULL == pBuf)) {
    return;
  }
  if (SUCCEEDED(IMFMediaBuffer_QueryInterface(pBuf, &kAfIidMfDxgiBuf, (void **)&pDxgiBuf)) &&
      (NULL != pDxgiBuf) &&
      SUCCEEDED(IMFDXGIBuffer_GetResource(pDxgiBuf, &kAfIidD3d11Tex2D, (void **)&pTex)) && (NULL != pTex)) {
    (void)IMFDXGIBuffer_GetSubresourceIndex(pDxgiBuf, &uSub);
    af_vw_win_gfx_dec_blit_and_present(pstRt, pTex, uSub, "d3d11_zero_copy");
  } else {
    af__dec_present_cpu_buf(pstRt, pBuf);
  }
  af_vw_win_gfx_rel((void **)&pTex);
  af_vw_win_gfx_rel((void **)&pDxgiBuf);
  af_vw_win_gfx_rel((void **)&pBuf);
}
