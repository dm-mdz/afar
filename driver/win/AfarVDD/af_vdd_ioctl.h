/**
 ******************************************************************************
 * @file    af_vdd_ioctl.h
 * @author  Afar_C
 * @version 2.0.0
 * @brief   AfarVDD UMDF2 IddCx virtual display driver Named Pipe v2 ABI contract.
 *
 * SPDX-License-Identifier: Apache-2.0
 ******************************************************************************
 */
#ifndef AF_VDD_IOCTL_H
#define AF_VDD_IOCTL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AF_VDD_PIPE_NAME        L"\\\\.\\pipe\\AfarVDDControl"
#define AF_VDD_PIPE_MAGIC       0x41465644u /* "AFVD" */
#define AF_VDD_PROTO_VER        2u
#define AF_VDD_MAX_MONITORS     4u
#define AF_VDD_MAX_EXTRA_MODES  16u
#define AF_VDD_EDID_SIZE        128u

/* Named pipe control operations */
#define AF_VDD_OP_QUERY_CAPS      1u
#define AF_VDD_OP_ADD_MONITOR     2u
#define AF_VDD_OP_REMOVE_MONITOR  3u
#define AF_VDD_OP_REMOVE_ALL      4u
#define AF_VDD_OP_UPDATE_MODES    5u

/* EDID 1.4 PNP ID "AFR" (A=1, F=6, R=18 -> 0x04D2 big-endian; LE ushort 0xD204) */
#define AF_VDD_EDID_MFR_BE      0x04D2u
#define AF_VDD_EDID_MFR_LE      0xD204u
#define AF_VDD_EDID_PRODUCT_ID  0x0001u

/* Cross-platform Afar logical virtual-display vendor/model signature */
#define AF_VDD_AFAR_VENDOR_ID   0x4D50u
#define AF_VDD_AFAR_MODEL_ID    0x0001u

/* Resolution / refresh safety bounds */
#define AF_VDD_MIN_WIDTH        640u
#define AF_VDD_MAX_WIDTH        4096u
#define AF_VDD_MIN_HEIGHT       480u
#define AF_VDD_MAX_HEIGHT       2560u
#define AF_VDD_MIN_REFRESH_HZ   30u
#define AF_VDD_MAX_REFRESH_HZ   144u

/* Flags for af_vdd_add_monitor_in_t.u32Flags */
#define AF_VDD_FLAG_NONE        0x00000000u
#define AF_VDD_FLAG_HIDPI       0x00000001u

typedef struct af_vdd_mode_desc
{
  uint32_t u32Width;
  uint32_t u32Height;
  uint32_t u32RefreshHz;
  uint32_t u32Reserved;
} af_vdd_mode_desc_t;

typedef struct af_vdd_caps_out
{
  uint32_t u32ProtoVer;
  uint32_t u32MaxMonitors;
  uint32_t u32ActiveMonitors;
  uint32_t u32IddCxVer;
  uint32_t u32AdapterLuidLow;
  int32_t i32AdapterLuidHigh;
  uint32_t u32Flags;
  uint32_t u32Reserved;
} af_vdd_caps_out_t;

typedef struct af_vdd_add_monitor_in
{
  uint32_t u32ProtoVer;
  uint32_t u32Width;
  uint32_t u32Height;
  uint32_t u32RefreshHz;
  uint32_t u32Flags;
  uint32_t u32Serial;
  uint32_t u32ExtraModeCount;
  uint32_t u32Reserved;
  af_vdd_mode_desc_t astExtraModes[AF_VDD_MAX_EXTRA_MODES];
  char acName[32];
} af_vdd_add_monitor_in_t;

typedef struct af_vdd_add_monitor_out
{
  uint32_t u32ProtoVer;
  uint32_t u32ConnectorIndex;
  uint32_t u32AdapterLuidLow;
  int32_t i32AdapterLuidHigh;
  uint32_t u32TargetId;
  uint32_t u32Reserved;
} af_vdd_add_monitor_out_t;

typedef struct af_vdd_remove_monitor_in
{
  uint32_t u32ProtoVer;
  uint32_t u32ConnectorIndex;
} af_vdd_remove_monitor_in_t;

typedef struct af_vdd_update_modes_in
{
  uint32_t u32ProtoVer;
  uint32_t u32ConnectorIndex;
  uint32_t u32ModeCount;
  uint32_t u32Reserved;
  af_vdd_mode_desc_t astModes[AF_VDD_MAX_EXTRA_MODES];
} af_vdd_update_modes_in_t;

typedef struct af_vdd_pipe_req
{
  uint32_t u32Magic;
  uint32_t u32ProtoVer;
  uint32_t u32Op;
  uint32_t u32BodyLen;
  union
  {
    af_vdd_add_monitor_in_t stAdd;
    af_vdd_remove_monitor_in_t stRemove;
    af_vdd_update_modes_in_t stUpdate;
  } u;
} af_vdd_pipe_req_t;

typedef struct af_vdd_pipe_resp
{
  uint32_t u32Magic;
  uint32_t u32ProtoVer;
  int32_t i32NtStatus;
  uint32_t u32BodyLen;
  union
  {
    af_vdd_caps_out_t stCaps;
    af_vdd_add_monitor_out_t stAdd;
  } u;
} af_vdd_pipe_resp_t;

#ifdef __cplusplus
}
#endif

#endif /* AF_VDD_IOCTL_H */
