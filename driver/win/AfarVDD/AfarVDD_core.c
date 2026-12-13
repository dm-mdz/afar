/**
 ******************************************************************************
 * @file    AfarVDD_core.c
 * @author  Afar_C
 * @version 2.1.0
 * @brief   Pure C11 core for AfarVDD UMDF2 + IddCx virtual display driver
 *          (Named Pipe v2, EDID/mode table, D3D11 SwapChain & HW cursor).
 *
 * SPDX-License-Identifier: Apache-2.0
 ******************************************************************************
 */

#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <sddl.h>
#include <objbase.h>

#include <d3d11.h>
#include <dxgi1_5.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "af_vdd_ioctl.h"
#include "af_vdd_edid.h"
#include "af_vdd_drv.h"

#define AF_VDD_SWAP_WAIT_MS     100u
#define AF_VDD_PIPE_BUF_SIZE    4096u
#define AF_VDD_ADAPTER_WAIT_MS  2000u

/* Minimum-privilege SDDL: SYSTEM + LOCAL SERVICE (WUDFHost) + Admins full; IU read/write only */
static const wchar_t kPipeSddl[] =
    L"D:P(A;;GA;;;SY)(A;;GA;;;LS)(A;;GA;;;BA)(A;;GRGW;;;IU)";

static const GUID kFallbackContainerSeed = {
    0x7a4f2b10u, 0x9c3eu, 0x4d85u,
    {0xa1u, 0xb6u, 0x2eu, 0x8fu, 0x5cu, 0x9du, 0x3au, 0x17u}
};

static const AfarModeEntry kFallbackPresets[] = {
    {2360u, 1640u, 120u},
    {2360u, 1640u, 60u},
    {2560u, 1600u, 120u},
    {2560u, 1600u, 60u},
    {1920u, 1080u, 120u},
    {1920u, 1080u, 60u},
    {1280u, 720u, 60u},
};

struct AfarSwapChainRunner
{
  af_drv_handle_t SwapChain;
  af_drv_handle_t MonitorObject;
  HANDLE NextSurfaceEvent;
  HANDLE CursorEvent; /* borrowed from AfarMonitorContext; never closed here */
  HANDLE StopEvent;
  HANDLE ThreadHandle;
  LUID RenderAdapterLuid;
  DWORD LastShapeId;
  uint8_t *CursorBuf;
  ID3D11Device *D3dDevice;
  ID3D11DeviceContext *D3dContext;
  IDXGIDevice *DxgiDevice;
};

typedef struct AfarPipeWorkerArg
{
  AfarDeviceContext *DeviceCtx;
  HANDLE PipeHandle;
  uint64_t ClientId;
  UINT SlotIdx;
} AfarPipeWorkerArg;

static PVOID volatile g_pInitDeviceCtx = NULL;

static DWORD WINAPI PipeAcceptThreadProc(LPVOID pParam);

/* ============================ Signal & Mode Helpers ============================ */

void af_vdd_core_fill_signal(
    DISPLAYCONFIG_VIDEO_SIGNAL_INFO *pSig,
    UINT Width,
    UINT Height,
    UINT RefreshHz,
    BOOL IsTargetMode)
{
  const UINT hz = ((RefreshHz >= AF_VDD_MIN_REFRESH_HZ) &&
                   (RefreshHz <= AF_VDD_MAX_REFRESH_HZ))
                      ? RefreshHz
                      : 60u;

  RtlZeroMemory(pSig, sizeof(*pSig));
  pSig->pixelRate = (UINT64)Width * (UINT64)Height * (UINT64)hz;
  pSig->hSyncFreq.Numerator = Height * hz;
  pSig->hSyncFreq.Denominator = 1u;
  pSig->vSyncFreq.Numerator = hz;
  pSig->vSyncFreq.Denominator = 1u;
  pSig->activeSize.cx = Width;
  pSig->activeSize.cy = Height;
  pSig->totalSize.cx = Width;
  pSig->totalSize.cy = Height;
  pSig->AdditionalSignalInfo.videoStandard = 255u;
  pSig->AdditionalSignalInfo.vSyncFreqDivider = IsTargetMode ? 1u : 0u;
  pSig->scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
}

static BOOL ModeValid(UINT Width, UINT Height, UINT RefreshHz)
{
  return ((Width >= AF_VDD_MIN_WIDTH) && (Width <= AF_VDD_MAX_WIDTH) &&
          (Height >= AF_VDD_MIN_HEIGHT) && (Height <= AF_VDD_MAX_HEIGHT) &&
          (RefreshHz >= AF_VDD_MIN_REFRESH_HZ) && (RefreshHz <= AF_VDD_MAX_REFRESH_HZ))
             ? TRUE
             : FALSE;
}

static void AppendUniqueMode(
    AfarModeEntry *pList,
    UINT *pCount,
    UINT MaxCount,
    UINT Width,
    UINT Height,
    UINT RefreshHz)
{
  UINT i = 0u;

  if (!ModeValid(Width, Height, RefreshHz) || (*pCount >= MaxCount))
  {
    return;
  }
  for (i = 0u; i < *pCount; i++)
  {
    if ((pList[i].Width == Width) && (pList[i].Height == Height) &&
        (pList[i].RefreshHz == RefreshHz))
    {
      return;
    }
  }
  pList[*pCount].Width = Width;
  pList[*pCount].Height = Height;
  pList[*pCount].RefreshHz = RefreshHz;
  (*pCount)++;
}

static void AppendModeRates(
    AfarModeEntry *pModes,
    UINT *pCount,
    UINT Width,
    UINT Height,
    UINT RefreshHz)
{
  const UINT hz = ((RefreshHz >= AF_VDD_MIN_REFRESH_HZ) &&
                   (RefreshHz <= AF_VDD_MAX_REFRESH_HZ))
                      ? RefreshHz
                      : 60u;

  AppendUniqueMode(pModes, pCount, AF_VDD_MAX_TARGET_MODES, Width, Height, hz);
  if (60u != hz)
  {
    AppendUniqueMode(pModes, pCount, AF_VDD_MAX_TARGET_MODES, Width, Height, 60u);
  }
  if (120u != hz)
  {
    AppendUniqueMode(pModes, pCount, AF_VDD_MAX_TARGET_MODES, Width, Height, 120u);
  }
}

static void BuildMonitorModeTable(
    AfarModeEntry *pModes,
    UINT *pCount,
    UINT PrimaryW,
    UINT PrimaryH,
    UINT PrimaryHz,
    const af_vdd_mode_desc_t *pExtras,
    UINT ExtraCount)
{
  UINT count = 0u;
  UINT i = 0u;

  AppendModeRates(pModes, &count, PrimaryW, PrimaryH, PrimaryHz);
  if (NULL != pExtras)
  {
    const UINT limit = (ExtraCount < AF_VDD_MAX_EXTRA_MODES)
                           ? ExtraCount
                           : AF_VDD_MAX_EXTRA_MODES;
    for (i = 0u; i < limit; i++)
    {
      AppendModeRates(pModes, &count, pExtras[i].u32Width,
                      pExtras[i].u32Height, pExtras[i].u32RefreshHz);
    }
  }
  for (i = 0u; i < ARRAYSIZE(kFallbackPresets); i++)
  {
    AppendUniqueMode(pModes, &count, AF_VDD_MAX_TARGET_MODES,
                     kFallbackPresets[i].Width, kFallbackPresets[i].Height,
                     kFallbackPresets[i].RefreshHz);
  }
  *pCount = count;
}

UINT af_vdd_core_parse_edid_modes(
    BOOL IsEdid,
    const void *pData,
    UINT DataSize,
    AfarModeEntry *pOutModes)
{
  UINT count = 0u;
  UINT i = 0u;
  uint32_t dtdW = 0u;
  uint32_t dtdH = 0u;
  uint32_t dtdHz = 60u;

  if (IsEdid && (NULL != pData) && (DataSize >= AF_VDD_EDID_SIZE) &&
      af_vdd_edid_parse_dtd((const uint8_t *)pData, DataSize, &dtdW, &dtdH, &dtdHz))
  {
    AppendModeRates(pOutModes, &count, dtdW, dtdH, dtdHz);
  }
  for (i = 0u; i < ARRAYSIZE(kFallbackPresets); i++)
  {
    AppendUniqueMode(pOutModes, &count, AF_VDD_MAX_TARGET_MODES,
                     kFallbackPresets[i].Width, kFallbackPresets[i].Height,
                     kFallbackPresets[i].RefreshHz);
  }
  return count;
}

UINT af_vdd_core_copy_monitor_modes(
    AfarMonitorContext *pMon,
    AfarModeEntry *pOutModes)
{
  UINT count = 0u;
  UINT i = 0u;

  if ((NULL != pMon) && pMon->LockInitialized)
  {
    EnterCriticalSection(&pMon->Lock);
    count = (pMon->ModeCount <= AF_VDD_MAX_TARGET_MODES)
                ? pMon->ModeCount
                : AF_VDD_MAX_TARGET_MODES;
    if (count > 0u)
    {
      RtlCopyMemory(pOutModes, pMon->Modes, count * sizeof(pOutModes[0]));
    }
    LeaveCriticalSection(&pMon->Lock);
  }
  if (0u == count)
  {
    for (i = 0u; i < ARRAYSIZE(kFallbackPresets); i++)
    {
      pOutModes[count++] = kFallbackPresets[i];
    }
  }
  return count;
}

/* ============================ D3D11 SwapChain & HW Cursor ============================ */

static HRESULT InitSwapChainDevice(AfarSwapChainRunner *pRunner)
{
  static const D3D_FEATURE_LEVEL kLevels[] = {
      D3D_FEATURE_LEVEL_11_1,
      D3D_FEATURE_LEVEL_11_0,
      D3D_FEATURE_LEVEL_10_1,
      D3D_FEATURE_LEVEL_10_0,
  };
  const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
  IDXGIFactory5 *pFactory = NULL;
  IDXGIAdapter1 *pAdapter = NULL;
  HRESULT hr = CreateDXGIFactory2(0u, &IID_IDXGIFactory5, (void **)&pFactory);

  if (FAILED(hr) || (NULL == pFactory))
  {
    return FAILED(hr) ? hr : E_FAIL;
  }

  hr = IDXGIFactory5_EnumAdapterByLuid(pFactory, pRunner->RenderAdapterLuid,
                                       &IID_IDXGIAdapter1, (void **)&pAdapter);
  if (SUCCEEDED(hr) && (NULL != pAdapter))
  {
    hr = D3D11CreateDevice((IDXGIAdapter *)pAdapter, D3D_DRIVER_TYPE_UNKNOWN, NULL,
                           flags, kLevels, ARRAYSIZE(kLevels), D3D11_SDK_VERSION,
                           &pRunner->D3dDevice, NULL, &pRunner->D3dContext);
  }
  if (FAILED(hr) || (NULL == pRunner->D3dDevice))
  {
    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags, kLevels,
                           ARRAYSIZE(kLevels), D3D11_SDK_VERSION,
                           &pRunner->D3dDevice, NULL, &pRunner->D3dContext);
  }
  if (FAILED(hr) || (NULL == pRunner->D3dDevice))
  {
    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, flags, kLevels,
                           ARRAYSIZE(kLevels), D3D11_SDK_VERSION,
                           &pRunner->D3dDevice, NULL, &pRunner->D3dContext);
  }
  if (NULL != pAdapter)
  {
    IDXGIAdapter1_Release(pAdapter);
  }
  IDXGIFactory5_Release(pFactory);

  if (FAILED(hr) || (NULL == pRunner->D3dDevice))
  {
    return FAILED(hr) ? hr : E_FAIL;
  }
  return ID3D11Device_QueryInterface(pRunner->D3dDevice, &IID_IDXGIDevice,
                                     (void **)&pRunner->DxgiDevice);
}

static void ConsumeHardwareCursor(AfarSwapChainRunner *pRunner)
{
  if ((NULL == pRunner->MonitorObject) || (NULL == pRunner->CursorBuf))
  {
    return;
  }
  (void)af_idd_monitor_query_hw_cursor(
      pRunner->MonitorObject,
      pRunner->LastShapeId,
      pRunner->CursorBuf,
      AF_VDD_CURSOR_BUF_SIZE,
      &pRunner->LastShapeId);
}

static DWORD WINAPI SwapChainThreadProc(LPVOID pParam)
{
  AfarSwapChainRunner *pRunner = (AfarSwapChainRunner *)pParam;
  HANDLE waitHandles[3];
  DWORD waitCount = 2u;
  HRESULT hr = af_idd_swapchain_set_device(pRunner->SwapChain, pRunner->DxgiDevice);

  if (FAILED(hr))
  {
    return (DWORD)hr;
  }

  waitHandles[0] = pRunner->StopEvent;
  waitHandles[1] = pRunner->NextSurfaceEvent;
  if (NULL != pRunner->CursorEvent)
  {
    waitHandles[2] = pRunner->CursorEvent;
    waitCount = 3u;
  }

  for (;;)
  {
    hr = af_idd_swapchain_release_and_acquire(pRunner->SwapChain);
    if (E_PENDING == hr)
    {
      const DWORD waitRc = WaitForMultipleObjects(waitCount, waitHandles, FALSE,
                                                  AF_VDD_SWAP_WAIT_MS);
      if (WAIT_OBJECT_0 == waitRc)
      {
        break;
      }
      if ((3u == waitCount) && ((WAIT_OBJECT_0 + 2u) == waitRc))
      {
        ConsumeHardwareCursor(pRunner);
        continue;
      }
      if (((WAIT_OBJECT_0 + 1u) != waitRc) && (WAIT_TIMEOUT != waitRc))
      {
        break;
      }
      continue;
    }
    if (SUCCEEDED(hr))
    {
      hr = af_idd_swapchain_finished_frame(pRunner->SwapChain);
      if (FAILED(hr))
      {
        break;
      }
      if ((NULL != pRunner->CursorEvent) &&
          (WAIT_OBJECT_0 == WaitForSingleObject(pRunner->CursorEvent, 0u)))
      {
        ConsumeHardwareCursor(pRunner);
      }
      if (WAIT_OBJECT_0 == WaitForSingleObject(pRunner->StopEvent, 0u))
      {
        break;
      }
    }
    else
    {
      break;
    }
  }
  return 0u;
}

static void StopAndDestroyRunner(AfarSwapChainRunner **ppRunner)
{
  AfarSwapChainRunner *pRunner = NULL;

  if ((NULL == ppRunner) || (NULL == *ppRunner))
  {
    return;
  }
  pRunner = *ppRunner;
  *ppRunner = NULL;

  if (NULL != pRunner->StopEvent)
  {
    (void)SetEvent(pRunner->StopEvent);
  }
  if (NULL != pRunner->ThreadHandle)
  {
    (void)WaitForSingleObject(pRunner->ThreadHandle, INFINITE);
    (void)CloseHandle(pRunner->ThreadHandle);
    pRunner->ThreadHandle = NULL;
  }
  if (NULL != pRunner->StopEvent)
  {
    (void)CloseHandle(pRunner->StopEvent);
    pRunner->StopEvent = NULL;
  }
  if (NULL != pRunner->SwapChain)
  {
    af_wdf_object_delete(pRunner->SwapChain);
    pRunner->SwapChain = NULL;
  }
  if (NULL != pRunner->DxgiDevice)
  {
    IDXGIDevice_Release(pRunner->DxgiDevice);
    pRunner->DxgiDevice = NULL;
  }
  if (NULL != pRunner->D3dContext)
  {
    ID3D11DeviceContext_Release(pRunner->D3dContext);
    pRunner->D3dContext = NULL;
  }
  if (NULL != pRunner->D3dDevice)
  {
    ID3D11Device_Release(pRunner->D3dDevice);
    pRunner->D3dDevice = NULL;
  }
  if (NULL != pRunner->CursorBuf)
  {
    (void)HeapFree(GetProcessHeap(), 0u, pRunner->CursorBuf);
    pRunner->CursorBuf = NULL;
  }
  (void)HeapFree(GetProcessHeap(), 0u, pRunner);
}

NTSTATUS af_vdd_core_assign_swapchain(
    AfarMonitorContext *pMon,
    af_drv_handle_t MonitorObject,
    af_drv_handle_t SwapChain,
    HANDLE NextSurfaceEvent,
    LUID RenderAdapterLuid)
{
  AfarSwapChainRunner *pRunner = NULL;
  AfarSwapChainRunner *pOld = NULL;
  HANDLE hCursorEvent = NULL;

  if ((NULL == pMon) || !pMon->LockInitialized)
  {
    return STATUS_INVALID_DEVICE_STATE;
  }
  EnterCriticalSection(&pMon->Lock);
  hCursorEvent = pMon->CursorEvent;
  LeaveCriticalSection(&pMon->Lock);

  pRunner = (AfarSwapChainRunner *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                             sizeof(*pRunner));
  if (NULL == pRunner)
  {
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  pRunner->SwapChain = SwapChain;
  pRunner->MonitorObject = MonitorObject;
  pRunner->NextSurfaceEvent = NextSurfaceEvent;
  pRunner->CursorEvent = hCursorEvent;
  pRunner->RenderAdapterLuid = RenderAdapterLuid;
  pRunner->StopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
  pRunner->CursorBuf = (uint8_t *)HeapAlloc(GetProcessHeap(), 0u, AF_VDD_CURSOR_BUF_SIZE);

  if ((NULL == pRunner->StopEvent) || (NULL == pRunner->CursorBuf) ||
      FAILED(InitSwapChainDevice(pRunner)))
  {
    pRunner->SwapChain = NULL;
    StopAndDestroyRunner(&pRunner);
    return STATUS_UNSUCCESSFUL;
  }

  pRunner->ThreadHandle = CreateThread(NULL, 0u, SwapChainThreadProc, pRunner, 0u, NULL);
  if (NULL == pRunner->ThreadHandle)
  {
    pRunner->SwapChain = NULL;
    StopAndDestroyRunner(&pRunner);
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  EnterCriticalSection(&pMon->Lock);
  pOld = pMon->Runner;
  pMon->Runner = pRunner;
  LeaveCriticalSection(&pMon->Lock);
  StopAndDestroyRunner(&pOld);

  if (NULL != hCursorEvent)
  {
    (void)af_idd_monitor_setup_hw_cursor(MonitorObject, hCursorEvent);
  }
  return STATUS_SUCCESS;
}

NTSTATUS af_vdd_core_unassign_swapchain(AfarMonitorContext *pMon)
{
  AfarSwapChainRunner *pOld = NULL;

  if ((NULL == pMon) || !pMon->LockInitialized)
  {
    return STATUS_SUCCESS;
  }
  EnterCriticalSection(&pMon->Lock);
  pOld = pMon->Runner;
  pMon->Runner = NULL;
  LeaveCriticalSection(&pMon->Lock);
  StopAndDestroyRunner(&pOld);
  return STATUS_SUCCESS;
}

/* ============================ Orphan-Free Departure & Cleanup ============================ */

static void DepartMonitorsByFilter(
    AfarDeviceContext *pDev,
    uint64_t FilterClientId,
    BOOL DepartAll)
{
  af_drv_handle_t toDepart[AF_VDD_MAX_MONITORS];
  UINT departCount = 0u;
  UINT i = 0u;

  RtlZeroMemory(toDepart, sizeof(toDepart));
  EnterCriticalSection(&pDev->Lock);
  for (i = 0u; i < AF_VDD_MAX_MONITORS; i++)
  {
    if (!pDev->Slots[i].Active)
    {
      continue;
    }
    if (!DepartAll && (pDev->Slots[i].OwnerClientId != FilterClientId))
    {
      continue;
    }
    toDepart[departCount++] = pDev->Slots[i].MonitorObj;
    RtlZeroMemory(&pDev->Slots[i], sizeof(pDev->Slots[i]));
  }
  LeaveCriticalSection(&pDev->Lock);

  for (i = 0u; i < departCount; i++)
  {
    if (NULL != toDepart[i])
    {
      (void)af_idd_monitor_departure(toDepart[i]);
    }
  }
}

static void StopPipeServerAndDepartAll(AfarDeviceContext *pDev)
{
  HANDLE acceptThread = NULL;
  HANDLE workerThreads[AF_VDD_PIPE_MAX_INSTANCES];
  UINT workerCount = 0u;
  UINT i = 0u;

  if ((NULL == pDev) || !pDev->LockInitialized)
  {
    return;
  }
  RtlZeroMemory(workerThreads, sizeof(workerThreads));
  if (NULL != pDev->StopEvent)
  {
    (void)SetEvent(pDev->StopEvent);
  }

  EnterCriticalSection(&pDev->Lock);
  pDev->Accepting = FALSE;
  if ((NULL != pDev->AcceptPipeHandle) && (INVALID_HANDLE_VALUE != pDev->AcceptPipeHandle))
  {
    (void)CancelIoEx(pDev->AcceptPipeHandle, NULL);
  }
  acceptThread = pDev->PipeAcceptThread;
  pDev->PipeAcceptThread = NULL;
  for (i = 0u; i < AF_VDD_PIPE_MAX_INSTANCES; i++)
  {
    if ((NULL != pDev->Clients[i].PipeHandle) &&
        (INVALID_HANDLE_VALUE != pDev->Clients[i].PipeHandle))
    {
      (void)CancelIoEx(pDev->Clients[i].PipeHandle, NULL);
    }
    if (NULL != pDev->Clients[i].ThreadHandle)
    {
      workerThreads[workerCount++] = pDev->Clients[i].ThreadHandle;
      pDev->Clients[i].ThreadHandle = NULL;
    }
  }
  LeaveCriticalSection(&pDev->Lock);

  if (NULL != acceptThread)
  {
    (void)WaitForSingleObject(acceptThread, INFINITE);
    (void)CloseHandle(acceptThread);
  }
  for (i = 0u; i < workerCount; i++)
  {
    (void)WaitForSingleObject(workerThreads[i], INFINITE);
    (void)CloseHandle(workerThreads[i]);
  }
  DepartMonitorsByFilter(pDev, 0u, TRUE);
}

void af_vdd_core_monitor_cleanup(AfarMonitorContext *pMon)
{
  AfarSwapChainRunner *pRunner = NULL;
  HANDLE hCursorEvent = NULL;

  if (NULL == pMon)
  {
    return;
  }
  if (pMon->LockInitialized)
  {
    EnterCriticalSection(&pMon->Lock);
    pRunner = pMon->Runner;
    pMon->Runner = NULL;
    hCursorEvent = pMon->CursorEvent;
    pMon->CursorEvent = NULL;
    LeaveCriticalSection(&pMon->Lock);
    StopAndDestroyRunner(&pRunner);
  }
  else
  {
    hCursorEvent = pMon->CursorEvent;
    pMon->CursorEvent = NULL;
  }
  if (NULL != hCursorEvent)
  {
    (void)CloseHandle(hCursorEvent);
  }
}

void af_vdd_core_monitor_destroy(AfarMonitorContext *pMon)
{
  if ((NULL != pMon) && pMon->LockInitialized)
  {
    DeleteCriticalSection(&pMon->Lock);
    pMon->LockInitialized = FALSE;
  }
}

void af_vdd_core_device_cleanup(AfarDeviceContext *pDev)
{
  if (NULL == pDev)
  {
    return;
  }
  StopPipeServerAndDepartAll(pDev);
  (void)InterlockedCompareExchangePointer(&g_pInitDeviceCtx, NULL, pDev);
  if (NULL != pDev->StopEvent)
  {
    (void)CloseHandle(pDev->StopEvent);
    pDev->StopEvent = NULL;
  }
  if (NULL != pDev->AdapterReadyEvent)
  {
    (void)CloseHandle(pDev->AdapterReadyEvent);
    pDev->AdapterReadyEvent = NULL;
  }
  if (pDev->LockInitialized)
  {
    DeleteCriticalSection(&pDev->Lock);
    pDev->LockInitialized = FALSE;
  }
}

void af_vdd_core_adapter_init_finished(
    AfarAdapterContext *pAdp,
    af_drv_handle_t AdapterObj,
    NTSTATUS InitStatus)
{
  AfarDeviceContext *pFallback = (AfarDeviceContext *)InterlockedCompareExchangePointer(
      &g_pInitDeviceCtx, NULL, NULL);
  AfarDeviceContext *pDev = ((NULL != pAdp) && (NULL != pAdp->DeviceCtx))
                                ? pAdp->DeviceCtx
                                : pFallback;

  if ((NULL != pDev) && pDev->LockInitialized)
  {
    HANDLE readyEvt = NULL;
    EnterCriticalSection(&pDev->Lock);
    if (NULL == pDev->Adapter)
    {
      pDev->Adapter = AdapterObj;
    }
    pDev->AdapterReady = NT_SUCCESS(InitStatus) ? TRUE : FALSE;
    readyEvt = pDev->AdapterReadyEvent;
    LeaveCriticalSection(&pDev->Lock);
    if (NULL != readyEvt)
    {
      (void)SetEvent(readyEvt);
    }
  }
}

/* ============================ Control Operation Handlers ============================ */

static NTSTATUS HandleQueryCaps(AfarDeviceContext *pDev, af_vdd_caps_out_t *pOut)
{
  UINT active = 0u;
  UINT i = 0u;

  RtlZeroMemory(pOut, sizeof(*pOut));
  EnterCriticalSection(&pDev->Lock);
  for (i = 0u; i < AF_VDD_MAX_MONITORS; i++)
  {
    if (pDev->Slots[i].Active)
    {
      active++;
    }
  }
  pOut->u32ProtoVer = AF_VDD_PROTO_VER;
  pOut->u32MaxMonitors = AF_VDD_MAX_MONITORS;
  pOut->u32ActiveMonitors = active;
  pOut->u32IddCxVer = pDev->IddCxVersion;
  pOut->u32AdapterLuidLow = pDev->LastAdapterLuid.LowPart;
  pOut->i32AdapterLuidHigh = pDev->LastAdapterLuid.HighPart;
  pOut->u32Flags = pDev->AdapterReady ? 1u : 0u;
  LeaveCriticalSection(&pDev->Lock);
  return STATUS_SUCCESS;
}

static NTSTATUS ReserveMonitorSlot(
    AfarDeviceContext *pDev,
    uint64_t ClientId,
    af_drv_handle_t *pAdapterOut,
    UINT *pSlotIdxOut)
{
  HANDLE readyEvt = NULL;
  HANDLE stopEvt = NULL;
  UINT i = 0u;

  *pAdapterOut = NULL;
  *pSlotIdxOut = AF_VDD_MAX_MONITORS;

  EnterCriticalSection(&pDev->Lock);
  if (!pDev->Accepting)
  {
    LeaveCriticalSection(&pDev->Lock);
    return STATUS_CANCELLED;
  }
  if (!pDev->AdapterReady && (NULL != pDev->Adapter))
  {
    readyEvt = pDev->AdapterReadyEvent;
  }
  stopEvt = pDev->StopEvent;
  LeaveCriticalSection(&pDev->Lock);

  if (NULL != readyEvt)
  {
    HANDLE waits[2];
    waits[0] = stopEvt;
    waits[1] = readyEvt;
    if (WAIT_OBJECT_0 == WaitForMultipleObjects(2u, waits, FALSE, AF_VDD_ADAPTER_WAIT_MS))
    {
      return STATUS_CANCELLED;
    }
  }

  EnterCriticalSection(&pDev->Lock);
  if (!pDev->Accepting)
  {
    LeaveCriticalSection(&pDev->Lock);
    return STATUS_CANCELLED;
  }
  if (!pDev->AdapterReady || (NULL == pDev->Adapter))
  {
    LeaveCriticalSection(&pDev->Lock);
    return STATUS_DEVICE_NOT_READY;
  }
  for (i = 0u; i < AF_VDD_MAX_MONITORS; i++)
  {
    if (!pDev->Slots[i].Active)
    {
      pDev->Slots[i].Active = TRUE;
      pDev->Slots[i].OwnerClientId = ClientId;
      pDev->Slots[i].MonitorObj = NULL;
      *pAdapterOut = pDev->Adapter;
      *pSlotIdxOut = i;
      break;
    }
  }
  LeaveCriticalSection(&pDev->Lock);
  return (*pSlotIdxOut < AF_VDD_MAX_MONITORS)
             ? STATUS_SUCCESS
             : STATUS_INSUFFICIENT_RESOURCES;
}

static NTSTATUS CreateAndArriveMonitor(
    af_drv_handle_t Adapter,
    UINT SlotIdx,
    const af_vdd_add_monitor_in_t *pIn,
    af_drv_handle_t *pMonOut,
    LUID *pLuidOut,
    UINT *pTargetIdOut,
    uint32_t *pFailStepOut)
{
  uint8_t edid[AF_VDD_EDID_SIZE];
  const UINT reqHz = (0u != pIn->u32RefreshHz) ? pIn->u32RefreshHz : 60u;
  const uint32_t serial = (0u != pIn->u32Serial) ? pIn->u32Serial : (SlotIdx + 1u);
  GUID containerId;
  af_drv_handle_t monObj = NULL;
  AfarMonitorContext *pMonCtx = NULL;
  NTSTATUS st = STATUS_SUCCESS;

  *pMonOut = NULL;
  *pFailStepOut = 0u;
  RtlZeroMemory(pLuidOut, sizeof(*pLuidOut));
  *pTargetIdOut = 0u;

  if (!af_vdd_edid_build(pIn->u32Width, pIn->u32Height, reqHz, serial, pIn->acName, edid))
  {
    *pFailStepOut = 1u;
    return STATUS_INVALID_PARAMETER;
  }

  RtlZeroMemory(&containerId, sizeof(containerId));
  if (FAILED(CoCreateGuid(&containerId)))
  {
    containerId = kFallbackContainerSeed;
    containerId.Data1 ^= (SlotIdx + 1u) ^ (serial << 8);
  }

  st = af_idd_monitor_create(Adapter, SlotIdx, &containerId, edid,
                             (UINT)sizeof(edid), &monObj, &pMonCtx);
  if (!NT_SUCCESS(st) || (NULL == pMonCtx))
  {
    *pFailStepOut = 2u;
    return NT_SUCCESS(st) ? STATUS_UNSUCCESSFUL : st;
  }

  InitializeCriticalSection(&pMonCtx->Lock);
  pMonCtx->LockInitialized = TRUE;
  pMonCtx->ConnectorIndex = SlotIdx;
  pMonCtx->Runner = NULL;
  pMonCtx->CursorEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
  if (NULL == pMonCtx->CursorEvent)
  {
    *pFailStepOut = 4u;
    af_wdf_object_delete(monObj);
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  BuildMonitorModeTable(pMonCtx->Modes, &pMonCtx->ModeCount, pIn->u32Width,
                        pIn->u32Height, reqHz, pIn->astExtraModes,
                        pIn->u32ExtraModeCount);

  st = af_idd_monitor_arrival(monObj, pLuidOut, pTargetIdOut);
  if (!NT_SUCCESS(st))
  {
    *pFailStepOut = 3u;
    af_wdf_object_delete(monObj);
    return st;
  }
  *pMonOut = monObj;
  return STATUS_SUCCESS;
}

static NTSTATUS HandleAddMonitor(
    AfarDeviceContext *pDev,
    uint64_t ClientId,
    const af_vdd_add_monitor_in_t *pIn,
    af_vdd_add_monitor_out_t *pOut)
{
  const UINT reqHz = (0u != pIn->u32RefreshHz) ? pIn->u32RefreshHz : 60u;
  af_drv_handle_t adapter = NULL;
  af_drv_handle_t monObj = NULL;
  UINT slotIdx = AF_VDD_MAX_MONITORS;
  LUID osLuid;
  UINT osTargetId = 0u;
  uint32_t failStep = 0u;
  BOOL slotValid = FALSE;
  NTSTATUS st = STATUS_SUCCESS;

  RtlZeroMemory(pOut, sizeof(*pOut));
  RtlZeroMemory(&osLuid, sizeof(osLuid));
  if ((AF_VDD_PROTO_VER != pIn->u32ProtoVer) ||
      !ModeValid(pIn->u32Width, pIn->u32Height, reqHz))
  {
    pOut->u32Reserved = 10u;
    return STATUS_INVALID_PARAMETER;
  }

  st = ReserveMonitorSlot(pDev, ClientId, &adapter, &slotIdx);
  if (!NT_SUCCESS(st))
  {
    pOut->u32Reserved = 11u;
    return st;
  }

  st = CreateAndArriveMonitor(adapter, slotIdx, pIn, &monObj, &osLuid,
                              &osTargetId, &failStep);
  if (!NT_SUCCESS(st))
  {
    EnterCriticalSection(&pDev->Lock);
    RtlZeroMemory(&pDev->Slots[slotIdx], sizeof(pDev->Slots[slotIdx]));
    LeaveCriticalSection(&pDev->Lock);
    pOut->u32Reserved = failStep;
    return st;
  }

  EnterCriticalSection(&pDev->Lock);
  if (pDev->Accepting && pDev->Slots[slotIdx].Active &&
      (pDev->Slots[slotIdx].OwnerClientId == ClientId))
  {
    pDev->Slots[slotIdx].MonitorObj = monObj;
    pDev->Slots[slotIdx].OsAdapterLuid = osLuid;
    pDev->Slots[slotIdx].OsTargetId = osTargetId;
    pDev->LastAdapterLuid = osLuid;
    slotValid = TRUE;
  }
  LeaveCriticalSection(&pDev->Lock);

  if (!slotValid)
  {
    (void)af_idd_monitor_departure(monObj);
    return STATUS_CANCELLED;
  }

  RtlZeroMemory(pOut, sizeof(*pOut));
  pOut->u32ProtoVer = AF_VDD_PROTO_VER;
  pOut->u32ConnectorIndex = slotIdx;
  pOut->u32AdapterLuidLow = osLuid.LowPart;
  pOut->i32AdapterLuidHigh = osLuid.HighPart;
  pOut->u32TargetId = osTargetId;
  return STATUS_SUCCESS;
}

static NTSTATUS HandleRemoveMonitor(
    AfarDeviceContext *pDev,
    const af_vdd_remove_monitor_in_t *pIn)
{
  af_drv_handle_t mon = NULL;

  if ((AF_VDD_PROTO_VER != pIn->u32ProtoVer) ||
      (pIn->u32ConnectorIndex >= AF_VDD_MAX_MONITORS))
  {
    return STATUS_INVALID_PARAMETER;
  }

  EnterCriticalSection(&pDev->Lock);
  if (pDev->Slots[pIn->u32ConnectorIndex].Active)
  {
    mon = pDev->Slots[pIn->u32ConnectorIndex].MonitorObj;
    RtlZeroMemory(&pDev->Slots[pIn->u32ConnectorIndex],
                  sizeof(pDev->Slots[pIn->u32ConnectorIndex]));
  }
  LeaveCriticalSection(&pDev->Lock);

  if (NULL == mon)
  {
    return STATUS_NOT_FOUND;
  }
  return af_idd_monitor_departure(mon);
}

static NTSTATUS HandleUpdateModes(
    AfarDeviceContext *pDev,
    const af_vdd_update_modes_in_t *pIn)
{
  af_drv_handle_t mon = NULL;
  AfarModeEntry modes[AF_VDD_MAX_TARGET_MODES];
  UINT modeCount = 0u;
  AfarMonitorContext *pMonCtx = NULL;
  NTSTATUS st = STATUS_SUCCESS;

  if ((AF_VDD_PROTO_VER != pIn->u32ProtoVer) ||
      (pIn->u32ConnectorIndex >= AF_VDD_MAX_MONITORS) ||
      (0u == pIn->u32ModeCount))
  {
    return STATUS_INVALID_PARAMETER;
  }

  EnterCriticalSection(&pDev->Lock);
  if (pDev->Slots[pIn->u32ConnectorIndex].Active)
  {
    mon = pDev->Slots[pIn->u32ConnectorIndex].MonitorObj;
    if (NULL != mon)
    {
      af_wdf_object_ref(mon);
    }
  }
  LeaveCriticalSection(&pDev->Lock);

  if (NULL == mon)
  {
    return STATUS_NOT_FOUND;
  }

  BuildMonitorModeTable(modes, &modeCount, pIn->astModes[0].u32Width,
                        pIn->astModes[0].u32Height,
                        (0u != pIn->astModes[0].u32RefreshHz)
                            ? pIn->astModes[0].u32RefreshHz
                            : 60u,
                        pIn->astModes, pIn->u32ModeCount);
  if (0u == modeCount)
  {
    af_wdf_object_deref(mon);
    return STATUS_INVALID_PARAMETER;
  }

  pMonCtx = af_idd_monitor_get_ctx(mon);
  if ((NULL != pMonCtx) && pMonCtx->LockInitialized)
  {
    EnterCriticalSection(&pMonCtx->Lock);
    pMonCtx->ModeCount = modeCount;
    RtlCopyMemory(pMonCtx->Modes, modes, modeCount * sizeof(modes[0]));
    LeaveCriticalSection(&pMonCtx->Lock);
  }

  st = af_idd_monitor_update_modes(mon, modes, modeCount);
  af_wdf_object_deref(mon);
  return st;
}

static void DispatchPipeRequest(
    AfarDeviceContext *pDev,
    uint64_t ClientId,
    const af_vdd_pipe_req_t *pReq,
    DWORD BytesRead,
    af_vdd_pipe_resp_t *pResp)
{
  const DWORD kHdrLen = (DWORD)offsetof(af_vdd_pipe_req_t, u);
  DWORD availBody = 0u;
  NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
  uint32_t bodyLen = 0u;

  RtlZeroMemory(pResp, sizeof(*pResp));
  pResp->u32Magic = AF_VDD_PIPE_MAGIC;
  pResp->u32ProtoVer = AF_VDD_PROTO_VER;

  if ((BytesRead < kHdrLen) || (AF_VDD_PIPE_MAGIC != pReq->u32Magic) ||
      (AF_VDD_PROTO_VER != pReq->u32ProtoVer))
  {
    pResp->i32NtStatus = (int32_t)STATUS_INVALID_PARAMETER;
    return;
  }

  availBody = BytesRead - kHdrLen;
  switch (pReq->u32Op)
  {
    case AF_VDD_OP_QUERY_CAPS:
      st = HandleQueryCaps(pDev, &pResp->u.stCaps);
      if (NT_SUCCESS(st))
      {
        bodyLen = (uint32_t)sizeof(pResp->u.stCaps);
      }
      break;
    case AF_VDD_OP_ADD_MONITOR:
      if ((pReq->u32BodyLen < sizeof(pReq->u.stAdd)) ||
          (availBody < sizeof(pReq->u.stAdd)))
      {
        st = STATUS_INVALID_PARAMETER;
      }
      else
      {
        st = HandleAddMonitor(pDev, ClientId, &pReq->u.stAdd, &pResp->u.stAdd);
        if (NT_SUCCESS(st))
        {
          bodyLen = (uint32_t)sizeof(pResp->u.stAdd);
        }
      }
      break;
    case AF_VDD_OP_REMOVE_MONITOR:
      if ((pReq->u32BodyLen < sizeof(pReq->u.stRemove)) ||
          (availBody < sizeof(pReq->u.stRemove)))
      {
        st = STATUS_INVALID_PARAMETER;
      }
      else
      {
        st = HandleRemoveMonitor(pDev, &pReq->u.stRemove);
      }
      break;
    case AF_VDD_OP_REMOVE_ALL:
      DepartMonitorsByFilter(pDev, ClientId, FALSE);
      st = STATUS_SUCCESS;
      break;
    case AF_VDD_OP_UPDATE_MODES:
      if ((pReq->u32BodyLen < sizeof(pReq->u.stUpdate)) ||
          (availBody < sizeof(pReq->u.stUpdate)))
      {
        st = STATUS_INVALID_PARAMETER;
      }
      else
      {
        st = HandleUpdateModes(pDev, &pReq->u.stUpdate);
      }
      break;
    default:
      st = STATUS_INVALID_DEVICE_REQUEST;
      break;
  }
  pResp->i32NtStatus = (int32_t)st;
  pResp->u32BodyLen = bodyLen;
}

/* ============================ Named Pipe v2 Overlapped Server ============================ */

static HANDLE CreateControlPipeInstance(BOOL FirstInstance)
{
  PSECURITY_DESCRIPTOR pSd = NULL;
  SECURITY_ATTRIBUTES sa;
  DWORD openMode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
  const DWORD pipeMode =
      PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS;
  HANDLE hPipe = INVALID_HANDLE_VALUE;

  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
          kPipeSddl, SDDL_REVISION_1, &pSd, NULL) ||
      (NULL == pSd))
  {
    return INVALID_HANDLE_VALUE;
  }

  RtlZeroMemory(&sa, sizeof(sa));
  sa.nLength = sizeof(sa);
  sa.lpSecurityDescriptor = pSd;
  sa.bInheritHandle = FALSE;
  if (FirstInstance)
  {
    openMode |= FILE_FLAG_FIRST_PIPE_INSTANCE;
  }

  hPipe = CreateNamedPipeW(AF_VDD_PIPE_NAME, openMode, pipeMode,
                           AF_VDD_PIPE_MAX_INSTANCES, AF_VDD_PIPE_BUF_SIZE,
                           AF_VDD_PIPE_BUF_SIZE, 0u, &sa);
  (void)LocalFree(pSd);
  return hPipe;
}

static BOOL OverlappedWaitIo(
    HANDLE PipeHandle,
    HANDLE StopEvent,
    HANDLE IoEvent,
    OVERLAPPED *pOv,
    DWORD *pTransferred)
{
  HANDLE waits[2];
  DWORD waitRc = 0u;

  waits[0] = StopEvent;
  waits[1] = IoEvent;
  waitRc = WaitForMultipleObjects(2u, waits, FALSE, INFINITE);
  if ((WAIT_OBJECT_0 + 1u) == waitRc)
  {
    return GetOverlappedResult(PipeHandle, pOv, pTransferred, FALSE) ? TRUE : FALSE;
  }
  (void)CancelIoEx(PipeHandle, pOv);
  (void)GetOverlappedResult(PipeHandle, pOv, pTransferred, TRUE);
  return FALSE;
}

static BOOL OverlappedConnectPipe(HANDLE PipeHandle, HANDLE StopEvent, HANDLE IoEvent)
{
  OVERLAPPED ov;
  DWORD err = 0u;
  DWORD dummy = 0u;

  RtlZeroMemory(&ov, sizeof(ov));
  ov.hEvent = IoEvent;
  (void)ResetEvent(IoEvent);

  if (ConnectNamedPipe(PipeHandle, &ov))
  {
    return TRUE;
  }
  err = GetLastError();
  if (ERROR_PIPE_CONNECTED == err)
  {
    return TRUE;
  }
  if (ERROR_IO_PENDING != err)
  {
    return FALSE;
  }
  return OverlappedWaitIo(PipeHandle, StopEvent, IoEvent, &ov, &dummy);
}

static BOOL OverlappedReadMessage(
    HANDLE PipeHandle,
    HANDLE StopEvent,
    HANDLE IoEvent,
    void *pBuf,
    DWORD BufSize,
    DWORD *pBytesRead)
{
  OVERLAPPED ov;
  DWORD got = 0u;

  *pBytesRead = 0u;
  RtlZeroMemory(&ov, sizeof(ov));
  ov.hEvent = IoEvent;
  (void)ResetEvent(IoEvent);

  if (ReadFile(PipeHandle, pBuf, BufSize, &got, &ov))
  {
    *pBytesRead = got;
    return TRUE;
  }
  if (ERROR_IO_PENDING != GetLastError())
  {
    return FALSE;
  }
  if (OverlappedWaitIo(PipeHandle, StopEvent, IoEvent, &ov, &got))
  {
    *pBytesRead = got;
    return TRUE;
  }
  return FALSE;
}

static BOOL OverlappedWriteMessage(
    HANDLE PipeHandle,
    HANDLE StopEvent,
    HANDLE IoEvent,
    const void *pBuf,
    DWORD BufSize)
{
  OVERLAPPED ov;
  DWORD written = 0u;

  RtlZeroMemory(&ov, sizeof(ov));
  ov.hEvent = IoEvent;
  (void)ResetEvent(IoEvent);

  if (WriteFile(PipeHandle, pBuf, BufSize, &written, &ov))
  {
    return (written == BufSize) ? TRUE : FALSE;
  }
  if (ERROR_IO_PENDING != GetLastError())
  {
    return FALSE;
  }
  return (OverlappedWaitIo(PipeHandle, StopEvent, IoEvent, &ov, &written) &&
          (written == BufSize))
             ? TRUE
             : FALSE;
}

static DWORD WINAPI PipeClientThreadProc(LPVOID pParam)
{
  AfarPipeWorkerArg *pArg = (AfarPipeWorkerArg *)pParam;
  AfarDeviceContext *pDev = pArg->DeviceCtx;
  HANDLE hPipe = pArg->PipeHandle;
  const uint64_t clientId = pArg->ClientId;
  const UINT slotIdx = pArg->SlotIdx;
  HANDLE hIoEvent = NULL;

  (void)HeapFree(GetProcessHeap(), 0u, pArg);

  hIoEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (NULL != hIoEvent)
  {
    for (;;)
    {
      af_vdd_pipe_req_t req;
      af_vdd_pipe_resp_t resp;
      DWORD cbRead = 0u;

      RtlZeroMemory(&req, sizeof(req));
      RtlZeroMemory(&resp, sizeof(resp));
      if (!OverlappedReadMessage(hPipe, pDev->StopEvent, hIoEvent, &req,
                                 (DWORD)sizeof(req), &cbRead))
      {
        break;
      }
      DispatchPipeRequest(pDev, clientId, &req, cbRead, &resp);
      if (!OverlappedWriteMessage(hPipe, pDev->StopEvent, hIoEvent, &resp,
                                  (DWORD)sizeof(resp)))
      {
        break;
      }
    }
    (void)CloseHandle(hIoEvent);
  }

  DepartMonitorsByFilter(pDev, clientId, FALSE);

  EnterCriticalSection(&pDev->Lock);
  if (slotIdx < AF_VDD_PIPE_MAX_INSTANCES)
  {
    pDev->Clients[slotIdx].PipeHandle = INVALID_HANDLE_VALUE;
    pDev->Clients[slotIdx].Active = FALSE;
  }
  LeaveCriticalSection(&pDev->Lock);

  (void)DisconnectNamedPipe(hPipe);
  (void)CloseHandle(hPipe);
  return 0u;
}

static void ReapFinishedClientsLocked(AfarDeviceContext *pDev)
{
  UINT i = 0u;

  for (i = 0u; i < AF_VDD_PIPE_MAX_INSTANCES; i++)
  {
    if (!pDev->Clients[i].Active && (NULL != pDev->Clients[i].ThreadHandle) &&
        (WAIT_OBJECT_0 == WaitForSingleObject(pDev->Clients[i].ThreadHandle, 0u)))
    {
      (void)CloseHandle(pDev->Clients[i].ThreadHandle);
      pDev->Clients[i].ThreadHandle = NULL;
      pDev->Clients[i].PipeHandle = INVALID_HANDLE_VALUE;
      pDev->Clients[i].ClientId = 0u;
    }
  }
}

static void SpawnPipeClientWorker(AfarDeviceContext *pDev, HANDLE PipeHandle)
{
  HANDLE hThread = NULL;
  UINT slotIdx = AF_VDD_PIPE_MAX_INSTANCES;
  UINT i = 0u;

  EnterCriticalSection(&pDev->Lock);
  ReapFinishedClientsLocked(pDev);
  if (pDev->Accepting)
  {
    for (i = 0u; i < AF_VDD_PIPE_MAX_INSTANCES; i++)
    {
      if (!pDev->Clients[i].Active && (NULL == pDev->Clients[i].ThreadHandle))
      {
        slotIdx = i;
        break;
      }
    }
    if (slotIdx < AF_VDD_PIPE_MAX_INSTANCES)
    {
      AfarPipeWorkerArg *pArg = (AfarPipeWorkerArg *)HeapAlloc(
          GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*pArg));
      if (NULL != pArg)
      {
        const uint64_t clientId = pDev->NextClientId++;
        pArg->DeviceCtx = pDev;
        pArg->PipeHandle = PipeHandle;
        pArg->ClientId = clientId;
        pArg->SlotIdx = slotIdx;
        hThread = CreateThread(NULL, 0u, PipeClientThreadProc, pArg,
                               CREATE_SUSPENDED, NULL);
        if (NULL != hThread)
        {
          pDev->Clients[slotIdx].Active = TRUE;
          pDev->Clients[slotIdx].PipeHandle = PipeHandle;
          pDev->Clients[slotIdx].ThreadHandle = hThread;
          pDev->Clients[slotIdx].ClientId = clientId;
        }
        else
        {
          (void)HeapFree(GetProcessHeap(), 0u, pArg);
        }
      }
    }
  }
  LeaveCriticalSection(&pDev->Lock);

  if (NULL != hThread)
  {
    (void)ResumeThread(hThread);
    return;
  }
  (void)DisconnectNamedPipe(PipeHandle);
  (void)CloseHandle(PipeHandle);
}

static DWORD WINAPI PipeAcceptThreadProc(LPVOID pParam)
{
  AfarDeviceContext *pDev = (AfarDeviceContext *)pParam;
  HANDLE hIoEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
  BOOL firstInstance = TRUE;
  HANDLE hNextPipe = INVALID_HANDLE_VALUE;

  if (NULL == hIoEvent)
  {
    return 1u;
  }

  while (WAIT_OBJECT_0 != WaitForSingleObject(pDev->StopEvent, 0u))
  {
    HANDLE hPipe = hNextPipe;
    BOOL keepRunning = FALSE;
    BOOL connected = FALSE;

    hNextPipe = INVALID_HANDLE_VALUE;
    if (INVALID_HANDLE_VALUE == hPipe)
    {
      hPipe = CreateControlPipeInstance(firstInstance);
    }
    if (INVALID_HANDLE_VALUE == hPipe)
    {
      EnterCriticalSection(&pDev->Lock);
      ReapFinishedClientsLocked(pDev);
      LeaveCriticalSection(&pDev->Lock);
      if (WAIT_OBJECT_0 == WaitForSingleObject(pDev->StopEvent, 50u))
      {
        break;
      }
      continue;
    }
    firstInstance = FALSE;

    EnterCriticalSection(&pDev->Lock);
    if (pDev->Accepting)
    {
      pDev->AcceptPipeHandle = hPipe;
      keepRunning = TRUE;
    }
    LeaveCriticalSection(&pDev->Lock);

    if (!keepRunning)
    {
      (void)CloseHandle(hPipe);
      break;
    }

    connected = OverlappedConnectPipe(hPipe, pDev->StopEvent, hIoEvent);
    EnterCriticalSection(&pDev->Lock);
    pDev->AcceptPipeHandle = INVALID_HANDLE_VALUE;
    LeaveCriticalSection(&pDev->Lock);

    if (!connected)
    {
      (void)CloseHandle(hPipe);
      if (WAIT_OBJECT_0 == WaitForSingleObject(pDev->StopEvent, 0u))
      {
        break;
      }
      continue;
    }
    /* Pre-create next listening instance before spawning worker to prevent PIPE_BUSY bursts */
    if (WAIT_OBJECT_0 != WaitForSingleObject(pDev->StopEvent, 0u))
    {
      hNextPipe = CreateControlPipeInstance(FALSE);
    }
    SpawnPipeClientWorker(pDev, hPipe);
  }

  if (INVALID_HANDLE_VALUE != hNextPipe)
  {
    (void)CloseHandle(hNextPipe);
  }
  (void)CloseHandle(hIoEvent);
  return 0u;
}

/* ============================ PnP Power & Device Init ============================ */

NTSTATUS af_vdd_core_device_init(AfarDeviceContext *pDev, af_drv_handle_t WdfDevice)
{
  UINT i = 0u;

  if (NULL == pDev)
  {
    return STATUS_INVALID_PARAMETER;
  }
  RtlZeroMemory(pDev, sizeof(*pDev));
  InitializeCriticalSection(&pDev->Lock);
  pDev->LockInitialized = TRUE;
  pDev->WdfDevice = WdfDevice;
  pDev->AcceptPipeHandle = INVALID_HANDLE_VALUE;
  pDev->NextClientId = 1u;
  for (i = 0u; i < AF_VDD_PIPE_MAX_INSTANCES; i++)
  {
    pDev->Clients[i].PipeHandle = INVALID_HANDLE_VALUE;
  }
  pDev->AdapterReadyEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
  pDev->StopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
  if ((NULL == pDev->AdapterReadyEvent) || (NULL == pDev->StopEvent))
  {
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  return STATUS_SUCCESS;
}

NTSTATUS af_vdd_core_d0_entry(AfarDeviceContext *pDev)
{
  BOOL pipeStarted = FALSE;
  BOOL alreadyInited = FALSE;
  af_drv_handle_t adapterObj = NULL;
  NTSTATUS st = STATUS_SUCCESS;

  if ((NULL == pDev) || !pDev->LockInitialized)
  {
    return STATUS_INVALID_DEVICE_STATE;
  }

  /* Always restart Named Pipe server before alreadyInited early-out (survives S3/S4 resume) */
  EnterCriticalSection(&pDev->Lock);
  if (NULL == pDev->PipeAcceptThread)
  {
    if (NULL != pDev->StopEvent)
    {
      (void)ResetEvent(pDev->StopEvent);
    }
    pDev->Accepting = TRUE;
    pDev->PipeAcceptThread = CreateThread(NULL, 0u, PipeAcceptThreadProc, pDev, 0u, NULL);
  }
  pipeStarted = (NULL != pDev->PipeAcceptThread) ? TRUE : FALSE;
  alreadyInited = (NULL != pDev->Adapter) ? TRUE : FALSE;
  LeaveCriticalSection(&pDev->Lock);

  if (!pipeStarted)
  {
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  if (alreadyInited)
  {
    return STATUS_SUCCESS;
  }

  (void)af_idd_get_version(&pDev->IddCxVersion);
  (void)InterlockedExchangePointer(&g_pInitDeviceCtx, pDev);
  st = af_idd_adapter_init_async(pDev->WdfDevice, pDev, &adapterObj);
  if (NT_SUCCESS(st))
  {
    EnterCriticalSection(&pDev->Lock);
    if (NULL == pDev->Adapter)
    {
      pDev->Adapter = adapterObj;
    }
    LeaveCriticalSection(&pDev->Lock);
  }
  return st;
}

NTSTATUS af_vdd_core_d0_exit(AfarDeviceContext *pDev)
{
  StopPipeServerAndDepartAll(pDev);
  return STATUS_SUCCESS;
}
