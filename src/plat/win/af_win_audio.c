/**
 ******************************************************************************
 * @file    af_win_audio.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows WASAPI 双轨回环采集（Process Loopback 主路径 + Endpoint Loopback 兜底）与热插拔监听。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_audio"

#include "af_win_int.h"
#include <dm/module.h>
#include "af_modules.h"

#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <process.h>
#include <propsys.h>

#include <stdatomic.h>
#include <string.h>

#define AF_AUD_BUF_HNS         200000
#define AF_AUD_ACT_WAIT_MS     5000u
#define AF_AUD_START_WAIT_MS   6000u
#define AF_AUD_SILENCE_WAIT_MS 20u
#define AF_AUD_LOST_RETRY_MS   500u

#define AF_AUD_FLAGS_AUTOCONV                                                                      \
  (AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK |                              \
   AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY)
#define AF_AUD_FLAGS_BASIC (AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK)

static const GUID kAfClsidMmDevEnum = {
    0xbcde0395u, 0xe52fu, 0x467cu, {0x8eu, 0x3du, 0xc4u, 0x57u, 0x92u, 0x91u, 0x69u, 0x2eu}};
static const GUID kAfIidMmDevEnum = {
    0xa95664d2u, 0x9614u, 0x4f35u, {0xa7u, 0x46u, 0xdeu, 0x8du, 0xb6u, 0x36u, 0x17u, 0xe6u}};
static const GUID kAfIidMmNotify = {
    0x7991eec9u, 0x7e89u, 0x4d85u, {0x83u, 0x90u, 0x6cu, 0x70u, 0x3cu, 0xecu, 0x60u, 0xc0u}};
static const GUID kAfIidActHandler = {
    0x41d949abu, 0x9862u, 0x444au, {0x80u, 0xf6u, 0xc2u, 0x61u, 0x33u, 0x4du, 0xa5u, 0xebu}};
static const GUID kAfIidAudioClient = {
    0x1cb9ad4cu, 0xdbfau, 0x4c32u, {0xb1u, 0x78u, 0xc2u, 0xf5u, 0x68u, 0xa7u, 0x03u, 0xb2u}};
static const GUID kAfIidAudioCap = {
    0xc8adbd64u, 0xe71eu, 0x48a0u, {0xa4u, 0xdeu, 0x18u, 0x5cu, 0x39u, 0x5cu, 0xd3u, 0x17u}};
static const GUID kAfIidAgileObj = {
    0x94ea2b94u, 0xe9ccu, 0x49e0u, {0xc0u, 0xffu, 0xeeu, 0x64u, 0xcau, 0x8fu, 0x5bu, 0x90u}};

/* ============================ COM / 句柄辅助与异步激活处理器 ============================ */

static void af__aud_rel(dm_io void **ppObj)
{ if ((NULL != ppObj) && (NULL != *ppObj)) { IUnknown_Release((IUnknown *)(*ppObj)); *ppObj = NULL; } }

static void af__aud_close_h(dm_io HANDLE *ph)
{ if ((NULL != ph) && (NULL != *ph)) { (void)CloseHandle(*ph); *ph = NULL; } }

static HRESULT af__aud_co_enter(dm_out bool_t *pbUninit)
{
  HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
  *pbUninit = SUCCEEDED(hr) ? DM_TRUE : DM_FALSE;
  return (SUCCEEDED(hr) || (RPC_E_CHANGED_MODE == hr)) ? S_OK : hr;
}

static void af__aud_wait_sole_ref(dm_io _Atomic LONG *plRef)
{
  uint32 u32Try = 0u;
  for (u32Try = 0u; u32Try < 20u; u32Try++) { if (atomic_load(plRef) <= 1) { return; } Sleep(1u); }
}

typedef struct af__aud_act_cb
{
  const IActivateAudioInterfaceCompletionHandlerVtbl *lpVtbl;
  _Atomic LONG lRef;
  HANDLE hDoneEv;
  HRESULT hrResult;
  IAudioClient *pClient;
} af__aud_act_cb_st;

static HRESULT STDMETHODCALLTYPE af__aud_act_qi(IActivateAudioInterfaceCompletionHandler *pThis,
                                                REFIID riid, void **ppv)
{
  if (NULL == ppv) { return E_POINTER; }
  if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &kAfIidActHandler) ||
      IsEqualIID(riid, &kAfIidAgileObj))
  {
    *ppv = pThis; IActivateAudioInterfaceCompletionHandler_AddRef(pThis); return S_OK;
  }
  *ppv = NULL;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE af__aud_act_addref(IActivateAudioInterfaceCompletionHandler *pThis)
{ return (ULONG)(atomic_fetch_add(&((af__aud_act_cb_st *)(void *)pThis)->lRef, 1) + 1); }

static ULONG STDMETHODCALLTYPE af__aud_act_release(IActivateAudioInterfaceCompletionHandler *pThis)
{
  af__aud_act_cb_st *pstCb = (af__aud_act_cb_st *)(void *)pThis;
  LONG lRem = atomic_fetch_sub(&pstCb->lRef, 1) - 1;
  if (0 == lRem) { af__aud_rel((void **)&pstCb->pClient); af__aud_close_h(&pstCb->hDoneEv); dm_free_tag(pstCb); }
  return (ULONG)lRem;
}

static HRESULT STDMETHODCALLTYPE af__aud_act_done(IActivateAudioInterfaceCompletionHandler *pThis,
                                                  IActivateAudioInterfaceAsyncOperation *pOp)
{
  af__aud_act_cb_st *pstCb = (af__aud_act_cb_st *)(void *)pThis;
  HRESULT hrAct = E_FAIL;
  IUnknown *pUnk = NULL;
  HRESULT hr = (NULL != pOp)
                   ? IActivateAudioInterfaceAsyncOperation_GetActivateResult(pOp, &hrAct, &pUnk)
                   : E_POINTER;

  if (SUCCEEDED(hr) && SUCCEEDED(hrAct) && (NULL != pUnk))
  {
    IAudioClient *pCli = NULL;
    pstCb->hrResult = IUnknown_QueryInterface(pUnk, &kAfIidAudioClient, (void **)&pCli);
    pstCb->pClient = pCli;
    IUnknown_Release(pUnk);
  }
  else
  {
    af__aud_rel((void **)&pUnk);
    pstCb->hrResult = FAILED(hr) ? hr : (FAILED(hrAct) ? hrAct : E_FAIL);
  }
  if (NULL != pstCb->hDoneEv) { (void)SetEvent(pstCb->hDoneEv); }
  return S_OK;
}

static const IActivateAudioInterfaceCompletionHandlerVtbl g_stAfAudActVtbl = {
    af__aud_act_qi, af__aud_act_addref, af__aud_act_release, af__aud_act_done};

/* ============================ 纯 C IMMNotificationClient ============================ */

typedef struct af__aud_notify
{
  const IMMNotificationClientVtbl *lpVtbl;
  _Atomic LONG lRef;
  HANDLE hWakeEv;
  _Atomic bool_t bClosed, bDefChanged, bStateChanged;
} af__aud_notify_st;

static HRESULT STDMETHODCALLTYPE af__aud_not_qi(IMMNotificationClient *pThis, REFIID riid,
                                                void **ppv)
{
  if (NULL == ppv) { return E_POINTER; }
  if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &kAfIidMmNotify) ||
      IsEqualIID(riid, &kAfIidAgileObj))
  {
    *ppv = pThis; IMMNotificationClient_AddRef(pThis); return S_OK;
  }
  *ppv = NULL;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE af__aud_not_addref(IMMNotificationClient *pThis)
{ return (ULONG)(atomic_fetch_add(&((af__aud_notify_st *)(void *)pThis)->lRef, 1) + 1); }

static ULONG STDMETHODCALLTYPE af__aud_not_release(IMMNotificationClient *pThis)
{
  af__aud_notify_st *pstN = (af__aud_notify_st *)(void *)pThis;
  LONG lRem = atomic_fetch_sub(&pstN->lRef, 1) - 1;
  if (0 == lRem)
  {
    af__aud_close_h(&pstN->hWakeEv);
    dm_free_tag(pstN);
  }
  return (ULONG)lRem;
}

static HRESULT STDMETHODCALLTYPE af__aud_not_state(IMMNotificationClient *pThis, LPCWSTR pwcDev,
                                                   DWORD dwState)
{
  af__aud_notify_st *pstN = (af__aud_notify_st *)(void *)pThis;
  (void)pwcDev; (void)dwState;
  if ((!atomic_load(&pstN->bClosed)) && (NULL != pstN->hWakeEv))
  { atomic_store(&pstN->bStateChanged, DM_TRUE); (void)SetEvent(pstN->hWakeEv); }
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE af__aud_not_noop_dev(IMMNotificationClient *pThis, LPCWSTR pwcDev)
{ (void)pThis; (void)pwcDev; return S_OK; }

static HRESULT STDMETHODCALLTYPE af__aud_not_default(IMMNotificationClient *pThis, EDataFlow eFlow,
                                                     ERole eRole, LPCWSTR pwcDev)
{
  af__aud_notify_st *pstN = (af__aud_notify_st *)(void *)pThis;
  (void)pwcDev;
  if ((eRender == eFlow) && (eConsole == eRole) && (!atomic_load(&pstN->bClosed)) &&
      (NULL != pstN->hWakeEv))
  { atomic_store(&pstN->bDefChanged, DM_TRUE); (void)SetEvent(pstN->hWakeEv); }
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE af__aud_not_prop(IMMNotificationClient *pThis, LPCWSTR pwcDev,
                                                  const PROPERTYKEY stKey)
{ (void)pThis; (void)pwcDev; (void)stKey; return S_OK; }

static const IMMNotificationClientVtbl g_stAfAudNotVtbl = {
    af__aud_not_qi, af__aud_not_addref, af__aud_not_release, af__aud_not_state,
    af__aud_not_noop_dev, af__aud_not_noop_dev, af__aud_not_default, af__aud_not_prop};

static bool_t af__aud_enum_open(dm_in HANDLE hWakeEv, dm_out IMMDeviceEnumerator **ppEnum,
                                dm_out af__aud_notify_st **ppNotify)
{
  af__aud_notify_st *pstN = NULL;
  HANDLE hProc = GetCurrentProcess();

  *ppEnum = NULL;
  *ppNotify = NULL;
  if ((NULL == hWakeEv) ||
      FAILED(CoCreateInstance(&kAfClsidMmDevEnum, NULL, CLSCTX_ALL, &kAfIidMmDevEnum,
                              (void **)ppEnum)) || (NULL == *ppEnum))
  {
    return DM_FALSE;
  }
  pstN = (af__aud_notify_st *)dm_malloc_tag(sizeof(*pstN), AF_TAG_AUDIO);
  if (NULL == pstN)
  {
    af__aud_rel((void **)ppEnum);
    return DM_FALSE;
  }
  memset(pstN, 0, sizeof(*pstN));
  pstN->lpVtbl = &g_stAfAudNotVtbl;
  atomic_init(&pstN->lRef, 1);
  atomic_init(&pstN->bClosed, DM_FALSE);
  atomic_init(&pstN->bDefChanged, DM_FALSE);
  atomic_init(&pstN->bStateChanged, DM_FALSE);
  if (!DuplicateHandle(hProc, hWakeEv, hProc, &pstN->hWakeEv, 0u, FALSE, DUPLICATE_SAME_ACCESS))
  {
    dm_free_tag(pstN);
    af__aud_rel((void **)ppEnum);
    return DM_FALSE;
  }
  if (SUCCEEDED(IMMDeviceEnumerator_RegisterEndpointNotificationCallback(
          *ppEnum, (IMMNotificationClient *)(void *)pstN)))
  {
    *ppNotify = pstN;
  }
  else { (void)af__aud_not_release((IMMNotificationClient *)(void *)pstN); }
  return DM_TRUE;
}

static void af__aud_enum_close(dm_io IMMDeviceEnumerator **ppEnum,
                               dm_io af__aud_notify_st **ppNotify)
{
  if ((NULL != *ppEnum) && (NULL != *ppNotify))
  {
    atomic_store(&(*ppNotify)->bClosed, DM_TRUE);
    (void)IMMDeviceEnumerator_UnregisterEndpointNotificationCallback(
        *ppEnum, (IMMNotificationClient *)(void *)(*ppNotify));
    af__aud_wait_sole_ref(&(*ppNotify)->lRef);
    (void)af__aud_not_release((IMMNotificationClient *)(void *)(*ppNotify));
    *ppNotify = NULL;
  }
  af__aud_rel((void **)ppEnum);
}

/* ============================ 双轨 WASAPI 客户端初始化 ============================ */

static HRESULT af__aud_activate_proc_loopback(dm_out IAudioClient **ppCli)
{
  AUDIOCLIENT_ACTIVATION_PARAMS stParams;
  PROPVARIANT stProp;
  af__aud_act_cb_st *pstCb = NULL;
  IActivateAudioInterfaceAsyncOperation *pOp = NULL;
  HRESULT hr = E_FAIL;

  *ppCli = NULL;
  pstCb = (af__aud_act_cb_st *)dm_malloc_tag(sizeof(*pstCb), AF_TAG_AUDIO);
  if (NULL == pstCb) { return E_OUTOFMEMORY; }
  memset(pstCb, 0, sizeof(*pstCb));
  pstCb->lpVtbl = &g_stAfAudActVtbl;
  atomic_init(&pstCb->lRef, 1);
  pstCb->hrResult = E_FAIL;
  pstCb->hDoneEv = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (NULL == pstCb->hDoneEv) { dm_free_tag(pstCb); return E_OUTOFMEMORY; }
  memset(&stParams, 0, sizeof(stParams));
  stParams.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
  stParams.ProcessLoopbackParams.TargetProcessId = GetCurrentProcessId();
  stParams.ProcessLoopbackParams.ProcessLoopbackMode =
      PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;
  memset(&stProp, 0, sizeof(stProp));
  stProp.vt = VT_BLOB;
  stProp.blob.cbSize = (ULONG)sizeof(stParams);
  stProp.blob.pBlobData = (BYTE *)&stParams;
  hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, &kAfIidAudioClient,
                                   &stProp,
                                   (IActivateAudioInterfaceCompletionHandler *)(void *)pstCb,
                                   &pOp);
  if (SUCCEEDED(hr))
  {
    if (WAIT_OBJECT_0 == WaitForSingleObject(pstCb->hDoneEv, AF_AUD_ACT_WAIT_MS))
    {
      hr = pstCb->hrResult; *ppCli = pstCb->pClient; pstCb->pClient = NULL;
    }
    else { hr = E_ABORT; }
  }
  af__aud_rel((void **)&pOp);
  af__aud_wait_sole_ref(&pstCb->lRef);
  (void)af__aud_act_release((IActivateAudioInterfaceCompletionHandler *)(void *)pstCb);
  return hr;
}

static bool_t af__aud_try_init_target(dm_io IAudioClient *pCli, dm_in DWORD dwFlags,
                                      dm_in uint32 u32OutRate,
                                      dm_out af_win_aud_src_fmt_st *pstSrc)
{
  WAVEFORMATEX stWfx;
  af_win_aud_fill_wfx(&stWfx, u32OutRate, DM_FALSE, pstSrc);
  if (SUCCEEDED(IAudioClient_Initialize(pCli, AUDCLNT_SHAREMODE_SHARED, dwFlags, AF_AUD_BUF_HNS,
                                        0, &stWfx, NULL)))
  {
    return DM_TRUE;
  }
  af_win_aud_fill_wfx(&stWfx, u32OutRate, DM_TRUE, pstSrc);
  return SUCCEEDED(IAudioClient_Initialize(pCli, AUDCLNT_SHAREMODE_SHARED, dwFlags, AF_AUD_BUF_HNS,
                                           0, &stWfx, NULL))
             ? DM_TRUE
             : DM_FALSE;
}

static bool_t af__aud_init_ep_fallback(dm_io IMMDevice *pDev, dm_in uint32 u32OutRate,
                                       dm_out IAudioClient **ppCli,
                                       dm_out af_win_aud_src_fmt_st *pstSrc, dm_out int *piMode)
{
  IAudioClient *pCli = NULL;
  WAVEFORMATEX *pMixFmt = NULL;
  HRESULT hr = IMMDevice_Activate(pDev, &kAfIidAudioClient, CLSCTX_ALL, NULL, (void **)&pCli);

  *ppCli = NULL;
  if (FAILED(hr) || (NULL == pCli)) { return DM_FALSE; }
  if (af__aud_try_init_target(pCli, AF_AUD_FLAGS_AUTOCONV, u32OutRate, pstSrc))
  {
    *ppCli = pCli; *piMode = 2; return DM_TRUE;
  }
  hr = IAudioClient_GetMixFormat(pCli, &pMixFmt);
  if (SUCCEEDED(hr) && (NULL != pMixFmt))
  {
    bool_t bOk = af_win_aud_parse_wfx(pMixFmt, pstSrc) &&
                 SUCCEEDED(IAudioClient_Initialize(pCli, AUDCLNT_SHAREMODE_SHARED,
                                                   AF_AUD_FLAGS_BASIC, AF_AUD_BUF_HNS, 0,
                                                   pMixFmt, NULL));
    CoTaskMemFree(pMixFmt);
    if (bOk) { *ppCli = pCli; *piMode = 3; return DM_TRUE; }
  }
  af__aud_rel((void **)&pCli);
  return DM_FALSE;
}

static bool_t af__aud_probe_render_dev(dm_io IMMDeviceEnumerator *pEnum, dm_out IMMDevice **ppDev)
{
  IMMDevice *pDev = NULL;
  if (NULL != ppDev) { *ppDev = NULL; }
  if ((NULL == pEnum) ||
      FAILED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(pEnum, eRender, eConsole, &pDev)) ||
      (NULL == pDev))
  {
    return DM_FALSE;
  }
  if (NULL != ppDev) { *ppDev = pDev; }
  else { IMMDevice_Release(pDev); }
  return DM_TRUE;
}

/* ============================ 采集会话上下文与主循环 ============================ */

typedef struct af__aud_loop
{
  IMMDeviceEnumerator *pEnum;
  af__aud_notify_st *pstNotify;
  IAudioClient *pCli;
  IAudioCaptureClient *pCap;
  HANDLE hDataEv, hReopenEv;
  af_win_aud_conv_st stConv;
  uint32 u32OutRate;
  uint16 u16OutFrame;
  bool_t bStarted;
} af__aud_loop_st;

typedef struct af__aud_ctl
{
  SRWLOCK stLock;
  af_plat_aud_cfg_st stCfg;
  HANDLE hThread, hStopEv, hStartEv;
  int iStartRc;
  _Atomic bool_t bRunning, bStop;
  _Atomic int iLastMode;
} af__aud_ctl_st;

typedef struct af__aud_watch
{
  SRWLOCK stLock;
  af_plat_aud_ev_cb pfOnEv;
  void *pvUser;
  HANDLE hThread, hStopEv, hWakeEv;
  _Atomic bool_t bRunning, bStop;
} af__aud_watch_st;

static af__aud_ctl_st g_stAud = {.stLock = SRWLOCK_INIT};
static af__aud_watch_st g_stWatch = {.stLock = SRWLOCK_INIT};

int af_win_audio_last_mode(void) { return atomic_load(&g_stAud.iLastMode); }

static void af__aud_close_client(dm_io af__aud_loop_st *pstL)
{
  if ((NULL != pstL->pCli) && pstL->bStarted)
  {
    (void)IAudioClient_Stop(pstL->pCli);
    pstL->bStarted = DM_FALSE;
  }
  af__aud_rel((void **)&pstL->pCap);
  af__aud_rel((void **)&pstL->pCli);
}

static int af__aud_open_client(dm_io af__aud_loop_st *pstL)
{
  static _Atomic uint64 s_u64FbWarnMs = 0u;
  IMMDevice *pDev = NULL;
  IAudioClient *pCli = NULL;
  af_win_aud_src_fmt_st stSrc;
  HRESULT hrProc = E_FAIL;
  int iMode = 0;

  if (!af__aud_probe_render_dev(pstL->pEnum, &pDev)) { return AF_ERR_AUDIO_NO_DEV; }
  memset(&stSrc, 0, sizeof(stSrc));
  hrProc = af__aud_activate_proc_loopback(&pCli);
  if (SUCCEEDED(hrProc) && (NULL != pCli))
  {
    if (af__aud_try_init_target(pCli, AF_AUD_FLAGS_AUTOCONV, pstL->u32OutRate, &stSrc) ||
        af__aud_try_init_target(pCli, AF_AUD_FLAGS_BASIC, pstL->u32OutRate, &stSrc))
    {
      iMode = 1;
    }
    else
    {
      hrProc = E_FAIL;
      af__aud_rel((void **)&pCli);
    }
  }
  if (NULL == pCli)
  {
    if (!af__aud_init_ep_fallback(pDev, pstL->u32OutRate, &pCli, &stSrc, &iMode))
    {
      af__aud_rel((void **)&pDev);
      return DM_FAILD;
    }
    if (af_win_warn_allow(&s_u64FbWarnMs))
    {
      DM_LOG_WARN("process loopback unavailable (hr=0x%08lx), fallback to endpoint loopback mode=%d",
                  (unsigned long)hrProc, iMode);
    }
  }
  af__aud_rel((void **)&pDev);
  if (FAILED(IAudioClient_SetEventHandle(pCli, pstL->hDataEv)) ||
      FAILED(IAudioClient_GetService(pCli, &kAfIidAudioCap, (void **)&pstL->pCap)) ||
      (DM_SUCCESS != af_win_aud_conv_init(&pstL->stConv, &stSrc, pstL->u32OutRate,
                                          pstL->u16OutFrame)) ||
      FAILED(IAudioClient_Start(pCli)))
  {
    af__aud_rel((void **)&pstL->pCap); af__aud_rel((void **)&pCli); return DM_FAILD;
  }
  pstL->pCli = pCli; pstL->bStarted = DM_TRUE;
  atomic_store(&g_stAud.iLastMode, iMode);
  DM_LOG_INFO("WASAPI capture started: mode=%d src=%uHz/%uch fmt=%d", iMode,
              stSrc.u32SampleRate, (uint32)stSrc.u16Channels, (int)stSrc.eSampleFmt);
  return DM_SUCCESS;
}

static bool_t af__aud_is_dev_invalid(dm_in HRESULT hr)
{ return ((AUDCLNT_E_DEVICE_INVALIDATED == hr) || (AUDCLNT_E_SERVICE_NOT_RUNNING == hr)) ? DM_TRUE : DM_FALSE; }

static bool_t af__aud_check_dev_invalid(dm_in HRESULT hr)
{
  static _Atomic uint64 s_u64InvWarnMs = 0u;

  if (!af__aud_is_dev_invalid(hr))
  {
    return DM_FALSE;
  }
  if (af_win_warn_allow(&s_u64InvWarnMs))
  {
    DM_LOG_WARN("WASAPI capture device invalidated (hr=0x%08lx), reconnecting", (unsigned long)hr);
  }
  return DM_TRUE;
}

static bool_t af__aud_drain_packets(dm_io af__aud_loop_st *pstL)
{
  UINT32 u32Pkt = 0u;
  HRESULT hr = S_OK;

  while (!atomic_load(&g_stAud.bStop))
  {
    BYTE *pData = NULL;
    UINT32 u32Frames = 0u;
    DWORD dwFlags = 0u;
    UINT64 u64QpcPos = 0ULL;

    hr = IAudioCaptureClient_GetNextPacketSize(pstL->pCap, &u32Pkt);
    if (FAILED(hr)) { return af__aud_check_dev_invalid(hr) ? DM_FALSE : DM_TRUE; }
    if (0u == u32Pkt) { return DM_TRUE; }
    hr = IAudioCaptureClient_GetBuffer(pstL->pCap, &pData, &u32Frames, &dwFlags, NULL, &u64QpcPos);
    if (FAILED(hr)) { return af__aud_check_dev_invalid(hr) ? DM_FALSE : DM_TRUE; }
    if (u32Frames > 0u)
    {
      uint64 u64NowUs = dm_hrtime() / 1000ULL;
      bool_t bTsErr = (0u != (dwFlags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR)) ? DM_TRUE : DM_FALSE;
      af_win_aud_pkt_st stPkt = {
          pData, (uint32)u32Frames,
          af_win_aud_align_qpc_us(u64QpcPos, u64NowUs, (uint32)u32Frames,
                                  pstL->stConv.stSrc.u32SampleRate, bTsErr),
          (0u != (dwFlags & AUDCLNT_BUFFERFLAGS_SILENT)) ? DM_TRUE : DM_FALSE,
          (0u != (dwFlags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY)) ? DM_TRUE : DM_FALSE};
      (void)af_win_aud_conv_push(&pstL->stConv, &stPkt, g_stAud.stCfg.pfOnPcm,
                                 g_stAud.stCfg.pvUser);
    }
    (void)IAudioCaptureClient_ReleaseBuffer(pstL->pCap, u32Frames);
  }
  return DM_TRUE;
}

static void af__aud_emit_timeout_silence(dm_io af__aud_loop_st *pstL)
{
  uint64 u64NowUs = dm_hrtime() / 1000ULL;
  uint32 u32Frames = ((pstL->stConv.stSrc.u32SampleRate * (uint32)pstL->u16OutFrame) +
                      pstL->u32OutRate - 1u) / pstL->u32OutRate;
  uint64 u64DurUs = ((uint64)pstL->u16OutFrame * 1000000ULL) / (uint64)pstL->u32OutRate;
  af_win_aud_pkt_st stPkt;

  if (0u == u32Frames) { return; }
  memset(&stPkt, 0, sizeof(stPkt));
  stPkt.u32SrcFrames = u32Frames;
  stPkt.u64CaptureUs = (u64NowUs > u64DurUs) ? (u64NowUs - u64DurUs) : 0ULL;
  stPkt.bSilent = DM_TRUE;
  (void)af_win_aud_conv_push(&pstL->stConv, &stPkt, g_stAud.stCfg.pfOnPcm, g_stAud.stCfg.pvUser);
}

static void af__aud_handle_reopen(dm_io af__aud_loop_st *pstL, dm_in bool_t bForce)
{
  bool_t bDefChg = (NULL != pstL->pstNotify)
                       ? atomic_exchange(&pstL->pstNotify->bDefChanged, DM_FALSE) : DM_FALSE;
  bool_t bStateChg = (NULL != pstL->pstNotify)
                         ? atomic_exchange(&pstL->pstNotify->bStateChanged, DM_FALSE) : DM_FALSE;
  bool_t bWasLost = (NULL == pstL->pCap) ? DM_TRUE : DM_FALSE;

  if ((!bForce) && (!bDefChg) && (!(bWasLost && bStateChg))) { return; }
  if (bDefChg)
  {
    DM_LOG_INFO("default render endpoint changed, reopening WASAPI capture");
  }
  af__aud_close_client(pstL);
  if (DM_SUCCESS == af__aud_open_client(pstL))
  {
    af_win_aud_conv_reset(&pstL->stConv, DM_TRUE);
    if (NULL != g_stAud.stCfg.pfOnEv)
    {
      if (bWasLost) { g_stAud.stCfg.pfOnEv(AF_PLAT_AUD_EV_DEV_READY, g_stAud.stCfg.pvUser); }
      g_stAud.stCfg.pfOnEv(AF_PLAT_AUD_EV_DISCONTINUITY, g_stAud.stCfg.pvUser);
    }
    return;
  }
  if ((!bWasLost) && (NULL != g_stAud.stCfg.pfOnEv))
  {
    g_stAud.stCfg.pfOnEv(AF_PLAT_AUD_EV_DEV_LOST, g_stAud.stCfg.pvUser);
  }
}

static void af__aud_run_loop(dm_io af__aud_loop_st *pstL)
{
  HANDLE ahWait[3] = {g_stAud.hStopEv, pstL->hReopenEv, pstL->hDataEv};

  while (!atomic_load(&g_stAud.bStop))
  {
    DWORD dwW = 0u;
    if (NULL == pstL->pCap)
    {
      dwW = WaitForMultipleObjects(2u, ahWait, FALSE, AF_AUD_LOST_RETRY_MS);
      if (WAIT_OBJECT_0 == dwW) { break; }
      af__aud_handle_reopen(pstL, (WAIT_TIMEOUT == dwW) ? DM_TRUE : DM_FALSE);
      continue;
    }
    dwW = WaitForMultipleObjects(3u, ahWait, FALSE, AF_AUD_SILENCE_WAIT_MS);
    if (WAIT_OBJECT_0 == dwW) { break; }
    if ((WAIT_OBJECT_0 + 1u) == dwW) { af__aud_handle_reopen(pstL, DM_FALSE); }
    else if ((WAIT_OBJECT_0 + 2u) == dwW)
    {
      if (!af__aud_drain_packets(pstL)) { af__aud_handle_reopen(pstL, DM_TRUE); }
    }
    else if (WAIT_TIMEOUT == dwW) { af__aud_emit_timeout_silence(pstL); }
  }
}

static unsigned __stdcall af__aud_thread_main(void *pvArg)
{
  af__aud_loop_st stL;
  HRESULT hrCo = CoInitializeEx(NULL, COINIT_MULTITHREADED);
  int iRc = DM_FAILD;

  (void)pvArg;
  memset(&stL, 0, sizeof(stL));
  stL.u32OutRate = (0u != g_stAud.stCfg.u32SampleRate) ? g_stAud.stCfg.u32SampleRate : 48000u;
  stL.u16OutFrame =
      (0u != g_stAud.stCfg.u16FrameSamples) ? g_stAud.stCfg.u16FrameSamples : AF_WIN_AUD_MAX_FRAME;
  stL.hDataEv = CreateEventW(NULL, FALSE, FALSE, NULL);
  stL.hReopenEv = CreateEventW(NULL, FALSE, FALSE, NULL);
  if ((NULL != stL.hDataEv) && (NULL != stL.hReopenEv) &&
      af__aud_enum_open(stL.hReopenEv, &stL.pEnum, &stL.pstNotify))
  {
    iRc = af__aud_open_client(&stL);
  }
  g_stAud.iStartRc = iRc;
  if (NULL != g_stAud.hStartEv) { (void)SetEvent(g_stAud.hStartEv); }
  if (DM_SUCCESS == iRc)
  {
    (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
    af__aud_run_loop(&stL);
  }
  af__aud_close_client(&stL);
  af__aud_enum_close(&stL.pEnum, &stL.pstNotify);
  af__aud_close_h(&stL.hReopenEv);
  af__aud_close_h(&stL.hDataEv);
  if (SUCCEEDED(hrCo)) { CoUninitialize(); }
  return 0u;
}

static unsigned __stdcall af__aud_watch_thread(void *pvArg)
{
  HRESULT hrCo = CoInitializeEx(NULL, COINIT_MULTITHREADED);
  IMMDeviceEnumerator *pEnum = NULL;
  af__aud_notify_st *pstNotify = NULL;
  HANDLE ahWait[2] = {g_stWatch.hStopEv, g_stWatch.hWakeEv};

  (void)pvArg;
  if (af__aud_enum_open(g_stWatch.hWakeEv, &pEnum, &pstNotify) && (NULL != pstNotify))
  {
    bool_t bLastAvail = af__aud_probe_render_dev(pEnum, NULL);
    if (bLastAvail && (NULL != g_stWatch.pfOnEv))
    {
      g_stWatch.pfOnEv(AF_PLAT_AUD_EV_DEV_READY, g_stWatch.pvUser);
    }
    while (!atomic_load(&g_stWatch.bStop))
    {
      DWORD dwW = WaitForMultipleObjects(2u, ahWait, FALSE, INFINITE);
      bool_t bNow = DM_FALSE;
      if (WAIT_OBJECT_0 == dwW) { break; }
      if ((WAIT_OBJECT_0 + 1u) != dwW) { continue; }
      atomic_store(&pstNotify->bDefChanged, DM_FALSE);
      atomic_store(&pstNotify->bStateChanged, DM_FALSE);
      bNow = af__aud_probe_render_dev(pEnum, NULL);
      if ((bNow != bLastAvail) && (NULL != g_stWatch.pfOnEv))
      {
        g_stWatch.pfOnEv(bNow ? AF_PLAT_AUD_EV_DEV_READY : AF_PLAT_AUD_EV_DEV_LOST,
                         g_stWatch.pvUser);
      }
      bLastAvail = bNow;
    }
  }
  af__aud_enum_close(&pEnum, &pstNotify);
  if (SUCCEEDED(hrCo)) { CoUninitialize(); }
  return 0u;
}

/* ============================ 对外 5 个平台契约函数 ============================ */

static void af__aud_ctl_cleanup(void)
{
  atomic_store(&g_stAud.bStop, DM_TRUE);
  if (NULL != g_stAud.hStopEv) { (void)SetEvent(g_stAud.hStopEv); }
  if (NULL != g_stAud.hThread) { (void)WaitForSingleObject(g_stAud.hThread, INFINITE); }
  af__aud_close_h(&g_stAud.hThread); af__aud_close_h(&g_stAud.hStopEv);
  af__aud_close_h(&g_stAud.hStartEv); atomic_store(&g_stAud.bRunning, DM_FALSE);
}

static void af__aud_watch_cleanup(void)
{
  atomic_store(&g_stWatch.bStop, DM_TRUE);
  if (NULL != g_stWatch.hStopEv) { (void)SetEvent(g_stWatch.hStopEv); }
  if (NULL != g_stWatch.hThread) { (void)WaitForSingleObject(g_stWatch.hThread, INFINITE); }
  af__aud_close_h(&g_stWatch.hThread); af__aud_close_h(&g_stWatch.hStopEv);
  af__aud_close_h(&g_stWatch.hWakeEv);
  g_stWatch.pfOnEv = NULL; g_stWatch.pvUser = NULL;
  atomic_store(&g_stWatch.bRunning, DM_FALSE);
}

bool_t af_plat_audio_is_available(void)
{
  bool_t bUninit = DM_FALSE;
  IMMDeviceEnumerator *pEnum = NULL;
  bool_t bAvail = DM_FALSE;

  if (FAILED(af__aud_co_enter(&bUninit))) { return DM_FALSE; }
  if (SUCCEEDED(CoCreateInstance(&kAfClsidMmDevEnum, NULL, CLSCTX_ALL, &kAfIidMmDevEnum,
                                 (void **)&pEnum)))
  {
    bAvail = af__aud_probe_render_dev(pEnum, NULL);
    af__aud_rel((void **)&pEnum);
  }
  if (bUninit) { CoUninitialize(); }
  return bAvail;
}

int af_plat_audio_start(dm_in const af_plat_aud_cfg_st *pstCfg)
{
  int iRc = DM_FAILD;
  uintptr_t uTh = 0u;

  if ((NULL == pstCfg) || (NULL == pstCfg->pfOnPcm) ||
      (pstCfg->u16FrameSamples > AF_WIN_AUD_MAX_FRAME) ||
      ((0u != pstCfg->u8Channels) && (AF_WIN_AUD_OUT_CH != pstCfg->u8Channels)))
  {
    return DM_INVALID;
  }
  AcquireSRWLockExclusive(&g_stAud.stLock);
  if (atomic_load(&g_stAud.bRunning))
  {
    ReleaseSRWLockExclusive(&g_stAud.stLock); return AF_ERR_AUDIO_BUSY;
  }
  g_stAud.stCfg = *pstCfg;
  g_stAud.iStartRc = DM_FAILD;
  g_stAud.hStopEv = CreateEventW(NULL, TRUE, FALSE, NULL);
  g_stAud.hStartEv = CreateEventW(NULL, TRUE, FALSE, NULL);
  atomic_store(&g_stAud.bStop, DM_FALSE);
  if ((NULL == g_stAud.hStopEv) || (NULL == g_stAud.hStartEv))
  {
    af__aud_ctl_cleanup(); ReleaseSRWLockExclusive(&g_stAud.stLock); return DM_ALLOC;
  }
  uTh = _beginthreadex(NULL, 0u, af__aud_thread_main, NULL, 0u, NULL);
  if (0u == uTh)
  {
    af__aud_ctl_cleanup(); ReleaseSRWLockExclusive(&g_stAud.stLock); return DM_FAILD;
  }
  g_stAud.hThread = (HANDLE)uTh;
  if (WAIT_OBJECT_0 == WaitForSingleObject(g_stAud.hStartEv, AF_AUD_START_WAIT_MS))
  {
    iRc = g_stAud.iStartRc;
  }
  if (DM_SUCCESS != iRc)
  {
    af__aud_ctl_cleanup(); ReleaseSRWLockExclusive(&g_stAud.stLock); return iRc;
  }
  atomic_store(&g_stAud.bRunning, DM_TRUE);
  ReleaseSRWLockExclusive(&g_stAud.stLock);
  return DM_SUCCESS;
}

void af_plat_audio_stop(void)
{
  AcquireSRWLockExclusive(&g_stAud.stLock);
  if (atomic_load(&g_stAud.bRunning)) { af__aud_ctl_cleanup(); }
  ReleaseSRWLockExclusive(&g_stAud.stLock);
}

int af_plat_audio_watch_start(dm_in af_plat_aud_ev_cb pfOnEv, dm_io void *pvUser)
{
  uintptr_t uTh = 0u;

  if (NULL == pfOnEv) { return DM_INVALID; }
  af_plat_audio_watch_stop();
  AcquireSRWLockExclusive(&g_stWatch.stLock);
  g_stWatch.pfOnEv = pfOnEv;
  g_stWatch.pvUser = pvUser;
  g_stWatch.hStopEv = CreateEventW(NULL, TRUE, FALSE, NULL);
  g_stWatch.hWakeEv = CreateEventW(NULL, FALSE, FALSE, NULL);
  atomic_store(&g_stWatch.bStop, DM_FALSE);
  if ((NULL == g_stWatch.hStopEv) || (NULL == g_stWatch.hWakeEv))
  {
    af__aud_watch_cleanup(); ReleaseSRWLockExclusive(&g_stWatch.stLock); return DM_ALLOC;
  }
  uTh = _beginthreadex(NULL, 0u, af__aud_watch_thread, NULL, 0u, NULL);
  if (0u == uTh)
  {
    af__aud_watch_cleanup(); ReleaseSRWLockExclusive(&g_stWatch.stLock); return DM_FAILD;
  }
  g_stWatch.hThread = (HANDLE)uTh;
  atomic_store(&g_stWatch.bRunning, DM_TRUE);
  ReleaseSRWLockExclusive(&g_stWatch.stLock);
  return DM_SUCCESS;
}

void af_plat_audio_watch_stop(void)
{
  AcquireSRWLockExclusive(&g_stWatch.stLock);
  if (atomic_load(&g_stWatch.bRunning)) { af__aud_watch_cleanup(); }
  ReleaseSRWLockExclusive(&g_stWatch.stLock);
}
