/**
 ******************************************************************************
 * @file    af_win_audio_up.c
 * @author  Afar_C
 * @version 2.0.0
 * @brief   AF-015/AF-081 Windows 虚拟麦克风桥接（341ms SPSC 环 + 独立 WASAPI 渲染线程 + 80ms 预缓冲）。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_mic"

#include "af_win_int.h"
#include "plat/af_plat_mic.h"
#include <dm/module.h>
#include "af_modules.h"

#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <process.h>
#include <propsys.h>

#include <stdatomic.h>
#include <string.h>

#define AF_MIC_RATE_HZ            48000u
#define AF_MIC_BUF_HNS            1000000
#define AF_MIC_RING_CAP           16384u
#define AF_MIC_RING_MASK          (AF_MIC_RING_CAP - 1u)
#define AF_WIN_MIC_PREBUF_FRAMES  3840u
#define AF_WIN_MIC_PREBUF_HOLD_US 40000ULL
#define AF_WIN_MIC_MAX_LAG        12000u
#define AF_WIN_MIC_WASAPI_TARGET  1440u
#define AF_WIN_MIC_FADE_FRAMES    96u
#define AF_MIC_TICK_HNS           50000LL
#define AF_MIC_START_WAIT_MS      5000u
#define AF_MIC_STOP_WAIT_MS       3000u
#define AF_MIC_FLAGS_AUTOCONV                                                                      \
  (AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY)

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002u
#endif

static const GUID kAfMicClsidEnum = {
    0xbcde0395u, 0xe52fu, 0x467cu, {0x8eu, 0x3du, 0xc4u, 0x57u, 0x92u, 0x91u, 0x69u, 0x2eu}};
static const GUID kAfMicIidEnum = {
    0xa95664d2u, 0x9614u, 0x4f35u, {0xa7u, 0x46u, 0xdeu, 0x8du, 0xb6u, 0x36u, 0x17u, 0xe6u}};
static const GUID kAfMicIidClient = {
    0x1cb9ad4cu, 0xdbfau, 0x4c32u, {0xb1u, 0x78u, 0xc2u, 0xf5u, 0x68u, 0xa7u, 0x03u, 0xb2u}};
static const GUID kAfMicIidRender = {
    0xf294acfcu, 0x3146u, 0x4483u, {0xa7u, 0xbfu, 0xadu, 0xdcu, 0xa7u, 0xc2u, 0x60u, 0xe2u}};
static const GUID kAfMicSubPcm = {
    0x00000001u, 0x0000u, 0x0010u, {0x80u, 0x00u, 0x00u, 0xaau, 0x00u, 0x38u, 0x9bu, 0x71u}};
static const GUID kAfMicSubFloat = {
    0x00000003u, 0x0000u, 0x0010u, {0x80u, 0x00u, 0x00u, 0xaau, 0x00u, 0x38u, 0x9bu, 0x71u}};
static const PROPERTYKEY kAfMicPkeyName = {
    {0xa45c254eu, 0xdf1cu, 0x4efdu, {0x80u, 0x20u, 0x67u, 0xd1u, 0x46u, 0xa8u, 0x50u, 0xe0u}}, 14u};

typedef struct af__win_mic_ren
{
  IAudioClient *pCli;
  IAudioRenderClient *pRen;
  UINT32 u32BufFrames;
  uint8 u8RenderCh;
  bool_t bRenderFloat;
  bool_t bPrebuffering;
  uint64 u64PrebufStartUs;
  uint32 u32FadeInDone;
  int16 ai16LastLr[2];
} af__win_mic_ren_st;

typedef struct af__win_mic_ctx
{
  SRWLOCK stLock;
  HANDLE hThread;
  HANDLE hStopEv;
  HANDLE hStartEv;
  int iStartRc;
  uint8 u8InCh;
  bool_t bOpen;
  _Atomic bool_t bStop;
  _Atomic bool_t bDevLost;
  _Atomic uint32 u32RingWr;
  _Atomic uint32 u32RingRd;
  _Atomic uint32 u32Writes;
  _Atomic uint32 u32Underruns;
  _Atomic uint32 u32Overruns;
  int16 ai16Ring[AF_MIC_RING_CAP * 2u];
} af__win_mic_ctx_st;

static af__win_mic_ctx_st g_stAfMic = {.stLock = SRWLOCK_INIT};

static char af__mic_tolower(dm_in char c)
{
  return ((c >= 'A') && (c <= 'Z')) ? (char)(c + ('a' - 'A')) : c;
}

static bool_t af__mic_contains_ci(dm_in const char *pcHay, dm_in const char *pcNeedle)
{
  size_t uH = (NULL != pcHay) ? strlen(pcHay) : 0u;
  size_t uN = (NULL != pcNeedle) ? strlen(pcNeedle) : 0u;
  size_t i = 0u;

  if ((0u == uN) || (uN > uH)) { return DM_FALSE; }
  for (i = 0u; i <= (uH - uN); i++)
  {
    size_t j = 0u;
    bool_t bMatch = DM_TRUE;
    for (j = 0u; j < uN; j++)
    {
      if (af__mic_tolower(pcHay[i + j]) != af__mic_tolower(pcNeedle[j]))
      {
        bMatch = DM_FALSE;
        break;
      }
    }
    if (bMatch) { return DM_TRUE; }
  }
  return DM_FALSE;
}

int af_win_mic_name_priority(dm_in const char *pcName)
{
  static const char *const kDeny[] = {"speaker", "headphone", "headset", "earphone",
                                      "cable output", "realtek", "hdmi", "displayport"};
  static const char *const kAllow[] = {"cable input", "vb-audio", "virtual audio"};
  size_t i = 0u;

  if ((NULL == pcName) || ('\0' == pcName[0])) { return 0; }
  /* Steam Streaming Microphone 以 "Speakers (Steam Streaming Microphone)" 命名，必须在 kDeny 前显式放行 */
  if (af__mic_contains_ci(pcName, "steam streaming microphone")) { return 1; }
  for (i = 0u; i < (sizeof(kDeny) / sizeof(kDeny[0])); i++)
  {
    if (af__mic_contains_ci(pcName, kDeny[i])) { return 0; }
  }
  for (i = 0u; i < (sizeof(kAllow) / sizeof(kAllow[0])); i++)
  {
    if (af__mic_contains_ci(pcName, kAllow[i])) { return 1; }
  }
  return 0;
}

bool_t af_plat_mic_name_is_virtual(dm_in const char *pcName)
{
  return (af_win_mic_name_priority(pcName) > 0) ? DM_TRUE : DM_FALSE;
}

int af_win_mic_select_best_name(dm_in const char *const *ppcNames, dm_in uint32 u32Count)
{
  int iBestIdx = -1;
  int iBestPrio = 0;
  uint32 i = 0u;

  if ((NULL == ppcNames) || (0u == u32Count)) { return -1; }
  for (i = 0u; i < u32Count; i++)
  {
    int iPrio = af_win_mic_name_priority(ppcNames[i]);
    if (iPrio > iBestPrio)
    {
      iBestPrio = iPrio;
      iBestIdx = (int)i;
      if (iBestPrio >= 1) { break; }
    }
  }
  return iBestIdx;
}

static void af__mic_rel(dm_io void **ppObj)
{
  if ((NULL != ppObj) && (NULL != *ppObj))
  {
    IUnknown_Release((IUnknown *)(*ppObj));
    *ppObj = NULL;
  }
}

static void af__mic_close_h(dm_io HANDLE *ph)
{
  if ((NULL != ph) && (NULL != *ph))
  {
    (void)CloseHandle(*ph);
    *ph = NULL;
  }
}

static bool_t af__mic_is_dev_lost(dm_in HRESULT hr)
{
  return ((AUDCLNT_E_DEVICE_INVALIDATED == hr) || (AUDCLNT_E_SERVICE_NOT_RUNNING == hr))
             ? DM_TRUE
             : DM_FALSE;
}

static bool_t af__mic_read_dev_name(dm_io IMMDevice *pDev, dm_out char *pcBuf, dm_in size_t uCap)
{
  IPropertyStore *pStore = NULL;
  PROPVARIANT stVar;
  bool_t bOk = DM_FALSE;

  pcBuf[0] = '\0';
  PropVariantInit(&stVar);
  if (SUCCEEDED(IMMDevice_OpenPropertyStore(pDev, STGM_READ, &pStore)) && (NULL != pStore))
  {
    if (SUCCEEDED(IPropertyStore_GetValue(pStore, &kAfMicPkeyName, &stVar)) &&
        (VT_LPWSTR == stVar.vt) && (NULL != stVar.pwszVal))
    {
      bOk = (DM_SUCCESS == af_win_wide_to_utf8(stVar.pwszVal, pcBuf, uCap)) ? DM_TRUE : DM_FALSE;
    }
    (void)PropVariantClear(&stVar);
    af__mic_rel((void **)&pStore);
  }
  return bOk;
}

static IMMDevice *af__mic_pick_best(dm_io IMMDeviceCollection *pColl, dm_in UINT uCnt,
                                    dm_out char *pcBestName, dm_in size_t uCap)
{
  IMMDevice *pBest = NULL;
  int iBestPrio = 0;
  UINT i = 0u;

  if ((NULL != pcBestName) && (uCap > 0u)) { pcBestName[0] = '\0'; }
  for (i = 0u; i < uCnt; i++)
  {
    IMMDevice *pDev = NULL;
    char acName[256];
    int iPrio = 0;
    if (FAILED(IMMDeviceCollection_Item(pColl, i, &pDev)) || (NULL == pDev)) { continue; }
    if (af__mic_read_dev_name(pDev, acName, sizeof(acName)))
    {
      iPrio = af_win_mic_name_priority(acName);
    }
    if (iPrio > iBestPrio)
    {
      af__mic_rel((void **)&pBest);
      pBest = pDev;
      iBestPrio = iPrio;
      if ((NULL != pcBestName) && (uCap > 0u))
      {
        strncpy(pcBestName, acName, uCap - 1u);
        pcBestName[uCap - 1u] = '\0';
      }
      if (iBestPrio >= 1) { break; }
    }
    else
    {
      IMMDevice_Release(pDev);
    }
  }
  return pBest;
}

static bool_t af__mic_find_endpoint(dm_out IMMDevice **ppDev, dm_out char *pcMatched,
                                    dm_in size_t uCap)
{
  IMMDeviceEnumerator *pEnum = NULL;
  IMMDeviceCollection *pColl = NULL;
  IMMDevice *pBest = NULL;
  UINT uCnt = 0u;
  bool_t bFound = DM_FALSE;

  if (NULL != ppDev) { *ppDev = NULL; }
  if ((NULL != pcMatched) && (uCap > 0u)) { pcMatched[0] = '\0'; }
  if (FAILED(CoCreateInstance(&kAfMicClsidEnum, NULL, CLSCTX_ALL, &kAfMicIidEnum,
                              (void **)&pEnum)) ||
      (NULL == pEnum))
  {
    return DM_FALSE;
  }
  if (SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(pEnum, eRender, DEVICE_STATE_ACTIVE,
                                                       &pColl)) &&
      (NULL != pColl) && SUCCEEDED(IMMDeviceCollection_GetCount(pColl, &uCnt)))
  {
    pBest = af__mic_pick_best(pColl, uCnt, pcMatched, uCap);
    if (NULL != pBest)
    {
      if (NULL != ppDev) { *ppDev = pBest; }
      else { IMMDevice_Release(pBest); }
      bFound = DM_TRUE;
    }
  }
  af__mic_rel((void **)&pColl);
  af__mic_rel((void **)&pEnum);
  return bFound;
}

static bool_t af__mic_try_init_s16(dm_io IAudioClient *pCli, dm_in uint32 u32Rate,
                                   dm_in uint8 u8Ch)
{
  WAVEFORMATEX stWfx;

  memset(&stWfx, 0, sizeof(stWfx));
  stWfx.wFormatTag = WAVE_FORMAT_PCM;
  stWfx.nChannels = (WORD)u8Ch;
  stWfx.nSamplesPerSec = (DWORD)u32Rate;
  stWfx.wBitsPerSample = 16u;
  stWfx.nBlockAlign = (WORD)(u8Ch * 2u);
  stWfx.nAvgBytesPerSec = stWfx.nSamplesPerSec * (DWORD)stWfx.nBlockAlign;
  return SUCCEEDED(IAudioClient_Initialize(pCli, AUDCLNT_SHAREMODE_SHARED, AF_MIC_FLAGS_AUTOCONV,
                                           AF_MIC_BUF_HNS, 0, &stWfx, NULL))
             ? DM_TRUE
             : DM_FALSE;
}

static bool_t af__mic_try_init_mix(dm_io IAudioClient *pCli, dm_out uint8 *pu8Ch,
                                   dm_out bool_t *pbFloat)
{
  WAVEFORMATEX *pMix = NULL;
  bool_t bOk = DM_FALSE;

  if (FAILED(IAudioClient_GetMixFormat(pCli, &pMix)) || (NULL == pMix)) { return DM_FALSE; }
  if ((AF_MIC_RATE_HZ == pMix->nSamplesPerSec) &&
      ((1u == pMix->nChannels) || (2u == pMix->nChannels)))
  {
    bool_t bFloat = (WAVE_FORMAT_IEEE_FLOAT == pMix->wFormatTag) && (32u == pMix->wBitsPerSample);
    bool_t bS16 = (WAVE_FORMAT_PCM == pMix->wFormatTag) && (16u == pMix->wBitsPerSample);
    if ((WAVE_FORMAT_EXTENSIBLE == pMix->wFormatTag) && (pMix->cbSize >= 22u))
    {
      const WAVEFORMATEXTENSIBLE *pExt = (const WAVEFORMATEXTENSIBLE *)pMix;
      bFloat = IsEqualGUID(&pExt->SubFormat, &kAfMicSubFloat) && (32u == pMix->wBitsPerSample);
      bS16 = IsEqualGUID(&pExt->SubFormat, &kAfMicSubPcm) && (16u == pMix->wBitsPerSample);
    }
    if ((bFloat || bS16) &&
        SUCCEEDED(IAudioClient_Initialize(pCli, AUDCLNT_SHAREMODE_SHARED, 0u, AF_MIC_BUF_HNS, 0,
                                          pMix, NULL)))
    {
      *pu8Ch = (uint8)pMix->nChannels;
      *pbFloat = bFloat ? DM_TRUE : DM_FALSE;
      bOk = DM_TRUE;
    }
  }
  CoTaskMemFree(pMix);
  return bOk;
}

static int af__mic_open_client(dm_io af__win_mic_ren_st *pstR, dm_in uint8 u8InCh)
{
  IMMDevice *pDev = NULL;
  IAudioClient *pCli = NULL;
  char acName[256];
  uint8 u8RenCh = u8InCh;
  bool_t bFloat = DM_FALSE;

  if (!af__mic_find_endpoint(&pDev, acName, sizeof(acName))) { return AF_ERR_AUDIO_NO_DEV; }
  if (FAILED(IMMDevice_Activate(pDev, &kAfMicIidClient, CLSCTX_ALL, NULL, (void **)&pCli)) ||
      (NULL == pCli))
  {
    af__mic_rel((void **)&pDev);
    return DM_FAILD;
  }
  af__mic_rel((void **)&pDev);
  if (af__mic_try_init_s16(pCli, AF_MIC_RATE_HZ, u8InCh)) { u8RenCh = u8InCh; }
  else if ((1u == u8InCh) && af__mic_try_init_s16(pCli, AF_MIC_RATE_HZ, 2u)) { u8RenCh = 2u; }
  else if (!af__mic_try_init_mix(pCli, &u8RenCh, &bFloat))
  {
    af__mic_rel((void **)&pCli);
    return DM_FAILD;
  }
  if (FAILED(IAudioClient_GetBufferSize(pCli, &pstR->u32BufFrames)) ||
      FAILED(IAudioClient_GetService(pCli, &kAfMicIidRender, (void **)&pstR->pRen)) ||
      FAILED(IAudioClient_Start(pCli)))
  {
    af__mic_rel((void **)&pstR->pRen);
    af__mic_rel((void **)&pCli);
    return DM_FAILD;
  }
  pstR->pCli = pCli;
  pstR->u8RenderCh = u8RenCh;
  pstR->bRenderFloat = bFloat;
  pstR->bPrebuffering = DM_TRUE;
  pstR->u64PrebufStartUs = 0ULL;
  pstR->u32FadeInDone = AF_WIN_MIC_FADE_FRAMES;
  DM_LOG_INFO("WASAPI virtual mic opened: '%s' in=%uch ren=%uch float=%d buf=%u", acName,
              (uint32)u8InCh, (uint32)u8RenCh, bFloat ? 1 : 0, (uint32)pstR->u32BufFrames);
  return DM_SUCCESS;
}

static void af__mic_scale_lr(dm_io int16 ai16Lr[2], dm_in int32 i32Num, dm_in int32 i32Den)
{
  ai16Lr[0] = (int16)(((int32)ai16Lr[0] * i32Num) / i32Den);
  ai16Lr[1] = (int16)(((int32)ai16Lr[1] * i32Num) / i32Den);
}

static void af__mic_put_sample(dm_io BYTE *pDst, dm_in uint32 u32Idx,
                               dm_in const int16 ai16Lr[2], dm_in const af__win_mic_ren_st *pstR)
{
  if (!pstR->bRenderFloat)
  {
    int16 *pi16Out = (int16 *)(void *)pDst;
    if (1u == pstR->u8RenderCh)
    {
      pi16Out[u32Idx] = (int16)(((int32)ai16Lr[0] + (int32)ai16Lr[1]) / 2);
      return;
    }
    pi16Out[u32Idx * 2u] = ai16Lr[0];
    pi16Out[(u32Idx * 2u) + 1u] = ai16Lr[1];
    return;
  }
  {
    float *pfOut = (float *)(void *)pDst;
    float fL = (float)ai16Lr[0] / 32768.0f;
    float fR = (float)ai16Lr[1] / 32768.0f;
    if (1u == pstR->u8RenderCh)
    {
      pfOut[u32Idx] = 0.5f * (fL + fR);
      return;
    }
    pfOut[u32Idx * 2u] = fL;
    pfOut[(u32Idx * 2u) + 1u] = fR;
  }
}

static bool_t af__mic_write_silence(dm_io af__win_mic_ren_st *pstR, dm_in uint32 u32Frames)
{
  BYTE *pDst = NULL;
  HRESULT hr = S_OK;

  if (0u == u32Frames) { return DM_TRUE; }
  hr = IAudioRenderClient_GetBuffer(pstR->pRen, u32Frames, &pDst);
  if (FAILED(hr)) { return af__mic_is_dev_lost(hr) ? DM_FALSE : DM_TRUE; }
  hr = IAudioRenderClient_ReleaseBuffer(pstR->pRen, u32Frames, AUDCLNT_BUFFERFLAGS_SILENT);
  return (FAILED(hr) && af__mic_is_dev_lost(hr)) ? DM_FALSE : DM_TRUE;
}

static bool_t af__mic_write_active(dm_io af__win_mic_ren_st *pstR, dm_in uint32 u32Rd,
                                   dm_in uint32 u32Frames)
{
  BYTE *pDst = NULL;
  HRESULT hr = IAudioRenderClient_GetBuffer(pstR->pRen, u32Frames, &pDst);
  uint32 i = 0u;

  if (FAILED(hr) || (NULL == pDst)) { return af__mic_is_dev_lost(hr) ? DM_FALSE : DM_TRUE; }
  for (i = 0u; i < u32Frames; i++)
  {
    uint32 u32Slot = (u32Rd + i) & AF_MIC_RING_MASK;
    int16 ai16Lr[2] = {g_stAfMic.ai16Ring[u32Slot * 2u], g_stAfMic.ai16Ring[(u32Slot * 2u) + 1u]};
    if (pstR->u32FadeInDone < AF_WIN_MIC_FADE_FRAMES)
    {
      af__mic_scale_lr(ai16Lr, (int32)pstR->u32FadeInDone, (int32)AF_WIN_MIC_FADE_FRAMES);
      pstR->u32FadeInDone++;
    }
    af__mic_put_sample(pDst, i, ai16Lr, pstR);
    pstR->ai16LastLr[0] = ai16Lr[0];
    pstR->ai16LastLr[1] = ai16Lr[1];
  }
  atomic_store_explicit(&g_stAfMic.u32RingRd, u32Rd + u32Frames, memory_order_release);
  hr = IAudioRenderClient_ReleaseBuffer(pstR->pRen, u32Frames, 0u);
  return (FAILED(hr) && af__mic_is_dev_lost(hr)) ? DM_FALSE : DM_TRUE;
}

static void af__mic_fill_fadeout_empty(dm_io BYTE *pDst, dm_in uint32 u32Need,
                                       dm_in const af__win_mic_ren_st *pstR)
{
  uint32 u32Fade = (u32Need < AF_WIN_MIC_FADE_FRAMES) ? u32Need : AF_WIN_MIC_FADE_FRAMES;
  uint32 i = 0u;
  int16 ai16Zero[2] = {0, 0};

  for (i = 0u; i < u32Need; i++)
  {
    if (i < u32Fade)
    {
      int16 ai16Lr[2] = {pstR->ai16LastLr[0], pstR->ai16LastLr[1]};
      af__mic_scale_lr(ai16Lr, (int32)(u32Fade - 1u - i), (int32)u32Fade);
      af__mic_put_sample(pDst, i, ai16Lr, pstR);
    }
    else
    {
      af__mic_put_sample(pDst, i, ai16Zero, pstR);
    }
  }
}

static bool_t af__mic_write_underrun(dm_io af__win_mic_ren_st *pstR, dm_in uint32 u32Rd,
                                     dm_in uint32 u32Avail, dm_in uint32 u32Need)
{
  BYTE *pDst = NULL;
  HRESULT hr = S_OK;
  uint32 i = 0u;
  int16 ai16Zero[2] = {0, 0};

  atomic_fetch_add_explicit(&g_stAfMic.u32Underruns, 1u, memory_order_relaxed);
  pstR->bPrebuffering = DM_TRUE;
  pstR->u64PrebufStartUs = 0ULL;
  if ((0u == u32Avail) && (0 == pstR->ai16LastLr[0]) && (0 == pstR->ai16LastLr[1]))
  {
    return af__mic_write_silence(pstR, u32Need);
  }
  hr = IAudioRenderClient_GetBuffer(pstR->pRen, u32Need, &pDst);
  if (FAILED(hr) || (NULL == pDst)) { return af__mic_is_dev_lost(hr) ? DM_FALSE : DM_TRUE; }
  if (0u == u32Avail)
  {
    af__mic_fill_fadeout_empty(pDst, u32Need, pstR);
  }
  else
  {
    uint32 u32Fade = (u32Avail < AF_WIN_MIC_FADE_FRAMES) ? u32Avail : AF_WIN_MIC_FADE_FRAMES;
    uint32 u32FadeStart = u32Avail - u32Fade;
    for (i = 0u; i < u32Avail; i++)
    {
      uint32 u32Slot = (u32Rd + i) & AF_MIC_RING_MASK;
      int16 ai16Lr[2] = {g_stAfMic.ai16Ring[u32Slot * 2u], g_stAfMic.ai16Ring[(u32Slot * 2u) + 1u]};
      if (i >= u32FadeStart)
      {
        af__mic_scale_lr(ai16Lr, (int32)(u32Avail - 1u - i), (int32)u32Fade);
      }
      af__mic_put_sample(pDst, i, ai16Lr, pstR);
    }
    for (i = u32Avail; i < u32Need; i++) { af__mic_put_sample(pDst, i, ai16Zero, pstR); }
    atomic_store_explicit(&g_stAfMic.u32RingRd, u32Rd + u32Avail, memory_order_release);
  }
  pstR->ai16LastLr[0] = 0;
  pstR->ai16LastLr[1] = 0;
  hr = IAudioRenderClient_ReleaseBuffer(pstR->pRen, u32Need, 0u);
  return (FAILED(hr) && af__mic_is_dev_lost(hr)) ? DM_FALSE : DM_TRUE;
}

static bool_t af__mic_render_step(dm_io af__win_mic_ren_st *pstR)
{
  UINT32 u32Pad = 0u;
  uint32 u32Target = 0u;
  uint32 u32Need = 0u;
  uint32 u32Rd = 0u;
  uint32 u32Wr = 0u;
  uint32 u32Avail = 0u;
  HRESULT hr = IAudioClient_GetCurrentPadding(pstR->pCli, &u32Pad);

  if (FAILED(hr))
  {
    return af__mic_is_dev_lost(hr) ? DM_FALSE : DM_TRUE;
  }
  u32Target = (pstR->u32BufFrames < AF_WIN_MIC_WASAPI_TARGET) ? pstR->u32BufFrames
                                                              : AF_WIN_MIC_WASAPI_TARGET;
  if (u32Pad >= u32Target) { return DM_TRUE; }
  u32Need = u32Target - u32Pad;
  u32Rd = atomic_load_explicit(&g_stAfMic.u32RingRd, memory_order_relaxed);
  u32Wr = atomic_load_explicit(&g_stAfMic.u32RingWr, memory_order_acquire);
  u32Avail = u32Wr - u32Rd;
  if (pstR->bPrebuffering)
  {
    uint64 u64NowUs = dm_hrtime() / 1000ULL;
    if (0u == u32Avail)
    {
      pstR->u64PrebufStartUs = 0ULL;
      return af__mic_write_silence(pstR, u32Need);
    }
    if (0ULL == pstR->u64PrebufStartUs) { pstR->u64PrebufStartUs = u64NowUs; }
    if ((u32Avail < AF_WIN_MIC_PREBUF_FRAMES) ||
        ((u64NowUs - pstR->u64PrebufStartUs) < AF_WIN_MIC_PREBUF_HOLD_US))
    {
      return af__mic_write_silence(pstR, u32Need);
    }
    pstR->bPrebuffering = DM_FALSE;
    pstR->u32FadeInDone = 0u;
  }
  if (u32Avail > AF_WIN_MIC_MAX_LAG)
  {
    u32Rd = u32Wr - AF_WIN_MIC_PREBUF_FRAMES;
    u32Avail = AF_WIN_MIC_PREBUF_FRAMES;
    atomic_fetch_add_explicit(&g_stAfMic.u32Overruns, 1u, memory_order_relaxed);
    pstR->u32FadeInDone = 0u;
  }
  if (u32Avail >= u32Need) { return af__mic_write_active(pstR, u32Rd, u32Need); }
  return af__mic_write_underrun(pstR, u32Rd, u32Avail, u32Need);
}

static void af__mic_run_render_loop(dm_io af__win_mic_ren_st *pstR)
{
  DWORD dwTaskIdx = 0u;
  HANDLE hAvrt = AvSetMmThreadCharacteristicsW(L"Pro Audio", &dwTaskIdx);
  HANDLE hTimer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                         TIMER_ALL_ACCESS);
  HANDLE ahWait[2];
  LARGE_INTEGER stDue;

  if (NULL == hTimer) { hTimer = CreateWaitableTimerW(NULL, FALSE, NULL); }
  if (NULL == hAvrt) { (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL); }
  ahWait[0] = g_stAfMic.hStopEv;
  ahWait[1] = hTimer;
  stDue.QuadPart = -AF_MIC_TICK_HNS;
  while (!atomic_load_explicit(&g_stAfMic.bStop, memory_order_acquire))
  {
    DWORD dwW = WAIT_TIMEOUT;
    if (!af__mic_render_step(pstR))
    {
      atomic_store_explicit(&g_stAfMic.bDevLost, DM_TRUE, memory_order_release);
      DM_LOG_WARN("WASAPI virtual mic device invalidated; stopping render thread");
      break;
    }
    if (NULL != hTimer)
    {
      (void)SetWaitableTimer(hTimer, &stDue, 0, NULL, NULL, FALSE);
      dwW = WaitForMultipleObjects(2u, ahWait, FALSE, 20u);
    }
    else
    {
      dwW = WaitForSingleObject(g_stAfMic.hStopEv, 5u);
    }
    if (WAIT_OBJECT_0 == dwW) { break; }
  }
  af__mic_close_h(&hTimer);
  if (NULL != hAvrt) { (void)AvRevertMmThreadCharacteristics(hAvrt); }
}

static unsigned __stdcall af__mic_render_thread(void *pvArg)
{
  af__win_mic_ren_st stR;
  HRESULT hrCo = CoInitializeEx(NULL, COINIT_MULTITHREADED);
  int iRc = DM_FAILD;

  (void)pvArg;
  memset(&stR, 0, sizeof(stR));
  if (SUCCEEDED(hrCo) || (RPC_E_CHANGED_MODE == hrCo))
  {
    iRc = af__mic_open_client(&stR, g_stAfMic.u8InCh);
  }
  g_stAfMic.iStartRc = iRc;
  if (NULL != g_stAfMic.hStartEv) { (void)SetEvent(g_stAfMic.hStartEv); }
  if (DM_SUCCESS == iRc) { af__mic_run_render_loop(&stR); }
  if (NULL != stR.pCli) { (void)IAudioClient_Stop(stR.pCli); }
  af__mic_rel((void **)&stR.pRen);
  af__mic_rel((void **)&stR.pCli);
  if (SUCCEEDED(hrCo)) { CoUninitialize(); }
  return 0u;
}

static void af__mic_stop_thread_locked(dm_in bool_t bLogStats)
{
  uint32 u32Wr = atomic_load_explicit(&g_stAfMic.u32Writes, memory_order_relaxed);
  uint32 u32Under = atomic_load_explicit(&g_stAfMic.u32Underruns, memory_order_relaxed);
  uint32 u32Over = atomic_load_explicit(&g_stAfMic.u32Overruns, memory_order_relaxed);

  atomic_store_explicit(&g_stAfMic.bStop, DM_TRUE, memory_order_release);
  if (NULL != g_stAfMic.hStopEv) { (void)SetEvent(g_stAfMic.hStopEv); }
  if (NULL != g_stAfMic.hThread)
  {
    (void)WaitForSingleObject(g_stAfMic.hThread, AF_MIC_STOP_WAIT_MS);
  }
  af__mic_close_h(&g_stAfMic.hThread);
  af__mic_close_h(&g_stAfMic.hStopEv);
  af__mic_close_h(&g_stAfMic.hStartEv);
  g_stAfMic.bOpen = DM_FALSE;
  atomic_store_explicit(&g_stAfMic.bDevLost, DM_FALSE, memory_order_relaxed);
  atomic_store_explicit(&g_stAfMic.u32RingWr, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_stAfMic.u32RingRd, 0u, memory_order_relaxed);
  if (bLogStats)
  {
    DM_LOG_INFO("WASAPI virtual mic closed: writes=%u underruns=%u overruns=%u",
                (unsigned)u32Wr, (unsigned)u32Under, (unsigned)u32Over);
  }
}

bool_t af_plat_mic_available(void)
{
  HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
  bool_t bUninit = SUCCEEDED(hr) ? DM_TRUE : DM_FALSE;
  bool_t bAvail = (SUCCEEDED(hr) || (RPC_E_CHANGED_MODE == hr))
                      ? af__mic_find_endpoint(NULL, NULL, 0u)
                      : DM_FALSE;

  if (bUninit) { CoUninitialize(); }
  return bAvail;
}

int af_plat_mic_open(dm_in uint32 u32SampleRate, dm_in uint8 u8Channels)
{
  int iRc = DM_FAILD;

  if ((AF_MIC_RATE_HZ != u32SampleRate) || ((1u != u8Channels) && (2u != u8Channels)))
  {
    return DM_INVALID;
  }
  AcquireSRWLockExclusive(&g_stAfMic.stLock);
  if (g_stAfMic.bOpen)
  {
    ReleaseSRWLockExclusive(&g_stAfMic.stLock);
    return AF_ERR_AUDIO_BUSY;
  }
  g_stAfMic.u8InCh = u8Channels;
  g_stAfMic.iStartRc = DM_FAILD;
  atomic_store_explicit(&g_stAfMic.bStop, DM_FALSE, memory_order_relaxed);
  atomic_store_explicit(&g_stAfMic.bDevLost, DM_FALSE, memory_order_relaxed);
  atomic_store_explicit(&g_stAfMic.u32RingWr, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_stAfMic.u32RingRd, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_stAfMic.u32Writes, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_stAfMic.u32Underruns, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_stAfMic.u32Overruns, 0u, memory_order_relaxed);
  g_stAfMic.hStopEv = CreateEventW(NULL, TRUE, FALSE, NULL);
  g_stAfMic.hStartEv = CreateEventW(NULL, TRUE, FALSE, NULL);
  if ((NULL != g_stAfMic.hStopEv) && (NULL != g_stAfMic.hStartEv))
  {
    g_stAfMic.hThread = (HANDLE)_beginthreadex(NULL, 0u, af__mic_render_thread, NULL, 0u, NULL);
  }
  if ((NULL != g_stAfMic.hThread) &&
      (WAIT_OBJECT_0 == WaitForSingleObject(g_stAfMic.hStartEv, AF_MIC_START_WAIT_MS)))
  {
    iRc = g_stAfMic.iStartRc;
  }
  if (DM_SUCCESS != iRc)
  {
    af__mic_stop_thread_locked(DM_FALSE);
    ReleaseSRWLockExclusive(&g_stAfMic.stLock);
    return iRc;
  }
  g_stAfMic.bOpen = DM_TRUE;
  ReleaseSRWLockExclusive(&g_stAfMic.stLock);
  return DM_SUCCESS;
}

int af_plat_mic_write(dm_in const int16 *pi16Pcm, dm_in uint32 u32Frames)
{
  uint32 u32Wr = 0u;
  uint32 u32Rd = 0u;
  uint32 u32Space = 0u;
  uint32 u32Write = 0u;
  uint32 i = 0u;

  if ((NULL == pi16Pcm) || (0u == u32Frames)) { return DM_INVALID; }
  AcquireSRWLockShared(&g_stAfMic.stLock);
  if ((!g_stAfMic.bOpen) || atomic_load_explicit(&g_stAfMic.bDevLost, memory_order_acquire))
  {
    ReleaseSRWLockShared(&g_stAfMic.stLock);
    return AF_ERR_AUDIO_NO_DEV;
  }
  u32Wr = atomic_load_explicit(&g_stAfMic.u32RingWr, memory_order_relaxed);
  u32Rd = atomic_load_explicit(&g_stAfMic.u32RingRd, memory_order_acquire);
  u32Space = AF_MIC_RING_CAP - (u32Wr - u32Rd);
  u32Write = (u32Frames <= u32Space) ? u32Frames : u32Space;
  if (u32Write < u32Frames)
  {
    atomic_fetch_add_explicit(&g_stAfMic.u32Overruns, 1u, memory_order_relaxed);
  }
  for (i = 0u; i < u32Write; i++)
  {
    uint32 u32Slot = (u32Wr + i) & AF_MIC_RING_MASK;
    int16 i16L = (2u == g_stAfMic.u8InCh) ? pi16Pcm[i * 2u] : pi16Pcm[i];
    int16 i16R = (2u == g_stAfMic.u8InCh) ? pi16Pcm[(i * 2u) + 1u] : i16L;
    g_stAfMic.ai16Ring[u32Slot * 2u] = i16L;
    g_stAfMic.ai16Ring[(u32Slot * 2u) + 1u] = i16R;
  }
  atomic_store_explicit(&g_stAfMic.u32RingWr, u32Wr + u32Write, memory_order_release);
  atomic_fetch_add_explicit(&g_stAfMic.u32Writes, 1u, memory_order_relaxed);
  ReleaseSRWLockShared(&g_stAfMic.stLock);
  return DM_SUCCESS;
}

void af_plat_mic_close(void)
{
  bool_t bWasOpen = DM_FALSE;

  AcquireSRWLockExclusive(&g_stAfMic.stLock);
  bWasOpen = g_stAfMic.bOpen;
  if (bWasOpen || (NULL != g_stAfMic.hThread) || (NULL != g_stAfMic.hStopEv) ||
      (NULL != g_stAfMic.hStartEv))
  {
    af__mic_stop_thread_locked(bWasOpen);
  }
  ReleaseSRWLockExclusive(&g_stAfMic.stLock);
}
