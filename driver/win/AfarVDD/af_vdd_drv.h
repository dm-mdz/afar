/**
 ******************************************************************************
 * @file    af_vdd_drv.h
 * @author  Afar_C
 * @version 2.1.0
 * @brief   Internal C-ABI contract between pure C11 AfarVDD_core.c and thin
 *          WDK <IddCx.h> glue AfarVDD_iddcx.cpp.
 *
 * SPDX-License-Identifier: Apache-2.0
 ******************************************************************************
 */
#ifndef AF_VDD_DRV_H
#define AF_VDD_DRV_H

#include <stdint.h>
#include "af_vdd_ioctl.h"

#ifdef __cplusplus
extern "C" {
#endif

#if !defined(_NTDEF_) && !defined(_WINTERNL_) && !defined(NTSTATUS_DEFINED)
typedef LONG NTSTATUS;
#endif
#ifndef NT_SUCCESS
#define NT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)
#endif

#define AF_VDD_MAX_TARGET_MODES    32u
#define AF_VDD_PIPE_MAX_INSTANCES  16u
#define AF_VDD_CURSOR_MAX_DIM      128u
#define AF_VDD_CURSOR_BUF_SIZE     65536u /* 128 * 128 * 4 (32bpp RGBA) */

typedef void *af_drv_handle_t;
typedef struct AfarSwapChainRunner AfarSwapChainRunner;

typedef struct AfarModeEntry
{
  UINT Width;
  UINT Height;
  UINT RefreshHz;
} AfarModeEntry;

typedef struct AfarMonitorContext
{
  CRITICAL_SECTION Lock;
  BOOL LockInitialized;
  UINT ConnectorIndex;
  UINT ModeCount;
  AfarModeEntry Modes[AF_VDD_MAX_TARGET_MODES];
  HANDLE CursorEvent; /* auto-reset; owned by AfarMonitorContext */
  AfarSwapChainRunner *Runner;
} AfarMonitorContext;

typedef struct AfarMonitorSlot
{
  BOOL Active;
  af_drv_handle_t MonitorObj;
  uint64_t OwnerClientId;
  LUID OsAdapterLuid;
  UINT OsTargetId;
} AfarMonitorSlot;

typedef struct AfarPipeClientSlot
{
  BOOL Active;
  HANDLE PipeHandle;
  HANDLE ThreadHandle;
  uint64_t ClientId;
} AfarPipeClientSlot;

typedef struct AfarDeviceContext
{
  CRITICAL_SECTION Lock;
  BOOL LockInitialized;
  af_drv_handle_t WdfDevice;
  af_drv_handle_t Adapter;
  BOOL AdapterReady;
  HANDLE AdapterReadyEvent;
  HANDLE StopEvent;
  HANDLE PipeAcceptThread;
  HANDLE AcceptPipeHandle;
  BOOL Accepting;
  uint64_t NextClientId;
  AfarPipeClientSlot Clients[AF_VDD_PIPE_MAX_INSTANCES];
  ULONG IddCxVersion;
  LUID LastAdapterLuid;
  AfarMonitorSlot Slots[AF_VDD_MAX_MONITORS];
} AfarDeviceContext;

typedef struct AfarAdapterContext
{
  AfarDeviceContext *DeviceCtx;
} AfarAdapterContext;

/* ---- Core C11 entrypoints (implemented in AfarVDD_core.c) ---- */

void af_vdd_core_fill_signal(
    DISPLAYCONFIG_VIDEO_SIGNAL_INFO *pSig,
    UINT Width,
    UINT Height,
    UINT RefreshHz,
    BOOL IsTargetMode);

UINT af_vdd_core_parse_edid_modes(
    BOOL IsEdid,
    const void *pData,
    UINT DataSize,
    AfarModeEntry *pOutModes);

UINT af_vdd_core_copy_monitor_modes(
    AfarMonitorContext *pMon,
    AfarModeEntry *pOutModes);

NTSTATUS af_vdd_core_device_init(
    AfarDeviceContext *pDev,
    af_drv_handle_t WdfDevice);

void af_vdd_core_device_cleanup(AfarDeviceContext *pDev);
NTSTATUS af_vdd_core_d0_entry(AfarDeviceContext *pDev);
NTSTATUS af_vdd_core_d0_exit(AfarDeviceContext *pDev);

void af_vdd_core_adapter_init_finished(
    AfarAdapterContext *pAdp,
    af_drv_handle_t AdapterObj,
    NTSTATUS InitStatus);

void af_vdd_core_monitor_cleanup(AfarMonitorContext *pMon);
void af_vdd_core_monitor_destroy(AfarMonitorContext *pMon);

NTSTATUS af_vdd_core_assign_swapchain(
    AfarMonitorContext *pMon,
    af_drv_handle_t MonitorObject,
    af_drv_handle_t SwapChain,
    HANDLE NextSurfaceEvent,
    LUID RenderAdapterLuid);

NTSTATUS af_vdd_core_unassign_swapchain(AfarMonitorContext *pMon);

/* ---- Thin WDF/IddCx glue wrappers (implemented in AfarVDD_iddcx.cpp) ---- */

void af_wdf_object_delete(af_drv_handle_t Obj);
void af_wdf_object_ref(af_drv_handle_t Obj);
void af_wdf_object_deref(af_drv_handle_t Obj);

AfarMonitorContext *af_idd_monitor_get_ctx(af_drv_handle_t MonitorObj);
NTSTATUS af_idd_get_version(ULONG *pVersionOut);

NTSTATUS af_idd_adapter_init_async(
    af_drv_handle_t WdfDevice,
    AfarDeviceContext *pDev,
    af_drv_handle_t *pAdapterOut);

NTSTATUS af_idd_monitor_create(
    af_drv_handle_t Adapter,
    UINT SlotIdx,
    const GUID *pContainerId,
    const uint8_t *pEdid,
    UINT EdidSize,
    af_drv_handle_t *pMonOut,
    AfarMonitorContext **ppMonCtxOut);

NTSTATUS af_idd_monitor_arrival(
    af_drv_handle_t MonitorObj,
    LUID *pAdapterLuidOut,
    UINT *pTargetIdOut);

NTSTATUS af_idd_monitor_departure(af_drv_handle_t MonitorObj);

NTSTATUS af_idd_monitor_update_modes(
    af_drv_handle_t MonitorObj,
    const AfarModeEntry *pModes,
    UINT ModeCount);

NTSTATUS af_idd_monitor_setup_hw_cursor(
    af_drv_handle_t MonitorObj,
    HANDLE CursorEvent);

NTSTATUS af_idd_monitor_query_hw_cursor(
    af_drv_handle_t MonitorObj,
    DWORD LastShapeId,
    uint8_t *pShapeBuf,
    UINT BufSize,
    DWORD *pNewShapeIdOut);

HRESULT af_idd_swapchain_set_device(
    af_drv_handle_t SwapChain,
    void *pDxgiDevice);

HRESULT af_idd_swapchain_release_and_acquire(af_drv_handle_t SwapChain);
HRESULT af_idd_swapchain_finished_frame(af_drv_handle_t SwapChain);

#ifdef __cplusplus
}
#endif

#endif /* AF_VDD_DRV_H */
