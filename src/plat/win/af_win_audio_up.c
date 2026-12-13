/**
 ******************************************************************************
 * @file    af_win_audio_up.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-015 Windows 虚拟麦克风桥接（WASAPI 仅匹配已签名虚拟声卡输入口，绝不误走物理扬声器）。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_mic"

#include "af_win_int.h"
#include "plat/af_plat_mic.h"
#include <dm/module.h>
#include "af_modules.h"

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <propsys.h>

#include <string.h>

#define AF_MIC_RATE_HZ        48000u
#define AF_MIC_BUF_HNS        600000
#define AF_MIC_FLAGS_AUTOCONV (AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY)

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

typedef struct af__win_mic_ctx
{
  SRWLOCK stLock;
  IAudioClient *pCli;
  IAudioRenderClient *pRen;
  UINT32 u32BufFrames;
  uint8 u8InCh, u8RenderCh;
  bool_t bRenderFloat, bOpen, bCoUninit;
  DWORD dwOpenTid;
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

static void af__mic_close_locked(void)
{
  if (NULL != g_stAfMic.pCli) { (void)IAudioClient_Stop(g_stAfMic.pCli); }
  af__mic_rel((void **)&g_stAfMic.pRen);
  af__mic_rel((void **)&g_stAfMic.pCli);
  g_stAfMic.u32BufFrames = 0u;
  g_stAfMic.bOpen = DM_FALSE;
  if (g_stAfMic.bCoUninit && (GetCurrentThreadId() == g_stAfMic.dwOpenTid)) { CoUninitialize(); }
  g_stAfMic.bCoUninit = DM_FALSE; g_stAfMic.dwOpenTid = 0u;
}

bool_t af_plat_mic_available(void)
{
  HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
  bool_t bUninit = SUCCEEDED(hr) ? DM_TRUE : DM_FALSE;
  bool_t bAvail = (SUCCEEDED(hr) || (RPC_E_CHANGED_MODE == hr))
                      ? af__mic_find_endpoint(NULL, NULL, 0u) : DM_FALSE;
  if (bUninit) { CoUninitialize(); }
  return bAvail;
}

static int af__mic_open_client_locked(dm_io IMMDevice *pDev, dm_in uint32 u32Rate,
                                      dm_in uint8 u8Ch, dm_in const char *pcName)
{
  IAudioClient *pCli = NULL;
  uint8 u8RenCh = u8Ch;
  bool_t bFloat = DM_FALSE;

  if (FAILED(IMMDevice_Activate(pDev, &kAfMicIidClient, CLSCTX_ALL, NULL, (void **)&pCli)) ||
      (NULL == pCli))
  {
    return DM_FAILD;
  }
  if (af__mic_try_init_s16(pCli, u32Rate, u8Ch)) { u8RenCh = u8Ch; }
  else if ((1u == u8Ch) && af__mic_try_init_s16(pCli, u32Rate, 2u)) { u8RenCh = 2u; }
  else if (!af__mic_try_init_mix(pCli, &u8RenCh, &bFloat))
  {
    af__mic_rel((void **)&pCli);
    return DM_FAILD;
  }
  if (FAILED(IAudioClient_GetBufferSize(pCli, &g_stAfMic.u32BufFrames)) ||
      FAILED(IAudioClient_GetService(pCli, &kAfMicIidRender, (void **)&g_stAfMic.pRen)) ||
      FAILED(IAudioClient_Start(pCli)))
  {
    af__mic_rel((void **)&g_stAfMic.pRen);
    af__mic_rel((void **)&pCli);
    return DM_FAILD;
  }
  g_stAfMic.pCli = pCli; g_stAfMic.u8InCh = u8Ch; g_stAfMic.u8RenderCh = u8RenCh;
  g_stAfMic.bRenderFloat = bFloat; g_stAfMic.bOpen = DM_TRUE;
  DM_LOG_INFO("WASAPI virtual mic opened: '%s' in=%uch ren=%uch float=%d buf=%u", pcName,
              (uint32)u8Ch, (uint32)u8RenCh, bFloat ? 1 : 0, (uint32)g_stAfMic.u32BufFrames);
  return DM_SUCCESS;
}

int af_plat_mic_open(dm_in uint32 u32SampleRate, dm_in uint8 u8Channels)
{
  IMMDevice *pDev = NULL;
  char acName[256];
  HRESULT hrCo = E_FAIL;
  int iRc = DM_FAILD;

  if ((AF_MIC_RATE_HZ != u32SampleRate) || ((1u != u8Channels) && (2u != u8Channels)))
  {
    return DM_INVALID;
  }
  AcquireSRWLockExclusive(&g_stAfMic.stLock);
  if (g_stAfMic.bOpen) { ReleaseSRWLockExclusive(&g_stAfMic.stLock); return AF_ERR_AUDIO_BUSY; }
  hrCo = CoInitializeEx(NULL, COINIT_MULTITHREADED);
  if (FAILED(hrCo) && (RPC_E_CHANGED_MODE != hrCo))
  {
    ReleaseSRWLockExclusive(&g_stAfMic.stLock);
    return DM_FAILD;
  }
  g_stAfMic.bCoUninit = SUCCEEDED(hrCo) ? DM_TRUE : DM_FALSE;
  g_stAfMic.dwOpenTid = GetCurrentThreadId();
  if (!af__mic_find_endpoint(&pDev, acName, sizeof(acName)))
  {
    af__mic_close_locked();
    ReleaseSRWLockExclusive(&g_stAfMic.stLock);
    return AF_ERR_AUDIO_NO_DEV;
  }
  iRc = af__mic_open_client_locked(pDev, u32SampleRate, u8Channels, acName);
  af__mic_rel((void **)&pDev);
  if (DM_SUCCESS != iRc) { af__mic_close_locked(); }
  ReleaseSRWLockExclusive(&g_stAfMic.stLock);
  return iRc;
}

static void af__mic_copy_pcm(dm_out BYTE *pDst, dm_in const int16 *pi16Pcm, dm_in uint32 u32Frames)
{
  uint32 i = 0u;

  if ((!g_stAfMic.bRenderFloat) && (g_stAfMic.u8InCh == g_stAfMic.u8RenderCh))
  {
    memcpy(pDst, pi16Pcm, (size_t)u32Frames * (size_t)g_stAfMic.u8RenderCh * sizeof(int16));
    return;
  }
  if (!g_stAfMic.bRenderFloat)
  {
    int16 *pi16Out = (int16 *)(void *)pDst;
    for (i = 0u; i < u32Frames; i++)
    {
      pi16Out[i * 2u] = pi16Pcm[i];
      pi16Out[(i * 2u) + 1u] = pi16Pcm[i];
    }
    return;
  }
  {
    float *pfOut = (float *)(void *)pDst;
    for (i = 0u; i < u32Frames; i++)
    {
      float fL = (float)pi16Pcm[i * (uint32)g_stAfMic.u8InCh] / 32768.0f;
      float fR = (2u == g_stAfMic.u8InCh) ? ((float)pi16Pcm[(i * 2u) + 1u] / 32768.0f) : fL;
      if (1u == g_stAfMic.u8RenderCh) { pfOut[i] = fL; }
      else { pfOut[i * 2u] = fL; pfOut[(i * 2u) + 1u] = fR; }
    }
  }
}

int af_plat_mic_write(dm_in const int16 *pi16Pcm, dm_in uint32 u32Frames)
{
  UINT32 u32Pad = 0u;
  UINT32 u32Avail = 0u;
  UINT32 u32Write = 0u;
  BYTE *pDst = NULL;
  HRESULT hr = S_OK;

  if ((NULL == pi16Pcm) || (0u == u32Frames)) { return DM_INVALID; }
  AcquireSRWLockExclusive(&g_stAfMic.stLock);
  if ((!g_stAfMic.bOpen) || (NULL == g_stAfMic.pCli) || (NULL == g_stAfMic.pRen))
  {
    ReleaseSRWLockExclusive(&g_stAfMic.stLock);
    return AF_ERR_AUDIO_NO_DEV;
  }
  hr = IAudioClient_GetCurrentPadding(g_stAfMic.pCli, &u32Pad);
  if (FAILED(hr))
  {
    bool_t bLost = (AUDCLNT_E_DEVICE_INVALIDATED == hr) || (AUDCLNT_E_SERVICE_NOT_RUNNING == hr);
    if (bLost) { af__mic_close_locked(); }
    ReleaseSRWLockExclusive(&g_stAfMic.stLock);
    return bLost ? AF_ERR_AUDIO_NO_DEV : DM_FAILD;
  }
  u32Avail = (g_stAfMic.u32BufFrames > u32Pad) ? (g_stAfMic.u32BufFrames - u32Pad) : 0u;
  u32Write = (u32Frames < u32Avail) ? u32Frames : u32Avail;
  if (u32Write > 0u)
  {
    hr = IAudioRenderClient_GetBuffer(g_stAfMic.pRen, u32Write, &pDst);
    if (SUCCEEDED(hr) && (NULL != pDst))
    {
      af__mic_copy_pcm(pDst, pi16Pcm, u32Write);
      (void)IAudioRenderClient_ReleaseBuffer(g_stAfMic.pRen, u32Write, 0u);
    }
  }
  ReleaseSRWLockExclusive(&g_stAfMic.stLock);
  return SUCCEEDED(hr) ? DM_SUCCESS : DM_FAILD;
}

void af_plat_mic_close(void)
{
  AcquireSRWLockExclusive(&g_stAfMic.stLock);
  af__mic_close_locked();
  ReleaseSRWLockExclusive(&g_stAfMic.stLock);
}
