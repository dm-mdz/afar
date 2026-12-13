/**
 * @file    AfarVDD_iddcx.cpp
 * @brief   Minimal WDK <IddCx.h> C-ABI glue for AfarVDD (zero STL, WRL, C++ heap, or exceptions).
 * SPDX-License-Identifier: Apache-2.0
 */
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <wdf.h>
#include <IddCx.h>
#include "af_vdd_drv.h"

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AfarDeviceContext, GetAfarDeviceContext)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AfarAdapterContext, GetAfarAdapterContext)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AfarMonitorContext, GetAfarMonitorContext)

static VOID AfarEvtMonitorContextCleanup(_In_ WDFOBJECT o) { af_vdd_core_monitor_cleanup(GetAfarMonitorContext(o)); }
static VOID AfarEvtMonitorContextDestroy(_In_ WDFOBJECT o) { af_vdd_core_monitor_destroy(GetAfarMonitorContext(o)); }
static VOID AfarEvtDeviceContextCleanup(_In_ WDFOBJECT o) { af_vdd_core_device_cleanup(GetAfarDeviceContext(o)); }

static void FillTargetMode(_Out_ IDDCX_TARGET_MODE* pOut, _In_ const AfarModeEntry* pM) {
  RtlZeroMemory(pOut, sizeof(*pOut)); pOut->Size = sizeof(*pOut);
  af_vdd_core_fill_signal(&pOut->TargetVideoSignalInfo.targetVideoSignalInfo, pM->Width, pM->Height, pM->RefreshHz, TRUE);
}

static NTSTATUS FillMonitorModes(
    const AfarModeEntry* pM, UINT n, IDDCX_MONITOR_MODE* pOut, UINT cap, UINT* pOutCnt, UINT* pPrefIdx, BOOL firstDesc) {
  *pOutCnt = n; *pPrefIdx = (n > 0u) ? 0u : NO_PREFERRED_MODE;
  if ((pOut == nullptr) || (cap == 0u)) { return STATUS_SUCCESS; }
  if (cap < n) { return STATUS_BUFFER_TOO_SMALL; }
  for (UINT i = 0u; i < n; i++) {
    RtlZeroMemory(&pOut[i], sizeof(pOut[i])); pOut[i].Size = sizeof(pOut[i]);
    pOut[i].Origin = (firstDesc && (i == 0u)) ? IDDCX_MONITOR_MODE_ORIGIN_MONITORDESCRIPTOR : IDDCX_MONITOR_MODE_ORIGIN_DRIVER;
    af_vdd_core_fill_signal(&pOut[i].MonitorVideoSignalInfo, pM[i].Width, pM[i].Height, pM[i].RefreshHz, FALSE);
  }
  return STATUS_SUCCESS;
}

extern "C" {
void af_wdf_object_delete(af_drv_handle_t o) { WdfObjectDelete(static_cast<WDFOBJECT>(o)); }
void af_wdf_object_ref(af_drv_handle_t o) { WdfObjectReference(static_cast<WDFOBJECT>(o)); }
void af_wdf_object_deref(af_drv_handle_t o) { WdfObjectDereference(static_cast<WDFOBJECT>(o)); }
AfarMonitorContext* af_idd_monitor_get_ctx(af_drv_handle_t m) { return GetAfarMonitorContext(static_cast<IDDCX_MONITOR>(m)); }
NTSTATUS af_idd_monitor_departure(af_drv_handle_t m) { return IddCxMonitorDeparture(static_cast<IDDCX_MONITOR>(m)); }
HRESULT af_idd_swapchain_finished_frame(af_drv_handle_t s) { return IddCxSwapChainFinishedProcessingFrame(static_cast<IDDCX_SWAPCHAIN>(s)); }
HRESULT af_idd_swapchain_set_device(af_drv_handle_t s, void* d) { IDARG_IN_SWAPCHAINSETDEVICE in = {static_cast<IDXGIDevice*>(d)}; return IddCxSwapChainSetDevice(static_cast<IDDCX_SWAPCHAIN>(s), &in); }
HRESULT af_idd_swapchain_release_and_acquire(af_drv_handle_t s) { IDARG_OUT_RELEASEANDACQUIREBUFFER out = {}; return IddCxSwapChainReleaseAndAcquireBuffer(static_cast<IDDCX_SWAPCHAIN>(s), &out); }
NTSTATUS af_idd_get_version(ULONG* pVer) {
  IDARG_OUT_GETVERSION out = {}; NTSTATUS st = IddCxGetVersion(&out);
  if (NT_SUCCESS(st) && (pVer != nullptr)) { *pVer = out.IddCxVersion; }
  return st;
}
NTSTATUS af_idd_adapter_init_async(af_drv_handle_t dev, AfarDeviceContext* pDev, af_drv_handle_t* pAdpOut) {
  IDDCX_ENDPOINT_VERSION ev = {sizeof(ev), 0u, 6u, 2u, 0u};
  IDDCX_ADAPTER_CAPS caps = {};
  caps.Size = sizeof(caps); caps.Flags = IDDCX_ADAPTER_FLAGS_NONE; caps.MaxMonitorsSupported = AF_VDD_MAX_MONITORS;
  IDDCX_ENDPOINT_DIAGNOSTIC_INFO* d = &caps.EndPointDiagnostics;
  d->Size = sizeof(*d); d->TransmissionType = IDDCX_TRANSMISSION_TYPE_OTHER;
  d->pEndPointFriendlyName = L"Afar Virtual Display"; d->pEndPointModelName = L"AfarVDD"; d->pEndPointManufacturerName = L"Afar";
  d->pHardwareVersion = &ev; d->pFirmwareVersion = &ev; d->GammaSupport = IDDCX_FEATURE_IMPLEMENTATION_NONE;
  WDF_OBJECT_ATTRIBUTES attr; WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, AfarAdapterContext);
  IDARG_IN_ADAPTER_INIT in = {static_cast<WDFDEVICE>(dev), &caps, &attr}; IDARG_OUT_ADAPTER_INIT out = {};
  NTSTATUS st = IddCxAdapterInitAsync(&in, &out);
  if (NT_SUCCESS(st)) {
    AfarAdapterContext* pAdp = GetAfarAdapterContext(out.AdapterObject);
    if (pAdp != nullptr) { pAdp->DeviceCtx = pDev; }
    *pAdpOut = out.AdapterObject;
  }
  return st;
}
NTSTATUS af_idd_monitor_create(
    af_drv_handle_t adp, UINT slot, const GUID* pCid, const uint8_t* pEdid, UINT edidSz,
    af_drv_handle_t* pMonOut, AfarMonitorContext** ppCtxOut) {
  IDDCX_MONITOR_INFO info = {sizeof(info), DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI, slot,
                             {sizeof(IDDCX_MONITOR_DESCRIPTION), IDDCX_MONITOR_DESCRIPTION_TYPE_EDID, edidSz, const_cast<uint8_t*>(pEdid)}, *pCid};
  WDF_OBJECT_ATTRIBUTES attr; WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, AfarMonitorContext);
  attr.EvtCleanupCallback = AfarEvtMonitorContextCleanup; attr.EvtDestroyCallback = AfarEvtMonitorContextDestroy;
  IDARG_IN_MONITORCREATE in = {&attr, &info}; IDARG_OUT_MONITORCREATE out = {};
  NTSTATUS st = IddCxMonitorCreate(static_cast<IDDCX_ADAPTER>(adp), &in, &out);
  if (NT_SUCCESS(st)) { *pMonOut = out.MonitorObject; *ppCtxOut = GetAfarMonitorContext(out.MonitorObject); }
  return st;
}
NTSTATUS af_idd_monitor_arrival(af_drv_handle_t m, LUID* pLuid, UINT* pTid) {
  IDARG_OUT_MONITORARRIVAL out = {}; NTSTATUS st = IddCxMonitorArrival(static_cast<IDDCX_MONITOR>(m), &out);
  if (NT_SUCCESS(st)) { *pLuid = out.OsAdapterLuid; *pTid = out.OsTargetId; }
  return st;
}
NTSTATUS af_idd_monitor_update_modes(af_drv_handle_t m, const AfarModeEntry* pM, UINT cnt) {
  IDDCX_TARGET_MODE t[AF_VDD_MAX_TARGET_MODES]; UINT n = (cnt <= AF_VDD_MAX_TARGET_MODES) ? cnt : AF_VDD_MAX_TARGET_MODES;
  for (UINT i = 0u; i < n; i++) { FillTargetMode(&t[i], &pM[i]); }
  IDARG_IN_UPDATEMODES in = {IDDCX_UPDATE_REASON_OTHER, n, t};
  return IddCxMonitorUpdateModes(static_cast<IDDCX_MONITOR>(m), &in);
}
NTSTATUS af_idd_monitor_setup_hw_cursor(af_drv_handle_t m, HANDLE ev) {
  IDARG_IN_SETUP_HWCURSOR in = {{sizeof(IDDCX_CURSOR_CAPS), IDDCX_XOR_CURSOR_SUPPORT_FULL, TRUE, AF_VDD_CURSOR_MAX_DIM, AF_VDD_CURSOR_MAX_DIM}, ev};
  return IddCxMonitorSetupHardwareCursor(static_cast<IDDCX_MONITOR>(m), &in);
}
NTSTATUS af_idd_monitor_query_hw_cursor(af_drv_handle_t m, DWORD lastId, uint8_t* pBuf, UINT sz, DWORD* pOutId) {
  IDARG_IN_QUERY_HWCURSOR in = {lastId, sz, pBuf}; IDARG_OUT_QUERY_HWCURSOR out = {};
  NTSTATUS st = IddCxMonitorQueryHardwareCursor(static_cast<IDDCX_MONITOR>(m), &in, &out);
  if (NT_SUCCESS(st) && out.IsCursorVisible && out.IsCursorShapeUpdated && (pOutId != nullptr)) { *pOutId = out.CursorShapeInfo.ShapeId; }
  return st;
}
} /* extern "C" */

static NTSTATUS AfarEvtAdapterInitFinished(_In_ IDDCX_ADAPTER a, _In_ const IDARG_IN_ADAPTER_INIT_FINISHED* pIn) {
  af_vdd_core_adapter_init_finished(GetAfarAdapterContext(a), a, pIn->AdapterInitStatus); return STATUS_SUCCESS;
}
static NTSTATUS AfarEvtAdapterCommitModes(_In_ IDDCX_ADAPTER a, _In_ const IDARG_IN_COMMITMODES* pIn) { UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(pIn); return STATUS_SUCCESS; }
static NTSTATUS AfarEvtParseMonitorDescription(_In_ const IDARG_IN_PARSEMONITORDESCRIPTION* pIn, _Out_ IDARG_OUT_PARSEMONITORDESCRIPTION* pOut) {
  AfarModeEntry m[AF_VDD_MAX_TARGET_MODES];
  UINT n = af_vdd_core_parse_edid_modes(pIn->MonitorDescription.Type == IDDCX_MONITOR_DESCRIPTION_TYPE_EDID, pIn->MonitorDescription.pData, pIn->MonitorDescription.DataSize, m);
  return FillMonitorModes(m, n, pIn->pMonitorModes, pIn->MonitorModeBufferInputCount, &pOut->MonitorModeBufferOutputCount, &pOut->PreferredMonitorModeIdx, TRUE);
}
static NTSTATUS AfarEvtMonitorGetDefaultDescriptionModes(_In_ IDDCX_MONITOR mon, _In_ const IDARG_IN_GETDEFAULTDESCRIPTIONMODES* pIn, _Out_ IDARG_OUT_GETDEFAULTDESCRIPTIONMODES* pOut) {
  AfarModeEntry m[AF_VDD_MAX_TARGET_MODES];
  UINT n = af_vdd_core_copy_monitor_modes(GetAfarMonitorContext(mon), m);
  return FillMonitorModes(m, n, pIn->pDefaultMonitorModes, pIn->DefaultMonitorModeBufferInputCount, &pOut->DefaultMonitorModeBufferOutputCount, &pOut->PreferredMonitorModeIdx, FALSE);
}
static NTSTATUS AfarEvtMonitorQueryTargetModes(_In_ IDDCX_MONITOR mon, _In_ const IDARG_IN_QUERYTARGETMODES* pIn, _Out_ IDARG_OUT_QUERYTARGETMODES* pOut) {
  AfarModeEntry m[AF_VDD_MAX_TARGET_MODES]; UINT n = af_vdd_core_copy_monitor_modes(GetAfarMonitorContext(mon), m);
  pOut->TargetModeBufferOutputCount = n;
  if ((pIn->pTargetModes == nullptr) || (pIn->TargetModeBufferInputCount == 0u)) { return STATUS_SUCCESS; }
  if (pIn->TargetModeBufferInputCount < n) { return STATUS_BUFFER_TOO_SMALL; }
  for (UINT i = 0u; i < n; i++) { FillTargetMode(&pIn->pTargetModes[i], &m[i]); }
  return STATUS_SUCCESS;
}
static NTSTATUS AfarEvtMonitorAssignSwapChain(_In_ IDDCX_MONITOR mon, _In_ const IDARG_IN_SETSWAPCHAIN* pIn) {
  return af_vdd_core_assign_swapchain(GetAfarMonitorContext(mon), mon, pIn->hSwapChain, pIn->hNextSurfaceAvailable, pIn->RenderAdapterLuid);
}
static NTSTATUS AfarEvtMonitorUnassignSwapChain(_In_ IDDCX_MONITOR mon) { return af_vdd_core_unassign_swapchain(GetAfarMonitorContext(mon)); }
static NTSTATUS AfarEvtDeviceD0Entry(_In_ WDFDEVICE d, _In_ WDF_POWER_DEVICE_STATE s) { UNREFERENCED_PARAMETER(s); return af_vdd_core_d0_entry(GetAfarDeviceContext(d)); }
static NTSTATUS AfarEvtDeviceD0Exit(_In_ WDFDEVICE d, _In_ WDF_POWER_DEVICE_STATE s) { UNREFERENCED_PARAMETER(s); return af_vdd_core_d0_exit(GetAfarDeviceContext(d)); }

static NTSTATUS AfarEvtDeviceAdd(_In_ WDFDRIVER drv, _Inout_ PWDFDEVICE_INIT init) {
  UNREFERENCED_PARAMETER(drv);
  WDF_PNPPOWER_EVENT_CALLBACKS pnp; WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
  pnp.EvtDeviceD0Entry = AfarEvtDeviceD0Entry; pnp.EvtDeviceD0Exit = AfarEvtDeviceD0Exit;
  WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
  IDD_CX_CLIENT_CONFIG cfg; IDD_CX_CLIENT_CONFIG_INIT(&cfg);
  cfg.EvtIddCxParseMonitorDescription = AfarEvtParseMonitorDescription; cfg.EvtIddCxAdapterInitFinished = AfarEvtAdapterInitFinished;
  cfg.EvtIddCxAdapterCommitModes = AfarEvtAdapterCommitModes; cfg.EvtIddCxMonitorGetDefaultDescriptionModes = AfarEvtMonitorGetDefaultDescriptionModes;
  cfg.EvtIddCxMonitorQueryTargetModes = AfarEvtMonitorQueryTargetModes; cfg.EvtIddCxMonitorAssignSwapChain = AfarEvtMonitorAssignSwapChain;
  cfg.EvtIddCxMonitorUnassignSwapChain = AfarEvtMonitorUnassignSwapChain;
  NTSTATUS st = IddCxDeviceInitConfig(init, &cfg);
  if (!NT_SUCCESS(st)) { return st; }
  WDF_OBJECT_ATTRIBUTES attr; WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, AfarDeviceContext);
  attr.EvtCleanupCallback = AfarEvtDeviceContextCleanup;
  WDFDEVICE dev = nullptr; st = WdfDeviceCreate(&init, &attr, &dev);
  if (!NT_SUCCESS(st)) { return st; }
  st = af_vdd_core_device_init(GetAfarDeviceContext(dev), dev);
  return NT_SUCCESS(st) ? IddCxDeviceInitialize(dev) : st;
}
extern "C" NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT drvObj, _In_ PUNICODE_STRING regPath) {
  WDF_DRIVER_CONFIG cfg; WDF_DRIVER_CONFIG_INIT(&cfg, AfarEvtDeviceAdd);
  return WdfDriverCreate(drvObj, regPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
